#include "SourceCopy.h"

#include <cstdio>

namespace yoghourt_spatial_adapter {

namespace {

struct GLState {
    struct Attribute {
        GLint index = -1;
        GLint enabled = GL_FALSE;
        GLint size = 4;
        GLint type = GL_FLOAT;
        GLint normalized = GL_FALSE;
        GLint stride = 0;
        GLint buffer = 0;
        void *pointer = nullptr;
    } attributes[2];
    GLint framebuffer = 0;
    GLint program = 0;
    GLint arrayBuffer = 0;
    GLint activeTexture = GL_TEXTURE0;
    GLint texture = 0;
    GLint viewport[4] = {};
    GLboolean blend = GL_FALSE;
    GLboolean depth = GL_FALSE;
    GLboolean stencil = GL_FALSE;
    GLboolean scissor = GL_FALSE;
    GLboolean colorMask[4] = {};
};

GLuint CompileShader(GLenum type, const char *source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled == GL_TRUE) return shader;
    char log[1024] = {};
    glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
    std::fprintf(stderr, "[Yoghourt] ERROR KrKr spatial shader compile failed: %s\n", log);
    glDeleteShader(shader);
    return 0;
}

// The two attributes are the ones that the copy program uses.
GLState CaptureGLState(GLint position, GLint texCoord) {
    GLState state;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &state.framebuffer);
    glGetIntegerv(GL_CURRENT_PROGRAM, &state.program);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &state.arrayBuffer);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &state.activeTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &state.texture);
    glGetIntegerv(GL_VIEWPORT, state.viewport);
    state.blend = glIsEnabled(GL_BLEND);
    state.depth = glIsEnabled(GL_DEPTH_TEST);
    state.stencil = glIsEnabled(GL_STENCIL_TEST);
    state.scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetBooleanv(GL_COLOR_WRITEMASK, state.colorMask);
    const GLint indices[] = {position, texCoord};
    for (int i = 0; i < 2; ++i) {
        auto &attribute = state.attributes[i];
        attribute.index = indices[i];
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_ENABLED, &attribute.enabled);
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_SIZE, &attribute.size);
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_TYPE, &attribute.type);
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &attribute.normalized);
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_STRIDE, &attribute.stride);
        glGetVertexAttribiv(indices[i], GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &attribute.buffer);
        glGetVertexAttribPointerv(indices[i], GL_VERTEX_ATTRIB_ARRAY_POINTER, &attribute.pointer);
    }
    return state;
}

void RestoreGLState(const GLState &state) {
    glBindFramebuffer(GL_FRAMEBUFFER, state.framebuffer);
    glUseProgram(state.program);
    glBindBuffer(GL_ARRAY_BUFFER, state.arrayBuffer);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, state.texture);
    glActiveTexture(state.activeTexture);
    glViewport(state.viewport[0], state.viewport[1], state.viewport[2], state.viewport[3]);
    state.blend ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
    state.depth ? glEnable(GL_DEPTH_TEST) : glDisable(GL_DEPTH_TEST);
    state.stencil ? glEnable(GL_STENCIL_TEST) : glDisable(GL_STENCIL_TEST);
    state.scissor ? glEnable(GL_SCISSOR_TEST) : glDisable(GL_SCISSOR_TEST);
    glColorMask(state.colorMask[0], state.colorMask[1], state.colorMask[2], state.colorMask[3]);
    for (const auto &attribute : state.attributes) {
        glBindBuffer(GL_ARRAY_BUFFER, attribute.buffer);
        // A disabled attribute's default null client pointer is not a valid
        // glVertexAttribPointer input on ANGLE. Its pointer is irrelevant
        // while disabled, so only restore concrete attribute bindings.
        if (attribute.enabled || attribute.buffer != 0 || attribute.pointer != nullptr) {
            glVertexAttribPointer(attribute.index,
                                  attribute.size,
                                  attribute.type,
                                  attribute.normalized,
                                  attribute.stride,
                                  attribute.pointer);
        }
        attribute.enabled ? glEnableVertexAttribArray(attribute.index)
                          : glDisableVertexAttribArray(attribute.index);
    }
    glBindBuffer(GL_ARRAY_BUFFER, state.arrayBuffer);
}

} // namespace

bool SourceCopy::ensureProgram() {
    if (program_ && programContext_ == eglGetCurrentContext()) return true;
    static const char *vertexSource =
        "attribute vec2 a_position;"
        "attribute vec2 a_texCoord;"
        "varying vec2 v_texCoord;"
        "void main(){v_texCoord=a_texCoord;gl_Position=vec4(a_position,0.0,1.0);}";
    static const char *fragmentSource =
        "precision mediump float;"
        "varying vec2 v_texCoord;"
        "uniform sampler2D u_texture;"
        "void main(){gl_FragColor=texture2D(u_texture,v_texCoord);}";
    const GLuint vertex = CompileShader(GL_VERTEX_SHADER, vertexSource);
    const GLuint fragment = CompileShader(GL_FRAGMENT_SHADER, fragmentSource);
    if (!vertex || !fragment) {
        if (vertex) glDeleteShader(vertex);
        if (fragment) glDeleteShader(fragment);
        return false;
    }
    program_ = glCreateProgram();
    programContext_ = eglGetCurrentContext();
    glAttachShader(program_, vertex);
    glAttachShader(program_, fragment);
    glLinkProgram(program_);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked = GL_FALSE;
    glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        char log[1024] = {};
        glGetProgramInfoLog(program_, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[Yoghourt] ERROR KrKr spatial shader link failed: %s\n", log);
        glDeleteProgram(program_);
        program_ = 0;
        return false;
    }
    position_ = glGetAttribLocation(program_, "a_position");
    texCoord_ = glGetAttribLocation(program_, "a_texCoord");
    return position_ >= 0 && texCoord_ >= 0;
}

bool SourceCopy::draw(const SourceTexture &source, GLuint framebuffer) {
    if (!ensureProgram()) {
        std::fprintf(stderr, "[Yoghourt] KrKr spatial copy failed: GL program\n");
        return false;
    }
    // ANGLE's IOSurface bridge exposes EGL row zero (the bottom row) to
    // Metal as texture y=0. The shared Metal presenter samples uv.y=0 at
    // the top of its drawable, so the copy pass must put the source's top
    // row into the IOSurface bottom row. This is the opposite of the
    // source sprite's normal GL presentation mapping. Keep the explicit
    // sprite flip in the equation so textures which are intentionally
    // flipped still preserve their logical orientation.
    const float bottomT = source.flippedY ? source.maxT : 0.0f;
    const float topT = source.flippedY ? 0.0f : source.maxT;
    const GLfloat vertices[] = {
        -1.0f, -1.0f, 0.0f,         bottomT,
         1.0f, -1.0f, source.maxS, bottomT,
        -1.0f,  1.0f, 0.0f,         topT,
         1.0f,  1.0f, source.maxS, topT,
    };
    const GLState state = CaptureGLState(position_, texCoord_);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, source.width, source.height);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(program_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source.name);
    glUniform1i(glGetUniformLocation(program_, "u_texture"), 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(position_);
    glEnableVertexAttribArray(texCoord_);
    while (glGetError() != GL_NO_ERROR) {}
    glVertexAttribPointer(position_, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), vertices);
    glVertexAttribPointer(texCoord_, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), vertices + 2);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(position_);
    glDisableVertexAttribArray(texCoord_);
    const GLenum error = glGetError();
    RestoreGLState(state);
    if (error != GL_NO_ERROR) {
        std::fprintf(stderr, "[Yoghourt] KrKr spatial copy failed: draw=0x%x\n", error);
    }
    return error == GL_NO_ERROR;
}

void SourceCopy::release() {
    if (program_ && programContext_ == eglGetCurrentContext()) glDeleteProgram(program_);
    program_ = 0;
}

} // namespace yoghourt_spatial_adapter
