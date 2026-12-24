// PlayerTimelineControl.cpp — playback of authored control timelines
#include "PlayerInternal.h"

using namespace motion::internal;

namespace {

    double blendEaseWeight(double ease) {
        return ease >= 0.0 ? ease + 1.0 : 1.0 / (1.0 - ease);
    }

    // Return false when the timeline stops at its end.
    bool advanceClock(motion::detail::TimelineState &state, double dt) {
        state.currentTime += dt;
        if(state.totalFrames <= 0.0 || state.currentTime < state.totalFrames) {
            return true;
        }
        if(motion::detail::wrapTimelineCurrentTime(
               state.currentTime, state.totalFrames,
               motion::detail::effectiveLoopTime(state))) {
            return true;
        }
        state.playing = false;
        return false;
    }

    // Return false when the timeline stops at lastTime.
    bool continueBefore(motion::detail::TimelineState &state,
                        double lastTime) {
        if(lastTime <= state.currentTime ||
           (state.blendAutoStop && !state.blendAnimator.pending())) {
            state.currentTime = lastTime;
            state.playing = false;
            return false;
        }
        return true;
    }

    // Difference tracks do not write variables. They animate an offset that
    // the controller post-process adds.
    void stepDifferenceTracks(const motion::detail::CompiledMotion &compiled,
                              motion::detail::TimelineState &state,
                              double dt) {
        if((state.flags & 2) == 0 || dt <= 0.0) {
            return;
        }
        // An idle blend animator must not publish: its currentValue is a stale
        // default (0) that would clobber an externally authored blendRatio
        // every frame (playTimeline sets 1.0; scripts set explicit ratios).
        if(state.blendAnimator.pending()) {
            state.blendAnimator.step(dt);
            state.blendRatio = state.blendAnimator.currentValue;
        }
        const auto tracks = compiled.timelineTracks(*state.control);
        for(size_t i = 0; i < tracks.size(); ++i) {
            if(!tracks[i].instantVariable) {
                state.trackAnimators[i].step(dt);
            }
        }
    }

} // namespace

namespace motion {

    // Advance all playing timelines and return their times before the step.
    std::vector<Player::TimelineStep>
    Player::advanceTimelines(double dt) {
        std::vector<TimelineStep> steps;
        if(dt <= 0.0) {
            return steps;
        }
        auto &labels = _runtime->playingTimelineLabels;
        size_t kept = 0;
        for(size_t i = 0; i < labels.size(); ++i) {
            const std::string label = labels[i];
            const auto it = _runtime->timelines.find(label);
            if(it == _runtime->timelines.end()) {
                continue;
            }
            auto &state = it->second;
            steps.push_back({ &state, state.currentTime });
            if(!state.playing) {
                continue;
            }
            if(state.control ? advanceControlTimeline(state, dt)
                             : advanceClock(state, dt)) {
                labels[kept++] = label;
            } else {
                _runtime->pendingEvents.push_back({ 1, label, {} });
            }
        }
        labels.resize(kept);
        return steps;
    }

    // Return false when the timeline stops.
    bool Player::advanceControlTimeline(detail::TimelineState &state,
                                        double dt) {
        const auto &control = *state.control;
        const double lastTime =
            control.lastTime >= 0.0 ? control.lastTime : state.totalFrames;
        if(!state.controlInitialized) {
            seekTimeline(state, std::max(state.currentTime, 0.0));
        }

        // An explicit false override bypasses the authored loop interval.
        const bool loopDisabled = state.loopOverrideSet && !state.loop;
        if(!loopDisabled && control.loopBegin >= 0.0 &&
           control.loopEnd > control.loopBegin) {
            return advanceLoopInterval(state, dt);
        }
        runTimelineTo(state, state.currentTime + dt, true);
        stepDifferenceTracks(*_runtime->activeMotion->compiled, state, dt);
        // A loop override without an authored interval wraps from zero.
        if(!loopDisabled && control.loopBegin < 0.0 && state.loop &&
           lastTime <= state.currentTime) {
            state.currentTime = 0.0;
            seekTimeline(state, 0.0);
            return true;
        }
        return continueBefore(state, lastTime);
    }

    bool Player::advanceLoopInterval(detail::TimelineState &state, double dt) {
        const double loopBegin = state.control->loopBegin;
        const double loopEnd = state.control->loopEnd;
        double remaining = dt;
        while(remaining > 0.0 && state.currentTime + remaining >= loopEnd) {
            const double segment = std::max(loopEnd - state.currentTime, 0.0);
            if(segment > 0.0) {
                runTimelineTo(state, loopEnd, false);
                remaining -= segment;
            } else {
                // Already at loopEnd: use some time so the loop always ends.
                remaining -= std::min(remaining, 1.0);
            }
            state.currentTime = loopBegin;
            seekTimeline(state, loopBegin);
        }
        runTimelineTo(state, state.currentTime + remaining, true);
        stepDifferenceTracks(*_runtime->activeMotion->compiled, state,
                             remaining);

        if(state.blendAutoStop && !state.blendAnimator.pending()) {
            state.playing = false;
            return false;
        }
        return true;
    }

    // Move the track cursors to `time` and apply the frame in effect there.
    void Player::seekTimeline(detail::TimelineState &state, double time) {
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto tracks = compiled.timelineTracks(*state.control);
        // A re-seek of a running timeline (loop wrap, rewind) keeps the
        // current diff-track values. The next keyframe then moves on from the
        // value on screen. Zero values here made an idle loop whose end
        // differs from 0 jump back to 0 at each wrap (After 待機ループ00
        // head_slant ends at -3: the head and eyes snapped by 3 every 421
        // frames). Only a fresh timeline (playTimeline clears
        // controlInitialized) starts at 0.
        if(!state.controlInitialized) {
            state.trackAnimators.clear();
        }
        state.trackAnimators.resize(tracks.size());
        state.trackCursors.assign(tracks.size(), -1);
        for(auto &animator : state.trackAnimators) {
            animator.hold(animator.currentValue);
        }
        for(size_t i = 0; i < tracks.size(); ++i) {
            const auto frames = compiled.timelineFrames(tracks[i]);
            int current = -1; // the last frame with a value
            int cursor = -1;
            for(size_t f = 0; f < frames.size() && !(frames[f].time > time);
                ++f) {
                cursor = static_cast<int>(f);
                if(!frames[f].isTypeZero) {
                    current = cursor;
                }
            }
            state.trackCursors[i] = cursor;
            if(current < 0) {
                continue;
            }
            const auto next = static_cast<size_t>(current) + 1;
            const double transition = next < frames.size()
                ? std::max(frames[next].time - time - 1.0, 0.0)
                : 0.0;
            applyTimelineFrame(state, i, frames[static_cast<size_t>(current)],
                               transition);
        }
        state.controlInitialized = true;
    }

    // Apply the frames between the track cursors and `time`.
    void Player::runTimelineTo(detail::TimelineState &state, double time,
                               bool inclusive) {
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto tracks = compiled.timelineTracks(*state.control);
        for(size_t i = 0; i < tracks.size(); ++i) {
            if((state.flags & 4) != 0 && tracks[i].instantVariable) {
                continue;
            }
            const auto frames = compiled.timelineFrames(tracks[i]);
            auto next = static_cast<size_t>(state.trackCursors[i] + 1);
            for(; next < frames.size() &&
                (inclusive ? frames[next].time <= time
                           : frames[next].time < time);
                ++next) {
                if(!frames[next].isTypeZero && next + 1 < frames.size()) {
                    applyTimelineFrame(
                        state, i, frames[next],
                        std::max(frames[next + 1].time - time - 1.0, 0.0));
                }
            }
            state.trackCursors[i] = static_cast<int>(next) - 1;
        }
        state.currentTime = time;
    }

    void Player::applyTimelineFrame(detail::TimelineState &state, size_t track,
                                    const detail::TimelineFrameRecord &frame,
                                    double transition) {
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto binding = compiled.timelineTracks(*state.control)[track];
        if((state.flags & 2) != 0 && !binding.instantVariable) {
            state.trackAnimators[track].move(frame.value, transition,
                                             frame.easingWeight);
        } else {
            requestVariable(
                _runtime->variables.slotOf(static_cast<int>(binding.variable)),
                frame.value, transition, frame.easingWeight);
        }
    }

    void Player::setTimelineBlend(const std::string &label, bool autoStop,
                                  double value, double transition,
                                  double ease) {
        const auto it = _runtime->timelines.find(label);
        if(it == _runtime->timelines.end()) {
            return;
        }
        auto &state = it->second;
        state.blendAutoStop = autoStop;
        state.blendAnimator.move(static_cast<float>(value), transition,
                                 blendEaseWeight(ease));
        if(transition <= 0.0) {
            state.blendRatio = value;
        }
    }

} // namespace motion
