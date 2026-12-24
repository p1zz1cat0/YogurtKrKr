#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace motion::detail {

    struct DiskStoreResult {
        bool ok = false;
        std::filesystem::path path;
        std::string error;
    };

    // Resolve the cache root directory from YOGHOURT_MOTION_IMAGE_CACHE_DIR or
    // platform defaults. Returns nullopt when disk caching is disabled.
    [[nodiscard]] std::optional<std::filesystem::path>
    resolveMotionImageCacheDir();

    // Return <cacheDir>/v<formatVersion>/<hex[0..1]>/<hex>.yoms (Yoghourt
    // Metasave), or nullopt when disk caching is disabled or hexKey is not a
    // 64-char lowercase hex key.
    [[nodiscard]] std::optional<std::filesystem::path>
    resolveMotionImageCachePath(std::uint32_t formatVersion,
                                std::string_view hexKey);

    // Write bytes to a unique temporary file in the target directory and rename
    // atomically so concurrent readers never observe partial data or broken
    // live mmap inodes.
    [[nodiscard]] DiskStoreResult
    storeMotionImageAtomic(std::uint32_t formatVersion,
                           std::string_view hexKey,
                           std::span<const std::uint8_t> bytes);

} // namespace motion::detail
