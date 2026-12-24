#include "EngineWindow.h"

#include <EGL/eglext.h>
#include <EGL/eglext_angle.h>
#include <GLES2/gl2.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3native.h>

namespace {

bool Fail(const char *step) {
    std::fprintf(stderr, "[Yoghourt] ERROR engine window: %s failed egl=0x%x\n", step, eglGetError());
    return false;
}

} // namespace

bool EngineWindow::open() {
    if (!glfwInit()) return Fail("GLFW initialization");
    glfwWindowHint(GLFW_FOCUSED, GLFW_FALSE);
    glfwWindowHint(GLFW_FOCUS_ON_SHOW, GLFW_FALSE);
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindow_ = glfwCreateWindow(64, 64, "KrKr2 Renderer Self-Test", nullptr, nullptr);
    if (!glfwWindow_) return Fail("GLFW window");
    window = glfwGetCocoaWindow(glfwWindow_);
    NSView *view = window.contentView;
    view.wantsLayer = YES;
    [view layoutSubtreeIfNeeded];
    [window orderFrontRegardless];
    if (!view.layer) return Fail("backing layer");

    const auto getPlatformDisplay = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    if (!getPlatformDisplay) return Fail("eglGetPlatformDisplayEXT");
    const EGLint displayAttributes[] = {
        EGL_PLATFORM_ANGLE_TYPE_ANGLE, EGL_PLATFORM_ANGLE_TYPE_METAL_ANGLE, EGL_NONE};
    display = getPlatformDisplay(EGL_PLATFORM_ANGLE_ANGLE, nullptr, displayAttributes);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
        !eglBindAPI(EGL_OPENGL_ES_API)) return Fail("ANGLE Metal display");

    const EGLint configAttributes[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_STENCIL_SIZE, 8,
        EGL_NONE};
    EGLint count = 0;
    if (!eglChooseConfig(display, configAttributes, &config, 1, &count) || count != 1) return Fail("EGL config");
    context = makeContext();
    if (context == EGL_NO_CONTEXT) return Fail("EGL context");
    surface = eglCreateWindowSurface(
        display, config, (EGLNativeWindowType)(__bridge void *)view.layer, nullptr);
    if (surface == EGL_NO_SURFACE || !makeCurrent(context)) return Fail("window surface");
    eglSwapInterval(display, 1);

    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    if (!renderer || !std::strstr(renderer, "ANGLE") || !std::strstr(renderer, "Metal")) {
        return Fail("ANGLE Metal renderer");
    }
    return true;
}

EngineWindow::~EngineWindow() {
    if (display != EGL_NO_DISPLAY) {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
        if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
        eglTerminate(display);
    }
    if (glfwWindow_) glfwDestroyWindow(glfwWindow_);
    glfwTerminate();
}

bool EngineWindow::resize(int newWidth, int newHeight) {
    glfwSetWindowSize(glfwWindow_, newWidth, newHeight);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        glfwPollEvents();
        EGLint width = 0;
        EGLint height = 0;
        eglQuerySurface(display, surface, EGL_WIDTH, &width);
        eglQuerySurface(display, surface, EGL_HEIGHT, &height);
        if (width >= newWidth && height >= newHeight)
            return true;
        glViewport(0, 0, std::max(1, width), std::max(1, height));
        glClearColor(0.1f, 0.2f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        eglSwapBuffers(display, surface);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    return false;
}

EGLContext EngineWindow::makeContext() const {
    const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    return eglCreateContext(display, config, EGL_NO_CONTEXT, attributes);
}

bool EngineWindow::makeCurrent(EGLContext target) const {
    return eglMakeCurrent(display, surface, surface, target) == EGL_TRUE;
}

id<MTLDevice> EngineWindow::metalDevice() const {
    auto queryDisplay = reinterpret_cast<PFNEGLQUERYDISPLAYATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDisplayAttribEXT"));
    auto queryDevice = reinterpret_cast<PFNEGLQUERYDEVICEATTRIBEXTPROC>(
        eglGetProcAddress("eglQueryDeviceAttribEXT"));
    EGLAttrib deviceAttribute = 0;
    EGLAttrib metalAttribute = 0;
    if (!queryDisplay || !queryDevice ||
        !queryDisplay(display, EGL_DEVICE_EXT, &deviceAttribute) ||
        !queryDevice(reinterpret_cast<EGLDeviceEXT>(deviceAttribute),
                     EGL_METAL_DEVICE_ANGLE,
                     &metalAttribute)) {
        return nil;
    }
    return (__bridge id<MTLDevice>)(reinterpret_cast<void *>(metalAttribute));
}
