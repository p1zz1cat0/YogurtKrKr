#pragma once

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>

#include "IOSurfaceRing.h"
#include "YoghourtSpatialPresenter.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace yoghourt_spatial_adapter {

// Takes frames from GL to the scaled Metal layer above the game view. Owns
// the layer, the shared slots and the presenter. Functions that can fail
// return the reason; the caller selects what happens next.
class SpatialOutput {
public:
    using Slot = yoghourt_surface_relay::IOSurfaceRing::Slot;

    struct Request {
        EGLDisplay display;
        EGLConfig config;
        EGLContext context;
        NSWindow *window;
        int width;
        int height;
        yoghourt_spatial::ScalerMode scaler;
        // Can be null. Must live until the process exits.
        yoghourt_spatial::FrameTelemetryObserver *observer;
    };

    // Makes the resources for the request, or keeps the current ones when
    // they agree. Returns null when the output is ready.
    const char *prepare(const Request &request);

    // Null when all slots are in use.
    Slot *acquire();
    // Returns the framebuffer to draw into, or zero.
    GLuint beginWrite(Slot *slot);
    bool endWrite(Slot *slot);
    // Shows the slot. Returns null when the frame is submitted. The slot is
    // then free after the GPU completes the frame.
    const char *submit(Slot *slot);
    // Frees a slot that is not submitted.
    void cancel(Slot *slot);

    // Returns true one time after the GPU failed a submitted frame.
    bool takeAsyncFailure() { return failed_.exchange(false, std::memory_order_acq_rel); }
    uint64_t completedFrames() const { return completed_.load(std::memory_order_relaxed); }
    size_t inFlight() const { return ring_ ? ring_->inFlight() : 0; }

    void hide();
    // Waits for submitted frames, then releases the slots and the presenter.
    void release();
    // Releases everything and removes the layer.
    void close();

    // Self-test only. Held slots stay in use after the GPU completes them.
    void holdCompletions(bool hold);
    bool lastCopy(void **texture, void **readyEvent, unsigned long long *readyValue) const;

private:
    struct Submission;
    static void complete(void *context, bool succeeded);
    bool attachLayer(NSWindow *window, id<MTLDevice> device);

    CAMetalLayer *layer_ = nil;
    EGLContext context_ = EGL_NO_CONTEXT;
    std::unique_ptr<yoghourt_surface_relay::IOSurfaceRing> ring_;
    // After ring_: the presenter must go first.
    std::unique_ptr<yoghourt_spatial::Presenter> presenter_;
    Slot *lastSubmitted_ = nullptr;
    std::atomic_bool failed_{false};
    std::atomic<uint64_t> completed_{0};
    bool holding_ = false;
};

} // namespace yoghourt_spatial_adapter
