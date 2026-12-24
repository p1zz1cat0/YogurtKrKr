#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "../RenderGraph.h"

namespace motion::render {

    // Cross-frame cache key using stable scope identity and local node index.
    struct CommandCacheKey {
        std::uint64_t scopeKey = 0;
        std::int32_t nodeId = -1;

        constexpr bool valid() const noexcept {
            return scopeKey != 0 && nodeId >= 0;
        }
        constexpr bool operator==(const CommandCacheKey &other) const noexcept {
            return scopeKey == other.scopeKey && nodeId == other.nodeId;
        }
    };

    struct CommandCacheKeyHash {
        std::size_t operator()(const CommandCacheKey &key) const noexcept {
            const std::size_t h1 = std::hash<std::uint64_t>{}(key.scopeKey);
            const std::size_t h2 = std::hash<std::int32_t>{}(key.nodeId);
            return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };

    // One planned alpha-mask application step for a composite group.
    struct StencilMaskStep {
        CommandId maskCommand = CommandId::invalid();
        std::int32_t dstX = 0;
        std::int32_t dstY = 0;
        std::int32_t srcX = 0;
        std::int32_t srcY = 0;
        std::int32_t width = 0;
        std::int32_t height = 0;
        std::int32_t maskOp = 0;
    };

    // Resolved stencil-mask application plan for a composite group command.
    struct StencilMaskPlan {
        bool useMultiUnion = false;
        std::int32_t compositeFlags = 0;
        std::vector<StencilMaskStep> steps;
    };

    // Pure optimization toggles.
    // Invariant: disabling any or all toggles must produce an identical
    // rendered image by routing commands through the general off-screen path.
    struct PlanOptions {
        bool foldPassThroughGroups = true;
        bool allowDirectPath = true;
        bool enableCache = true;

        static constexpr PlanOptions allDisabled() noexcept {
            return { false, false, false };
        }
        static constexpr PlanOptions allEnabled() noexcept {
            return { true, true, true };
        }
    };

    namespace plan {

        // Collect top-level execution commands and child consumption flags.
        // Structural rules always apply: empty authored masks are dropped and
        // stencil mask inputs are never marked consumed.
        // Pass-through folding runs only when options.foldPassThroughGroups is
        // true.
        void collectExecutionCommands(const RenderGraph &graph,
                                      std::vector<CommandId> &outCommands,
                                      std::vector<bool> *outConsumed = nullptr,
                                      const PlanOptions &options = {});

        // Plan alpha-mask application steps for one composite group command.
        // A single union mask covers the full group clipRect.
        StencilMaskPlan planStencilMaskApplication(
            const RenderGraph &graph, CommandId groupId,
            const std::vector<RectI> &builtRects);

        // Return true when a command can draw directly onto the target surface
        // without an intermediate off-screen surface. Always returns false when
        // options.allowDirectPath is false.
        bool shouldUseDirectPath(const RenderGraph &graph, CommandId id,
                                 bool scratchCanvasEnabled = false,
                                 const PlanOptions &options = {});

        // Compute the viewport-clipped rectangle on a target surface.
        // Returns false if the clipped area is empty.
        bool computeViewportClip(const RenderCommand &cmd,
                                 std::int32_t targetWidth,
                                 std::int32_t targetHeight, RectI &outRect,
                                 bool &hasViewportClip);

        // Compute deterministic reuse signature for a command's leaf surface.
        std::size_t computeLeafSignature(const RenderGraph &graph,
                                         CommandId id);

        // Compute deterministic reuse signature for a command's composed output
        // including children and stencil mask dependencies.
        std::size_t computeOutputSignature(const RenderGraph &graph,
                                           CommandId id);

        // Build the cross-frame cache key for a command.
        CommandCacheKey cacheKeyForCommand(const RenderGraph &graph,
                                           CommandId id);

    } // namespace plan

} // namespace motion::render
