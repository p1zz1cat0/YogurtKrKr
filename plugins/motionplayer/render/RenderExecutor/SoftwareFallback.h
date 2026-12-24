#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../RenderGraph.h"
#include "tjs.h"

namespace motion::render {

    struct RenderTarget;

    // Return true when KrKr2 is running with the software render manager.
    bool isSoftwareRenderActive() noexcept;

    // Per-frame execution counters returned by SoftwareFallback.
    struct SoftwareExecutionStats {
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
    };

    // Precomputed scheduling inputs passed by RenderExecutor so
    // SoftwareFallback does not call sibling modules.
    struct SoftwareFrameSchedule {
        const std::vector<CommandId> *executionCommands = nullptr;
        const std::vector<bool> *consumed = nullptr;
        bool scratchCanvasEnabled = false;
        bool allowDirectPath = true;
        bool enableCache = true;
    };

    // Isolated legacy Layer execution path used only when the active render
    // manager is software (TVPGetRenderManager()->IsSoftware()).
    // Owns all TJS Layer cache variants so the GPU path holds zero Layer state.
    class SoftwareFallback {
    public:
        SoftwareFallback() = default;
        ~SoftwareFallback() = default;

        SoftwareFallback(const SoftwareFallback &) = delete;
        SoftwareFallback &operator=(const SoftwareFallback &) = delete;

        // Render graph through legacy KrKr2 Layer / BitmapOps surfaces.
        bool render(const RenderGraph &graph, RenderTarget &target,
                    const SoftwareFrameSchedule &schedule,
                    SoftwareExecutionStats &outStats);

        // Clear all cached Layer surfaces and reset diagnostics state.
        void clearCache();

        std::size_t cacheSize() const noexcept { return _outputCache.size(); }
        std::uint64_t cacheGeneration() const noexcept {
            return _cacheGeneration;
        }

    private:
        struct CacheKey {
            std::uint64_t scopeKey = 0;
            std::int32_t nodeId = -1;

            constexpr bool valid() const noexcept {
                return scopeKey != 0 && nodeId >= 0;
            }
            constexpr bool operator==(const CacheKey &other) const noexcept {
                return scopeKey == other.scopeKey && nodeId == other.nodeId;
            }
        };

        struct CacheKeyHash {
            std::size_t operator()(const CacheKey &key) const noexcept {
                const std::size_t h1 = std::hash<std::uint64_t>{}(key.scopeKey);
                const std::size_t h2 = std::hash<std::int32_t>{}(key.nodeId);
                return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
            }
        };

        struct CacheEntry {
            tTJSVariant leafLayer;
            tTJSVariant composedLayer;
            std::size_t leafSignature = 0;
            std::size_t outputSignature = 0;
            bool leafBuilt = false;
            bool composedBuilt = false;
            bool leafValid = false;
            bool outputValid = false;
            std::uint64_t lastUseGeneration = 0;
        };

        struct ExecState {
            tTJSVariant leafLayer;
            tTJSVariant composedLayer;
            RectI builtRect;
            bool leafBuilt = false;
            bool composedBuilt = false;
            bool executedDirect = false;
            bool consumedByParent = false;
        };

        struct LayerPass;

        void gcOutputCache();

        std::unordered_map<CacheKey, CacheEntry, CacheKeyHash> _outputCache;
        std::uint64_t _cacheGeneration = 0;
        tTJSVariant _scratchWorkLayer;
        std::vector<ExecState> _execStates;

        std::uint32_t _consecutiveEmptyFrames = 0;
        std::string _lastEmptyWarnedMotion;
        std::string _lastEmptyWarnedClip;
        std::unordered_set<std::string> _warnedMissingSources;
    };

} // namespace motion::render
