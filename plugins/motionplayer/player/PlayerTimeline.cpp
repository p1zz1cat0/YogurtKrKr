// PlayerTimeline.cpp — timeline queries and playback raw callbacks
#include <algorithm>

#include "PlayerInternal.h"
#include <spdlog/spdlog.h>
#include "ncbind.hpp"

using namespace motion::internal;

namespace motion {

namespace {

    void commitPlayMotionRequest(ttstr &stealthMotion, ttstr &motionKey,
                                 const ttstr &label, bool hasActiveMotion,
                                 tjs_int flags) {
        if(label.IsEmpty() || !hasActiveMotion) {
            return;
        }
        if((flags & PlayFlagStealth) != 0) {
            stealthMotion = label;
            return;
        }
        motionKey = label;
    }

    void primeTimelinesIfNeeded(detail::PlayerRuntime &runtime) {
        if(runtime.activeMotion && runtime.timelines.empty()) {
            detail::primeTimelineStates(runtime.timelines,
                                        *runtime.activeMotion);
        }
    }

    void playOneTimeline(detail::PlayerRuntime &runtime, tjs_int flags,
                         bool chainMode, const std::string &timelineLabel) {
        auto &state = runtime.timelines[timelineLabel];
        state.label = timelineLabel;
        state.flags = flags;
        state.blendRatio = 1.0;
        state.playing = true;
        if(!chainMode) {
            state.currentTime = 0.0;
            state.resetControl();
        }
        if(std::find(runtime.playingTimelineLabels.begin(),
                     runtime.playingTimelineLabels.end(), timelineLabel) ==
           runtime.playingTimelineLabels.end()) {
            runtime.playingTimelineLabels.push_back(timelineLabel);
        }
        if(state.totalFrames <= 0.0 && runtime.activeMotion) {
            if(const auto *clip =
                   runtime.activeMotion->compiled->findClip(timelineLabel)) {
                state.totalFrames = clip->totalFrames;
            }
        }
    }

    void parsePlayCompatArgs(tjs_int numparams, tTJSVariant **param,
                             ttstr &label, tjs_int &flags) {
        if(numparams > 0 && param[0] && param[0]->Type() != tvtVoid) {
            if(param[0]->Type() == tvtInteger ||
               param[0]->Type() == tvtReal) {
                flags = param[0]->AsInteger();
            } else {
                label = *param[0];
            }
        }
        if(numparams > 1 && param[1] && param[1]->Type() != tvtVoid) {
            flags = param[1]->AsInteger();
        }
    }

} // namespace

    void Player::skipToSync() {
        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            LOGGER->warn("Player::skipToSync(): no active motion");
            return;
        }

        // 参考 sdl3/emoteplayerclass.cpp（不编译）: skipToSync / getSyncTime
        // metadata because libkrkr2.so stores it separately from timeline end.
        double syncTime = 0.0;
        for(const auto &binding : _runtime->activeMotion->compiled->timelines()) {
            syncTime = std::max(syncTime, binding.lastTime);
            if(binding.loopEnd >= binding.loopBegin) {
                syncTime = std::max(syncTime, binding.loopEnd);
            }
        }
        if(const auto *clip = selectActiveClip()) {
            syncTime = std::max(syncTime, clip->totalFrames);
        }
        LOGGER->debug(
            "Player::skipToSync(): seeking timelines to syncTime={:.3f} "
            "(参考 sdl3 getSyncTime；libkrkr2.so 可能不同)",
            syncTime);

        for(auto &[_, state] : _runtime->timelines) {
            state.currentTime = syncTime;
            if(state.totalFrames > 0.0 &&
               state.currentTime >= state.totalFrames && !state.loop) {
                state.playing = false;
            }
        }
        if(const auto it =
               std::remove_if(_runtime->playingTimelineLabels.begin(),
                              _runtime->playingTimelineLabels.end(),
                              [this](const std::string &label) {
                                  const auto found =
                                      _runtime->timelines.find(label);
                                  return found == _runtime->timelines.end() ||
                                      !found->second.playing;
                              });
           it != _runtime->playingTimelineLabels.end()) {
            _runtime->playingTimelineLabels.erase(
                it, _runtime->playingTimelineLabels.end());
        }
        _frameLoopTime = syncTime;
        _clampedEvalTime = syncTime;
        _syncWaiting = false;
        _syncActive = false;
        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

    bool Player::getTimelinePlaying(ttstr label) {
        ensureMotionLoaded();
        const auto key = detail::narrow(label);
        if(const auto it = _runtime->timelines.find(key);
           it != _runtime->timelines.end()) {
            return it->second.playing;
        }
        return false;
    }

    tjs_int Player::countMainTimelines() {
        ensureMotionLoaded();
        return _runtime->activeMotion
            ? static_cast<tjs_int>(
                  _runtime->activeMotion->compiled->mainTimelineLabels().size())
            : 0;
    }

    ttstr Player::getMainTimelineLabelAt(tjs_int idx) {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return {};
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto labels = compiled.mainTimelineLabels();
        if(idx < 0 || static_cast<size_t>(idx) >= labels.size()) {
            return {};
        }
        return detail::widen(compiled.string(labels[static_cast<size_t>(idx)]));
    }

    tTJSVariant Player::getMainTimelineLabelList() {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return detail::makeArray({});
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        return detail::makeArray(
            detail::stringsToVariants(compiled, compiled.mainTimelineLabels()));
    }

    tjs_int Player::countDiffTimelines() {
        ensureMotionLoaded();
        return _runtime->activeMotion
            ? static_cast<tjs_int>(
                  _runtime->activeMotion->compiled->diffTimelineLabels().size())
            : 0;
    }

    ttstr Player::getDiffTimelineLabelAt(tjs_int idx) {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return {};
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto labels = compiled.diffTimelineLabels();
        if(idx < 0 || static_cast<size_t>(idx) >= labels.size()) {
            return {};
        }
        return detail::widen(compiled.string(labels[static_cast<size_t>(idx)]));
    }

    tTJSVariant Player::getDiffTimelineLabelList() {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return detail::makeArray({});
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        return detail::makeArray(
            detail::stringsToVariants(compiled, compiled.diffTimelineLabels()));
    }

    // EmotePlayer::setTimeline(label, loop) sets an explicit per-session loop
    // override used by frame wrapping and skipToSync. Reload reapplies the
    // primed snapshot values.
    void Player::setTimelineLoop(ttstr label, bool loop) {
        ensureMotionLoaded();
        if(!_runtime || label.IsEmpty()) {
            return;
        }
        if(_runtime->timelines.empty() && _runtime->activeMotion) {
            detail::primeTimelineStates(_runtime->timelines,
                                        *_runtime->activeMotion);
        }
        const auto key = detail::narrow(label);
        auto it = _runtime->timelines.find(key);
        if(it == _runtime->timelines.end()) {
            LOGGER->debug("Player::setTimelineLoop: unknown timeline label={}",
                          label.AsStdString());
            return;
        }
        it->second.loop = loop;
        it->second.loopOverrideSet = true;
    }

    // `loop` is determined by the authored interval:
    // `loopBegin >= 0 && loopEnd > loopBegin`. `lastTime` is the runtime
    // playhead and does not participate in this query.
    bool Player::getLoopTimeline(ttstr label) {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return false;
        }
        const auto key = detail::narrow(label);
        if(const auto *binding =
               _runtime->activeMotion->compiled->findTimeline(key)) {
            return binding->loopBegin >= 0.0 &&
                binding->loopEnd > binding->loopBegin;
        }
        if(const auto *clip = _runtime->activeMotion->compiled->findClip(key)) {
            return clip->loopTime >= 0.0;
        }
        return false;
    }

    tjs_int Player::countPlayingTimelines() {
        ensureMotionLoaded();
        return static_cast<tjs_int>(_runtime->playingTimelineLabels.size());
    }

    ttstr Player::getPlayingTimelineLabelAt(tjs_int idx) {
        ensureMotionLoaded();
        if(idx >= 0 &&
           static_cast<size_t>(idx) < _runtime->playingTimelineLabels.size()) {
            return detail::widen(_runtime->playingTimelineLabels[idx]);
        }
        return {};
    }

    tjs_int Player::getPlayingTimelineFlagsAt(tjs_int idx) {
        ensureMotionLoaded();
        if(idx >= 0 &&
           static_cast<size_t>(idx) < _runtime->playingTimelineLabels.size()) {
            const auto &label = _runtime->playingTimelineLabels[idx];
            if(const auto it = _runtime->timelines.find(label);
               it != _runtime->timelines.end()) {
                return it->second.flags;
            }
        }
        return 0;
    }

    tjs_int Player::getTimelineTotalFrameCount(ttstr label) {
        ensureMotionLoaded();
        const auto key = detail::narrow(label);
        if(_runtime->activeMotion) {
            if(const auto *binding =
                   _runtime->activeMotion->compiled->findTimeline(key)) {
                if(binding->loopBegin >= 0.0 &&
                   binding->loopEnd > binding->loopBegin) {
                    // 参考 sdl3: loopEnd - loopBegin + 1
                    return static_cast<tjs_int>(binding->loopEnd -
                                                binding->loopBegin + 1.0);
                }
                if(binding->lastTime >= 0.0) {
                    return static_cast<tjs_int>(binding->lastTime);
                }
            }
        }
        if(const auto it = _runtime->timelines.find(key);
           it != _runtime->timelines.end()) {
            return static_cast<tjs_int>(it->second.totalFrames);
        }
        if(_runtime->activeMotion) {
            if(const auto *clip =
                   _runtime->activeMotion->compiled->findClip(key)) {
                return static_cast<tjs_int>(clip->totalFrames);
            }
        }
        return 0;
    }

    void Player::playTimeline(ttstr label, tjs_int flags) {
        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return;
        }
        if(_runtime->timelines.empty()) {
            detail::primeTimelineStates(_runtime->timelines,
                                        *_runtime->activeMotion);
        }

        const auto key = detail::narrow(label);
        auto it = _runtime->timelines.find(key);
        if(it == _runtime->timelines.end()) {
            return;
        }

        // NEKOPARA's MotionAffineSourceLayer.tjs passes 1 for main timelines
        // ("always parallel") and 3 for parallel + difference. Only a
        // non-parallel request replaces the current timeline set.
        if((flags & TimelinePlayFlagParallel) == 0) {
            stopTimeline(TJS_W(""));
        }

        if(!label.IsEmpty()) {
            if(std::find(_runtime->playingTimelineLabels.begin(),
                         _runtime->playingTimelineLabels.end(),
                         key) == _runtime->playingTimelineLabels.end()) {
                _runtime->playingTimelineLabels.push_back(key);
            }
        }

        it->second.flags = flags;
        it->second.playing = true;
        it->second.currentTime = 0.0;
        it->second.resetBlend();
        it->second.resetControl();
        if(it->second.control) {
            seekTimeline(it->second, 0.0);
        }
        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

    void Player::stopTimeline(ttstr label) {
        const auto key = detail::narrow(label);
        if(label.IsEmpty()) {
            for(auto &[_, state] : _runtime->timelines) {
                state.playing = false;
                state.resetBlend();
                state.resetControl();
            }
            _runtime->playingTimelineLabels.clear();
        } else {
            if(const auto it = _runtime->timelines.find(key);
               it != _runtime->timelines.end()) {
                it->second.playing = false;
                it->second.resetBlend();
                it->second.resetControl();
            }
            if(const auto it =
                   std::remove(_runtime->playingTimelineLabels.begin(),
                               _runtime->playingTimelineLabels.end(), key);
               it != _runtime->playingTimelineLabels.end()) {
                _runtime->playingTimelineLabels.erase(
                    it, _runtime->playingTimelineLabels.end());
            }
        }

        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

    void Player::setTimelineBlendRatio(ttstr label, double ratio) {
        // Legacy 2-arg form: instant blend.
        setTimelineBlendRatioEx(label, ratio, 0.0, 0.0, false);
    }

    tjs_error Player::setTimelineBlendRatioCompat(tTJSVariant *,
                                                   tjs_int numparams,
                                                   tTJSVariant **param,
                                                   iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }
        if(numparams < 2 || !param[0] || !param[1]) {
            return TJS_E_BADPARAMCOUNT;
        }
        const ttstr label(*param[0]);
        const double ratio = param[1]->AsReal();
        const double transition =
            (numparams >= 3 && param[2]) ? param[2]->AsReal() : 0.0;
        const double easing =
            (numparams >= 4 && param[3]) ? param[3]->AsReal() : 0.0;
        const bool stopWhenBlendDone =
            (numparams >= 5 && param[4]) ? param[4]->AsInteger() != 0 : false;
        self->setTimelineBlendRatioEx(label, ratio, transition, easing,
                                      stopWhenBlendDone);
        return TJS_S_OK;
    }

    void Player::setTimelineBlendRatioEx(ttstr label, double ratio,
                                         double transition, double easing,
                                         bool stopWhenBlendDone) {
        ensureMotionLoaded();
        if(_runtime->timelines.empty() && _runtime->activeMotion) {
            detail::primeTimelineStates(_runtime->timelines,
                                        *_runtime->activeMotion);
        }

        const auto key = detail::narrow(label);
        if(transition <= 0.0) {
            auto &state = _runtime->timelines[key];
            state.label = key;
            state.blendRatio = ratio;
            state.blendAnimator = {};
            state.blendAutoStop = false;
            return;
        }
        // Animate the blend over `transition` frames with the easing
        // mapping used by the native timeline blend path. The game passes
        // time*60/1000 (frames) plus an accel value, exactly as the M2
        // manual describes setTimelineBlendRatio(name, ratio, time, easing,
        // stopWhenBlendDone).
        setTimelineBlend(key, stopWhenBlendDone, ratio, transition, easing);
    }

    double Player::getTimelineBlendRatio(ttstr label) {
        const auto key = detail::narrow(label);
        if(const auto it = _runtime->timelines.find(key);
           it != _runtime->timelines.end()) {
            return it->second.blendRatio;
        }
        return 1.0;
    }

    void Player::fadeInTimeline(ttstr label, double duration, tjs_int flags) {
        const auto key = detail::narrow(label);
        const bool alreadyPlaying =
            std::find(_runtime->playingTimelineLabels.begin(),
                      _runtime->playingTimelineLabels.end(),
                      key) != _runtime->playingTimelineLabels.end();
        if(!alreadyPlaying) {
            playTimeline(label, 3);
            setTimelineBlend(key, false, 0.0, 0.0, 0.0);
        }
        setTimelineBlend(key, false, 1.0, duration, 0.0);
    }

    void Player::fadeOutTimeline(ttstr label, double duration, tjs_int) {
        setTimelineBlend(detail::narrow(label), true, 0.0, duration, 0.0);
    }

    bool Player::playMotion(ttstr label, tjs_int flags) {
        if(!_runtime->activeMotion && _project.Type() == tvtObject) {
            if(const auto snapshot = detail::lookupModuleSnapshot(_project)) {
                activateMotion(*_runtime, snapshot);
                syncVariableKeysFromActiveMotion();
            }
        }

        ensureMotionLoaded();
        commitPlayMotionRequest(_stealthMotion, _motionKey, label,
                                _runtime->activeMotion != nullptr, flags);
        initNonEmoteMotion(static_cast<std::uint32_t>(flags));
        primeTimelinesIfNeeded(*_runtime);

        if(!label.IsEmpty() && !_runtime->activeMotion) {
            setMotion(label);
            ensureMotionLoaded();
            commitPlayMotionRequest(_stealthMotion, _motionKey, label,
                                    _runtime->activeMotion != nullptr, flags);
            initNonEmoteMotion(static_cast<std::uint32_t>(flags));
            primeTimelinesIfNeeded(*_runtime);
        }

        if(!_runtime->activeMotion) {
            return false;
        }

        if((flags & PlayFlagForce) != 0) {
            stopTimeline(TJS_W(""));
        }

        const bool chainMode = (flags & PlayFlagChain) != 0;

        bool started = false;
        if(!label.IsEmpty()) {
            const auto key = detail::narrow(label);
            if(_runtime->timelines.find(key) != _runtime->timelines.end()) {
                playOneTimeline(*_runtime, flags, chainMode, key);
                started = true;
            }
        }

        // The base clip label (the non-timeline label "全体構造") starts no
        // timeline. TJS starts pose timelines explicitly through playTimeline or
        // _playTimeline; progress/draw alone leaves those tracks inactive.

        _allplaying = !_runtime->playingTimelineLabels.empty();
        return started;
    }

    tjs_error Player::playCompat(tTJSVariant *result, tjs_int numparams,
                                 tTJSVariant **param, iTJSDispatch2 *objthis) {
        if(result) {
            result->Clear();
        }

        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }

        ttstr label;
        tjs_int flags = 0;
        parsePlayCompatArgs(numparams, param, label, flags);

        // playMotion performs the same snapshot activation, load, commit,
        // init, prime, reload, force-stop, and timeline-start steps in the
        // same order, and returns false without setting _allplaying when no
        // motion is active.
        const bool started = self->playMotion(label, flags);

        if(self->_runtime->activeMotion &&
           detail::logoChainTraceEnabled(self->_runtime->activeMotion)) {
            std::string playingLabels;
            for(const auto &timelineLabel :
                self->_runtime->playingTimelineLabels) {
                if(!playingLabels.empty()) {
                    playingLabels += ",";
                }
                playingLabels += timelineLabel;
            }
            detail::logoChainTraceLogf(
                self->_runtime->activeMotion->path, "playCompat",
                "Player::playCompat", self->_clampedEvalTime,
                "label={} flags={} started={} timelineCount={} "
                "playingLabels={} allplaying={}",
                detail::narrow(label), flags, started ? 1 : 0,
                self->_runtime->timelines.size(),
                playingLabels.empty() ? std::string("<none>") : playingLabels,
                self->_allplaying ? 1 : 0);
        }

        if(result) {
            *result = tTJSVariant(started);
        }
        return TJS_S_OK;
    }

    tjs_error Player::isPlayingCompat(tTJSVariant *result, tjs_int,
                                      tTJSVariant **, iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }

        const bool playing = !self->_runtime->playingTimelineLabels.empty();
        self->_allplaying = playing;
        if(result) {
            *result = tTJSVariant(playing);
        }
        return TJS_S_OK;
    }

    tjs_error Player::stopCompat(tTJSVariant *result, tjs_int numparams,
                                 tTJSVariant **param, iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }

        // Clear the Player-level playing flag while leaving timeline state
        // intact so script can inspect the final pose after stop().
        self->_allplaying = false;

        if(result) {
            *result = tTJSVariant(true);
        }
        return TJS_S_OK;
    }

} // namespace motion
