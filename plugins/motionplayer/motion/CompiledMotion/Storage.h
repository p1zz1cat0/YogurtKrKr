//
// Uniform backing storage for a Motion Image: either an owned memory buffer
// or a read-only POSIX mmap mapping.
//
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace motion::detail {

    class ImageStorage final {
    public:
        ImageStorage(const ImageStorage &) = delete;
        ImageStorage &operator=(const ImageStorage &) = delete;
        ~ImageStorage();

        static std::shared_ptr<const ImageStorage>
        fromMemory(std::vector<std::uint8_t> bytes);

        static std::shared_ptr<const ImageStorage>
        fromReadOnlyFile(const std::filesystem::path &path,
                         std::string *errorOut = nullptr,
                         bool *notFoundOut = nullptr);

        [[nodiscard]] std::span<const std::uint8_t> bytes() const noexcept {
            return { _data, _size };
        }
        [[nodiscard]] bool isMapped() const noexcept { return _mapped; }

    private:
        ImageStorage(const std::uint8_t *data, std::size_t size,
                     std::vector<std::uint8_t> owned, bool mapped) noexcept;

        const std::uint8_t *_data = nullptr;
        std::size_t _size = 0;
        std::vector<std::uint8_t> _owned;
        bool _mapped = false;
    };

} // namespace motion::detail
