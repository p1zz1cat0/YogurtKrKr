#pragma once

#include <cstdint>
#include <vector>

#include "../RenderGraph.h"

class iTVPTexture2D;

namespace motion::render {

    // Descriptor for one GPU mask texture and its valid content bounds.
    struct MaskSurface {
        iTVPTexture2D *texture = nullptr;
        std::int32_t worldLeft = 0;
        std::int32_t worldTop = 0;
        std::int32_t validWidth = 0;
        std::int32_t validHeight = 0;
        std::int32_t maskOp = 0;
    };

    // Mask evaluation parameters shared by single and union mask passes.
    struct MaskParams {
        // Binary threshold in [0, 255] used when maskMode == 0.
        std::int32_t threshold = 64;
        // 0 = binary threshold in GPU shader; non-zero = continuous alpha.
        std::int32_t maskMode = 0;
    };

    // Pure GPU shader mask applicator operating directly on iTVPTexture2D.
    // Supports continuous alpha and binary threshold (maskMode == 0) in shaders
    // with zero CPU pixel readback. Owns a private grow-only union scratch
    // texture so it does not call TexturePool or DrawOps.
    class MaskOps {
    public:
        MaskOps() = default;
        ~MaskOps();

        MaskOps(const MaskOps &) = delete;
        MaskOps &operator=(const MaskOps &) = delete;
        MaskOps(MaskOps &&) = delete;
        MaskOps &operator=(MaskOps &&) = delete;

        // Apply one mask texture onto target within valid bounds.
        // For (maskOp & 3) == 1, clears target alpha inside the requested
        // rectangle outside the mask overlap region on the GPU.
        // When maskMode == 0, compare against (threshold - 0.5) / 255.0 in
        // GLSL to match uint8 (src >= threshold) without CPU readback.
        bool applyMask(iTVPTexture2D *target, std::int32_t targetValidWidth,
                       std::int32_t targetValidHeight, std::int32_t dstX,
                       std::int32_t dstY, iTVPTexture2D *maskTexture,
                       std::int32_t maskValidWidth,
                       std::int32_t maskValidHeight, std::int32_t srcX,
                       std::int32_t srcY, std::int32_t width,
                       std::int32_t height, std::int32_t maskOp,
                       const MaskParams &params);

        // Union multiple mask surfaces into the private scratch texture and
        // apply the combined mask to target on the GPU.
        // Only the [0, 0, targetWidth, targetHeight) sub-rect is read or
        // cleared on target and the private scratch texture.
        bool applyUnionMasks(iTVPTexture2D *target,
                             std::int32_t targetWorldLeft,
                             std::int32_t targetWorldTop,
                             std::int32_t targetWidth,
                             std::int32_t targetHeight,
                             const std::vector<MaskSurface> &surfaces,
                             std::int32_t compositeFlags,
                             const MaskParams &params);

        // Release the private union scratch texture.
        void clear() noexcept;

    private:
        iTVPTexture2D *ensureUnionScratch(std::int32_t width,
                                          std::int32_t height);

        iTVPTexture2D *_unionScratch = nullptr;
        std::int32_t _unionScratchWidth = 0;
        std::int32_t _unionScratchHeight = 0;
    };

} // namespace motion::render
