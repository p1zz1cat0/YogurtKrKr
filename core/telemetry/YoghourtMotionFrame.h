#pragma once

#include <chrono>
#include <cstdio>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <string_view>

namespace yoghourt_telemetry::motion_frame {
using Clock = std::chrono::steady_clock;

struct Phase {
    double ms = 0;
    unsigned calls = 0;
};

// The keys are string literals from Scope.
using Phases = std::map<std::string_view, Phase>;

// The scheduler and its frame-stage callback run on the same thread.
inline thread_local bool collecting = false;
inline thread_local Phases current;

// Adds the self time of a block to the current frame. The time of a nested
// Scope belongs only to the nested Scope, thus the phases of a frame can be
// added together.
class Scope {
public:
    explicit Scope(const char *name) : name_(name), parent_(innermost_) {
        innermost_ = this;
    }
    ~Scope() {
        const double elapsed =
            std::chrono::duration<double, std::milli>(Clock::now() - start_).count();
        innermost_ = parent_;
        if(parent_)
            parent_->nested_ += elapsed;
        if(!collecting)
            return;
        auto &phase = current[name_];
        phase.ms += elapsed - nested_;
        ++phase.calls;
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;

private:
    static inline thread_local Scope *innermost_ = nullptr;

    const char *name_;
    Scope *parent_;
    double nested_ = 0;
    Clock::time_point start_ = Clock::now();
};

// Writes " name=ms/calls" for each phase. "other" is the part of the tick that
// no phase measured. The divisor gives the mean of a number of frames.
inline std::string describe(const Phases &phases, double tick, unsigned divisor = 1) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(3);
    double other = tick;
    for(const auto &[name, phase] : phases) {
        other -= phase.ms;
        text << ' ' << name << '=' << phase.ms / divisor << '/'
             << static_cast<double>(phase.calls) / divisor;
    }
    text << " other=" << other / divisor;
    return text.str();
}

inline void finish(unsigned long long index, double tick) {
    static thread_local auto start = Clock::now();
    static thread_local Phases sum, worst;
    static thread_local unsigned long long worstIndex = 0;
    static thread_local unsigned frames = 0;
    static thread_local double worstTick = 0, tickSum = 0;

    if(index && collecting) {
        ++frames;
        tickSum += tick;
        for(const auto &[name, phase] : current) {
            sum[name].ms += phase.ms;
            sum[name].calls += phase.calls;
        }
        if(!current.empty() && (!worstIndex || tick > worstTick)) {
            worst = current;
            worstIndex = index;
            worstTick = tick;
        }
    }
    current.clear();
    collecting = true;
    if(Clock::now() - start < std::chrono::seconds(1))
        return;
    if(worstIndex) {
        std::printf("[motion.frame] frames=%u meanTickMs=%.3f mean=[%s ] "
                    "worstFrame=%llu tickMs=%.3f worst=[%s ]\n",
                    frames, tickSum / frames, describe(sum, tickSum, frames).c_str(),
                    worstIndex, worstTick, describe(worst, worstTick).c_str());
    }
    start = Clock::now();
    sum.clear();
    worst.clear();
    worstIndex = 0;
    frames = 0;
    worstTick = tickSum = 0;
}
}
