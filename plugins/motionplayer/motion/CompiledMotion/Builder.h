//
// Deterministic builder for a relocatable read-only Motion Image.
//
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "Format.h"

namespace motion::detail {

    class ImageBuilder final : public ImageSections<SectionVector> {
    public:
        ImageBuilder();

        void setHeader(std::int32_t rootType, ScreenSizeRecord screenSize,
                       std::int32_t skippedItems, std::uint32_t flags,
                       const ImageFingerprint &fingerprint);

        [[nodiscard]] StringRef internString(std::string_view text);
        [[nodiscard]] std::string_view string(StringRef ref) const noexcept;

        void appendUniqueMainTimelineLabel(StringRef ref);
        void appendUniqueDiffTimelineLabel(StringRef ref);

        // Sort [first, end) by unsigned UTF-8 byte order; keep the last entry
        // on duplicate keys and return the compacted Range32.
        void sortAndDedupeIndex(std::vector<LabelIndexEntry> &entries);

        // Serializes all sections with 8-byte alignment, zero padding, and
        // CRC-32C payload checksum.
        [[nodiscard]] std::vector<std::uint8_t> finish() const;

    private:
        struct StringHash {
            using is_transparent = void;
            std::size_t operator()(std::string_view sv) const noexcept {
                return std::hash<std::string_view>{}(sv);
            }
            std::size_t operator()(const std::string &s) const noexcept {
                return std::hash<std::string_view>{}(s);
            }
        };

        void appendUniqueLabel(std::vector<StringRef> &target, StringRef ref);

        std::int32_t _rootType = -1;
        ScreenSizeRecord _screenSize;
        std::int32_t _skippedItems = 0;
        std::uint32_t _flags = 0;
        ImageFingerprint _fingerprint{};
        std::unordered_map<std::string, StringRef, StringHash, std::equal_to<>>
            _stringMap;
    };

} // namespace motion::detail
