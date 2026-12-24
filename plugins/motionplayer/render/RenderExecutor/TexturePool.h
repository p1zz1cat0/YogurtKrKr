#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

class iTVPTexture2D;

namespace motion::render {

    class TexturePool;

    // Move-only RAII handle for a pooled off-screen iTVPTexture2D.
    // Returns the texture to its owning TexturePool on destruction or
    // release() without resizing the backing allocation.
    // A PooledTexture must not outlive its owning TexturePool.
    class PooledTexture {
    public:
        PooledTexture() noexcept = default;
        ~PooledTexture() noexcept;

        PooledTexture(const PooledTexture &) = delete;
        PooledTexture &operator=(const PooledTexture &) = delete;

        PooledTexture(PooledTexture &&other) noexcept;
        PooledTexture &operator=(PooledTexture &&other) noexcept;

        iTVPTexture2D *texture() const noexcept { return _texture; }
        std::int32_t validWidth() const noexcept { return _validWidth; }
        std::int32_t validHeight() const noexcept { return _validHeight; }
        std::uint32_t bucketWidth() const noexcept { return _bucketWidth; }
        std::uint32_t bucketHeight() const noexcept { return _bucketHeight; }

        explicit operator bool() const noexcept { return _texture != nullptr; }

        // Return the backing texture to the pool and clear this handle.
        void release() noexcept;

    private:
        friend class TexturePool;

        PooledTexture(TexturePool *pool, std::uint64_t epoch,
                      iTVPTexture2D *texture, std::int32_t validWidth,
                      std::int32_t validHeight, std::uint32_t bucketWidth,
                      std::uint32_t bucketHeight) noexcept;

        TexturePool *_pool = nullptr;
        std::uint64_t _epoch = 0;
        iTVPTexture2D *_texture = nullptr;
        std::int32_t _validWidth = 0;
        std::int32_t _validHeight = 0;
        std::uint32_t _bucketWidth = 0;
        std::uint32_t _bucketHeight = 0;
    };

    // Bucketed pool of reusable off-screen iTVPTexture2D surfaces.
    // Backing textures keep their bucket size across acquires to avoid SetSize
    // thrashing when command bounds jitter by a few pixels.
    class TexturePool {
    public:
        using TextureFactory =
            std::function<iTVPTexture2D *(std::uint32_t width,
                                          std::uint32_t height)>;

        // When factory is null, textures are created through
        // TVPGetRenderManager().
        explicit TexturePool(TextureFactory factory = nullptr);
        ~TexturePool();

        TexturePool(const TexturePool &) = delete;
        TexturePool &operator=(const TexturePool &) = delete;
        TexturePool(TexturePool &&) = delete;
        TexturePool &operator=(TexturePool &&) = delete;

        // Compute the rounded bucket dimension for a positive texture extent.
        static std::uint32_t bucketExtent(std::int32_t size) noexcept;

        // Acquire a texture large enough for (width, height).
        // Callers must restrict reads, clears, and draws to
        // [0, 0, validWidth(), validHeight()).
        PooledTexture acquire(std::int32_t width, std::int32_t height);

        // Release all idle pooled textures. Handles acquired before clear()
        // release their texture instead of returning it to the cleared pool.
        void clear();

        // Trim idle textures until idleCount() <= maxIdle.
        void trimIdle(std::size_t maxIdle);

        std::size_t idleCount() const noexcept;
        std::size_t liveCount() const noexcept { return _liveCount; }
        std::size_t allocationCount() const noexcept {
            return _allocationCount;
        }
        std::size_t reuseCount() const noexcept { return _reuseCount; }

    private:
        friend class PooledTexture;

        struct BucketKey {
            std::uint32_t width = 0;
            std::uint32_t height = 0;

            constexpr bool operator==(const BucketKey &other) const noexcept {
                return width == other.width && height == other.height;
            }
        };

        struct Bucket {
            BucketKey key;
            std::vector<iTVPTexture2D *> idle;
        };

        void returnTexture(std::uint64_t epoch, iTVPTexture2D *texture,
                           std::uint32_t bucketWidth,
                           std::uint32_t bucketHeight) noexcept;
        Bucket &findOrCreateBucket(std::uint32_t bucketWidth,
                                   std::uint32_t bucketHeight);

        TextureFactory _factory;
        std::vector<Bucket> _buckets;
        std::uint64_t _epoch = 1;
        std::size_t _liveCount = 0;
        std::size_t _allocationCount = 0;
        std::size_t _reuseCount = 0;
    };

} // namespace motion::render
