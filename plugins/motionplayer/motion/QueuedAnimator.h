//
// Queued value animator of the E-mote controls and timeline tracks.
//
#pragma once

#include <deque>

namespace motion::detail {

    struct AnimatorKeyframe {
        float value = 0.0f;
        float duration = 0.0f;
        float weight = 1.0f;
    };

    // Moves one value through a queue of keyframes.
    struct QueuedAnimator {
        std::deque<AnimatorKeyframe> queue;
        bool active = false;
        float currentValue = 0.0f;
        float startValue = 0.0f;
        float targetValue = 0.0f;
        float progress = 1.0f;
        float duration = 0.0f;
        float weight = 1.0f;

        [[nodiscard]] bool pending() const { return active || !queue.empty(); }
        // Drop the queue and hold `value`.
        void hold(float value) {
            queue.clear();
            active = false;
            currentValue = startValue = targetValue = value;
            progress = 1.0f;
            duration = 0.0f;
        }
        // Add a keyframe, or hold `value` when there is no transition time.
        void move(float value, double transition, double weight);
        void step(double dt);
    };

} // namespace motion::detail
