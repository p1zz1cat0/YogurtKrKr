//
// Core data structures and value-domain helpers for motionplayer runtime state.
//
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../emote/EmoteCompatInternal.h"
#include "CompiledMotion.h"
#include "QueuedAnimator.h"
#include "tjs.h"

namespace motion::detail {

    // One axis of the parameter table of the active clip.
    struct MotionParameterEntry {
        const ParameterAxisRecord *axis = nullptr;
        // Variable slots of the id and of its last scope segment, or -1.
        int slot = -1;
        int suffixSlot = -1;
        // Current time on the axis.
        double value = 0.0;
    };

    // For nodes that do not use a parameter axis.
    inline const MotionParameterEntry kNoParameter;

    struct TimelineState {
        std::string label;
        int flags = 0;
        bool playing = false;
        bool loop = false;
        // Explicit EmotePlayer.setTimeline(label, loop) override. A separate
        // bit distinguishes an explicit false from the authored loop value.
        bool loopOverrideSet = false;
        double loopTime =
            -1.0; // from PSB; >=0 means loop, <0 means stop at end
        double totalFrames = 0.0;
        double currentTime = 0.0;
        double blendRatio = 1.0;
        // Authored control timeline of the active motion, or null.
        const TimelineControlRecord *control = nullptr;
        // False until the cursors match currentTime.
        bool controlInitialized = false;
        std::vector<int> trackCursors;
        std::vector<QueuedAnimator> trackAnimators;
        QueuedAnimator blendAnimator;
        bool blendAutoStop = false;

        // Go back to the state before the first control frame.
        void resetControl() {
            controlInitialized = false;
            trackCursors.clear();
            trackAnimators.clear();
        }
        void resetBlend() {
            blendRatio = 1.0;
            blendAnimator = {};
            blendAutoStop = false;
        }
    };

    // Loop restart time, or a negative value when playback stops at the end.
    // An explicit setTimelineLoop override has priority over the authored
    // value: true wraps from zero when no loop time is authored.
    inline double effectiveLoopTime(const TimelineState &state) {
        if(!state.loopOverrideSet) {
            return state.loopTime;
        }
        return state.loop ? std::max(state.loopTime, 0.0) : -1.0;
    }

    // While true, a difference timeline owns the variables of its tracks,
    // also when the current offset is zero.
    inline bool ownsDifferenceTracks(const TimelineState &state) {
        return state.control && state.playing && (state.flags & 2) != 0 &&
            state.blendRatio != 0.0;
    }

    // Queued motion event: type 0 triggers onAction(param1, param2),
    // type 1 triggers onSync().
    struct MotionEvent {
        int type = 0;
        std::string param1;
        std::string param2;
    };

    // Effective region for a node: sized parents use their own rectangle;
    // unsized motion, layout, or clip parents pass through the inherited region;
    // the root uses PSB logicalScreen. NaN and Inf coordinate sentinels map
    // against this region.
    inline ScreenSize effectiveNodeLim(const ScreenSize &parentLim,
                                       double parentWidth,
                                       double parentHeight,
                                       double parentOriginX,
                                       double parentOriginY) {
        if(parentWidth > 0.0 && parentHeight > 0.0) {
            return ScreenSize{parentOriginX, parentOriginY, parentWidth,
                              parentHeight};
        }
        return parentLim;
    }

    struct MotionSnapshot {
        std::string path;
        // Null when the snapshot does not come from a file.
        std::shared_ptr<const PSB::PSBDocument> document;
        [[nodiscard]] PSB::PSBView root() const {
            return document ? document->root() : PSB::PSBView{};
        }
        // Never null. Private compositions share the data of their base file.
        std::shared_ptr<const CompiledMotion> compiled =
            std::make_shared<CompiledMotion>();
        std::shared_ptr<const ScriptLayers> scriptLayers;
        std::unordered_map<std::string, std::shared_ptr<const PSB::PSBResource>>
            resourcesByPath;
        // Owns the psb:// entries of this file. Copies of the snapshot share
        // it, so the entries go away when the last copy is released.
        std::shared_ptr<void> psbRegistration;
        // Owns shared GPU textures (native atlases, dynamic atlas pages, and
        // standalone textures) for all players that reference this snapshot.
        mutable std::shared_ptr<void> gpuTextureStore;
        tTJSVariant moduleValue;
        std::vector<std::string> sourceCandidates;
        std::vector<std::string> resourceAliases;
        // Attached composite PSB snapshots for multi-file resource resolution.
        std::vector<std::shared_ptr<MotionSnapshot>> attachedSnapshots;
    };

    // Wrap currentTime inside [loopTime, totalFrames). Returns false when
    // playback must stop, and guards degenerate loopTime >= totalFrames configs.
    inline bool wrapTimelineCurrentTime(double &currentTime, double totalFrames,
                                        double loopTime) {
        if(totalFrames <= 0.0 || currentTime < totalFrames) {
            return true;
        }
        if(loopTime < 0.0) {
            currentTime = totalFrames;
            return false;
        }
        if(loopTime >= totalFrames) {
            currentTime = totalFrames;
            return false;
        }
        int guard = 0;
        while(currentTime >= totalFrames && ++guard < 1024) {
            currentTime = currentTime + loopTime - totalFrames;
        }
        if(currentTime >= totalFrames) {
            currentTime = totalFrames;
            return false;
        }
        return true;
    }

    inline double wrapTimelineCurrentTimeValue(double time, double totalFrames,
                                               double loopEnd) {
        if(totalFrames <= 0.0 || time < totalFrames) {
            return time;
        }
        if(loopEnd < 0.0 || loopEnd >= totalFrames) {
            return totalFrames;
        }
        int guard = 0;
        while(time >= totalFrames && ++guard < 1024) {
            time = time - totalFrames + loopEnd;
        }
        return time >= totalFrames ? totalFrames : time;
    }

} // namespace motion::detail
