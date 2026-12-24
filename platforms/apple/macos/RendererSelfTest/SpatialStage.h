#pragma once

#include "EngineWindow.h"

#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <string>

// Inputs, faults and observations for tests of the KrKr2 swap hook. A test
// drives the public hook only; it does not operate the parts of the adapter.
class SpatialStage {
public:
    // A null scaler selects native presentation.
    SpatialStage(const EngineWindow &window, const char *scaler);
    // Shuts the adapter down in the current context.
    ~SpatialStage();
    SpatialStage(const SpatialStage &) = delete;
    SpatialStage &operator=(const SpatialStage &) = delete;

    // Input: a four-color frame in a texture of the current context. Padding
    // of a different color surrounds it. Width and height must be even.
    void setSource(int width, int height, bool flipped = false);

    // Fault: without an EGL config the adapter cannot make shared surfaces.
    void breakSurfaceCreation(bool broken) { broken_ = broken; }

    // Fault: the GPU does not complete frames. On at the start, so that
    // showsSource() can read the last copy.
    void holdFrames(bool hold);

    // Input: the frame rate limit of the game. Zero is no limit.
    void limitFrames(int fps);

    // Give one frame to the swap hook, on the current context and surface.
    // Returns true when the spatial path accepts it.
    bool present();

    // Present for at most three seconds, until a new frame goes to the GPU.
    bool presentUntilSubmitted();

    // Observations: counts since the stage started.
    unsigned long long submittedFrames() const;
    unsigned long long droppedFrames() const;

    // Observation: the last copied frame has the source size, colors and
    // orientation. Logs the pixels when it does not.
    bool showsSource() const;

private:
    void deleteSource();

    const EngineWindow &window_;
    std::string savedScaler_;
    bool broken_ = false;
    GLuint texture_ = 0;
    EGLContext textureContext_ = EGL_NO_CONTEXT;
    int width_ = 0;
    int height_ = 0;
    bool flipped_ = false;
};
