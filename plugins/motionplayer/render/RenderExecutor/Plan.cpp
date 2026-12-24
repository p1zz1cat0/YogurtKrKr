#include "Plan.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

namespace motion::render::plan {

    namespace {

        constexpr bool directPathClipIsHandled(bool scratchCanvasEnabled,
                                               bool requiresLocalClip) {
            return scratchCanvasEnabled || !requiresLocalClip;
        }

        inline void hashCombine(std::size_t &seed, std::size_t value) noexcept {
            seed ^= value + 0x9e3779b9u + (seed << 6) + (seed >> 2);
        }

        template <class... Values>
        void hashFields(std::size_t &seed, const Values &...values) noexcept {
            (hashCombine(seed, std::hash<Values>{}(values)), ...);
        }

        struct ActiveStencilMask {
            CommandId id;
            RectI rect;
            std::int32_t compositeFlags = 0;
        };

        std::vector<ActiveStencilMask> collectActiveStencilMasks(
            const RenderGraph &graph, const RenderCommand &group,
            const std::vector<RectI> &builtRects) {
            std::vector<ActiveStencilMask> activeMasks;
            activeMasks.reserve(group.stencilMaskInputs.size());
            for(const CommandId maskId : group.stencilMaskInputs) {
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
            return activeMasks;
        }

        void appendSingleUnionMaskStep(StencilMaskPlan &plan,
                                       const RenderCommand &group,
                                       const ActiveStencilMask &mask,
                                       std::int32_t clipWidth,
                                       std::int32_t clipHeight,
                                       std::int32_t compositeMaskOp) {
            // Apply a single union mask across the full group clipRect so
            // pixels outside the mask surface bounds are also cleared.
            plan.useMultiUnion = false;
            plan.compositeFlags = group.compositeFlags;
            plan.steps.push_back({
                mask.id,
                0,
                0,
                group.clipRect.left - mask.rect.left,
                group.clipRect.top - mask.rect.top,
                clipWidth,
                clipHeight,
                compositeMaskOp,
            });
        }

        void appendMultiUnionMaskSteps(
            StencilMaskPlan &plan, const RenderCommand &group,
            const std::vector<ActiveStencilMask> &activeMasks) {
            plan.useMultiUnion = true;
            plan.compositeFlags = group.compositeFlags;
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
        }

        void appendOffsetMaskSteps(
            StencilMaskPlan &plan, const RenderCommand &group,
            const std::vector<ActiveStencilMask> &activeMasks) {
            plan.useMultiUnion = false;
            plan.compositeFlags = group.compositeFlags;
            plan.steps.reserve(activeMasks.size());
            for(const auto &mask : activeMasks) {
                plan.steps.push_back({
                    mask.id,
                    mask.rect.left - group.clipRect.left,
                    mask.rect.top - group.clipRect.top,
                    0,
                    0,
                    mask.rect.width(),
                    mask.rect.height(),
                    mask.compositeFlags & 3,
                });
            }
        }

        std::size_t
        computeOutputSignatureRecursive(const RenderGraph &graph, CommandId id,
                                        std::vector<bool> &visiting) {
            const auto *cmd = graph.command(id);
            if(!cmd) {
                return 0;
            }
            if(visiting[id.value]) {
                return 0x9e3779b9u;
            }
            visiting[id.value] = true;

            std::size_t seed = computeLeafSignature(graph, id);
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

    } // namespace

    void collectExecutionCommands(const RenderGraph &graph,
                                  std::vector<CommandId> &outCommands,
                                  std::vector<bool> *outConsumed,
                                  const PlanOptions &options) {
        outCommands.clear();
        const std::size_t count = graph.commands.size();
        std::vector<bool> consumed(count, false);

        for(std::size_t i = 0; i < count; ++i) {
            const auto &cmd = graph.commands[i];
            if(options.foldPassThroughGroups && cmd.isPassThroughGroup()) {
                continue;
            }
            for(const CommandId childId : cmd.children) {
                if(childId.valid() && childId.value < count) {
                    consumed[childId.value] = true;
                }
            }
            // Mask input commands are never marked consumed because they also
            // draw visibly in the main list.
        }

        outCommands.reserve(count);
        for(std::size_t i = 0; i < count; ++i) {
            const auto &cmd = graph.commands[i];
            if(cmd.alphaMaskOnly || cmd.hasEmptyAuthoredMask() ||
               (options.foldPassThroughGroups && cmd.isPassThroughGroup()) ||
               (cmd.parent.valid() && consumed[i])) {
                continue;
            }
            outCommands.push_back(CommandId{ static_cast<std::uint32_t>(i) });
        }

        if(outConsumed) {
            *outConsumed = std::move(consumed);
        }
    }

    StencilMaskPlan planStencilMaskApplication(
        const RenderGraph &graph, CommandId groupId,
        const std::vector<RectI> &builtRects) {
        StencilMaskPlan plan;
        const auto *group = graph.command(groupId);
        if(!group) {
            return plan;
        }

        const std::vector<ActiveStencilMask> activeMasks =
            collectActiveStencilMasks(graph, *group, builtRects);
        if(activeMasks.empty()) {
            return plan;
        }

        const std::int32_t clipWidth = group->clipRect.width();
        const std::int32_t clipHeight = group->clipRect.height();
        const std::int32_t compositeMaskOp = group->compositeFlags & 3;
        const bool isUnionComposite = (group->compositeFlags & 4) != 0 &&
            (compositeMaskOp == 1 || compositeMaskOp == 2);

        if(isUnionComposite) {
            if(activeMasks.size() == 1) {
                appendSingleUnionMaskStep(plan, *group, activeMasks.front(),
                                          clipWidth, clipHeight,
                                          compositeMaskOp);
            } else {
                appendMultiUnionMaskSteps(plan, *group, activeMasks);
            }
            return plan;
        }

        appendOffsetMaskSteps(plan, *group, activeMasks);
        return plan;
    }

    bool shouldUseDirectPath(const RenderGraph &graph, CommandId id,
                             bool scratchCanvasEnabled,
                             const PlanOptions &options) {
        if(!options.allowDirectPath) {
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
        return directBlend &&
            directPathClipIsHandled(scratchCanvasEnabled, localClipRequired) &&
            !hasChildren && !cmd->skipDraw &&
            !(graph.frame.preview && cmd->previewOnlySkip) && cmd->opacity > 0;
    }

    bool computeViewportClip(const RenderCommand &cmd, std::int32_t targetWidth,
                             std::int32_t targetHeight, RectI &outRect,
                             bool &hasViewportClip) {
        hasViewportClip = false;
        if(cmd.hasViewport && cmd.viewport.right >= cmd.viewport.left &&
           cmd.viewport.bottom >= cmd.viewport.top) {
            const float clipLeft =
                std::max(cmd.paintBox.left, std::floor(cmd.viewport.left));
            const float clipTop =
                std::max(cmd.paintBox.top, std::floor(cmd.viewport.top));
            const float clipRight =
                std::min(cmd.paintBox.right, std::ceil(cmd.viewport.right));
            const float clipBottom =
                std::min(cmd.paintBox.bottom, std::ceil(cmd.viewport.bottom));
            if(clipLeft > clipRight || clipTop > clipBottom) {
                return false;
            }
            const auto left = static_cast<std::int32_t>(clipLeft);
            const auto top = static_cast<std::int32_t>(clipTop);
            const auto width = static_cast<std::int32_t>(clipRight - clipLeft);
            const auto height = static_cast<std::int32_t>(clipBottom - clipTop);
            outRect = { left, top, left + width, top + height };
            hasViewportClip = true;
            return true;
        }

        outRect = { 0, 0, targetWidth, targetHeight };
        return true;
    }

    std::size_t computeLeafSignature(const RenderGraph &graph, CommandId id) {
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
                   cmd->groupOnly, cmd->blendMode & 0x0F, cmd->clipRect.width(),
                   cmd->clipRect.height());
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

    std::size_t computeOutputSignature(const RenderGraph &graph, CommandId id) {
        if(!graph.command(id)) {
            return 0;
        }
        std::vector<bool> visiting(graph.commands.size(), false);
        return computeOutputSignatureRecursive(graph, id, visiting);
    }

    CommandCacheKey cacheKeyForCommand(const RenderGraph &graph, CommandId id) {
        const auto *cmd = graph.command(id);
        if(!cmd) {
            return {};
        }
        return { graph.stableScopeKey(cmd->scopedNode.scope),
                 cmd->scopedNode.node.value };
    }

} // namespace motion::render::plan
