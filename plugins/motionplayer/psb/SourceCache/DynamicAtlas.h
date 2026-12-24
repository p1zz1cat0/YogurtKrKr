#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

class iTVPTexture2D;

namespace motion::detail {

    struct AtlasRect {
        std::int32_t left = 0;
        std::int32_t top = 0;
        std::int32_t right = 0;
        std::int32_t bottom = 0;

        std::int32_t width() const noexcept { return right - left; }
        std::int32_t height() const noexcept { return bottom - top; }
        bool empty() const noexcept { return left >= right || top >= bottom; }
    };

    struct AtlasAllocation {
        iTVPTexture2D *texture = nullptr;
        std::size_t pageIndex = 0;
        AtlasRect rect{};

        bool valid() const noexcept {
            return texture != nullptr && !rect.empty();
        }
    };

    // Optional hooks so unit tests can inspect padded uploads without a GL context.
    struct AtlasTextureOps {
        std::function<iTVPTexture2D *(std::int32_t width, std::int32_t height)>
            createPage;
        std::function<void(iTVPTexture2D *tex, const void *rgbaPixels,
                           std::int32_t pitchBytes, std::int32_t x,
                           std::int32_t y, std::int32_t w, std::int32_t h)>
            uploadSubRect;
        std::function<void(iTVPTexture2D *tex)> releasePage;
    };

    // Shelf-packed RGBA8 texture atlas with a 1 px duplicated border per item
    // to prevent GL_LINEAR sampling from bleeding across neighbor slots.
    class DynamicAtlas {
    public:
        static constexpr std::int32_t kDefaultPageSize = 2048;
        static constexpr std::int32_t kDefaultMaxItemSize = 1024;

        explicit DynamicAtlas(std::int32_t pageSize = kDefaultPageSize,
                              std::int32_t maxItemSize = kDefaultMaxItemSize,
                              AtlasTextureOps ops = {});
        ~DynamicAtlas();

        DynamicAtlas(const DynamicAtlas &) = delete;
        DynamicAtlas &operator=(const DynamicAtlas &) = delete;
        DynamicAtlas(DynamicAtlas &&other) noexcept;
        DynamicAtlas &operator=(DynamicAtlas &&other) noexcept;

        bool canPack(std::int32_t width, std::int32_t height) const noexcept;
        // Input pixels are 4 bytes per pixel. When pixelsAreBgra is true,
        // pack() swaps red and blue into KrKr2's RGBA texture byte order.
        AtlasAllocation pack(const std::uint8_t *pixels,
                             std::int32_t pitchBytes, std::int32_t width,
                             std::int32_t height, bool pixelsAreBgra);
        std::size_t pageCount() const noexcept { return _pages.size(); }
        void clear();

    private:
        struct Shelf {
            std::int32_t y = 0;
            std::int32_t height = 0;
            std::int32_t cursorX = 0;
        };

        struct Page {
            iTVPTexture2D *texture = nullptr;
            std::vector<Shelf> shelves;
            std::int32_t nextShelfY = 0;
        };

        bool findSlot(Page &page, std::int32_t paddedW, std::int32_t paddedH,
                      std::int32_t &outX, std::int32_t &outY) const noexcept;
        void commitSlot(Page &page, std::int32_t paddedW, std::int32_t paddedH,
                        std::int32_t &outX, std::int32_t &outY);

        std::int32_t _pageSize = kDefaultPageSize;
        std::int32_t _maxItemSize = kDefaultMaxItemSize;
        AtlasTextureOps _ops;
        std::vector<Page> _pages;
    };

} // namespace motion::detail
