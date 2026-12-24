#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "RenderExecutor/DrawOps.h"
#include "RenderExecutor/MaskOps.h"
#include "RenderExecutor/Plan.h"
#include "RenderExecutor/SoftwareFallback.h"
#include "RenderExecutor/TexturePool.h"
#include "RenderGraph.h"

class iTVPTexture2D;

namespace motion::render {

    struct RenderTarget;

    // Per-frame execution counters for diagnostics and unit tests.
    struct RenderExecutionStats {
        std::size_t topLevelCount = 0;
        std::size_t drawn = 0;
        std::size_t skippedOpacity = 0;
        std::size_t skippedFlag = 0;
        std::size_t skippedClipEmpty = 0;
        std::size_t skippedPreview = 0;
        std::size_t skippedBuildFail = 0;
        std::size_t skippedNoSource = 0;
        std::size_t skippedMeshInvalid = 0;
        std::size_t skippedNoOutput = 0;
        std::size_t leafCacheHits = 0;
        std::size_t outputCacheHits = 0;
        std::size_t drawBatches = 0;
    };

    // High-level coordinator for RenderGraph execution.
    // Routes GPU frames directly through TexturePool, DrawOps, and MaskOps,
    // and delegates software-renderer frames to SoftwareFallback.
    class RenderExecutor {
    public:
        RenderExecutor() = default;
        ~RenderExecutor() = default;

        // Render an immutable RenderGraph into a concrete RenderTarget.
        bool render(const RenderGraph &graph, RenderTarget &target);

        // Configure pure optimization toggles owned by Plan.
        void setPlanOptions(const PlanOptions &options) noexcept {
            _planOptions = options;
        }
        const PlanOptions &planOptions() const noexcept {
            return _planOptions;
        }

        // Collect top-level execution commands after optional pass-through
        // folding, parent consumption, and empty-authored-mask dropping.
        static void collectExecutionCommands(
            const RenderGraph &graph, std::vector<CommandId> &outCommands,
            std::vector<bool> *outConsumed = nullptr,
            const PlanOptions &options = {});

        // Plan alpha-mask application steps for one composite group command.
        static StencilMaskPlan planStencilMaskApplication(
            const RenderGraph &graph, CommandId groupId,
            const std::vector<RectI> &builtRects);

        // Return true when a command can draw directly onto the target surface.
        static bool shouldUseDirectPath(const RenderGraph &graph, CommandId id,
                                        bool scratchCanvasEnabled = false,
                                        const PlanOptions &options = {});

        // Compute deterministic reuse signature for a command's leaf surface.
        static std::size_t computeLeafSignature(const RenderGraph &graph,
                                                CommandId id);

        // Compute deterministic reuse signature for a command's composed output
        // including children and stencil mask dependencies.
        static std::size_t computeOutputSignature(const RenderGraph &graph,
                                                  CommandId id);

        // Build the cross-frame cache key for a command.
        static CommandCacheKey cacheKeyForCommand(const RenderGraph &graph,
                                                  CommandId id);

        // Release pooled textures, mask scratch buffers, software caches, and
        // diagnostics state.
        void clearCache();

        std::size_t cacheSize() const noexcept {
            return _softwareFallback.cacheSize();
        }
        std::uint64_t cacheGeneration() const noexcept {
            return _softwareFallback.cacheGeneration();
        }
        const RenderExecutionStats &lastStats() const noexcept {
            return _lastStats;
        }

    private:
        struct GpuPass;

        bool executeGpuPath(
            const RenderGraph &graph, RenderTarget &target,
            const std::vector<CommandId> &executionCommands,
            const std::vector<bool> &consumed);
        bool executeSoftwarePath(
            const RenderGraph &graph, RenderTarget &target,
            const std::vector<CommandId> &executionCommands,
            const std::vector<bool> &consumed);
        void reportEmptyFrames(const RenderGraph &graph, std::int32_t width,
                               std::int32_t height);

        PlanOptions _planOptions;
        TexturePool _texturePool;
        MaskOps _maskOps;
        draw_ops::DrawBatch _drawBatch;
        SoftwareFallback _softwareFallback;
        RenderExecutionStats _lastStats;

        std::uint32_t _consecutiveEmptyFrames = 0;
        std::string _lastEmptyWarnedMotion;
        std::string _lastEmptyWarnedClip;
        std::unordered_set<std::string> _warnedMissingSources;
    };

} // namespace motion::render
