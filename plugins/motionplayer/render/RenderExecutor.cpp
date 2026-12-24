#include "RenderExecutor.h"

#include "RenderExecutor/DrawOps.h"
#include "RenderTarget.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace motion::render {

    namespace {

        constexpr std::size_t kMaxIdlePooledTextures = 64u;
        constexpr std::int32_t kDefaultMaskThreshold = 64;

        bool scratchCanvasEnvEnabled() {
            static const bool enabled = [] {
                const char *value =
                    std::getenv("KRKR_EMOTE_SLA_SCRATCH_CANVAS");
                return value && value[0] != '\0' && value[0] != '0';
            }();
            return enabled;
        }

        void copySoftwareStats(const SoftwareExecutionStats &src,
                               RenderExecutionStats &dst) {
            dst.drawn = src.drawn;
            dst.skippedOpacity = src.skippedOpacity;
            dst.skippedFlag = src.skippedFlag;
            dst.skippedClipEmpty = src.skippedClipEmpty;
            dst.skippedPreview = src.skippedPreview;
            dst.skippedBuildFail = src.skippedBuildFail;
            dst.skippedNoSource = src.skippedNoSource;
            dst.skippedMeshInvalid = src.skippedMeshInvalid;
            dst.skippedNoOutput = src.skippedNoOutput;
            dst.leafCacheHits = src.leafCacheHits;
            dst.outputCacheHits = src.outputCacheHits;
        }

        struct GpuCommandState {
            PooledTexture leaf;
            PooledTexture composed;
            RectI builtRect;
            bool leafBuilt = false;
            bool composedBuilt = false;
            bool executedDirect = false;
            bool consumedByParent = false;

            iTVPTexture2D *outputTexture() const noexcept {
                if(composedBuilt && composed) {
                    return composed.texture();
                }
                if(leafBuilt && leaf) {
                    return leaf.texture();
                }
                return nullptr;
            }

            std::int32_t outputWidth() const noexcept {
                if(composedBuilt && composed) {
                    return composed.validWidth();
                }
                if(leafBuilt && leaf) {
                    return leaf.validWidth();
                }
                return 0;
            }

            std::int32_t outputHeight() const noexcept {
                if(composedBuilt && composed) {
                    return composed.validHeight();
                }
                if(leafBuilt && leaf) {
                    return leaf.validHeight();
                }
                return 0;
            }
        };

    } // namespace

    void RenderExecutor::collectExecutionCommands(
        const RenderGraph &graph, std::vector<CommandId> &outCommands,
        std::vector<bool> *outConsumed, const PlanOptions &options) {
        plan::collectExecutionCommands(graph, outCommands, outConsumed,
                                       options);
    }

    StencilMaskPlan RenderExecutor::planStencilMaskApplication(
        const RenderGraph &graph, CommandId groupId,
        const std::vector<RectI> &builtRects) {
        return plan::planStencilMaskApplication(graph, groupId, builtRects);
    }

    bool RenderExecutor::shouldUseDirectPath(const RenderGraph &graph,
                                             CommandId id,
                                             bool scratchCanvasEnabled,
                                             const PlanOptions &options) {
        return plan::shouldUseDirectPath(graph, id, scratchCanvasEnabled,
                                         options);
    }

    std::size_t RenderExecutor::computeLeafSignature(const RenderGraph &graph,
                                                     CommandId id) {
        return plan::computeLeafSignature(graph, id);
    }

    std::size_t RenderExecutor::computeOutputSignature(const RenderGraph &graph,
                                                       CommandId id) {
        return plan::computeOutputSignature(graph, id);
    }

    CommandCacheKey RenderExecutor::cacheKeyForCommand(const RenderGraph &graph,
                                                       CommandId id) {
        return plan::cacheKeyForCommand(graph, id);
    }

    void RenderExecutor::clearCache() {
        _texturePool.clear();
        _maskOps.clear();
        _drawBatch.reset();
        _softwareFallback.clearCache();
        _lastStats = {};
        _consecutiveEmptyFrames = 0;
        _lastEmptyWarnedMotion.clear();
        _lastEmptyWarnedClip.clear();
        _warnedMissingSources.clear();
    }

    struct RenderExecutor::GpuPass {
        RenderExecutor &executor;
        const RenderGraph &graph;
        iTVPTexture2D *targetTexture;
        std::int32_t targetWidth;
        std::int32_t targetHeight;
        draw_ops::TargetAlpha targetAlpha;
        std::vector<GpuCommandState> states;

        bool drawSource(const RenderCommand &cmd, const RenderSourceEntry &src,
                        iTVPTexture2D *dst, const RectI &clipRect,
                        const draw_ops::DrawStyle &style, bool local,
                        draw_ops::DrawBatch *batch = nullptr) {
            const RectI srcRect = src.effectiveSrcRect();
            const bool useQuad = cmd.meshType == MeshType::None ||
                (cmd.meshAsAffine() &&
                 graph.hasValidQuad(local ? cmd.localQuad : cmd.worldQuad));
            if(useQuad) {
                const auto &quad = local ? cmd.localQuad : cmd.worldQuad;
                if(!graph.hasValidQuad(quad)) {
                    return false;
                }
                const bool drawn = batch
                    ? batch->enqueueQuad(dst, clipRect, src.texture, srcRect,
                                         graph.sliceData(quad), style)
                    : draw_ops::drawQuad(dst, clipRect, src.texture, srcRect,
                                         graph.sliceData(quad), style);
                return drawn || !local;
            }
            if(cmd.meshType == MeshType::Grid ||
               cmd.meshType == MeshType::Bezier) {
                const auto &mesh = local ? cmd.localMesh : cmd.worldMesh;
                if(!graph.hasValidMesh(mesh, cmd.meshDivX, cmd.meshDivY)) {
                    return false;
                }
                const bool drawn = batch
                    ? batch->enqueueMesh(dst, clipRect, src.texture, srcRect,
                                         cmd.meshDivX, cmd.meshDivY,
                                         graph.sliceData(mesh), mesh.count,
                                         style)
                    : draw_ops::drawMesh(dst, clipRect, src.texture, srcRect,
                                         cmd.meshDivX, cmd.meshDivY,
                                         graph.sliceData(mesh), mesh.count,
                                         style);
                return drawn || !local;
            }
            return false;
        }

        void warnMissingSource(const RenderCommand &cmd,
                               const RenderSourceEntry *src) {
            if(!src || executor._warnedMissingSources.size() >= 32u ||
               !executor._warnedMissingSources.insert(src->key).second) {
                return;
            }
            if(auto logger = spdlog::get("plugin")) {
                logger->warn("emote.execute.source.miss path={} key={} "
                             "node={} size={}x{}",
                             graph.frame.motionPath, src->key,
                             cmd.flatNodeIndex, src->width, src->height);
            }
        }

        bool buildLeaf(const RenderCommand &cmd, GpuCommandState &state,
                       const RenderSourceEntry &src) {
            const std::int32_t width = cmd.clipRect.width();
            const std::int32_t height = cmd.clipRect.height();
            if(width <= 0 || height <= 0) {
                return false;
            }

            PooledTexture leaf = executor._texturePool.acquire(width, height);
            if(!leaf) {
                return false;
            }

            const RectI localClip{ 0, 0, width, height };
            if(!draw_ops::clear(leaf.texture(), localClip, 0x00000000u)) {
                return false;
            }

            // SourceCache already bakes packedColors into src.texture.
            draw_ops::DrawStyle style;
            style.blendMode = 0;
            style.opacity = 255;
            style.packedColor = 0xFF808080u;
            style.targetAlpha = draw_ops::TargetAlpha::Replace;
            style.xOffset = 0.0;
            style.yOffset = 0.0;
            style.opaqueCopy = true;
            if(!drawSource(cmd, src, leaf.texture(), localClip, style, true)) {
                return false;
            }

            state.leaf = std::move(leaf);
            state.leafBuilt = true;
            return true;
        }

        void applyGroupMasks(CommandId groupId, const RenderCommand &groupCmd,
                             iTVPTexture2D *composedTexture,
                             std::int32_t composedWidth,
                             std::int32_t composedHeight) {
            if(groupCmd.stencilMaskInputs.empty()) {
                return;
            }

            std::vector<RectI> builtRects(graph.commands.size());
            for(const CommandId maskId : groupCmd.stencilMaskInputs) {
                if(!maskId.valid() || maskId.value >= states.size()) {
                    continue;
                }
                if(states[maskId.value].outputTexture()) {
                    builtRects[maskId.value] = states[maskId.value].builtRect;
                }
            }

            const StencilMaskPlan maskPlan =
                plan::planStencilMaskApplication(graph, groupId, builtRects);
            if(maskPlan.steps.empty()) {
                return;
            }

            const MaskParams params{ kDefaultMaskThreshold,
                                     graph.frame.maskMode };
            if(maskPlan.useMultiUnion) {
                std::vector<MaskSurface> surfaces;
                surfaces.reserve(maskPlan.steps.size());
                for(const auto &step : maskPlan.steps) {
                    if(!step.maskCommand.valid() ||
                       step.maskCommand.value >= states.size()) {
                        continue;
                    }
                    const auto &maskState = states[step.maskCommand.value];
                    iTVPTexture2D *maskTex = maskState.outputTexture();
                    if(!maskTex) {
                        continue;
                    }
                    surfaces.push_back({ maskTex, step.dstX, step.dstY,
                                         maskState.outputWidth(),
                                         maskState.outputHeight(),
                                         step.maskOp });
                }
                if(!surfaces.empty()) {
                    executor._maskOps.applyUnionMasks(
                        composedTexture, groupCmd.clipRect.left,
                        groupCmd.clipRect.top, composedWidth, composedHeight,
                        surfaces, maskPlan.compositeFlags, params);
                }
                return;
            }

            for(const auto &step : maskPlan.steps) {
                if(!step.maskCommand.valid() ||
                   step.maskCommand.value >= states.size()) {
                    continue;
                }
                const auto &maskState = states[step.maskCommand.value];
                iTVPTexture2D *maskTex = maskState.outputTexture();
                if(!maskTex) {
                    continue;
                }
                executor._maskOps.applyMask(
                    composedTexture, composedWidth, composedHeight, step.dstX,
                    step.dstY, maskTex, maskState.outputWidth(),
                    maskState.outputHeight(), step.srcX, step.srcY, step.width,
                    step.height, step.maskOp, params);
            }
        }

        bool composeGroup(CommandId id, const RenderCommand &cmd,
                          GpuCommandState &state) {
            const std::int32_t width = cmd.clipRect.width();
            const std::int32_t height = cmd.clipRect.height();
            if(width <= 0 || height <= 0) {
                return false;
            }

            PooledTexture composed =
                executor._texturePool.acquire(width, height);
            if(!composed) {
                return false;
            }

            const RectI localClip{ 0, 0, width, height };
            if(!draw_ops::clear(composed.texture(), localClip, 0x00000000u)) {
                return false;
            }

            if(state.leafBuilt && state.leaf) {
                draw_ops::DrawStyle copyStyle;
                copyStyle.blendMode = 0;
                copyStyle.opacity = 255;
                copyStyle.packedColor = 0xFF808080u;
                copyStyle.targetAlpha = draw_ops::TargetAlpha::Replace;
                copyStyle.opaqueCopy = true;
                draw_ops::blit(composed.texture(), localClip, 0, 0,
                               state.leaf.texture(), localClip, copyStyle);
            }

            for(const CommandId childId : cmd.children) {
                const auto *childCmd = graph.command(childId);
                if(!childCmd || !childCmd->hasValidClip || childCmd->skipDraw) {
                    continue;
                }
                const int childOpacity = std::clamp(childCmd->opacity, 0, 255);
                if(childOpacity <= 0) {
                    continue;
                }
                const auto &childState = states[childId.value];
                iTVPTexture2D *childTex = childState.outputTexture();
                if(!childTex) {
                    continue;
                }

                const RectI childLocalRect{ 0, 0, childState.outputWidth(),
                                            childState.outputHeight() };
                draw_ops::DrawStyle childStyle;
                childStyle.blendMode = childCmd->blendMode;
                childStyle.opacity = childOpacity;
                childStyle.packedColor = 0xFF808080u;
                childStyle.targetAlpha = draw_ops::TargetAlpha::Straight;
                draw_ops::blit(composed.texture(), localClip,
                               childState.builtRect.left - cmd.clipRect.left,
                               childState.builtRect.top - cmd.clipRect.top,
                               childTex, childLocalRect, childStyle);
            }

            applyGroupMasks(id, cmd, composed.texture(), width, height);

            // Release the leaf surface once merged into the group surface.
            state.leaf.release();
            state.composed = std::move(composed);
            state.composedBuilt = true;
            return true;
        }

        bool buildCommand(CommandId id) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return false;
            }
            auto &state = states[id.value];
            if(state.executedDirect || state.leafBuilt || state.composedBuilt) {
                return true;
            }

            const bool useDirect = plan::shouldUseDirectPath(
                graph, id, true, executor._planOptions);
            if(!useDirect && (!cmd->hasValidClip || cmd->clipRect.empty())) {
                return false;
            }

            const auto *src = graph.source(cmd->source);
            const bool hasTexture = src && src->hasTexture();
            if(!hasTexture && cmd->children.empty()) {
                return false;
            }

            if(useDirect) {
                RectI directClip;
                bool hasViewportClip = false;
                if(!plan::computeViewportClip(*cmd, targetWidth, targetHeight,
                                              directClip, hasViewportClip)) {
                    return false;
                }
                state.executedDirect = true;
                state.builtRect = cmd->clipRect;
                return true;
            }

            if(hasTexture && !buildLeaf(*cmd, state, *src)) {
                return false;
            }
            state.builtRect = cmd->clipRect;

            bool hasBuiltDependencies = false;
            for(const CommandId childId : cmd->children) {
                hasBuiltDependencies =
                    buildCommand(childId) || hasBuiltDependencies;
            }
            for(const CommandId maskId : cmd->stencilMaskInputs) {
                hasBuiltDependencies =
                    buildCommand(maskId) || hasBuiltDependencies;
            }
            if(!hasBuiltDependencies) {
                return state.leafBuilt;
            }
            return composeGroup(id, *cmd, state);
        }

        void drawTopLevel(CommandId id) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return;
            }
            const int opacity = std::clamp(cmd->opacity, 0, 255);
            if(opacity <= 0) {
                ++executor._lastStats.skippedOpacity;
                return;
            }
            if(cmd->skipDraw) {
                ++executor._lastStats.skippedFlag;
                return;
            }

            RectI targetClip;
            bool hasViewportClip = false;
            if(!plan::computeViewportClip(*cmd, targetWidth, targetHeight,
                                          targetClip, hasViewportClip)) {
                ++executor._lastStats.skippedClipEmpty;
                return;
            }

            if(graph.frame.preview && cmd->previewOnlySkip) {
                ++executor._lastStats.skippedPreview;
                return;
            }
            const bool useDirect = plan::shouldUseDirectPath(
                graph, id, true, executor._planOptions);
            if(!useDirect) {
                // Flush pending target draws before offscreen FBO work.
                executor._drawBatch.flush();
            }
            if(!buildCommand(id)) {
                ++executor._lastStats.skippedBuildFail;
                return;
            }

            const auto &state = states[id.value];
            if(state.executedDirect) {
                const auto *src = graph.source(cmd->source);
                if(!src || !src->hasTexture()) {
                    ++executor._lastStats.skippedNoSource;
                    warnMissingSource(*cmd, src);
                    return;
                }
                draw_ops::DrawStyle style;
                style.blendMode = cmd->blendMode;
                style.opacity = opacity;
                style.packedColor = 0xFF808080u;
                style.targetAlpha = targetAlpha;
                style.xOffset = -0.5;
                style.yOffset = -0.5;
                style.opaqueCopy =
                    (cmd->blendMode & 0x0F) == 0 && opacity >= 255 &&
                    src->opaque;
                if(drawSource(*cmd, *src, targetTexture, targetClip, style,
                              false, &executor._drawBatch)) {
                    ++executor._lastStats.drawn;
                } else {
                    ++executor._lastStats.skippedMeshInvalid;
                }
                return;
            }

            iTVPTexture2D *outputTex = state.outputTexture();
            if(!outputTex) {
                ++executor._lastStats.skippedNoOutput;
                return;
            }
            const RectI localRect{ 0, 0, state.outputWidth(),
                                   state.outputHeight() };
            draw_ops::DrawStyle style;
            style.blendMode = cmd->blendMode;
            style.opacity = opacity;
            style.packedColor = 0xFF808080u;
            style.targetAlpha = targetAlpha;
            if(draw_ops::blit(targetTexture, targetClip, cmd->clipRect.left,
                              cmd->clipRect.top, outputTex, localRect, style)) {
                ++executor._lastStats.drawn;
            }
        }
    };

    bool RenderExecutor::render(const RenderGraph &graph,
                                RenderTarget &target) {
        _lastStats = {};
        if(target.shouldSkipRender()) {
            return true;
        }
        if(graph.empty()) {
            return false;
        }

        std::vector<CommandId> executionCommands;
        std::vector<bool> consumed;
        plan::collectExecutionCommands(graph, executionCommands, &consumed,
                                       _planOptions);
        _lastStats.topLevelCount = executionCommands.size();

        if(isSoftwareRenderActive()) {
            return executeSoftwarePath(graph, target, executionCommands,
                                       consumed);
        }
        return executeGpuPath(graph, target, executionCommands, consumed);
    }

    bool RenderExecutor::executeGpuPath(
        const RenderGraph &graph, RenderTarget &target,
        const std::vector<CommandId> &executionCommands,
        const std::vector<bool> &consumed) {
        iTVPTexture2D *targetTexture = nullptr;
        std::int32_t targetWidth = 0;
        std::int32_t targetHeight = 0;
        bool alphaOpAdd = false;
        bool needsClear = false;
        std::uint32_t clearColor = 0x00000000u;
        if(!target.prepareGpuTextureTarget(graph, targetTexture, targetWidth,
                                           targetHeight, alphaOpAdd, needsClear,
                                           clearColor) ||
           !targetTexture || targetWidth <= 0 || targetHeight <= 0) {
            return false;
        }

        if(needsClear) {
            draw_ops::clear(targetTexture, { 0, 0, targetWidth, targetHeight },
                            clearColor);
        }

        const draw_ops::TargetAlpha targetAlpha = alphaOpAdd
            ? draw_ops::TargetAlpha::Additive
            : draw_ops::TargetAlpha::Straight;

        _drawBatch.resetStats();
        GpuPass pass{ *this, graph, targetTexture, targetWidth, targetHeight,
                      targetAlpha, std::vector<GpuCommandState>(
                                       graph.commands.size()) };
        for(std::size_t i = 0; i < consumed.size(); ++i) {
            pass.states[i].consumedByParent = consumed[i];
        }
        for(const CommandId id : executionCommands) {
            pass.drawTopLevel(id);
        }
        _drawBatch.flush();
        _lastStats.drawBatches = _drawBatch.stats().submittedBatches;

        // Destroy per-frame RAII PooledTexture handles before trimming idle.
        pass.states.clear();
        _texturePool.trimIdle(kMaxIdlePooledTextures);

        reportEmptyFrames(graph, targetWidth, targetHeight);
        return target.finishGpuTextureTarget(graph, true);
    }

    bool RenderExecutor::executeSoftwarePath(
        const RenderGraph &graph, RenderTarget &target,
        const std::vector<CommandId> &executionCommands,
        const std::vector<bool> &consumed) {
        SoftwareFrameSchedule schedule;
        schedule.executionCommands = &executionCommands;
        schedule.consumed = &consumed;
        schedule.scratchCanvasEnabled = scratchCanvasEnvEnabled();
        schedule.allowDirectPath = _planOptions.allowDirectPath;
        schedule.enableCache = _planOptions.enableCache;

        SoftwareExecutionStats softwareStats;
        const bool ok = _softwareFallback.render(graph, target, schedule,
                                                 softwareStats);
        copySoftwareStats(softwareStats, _lastStats);
        return ok;
    }

    void RenderExecutor::reportEmptyFrames(const RenderGraph &graph,
                                           std::int32_t width,
                                           std::int32_t height) {
        constexpr std::uint32_t kEmptyDrawFrames = 60u;
        if(_lastStats.drawn > 0) {
            _consecutiveEmptyFrames = 0;
            return;
        }
        if(++_consecutiveEmptyFrames < kEmptyDrawFrames ||
           (_lastEmptyWarnedMotion == graph.frame.motionPath &&
            _lastEmptyWarnedClip == graph.frame.clipLabel)) {
            return;
        }
        _lastEmptyWarnedMotion = graph.frame.motionPath;
        _lastEmptyWarnedClip = graph.frame.clipLabel;
        if(auto logger = spdlog::get("plugin")) {
            logger->warn(
                "emote.execute.empty path={} clip={} frames={} items={} "
                "opacity0={} skipDraw={} clipEmpty={} preview={} buildFail={} "
                "noSource={} meshInvalid={} noOutput={} target={}x{} time={:.2f}",
                graph.frame.motionPath,
                graph.frame.clipLabel.empty() ? std::string("<none>")
                                              : graph.frame.clipLabel,
                _consecutiveEmptyFrames, _lastStats.topLevelCount,
                _lastStats.skippedOpacity, _lastStats.skippedFlag,
                _lastStats.skippedClipEmpty, _lastStats.skippedPreview,
                _lastStats.skippedBuildFail, _lastStats.skippedNoSource,
                _lastStats.skippedMeshInvalid, _lastStats.skippedNoOutput,
                width, height, graph.frame.evalTime);
        }
    }

} // namespace motion::render
