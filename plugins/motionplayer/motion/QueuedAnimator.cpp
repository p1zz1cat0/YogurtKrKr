#include "QueuedAnimator.h"

#include <algorithm>
#include <cmath>

namespace motion::detail {

    void QueuedAnimator::move(float value, double transition, double weight) {
        if(transition <= 0.0) {
            hold(value);
            return;
        }
        queue.push_back({ value, static_cast<float>(transition),
                          static_cast<float>(weight) });
    }

    void QueuedAnimator::step(double dt) {
        double remaining = std::max(dt, 0.0);
        while(remaining > 0.0) {
            if(!active) {
                if(queue.empty()) {
                    return;
                }
                const auto frame = queue.front();
                queue.pop_front();
                startValue = currentValue;
                targetValue = frame.value;
                duration = std::max(frame.duration, 0.000001f);
                weight = frame.weight;
                progress = 0.0f;
                active = true;
            }

            const double remainingDuration = static_cast<double>(duration) *
                std::max(0.0f, 1.0f - progress);
            const double consume = std::min(remaining, remainingDuration);
            progress = static_cast<float>(
                std::min(1.0,
                         static_cast<double>(progress) +
                             consume / static_cast<double>(duration)));

            const double ratio =
                std::pow(std::clamp(static_cast<double>(progress), 0.0, 1.0),
                         static_cast<double>(weight));
            currentValue = static_cast<float>(
                startValue + (targetValue - startValue) * ratio);
            remaining -= consume;

            if(progress >= 1.0f) {
                currentValue = targetValue;
                active = false;
            }
            if(consume <= 0.0) {
                return;
            }
        }
    }

} // namespace motion::detail
