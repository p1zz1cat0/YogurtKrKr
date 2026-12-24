#include "SpatialStage.h"
#include "YoghourtSpatialAdapter.h"

#import <Metal/Metal.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

struct Color {
    uint8_t r, g, b;
};
constexpr Color kRed{255, 0, 0}, kGreen{0, 255, 0}, kBlue{0, 0, 255}, kYellow{255, 255, 0},
    kPadding{255, 0, 255};

bool Near(int a, int b) { return std::abs(a - b) <= 2; }

} // namespace

SpatialStage::SpatialStage(const EngineWindow &window, const char *scaler) : window_(window) {
    if (const char *saved = std::getenv("YOGHOURT_SPATIAL_SCALER")) savedScaler_ = saved;
    if (scaler) setenv("YOGHOURT_SPATIAL_SCALER", scaler, 1);
    else unsetenv("YOGHOURT_SPATIAL_SCALER");
    holdFrames(true);
}

SpatialStage::~SpatialStage() {
    holdFrames(false);
    limitFrames(0);
    YoghourtKrKrSpatialShutdown();
    deleteSource();
    if (savedScaler_.empty()) unsetenv("YOGHOURT_SPATIAL_SCALER");
    else setenv("YOGHOURT_SPATIAL_SCALER", savedScaler_.c_str(), 1);
}

void SpatialStage::deleteSource() {
    // Texture names are per context. A retired context deletes its own.
    if (texture_ && eglGetCurrentContext() == textureContext_) glDeleteTextures(1, &texture_);
    texture_ = 0;
}

void SpatialStage::setSource(int width, int height, bool flipped) {
    deleteSource();
    width_ = width;
    height_ = height;
    flipped_ = flipped;
    const int textureWidth = width * 2;
    std::vector<uint8_t> pixels;
    for (int y = 0; y < height * 2; ++y) {
        for (int x = 0; x < textureWidth; ++x) {
            const bool right = x >= width / 2, top = y >= height / 2;
            const Color color = x >= width || y >= height ? kPadding
                : top ? (right ? kYellow : kBlue) : (right ? kGreen : kRed);
            pixels.insert(pixels.end(), {color.r, color.g, color.b, 255});
        }
    }
    GLint previous = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    textureContext_ = eglGetCurrentContext();
    glGenTextures(1, &texture_);
    glBindTexture(GL_TEXTURE_2D, texture_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, textureWidth, height * 2, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindTexture(GL_TEXTURE_2D, previous);
    YoghourtKrKrSpatialRegisterSourceTexture(texture_, width, height, 0.5f, 0.5f, flipped);
}

void SpatialStage::holdFrames(bool hold) { YoghourtKrKrSpatialTestingHoldCompletions(hold); }

void SpatialStage::limitFrames(int fps) { YoghourtKrKrSetFrameLimit(fps); }

bool SpatialStage::present() {
    return YoghourtKrKrSpatialPresent(window_.display, window_.surface, broken_ ? nullptr : window_.config,
                                      eglGetCurrentContext(), (__bridge void *)window_.window);
}

bool SpatialStage::presentUntilSubmitted() {
    const auto before = submittedFrames();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!present()) return false;
        if (submittedFrames() > before) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

unsigned long long SpatialStage::submittedFrames() const { return YoghourtKrKrSpatialTestingSubmittedFrames(); }

unsigned long long SpatialStage::droppedFrames() const { return YoghourtKrKrSpatialTestingDroppedFrames(); }

bool SpatialStage::showsSource() const {
    void *opaqueTexture = nullptr, *opaqueEvent = nullptr;
    unsigned long long readyValue = 0;
    if (!YoghourtKrKrSpatialTestingLastCopy(&opaqueTexture, &opaqueEvent, &readyValue)) {
        std::fprintf(stderr, "[Yoghourt] ERROR spatial stage: no copied frame\n");
        return false;
    }
    id<MTLTexture> texture = (__bridge id<MTLTexture>)opaqueTexture;
    if (static_cast<int>(texture.width) != width_ || static_cast<int>(texture.height) != height_) {
        std::fprintf(stderr, "[Yoghourt] ERROR spatial stage: copy is %lux%lu, source is %dx%d\n",
                     (unsigned long)texture.width, (unsigned long)texture.height, width_, height_);
        return false;
    }
    constexpr NSUInteger rowBytes = 256;
    id<MTLBuffer> buffer = [texture.device newBufferWithLength:rowBytes * height_
                                                       options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> commands = [[texture.device newCommandQueue] commandBuffer];
    [commands encodeWaitForEvent:(__bridge id<MTLSharedEvent>)opaqueEvent value:readyValue];
    id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
    [blit copyFromTexture:texture sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
               sourceSize:MTLSizeMake(width_, height_, 1) toBuffer:buffer destinationOffset:0
   destinationBytesPerRow:rowBytes destinationBytesPerImage:rowBytes * height_];
    [blit endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    if (!buffer || commands.status != MTLCommandBufferStatusCompleted) {
        std::fprintf(stderr, "[Yoghourt] ERROR spatial stage: readback failed\n");
        return false;
    }

    // Metal row zero is the bottom of an unflipped GL source.
    const int bottom = flipped_ ? height_ - 1 : 0;
    const int top = height_ - 1 - bottom;
    const int right = width_ - 1;
    struct Corner {
        const char *name;
        int x, y;
        Color color;
    };
    bool matches = true;
    for (const Corner &corner : std::array<Corner, 4>{{{"bottom-left", 0, bottom, kRed},
                                                       {"bottom-right", right, bottom, kGreen},
                                                       {"top-left", 0, top, kBlue},
                                                       {"top-right", right, top, kYellow}}}) {
        const auto *bgra = static_cast<const uint8_t *>(buffer.contents) + corner.y * rowBytes + corner.x * 4;
        if (Near(bgra[2], corner.color.r) && Near(bgra[1], corner.color.g) &&
            Near(bgra[0], corner.color.b) && Near(bgra[3], 255)) continue;
        matches = false;
        std::fprintf(stderr, "[Yoghourt] ERROR spatial stage: %s RGBA is %u,%u,%u,%u, expected %u,%u,%u,255\n",
                     corner.name, bgra[2], bgra[1], bgra[0], bgra[3],
                     corner.color.r, corner.color.g, corner.color.b);
    }
    return matches;
}
