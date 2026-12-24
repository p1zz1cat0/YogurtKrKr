#pragma once

#include "YoghourtSpatialPresenter.h"
#include "YoghourtTelemetryCollector.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace yoghourt_spatial_adapter {

// Counts frames, writes the metrics log, and feeds the session telemetry
// (YOGHOURT_TELEMETRY=1). Metal can call the observer until the process
// exits, so never destroy a report.
class FrameReport final : private yoghourt_spatial::FrameTelemetryObserver {
public:
    using Clock = std::chrono::steady_clock;

    // Call at each swap, also when the spatial path is off.
    void beginFrame();
    // The hooks for the presenter, or null when telemetry is off.
    yoghourt_spatial::FrameTelemetryObserver *presenterObserver() { return collector_ ? this : nullptr; }

    void recordNativeFrame();
    void recordDroppedFrame();
    void recordFallback(const char *reason);
    void recordSubmission(Clock::time_point start, Clock::time_point copied, size_t inFlight);
    void recordStages(double tickMs, double renderMs, double swapMs);

    void logFirstFrame(int width, int height, const char *scaler);
    void logMetricsIfDue(uint64_t completedFrames, size_t inFlight);

    // Writes the last telemetry and clears the counters.
    void finish();

    uint64_t submittedFrames() const { return counts_.submitted; }
    uint64_t droppedFrames() const { return counts_.dropped; }

private:
    uint64_t onFrameSubmitted() override;
    void onFramePresented(uint64_t frameIndex) override;
    void onFrameCompleted(uint64_t frameIndex, uint64_t gpuDurationNs, bool succeeded) override;
    void onOutputRebuild(uint32_t oldWidth, uint32_t oldHeight, uint32_t newWidth, uint32_t newHeight) override;
    void onPipelineFailure(const char *reason) override;

    struct Sample {
        double totalMs = 0;
        double copyMs = 0;
    };
    struct Counts {
        uint64_t submitted = 0;
        uint64_t dropped = 0;
        uint64_t fallbacks = 0;
        uint64_t maxInFlight = 0;
        std::array<Sample, 256> samples{};
        size_t sampleCount = 0;
        size_t sampleCursor = 0;
        Clock::time_point logged{};
        uint64_t loggedSubmitted = 0;
        uint64_t loggedCompleted = 0;
        bool firstFrameLogged = false;
    };
    Counts counts_;
    yoghourt_telemetry::TelemetryCollector *collector_ = nullptr;
    // Zero when this frame has no telemetry.
    uint64_t frameIndex_ = 0;
};

} // namespace yoghourt_spatial_adapter
