#pragma once

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>

#include <EGL/egl.h>

struct GLFWwindow;

// A window with an ANGLE Metal surface, made as the game makes it. It does
// not take the focus.
class EngineWindow {
public:
    EngineWindow() = default;
    ~EngineWindow();
    EngineWindow(const EngineWindow &) = delete;
    EngineWindow &operator=(const EngineWindow &) = delete;

    // Opens the window and makes its context current. Logs a failure.
    bool open();

    // Swaps native frames until the surface has at least this size.
    bool resize(int newWidth, int newHeight);

    // A context that shares nothing with the first one.
    EGLContext makeContext() const;
    bool makeCurrent(EGLContext target) const;

    // The Metal device of ANGLE, or nil.
    id<MTLDevice> metalDevice() const;

    NSWindow *window = nil;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;

private:
    GLFWwindow *glfwWindow_ = nullptr;
};
