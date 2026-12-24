#pragma once

#include <string>
#include <utility>
#include <vector>

namespace motion::detail {

    // A logical save, not a simulation checkpoint. Slot numbers belong to
    // one Player tree. A new tree can assign different numbers to the names.
    struct PlaybackState {
        struct Timeline {
            std::string label;
            int flags;
            bool loop;
            bool loopOverride;
            double currentTime;
            double totalFrames;
            double blendRatio;
        };

        std::string chara;
        std::string motion;
        std::string outline;
        double tickMs = 0;
        bool speed = true;
        using Variables = std::vector<std::pair<std::string, double>>;
        Variables variables;
        std::vector<Timeline> timelines;
    };

} // namespace motion::detail
