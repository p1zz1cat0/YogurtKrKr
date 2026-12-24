#include "TexturePool.h"

#include "RenderManager.h"

#include <limits>
#include <utility>

namespace motion::render {

    namespace {

        constexpr std::uint32_t kBucketAlignment = 64u;

        iTVPTexture2D *createDefaultTexture(std::uint32_t width,
                                            std::uint32_t height) {
            auto *manager = TVPGetRenderManager();
            if(!manager) {
                return nullptr;
            }
            return manager->CreateTexture2D(nullptr, 0, width, height,
                                            TVPTextureFormat::RGBA,
                                            RENDER_CREATE_TEXTURE_FLAG_ANY);
        }

    } // namespace

    PooledTexture::PooledTexture(TexturePool *pool, std::uint64_t epoch,
                                 iTVPTexture2D *texture,
                                 std::int32_t validWidth,
                                 std::int32_t validHeight,
                                 std::uint32_t bucketWidth,
                                 std::uint32_t bucketHeight) noexcept :
        _pool(pool), _epoch(epoch), _texture(texture), _validWidth(validWidth),
        _validHeight(validHeight), _bucketWidth(bucketWidth),
        _bucketHeight(bucketHeight) {}

    PooledTexture::~PooledTexture() noexcept { release(); }

    PooledTexture::PooledTexture(PooledTexture &&other) noexcept :
        _pool(std::exchange(other._pool, nullptr)),
        _epoch(std::exchange(other._epoch, 0u)),
        _texture(std::exchange(other._texture, nullptr)),
        _validWidth(std::exchange(other._validWidth, 0)),
        _validHeight(std::exchange(other._validHeight, 0)),
        _bucketWidth(std::exchange(other._bucketWidth, 0u)),
        _bucketHeight(std::exchange(other._bucketHeight, 0u)) {}

    PooledTexture &PooledTexture::operator=(PooledTexture &&other) noexcept {
        if(this != &other) {
            release();
            _pool = std::exchange(other._pool, nullptr);
            _epoch = std::exchange(other._epoch, 0u);
            _texture = std::exchange(other._texture, nullptr);
            _validWidth = std::exchange(other._validWidth, 0);
            _validHeight = std::exchange(other._validHeight, 0);
            _bucketWidth = std::exchange(other._bucketWidth, 0u);
            _bucketHeight = std::exchange(other._bucketHeight, 0u);
        }
        return *this;
    }

    void PooledTexture::release() noexcept {
        if(!_texture) {
            return;
        }
        TexturePool *pool = std::exchange(_pool, nullptr);
        const std::uint64_t epoch = std::exchange(_epoch, 0u);
        iTVPTexture2D *texture = std::exchange(_texture, nullptr);
        _validWidth = 0;
        _validHeight = 0;
        const std::uint32_t bucketWidth = std::exchange(_bucketWidth, 0u);
        const std::uint32_t bucketHeight = std::exchange(_bucketHeight, 0u);

        if(pool) {
            pool->returnTexture(epoch, texture, bucketWidth, bucketHeight);
        } else {
            texture->Release();
        }
    }

    TexturePool::TexturePool(TextureFactory factory) :
        _factory(std::move(factory)) {}

    TexturePool::~TexturePool() { clear(); }

    std::uint32_t TexturePool::bucketExtent(std::int32_t size) noexcept {
        if(size <= 0) {
            return 0u;
        }
        // Align to 64 pixels so small dimension jitter reuses the same bucket.
        const auto value = static_cast<std::uint64_t>(size);
        const std::uint64_t aligned =
            ((value + kBucketAlignment - 1u) / kBucketAlignment) *
            kBucketAlignment;
        constexpr auto kMaxExtent =
            static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max());
        return aligned > kMaxExtent ? std::numeric_limits<std::uint32_t>::max()
                                    : static_cast<std::uint32_t>(aligned);
    }

    PooledTexture TexturePool::acquire(std::int32_t width,
                                       std::int32_t height) {
        if(width <= 0 || height <= 0) {
            return {};
        }
        const std::uint32_t bucketWidth = bucketExtent(width);
        const std::uint32_t bucketHeight = bucketExtent(height);
        if(bucketWidth == 0u || bucketHeight == 0u) {
            return {};
        }

        for(auto &bucket : _buckets) {
            if(bucket.key.width == bucketWidth &&
               bucket.key.height == bucketHeight && !bucket.idle.empty()) {
                iTVPTexture2D *texture = bucket.idle.back();
                bucket.idle.pop_back();
                ++_reuseCount;
                ++_liveCount;
                return PooledTexture(this, _epoch, texture, width, height,
                                     bucketWidth, bucketHeight);
            }
        }

        iTVPTexture2D *texture = _factory
            ? _factory(bucketWidth, bucketHeight)
            : createDefaultTexture(bucketWidth, bucketHeight);
        if(!texture) {
            return {};
        }
        ++_allocationCount;
        ++_liveCount;
        return PooledTexture(this, _epoch, texture, width, height, bucketWidth,
                             bucketHeight);
    }

    void TexturePool::clear() {
        for(auto &bucket : _buckets) {
            for(iTVPTexture2D *texture : bucket.idle) {
                if(texture) {
                    texture->Release();
                }
            }
        }
        _buckets.clear();
        // Bump epoch so handles acquired before clear() release directly.
        ++_epoch;
    }

    void TexturePool::trimIdle(std::size_t maxIdle) {
        std::size_t total = idleCount();
        for(auto it = _buckets.begin();
            it != _buckets.end() && total > maxIdle;) {
            while(!it->idle.empty() && total > maxIdle) {
                iTVPTexture2D *texture = it->idle.back();
                it->idle.pop_back();
                if(texture) {
                    texture->Release();
                }
                --total;
            }
            if(it->idle.empty()) {
                it = _buckets.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::size_t TexturePool::idleCount() const noexcept {
        std::size_t count = 0u;
        for(const auto &bucket : _buckets) {
            count += bucket.idle.size();
        }
        return count;
    }

    void TexturePool::returnTexture(std::uint64_t epoch, iTVPTexture2D *texture,
                                    std::uint32_t bucketWidth,
                                    std::uint32_t bucketHeight) noexcept {
        if(_liveCount > 0u) {
            --_liveCount;
        }
        if(!texture) {
            return;
        }
        if(epoch != _epoch) {
            texture->Release();
            return;
        }
        try {
            Bucket &bucket = findOrCreateBucket(bucketWidth, bucketHeight);
            bucket.idle.push_back(texture);
        } catch(...) {
            // Release instead of terminating when pool growth fails in noexcept.
            texture->Release();
        }
    }

    TexturePool::Bucket &
    TexturePool::findOrCreateBucket(std::uint32_t bucketWidth,
                                    std::uint32_t bucketHeight) {
        for(auto &bucket : _buckets) {
            if(bucket.key.width == bucketWidth &&
               bucket.key.height == bucketHeight) {
                return bucket;
            }
        }
        _buckets.push_back(Bucket{ BucketKey{ bucketWidth, bucketHeight }, {} });
        return _buckets.back();
    }

} // namespace motion::render
