#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace motion::detail {

    // Convert normalized keyframe opacity (0.0 to 1.0) to integer byte opacity (0 to 255).
    inline int toByteOpacity(double normalizedOpacity) {
        return static_cast<int>(
            std::clamp(normalizedOpacity * 255.0, 0.0, 255.0));
    }

    // Convert integer byte opacity (0 to 255) to normalized keyframe opacity (0.0 to 1.0).
    inline double toNormalizedOpacity(int byteOpacity) {
        return std::clamp(static_cast<double>(byteOpacity) / 255.0, 0.0, 1.0);
    }

    // Core 2D/3D transform channels shared by Delta, Local, and Accumulated node states.
    struct TransformChannels {
        bool flipX = false;
        bool flipY = false;
        double posX = 0.0;
        double posY = 0.0;
        double posZ = 0.0;
        double angle = 0.0;
        double scaleX = 1.0;
        double scaleY = 1.0;
        double slantX = 0.0;
        double slantY = 0.0;
    };

    // Keyframe and interpolation transform channels.
    // Opacity stays in the normalized 0.0 to 1.0 double domain until converted with toByteOpacity.
    struct FrameTransformChannels {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double ox = 0.0;
        double oy = 0.0;
        double opacity = 1.0;
        double angle = 0.0;
        double scaleX = 1.0;
        double scaleY = 1.0;
        double slantX = 0.0;
        double slantY = 0.0;
        bool flipX = false;
        bool flipY = false;

        TransformChannels toTransformChannels() const noexcept {
            return { flipX, flipY, x, y, z, angle, scaleX, scaleY, slantX,
                     slantY };
        }

        void setFromTransformChannels(const TransformChannels &t) noexcept {
            flipX = t.flipX;
            flipY = t.flipY;
            x = t.posX;
            y = t.posY;
            z = t.posZ;
            angle = t.angle;
            scaleX = t.scaleX;
            scaleY = t.scaleY;
            slantX = t.slantX;
            slantY = t.slantY;
        }
    };

    // Blend mode and four packed corner RGBA values for a drawable surface.
    struct SurfaceStyle {
        int blendMode = 16;
        std::array<std::uint32_t, 4> packedColors{ 0xFF808080u, 0xFF808080u,
                                                   0xFF808080u, 0xFF808080u };
    };

    // Bezier control patch in unit space: 16 XY pairs in row order.
    using MeshPatch = std::array<double, 32>;
    static_assert(sizeof(MeshPatch) == 32 * sizeof(double));
    static_assert(alignof(MeshPatch) == alignof(double));

    inline constexpr MeshPatch kRestMeshPatch = [] {
        MeshPatch patch{};
        for(std::size_t point = 0; point < 16; ++point) {
            patch[point * 2] = static_cast<double>(point % 4) / 3.0;
            patch[point * 2 + 1] = static_cast<double>(point / 4) / 3.0;
        }
        return patch;
    }();

    // Persistent anchor state allocated only on nodeType 10.
    struct AnchorNodePayload {
        bool anchorEnabled = false;
        double anchorDamping = 1.0;
        double anchorOpaScale = 1.0;
        double anchorColorScale[16] = { 1, 1, 1, 1, 1, 1, 1, 1,
                                        1, 1, 1, 1, 1, 1, 1, 1 };
    };

} // namespace motion::detail
