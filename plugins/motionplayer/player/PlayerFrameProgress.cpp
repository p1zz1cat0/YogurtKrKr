// PlayerFrameProgress.cpp — frameProgress timeline/control stepping
#include <stdexcept>

#include "PlayerInternal.h"
#include "../emote/MotionTraceWeb.h"
#include "ncbind.hpp"

using namespace motion::internal;

namespace {

    double activeClipTime(const motion::detail::PlayerRuntime &runtime,
                          const motion::detail::ClipRecord *clip) {
        if(clip && runtime.activeMotion) {
            const std::string label(
                runtime.activeMotion->compiled->string(clip->label));
            if(const auto it = runtime.timelines.find(label);
               it != runtime.timelines.end()) {
                return it->second.currentTime;
            }
        }

        for(const auto &label : runtime.playingTimelineLabels) {
            if(const auto it = runtime.timelines.find(label);
               it != runtime.timelines.end()) {
                return it->second.currentTime;
            }
        }
        return 0.0;
    }

    double sanitizeProgressDeltaMs(double deltaMs) {
        if(!std::isfinite(deltaMs) || deltaMs < 0.0 || deltaMs > 60000.0) {
            return 0.0;
        }
        return deltaMs;
    }

    double progressCompatDeltaMs(tjs_int numparams, tTJSVariant **param) {
        double delta = 0.0;
        if(numparams > 0 && param[0] && param[0]->Type() != tvtVoid) {
            delta = param[0]->AsReal();
        }
        return delta;
    }

    std::string activeMotionPathOrEmpty(
        const motion::detail::PlayerRuntime *runtime) {
        return runtime && runtime->activeMotion
            ? runtime->activeMotion->path
            : std::string{};
    }

    void traceProgressSnapshotMarks(const std::string &motionPath,
                                    const motion::detail::PlayerRuntime *runtime,
                                    double clampedEvalTime, bool allPlaying) {
        if(motion::detail::logoSnapshotMarkEnabledForPath(motionPath) &&
           motionPath.find("m2logo.mtn") != std::string::npos &&
           clampedEvalTime >= 0.0 && clampedEvalTime <= 60.0) {
            std::fprintf(stderr,
                         "SNAPTIME motion=%s frame=%.3f playing=%d nodes=%zu\n",
                         motionPath.c_str(), clampedEvalTime,
                         allPlaying ? 1 : 0,
                         runtime ? runtime->nodes.size() : 0);
        }
        if(motion::detail::logoSnapshotMarkEnabledForPath(motionPath) &&
           motionPath.find("m2logo.mtn") != std::string::npos &&
           clampedEvalTime >= 30.0 && clampedEvalTime <= 50.0) {
            std::fprintf(stderr, "SHOTMARK motion=%s frame=%.3f\n",
                         motionPath.c_str(), clampedEvalTime);
        }
    }

    // Queue the events with previous < time <= current.
    void queueCrossedEvents(motion::detail::PlayerRuntime &runtime,
                            double previous, double current) {
        const auto &compiled = *runtime.activeMotion->compiled;
        for(const auto &event : compiled.events()) {
            if(event.time > previous && event.time <= current) {
                const bool action =
                    event.type ==
                    static_cast<std::uint8_t>(
                        motion::detail::CompiledEventType::Action);
                runtime.pendingEvents.push_back(
                    { action ? 0 : 1,
                      std::string(compiled.string(event.action)),
                      std::string(compiled.string(event.layer)) });
            }
        }
    }

} // anonymous namespace

namespace motion {

    void Player::frameProgressPhases(double dt) {
        // _speed is a play/pause flag. Skip progress when paused.
        if(!_speed) {
            return;
        }
        const double actualDelta = dt;
        _frameLastTime = actualDelta;

        _runtime->variables.evaluated.clear();

        // _queuing is a one-shot first-frame gate. Record the incoming delta
        // without advancing frame clocks, eye controllers, or physics time.
        if(_queuing) {
            _allplaying = !_runtime->playingTimelineLabels.empty();
            _syncActive = _syncWaiting && _allplaying;
            beginProgressTransaction(0.0);
            return;
        }

        _frameLoopTime += actualDelta;
        _loopTime += actualDelta;
        _frameTickCount += actualDelta;

        const auto steps = advanceTimelines(actualDelta);
        const auto owned = differenceOwnedSlots();
        stepControllers(actualDelta, owned);
        applyEvalResultPostProcess(owned);

        // Camera velocity and friction run in updateLayersPhase1_PreLoop.
        // _clampedEvalTime is the selected clip/timeline time for updateLayers.
        _clampedEvalTime = activeClipTime(*_runtime, selectActiveClip());

        if(_runtime->activeMotion && actualDelta > 0) {
            for(const auto &[state, previous] : steps) {
                if(state->currentTime > previous) {
                    queueCrossedEvents(*_runtime, previous,
                                       state->currentTime);
                }
            }
        }

        _allplaying = !_runtime->playingTimelineLabels.empty();
        _syncActive = _syncWaiting && _allplaying;
        beginProgressTransaction(actualDelta);
    }

    void Player::progressFrameTransaction(double dt) {
        if(!std::isfinite(dt) || dt < 0.0) {
            throw std::invalid_argument(
                "motionplayer: frame progress delta must be finite and "
                "non-negative");
        }
        frameProgressPhases(dt);
        if(_runtime && !_runtime->nodes.empty()) {
            updateLayers();
        } else {
            finishProgressTransaction();
        }
    }

    void Player::frameProgress(double dt) {
        progressFrameTransaction(dt);
    }


    void Player::dispatchPendingMotionEvents(iTJSDispatch2 *objthis) {
        if(!_runtime || _runtime->pendingEvents.empty() || !objthis) {
            return;
        }
        for(const auto &ev : _runtime->pendingEvents) {
            try {
                if(ev.type == 0) {
                    tTJSVariant p1(detail::widen(ev.param1));
                    tTJSVariant p2(detail::widen(ev.param2));
                    tTJSVariant *args[] = { &p1, &p2 };
                    objthis->FuncCall(0, TJS_W("onAction"), nullptr, nullptr, 2,
                                      args, objthis);
                } else if(ev.type == 1) {
                    objthis->FuncCall(0, TJS_W("onSync"), nullptr, nullptr, 0,
                                      nullptr, objthis);
                }
            } catch(...) {
            }
        }
        _runtime->pendingEvents.clear();
    }

    void Player::progressEmote(double deltaMs, iTJSDispatch2 *objthis) {
        ensureMotionLoaded();
        if(!_runtime) {
            return;
        }

        _runtime->pendingEvents.clear();
        deltaMs = sanitizeProgressDeltaMs(deltaMs);

        const double dtFrames = deltaMs * kMotionFramesPerMillisecond;
        _frameLastTime = dtFrames;

        // Transfer prior-frame physics before timeline control updates.
        // Eye controllers step with their routes in the controller loop below.
        beginProgressTransaction(_speed ? dtFrames : 0.0);

        // sdl3: clockPassed += mstime/speedRatio（仅 _playing）；立绘树固定
        // progress(0)。
        if(_speed) {
            _frameLoopTime += dtFrames;
            _loopTime += dtFrames;
            advanceTimelines(dtFrames);
        }
        const auto owned = differenceOwnedSlots();
        if(_speed) {
            stepControllers(dtFrames, owned);
        }
        // Apply post-process even on progress(0) so talkLabel and clamp
        // bindings stay up to date.
        applyEvalResultPostProcess(owned);

        if(_queuing) {
            _allplaying = !_runtime->playingTimelineLabels.empty();
            _syncActive = _syncWaiting && _allplaying;
        }

        _clampedEvalTime = 0.0;
        if(!_runtime->nodes.empty()) {
            updateLayersEmote();
        } else {
            finishProgressTransaction();
        }
        calcBounds();
        dispatchPendingMotionEvents(objthis);

        _allplaying = !_runtime->playingTimelineLabels.empty();
        _syncActive = _syncWaiting && _allplaying;
    }

    void Player::progressMs(double deltaMs) {
        const auto progressStart = std::chrono::steady_clock::now();
        if(_runtime && detail::isEmoteLikeMotion(*_runtime)) {
            progressEmote(deltaMs, nullptr);
            recordSlaProgressStats(progressStart);
            return;
        }
        ensureMotionLoaded();
        if(!std::isfinite(deltaMs) || deltaMs < 0 || deltaMs > 60000) {
            deltaMs = 0;
        }

        if(_runtime) {
            _runtime->pendingEvents.clear();
        }
        progressFrameTransaction(deltaMs * kMotionFramesPerMillisecond);
        calcBounds();
        if(_runtime) {
            _runtime->pendingEvents.clear();
        }
        recordSlaProgressStats(progressStart);
    }

    void Player::recordSlaProgressStats(
        std::chrono::steady_clock::time_point progressStart) {
        if(!_runtime) {
            return;
        }
        const double frameMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - progressStart)
                .count();
        const double nowSeconds = std::chrono::duration<double>(
                                     std::chrono::steady_clock::now()
                                         .time_since_epoch())
                                     .count();
        if(_runtime->slaProgressWindowStart == 0.0) {
            _runtime->slaProgressWindowStart = nowSeconds;
        }
        ++_runtime->slaProgressFrames;
        _runtime->slaProgressMsSum += frameMs;
        _runtime->slaProgressMsMax =
            std::max(_runtime->slaProgressMsMax, frameMs);
        if(nowSeconds - _runtime->slaProgressWindowStart >= 3.0) {
            const double windowMs =
                (nowSeconds - _runtime->slaProgressWindowStart) * 1000.0;
            const int frames = _runtime->slaProgressFrames;
            if(frames > 0) {
                if(auto logger = spdlog::get("plugin")) {
                    logger->info(
                        "sla.accurate.progress.stats path={} windowMs={:.0f} "
                        "frames={} avgMs={:.1f} maxMs={:.1f}",
                        _runtime->activeMotion ? _runtime->activeMotion->path
                                               : std::string("<none>"),
                        windowMs, frames, _runtime->slaProgressMsSum / frames,
                        _runtime->slaProgressMsMax);
                }
            }
            _runtime->slaProgressWindowStart = nowSeconds;
            _runtime->slaProgressFrames = 0;
            _runtime->slaProgressMsSum = 0.0;
            _runtime->slaProgressMsMax = 0.0;
        }
    }

    tjs_error Player::progressCompatMethod(tTJSVariant *result,
                                           tjs_int numparams,
                                           tTJSVariant **param,
                                           iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self) {
            return TJS_E_INVALIDOBJECT;
        }

        if(!self->_runtime) {
            return TJS_E_FAIL;
        }

        self->ensureMotionLoaded();
        detail::MotionTraceProgressScope motionTraceScope(self, objthis);

        const double delta = sanitizeProgressDeltaMs(
            progressCompatDeltaMs(numparams, param));

        // Emote motions use progressEmote. Evaluate after ensureMotionLoaded
        // because the variable list comes from activeMotion.
        if(detail::isEmoteLikeMotion(*self->_runtime)) {
            self->progressEmote(delta, objthis);
            if(result) {
                *result = tTJSVariant(self->getProgressCompat());
            }
            return TJS_S_OK;
        }

        self->_runtime->pendingEvents.clear();
        self->progressFrameTransaction(delta * kMotionFramesPerMillisecond);
        const auto motionPath = activeMotionPathOrEmpty(self->_runtime.get());
        detail::logoChainTraceCheck(
            motionPath, "progressCompat.dt", "Player::progressCompatMethod",
            self->_clampedEvalTime,
            fmt::format("dt_ms*60/1000={:.6f}",
                        delta * kMotionFramesPerMillisecond),
            fmt::format("dt_frames={:.6f}", self->_frameLastTime),
            std::fabs(self->_frameLastTime -
                      delta * kMotionFramesPerMillisecond) < 0.000001,
            "progressCompat dt(ms)->frame conversion diverged");

        if(!self->_runtime->nodes.empty()) {
            detail::logoChainTraceLogf(
                motionPath, "progressCompat.update",
                "Player::progressCompatMethod", self->_clampedEvalTime,
                "timelineCurrentTime={:.3f} pendingEvents={} nodes={}",
                self->_clampedEvalTime, self->_runtime->pendingEvents.size(),
                self->_runtime->nodes.size());
        }
        self->calcBounds();

        traceProgressSnapshotMarks(motionPath, self->_runtime.get(),
                                   self->_clampedEvalTime, self->_allplaying);

        self->dispatchPendingMotionEvents(objthis);

        if(result) {
            *result = tTJSVariant(self->getProgressCompat());
        }
        return TJS_S_OK;
    }

} // namespace motion
