#include "SpatialOutput.h"

#import <Metal/Metal.h>

#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace yoghourt_spatial_adapter {

using yoghourt_spatial::MetalTextureFrame;
using yoghourt_spatial::Options;
using yoghourt_spatial::PixelFormat;
using yoghourt_spatial::Presenter;
using yoghourt_surface_relay::EGLSharedEventAPI;
using yoghourt_surface_relay::IOSurfaceRing;
using yoghourt_surface_relay::IOSurfaceRingConfig;

namespace {

bool HasExtension(const char *extensions, const char *name) {
    if (!extensions || !name || !name[0]) return false;
    const size_t length = std::strlen(name);
    for (const char *found = std::strstr(extensions, name); found;
         found = std::strstr(found + length, name)) {
        const bool startsToken = found == extensions || found[-1] == ' ';
        const bool endsToken = found[length] == '\0' || found[length] == ' ';
        if (startsToken && endsToken) return true;
    }
    return false;
}

id<MTLDevice> QueryMetalDevice(EGLDisplay display) {
    const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
    if (!HasExtension(extensions, "EGL_ANGLE_iosurface_client_buffer")) {
        std::fprintf(stderr, "[Yoghourt] KrKr spatial fallback: required ANGLE IOSurface extensions unavailable\n");
        return nil;
    }
    auto queryDisplay = reinterpret_cast<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDisplayAttribEXT"));
    auto queryDevice = reinterpret_cast<PFNEGLQUERYDEVICEATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDeviceAttribEXT"));
    if (!queryDisplay || !queryDevice) return nil;
    EGLAttrib deviceAttribute = 0;
    if (!queryDisplay(display, EGL_DEVICE_EXT, &deviceAttribute)) return nil;
    auto queryDeviceString = reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(
        eglGetProcAddress("eglQueryDeviceStringEXT"));
    const auto device = reinterpret_cast<EGLDeviceEXT>(deviceAttribute);
    if (queryDeviceString &&
        !HasExtension(queryDeviceString(device, EGL_EXTENSIONS), "EGL_ANGLE_device_metal")) {
        return nil;
    }
    EGLAttrib metalAttribute = 0;
    if (!queryDevice(device,
                     EGL_METAL_DEVICE_ANGLE,
                     &metalAttribute)) {
        return nil;
    }
    return (__bridge id<MTLDevice>)(reinterpret_cast<void *>(metalAttribute));
}

EGLSharedEventAPI LoadSharedEventSync(EGLDisplay display) {
    EGLSharedEventAPI api;
    const char *extensions = eglQueryString(display, EGL_EXTENSIONS);
    if (!HasExtension(extensions, "EGL_ANGLE_metal_shared_event_sync")) return api;
    api.createSync = reinterpret_cast<PFNEGLCREATESYNCPROC>(eglGetProcAddress("eglCreateSync"));
    api.destroySync = reinterpret_cast<PFNEGLDESTROYSYNCPROC>(eglGetProcAddress("eglDestroySync"));
    api.waitSync = reinterpret_cast<PFNEGLWAITSYNCPROC>(eglGetProcAddress("eglWaitSync"));
    api.copyMetalSharedEvent = reinterpret_cast<PFNEGLCOPYMETALSHAREDEVENTANGLEPROC>(
        eglGetProcAddress("eglCopyMetalSharedEventANGLE"));
    return api;
}

} // namespace

bool SpatialOutput::attachLayer(NSWindow *window, id<MTLDevice> device) {
    NSView *view = window.contentView;
    if (!view) return false;
    view.wantsLayer = YES;
    if (!layer_) {
        layer_ = [CAMetalLayer layer];
        layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer_.framebufferOnly = NO;
        layer_.maximumDrawableCount = 3;
        layer_.opaque = YES;
        layer_.hidden = YES;
        [view.layer addSublayer:layer_];
    }
    if (layer_.superlayer != view.layer) {
        [layer_ removeFromSuperlayer];
        [view.layer addSublayer:layer_];
    }
    layer_.device = device;
    layer_.frame = view.bounds;
    const CGFloat scale = std::max<CGFloat>(1.0, window.backingScaleFactor);
    layer_.contentsScale = scale;
    layer_.drawableSize = CGSizeMake(
        std::max<CGFloat>(1.0, view.bounds.size.width * scale),
        std::max<CGFloat>(1.0, view.bounds.size.height * scale));
    return true;
}

const char *SpatialOutput::prepare(const Request &request) {
    id<MTLDevice> device = QueryMetalDevice(request.display);
    if (!device || !attachLayer(request.window, device)) return "Metal device or overlay unavailable";
    const EGLSharedEventAPI syncAPI = LoadSharedEventSync(request.display);
    if (!syncAPI.valid()) return "ANGLE Metal shared events unavailable";

    IOSurfaceRingConfig config;
    config.display = request.display;
    config.config = request.config;
    config.metalDevice = (__bridge void *)device;
    config.width = request.width;
    config.height = request.height;
    config.syncAPI = syncAPI;
    if (ring_ && context_ == request.context && ring_->matches(config) && !ring_->countersExhausted()) {
        return nullptr;
    }

    release();
    ring_ = std::make_unique<IOSurfaceRing>();
    if (!ring_->rebuild(config)) {
        release();
        return "shared resource creation failed";
    }
    ring_->setDeferredFree(holding_);
    context_ = request.context;

    Options options;
    options.scaler = request.scaler;
    options.enableOverlayMask = false;
    options.telemetryObserver = request.observer;
    presenter_ = std::make_unique<Presenter>((__bridge void *)layer_, request.width, request.height, options);
    if (!presenter_->isActive()) {
        release();
        return "SpatialPresenter initialization failed";
    }
    return nullptr;
}

SpatialOutput::Slot *SpatialOutput::acquire() { return ring_->acquire(); }

GLuint SpatialOutput::beginWrite(Slot *slot) {
    if (!ring_->waitPreviousMetalDone(slot)) {
        std::fprintf(stderr, "[Yoghourt] KrKr spatial copy failed: metalDone wait egl=0x%x\n", eglGetError());
        return 0;
    }
    // Keep the window surface current. Surface changes make ANGLE wait for
    // Metal scheduling; the slot framebuffer needs no surface change.
    const GLuint framebuffer = ring_->framebufferOf(slot);
    if (!framebuffer) {
        std::fprintf(stderr, "[Yoghourt] KrKr spatial copy failed: IOSurface FBO egl=0x%x\n", eglGetError());
    }
    return framebuffer;
}

bool SpatialOutput::endWrite(Slot *slot) {
    if (ring_->signalAngleReady(slot)) return true;
    std::fprintf(stderr, "[Yoghourt] KrKr spatial copy failed: ready signal egl=0x%x\n", eglGetError());
    return false;
}

struct SpatialOutput::Submission {
    SpatialOutput *output;
    Slot *slot;
};

// Runs on a Metal thread. release() waits for it, so ring_ is alive.
void SpatialOutput::complete(void *context, bool succeeded) {
    const std::unique_ptr<Submission> submission(static_cast<Submission *>(context));
    SpatialOutput *output = submission->output;
    if (!succeeded) output->failed_.store(true, std::memory_order_release);
    output->completed_.fetch_add(1, std::memory_order_relaxed);
    output->ring_->complete(submission->slot, succeeded);
}

const char *SpatialOutput::submit(Slot *slot) {
    if (!ring_->assignMetalDone(slot)) return "shared-event counter exhausted";
    auto submission = std::make_unique<Submission>(Submission{this, slot});
    const MetalTextureFrame frame(ring_->textureOf(slot),
                                  ring_->width(),
                                  ring_->height(),
                                  PixelFormat::bgra8Unorm,
                                  ring_->angleReadyEvent(),
                                  ring_->angleReadyValueOf(slot),
                                  ring_->metalDoneEvent(),
                                  ring_->metalDoneValueOf(slot),
                                  complete,
                                  submission.get());
    layer_.hidden = NO;
    if (!presenter_->present(frame)) return "SpatialPresenter external submission rejected";
    submission.release(); // complete() deletes it.
    lastSubmitted_ = slot;
    return nullptr;
}

void SpatialOutput::cancel(Slot *slot) { ring_->forceFree(slot); }

void SpatialOutput::hide() { layer_.hidden = YES; }

void SpatialOutput::release() {
    if (presenter_) presenter_->drain();
    presenter_.reset();
    lastSubmitted_ = nullptr;
    if (ring_) ring_->reset();
    ring_.reset();
    context_ = EGL_NO_CONTEXT;
    // A failure of the released frames is not a failure of the next ones.
    failed_.store(false, std::memory_order_release);
}

void SpatialOutput::close() {
    [layer_ removeFromSuperlayer];
    release();
    layer_ = nil;
    completed_.store(0, std::memory_order_relaxed);
    holding_ = false;
}

void SpatialOutput::holdCompletions(bool hold) {
    holding_ = hold;
    if (!ring_) return;
    ring_->setDeferredFree(hold);
    if (!hold) ring_->flushDeferredFree();
}

bool SpatialOutput::lastCopy(void **texture, void **readyEvent, unsigned long long *readyValue) const {
    if (!holding_ || !lastSubmitted_) return false;
    *texture = ring_->textureOf(lastSubmitted_);
    *readyEvent = ring_->angleReadyEvent();
    *readyValue = ring_->angleReadyValueOf(lastSubmitted_);
    return *texture && *readyEvent && *readyValue != 0;
}

} // namespace yoghourt_spatial_adapter
