#include "SoftwareFallback.h"

#include "../RenderOps.h"
#include "../RenderTarget.h"

#include "BitmapIntf.h"
#include "LayerIntf.h"
#include "RenderManager.h"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <functional>
#include <vector>

namespace motion::render {

    bool isSoftwareRenderActive() noexcept {
        auto *mgr = TVPGetRenderManager();
        return mgr != nullptr && mgr->IsSoftware();
    }

    namespace {

        inline void hashCombine(std::size_t &seed, std::size_t value) noexcept {
            seed ^= value + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        }

        template <class... Values>
        void hashFields(std::size_t &seed, const Values &...values) noexcept {
            (hashCombine(seed, std::hash<Values>{}(values)), ...);
        }

        struct LocalMaskStep {
            CommandId maskCommand = CommandId::invalid();
            std::int32_t dstX = 0;
            std::int32_t dstY = 0;
            std::int32_t srcX = 0;
            std::int32_t srcY = 0;
            std::int32_t width = 0;
            std::int32_t height = 0;
            std::int32_t maskOp = 0;
        };

        struct LocalMaskPlan {
            bool useMultiUnion = false;
            std::int32_t compositeFlags = 0;
            std::vector<LocalMaskStep> steps;
        };

        struct ActiveMask {
            CommandId id;
            RectI rect;
            std::int32_t compositeFlags = 0;
        };

        // Keep mask planning local so SoftwareFallback does not include Plan.h.
        LocalMaskPlan buildMaskPlan(const RenderGraph &graph, CommandId groupId,
                                    const std::vector<RectI> &builtRects) {
            LocalMaskPlan plan;
            const auto *group = graph.command(groupId);
            if(!group) {
                return plan;
            }

            std::vector<ActiveMask> activeMasks;
            activeMasks.reserve(group->stencilMaskInputs.size());
            for(const CommandId maskId : group->stencilMaskInputs) {
                const auto *maskCmd = graph.command(maskId);
                if(!maskCmd || !maskCmd->hasValidClip || maskCmd->skipDraw) {
                    continue;
                }
                if(maskId.value >= builtRects.size()) {
                    continue;
                }
                const RectI &rect = builtRects[maskId.value];
                if(rect.empty()) {
                    continue;
                }
                activeMasks.push_back(
                    { maskId, rect, maskCmd->compositeFlags });
            }
            if(activeMasks.empty()) {
                return plan;
            }

            const std::int32_t compositeMaskOp = group->compositeFlags & 3;
            const bool isUnionComposite = (group->compositeFlags & 4) != 0 &&
                (compositeMaskOp == 1 || compositeMaskOp == 2);
            plan.compositeFlags = group->compositeFlags;

            if(isUnionComposite && activeMasks.size() == 1) {
                const auto &mask = activeMasks.front();
                plan.useMultiUnion = false;
                plan.steps.push_back({
                    mask.id,
                    0,
                    0,
                    group->clipRect.left - mask.rect.left,
                    group->clipRect.top - mask.rect.top,
                    group->clipRect.width(),
                    group->clipRect.height(),
                    compositeMaskOp,
                });
                return plan;
            }

            if(isUnionComposite) {
                plan.useMultiUnion = true;
                plan.steps.reserve(activeMasks.size());
                for(const auto &mask : activeMasks) {
                    plan.steps.push_back({
                        mask.id,
                        mask.rect.left,
                        mask.rect.top,
                        0,
                        0,
                        mask.rect.width(),
                        mask.rect.height(),
                        mask.compositeFlags,
                    });
                }
                return plan;
            }

            plan.useMultiUnion = false;
            plan.steps.reserve(activeMasks.size());
            for(const auto &mask : activeMasks) {
                plan.steps.push_back({
                    mask.id,
                    mask.rect.left - group->clipRect.left,
                    mask.rect.top - group->clipRect.top,
                    0,
                    0,
                    mask.rect.width(),
                    mask.rect.height(),
                    mask.compositeFlags & 3,
                });
            }
            return plan;
        }

        bool computeViewportClipLocal(const RenderCommand &cmd,
                                      int targetWidth, int targetHeight,
                                      RectI &outRect, bool &hasViewportClip) {
            hasViewportClip = false;
            if(cmd.hasViewport && cmd.viewport.right >= cmd.viewport.left &&
               cmd.viewport.bottom >= cmd.viewport.top) {
                const float clipLeft =
                    std::max(cmd.paintBox.left, std::floor(cmd.viewport.left));
                const float clipTop =
                    std::max(cmd.paintBox.top, std::floor(cmd.viewport.top));
                const float clipRight =
                    std::min(cmd.paintBox.right, std::ceil(cmd.viewport.right));
                const float clipBottom = std::min(
                    cmd.paintBox.bottom, std::ceil(cmd.viewport.bottom));
                if(clipLeft > clipRight || clipTop > clipBottom) {
                    return false;
                }
                const auto left = static_cast<std::int32_t>(clipLeft);
                const auto top = static_cast<std::int32_t>(clipTop);
                const auto width =
                    static_cast<std::int32_t>(clipRight - clipLeft);
                const auto height =
                    static_cast<std::int32_t>(clipBottom - clipTop);
                outRect = { left, top, left + width, top + height };
                hasViewportClip = true;
                return true;
            }

            outRect = { 0, 0, targetWidth, targetHeight };
            return true;
        }

        bool shouldUseDirectPathLocal(const RenderGraph &graph, CommandId id,
                                      bool scratchCanvasEnabled,
                                      bool allowDirectPath) {
            if(!allowDirectPath) {
                return false;
            }
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return false;
            }
            const bool hasChildren =
                !cmd->children.empty() || !cmd->stencilMaskInputs.empty();
            const unsigned lowNibble =
                static_cast<unsigned>(cmd->blendMode) & 0x0Fu;
            const bool directBlend = !graph.frame.clearEnabled &&
                !cmd->parent.valid() && (lowNibble == 0u || lowNibble > 5u);
            const bool localClipRequired =
                cmd->requiresLocalClip || cmd->computeRequiresLocalClip();
            const bool clipHandled = scratchCanvasEnabled || !localClipRequired;
            return directBlend && clipHandled && !hasChildren &&
                !cmd->skipDraw &&
                !(graph.frame.preview && cmd->previewOnlySkip) &&
                cmd->opacity > 0;
        }

        void collectFallbackCommands(const RenderGraph &graph,
                                     std::vector<CommandId> &outCommands,
                                     std::vector<bool> &outConsumed) {
            outCommands.clear();
            const std::size_t count = graph.commands.size();
            outConsumed.assign(count, false);

            for(std::size_t i = 0; i < count; ++i) {
                const auto &cmd = graph.commands[i];
                if(cmd.isPassThroughGroup()) {
                    continue;
                }
                for(const CommandId childId : cmd.children) {
                    if(childId.valid() && childId.value < count) {
                        outConsumed[childId.value] = true;
                    }
                }
            }

            outCommands.reserve(count);
            for(std::size_t i = 0; i < count; ++i) {
                const auto &cmd = graph.commands[i];
                if(cmd.alphaMaskOnly || cmd.hasEmptyAuthoredMask() ||
                   cmd.isPassThroughGroup() ||
                   (cmd.parent.valid() && outConsumed[i])) {
                    continue;
                }
                outCommands.push_back(
                    CommandId{ static_cast<std::uint32_t>(i) });
            }
        }

        std::size_t computeLeafSignatureLocal(const RenderGraph &graph,
                                              CommandId id) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return 0;
            }
            const auto *src = graph.source(cmd->source);
            const std::string emptyKey;
            const std::string &sourceKey = src ? src->key : emptyKey;

            std::size_t seed = 0x52474Cu;
            hashFields(seed, cmd->flatNodeIndex,
                       graph.stableScopeKey(cmd->scopedNode.scope),
                       cmd->scopedNode.node.value, sourceKey, cmd->hasOwnSource,
                       cmd->groupOnly, cmd->blendMode & 0x0F,
                       cmd->clipRect.width(), cmd->clipRect.height());
            for(const auto color : cmd->packedColors) {
                hashFields(seed, color);
            }
            if(const auto *quadPts = graph.sliceData(cmd->localQuad)) {
                for(std::uint32_t i = 0; i < cmd->localQuad.count; ++i) {
                    hashFields(seed, quadPts[i].x, quadPts[i].y);
                }
            }
            if(const auto *meshPts = graph.sliceData(cmd->localMesh)) {
                for(std::uint32_t i = 0; i < cmd->localMesh.count; ++i) {
                    hashFields(seed, meshPts[i].x, meshPts[i].y);
                }
            }
            return seed;
        }

        std::size_t computeOutputSignatureRecursive(
            const RenderGraph &graph, CommandId id,
            std::vector<bool> &visiting) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return 0;
            }
            if(visiting[id.value]) {
                return 0x9e3779b9u;
            }
            visiting[id.value] = true;

            std::size_t seed = computeLeafSignatureLocal(graph, id);
            hashFields(seed, cmd->opacity, cmd->compositeFlags, cmd->skipDraw,
                       cmd->groupOnly, cmd->parent.valid());
            if(const auto *parentCmd = graph.command(cmd->parent)) {
                hashFields(seed,
                           graph.stableScopeKey(parentCmd->scopedNode.scope),
                           parentCmd->scopedNode.node.value);
            }
            hashFields(seed, cmd->children.size(),
                       cmd->stencilMaskInputs.size());
            for(const CommandId childId : cmd->children) {
                hashCombine(
                    seed,
                    computeOutputSignatureRecursive(graph, childId, visiting));
            }
            for(const CommandId maskId : cmd->stencilMaskInputs) {
                hashCombine(
                    seed,
                    computeOutputSignatureRecursive(graph, maskId, visiting));
            }

            visiting[id.value] = false;
            return seed;
        }

        std::size_t computeOutputSignatureLocal(const RenderGraph &graph,
                                                CommandId id) {
            if(!graph.command(id)) {
                return 0;
            }
            std::vector<bool> visiting(graph.commands.size(), false);
            return computeOutputSignatureRecursive(graph, id, visiting);
        }

        tTJSNI_BaseLayer *prepareGraphScratchLayer(
            tTJSVariant &scratchWorkLayer, iTJSDispatch2 *scratchOwner,
            tTJSNI_BaseLayer *renderLayer, std::uint32_t clearColor,
            bool enabled) {
            if(!enabled) {
                return nullptr;
            }
            iTJSDispatch2 *scratchLayerObject =
                BitmapOps::ensurePrivateScratchLayer(scratchWorkLayer,
                                                     scratchOwner);
            tTJSNI_BaseLayer *scratchLayer =
                BitmapOps::resolveNativeLayer(scratchLayerObject);
            if(!scratchLayerObject || !scratchLayer ||
               !BitmapOps::prepareLayerForRender(
                   scratchLayer, static_cast<int>(renderLayer->GetWidth()),
                   static_cast<int>(renderLayer->GetHeight()), clearColor)) {
                return nullptr;
            }
            return scratchLayer;
        }

        bool prepareDrawTarget(tTJSNI_BaseLayer *drawTargetLayer,
                               tTJSNI_BaseLayer *graphScratchLayer,
                               tTJSNI_BaseLayer *renderLayer,
                               std::uint32_t clearColor) {
            if(graphScratchLayer) {
                return true;
            }
            return BitmapOps::prepareLayerForRender(
                drawTargetLayer, static_cast<int>(renderLayer->GetWidth()),
                static_cast<int>(renderLayer->GetHeight()), clearColor);
        }

        void copyGraphScratchLayer(tTJSNI_BaseLayer *renderLayer,
                                   tTJSNI_BaseLayer *graphScratchLayer) {
            if(!graphScratchLayer) {
                return;
            }
            const auto &targetClip = renderLayer->GetClip();
            if(targetClip.left != 0 || targetClip.top != 0 ||
               targetClip.right !=
                   static_cast<tjs_int>(renderLayer->GetWidth()) ||
               targetClip.bottom !=
                   static_cast<tjs_int>(renderLayer->GetHeight())) {
                renderLayer->ResetClip();
            }
            const RectI scratchRect{
                0, 0, static_cast<std::int32_t>(graphScratchLayer->GetWidth()),
                static_cast<std::int32_t>(graphScratchLayer->GetHeight()) };
            BitmapOps::copyLayerRect(renderLayer, 0, 0, graphScratchLayer,
                                     scratchRect);
        }

        void reportEmptyFrames(const RenderGraph &graph,
                               std::size_t topLevelCount,
                               const SoftwareExecutionStats &stats,
                               std::uint32_t &consecutiveEmptyFrames,
                               std::string &lastWarnedMotion,
                               std::string &lastWarnedClip,
                               tTJSNI_BaseLayer *renderLayer,
                               bool hasScratchLayer) {
            constexpr std::uint32_t kEmptyDrawFrames = 60u;
            if(stats.drawn > 0) {
                consecutiveEmptyFrames = 0;
            } else if(++consecutiveEmptyFrames >= kEmptyDrawFrames &&
                      (lastWarnedMotion != graph.frame.motionPath ||
                       lastWarnedClip != graph.frame.clipLabel)) {
                lastWarnedMotion = graph.frame.motionPath;
                lastWarnedClip = graph.frame.clipLabel;
                if(auto logger = spdlog::get("plugin")) {
                    logger->warn(
                        "emote.execute.empty path={} clip={} frames={} "
                        "items={} opacity0={} skipDraw={} clipEmpty={} "
                        "preview={} buildFail={} noSource={} meshInvalid={} "
                        "noOutput={} target={}x{} scratch={} time={:.2f}",
                        graph.frame.motionPath,
                        graph.frame.clipLabel.empty() ? std::string("<none>")
                                                      : graph.frame.clipLabel,
                        consecutiveEmptyFrames, topLevelCount,
                        stats.skippedOpacity, stats.skippedFlag,
                        stats.skippedClipEmpty, stats.skippedPreview,
                        stats.skippedBuildFail, stats.skippedNoSource,
                        stats.skippedMeshInvalid, stats.skippedNoOutput,
                        renderLayer->GetWidth(), renderLayer->GetHeight(),
                        hasScratchLayer ? 1 : 0, graph.frame.evalTime);
                }
            }
        }

    } // namespace

    struct SoftwareFallback::LayerPass {
        SoftwareFallback &owner;
        const RenderGraph &graph;
        iTJSDispatch2 *scratchOwner;
        tTJSNI_BaseLayer *drawTargetLayer;
        const bool scratchCanvasEnabled;
        const bool allowDirectPath;
        const bool cacheEnabled;
        const std::uint64_t generation;
        SoftwareExecutionStats &stats;
        bool targetLayerClipIsFull = true;
        bool outputCopyException = false;

        struct CachedOutput {
            CacheEntry *entry = nullptr;
            std::size_t leafSig = 0;
            std::size_t outputSig = 0;
        };

        static iTJSDispatch2 *chooseOutputLayerObject(const ExecState &state) {
            if(state.composedBuilt && state.composedLayer.Type() == tvtObject) {
                return state.composedLayer.AsObjectNoAddRef();
            }
            if(state.leafBuilt && state.leafLayer.Type() == tvtObject) {
                return state.leafLayer.AsObjectNoAddRef();
            }
            if(state.composedLayer.Type() == tvtObject) {
                return state.composedLayer.AsObjectNoAddRef();
            }
            return nullptr;
        }

        static iTJSDispatch2 *cachedOutputObject(const CacheEntry &entry) {
            if(entry.composedBuilt &&
               entry.composedLayer.Type() == tvtObject) {
                return entry.composedLayer.AsObjectNoAddRef();
            }
            if(entry.leafBuilt && entry.leafLayer.Type() == tvtObject) {
                return entry.leafLayer.AsObjectNoAddRef();
            }
            return nullptr;
        }

        bool drawQuadSource(const RenderCommand &cmd,
                            const RenderSourceEntry &src,
                            tTJSNI_BaseLayer *layer, int opacity, bool local,
                            bool opaqueFastCopy, float offset) {
            const RectI sourceRect{ 0, 0, src.width, src.height };
            const auto &quad = local ? cmd.localQuad : cmd.worldQuad;
            if(!graph.hasValidQuad(quad)) {
                return false;
            }
            const bool rendered = BitmapOps::drawAffineQuad(
                layer, graph.sliceData(quad), offset, offset,
                src.bitmap.get(), sourceRect, cmd.blendMode, opacity,
                opaqueFastCopy, graph.frame.clearEnabled, local);
            return rendered || !local;
        }

        bool drawMeshSource(const RenderCommand &cmd,
                            const RenderSourceEntry &src,
                            tTJSNI_BaseLayer *layer, int opacity, bool local,
                            bool opaqueFastCopy, float offset) {
            if(cmd.meshType != MeshType::Grid &&
               cmd.meshType != MeshType::Bezier) {
                return false;
            }
            const RectI sourceRect{ 0, 0, src.width, src.height };
            const auto &mesh = local ? cmd.localMesh : cmd.worldMesh;
            if(!graph.hasValidMesh(mesh, cmd.meshDivX, cmd.meshDivY)) {
                return false;
            }
            auto *meshSource = src.meshImage ? src.meshImage : src.bitmap.get();
            const bool rendered = BitmapOps::drawMeshGrid(
                layer, graph.sliceData(mesh), mesh.count, cmd.meshDivX,
                cmd.meshDivY, offset, offset, meshSource, sourceRect,
                cmd.blendMode, opacity, opaqueFastCopy,
                graph.frame.clearEnabled, local);
            return rendered || !local;
        }

        bool drawSource(const RenderCommand &cmd, const RenderSourceEntry &src,
                        tTJSNI_BaseLayer *layer, int opacity, bool local) {
            const bool opaqueFastCopy = !local && (cmd.blendMode & 0x0F) == 0 &&
                opacity >= 255 && (src.opaque || src.bitmap->IsOpaque());
            const float offset = local ? 0.0f : -0.5f;
            if(cmd.meshType == MeshType::None || cmd.meshAsAffine()) {
                return drawQuadSource(cmd, src, layer, opacity, local,
                                      opaqueFastCopy, offset);
            }
            return drawMeshSource(cmd, src, layer, opacity, local,
                                  opaqueFastCopy, offset);
        }

        bool renderLeaf(const RenderCommand &cmd, ExecState &state,
                        const RenderSourceEntry &src) {
            iTJSDispatch2 *leafObj = BitmapOps::ensurePrivateScratchLayer(
                state.leafLayer, scratchOwner);
            auto *leafLayer = BitmapOps::resolveNativeLayer(leafObj);

            const int width = cmd.clipRect.width();
            const int height = cmd.clipRect.height();
            return leafObj && leafLayer && width > 0 && height > 0 &&
                BitmapOps::prepareLayerForRender(leafLayer, width, height,
                                                 0x00000000u) &&
                drawSource(cmd, src, leafLayer, 255, true);
        }

        std::vector<RectI> buildMaskBuiltRects(const RenderCommand &groupCmd) {
            const auto cmdCount = graph.commands.size();
            std::vector<RectI> builtRects(cmdCount);
            for(const CommandId maskId : groupCmd.stencilMaskInputs) {
                if(maskId.valid() && maskId.value < cmdCount) {
                    auto *maskObj = chooseOutputLayerObject(
                        owner._execStates[maskId.value]);
                    auto *maskLayer = BitmapOps::resolveNativeLayer(maskObj);
                    if(maskObj && maskLayer && maskLayer->GetMainImage()) {
                        builtRects[maskId.value] =
                            owner._execStates[maskId.value].builtRect;
                    }
                }
            }
            return builtRects;
        }

        void applyMultiUnionMasks(const LocalMaskPlan &plan,
                                  const RenderCommand &groupCmd,
                                  iTJSDispatch2 *composedLayerObject) {
            std::vector<BitmapOps::CompositeMaskSurface> surfaces;
            surfaces.reserve(plan.steps.size());
            for(const auto &step : plan.steps) {
                auto *maskObj = chooseOutputLayerObject(
                    owner._execStates[step.maskCommand.value]);
                const auto *maskCmd = graph.command(step.maskCommand);
                if(!maskObj || !maskCmd) {
                    continue;
                }
                surfaces.push_back({
                    maskObj,
                    step.dstX,
                    step.dstY,
                    step.width,
                    step.height,
                    step.maskOp,
                    maskCmd->flatNodeIndex,
                });
            }
            if(!surfaces.empty()) {
                BitmapOps::applyCompositeMasks(
                    composedLayerObject, groupCmd.clipRect.left,
                    groupCmd.clipRect.top, groupCmd.clipRect.width(),
                    groupCmd.clipRect.height(), surfaces, 64,
                    graph.frame.maskMode, plan.compositeFlags,
                    graph.frame.motionPath, graph.frame.evalTime,
                    groupCmd.flatNodeIndex);
            }
        }

        void applySingleMasks(const LocalMaskPlan &plan,
                              const RenderCommand &groupCmd,
                              iTJSDispatch2 *composedLayerObject) {
            for(const auto &step : plan.steps) {
                auto *maskObj = chooseOutputLayerObject(
                    owner._execStates[step.maskCommand.value]);
                const auto *maskCmd = graph.command(step.maskCommand);
                if(!maskObj || !maskCmd) {
                    continue;
                }
                BitmapOps::applyAlphaMask(
                    composedLayerObject, step.dstX, step.dstY, maskObj,
                    step.srcX, step.srcY, step.width, step.height, 64,
                    graph.frame.maskMode, step.maskOp, graph.frame.motionPath,
                    graph.frame.evalTime, groupCmd.flatNodeIndex,
                    maskCmd->flatNodeIndex);
            }
        }

        void applyGroupStencilMasks(CommandId groupId,
                                    iTJSDispatch2 *composedLayerObject) {
            const auto *groupCmd = graph.command(groupId);
            if(!groupCmd || !composedLayerObject ||
               groupCmd->stencilMaskInputs.empty()) {
                return;
            }
            const std::vector<RectI> builtRects =
                buildMaskBuiltRects(*groupCmd);
            const LocalMaskPlan plan =
                buildMaskPlan(graph, groupId, builtRects);
            if(plan.steps.empty()) {
                return;
            }

            if(plan.useMultiUnion) {
                applyMultiUnionMasks(plan, *groupCmd, composedLayerObject);
                return;
            }
            applySingleMasks(plan, *groupCmd, composedLayerObject);
        }

        bool tryRestoreComposedOutput(ExecState &state,
                                      const RenderCommand &cmd,
                                      const CachedOutput &cache,
                                      CacheEntry &entry) {
            if(!(entry.outputValid &&
                 entry.outputSignature == cache.outputSig)) {
                return false;
            }
            iTJSDispatch2 *cachedObj = cachedOutputObject(entry);
            if(cachedObj && BitmapOps::resolveNativeLayer(cachedObj)) {
                state.leafBuilt = entry.leafBuilt;
                state.composedBuilt = entry.composedBuilt;
                state.builtRect = cmd.clipRect;
                ++stats.outputCacheHits;
                return true;
            }
            entry.outputValid = false;
            return false;
        }

        bool tryRestoreLeafOutput(ExecState &state, const RenderCommand &cmd,
                                  const CachedOutput &cache,
                                  const CacheEntry &entry) {
            state.leafBuilt = entry.leafValid &&
                entry.leafSignature == cache.leafSig &&
                state.leafLayer.Type() == tvtObject &&
                BitmapOps::resolveNativeLayer(
                                  state.leafLayer.AsObjectNoAddRef());
            if(state.leafBuilt) {
                state.builtRect = cmd.clipRect;
                ++stats.leafCacheHits;
                return true;
            }
            return false;
        }

        bool restoreOutput(CommandId id, const RenderCommand &cmd,
                           ExecState &state, CachedOutput &cache) {
            if(!cacheEnabled) {
                return false;
            }
            const CacheKey key{ graph.stableScopeKey(cmd.scopedNode.scope),
                                cmd.scopedNode.node.value };
            if(!key.valid()) {
                return false;
            }
            auto &entry = owner._outputCache[key];
            cache.entry = &entry;
            entry.lastUseGeneration = generation;
            state.leafLayer = entry.leafLayer;
            state.composedLayer = entry.composedLayer;
            const bool hasChildren =
                !cmd.children.empty() || !cmd.stencilMaskInputs.empty();
            cache.leafSig = computeLeafSignatureLocal(graph, id);
            cache.outputSig = hasChildren
                ? computeOutputSignatureLocal(graph, id)
                : cache.leafSig;
            if(tryRestoreComposedOutput(state, cmd, cache, entry)) {
                return true;
            }
            if(tryRestoreLeafOutput(state, cmd, cache, entry)) {
                return !hasChildren;
            }
            return false;
        }

        void publishOutput(const CachedOutput &cache, const ExecState &state) {
            if(cache.entry != nullptr) {
                cache.entry->leafLayer = state.leafLayer;
                cache.entry->composedLayer = state.composedLayer;
                cache.entry->leafSignature = cache.leafSig;
                cache.entry->outputSignature = cache.outputSig;
                cache.entry->leafBuilt = state.leafBuilt;
                cache.entry->composedBuilt = state.composedBuilt;
                cache.entry->leafValid = state.leafBuilt;
                cache.entry->outputValid =
                    state.leafBuilt || state.composedBuilt;
                cache.entry->lastUseGeneration = generation;
            }
        }

        bool copyLeafIntoComposed(const ExecState &state,
                                  tTJSNI_BaseLayer *composedLayer,
                                  int clipWidth, int clipHeight) {
            if(!state.leafBuilt) {
                return true;
            }
            auto *leafLayer = BitmapOps::resolveNativeLayer(
                state.leafLayer.Type() == tvtObject
                    ? state.leafLayer.AsObjectNoAddRef()
                    : nullptr);
            if(!leafLayer) {
                return false;
            }
            const RectI localRect{ 0, 0, clipWidth, clipHeight };
            BitmapOps::copyLayerRect(composedLayer, 0, 0, leafLayer, localRect);
            return true;
        }

        void composeChildren(const RenderCommand &cmd,
                             tTJSNI_BaseLayer *composedLayer) {
            for(const CommandId childId : cmd.children) {
                const auto *childCmd = graph.command(childId);
                if(!childCmd || !childCmd->hasValidClip || childCmd->skipDraw) {
                    continue;
                }
                const auto &childState = owner._execStates[childId.value];
                auto *childObj = chooseOutputLayerObject(childState);
                auto *childLayer = BitmapOps::resolveNativeLayer(childObj);
                if(!childObj || !childLayer) {
                    continue;
                }
                const int childOpacity = std::clamp(childCmd->opacity, 0, 255);
                if(childOpacity <= 0) {
                    continue;
                }
                const RectI childLocalRect{ 0, 0, childCmd->clipRect.width(),
                                            childCmd->clipRect.height() };
                BitmapOps::operateLayerRect(
                    composedLayer,
                    childState.builtRect.left - cmd.clipRect.left,
                    childState.builtRect.top - cmd.clipRect.top, childLayer,
                    childLocalRect, childCmd->blendMode, childOpacity);
            }
        }

        bool composeGroup(CommandId id, const RenderCommand &cmd,
                          ExecState &state) {
            iTJSDispatch2 *composedObj = BitmapOps::ensurePrivateScratchLayer(
                state.composedLayer, scratchOwner);
            auto *composedLayer = BitmapOps::resolveNativeLayer(composedObj);
            if(!composedObj || !composedLayer) {
                return false;
            }

            const int clipWidth = cmd.clipRect.width();
            const int clipHeight = cmd.clipRect.height();
            if(!BitmapOps::prepareLayerForRender(composedLayer, clipWidth,
                                                 clipHeight, 0x00000000u)) {
                return false;
            }

            if(!copyLeafIntoComposed(state, composedLayer, clipWidth,
                                     clipHeight)) {
                return false;
            }
            composeChildren(cmd, composedLayer);

            applyGroupStencilMasks(id, composedObj);

            state.composedBuilt = true;
            return true;
        }

        bool prepareBuildInputs(bool useDirect, const RenderCommand &cmd,
                                const RenderSourceEntry *&src,
                                bool &hasSourceBitmap) {
            if(!useDirect && (!cmd.hasValidClip || cmd.clipRect.empty())) {
                return false;
            }
            src = graph.source(cmd.source);
            hasSourceBitmap = src && src->hasBitmap();
            if(!hasSourceBitmap && cmd.children.empty()) {
                return false;
            }
            return true;
        }

        bool executeDirectBuild(const RenderCommand &cmd, ExecState &state) {
            RectI directClip;
            bool hasViewportClip = false;
            if(!computeViewportClipLocal(
                   cmd, static_cast<int>(drawTargetLayer->GetWidth()),
                   static_cast<int>(drawTargetLayer->GetHeight()), directClip,
                   hasViewportClip)) {
                return false;
            }
            state.executedDirect = true;
            state.builtRect = cmd.clipRect;
            return true;
        }

        bool ensureLeafBuilt(const RenderCommand &cmd, ExecState &state,
                             const RenderSourceEntry *src,
                             bool hasSourceBitmap) {
            if(!hasSourceBitmap) {
                state.leafBuilt = false;
                return true;
            }
            if(!state.leafBuilt) {
                if(!renderLeaf(cmd, state, *src)) {
                    return false;
                }
                state.leafBuilt = true;
            }
            return true;
        }

        bool buildDependencyOutputs(const RenderCommand &cmd) {
            bool hasBuiltChildren = false;
            for(const CommandId childId : cmd.children) {
                hasBuiltChildren =
                    buildCommandOutput(childId) || hasBuiltChildren;
            }
            for(const CommandId maskId : cmd.stencilMaskInputs) {
                hasBuiltChildren =
                    buildCommandOutput(maskId) || hasBuiltChildren;
            }
            return hasBuiltChildren;
        }

        void retainLeafWithoutChildren(const CachedOutput &cache,
                                       const ExecState &state) {
            // Keep the leaf scratch layer for reuse while marking signatures
            // invalid so dynamic sources redraw next frame.
            if(cache.entry != nullptr) {
                cache.entry->leafLayer = state.leafLayer;
                cache.entry->leafValid = false;
                cache.entry->outputValid = false;
                cache.entry->lastUseGeneration = generation;
            }
        }

        bool buildCommandOutput(CommandId id) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return false;
            }
            auto &state = owner._execStates[id.value];
            if(state.executedDirect || state.leafBuilt || state.composedBuilt) {
                return true;
            }

            CachedOutput cache;
            if(restoreOutput(id, *cmd, state, cache)) {
                return true;
            }
            state.composedBuilt = false;
            const bool useDirect = shouldUseDirectPathLocal(
                graph, id, scratchCanvasEnabled, allowDirectPath);
            const RenderSourceEntry *src = nullptr;
            bool hasSourceBitmap = false;
            if(!prepareBuildInputs(useDirect, *cmd, src, hasSourceBitmap)) {
                return false;
            }

            if(useDirect) {
                return executeDirectBuild(*cmd, state);
            }
            if(!ensureLeafBuilt(*cmd, state, src, hasSourceBitmap)) {
                return false;
            }
            state.builtRect = cmd->clipRect;

            if(!buildDependencyOutputs(*cmd)) {
                retainLeafWithoutChildren(cache, state);
                return true;
            }

            if(!composeGroup(id, *cmd, state)) {
                return false;
            }
            publishOutput(cache, state);
            return true;
        }

        void drawDirect(const RenderCommand &cmd, int opacity) {
            const auto *src = graph.source(cmd.source);
            if(!src || !src->hasBitmap()) {
                ++stats.skippedNoSource;
                if(src && owner._warnedMissingSources.size() < 32 &&
                   owner._warnedMissingSources.insert(src->key).second) {
                    if(auto logger = spdlog::get("plugin")) {
                        logger->warn("emote.execute.source.miss path={} key={} "
                                     "node={} size={}x{}",
                                     graph.frame.motionPath, src->key,
                                     cmd.flatNodeIndex, src->width,
                                     src->height);
                    }
                }
                return;
            }

            if(drawSource(cmd, *src, drawTargetLayer, opacity, false)) {
                ++stats.drawn;
            } else {
                ++stats.skippedMeshInvalid;
            }
        }

        void applyScratchClip(bool useScratchLayer, const RectI &targetClip,
                              bool hasViewportClip) {
            if(!useScratchLayer) {
                return;
            }
            if(hasViewportClip) {
                drawTargetLayer->SetClip(targetClip.left, targetClip.top,
                                         targetClip.width(),
                                         targetClip.height());
                targetLayerClipIsFull = false;
            } else if(!targetLayerClipIsFull) {
                drawTargetLayer->ResetClip();
                targetLayerClipIsFull = true;
            }
        }

        void emitBuiltCommand(CommandId cmdId, const RenderCommand &cmd,
                              int opacity) {
            const auto &state = owner._execStates[cmdId.value];
            try {
                if(state.executedDirect) {
                    drawDirect(cmd, opacity);
                    return;
                }
                auto *outputObj = chooseOutputLayerObject(state);
                auto *outputLayer = BitmapOps::resolveNativeLayer(outputObj);
                if(!outputObj || !outputLayer) {
                    ++stats.skippedNoOutput;
                    return;
                }

                const RectI localRect{ 0, 0, cmd.clipRect.width(),
                                       cmd.clipRect.height() };
                BitmapOps::operateLayerRect(drawTargetLayer, cmd.clipRect.left,
                                            cmd.clipRect.top, outputLayer,
                                            localRect, cmd.blendMode, opacity);
                ++stats.drawn;
            } catch(const eTJS &error) {
                outputCopyException = true;
                if(auto logger = spdlog::get("plugin")) {
                    logger->error("emote.execute copy failed node={} error={}",
                                  cmd.flatNodeIndex,
                                  error.getMessage().AsStdString());
                }
            } catch(const std::exception &error) {
                outputCopyException = true;
                if(auto logger = spdlog::get("plugin")) {
                    logger->error("emote.execute copy failed node={} error={}",
                                  cmd.flatNodeIndex, error.what());
                }
            } catch(...) {
                outputCopyException = true;
                if(auto logger = spdlog::get("plugin")) {
                    logger->error(
                        "emote.execute copy failed node={} error=unknown",
                        cmd.flatNodeIndex);
                }
            }
        }

        void drawCommand(CommandId cmdId, bool useScratchLayer) {
            const auto *cmd = graph.command(cmdId);
            if(!cmd) {
                return;
            }

            const int opacity = std::clamp(cmd->opacity, 0, 255);
            if(opacity <= 0) {
                ++stats.skippedOpacity;
                return;
            }
            if(cmd->skipDraw) {
                ++stats.skippedFlag;
                return;
            }

            RectI targetClip;
            bool hasViewportClip = false;
            if(!computeViewportClipLocal(
                   *cmd, static_cast<int>(drawTargetLayer->GetWidth()),
                   static_cast<int>(drawTargetLayer->GetHeight()), targetClip,
                   hasViewportClip)) {
                ++stats.skippedClipEmpty;
                return;
            }
            applyScratchClip(useScratchLayer, targetClip, hasViewportClip);

            if(graph.frame.preview && cmd->previewOnlySkip) {
                ++stats.skippedPreview;
                return;
            }
            if(!buildCommandOutput(cmdId)) {
                ++stats.skippedBuildFail;
                return;
            }
            emitBuiltCommand(cmdId, *cmd, opacity);
        }
    };

    void SoftwareFallback::clearCache() {
        _outputCache.clear();
        _cacheGeneration = 0;
        _scratchWorkLayer.Clear();
        _execStates.clear();
        _consecutiveEmptyFrames = 0;
        _lastEmptyWarnedMotion.clear();
        _lastEmptyWarnedClip.clear();
        _warnedMissingSources.clear();
    }

    void SoftwareFallback::gcOutputCache() {
        if(_cacheGeneration == 0 || (_cacheGeneration % 120u) != 0u) {
            return;
        }
        for(auto it = _outputCache.begin(); it != _outputCache.end();) {
            if(it->second.lastUseGeneration + 240u < _cacheGeneration) {
                it = _outputCache.erase(it);
            } else {
                ++it;
            }
        }
        while(_outputCache.size() > 512u) {
            auto oldest = _outputCache.begin();
            for(auto it = std::next(_outputCache.begin());
                it != _outputCache.end(); ++it) {
                if(it->second.lastUseGeneration <
                   oldest->second.lastUseGeneration) {
                    oldest = it;
                }
            }
            _outputCache.erase(oldest);
        }
    }

    bool SoftwareFallback::render(const RenderGraph &graph,
                                  RenderTarget &target,
                                  const SoftwareFrameSchedule &schedule,
                                  SoftwareExecutionStats &outStats) {
        outStats = {};
        iTJSDispatch2 *renderLayerObject = nullptr;
        tTJSNI_BaseLayer *renderLayer = nullptr;
        if(!target.prepareLayerTarget(graph, renderLayerObject, renderLayer) ||
           !renderLayer) {
            return false;
        }

        iTJSDispatch2 *scratchOwner = target.scratchOwner();
        if(!scratchOwner) {
            scratchOwner = BitmapOps::resolveMainWindowOwner();
        }

        tTJSNI_BaseLayer *graphScratchLayer = prepareGraphScratchLayer(
            _scratchWorkLayer, scratchOwner, renderLayer, graph.frame.clearColor,
            schedule.scratchCanvasEnabled);

        tTJSNI_BaseLayer *drawTargetLayer =
            graphScratchLayer ? graphScratchLayer : renderLayer;
        if(!prepareDrawTarget(drawTargetLayer, graphScratchLayer, renderLayer,
                              graph.frame.clearColor)) {
            return false;
        }

        const std::size_t cmdCount = graph.commands.size();
        _execStates.assign(cmdCount, ExecState{});

        std::vector<CommandId> fallbackCommands;
        std::vector<bool> fallbackConsumed;
        const std::vector<CommandId> *executionCommands =
            schedule.executionCommands;
        const std::vector<bool> *consumed = schedule.consumed;
        if(!executionCommands) {
            collectFallbackCommands(graph, fallbackCommands, fallbackConsumed);
            executionCommands = &fallbackCommands;
            consumed = &fallbackConsumed;
        }

        if(consumed && consumed->size() == cmdCount) {
            for(std::size_t i = 0; i < cmdCount; ++i) {
                _execStates[i].consumedByParent = (*consumed)[i];
            }
        }

        const bool cacheEnabled =
            schedule.enableCache && graph.frame.emoteLike && cmdCount > 0;
        const std::uint64_t generation = cacheEnabled ? ++_cacheGeneration : 0u;

        LayerPass pass{ *this,
                        graph,
                        scratchOwner,
                        drawTargetLayer,
                        schedule.scratchCanvasEnabled,
                        schedule.allowDirectPath,
                        cacheEnabled,
                        generation,
                        outStats };
        for(const CommandId id : *executionCommands) {
            pass.drawCommand(id, graphScratchLayer != nullptr);
        }

        reportEmptyFrames(graph, executionCommands->size(), outStats,
                          _consecutiveEmptyFrames, _lastEmptyWarnedMotion,
                          _lastEmptyWarnedClip, renderLayer,
                          graphScratchLayer != nullptr);
        copyGraphScratchLayer(renderLayer, graphScratchLayer);

        gcOutputCache();
        return target.finishLayerTarget(graph, !pass.outputCopyException);
    }

} // namespace motion::render
