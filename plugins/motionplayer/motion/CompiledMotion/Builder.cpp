#include "Builder.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace motion::detail {

    namespace {

        template <class T>
        void appendSection(std::vector<std::uint8_t> &out, SectionDesc &desc,
                           const std::vector<T> &items) {
            out.resize(alignUp8(out.size()), 0);
            const std::uint64_t byteSize =
                static_cast<std::uint64_t>(items.size()) * sizeof(T);
            if(items.size() > kMaxElements<T>) {
                throw std::length_error("Motion Image section exceeds limit");
            }
            if(out.size() + byteSize > kMaxImageBytes) {
                throw std::length_error("Motion Image exceeds maximum size");
            }
            desc.offset = static_cast<std::uint32_t>(out.size());
            desc.count = static_cast<std::uint32_t>(items.size());
            desc.byteSize = static_cast<std::uint32_t>(byteSize);
            if(byteSize > 0) {
                out.resize(out.size() + byteSize);
                std::memcpy(out.data() + desc.offset, items.data(), byteSize);
            }
        }

    } // namespace

    ImageBuilder::ImageBuilder() {
        // Offset 0 holds the canonical empty string "".
        stringPool.push_back(0);
        sources.push_back(StringRef{ 0, 0 });
    }

    void ImageBuilder::setHeader(std::int32_t rootType,
                                 ScreenSizeRecord screenSize,
                                 std::int32_t skippedItems, std::uint32_t flags,
                                 const ImageFingerprint &fingerprint) {
        _rootType = rootType;
        _screenSize = screenSize;
        _skippedItems = skippedItems;
        _flags = flags;
        _fingerprint = fingerprint;
    }

    StringRef ImageBuilder::internString(std::string_view text) {
        if(text.empty()) {
            return StringRef{ 0, 0 };
        }
        if(const auto it = _stringMap.find(text); it != _stringMap.end()) {
            return it->second;
        }
        const std::uint64_t nextSize =
            static_cast<std::uint64_t>(stringPool.size()) + text.size() + 1u;
        if(nextSize > kMaxStringPoolBytes) {
            throw std::length_error("Motion Image string pool exceeds limit");
        }
        const StringRef ref{
            static_cast<std::uint32_t>(stringPool.size()),
            static_cast<std::uint32_t>(text.size()),
        };
        stringPool.insert(stringPool.end(), text.begin(), text.end());
        stringPool.push_back(0);
        _stringMap.emplace(std::string(text), ref);
        return ref;
    }

    std::string_view ImageBuilder::string(StringRef ref) const noexcept {
        return stringAt(stringPool, ref);
    }

    void ImageBuilder::appendUniqueLabel(std::vector<StringRef> &target,
                                         StringRef ref) {
        const auto needle = string(ref);
        for(const auto existing : target) {
            if(string(existing) == needle) {
                return;
            }
        }
        target.push_back(ref);
    }

    void ImageBuilder::appendUniqueMainTimelineLabel(StringRef ref) {
        appendUniqueLabel(mainTimelineLabels, ref);
    }

    void ImageBuilder::appendUniqueDiffTimelineLabel(StringRef ref) {
        appendUniqueLabel(diffTimelineLabels, ref);
    }

    void ImageBuilder::sortAndDedupeIndex(
        std::vector<LabelIndexEntry> &entries) {
        if(entries.size() <= 1) {
            return;
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [this](const LabelIndexEntry &lhs,
                                const LabelIndexEntry &rhs) {
                             return string(lhs.label) < string(rhs.label);
                         });
        // Keep the last entry on duplicate labels (matches std::map overwrite).
        std::size_t write = 0;
        for(std::size_t read = 0; read < entries.size(); ++read) {
            if(write > 0 &&
               string(entries[write - 1].label) == string(entries[read].label)) {
                entries[write - 1] = entries[read];
            } else {
                entries[write++] = entries[read];
            }
        }
        entries.resize(write);
    }

    std::vector<std::uint8_t> ImageBuilder::finish() const {
        std::vector<std::uint8_t> out;
        out.resize(sizeof(ImageHeader), 0);

        ImageHeader header;
        std::memcpy(header.magic, kImageMagic.data(), kImageMagic.size());
        header.formatVersion = kImageFormatVersion;
        header.byteOrderTag = kImageByteOrderTag;
        header.headerSize = sizeof(ImageHeader);
        header.flags = _flags;
        header.rootType = _rootType;
        header.skippedItems = _skippedItems;
        header.sectionCount = kSectionCount;
        header.screenSize = _screenSize;
        std::memcpy(header.sourceFingerprint, _fingerprint.data(),
                    _fingerprint.size());
        header.reserved0 = 0;
        header.reserved1 = 0;

        ImageSections::forEach(*this, [&](SectionId id, const auto &items) {
            appendSection(out, header.sections[static_cast<std::size_t>(id)],
                          items);
        });

        header.totalSize = out.size();
        header.payloadCrc32 = computePayloadCrc32c(
            std::span<const std::uint8_t>(out).subspan(header.headerSize));
        std::memcpy(out.data(), &header, sizeof(header));
        return out;
    }

} // namespace motion::detail
