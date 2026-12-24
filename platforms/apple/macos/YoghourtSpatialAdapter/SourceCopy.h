#pragma once

#include <EGL/egl.h>
#include <GLES2/gl2.h>

namespace yoghourt_spatial_adapter {

// The last frame of the engine: a sub-rectangle of a GL texture.
struct SourceTexture {
    GLuint name = 0;
    int width = 0;
    int height = 0;
    float maxS = 1.0f;
    float maxT = 1.0f;
    bool flippedY = false;
};

// Draws the engine frame into a shared framebuffer. Call it with the engine
// context current.
class SourceCopy {
public:
    // Leaves the GL state of the engine unchanged.
    bool draw(const SourceTexture &source, GLuint framebuffer);

    void release();

private:
    bool ensureProgram();

    GLuint program_ = 0;
    // Program names are valid only in the context that made them.
    EGLContext programContext_ = EGL_NO_CONTEXT;
    GLint position_ = -1;
    GLint texCoord_ = -1;
};

} // namespace yoghourt_spatial_adapter
