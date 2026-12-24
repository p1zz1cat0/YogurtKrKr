#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "tjs.h"

class iTVPTexture2D;
class tTVPBaseBitmap;

namespace motion::detail {

    struct MotionSnapshot;

    // Return true for default neutral tint (0xFF808080) or opaque white.
    bool packedColorsAreNeutral(
        const std::array<std::uint32_t, 4> &colors) noexcept;

    // Multiply source pixels by bilinear corner tint into destination.
    void copyAndApplyPackedCornerTint(
        const tTVPBaseBitmap &source, tTVPBaseBitmap &destination,
        const std::array<std::uint32_t, 4> &packedColors, bool halfAlphaBlend);

    // Resolve external graphics or embedded psb:// paths for a source key.
    ttstr resolveMotionSourcePath(const MotionSnapshot &snapshot,
                                  const std::string &source);

    // Decode a resolved storage path into a 32-bit RGBA bitmap.
    std::shared_ptr<tTVPBaseBitmap> loadGraphicBitmap(const ttstr &path);

    // Decode a PSB icon or fallback pixel entry into a 32-bit RGBA bitmap.
    std::shared_ptr<tTVPBaseBitmap>
    loadPsbBitmap(const MotionSnapshot &snapshot, const std::string &sourceKey);

    // Apply GL_LINEAR and GL_CLAMP_TO_EDGE parameters to a texture adapter.
    void configureLinearClampTexture(iTVPTexture2D *texture);

} // namespace motion::detail
