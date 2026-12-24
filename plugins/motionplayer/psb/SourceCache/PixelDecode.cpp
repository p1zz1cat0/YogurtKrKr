#include "PixelDecode.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

#include <cocos2d.h>
#include "BitmapIntf.h"
#include "GraphicsLoaderIntf.h"
#include "LayerBitmapIntf.h"
#include "RenderManager.h"
#include "StorageIntf.h"
#include <spdlog/spdlog.h>

#include "../../emote/EmoteCompatInternal.h"
#include "../../player/PlayerInternal.h"

namespace motion::detail {

    namespace {

        std::array<int, 4> unpackPackedRgba(std::uint32_t packedColor) {
            return {
                static_cast<int>(packedColor & 0xFFu),
                static_cast<int>((packedColor >> 8) & 0xFFu),
                static_cast<int>((packedColor >> 16) & 0xFFu),
                static_cast<int>((packedColor >> 24) & 0xFFu),
            };
        }

        void pushGraphicCandidates(std::vector<ttstr> &candidates,
                                   const ttstr &base) {
            if(base.IsEmpty()) {
                return;
            }

            candidates.push_back(base);
            const auto raw = narrow(base);
            if(raw.find('.') != std::string::npos) {
                return;
            }

            static const char *exts[] = { ".png", ".webp", ".jpg",  ".jpeg",
                                          ".bmp", ".tlg",  ".pimg", ".psb" };
            for(const auto *ext : exts) {
                candidates.emplace_back(base + ttstr{ ext });
            }
        }

    } // namespace

    bool packedColorsAreNeutral(
        const std::array<std::uint32_t, 4> &colors) noexcept {
        const auto c0 = colors[0];
        const auto c1 = colors[1];
        const auto c2 = colors[2];
        const auto c3 = colors[3];
        const bool isDefault = c0 == 0xFF808080u && c1 == 0xFF808080u &&
            c2 == 0xFF808080u && c3 == 0xFF808080u;
        const bool isOpaqueWhite = (c0 & c1 & c2 & c3) == 0xFFFFFFFFu;
        return isDefault || isOpaqueWhite;
    }

    void copyAndApplyPackedCornerTint(
        const tTVPBaseBitmap &source, tTVPBaseBitmap &destination,
        const std::array<std::uint32_t, 4> &packedColors, bool halfAlphaBlend) {
        if(packedColorsAreNeutral(packedColors)) {
            return;
        }

        const auto topLeft = unpackPackedRgba(packedColors[0]);
        const auto topRight = unpackPackedRgba(packedColors[1]);
        const auto bottomRight = unpackPackedRgba(packedColors[2]);
        const auto bottomLeft = unpackPackedRgba(packedColors[3]);
        const int width = static_cast<int>(source.GetWidth());
        const int height = static_cast<int>(source.GetHeight());
        if(width <= 0 || height <= 0) {
            return;
        }

        const int colorDivisor = halfAlphaBlend ? 128 : 255;
        const bool uniform = packedColors[0] == packedColors[1] &&
            packedColors[1] == packedColors[2] &&
            packedColors[2] == packedColors[3];
        if(uniform) {
            const auto tint = topLeft;
            for(int y = 0; y < height; ++y) {
                const auto *srcRow = static_cast<const std::uint8_t *>(
                    source.GetScanLine(static_cast<tjs_uint>(y)));
                auto *dstRow = static_cast<std::uint8_t *>(
                    destination.GetScanLineForWrite(static_cast<tjs_uint>(y)));
                for(int x = 0; x < width; ++x) {
                    const auto *src = srcRow + static_cast<size_t>(x) * 4u;
                    auto *dst = dstRow + static_cast<size_t>(x) * 4u;
                    dst[2] = static_cast<std::uint8_t>(std::min(
                        255,
                        tint[0] * static_cast<int>(src[2]) / colorDivisor));
                    dst[1] = static_cast<std::uint8_t>(std::min(
                        255,
                        tint[1] * static_cast<int>(src[1]) / colorDivisor));
                    dst[0] = static_cast<std::uint8_t>(std::min(
                        255,
                        tint[2] * static_cast<int>(src[0]) / colorDivisor));
                    dst[3] = static_cast<std::uint8_t>(std::min(
                        255,
                        tint[3] * static_cast<int>(src[3]) / colorDivisor));
                }
            }
            return;
        }

        const int spanX = std::max(width - 1, 1);
        const int spanY = std::max(height - 1, 1);
        const auto lerpChannel = [](int a, int b, int pos, int span) -> int {
            if(span <= 0) {
                return a;
            }
            return a + (pos * (b - a)) / span;
        };

        for(int y = 0; y < height; ++y) {
            const auto *srcRow = static_cast<const std::uint8_t *>(
                source.GetScanLine(static_cast<tjs_uint>(y)));
            auto *row = static_cast<std::uint8_t *>(
                destination.GetScanLineForWrite(static_cast<tjs_uint>(y)));
            const int rowLeftR =
                lerpChannel(topLeft[0], bottomLeft[0], y, spanY);
            const int rowLeftG =
                lerpChannel(topLeft[1], bottomLeft[1], y, spanY);
            const int rowLeftB =
                lerpChannel(topLeft[2], bottomLeft[2], y, spanY);
            const int rowLeftA =
                lerpChannel(topLeft[3], bottomLeft[3], y, spanY);
            const int rowRightR =
                lerpChannel(topRight[0], bottomRight[0], y, spanY);
            const int rowRightG =
                lerpChannel(topRight[1], bottomRight[1], y, spanY);
            const int rowRightB =
                lerpChannel(topRight[2], bottomRight[2], y, spanY);
            const int rowRightA =
                lerpChannel(topRight[3], bottomRight[3], y, spanY);

            for(int x = 0; x < width; ++x) {
                auto *dst = row + static_cast<size_t>(x) * 4u;
                const auto *src = srcRow + static_cast<size_t>(x) * 4u;
                const int tintR = lerpChannel(rowLeftR, rowRightR, x, spanX);
                const int tintG = lerpChannel(rowLeftG, rowRightG, x, spanX);
                const int tintB = lerpChannel(rowLeftB, rowRightB, x, spanX);
                const int tintA = lerpChannel(rowLeftA, rowRightA, x, spanX);
                dst[2] = static_cast<std::uint8_t>(std::min(
                    255, tintR * static_cast<int>(src[2]) / colorDivisor));
                dst[1] = static_cast<std::uint8_t>(std::min(
                    255, tintG * static_cast<int>(src[1]) / colorDivisor));
                dst[0] = static_cast<std::uint8_t>(std::min(
                    255, tintB * static_cast<int>(src[0]) / colorDivisor));
                dst[3] = static_cast<std::uint8_t>(std::min(
                    255, tintA * static_cast<int>(src[3]) / colorDivisor));
            }
        }
    }

    ttstr resolveMotionSourcePath(const MotionSnapshot &snapshot,
                                  const std::string &source) {
        if(source.empty() || internal::isMotionCrossReference(source)) {
            return {};
        }

        std::vector<ttstr> candidates;
        const auto sourcePath = widen(source);
        const auto lastSlash = source.rfind('/');
        const auto baseName = lastSlash == std::string::npos
            ? source
            : source.substr(lastSlash + 1);

        const auto appendCandidatesForSnapshot =
            [&](const MotionSnapshot &snap) {
                pushGraphicCandidates(candidates, sourcePath);
                appendEmbeddedSourceCandidates(snap, source, candidates);
                for(const auto &alias : snap.resourceAliases) {
                    const auto embeddedBase = ttstr{ TJS_W("psb://") } +
                        widen(alias) + TJS_W("/") + sourcePath;
                    pushGraphicCandidates(candidates, embeddedBase);
                }
                for(const auto &[resPath, ignored] : snap.resourcesByPath) {
                    (void)ignored;
                    const auto targetSuffix = "/" + baseName + "/pixel";
                    if(resPath.size() >= targetSuffix.size() &&
                       resPath.compare(resPath.size() - targetSuffix.size(),
                                       targetSuffix.size(),
                                       targetSuffix) == 0) {
                        for(const auto &alias : snap.resourceAliases) {
                            const auto psbPath = ttstr{ TJS_W("psb://") } +
                                widen(alias) + TJS_W("/") + widen(resPath);
                            pushGraphicCandidates(candidates, psbPath);
                        }
                    }
                }
            };

        appendCandidatesForSnapshot(snapshot);
        for(const auto &attached : snapshot.attachedSnapshots) {
            if(attached) {
                appendCandidatesForSnapshot(*attached);
            }
        }

        std::unordered_set<std::string> seen;
        for(const auto &candidate : candidates) {
            const auto candidateKey = narrow(candidate);
            if(!seen.insert(candidateKey).second || candidate.IsEmpty()) {
                continue;
            }
            if(candidateKey.rfind("psb://", 0) == 0) {
                if(TVPIsExistentStorage(candidate)) {
                    return candidate;
                }
                continue;
            }
            if(const auto placed = TVPGetPlacedPath(candidate);
               !placed.IsEmpty()) {
                return placed;
            }
        }
        return {};
    }

    std::shared_ptr<tTVPBaseBitmap> loadGraphicBitmap(const ttstr &path) {
        if(path.IsEmpty()) {
            return nullptr;
        }

        ttstr loadPath = path;
        const auto pathString = narrow(path);
        if(pathString.rfind('.') == std::string::npos ||
           pathString.rfind('.') < pathString.rfind('/')) {
            loadPath = path + TJS_W(".png");
        }

        try {
            auto bmp = std::make_shared<tTVPBaseBitmap>(1, 1, 32);
            TVPLoadGraphic(bmp.get(), loadPath, TVP_clNone, 0, 0, glmNormal,
                           nullptr, nullptr);
            if(bmp->GetWidth() > 0 && bmp->GetHeight() > 0) {
                return bmp;
            }
        } catch(...) {
        }
        return nullptr;
    }

    std::shared_ptr<tTVPBaseBitmap>
    loadPsbBitmap(const MotionSnapshot &snapshot,
                  const std::string &sourceKey) {
        int width = 0, height = 0;
        double originX = 0.0, originY = 0.0;
        internal::PsbIconPixels pixels;
        const auto *resource = internal::findPSBResourceBySourceName(
            snapshot, sourceKey, width, height, originX, originY, &pixels);
        if(!resource || width <= 0 || height <= 0 || resource->data.empty()) {
            if(auto logger = spdlog::get("plugin")) {
                logger->warn(
                    "loadPsbBitmap miss key={} resource={} size={}x{} data={}",
                    sourceKey, resource != nullptr, width, height,
                    resource ? resource->data.size() : 0);
            }
            return nullptr;
        }

        auto bmp = std::make_shared<tTVPBaseBitmap>(
            static_cast<tjs_uint>(width), static_cast<tjs_uint>(height), 32);
        if(pixels.rawAtlas) {
            // The atlas bounds guarantee a full write. Skip the clear.
            for(int y = 0; y < height; ++y) {
                const auto *row = pixels.rawAtlas + y * pixels.atlasPitch;
                TVPReverseRGB(
                    static_cast<tjs_uint32 *>(bmp->GetScanLineForWrite(y)),
                    reinterpret_cast<const tjs_uint32 *>(row), width);
            }
            return bmp;
        }

        const bool useRaw = pixels.decoded.empty();
        const auto *src =
            useRaw ? resource->data.data() : pixels.decoded.data();
        const size_t pixelSize =
            useRaw ? resource->data.size() : pixels.decoded.size();
        tTVPRect fillRect(0, 0, width, height);
        bmp->Fill(fillRect, 0x00000000);
        for(int y = 0; y < height; ++y) {
            auto *row = static_cast<std::uint8_t *>(
                bmp->GetScanLineForWrite(static_cast<tjs_uint>(y)));
            for(int x = 0; x < width; ++x) {
                const size_t sourceIndex =
                    (static_cast<size_t>(y) * width + x) * 4u;
                if(sourceIndex + 3 >= pixelSize) {
                    break;
                }
                auto *dst = row + static_cast<size_t>(x) * 4u;
                // decodePalettizedPsbPixels already reverses BGRA into RGBA and
                // sets pixels.bgra = true; non-palettized PSB bytes are BGRA.
                if(pixels.bgra) {
                    dst[0] = src[sourceIndex + 0];
                    dst[1] = src[sourceIndex + 1];
                    dst[2] = src[sourceIndex + 2];
                } else {
                    dst[0] = src[sourceIndex + 2];
                    dst[1] = src[sourceIndex + 1];
                    dst[2] = src[sourceIndex + 0];
                }
                dst[3] = src[sourceIndex + 3];
            }
        }
        return bmp;
    }

    void configureLinearClampTexture(iTVPTexture2D *texture) {
        if(!texture) {
            return;
        }
        if(auto *adapter = texture->GetAdapterTexture(nullptr)) {
            adapter->setTexParameters(cocos2d::Texture2D::TexParams{
                GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE });
        }
    }

} // namespace motion::detail
