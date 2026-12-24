#include "FrameReport.h"

#include "YoghourtMotionFrame.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

// core 侧定义（core/visual/RenderManager.h）。这里前向声明以避免把
// visual 的头文件引入平台适配层。
const char *TVPGetActiveRenderManagerName();
bool TVPGetOglAccurateRender();

namespace yoghourt_spatial_adapter {

void FrameReport::beginFrame() {
    frameIndex_ = 0;
    if (collector_) return;
    const char *flag = std::getenv("YOGHOURT_TELEMETRY");
    if (!flag || std::strcmp(flag, "1") != 0) return;
    const char *sessionID = std::getenv("YOGHOURT_SESSION_ID");
    collector_ = new yoghourt_telemetry::TelemetryCollector(
        sessionID ? sessionID : "",
        std::make_unique<yoghourt_telemetry::StdoutOutputSink>());
}

// Native presentation reports no GPU completion, so complete the sample now
// without a GPU time.
void FrameReport::recordNativeFrame() {
    if (!collector_) return;
    frameIndex_ = collector_->onFrameSubmitted();
    if (frameIndex_ != 0) collector_->onFrameCompleted(frameIndex_, 0, false);
}

void FrameReport::recordDroppedFrame() {
    ++counts_.dropped;
    if (collector_) collector_->onRingBusyDrop();
}

void FrameReport::recordFallback(const char *reason) {
    ++counts_.fallbacks;
    if (collector_) collector_->onPipelineFailure(reason);
    std::fprintf(stderr, "[Yoghourt] KrKr spatial disabled: %s\n", reason);
}

void FrameReport::recordSubmission(Clock::time_point start, Clock::time_point copied, size_t inFlight) {
    using Milliseconds = std::chrono::duration<double, std::milli>;
    ++counts_.submitted;
    counts_.maxInFlight = std::max<uint64_t>(counts_.maxInFlight, inFlight);
    counts_.samples[counts_.sampleCursor] = {Milliseconds(Clock::now() - start).count(),
                                             Milliseconds(copied - start).count()};
    counts_.sampleCursor = (counts_.sampleCursor + 1) % counts_.samples.size();
    counts_.sampleCount = std::min(counts_.sampleCount + 1, counts_.samples.size());
}

void FrameReport::recordStages(double tickMs, double renderMs, double swapMs) {
    if (collector_ && frameIndex_ != 0) {
        // render manager 是懒选择的，可能晚于 collector 构造，因此在帧边界
        // 上报而不是在 collector 启动时；collector 内部保证只记一次。
        const char *rendererName = TVPGetActiveRenderManagerName();
        if (rendererName && *rendererName) {
            collector_->onRendererSelected(rendererName, TVPGetOglAccurateRender());
        }
        collector_->onFrameStages(frameIndex_, tickMs, renderMs, swapMs);
    }
    yoghourt_telemetry::motion_frame::finish(frameIndex_, tickMs);
    frameIndex_ = 0;
}

void FrameReport::logFirstFrame(int width, int height, const char *scaler) {
    if (counts_.firstFrameLogged) return;
    std::fprintf(stdout,
                 "[Yoghourt] SPATIAL engine=kirikiri bridge=iosurface-metal source=%dx%d sync=metal-shared-event buffers=3 scaler=%s\n",
                 width, height, scaler);
    std::fflush(stdout);
    counts_.firstFrameLogged = true;
}

void FrameReport::logMetricsIfDue(uint64_t completedFrames, size_t inFlight) {
    const auto now = Clock::now();
    if (counts_.logged == Clock::time_point{}) {
        counts_.logged = now;
        return;
    }
    const double seconds = std::chrono::duration<double>(now - counts_.logged).count();
    if (seconds < 1.0) return;

    struct Percentiles {
        double p50, p95;
    };
    const auto percentiles = [this](auto valueOf) -> Percentiles {
        const size_t count = counts_.sampleCount;
        if (count == 0) return {0.0, 0.0};
        std::array<double, 256> sorted{};
        std::transform(counts_.samples.begin(), counts_.samples.begin() + count, sorted.begin(), valueOf);
        std::sort(sorted.begin(), sorted.begin() + count);
        return {sorted[static_cast<size_t>((count - 1) * 0.50)],
                sorted[static_cast<size_t>((count - 1) * 0.95)]};
    };
    const auto submit = percentiles([](const Sample &s) { return s.totalMs; });
    char phases[160] = {};
    if (collector_) {
        const auto copy = percentiles([](const Sample &s) { return s.copyMs; });
        const auto present = percentiles([](const Sample &s) { return s.totalMs - s.copyMs; });
        std::snprintf(phases, sizeof(phases),
                      " copyCPU.p50=%.3fms copyCPU.p95=%.3fms presentCPU.p50=%.3fms presentCPU.p95=%.3fms",
                      copy.p50, copy.p95, present.p50, present.p95);
    }
    std::fprintf(stdout,
                 "[Yoghourt] KrKr spatial metrics submitCPU.p50=%.3fms submitCPU.p95=%.3fms submittedFPS=%.1f completedFPS=%.1f droppedScalingFrames=%llu fallback=%llu inFlight=%zu maxInFlight=%llu%s\n",
                 submit.p50, submit.p95,
                 (counts_.submitted - counts_.loggedSubmitted) / seconds,
                 (completedFrames - counts_.loggedCompleted) / seconds,
                 (unsigned long long)counts_.dropped,
                 (unsigned long long)counts_.fallbacks,
                 inFlight,
                 (unsigned long long)counts_.maxInFlight, phases);
    std::fflush(stdout);
    counts_.logged = now;
    counts_.loggedSubmitted = counts_.submitted;
    counts_.loggedCompleted = completedFrames;
}

void FrameReport::finish() {
    // Stops the worker. Late Metal callbacks still use the collector, so do
    // not delete it.
    if (collector_) collector_->shutdown(yoghourt_telemetry::TelemetryCollector::kShutdownDrainTimeoutMs);
    frameIndex_ = 0;
    counts_ = {};
}

uint64_t FrameReport::onFrameSubmitted() {
    frameIndex_ = collector_->onFrameSubmitted();
    return frameIndex_;
}

void FrameReport::onFramePresented(uint64_t frameIndex) { collector_->onFramePresented(frameIndex); }

void FrameReport::onFrameCompleted(uint64_t frameIndex, uint64_t gpuDurationNs, bool succeeded) {
    collector_->onFrameCompleted(frameIndex, gpuDurationNs, succeeded);
}

void FrameReport::onOutputRebuild(uint32_t oldWidth, uint32_t oldHeight, uint32_t newWidth, uint32_t newHeight) {
    collector_->onOutputRebuild(oldWidth, oldHeight, newWidth, newHeight);
}

void FrameReport::onPipelineFailure(const char *reason) { collector_->onPipelineFailure(reason); }

} // namespace yoghourt_spatial_adapter
