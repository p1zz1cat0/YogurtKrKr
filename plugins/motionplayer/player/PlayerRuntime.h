//
// Per-Player runtime state, node-tree scratch, and prepared render graph.
//
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../motion/MotionNode.h"
#include "../motion/MotionTypes.h"
#include "../render/RenderExecutor.h"
#include "VariableState.h"
#include "tjs.h"

namespace motion {
    class SourceCache;
}

namespace motion::detail {

    struct PlayerRuntime {
        std::unordered_map<std::string, std::shared_ptr<MotionSnapshot>>
            motionsByKey;
        // SourceCache object variant owned by this Player.
        motion::SourceCache *sourceCacheNative = nullptr;
        tTJSVariant sourceCacheObject;
        // Keep the project available until the child binds its first clip.
        std::shared_ptr<MotionSnapshot> inheritedProject;
        std::shared_ptr<MotionSnapshot> activeMotion;
        // Parsed snapshots are shared by the process-level loader. The
        // attachment list and merged resource view become Player-private only
        // when MultiCache adds an attached motion.
        bool activeMotionHasPrivateComposition = false;
        // Active motion's logical world boundary (PSB root screenSize).
        // Zeroed when no motion is active; frame evaluation uses it for coordinate
        // sentinel correction and render alignment.
        ScreenSize logicalScreen;
        // Wrapper-provided root region for nested child Players. A zeroed region
        // falls back to logicalScreen.
        ScreenSize wrapperLim;
        // Incremented for every motion activation/deactivation. Controller
        // candidates bind to this generation so a failed init after a motion
        // switch cannot drive the new node tree with stale state.
        std::uint64_t motionGeneration = 0;
        // EYE_DIAG: per-instance serial for log attribution.
        std::uint64_t diagPlayerId = 0;
        std::unordered_map<std::string, TimelineState> timelines;
        std::vector<std::string> playingTimelineLabels;
        std::unordered_map<std::string, tjs_int> layerIdsByName;
        std::unordered_map<tjs_int, std::string> layerNamesById;
        std::vector<tTJSVariant> backgrounds;
        std::vector<tTJSVariant> captions;
        std::unordered_map<std::string, bool> disabledSelectorTargets;
        tTJSVariant lastCanvas;
        tTJSVariant lastViewParam;
        // One-shot scene-entry evidence for the accurate-SLA path: the first
        // completed render per Player logs its item/raster counts regardless
        // of the slow-frame threshold.
        bool slaFirstRenderLogged = false;
        // Rolling per-frame statistics for the accurate-SLA path; emitted as
        // "sla.accurate.stats" every ~3s with average and maximum frame cost.
        double slaStatsWindowStart = 0.0;
        int slaStatsFrames = 0;
        double slaStatsMsSum = 0.0;
        double slaStatsMsMax = 0.0;
        double slaStatsRendered = 0.0;
        double slaStatsChanged = 0.0;
        // Rolling per-frame statistics for the progress path (progressMs).
        double slaProgressWindowStart = 0.0;
        int slaProgressFrames = 0;
        double slaProgressMsSum = 0.0;
        double slaProgressMsMax = 0.0;
        // Internal render layer used when a post-draw image assignment is
        // required for the public target Layer.
        tTJSVariant internalRenderLayer;
        std::array<double, 6> drawAffineMatrix{ 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        tjs_int nextLayerId = 1;
        tjs_int clearColor = 0;
        tjs_int width = 0;
        tjs_int height = 0;
        int alphaOpCounter = 0;
        bool resizable = false;
        bool flip = false;
        bool visible = true;
        double opacity = 1.0;
        double slant = 0.0;
        double zoom = 1.0;
        std::vector<MotionEvent> pendingEvents;
        std::vector<MotionParameterEntry> parameterEntries;
        // Axis of the nodes without their own axis, or -1.
        int defaultParameterAxis = -1;
        // Owner of all compiled data that `nodes`, `parameterEntries` and the
        // clip pointers use. They stay usable after activeMotion is released.
        std::shared_ptr<const CompiledMotion> nodeMotion;
        std::shared_ptr<const ScriptLayers> scriptLayers;
        // Per-Player cache for getLayerMotion on disk-cache hits where
        // snapshot.scriptLayers is null. Kept per-Player to avoid data races
        // across Players sharing a MotionSnapshot.
        std::shared_ptr<const PSB::PSBDocument> lazyScriptDocument;
        std::unordered_map<std::string, std::vector<PSB::PSBView>>
            lazyScriptLayers;
        const ClipRecord *activeClip = nullptr;
        // Persistent node tree for the updateLayers pipeline. Index 0 is the
        // synthetic root node; buildNodeTree appends clip nodes at [1, end).
        std::deque<MotionNode> nodes;
        // Clip that `nodes` was built from. Never null.
        const ClipRecord *nodeClip = &kNoClipRecord;
        VariableState variables;

        // Draw-space AABB captured by the normal render graph build.
        // Hit testing reads this snapshot instead of rebuilding the graph.
        std::array<double, 4> lastPreparedDrawBounds{};
        bool hasLastPreparedDrawBounds = false;
        // Monotonic counter that tracks node tree state changes.
        std::uint64_t layerStateGeneration = 0;

        // Frame render executor. Owns cross-frame surface caches and
        // per-frame command execution state. The render graph itself is
        // rebuilt on each draw and carries no executor state.
        motion::render::RenderExecutor renderExecutor;

        // Effective region of each node (parent rectangle, inherited region,
        // or root logicalScreen). Parents are written first, because the
        // screen-edge coordinates of a child refer to the parent region.
        std::vector<ScreenSize> nodeRegions;
        // PSB root "type" field: false=motion (0), true=emote (1).
        bool isEmoteMode = false;
        bool emoteDiagLogged = false;
        bool emoteFirstEvalDiagLogged = false;
        std::string emoteDiagMotionPath;
        std::string emoteDiagLoggedClip;
        // Empty-draw diagnostic: count of top-level prepares in a row with no
        // drawable item, and the (motion, clip) pair that already warned.
        int emptyDrawFrames = 0;
        const MotionSnapshot *emptyDrawWarnedMotion = nullptr;
        const ClipRecord *emptyDrawWarnedClip = nullptr;

        // The last node with this label, or null.
        MotionNode *findNode(std::string_view label) {
            if(!nodeMotion || !nodeClip) {
                return nullptr;
            }
            const int index = nodeMotion->findNodeInClip(*nodeClip, label);
            return index < 0 || static_cast<std::size_t>(index) >= nodes.size()
                ? nullptr
                : &nodes[static_cast<std::size_t>(index)];
        }
        // Name of an index in CompiledMotion::sources.
        [[nodiscard]] std::string_view sourceName(int source) const noexcept {
            if(!nodeMotion || source < 0) {
                return {};
            }
            return nodeMotion->source(static_cast<std::uint32_t>(source));
        }
    };

    // e-mote3 PSB type=0 但含 variableList；行为对齐 sdl3 _varList.size()>0
    // 分支。
    inline bool isEmoteLikeMotion(const PlayerRuntime &runtime) {
        return runtime.isEmoteMode ||
            (runtime.activeMotion &&
             !runtime.activeMotion->compiled->listedLabels().empty());
    }

    void ensureRootNode(PlayerRuntime &runtime);
    void resetNodeTreeKeepRoot(PlayerRuntime &runtime);
    std::shared_ptr<PlayerRuntime> makePlayerRuntime();

} // namespace motion::detail
