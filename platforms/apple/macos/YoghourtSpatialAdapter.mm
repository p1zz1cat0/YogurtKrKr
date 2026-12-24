#import <AppKit/AppKit.h>

#include "YoghourtSpatialAdapter.h"
#include "YoghourtSpatialAdapter/FramePacer.h"
#include "YoghourtSpatialAdapter/FrameReport.h"
#include "YoghourtSpatialAdapter/SourceCopy.h"
#include "YoghourtSpatialAdapter/SpatialOutput.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace {

using namespace yoghourt_spatial_adapter;
using yoghourt_spatial::ScalerMode;

// The inputs that a fallback decision depends on.
struct Generation {
    EGLDisplay display;
    EGLContext context;
    int width;
    int height;
    bool operator==(const Generation &) const = default;
};

struct Scaler {
    const char *name;
    ScalerMode mode;
};

SourceTexture gSource;
SourceCopy gCopy;
SpatialOutput gOutput;
FramePacer gPacer;
// Not destroyed: see FrameReport.
FrameReport &gReport = *new FrameReport;
// The generation that fell back to native presentation. Only a different
// generation tries the spatial path again.
std::optional<Generation> gDisabledGeneration;

// Empty when the launcher did not select the spatial path.
std::optional<Scaler> SelectedScaler() {
    const char *value = std::getenv("YOGHOURT_SPATIAL_SCALER");
    if (!value || !value[0]) return std::nullopt;
    for (const Scaler &scaler : {Scaler{"linear", ScalerMode::linear},
                                 Scaler{"cunny", ScalerMode::cuNNy},
                                 Scaler{"cunny+metalfx", ScalerMode::cuNNyPlusMetalFX}}) {
        if (std::strcmp(value, scaler.name) == 0) return scaler;
    }
    return Scaler{"metalfx", ScalerMode::metalFX};
}

void FallBack(const Generation &generation, const char *reason) {
    gDisabledGeneration = generation;
    gOutput.hide();
    gReport.recordFallback(reason);
}

// Returns false when the caller must present the native frame.
bool PresentSpatialFrame(EGLDisplay display, EGLConfig config, EGLContext context, NSWindow *window) {
    const auto scaler = SelectedScaler();
    if (!scaler) {
        gReport.recordNativeFrame();
        gOutput.hide();
        return false;
    }
    const Generation generation{display, context, gSource.width, gSource.height};
    if (gDisabledGeneration) {
        if (*gDisabledGeneration == generation) return false;
        gDisabledGeneration.reset();
        gOutput.release();
    }
    if (gOutput.takeAsyncFailure()) {
        FallBack(generation, "asynchronous Metal submission failed");
        return false;
    }
    if (const char *reason = gOutput.prepare({.display = display,
                                              .config = config,
                                              .context = context,
                                              .window = window,
                                              .width = gSource.width,
                                              .height = gSource.height,
                                              .scaler = scaler->mode,
                                              .observer = gReport.presenterObserver()})) {
        FallBack(generation, reason);
        return false;
    }

    SpatialOutput::Slot *slot = gOutput.acquire();
    if (!slot) {
        // The GPU is late. Drop this frame; do not block the engine.
        gReport.recordDroppedFrame();
        return true;
    }
    const size_t inFlight = gOutput.inFlight();
    const auto start = FrameReport::Clock::now();
    const GLuint framebuffer = gOutput.beginWrite(slot);
    const char *failure = framebuffer && gCopy.draw(gSource, framebuffer) && gOutput.endWrite(slot)
        ? nullptr : "ANGLE shared-texture copy or synchronization failed";
    const auto copied = FrameReport::Clock::now();
    if (!failure) failure = gOutput.submit(slot);
    if (failure) {
        gOutput.cancel(slot);
        FallBack(generation, failure);
        return false;
    }
    gReport.recordSubmission(start, copied, inFlight);
    gReport.logFirstFrame(gSource.width, gSource.height, scaler->name);
    return true;
}

} // namespace

extern "C" void YoghourtKrKrSpatialRegisterSourceTexture(
    unsigned int texture,
    int width,
    int height,
    float maxS,
    float maxT,
    bool flippedY) {
    gSource = {.name = texture,
               .width = width,
               .height = height,
               .maxS = std::clamp(maxS, 0.0f, 1.0f),
               .maxT = std::clamp(maxT, 0.0f, 1.0f),
               .flippedY = flippedY};
}

// VSync pacing. Each frame presents as soon as it is ready, then waits for a
// vsync that is newer than the previous frame start.
// A frame that misses a vsync lets the next frame start immediately. The
// display lost that vsync, so one more frame stays in the queue. The drawable
// pool is then empty, and nextDrawable sets the pace until a long stall
// empties the queue. Real sessions spend 35% to 95% of the time in that state.
// It adds about one refresh of latency, but the extra frame hides the next
// slow tick. A wait for a new vsync after each present removes the latency,
// but repeats more frames, and holds a 17 ms tick at half the refresh rate.
extern "C" bool YoghourtKrKrSpatialPresent(
    EGLDisplay display,
    EGLSurface windowSurface,
    EGLConfig config,
    EGLContext context,
    void *nativeWindow) {
    NSWindow *window = (__bridge NSWindow *)nativeWindow;
    gReport.beginFrame();
    bool presented = false;
    if (gSource.name != 0 && gSource.width > 0 && gSource.height > 0 &&
        display != EGL_NO_DISPLAY && windowSurface != EGL_NO_SURFACE &&
        context != EGL_NO_CONTEXT && window) {
        presented = PresentSpatialFrame(display, config, context, window);
    } else {
        gOutput.hide();
    }
    if (presented) gReport.logMetricsIfDue(gOutput.completedFrames(), gOutput.inFlight());

    if (!gPacer.enabled() || !window) return presented;
    // The pacer must run after both presentation paths, so this hook also
    // does the native swap.
    if (!presented && !eglSwapBuffers(display, windowSurface))
        std::fprintf(stderr, "[Yoghourt] ERROR renderer present failed error=0x%x\n", eglGetError());
    gPacer.waitForFrameStart(window);
    return true;
}

extern "C" void YoghourtKrKrSetFrameLimit(int fps) { gPacer.setLimit(fps); }

extern "C" void YoghourtKrKrTelemetryRecordFrameStages(double tickMs, double renderMs, double swapMs) {
    gReport.recordStages(tickMs, renderMs, swapMs);
}

extern "C" void YoghourtKrKrSpatialShutdown() {
    gPacer.stop();
    gCopy.release();
    gOutput.close();
    // After close(): it waits for the last frames, and the report counts them.
    gReport.finish();
    gSource = {};
    gDisabledGeneration.reset();
}

extern "C" void YoghourtKrKrSpatialTestingHoldCompletions(bool hold) { gOutput.holdCompletions(hold); }

extern "C" unsigned long long YoghourtKrKrSpatialTestingDroppedFrames() { return gReport.droppedFrames(); }

extern "C" unsigned long long YoghourtKrKrSpatialTestingSubmittedFrames() { return gReport.submittedFrames(); }

extern "C" bool YoghourtKrKrSpatialTestingLastCopy(
    void **texture, void **readyEvent, unsigned long long *readyValue) {
    return gOutput.lastCopy(texture, readyEvent, readyValue);
}
