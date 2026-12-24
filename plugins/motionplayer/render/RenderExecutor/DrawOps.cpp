#include "DrawOps.h"

#include "LayerBitmapIntf.h"
#include "RenderManager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace motion::render::draw_ops {

    namespace {

        struct MethodEntry {
            tTVPBBBltMethod software;
            const char *name;
            std::uint32_t hint;
        };

        bool clampToTexture(const iTVPTexture2D *texture, const RectI &rect,
                            tTVPRect &out) {
            if(!texture || rect.empty()) {
                return false;
            }
            const auto texW = static_cast<std::int32_t>(texture->GetWidth());
            const auto texH = static_cast<std::int32_t>(texture->GetHeight());
            const std::int32_t left = std::max<std::int32_t>(0, rect.left);
            const std::int32_t top = std::max<std::int32_t>(0, rect.top);
            const std::int32_t right = std::min(texW, rect.right);
            const std::int32_t bottom = std::min(texH, rect.bottom);
            if(right <= left || bottom <= top) {
                return false;
            }
            out = tTVPRect(left, top, right, bottom);
            return true;
        }

        bool isNeutralColor(std::uint32_t packedColor) noexcept {
            // 0xFF808080 is MotionPlayer's neutral gray tint multiplier.
            return packedColor == 0xFF808080u ||
                (packedColor & 0xFFFFFFu) == 0xFFFFFFu;
        }

        iTVPRenderMethod *selectMethod(iTVPRenderManager *manager,
                                       const DrawStyle &style, int opacity) {
            static MethodEntry kCopyMethod{ bmCopy, "Copy", 0u };
            static MethodEntry kNormalMethods[] = {
                { bmAlphaOnAlpha, "AlphaBlend_color", 0u },
                { bmAlphaOnAlpha, "AlphaBlend_color_d", 0u },
                { bmAlphaOnAlpha, "AlphaBlend_color_a", 0u },
            };
            static MethodEntry kEffectMethods[] = {
                { bmPsAdditive, "PsAddBlend_color", 0u },
                { bmPsSubtractive, "PsSubBlend_color", 0u },
                { bmPsMultiplicative, "PsMulBlend_color", 0u },
                { bmPsScreen, "PsScreenBlend_color", 0u },
            };

            int blend = style.blendMode & 0x0F;
            if(blend == 5) {
                blend = 2;
            }

            const bool useCopy = blend == 0 && opacity >= 255 &&
                isNeutralColor(style.packedColor) &&
                (style.opaqueCopy || style.targetAlpha == TargetAlpha::Replace);

            MethodEntry *entry = nullptr;
            if(useCopy) {
                entry = &kCopyMethod;
            } else if(blend >= 1 && blend <= 4) {
                entry = &kEffectMethods[blend - 1];
            } else {
                const int alphaIndex =
                    style.targetAlpha == TargetAlpha::Preserve
                    ? 0
                    : (style.targetAlpha == TargetAlpha::Additive ? 2 : 1);
                entry = &kNormalMethods[alphaIndex];
            }

            if(manager->IsSoftware()) {
                return manager->GetRenderMethod(opacity, false, entry->software);
            }

            auto *method = manager->GetRenderMethod(entry->name, &entry->hint);
            if(!method) {
                return nullptr;
            }
            if(!useCopy) {
                const std::uint32_t rgb = style.packedColor == 0xFF808080u
                    ? 0xFFFFFFu
                    : (style.packedColor & 0xFFFFFFu);
                const int colorId = method->EnumParameterID("color");
                if(colorId >= 0) {
                    method->SetParameterColor4B(
                        colorId, rgb | (static_cast<std::uint32_t>(opacity) << 24));
                }
            }
            return method;
        }

        double floorGridEdge(int extent, int index, int count) {
            return std::floor(
                extent * (static_cast<double>(index) / (count - 1)));
        }

        constexpr std::size_t kMaxBatchTriangles = 8192u;

        int normalizeBlendMode(std::int32_t blendMode) noexcept {
            int blend = blendMode & 0x0F;
            if(blend == 5) {
                blend = 2;
            }
            return blend;
        }

        bool isCopyStyle(const DrawStyle &style, int opacity) noexcept {
            return normalizeBlendMode(style.blendMode) == 0 && opacity >= 255 &&
                isNeutralColor(style.packedColor) &&
                (style.opaqueCopy || style.targetAlpha == TargetAlpha::Replace);
        }

        // AlphaBlend_color_d (Straight) and Ps*Blend_color use tar_as_src in
        // RenderManager_ogl and snapshot the destination before drawing.
        // Overlapping draws in the same batch would read stale pixels.
        bool styleNeedsNonOverlap(const DrawStyle &style, int opacity) noexcept {
            if(isCopyStyle(style, opacity)) {
                return false;
            }
            const int blend = normalizeBlendMode(style.blendMode);
            if(blend >= 1 && blend <= 4) {
                return true;
            }
            return style.targetAlpha == TargetAlpha::Straight;
        }

        RectI rectFromTVP(const tTVPRect &rc) noexcept {
            return RectI{ static_cast<std::int32_t>(rc.left),
                          static_cast<std::int32_t>(rc.top),
                          static_cast<std::int32_t>(rc.right),
                          static_cast<std::int32_t>(rc.bottom) };
        }

        RectI boundsForPoints(const tTVPPointD *pts, std::size_t count,
                              const tTVPRect &clip) noexcept {
            if(!pts || count == 0) {
                return {};
            }
            double minX = pts[0].x;
            double maxX = pts[0].x;
            double minY = pts[0].y;
            double maxY = pts[0].y;
            for(std::size_t i = 1; i < count; ++i) {
                minX = std::min(minX, pts[i].x);
                maxX = std::max(maxX, pts[i].x);
                minY = std::min(minY, pts[i].y);
                maxY = std::max(maxY, pts[i].y);
            }
            const auto left = std::max<std::int32_t>(
                static_cast<std::int32_t>(clip.left),
                static_cast<std::int32_t>(std::floor(minX)));
            const auto top = std::max<std::int32_t>(
                static_cast<std::int32_t>(clip.top),
                static_cast<std::int32_t>(std::floor(minY)));
            const auto right = std::min<std::int32_t>(
                static_cast<std::int32_t>(clip.right),
                static_cast<std::int32_t>(std::ceil(maxX)));
            const auto bottom = std::min<std::int32_t>(
                static_cast<std::int32_t>(clip.bottom),
                static_cast<std::int32_t>(std::ceil(maxY)));
            if(right <= left || bottom <= top) {
                return {};
            }
            return RectI{ left, top, right, bottom };
        }

        bool rectsOverlap(const RectI &a, const RectI &b) noexcept {
            return !a.empty() && !b.empty() && a.left < b.right &&
                a.right > b.left && a.top < b.bottom && a.bottom > b.top;
        }

    } // namespace

    bool DrawBatch::overlapsOccupied(const RectI &bounds) const noexcept {
        if(bounds.empty()) {
            return false;
        }
        for(const RectI &occupied : _occupiedRects) {
            if(rectsOverlap(occupied, bounds)) {
                return true;
            }
        }
        return false;
    }

    void DrawBatch::prepareBatch(const BatchKey &key, bool needsNonOverlap,
                                 const RectI &bounds,
                                 std::size_t incomingTriangles) {
        if(_active) {
            const std::size_t currentTriangles = _dstPoints.size() / 3u;
            const bool keyMatch = (_key == key);
            const bool sizeFits =
                currentTriangles + incomingTriangles <= kMaxBatchTriangles;
            const bool overlapConflict =
                needsNonOverlap && overlapsOccupied(bounds);
            if(!keyMatch || !sizeFits || overlapConflict) {
                flush();
            }
        }
        if(!_active) {
            _active = true;
            _needsNonOverlap = needsNonOverlap;
            _key = key;
            _activeStyle = {};
            _activeStyle.blendMode = key.blend;
            _activeStyle.opacity = key.opacity;
            _activeStyle.packedColor = key.packedColor;
            _activeStyle.targetAlpha = key.targetAlpha;
            _activeStyle.opaqueCopy = key.opaqueCopy;
        }
        if(_needsNonOverlap && !bounds.empty()) {
            _occupiedRects.push_back(bounds);
        }
    }

    void DrawBatch::flush() {
        if(!_active || _dstPoints.empty()) {
            _active = false;
            _needsNonOverlap = false;
            _dstPoints.clear();
            _srcPoints.clear();
            _occupiedRects.clear();
            return;
        }

        auto *manager = TVPGetRenderManager();
        if(manager) {
            auto *method =
                selectMethod(manager, _activeStyle, _key.opacity);
            if(method) {
                const int triangleCount =
                    static_cast<int>(_dstPoints.size() / 3u);
                const tTVPRect clip(_key.clipRect.left, _key.clipRect.top,
                                    _key.clipRect.right, _key.clipRect.bottom);
                tRenderTexQuadArray::Element srcElem(_key.source,
                                                     _srcPoints.data());
                manager->OperateTriangles(method, triangleCount, _key.target,
                                          nullptr, clip, _dstPoints.data(),
                                          tRenderTexQuadArray(&srcElem, 1));
                ++_stats.submittedBatches;
                _stats.submittedTriangles +=
                    static_cast<std::size_t>(triangleCount);
            }
        }

        _active = false;
        _needsNonOverlap = false;
        _dstPoints.clear();
        _srcPoints.clear();
        _occupiedRects.clear();
    }

    void DrawBatch::reset() {
        _active = false;
        _needsNonOverlap = false;
        _dstPoints.clear();
        _dstPoints.shrink_to_fit();
        _srcPoints.clear();
        _srcPoints.shrink_to_fit();
        _occupiedRects.clear();
        _occupiedRects.shrink_to_fit();
    }

    bool DrawBatch::enqueueQuad(iTVPTexture2D *target, const RectI &clipRect,
                                iTVPTexture2D *source, const RectI &sourceRect,
                                const Point2f quad[4], const DrawStyle &style) {
        if(!target || !source || !quad) {
            return false;
        }
        const int opacity = std::clamp<int>(style.opacity, 0, 255);
        if(opacity <= 0) {
            return false;
        }
        tTVPRect clampedClip;
        tTVPRect clampedSrc;
        if(!clampToTexture(target, clipRect, clampedClip) ||
           !clampToTexture(source, sourceRect, clampedSrc)) {
            return false;
        }

        const double ox = style.xOffset;
        const double oy = style.yOffset;
        const std::array<tTVPPointD, 6> dstPoints = { {
            { quad[0].x + ox, quad[0].y + oy },
            { quad[1].x + ox, quad[1].y + oy },
            { quad[3].x + ox, quad[3].y + oy },
            { quad[1].x + ox, quad[1].y + oy },
            { quad[3].x + ox, quad[3].y + oy },
            { quad[2].x + ox, quad[2].y + oy },
        } };
        const auto l = static_cast<double>(clampedSrc.left);
        const auto t = static_cast<double>(clampedSrc.top);
        const auto r = static_cast<double>(clampedSrc.right);
        const auto b = static_cast<double>(clampedSrc.bottom);
        const std::array<tTVPPointD, 6> srcPoints = { {
            { l, t }, { r, t }, { l, b },
            { r, t }, { l, b }, { r, b },
        } };

        const BatchKey key{ target,
                            rectFromTVP(clampedClip),
                            source,
                            normalizeBlendMode(style.blendMode),
                            opacity,
                            style.packedColor,
                            style.targetAlpha,
                            style.opaqueCopy };
        const bool needsNonOverlap = styleNeedsNonOverlap(style, opacity);
        const RectI bounds =
            needsNonOverlap ? boundsForPoints(dstPoints.data(), 6u, clampedClip)
                            : RectI{};
        prepareBatch(key, needsNonOverlap, bounds, 2u);

        _dstPoints.insert(_dstPoints.end(), dstPoints.begin(), dstPoints.end());
        _srcPoints.insert(_srcPoints.end(), srcPoints.begin(), srcPoints.end());
        ++_stats.enqueuedDraws;
        return true;
    }

    bool DrawBatch::enqueueMesh(iTVPTexture2D *target, const RectI &clipRect,
                                iTVPTexture2D *source, const RectI &sourceRect,
                                std::int32_t divX, std::int32_t divY,
                                const Point2f *points, std::size_t count,
                                const DrawStyle &style) {
        if(!target || !source || !points || divX < 2 || divY < 2) {
            return false;
        }
        const auto nx = static_cast<std::size_t>(divX);
        const auto ny = static_cast<std::size_t>(divY);
        if(ny > count / nx) {
            return false;
        }
        const int opacity = std::clamp<int>(style.opacity, 0, 255);
        if(opacity <= 0) {
            return false;
        }
        tTVPRect clampedClip;
        tTVPRect clampedSrc;
        if(!clampToTexture(target, clipRect, clampedClip) ||
           !clampToTexture(source, sourceRect, clampedSrc)) {
            return false;
        }

        const int srcW = clampedSrc.get_width();
        const int srcH = clampedSrc.get_height();
        const auto srcBaseX = static_cast<double>(clampedSrc.left);
        const auto srcBaseY = static_cast<double>(clampedSrc.top);
        const double ox = style.xOffset;
        const double oy = style.yOffset;

        const std::size_t incomingTriangles = (nx - 1u) * (ny - 1u) * 2u;
        const bool needsNonOverlap = styleNeedsNonOverlap(style, opacity);
        RectI bounds;
        if(needsNonOverlap) {
            double minX = points[0].x + ox;
            double maxX = minX;
            double minY = points[0].y + oy;
            double maxY = minY;
            const std::size_t gridCount = nx * ny;
            for(std::size_t i = 1; i < gridCount; ++i) {
                const double px = points[i].x + ox;
                const double py = points[i].y + oy;
                minX = std::min(minX, px);
                maxX = std::max(maxX, px);
                minY = std::min(minY, py);
                maxY = std::max(maxY, py);
            }
            const auto left = std::max<std::int32_t>(
                static_cast<std::int32_t>(clampedClip.left),
                static_cast<std::int32_t>(std::floor(minX)));
            const auto top = std::max<std::int32_t>(
                static_cast<std::int32_t>(clampedClip.top),
                static_cast<std::int32_t>(std::floor(minY)));
            const auto right = std::min<std::int32_t>(
                static_cast<std::int32_t>(clampedClip.right),
                static_cast<std::int32_t>(std::ceil(maxX)));
            const auto bottom = std::min<std::int32_t>(
                static_cast<std::int32_t>(clampedClip.bottom),
                static_cast<std::int32_t>(std::ceil(maxY)));
            if(right > left && bottom > top) {
                bounds = RectI{ left, top, right, bottom };
            }
        }

        const BatchKey key{ target,
                            rectFromTVP(clampedClip),
                            source,
                            normalizeBlendMode(style.blendMode),
                            opacity,
                            style.packedColor,
                            style.targetAlpha,
                            style.opaqueCopy };
        prepareBatch(key, needsNonOverlap, bounds, incomingTriangles);

        const std::size_t startSize = _dstPoints.size();
        const std::size_t vertexCount = incomingTriangles * 3u;
        _dstPoints.reserve(startSize + vertexCount);
        _srcPoints.reserve(startSize + vertexCount);

        for(std::int32_t y = 0; y < divY - 1; ++y) {
            const double top = floorGridEdge(srcH, y, divY);
            const double bottom =
                std::min(static_cast<double>(srcH),
                         std::max(top + 1.0, floorGridEdge(srcH, y + 1, divY)));
            for(std::int32_t x = 0; x < divX - 1; ++x) {
                const double left = floorGridEdge(srcW, x, divX);
                const double right = std::min(
                    static_cast<double>(srcW),
                    std::max(left + 1.0, floorGridEdge(srcW, x + 1, divX)));
                if(right <= left || bottom <= top) {
                    continue;
                }

                const Point2f *p =
                    points + static_cast<std::size_t>(y) * nx +
                    static_cast<std::size_t>(x);
                const tTVPPointD p0{ p[0].x + ox, p[0].y + oy };
                const tTVPPointD p1{ p[1].x + ox, p[1].y + oy };
                const tTVPPointD p2{ p[nx].x + ox, p[nx].y + oy };
                const tTVPPointD p3{ p[nx + 1].x + ox, p[nx + 1].y + oy };

                _dstPoints.insert(_dstPoints.end(),
                                  { p0, p1, p2, p1, p2, p3 });

                const double u0 = srcBaseX + left;
                const double v0 = srcBaseY + top;
                const double u1 = srcBaseX + right;
                const double v1 = srcBaseY + bottom;
                _srcPoints.insert(_srcPoints.end(), {
                    { u0, v0 }, { u1, v0 }, { u0, v1 },
                    { u1, v0 }, { u0, v1 }, { u1, v1 },
                });
            }
        }

        if(_dstPoints.size() == startSize) {
            return false;
        }
        ++_stats.enqueuedDraws;
        return true;
    }

    bool DrawBatch::enqueueBlit(iTVPTexture2D *target, const RectI &clipRect,
                                std::int32_t dstX, std::int32_t dstY,
                                iTVPTexture2D *source, const RectI &sourceRect,
                                const DrawStyle &style) {
        if(!target || !source || sourceRect.empty()) {
            return false;
        }
        const auto x0 = static_cast<float>(dstX);
        const auto y0 = static_cast<float>(dstY);
        const auto x1 = static_cast<float>(dstX + sourceRect.width());
        const auto y1 = static_cast<float>(dstY + sourceRect.height());
        const Point2f quad[4] = {
            { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 }
        };
        return enqueueQuad(target, clipRect, source, sourceRect, quad, style);
    }

    bool clear(iTVPTexture2D *target, const RectI &rect, std::uint32_t argb) {
        tTVPRect clamped;
        if(!clampToTexture(target, rect, clamped)) {
            return false;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager) {
            return false;
        }
        static std::uint32_t kFillHint = 0u;
        auto *method = manager->GetRenderMethod("FillARGB", &kFillHint);
        if(!method) {
            return false;
        }
        const int colorId = method->EnumParameterID("color");
        if(colorId >= 0) {
            method->SetParameterColor4B(colorId, argb);
        }
        manager->OperateRect(method, target, nullptr, clamped,
                             tRenderTexRectArray());
        return true;
    }

    bool drawQuad(iTVPTexture2D *target, const RectI &clipRect,
                  iTVPTexture2D *source, const RectI &sourceRect,
                  const Point2f quad[4], const DrawStyle &style) {
        if(!target || !source || !quad) {
            return false;
        }
        const int opacity = std::clamp<int>(style.opacity, 0, 255);
        if(opacity <= 0) {
            return false;
        }
        tTVPRect clampedClip;
        tTVPRect clampedSrc;
        if(!clampToTexture(target, clipRect, clampedClip) ||
           !clampToTexture(source, sourceRect, clampedSrc)) {
            return false;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager) {
            return false;
        }
        auto *method = selectMethod(manager, style, opacity);
        if(!method) {
            return false;
        }

        const double ox = style.xOffset;
        const double oy = style.yOffset;
        // Input quad order is TL (0), TR (1), BR (2), BL (3).
        const std::array<tTVPPointD, 6> dstPoints = { {
            { quad[0].x + ox, quad[0].y + oy },
            { quad[1].x + ox, quad[1].y + oy },
            { quad[3].x + ox, quad[3].y + oy },
            { quad[1].x + ox, quad[1].y + oy },
            { quad[3].x + ox, quad[3].y + oy },
            { quad[2].x + ox, quad[2].y + oy },
        } };
        const auto l = static_cast<double>(clampedSrc.left);
        const auto t = static_cast<double>(clampedSrc.top);
        const auto r = static_cast<double>(clampedSrc.right);
        const auto b = static_cast<double>(clampedSrc.bottom);
        const std::array<tTVPPointD, 6> srcPoints = { {
            { l, t }, { r, t }, { l, b },
            { r, t }, { l, b }, { r, b },
        } };
        tRenderTexQuadArray::Element srcElem(source, srcPoints.data());
        manager->OperateTriangles(method, 2, target, nullptr, clampedClip,
                                  dstPoints.data(),
                                  tRenderTexQuadArray(&srcElem, 1));
        return true;
    }

    bool drawMesh(iTVPTexture2D *target, const RectI &clipRect,
                  iTVPTexture2D *source, const RectI &sourceRect,
                  std::int32_t divX, std::int32_t divY, const Point2f *points,
                  std::size_t count, const DrawStyle &style) {
        if(!target || !source || !points || divX < 2 || divY < 2) {
            return false;
        }
        const auto nx = static_cast<std::size_t>(divX);
        const auto ny = static_cast<std::size_t>(divY);
        if(ny > count / nx) {
            return false;
        }
        const int opacity = std::clamp<int>(style.opacity, 0, 255);
        if(opacity <= 0) {
            return false;
        }
        tTVPRect clampedClip;
        tTVPRect clampedSrc;
        if(!clampToTexture(target, clipRect, clampedClip) ||
           !clampToTexture(source, sourceRect, clampedSrc)) {
            return false;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager) {
            return false;
        }
        auto *method = selectMethod(manager, style, opacity);
        if(!method) {
            return false;
        }

        const std::size_t vertexCount = (nx - 1u) * (ny - 1u) * 6u;
        std::vector<tTVPPointD> dstPoints;
        std::vector<tTVPPointD> srcPoints;
        dstPoints.reserve(vertexCount);
        srcPoints.reserve(vertexCount);

        const int srcW = clampedSrc.get_width();
        const int srcH = clampedSrc.get_height();
        const auto srcBaseX = static_cast<double>(clampedSrc.left);
        const auto srcBaseY = static_cast<double>(clampedSrc.top);
        const double ox = style.xOffset;
        const double oy = style.yOffset;

        for(std::int32_t y = 0; y < divY - 1; ++y) {
            const double top = floorGridEdge(srcH, y, divY);
            const double bottom =
                std::min(static_cast<double>(srcH),
                         std::max(top + 1.0, floorGridEdge(srcH, y + 1, divY)));
            for(std::int32_t x = 0; x < divX - 1; ++x) {
                const double left = floorGridEdge(srcW, x, divX);
                const double right = std::min(
                    static_cast<double>(srcW),
                    std::max(left + 1.0, floorGridEdge(srcW, x + 1, divX)));
                if(right <= left || bottom <= top) {
                    continue;
                }

                const Point2f *p =
                    points + static_cast<std::size_t>(y) * nx +
                    static_cast<std::size_t>(x);
                const tTVPPointD p0{ p[0].x + ox, p[0].y + oy };
                const tTVPPointD p1{ p[1].x + ox, p[1].y + oy };
                const tTVPPointD p2{ p[nx].x + ox, p[nx].y + oy };
                const tTVPPointD p3{ p[nx + 1].x + ox, p[nx + 1].y + oy };

                dstPoints.insert(dstPoints.end(),
                                 { p0, p1, p2, p1, p2, p3 });

                const double u0 = srcBaseX + left;
                const double v0 = srcBaseY + top;
                const double u1 = srcBaseX + right;
                const double v1 = srcBaseY + bottom;
                srcPoints.insert(srcPoints.end(), {
                    { u0, v0 }, { u1, v0 }, { u0, v1 },
                    { u1, v0 }, { u0, v1 }, { u1, v1 },
                });
            }
        }

        if(dstPoints.empty()) {
            return false;
        }

        // Batch all mesh triangles into one draw so blend targets snapshot once.
        const int triangleCount = static_cast<int>(dstPoints.size() / 3u);
        tRenderTexQuadArray::Element srcElem(source, srcPoints.data());
        manager->OperateTriangles(method, triangleCount, target, nullptr,
                                  clampedClip, dstPoints.data(),
                                  tRenderTexQuadArray(&srcElem, 1));
        return true;
    }

    bool blit(iTVPTexture2D *target, const RectI &clipRect, std::int32_t dstX,
              std::int32_t dstY, iTVPTexture2D *source, const RectI &sourceRect,
              const DrawStyle &style) {
        if(!target || !source || sourceRect.empty()) {
            return false;
        }
        if(style.xOffset != 0.0 || style.yOffset != 0.0) {
            const auto x0 = static_cast<float>(dstX);
            const auto y0 = static_cast<float>(dstY);
            const auto x1 = static_cast<float>(dstX + sourceRect.width());
            const auto y1 = static_cast<float>(dstY + sourceRect.height());
            const Point2f quad[4] = {
                { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 }
            };
            return drawQuad(target, clipRect, source, sourceRect, quad, style);
        }

        const int opacity = std::clamp<int>(style.opacity, 0, 255);
        if(opacity <= 0) {
            return false;
        }

        tTVPRect clampedClip;
        if(!clampToTexture(target, clipRect, clampedClip)) {
            return false;
        }

        std::int32_t srcLeft = sourceRect.left;
        std::int32_t srcTop = sourceRect.top;
        std::int32_t srcRight = sourceRect.right;
        std::int32_t srcBottom = sourceRect.bottom;

        // Clip source bounds first and adjust destination origin by the trim.
        const auto srcTexW = static_cast<std::int32_t>(source->GetWidth());
        const auto srcTexH = static_cast<std::int32_t>(source->GetHeight());
        if(srcLeft < 0) {
            dstX -= srcLeft;
            srcLeft = 0;
        }
        if(srcTop < 0) {
            dstY -= srcTop;
            srcTop = 0;
        }
        srcRight = std::min(srcRight, srcTexW);
        srcBottom = std::min(srcBottom, srcTexH);
        if(srcRight <= srcLeft || srcBottom <= srcTop) {
            return false;
        }

        std::int32_t dstLeft = dstX;
        std::int32_t dstTop = dstY;
        std::int32_t dstRight = dstX + (srcRight - srcLeft);
        std::int32_t dstBottom = dstY + (srcBottom - srcTop);

        if(dstLeft < clampedClip.left) {
            srcLeft += clampedClip.left - dstLeft;
            dstLeft = clampedClip.left;
        }
        if(dstTop < clampedClip.top) {
            srcTop += clampedClip.top - dstTop;
            dstTop = clampedClip.top;
        }
        if(dstRight > clampedClip.right) {
            srcRight -= dstRight - clampedClip.right;
            dstRight = clampedClip.right;
        }
        if(dstBottom > clampedClip.bottom) {
            srcBottom -= dstBottom - clampedClip.bottom;
            dstBottom = clampedClip.bottom;
        }
        if(dstRight <= dstLeft || dstBottom <= dstTop) {
            return false;
        }

        auto *manager = TVPGetRenderManager();
        if(!manager) {
            return false;
        }
        auto *method = selectMethod(manager, style, opacity);
        if(!method) {
            return false;
        }

        tRenderTexRectArray::Element srcElem[] = {
            tRenderTexRectArray::Element(
                source, tTVPRect(srcLeft, srcTop, srcRight, srcBottom))
        };
        manager->OperateRect(method, target, nullptr,
                             tTVPRect(dstLeft, dstTop, dstRight, dstBottom),
                             tRenderTexRectArray(srcElem));
        return true;
    }

} // namespace motion::render::draw_ops
