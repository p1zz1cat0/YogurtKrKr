#include "DynamicAtlas.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include <cocos2d.h>
#include "RenderManager.h"

namespace motion::detail {

    namespace {

        constexpr std::int32_t kBorderPixels = 1;
        constexpr std::int32_t kBytesPerPixel = 4;

        iTVPTexture2D *defaultCreatePage(std::int32_t width,
                                         std::int32_t height) {
            auto *manager = TVPGetRenderManager();
            if(!manager || manager->IsSoftware() || width <= 0 || height <= 0) {
                return nullptr;
            }
            const std::size_t pitch =
                static_cast<std::size_t>(width) * kBytesPerPixel;
            std::vector<std::uint8_t> zeroes(
                pitch * static_cast<std::size_t>(height), 0);
            // NO_COMPRESS keeps _scaleW == _scaleH == 1 so sub-rect pixel
            // coordinates match logical texel positions directly.
            auto *texture = manager->CreateTexture2D(
                zeroes.data(), static_cast<int>(pitch),
                static_cast<unsigned int>(width),
                static_cast<unsigned int>(height), TVPTextureFormat::RGBA,
                RENDER_CREATE_TEXTURE_FLAG_NO_COMPRESS);
            if(texture) {
                if(auto *adapter = texture->GetAdapterTexture(nullptr)) {
                    adapter->setTexParameters(cocos2d::Texture2D::TexParams{
                        GL_LINEAR, GL_LINEAR, GL_CLAMP_TO_EDGE,
                        GL_CLAMP_TO_EDGE });
                }
            }
            return texture;
        }

        void defaultUploadSubRect(iTVPTexture2D *texture,
                                  const void *rgbaPixels,
                                  std::int32_t pitchBytes, std::int32_t x,
                                  std::int32_t y, std::int32_t w,
                                  std::int32_t h) {
            if(!texture || !rgbaPixels || w <= 0 || h <= 0) {
                return;
            }
            texture->Update(rgbaPixels, TVPTextureFormat::RGBA, pitchBytes,
                            tTVPRect(x, y, x + w, y + h));
        }

        void defaultReleasePage(iTVPTexture2D *texture) {
            if(texture) {
                texture->Release();
            }
        }

        // Build a (width + 2) x (height + 2) RGBA buffer with clamped 1 px
        // borders and corners so linear filtering never samples adjacent slots.
        std::vector<std::uint8_t> buildPaddedRgba(const std::uint8_t *pixels,
                                                  std::int32_t pitchBytes,
                                                  std::int32_t width,
                                                  std::int32_t height,
                                                  bool pixelsAreBgra) {
            const std::int32_t paddedW = width + kBorderPixels * 2;
            const std::int32_t paddedH = height + kBorderPixels * 2;
            const std::size_t dstPitch =
                static_cast<std::size_t>(paddedW) * kBytesPerPixel;
            std::vector<std::uint8_t> buffer(
                dstPitch * static_cast<std::size_t>(paddedH), 0);

            for(std::int32_t y = 0; y < height; ++y) {
                const std::uint8_t *srcRow =
                    pixels + static_cast<std::size_t>(y) * pitchBytes;
                std::uint8_t *dstRow =
                    buffer.data() + static_cast<std::size_t>(y + 1) * dstPitch;
                std::uint8_t *dstInner = dstRow + kBytesPerPixel;

                if(!pixelsAreBgra) {
                    std::memcpy(dstInner, srcRow,
                                static_cast<std::size_t>(width) *
                                    kBytesPerPixel);
                } else {
                    for(std::int32_t x = 0; x < width; ++x) {
                        const std::uint8_t *src =
                            srcRow + static_cast<std::size_t>(x) *
                                kBytesPerPixel;
                        std::uint8_t *dst =
                            dstInner + static_cast<std::size_t>(x) *
                                kBytesPerPixel;
                        dst[0] = src[2];
                        dst[1] = src[1];
                        dst[2] = src[0];
                        dst[3] = src[3];
                    }
                }

                // Duplicate left and right edge pixels.
                std::memcpy(dstRow, dstInner, kBytesPerPixel);
                std::memcpy(
                    dstInner + static_cast<std::size_t>(width) * kBytesPerPixel,
                    dstInner +
                        static_cast<std::size_t>(width - 1) * kBytesPerPixel,
                    kBytesPerPixel);
            }

            // Duplicate top and bottom padded rows, which also fills the 4 corners.
            std::memcpy(buffer.data(), buffer.data() + dstPitch, dstPitch);
            std::memcpy(
                buffer.data() +
                    static_cast<std::size_t>(paddedH - 1) * dstPitch,
                buffer.data() +
                    static_cast<std::size_t>(paddedH - 2) * dstPitch,
                dstPitch);
            return buffer;
        }

    } // namespace

    DynamicAtlas::DynamicAtlas(std::int32_t pageSize, std::int32_t maxItemSize,
                               AtlasTextureOps ops) :
        _pageSize(std::max<std::int32_t>(0, pageSize)),
        _maxItemSize(std::max<std::int32_t>(0, maxItemSize)),
        _ops(std::move(ops)) {
        if(!_ops.createPage) {
            _ops.createPage = defaultCreatePage;
        }
        if(!_ops.uploadSubRect) {
            _ops.uploadSubRect = defaultUploadSubRect;
        }
        if(!_ops.releasePage) {
            _ops.releasePage = defaultReleasePage;
        }
    }

    DynamicAtlas::~DynamicAtlas() { clear(); }

    DynamicAtlas::DynamicAtlas(DynamicAtlas &&other) noexcept :
        _pageSize(other._pageSize), _maxItemSize(other._maxItemSize),
        _ops(std::move(other._ops)), _pages(std::move(other._pages)) {
        other._pageSize = 0;
        other._maxItemSize = 0;
    }

    DynamicAtlas &DynamicAtlas::operator=(DynamicAtlas &&other) noexcept {
        if(this != &other) {
            clear();
            _pageSize = other._pageSize;
            _maxItemSize = other._maxItemSize;
            _ops = std::move(other._ops);
            _pages = std::move(other._pages);
            other._pageSize = 0;
            other._maxItemSize = 0;
        }
        return *this;
    }

    bool DynamicAtlas::canPack(std::int32_t width,
                               std::int32_t height) const noexcept {
        if(width <= 0 || height <= 0 || _pageSize <= kBorderPixels * 2 ||
           _maxItemSize <= 0) {
            return false;
        }
        if(width > _maxItemSize || height > _maxItemSize) {
            return false;
        }
        const std::int64_t paddedW =
            static_cast<std::int64_t>(width) + kBorderPixels * 2;
        const std::int64_t paddedH =
            static_cast<std::int64_t>(height) + kBorderPixels * 2;
        return paddedW <= _pageSize && paddedH <= _pageSize;
    }

    bool DynamicAtlas::findSlot(Page &page, std::int32_t paddedW,
                                std::int32_t paddedH, std::int32_t &outX,
                                std::int32_t &outY) const noexcept {
        for(const auto &shelf : page.shelves) {
            if(paddedH <= shelf.height &&
               shelf.cursorX + paddedW <= _pageSize) {
                outX = shelf.cursorX;
                outY = shelf.y;
                return true;
            }
        }
        if(page.nextShelfY + paddedH <= _pageSize) {
            outX = 0;
            outY = page.nextShelfY;
            return true;
        }
        return false;
    }

    void DynamicAtlas::commitSlot(Page &page, std::int32_t paddedW,
                                  std::int32_t paddedH, std::int32_t &outX,
                                  std::int32_t &outY) {
        for(auto &shelf : page.shelves) {
            if(paddedH <= shelf.height &&
               shelf.cursorX + paddedW <= _pageSize) {
                outX = shelf.cursorX;
                outY = shelf.y;
                shelf.cursorX += paddedW;
                return;
            }
        }
        outX = 0;
        outY = page.nextShelfY;
        page.shelves.push_back(Shelf{ outY, paddedH, paddedW });
        page.nextShelfY += paddedH;
    }

    AtlasAllocation DynamicAtlas::pack(const std::uint8_t *pixels,
                                       std::int32_t pitchBytes,
                                       std::int32_t width, std::int32_t height,
                                       bool pixelsAreBgra) {
        if(!pixels || !canPack(width, height)) {
            return {};
        }
        const std::int64_t minPitch =
            static_cast<std::int64_t>(width) * kBytesPerPixel;
        if(static_cast<std::int64_t>(pitchBytes) < minPitch) {
            return {};
        }

        const std::int32_t paddedW = width + kBorderPixels * 2;
        const std::int32_t paddedH = height + kBorderPixels * 2;

        std::size_t pageIndex = _pages.size();
        std::int32_t slotX = 0;
        std::int32_t slotY = 0;
        for(std::size_t i = 0; i < _pages.size(); ++i) {
            if(findSlot(_pages[i], paddedW, paddedH, slotX, slotY)) {
                pageIndex = i;
                break;
            }
        }

        if(pageIndex == _pages.size()) {
            iTVPTexture2D *texture = _ops.createPage(_pageSize, _pageSize);
            if(!texture) {
                return {};
            }
            _pages.push_back(Page{ texture, {}, 0 });
        }

        Page &page = _pages[pageIndex];
        commitSlot(page, paddedW, paddedH, slotX, slotY);

        const auto padded =
            buildPaddedRgba(pixels, pitchBytes, width, height, pixelsAreBgra);
        _ops.uploadSubRect(page.texture, padded.data(),
                           paddedW * kBytesPerPixel, slotX, slotY, paddedW,
                           paddedH);

        return AtlasAllocation{
            page.texture,
            pageIndex,
            AtlasRect{ slotX + kBorderPixels, slotY + kBorderPixels,
                       slotX + kBorderPixels + width,
                       slotY + kBorderPixels + height },
        };
    }

    void DynamicAtlas::clear() {
        for(auto &page : _pages) {
            if(page.texture && _ops.releasePage) {
                _ops.releasePage(page.texture);
            }
            page.texture = nullptr;
        }
        _pages.clear();
    }

} // namespace motion::detail
