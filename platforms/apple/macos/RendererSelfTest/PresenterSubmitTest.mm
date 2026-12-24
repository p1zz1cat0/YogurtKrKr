#include "PresenterSubmitTest.h"

#include "YoghourtSpatialPresenter.h"

#import <QuartzCore/CAMetalLayer.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

namespace {

using yoghourt_spatial::MetalTextureFrame;
using yoghourt_spatial::Options;
using yoghourt_spatial::PixelFormat;
using yoghourt_spatial::Presenter;
using yoghourt_spatial::ScalerMode;

struct AsyncCompletionState {
    std::atomic_bool completed{false};
    std::atomic_bool succeeded{false};
};

void RecordAsyncCompletion(void *context, bool succeeded) {
    auto *state = static_cast<AsyncCompletionState *>(context);
    state->succeeded.store(succeeded, std::memory_order_release);
    state->completed.store(true, std::memory_order_release);
}

bool SubmitsBeforeInputIsReady(NSView *view, id<MTLDevice> device, ScalerMode scaler, int drawableSize) {
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.device = device;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.framebufferOnly = NO;
    layer.frame = CGRectMake(0, 0, drawableSize, drawableSize);
    layer.drawableSize = CGSizeMake(drawableSize, drawableSize);
    [view.layer addSublayer:layer];

    MTLTextureDescriptor *descriptor =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:8
                                                          height:8
                                                       mipmapped:NO];
    descriptor.storageMode = MTLStorageModeShared;
    descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite |
                       MTLTextureUsageRenderTarget;
    id<MTLTexture> texture = [device newTextureWithDescriptor:descriptor];
    id<MTLSharedEvent> waitEvent = [device newSharedEvent];
    id<MTLSharedEvent> signalEvent = [device newSharedEvent];
    Options options;
    options.scaler = scaler;
    Presenter presenter((__bridge void *)layer, 8, 8, options);
    AsyncCompletionState completion;
    MetalTextureFrame frame((__bridge void *)texture,
                            8,
                            8,
                            PixelFormat::bgra8Unorm,
                            (__bridge void *)waitEvent,
                            41,
                            (__bridge void *)signalEvent,
                            73,
                            RecordAsyncCompletion,
                            &completion);
    const auto start = std::chrono::steady_clock::now();
    const bool submitted = presenter.present(frame);
    const auto submitElapsed = std::chrono::steady_clock::now() - start;
    const bool returnedBeforeSignal = submitted &&
        submitElapsed < std::chrono::seconds(1) &&
        !completion.completed.load(std::memory_order_acquire) &&
        waitEvent.signaledValue < 41;
    waitEvent.signaledValue = 41;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!completion.completed.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < deadline) {
        glfwPollEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const bool completed = completion.completed.load(std::memory_order_acquire) &&
                           completion.succeeded.load(std::memory_order_acquire) &&
                           signalEvent.signaledValue >= 73;
    presenter.drain();
    [layer removeFromSuperlayer];
    return returnedBeforeSignal && completed;
}

} // namespace

bool RunPresenterSubmitTest(NSView *view, id<MTLDevice> device) {
    struct Case {
        const char *name;
        ScalerMode scaler;
        int drawableSize;
    };
    for (const Case &test : {Case{"metalfx 4x", ScalerMode::metalFX, 32}, Case{"cunny 2x", ScalerMode::cuNNy, 16},
                             Case{"metalfx 1x", ScalerMode::metalFX, 8}, Case{"linear 4x", ScalerMode::linear, 32}}) {
        if (SubmitsBeforeInputIsReady(view, device, test.scaler, test.drawableSize)) continue;
        std::fprintf(stderr, "[Yoghourt] ERROR presenter submit: %s\n", test.name);
        return false;
    }
    return true;
}
