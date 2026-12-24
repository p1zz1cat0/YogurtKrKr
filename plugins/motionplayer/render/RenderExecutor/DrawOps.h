#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ComplexRect.h"
#include "../RenderGraph.h"

class iTVPTexture2D;

namespace motion::render::draw_ops {

    // Target alpha handling for GPU texture draws.
    enum class TargetAlpha : std::uint8_t {
        // Blend RGB and keep the destination alpha channel unchanged.
        Preserve = 0,
        // Blend straight-alpha source onto straight-alpha destination.
        Straight = 1,
        // Blend premultiplied/additive source onto ltAddAlpha destination.
        Additive = 2,
        // Replace destination RGBA directly without blending.
        Replace = 3,
    };

    // Draw parameters shared by quad, mesh, and blit operations.
    struct DrawStyle {
        std::int32_t blendMode = 0;
        std::int32_t opacity = 255;
        std::uint32_t packedColor = 0xFF808080u;
        TargetAlpha targetAlpha = TargetAlpha::Straight;
        // Sub-pixel destination offset (for example, 0.0 local or -0.5 world).
        double xOffset = 0.0;
        double yOffset = 0.0;
        // Use fast copy when the source is known opaque and blendMode is normal.
        bool opaqueCopy = false;
    };

    // Per-frame batch submission counters.
    struct BatchStats {
        std::size_t enqueuedDraws = 0;
        std::size_t submittedBatches = 0;
        std::size_t submittedTriangles = 0;
    };

    // Accumulate compatible GPU draws into single OperateTriangles batches.
    // Reuses vertex storage across frames. Automatically flushes when target,
    // clip rect, source texture, or blend state changes, or when a tar_as_src
    // blend mode overlaps an earlier draw in the current batch.
    class DrawBatch {
    public:
        DrawBatch() = default;
        ~DrawBatch() = default;

        DrawBatch(const DrawBatch &) = delete;
        DrawBatch &operator=(const DrawBatch &) = delete;

        bool enqueueQuad(iTVPTexture2D *target, const RectI &clipRect,
                         iTVPTexture2D *source, const RectI &sourceRect,
                         const Point2f quad[4], const DrawStyle &style = {});

        bool enqueueMesh(iTVPTexture2D *target, const RectI &clipRect,
                         iTVPTexture2D *source, const RectI &sourceRect,
                         std::int32_t divX, std::int32_t divY,
                         const Point2f *points, std::size_t count,
                         const DrawStyle &style = {});

        bool enqueueBlit(iTVPTexture2D *target, const RectI &clipRect,
                         std::int32_t dstX, std::int32_t dstY,
                         iTVPTexture2D *source, const RectI &sourceRect,
                         const DrawStyle &style = {});

        // Submit all pending triangles and clear the current batch state.
        void flush();

        // Discard pending state and release internal vertex capacity.
        void reset();

        void resetStats() noexcept { _stats = {}; }
        const BatchStats &stats() const noexcept { return _stats; }

    private:
        struct BatchKey {
            iTVPTexture2D *target = nullptr;
            RectI clipRect;
            iTVPTexture2D *source = nullptr;
            std::int32_t blend = 0;
            std::int32_t opacity = 255;
            std::uint32_t packedColor = 0xFF808080u;
            TargetAlpha targetAlpha = TargetAlpha::Straight;
            bool opaqueCopy = false;

            bool operator==(const BatchKey &other) const noexcept = default;
        };

        void prepareBatch(const BatchKey &key, bool needsNonOverlap,
                          const RectI &bounds, std::size_t incomingTriangles);
        bool overlapsOccupied(const RectI &bounds) const noexcept;

        bool _active = false;
        bool _needsNonOverlap = false;
        BatchKey _key;
        DrawStyle _activeStyle;
        std::vector<tTVPPointD> _dstPoints;
        std::vector<tTVPPointD> _srcPoints;
        std::vector<RectI> _occupiedRects;
        BatchStats _stats;
    };

    // Clear only the requested sub-rect to ARGB.
    // Pooled targets may be larger than the valid region, so never clear the
    // full backing texture implicitly.
    bool clear(iTVPTexture2D *target, const RectI &rect,
               std::uint32_t argb = 0x00000000u);

    // Draw a textured quad (TL, TR, BR, BL) onto target clipped to clipRect.
    bool drawQuad(iTVPTexture2D *target, const RectI &clipRect,
                  iTVPTexture2D *source, const RectI &sourceRect,
                  const Point2f quad[4], const DrawStyle &style = {});

    // Draw a (divX x divY) textured mesh grid onto target clipped to clipRect
    // in a single batched OperateTriangles call.
    // Floor-rounds shared cell UV edges to avoid seams between cells.
    bool drawMesh(iTVPTexture2D *target, const RectI &clipRect,
                  iTVPTexture2D *source, const RectI &sourceRect,
                  std::int32_t divX, std::int32_t divY, const Point2f *points,
                  std::size_t count, const DrawStyle &style = {});

    // Copy or blend sourceRect of source onto target at (dstX, dstY),
    // clipped to clipRect.
    bool blit(iTVPTexture2D *target, const RectI &clipRect, std::int32_t dstX,
              std::int32_t dstY, iTVPTexture2D *source, const RectI &sourceRect,
              const DrawStyle &style = {});

} // namespace motion::render::draw_ops
