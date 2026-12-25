#import <AppKit/AppKit.h>

#include "RendererSelfTest.h"
#include "RendererSelfTest/EngineWindow.h"
#include "RendererSelfTest/PresenterSubmitTest.h"
#include "RendererSelfTest/SpatialStage.h"
#include "IOSurfaceRingComponentTest.h"
#include "RenderManager.h"
#include "tjsString.h"

#include <GLES2/gl2.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

namespace {

constexpr auto kSelfTestTimeout = std::chrono::seconds(12);

// Reports the step that failed, then lets the test stop.
bool Expect(bool condition, const char *test, const char *step) {
    if (!condition) std::fprintf(stderr, "[Yoghourt] ERROR %s: expected %s\n", test, step);
    return condition;
}

// The copy keeps colors and orientation, and leaves the engine's GL state.
bool TestCopyRestoresState(EngineWindow &window, const char *scaler) {
    constexpr const char *kTest = "spatial copy";
    SpatialStage stage(window, scaler);
    GLuint attachment = 0, framebuffer = 0;
    glActiveTexture(GL_TEXTURE0);
    glGenTextures(1, &attachment);
    glBindTexture(GL_TEXTURE_2D, attachment);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, attachment, 0);
    glActiveTexture(GL_TEXTURE3);
    glViewport(2, 3, 4, 5);
    glEnable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_STENCIL_TEST);
    glColorMask(GL_FALSE, GL_TRUE, GL_FALSE, GL_TRUE);

    bool passed = Expect(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
                         kTest, "a complete engine framebuffer");
    for (bool flipped : {false, true}) {
        if (!passed) break;
        stage.setSource(8, 8, flipped);
        const bool presented = stage.present();
        GLint restoredFramebuffer = 0, activeTexture = 0, viewport[4] = {};
        GLboolean colorMask[4] = {};
        glGetIntegerv(GL_FRAMEBUFFER_BINDING, &restoredFramebuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture);
        glGetIntegerv(GL_VIEWPORT, viewport);
        glGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        passed = Expect(presented, kTest, "an accepted frame") &&
            Expect(restoredFramebuffer == static_cast<GLint>(framebuffer), kTest, "the engine framebuffer") &&
            Expect(activeTexture == GL_TEXTURE3, kTest, "the engine texture unit") &&
            Expect(viewport[0] == 2 && viewport[1] == 3 && viewport[2] == 4 && viewport[3] == 5,
                   kTest, "the engine viewport") &&
            Expect(colorMask[0] == GL_FALSE && colorMask[1] == GL_TRUE &&
                   colorMask[2] == GL_FALSE && colorMask[3] == GL_TRUE, kTest, "the engine color mask") &&
            Expect(glIsEnabled(GL_BLEND) && glIsEnabled(GL_SCISSOR_TEST) &&
                   glIsEnabled(GL_DEPTH_TEST) && glIsEnabled(GL_STENCIL_TEST),
                   kTest, "the engine enable flags") &&
            Expect(eglGetCurrentSurface(EGL_DRAW) == window.surface &&
                   eglGetCurrentSurface(EGL_READ) == window.surface &&
                   eglGetCurrentContext() == window.context, kTest, "the engine surface and context") &&
            Expect(glGetError() == GL_NO_ERROR, kTest, "no GL error") &&
            Expect(stage.showsSource(), kTest, flipped ? "the flipped source" : "the source");
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &attachment);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    return passed;
}

// A failed first frame disables the spatial path until the source changes.
// The adapter must not try again on each frame.
bool TestFallbackIsNotRetried(EngineWindow &window) {
    constexpr const char *kTest = "spatial fallback";
    SpatialStage stage(window, "metalfx");
    stage.setSource(8, 8);
    stage.breakSurfaceCreation(true);
    if (!Expect(!stage.present(), kTest, "a rejected frame")) return false;
    stage.breakSurfaceCreation(false);
    if (!Expect(!stage.present(), kTest, "no retry for the same source")) return false;

    stage.setSource(6, 4);
    return Expect(stage.present(), kTest, "recovery after a new source size") &&
        Expect(stage.showsSource(), kTest, "the new source");
}

// A context change makes new resources. GL names of the old context are not
// valid, also when a fallback already released the old resources.
bool TestNewContext(EngineWindow &window, bool afterFallback) {
    const char *test = afterFallback ? "new context after fallback" : "new context";
    EGLContext context = window.makeContext();
    if (!Expect(context != EGL_NO_CONTEXT, test, "a second context")) return false;
    bool passed = false;
    {
        SpatialStage stage(window, "metalfx");
        stage.setSource(8, 8);
        passed = Expect(stage.present(), test, "a frame in the first context");
        if (afterFallback) {
            stage.setSource(6, 4);
            stage.breakSurfaceCreation(true);
            passed = passed && Expect(!stage.present(), test, "a rejected frame");
            stage.breakSurfaceCreation(false);
        }
        passed = passed && Expect(window.makeCurrent(context), test, "a current second context");
        stage.setSource(8, 8);
        passed = passed && Expect(stage.present(), test, "a frame in the second context") &&
            Expect(stage.showsSource(), test, "the source in the second context") &&
            Expect(glGetError() == GL_NO_ERROR, test, "no GL error");
    }
    passed = Expect(window.makeCurrent(window.context), test, "the first context again") && passed;
    eglDestroyContext(window.display, context);
    return passed;
}

// A late GPU costs frames. It does not block the engine or stop the output.
bool TestLateGPUDropsFrames(EngineWindow &window) {
    constexpr const char *kTest = "late GPU";
    SpatialStage stage(window, "metalfx");
    stage.setSource(8, 8);
    for (int i = 0; i < 4; ++i) {
        if (!Expect(stage.present(), kTest, "an accepted frame")) return false;
    }
    if (!Expect(stage.submittedFrames() == 3 && stage.droppedFrames() == 1, kTest,
                "three submitted frames and one dropped frame")) return false;
    stage.holdFrames(false);
    return Expect(stage.presentUntilSubmitted(), kTest, "a submitted frame after the GPU completes");
}

bool TestResize(EngineWindow &window) {
    constexpr const char *kTest = "resize";
    SpatialStage stage(window, "metalfx");
    stage.setSource(8, 8);
    if (!Expect(stage.present(), kTest, "a frame before the resize")) return false;
    if (!Expect(window.resize(112, 88), kTest, "the new window size")) return false;
    if (!Expect(stage.presentUntilSubmitted() && stage.showsSource(), kTest, "the source in the new window size"))
        return false;
    stage.setSource(6, 4);
    return Expect(stage.presentUntilSubmitted() && stage.showsSource(), kTest, "the new source size");
}

// Without a scaler the hook leaves the swap to the engine. With a frame limit
// it does the swap itself and keeps the rate.
bool TestNativeFrameLimit(EngineWindow &window) {
    constexpr const char *kTest = "native frame limit";
    SpatialStage stage(window, nullptr);
    stage.setSource(8, 8);
    if (!Expect(!stage.present(), kTest, "a frame left to the engine")) return false;

    constexpr int kFrames = 10, kLimit = 30;
    stage.limitFrames(kLimit);
    bool swapped = true;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kFrames; ++i) swapped = stage.present() && swapped;
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::fprintf(stdout, "[Yoghourt] frame limit %d: %d frames in %.3fs\n", kLimit, kFrames, seconds);
    // The first frame starts immediately. The upper limit includes a display
    // that sends no vsync.
    return Expect(swapped, kTest, "frames swapped by the hook") &&
        Expect(seconds > (kFrames - 2) / double(kLimit) && seconds < 1.0, kTest, "about 30 frames a second");
}

// The app selects this renderer for each game.
bool TestLayerRenderer() {
    constexpr const char *kTest = "layer renderer";
    try {
        return Expect(!TVPGetRenderManager(TJS_W("opengl"))->IsSoftware(), kTest, "the OpenGL renderer");
    } catch (...) {
        return Expect(false, kTest, "a registered OpenGL renderer");
    }
}

// Ends the process when a test blocks. Set the result to true to stop it.
std::shared_ptr<std::atomic_bool> StartWatchdog() {
    auto completed = std::make_shared<std::atomic_bool>(false);
    std::thread([completed] {
        std::this_thread::sleep_for(kSelfTestTimeout);
        if (!completed->load()) {
            std::fprintf(stderr, "[Yoghourt] ERROR renderer self-test timed out\n");
            std::fflush(stderr);
            std::_Exit(124);
        }
    }).detach();
    return completed;
}

} // namespace

int YoghourtRunRendererSelfTest() {
    // Window restoration can block the GLFW initialization.
    [NSUserDefaults.standardUserDefaults
        setVolatileDomain:@{@"ApplePersistenceIgnoreState": @YES}
        forName:NSArgumentDomain];
    const auto completed = StartWatchdog();
    bool passed = false;
    @autoreleasepool {
        EngineWindow window;
        passed = window.open() &&
            TestLayerRenderer() &&
            yoghourt_surface_relay::RunIOSurfaceRingComponentTest(
                window.display, window.config, (__bridge void *)window.metalDevice()) &&
            RunPresenterSubmitTest(window.window.contentView, window.metalDevice()) &&
            TestCopyRestoresState(window, "metalfx") &&
            TestCopyRestoresState(window, "cunny") &&
            TestCopyRestoresState(window, "linear") &&
            TestFallbackIsNotRetried(window) &&
            TestNewContext(window, false) &&
            TestNewContext(window, true) &&
            TestLateGPUDropsFrames(window) &&
            TestResize(window) &&
            TestNativeFrameLimit(window);
        if (passed) {
            std::fprintf(stdout, "[Yoghourt] RENDERER backend=angle-metal egl=\"%s\" renderer=\"%s\" scale=%.2f selfTest=passed\n",
                         eglQueryString(window.display, EGL_VERSION),
                         reinterpret_cast<const char *>(glGetString(GL_RENDERER)),
                         window.window.backingScaleFactor);
            std::fflush(stdout);
        }
    }
    completed->store(true);
    return passed ? 0 : 1;
}
