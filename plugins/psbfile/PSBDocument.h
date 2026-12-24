#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "PSBHeader.h"
#include "PSBValue.h"
#include "tjs.h"

namespace PSB {

    class PSBDocument;

    // A packed list of unsigned integers.
    struct PSBTable {
        const std::uint8_t *data = nullptr;
        std::uint32_t count = 0;
        std::uint8_t width = 0;

        // Throws std::runtime_error when the table does not fit before `end`.
        static PSBTable read(const std::uint8_t *at, const std::uint8_t *end);
        // Use only on tables that PSBDocument checked at load.
        static PSBTable readUnchecked(const std::uint8_t *at) noexcept {
            const int countBytes =
                static_cast<int>(*at++) -
                static_cast<int>(PSBObjType::ArrayN1) + 1;
            std::uint32_t count = 0;
            for(int i = 0; i < countBytes; ++i) {
                count |= std::uint32_t{ at[i] } << i * 8;
            }
            at += countBytes;
            const auto width = static_cast<std::uint8_t>(
                *at++ - static_cast<int>(PSBObjType::NumberN8));
            return { at, count, width };
        }

        [[nodiscard]] std::uint32_t operator[](std::uint32_t index) const {
            std::uint32_t value = 0;
            const auto *entry = data + std::size_t{ index } * width;
            for(int i = 0; i < width; ++i) {
                value |= std::uint32_t{ entry[i] } << i * 8;
            }
            return value;
        }
        [[nodiscard]] const std::uint8_t *end() const {
            return data + std::size_t{ count } * width;
        }
    };

    // One value inside a PSBDocument. It is a position, not a copy: it is
    // valid only while the document exists. An empty view is an absent value.
    class PSBView {
    public:
        class Items;
        class Members;

        PSBView() = default;

        [[nodiscard]] PSBObjType type() const {
            return _at ? static_cast<PSBObjType>(*_at) : PSBObjType::None;
        }
        explicit operator bool() const { return type() != PSBObjType::None; }
        [[nodiscard]] bool isDictionary() const {
            return type() == PSBObjType::Objects;
        }
        [[nodiscard]] bool isList() const { return type() == PSBObjType::List; }

        // The value of a number or a boolean.
        [[nodiscard]] std::optional<double> number() const;
        [[nodiscard]] std::optional<std::string_view> string() const;
        // The numbers of a packed array. A list is not an array.
        [[nodiscard]] std::optional<PSBTable> array() const;
        // An absent key and a value that is not a dictionary give an empty
        // view.
        [[nodiscard]] PSBView operator[](std::string_view key) const;
        // Empty when this is not a list or not a dictionary.
        [[nodiscard]] Items items() const;
        [[nodiscard]] Members members() const;

        [[nodiscard]] tTJSVariant toTJSVal() const;

    private:
        friend class PSBDocument;
        PSBView(const PSBDocument *document, const std::uint8_t *at) :
            _document(document), _at(at) {}

        [[nodiscard]] std::int64_t integer(int bytes) const;

        const PSBDocument *_document = nullptr;
        const std::uint8_t *_at = nullptr;
    };

    class PSBView::Items {
    public:
        struct Iterator {
            const Items *items;
            std::uint32_t index;
            PSBView operator*() const { return (*items)[index]; }
            Iterator &operator++() {
                ++index;
                return *this;
            }
            bool operator==(const Iterator &) const = default;
        };
        [[nodiscard]] std::uint32_t size() const { return _offsets.count; }
        [[nodiscard]] PSBView operator[](std::uint32_t index) const {
            return { _document, _offsets.end() + _offsets[index] };
        }
        [[nodiscard]] Iterator begin() const { return { this, 0 }; }
        [[nodiscard]] Iterator end() const { return { this, size() }; }

    private:
        friend class PSBView;
        const PSBDocument *_document = nullptr;
        PSBTable _offsets;
    };

    class PSBView::Members {
    public:
        struct Iterator {
            const Members *members;
            std::uint32_t index;
            std::pair<std::string_view, PSBView> operator*() const {
                return { members->name(index), members->value(index) };
            }
            Iterator &operator++() {
                ++index;
                return *this;
            }
            bool operator==(const Iterator &) const = default;
        };
        [[nodiscard]] std::uint32_t size() const { return _offsets.count; }
        [[nodiscard]] std::string_view name(std::uint32_t index) const;
        [[nodiscard]] PSBView value(std::uint32_t index) const;
        [[nodiscard]] Iterator begin() const { return { this, 0 }; }
        [[nodiscard]] Iterator end() const { return { this, size() }; }

    private:
        friend class PSBDocument;
        friend class PSBView;
        // PSB v1 has no name table: a name number is in front of each value.
        [[nodiscard]] std::uint32_t nameIndex(std::uint32_t index) const;

        const PSBDocument *_document = nullptr;
        PSBTable _names;
        PSBTable _offsets;
    };

    // A parsed file without a value tree. The constructor checks every value
    // and loads the referenced chunks. Thus views do no bounds checks, and a
    // damaged file fails at load, not during playback.
    class PSBDocument {
    public:
        using Resource = std::shared_ptr<const PSBResource>;

        // The stream must be decrypted. The document does not keep it.
        // Throws std::runtime_error for a damaged file.
        PSBDocument(const PSBHeader &header, TJS::tTJSBinaryStream &stream);
        // Views point to the document.
        PSBDocument(const PSBDocument &) = delete;
        PSBDocument &operator=(const PSBDocument &) = delete;

        [[nodiscard]] const PSBHeader &header() const noexcept {
            return _header;
        }
        [[nodiscard]] std::span<const std::uint8_t> rawBytes() const noexcept {
            return _bytes;
        }
        [[nodiscard]] PSBView root() const { return { this, _root }; }
        // Each use of a chunk, with its slash-separated path, in file order.
        [[nodiscard]] const std::vector<std::pair<std::string, Resource>> &
        resources() const {
            return _resources;
        }

    private:
        friend class PSBView;
        friend class PSBView::Members;
        class Loader;

        static constexpr std::uint32_t kDuplicateName = ~std::uint32_t{ 0 };

        PSBHeader _header{};
        // The file up to the chunk data.
        std::vector<std::uint8_t> _bytes;
        const std::uint8_t *_root = nullptr;
        std::uint16_t _version = 0;
        // Backing storage for decoded v2+ trie names; v1 names point into _bytes.
        std::string _nameStorage;
        std::vector<std::string_view> _names;
        // Maps each name to its index, or kDuplicateName when names repeat.
        std::unordered_map<std::string_view, std::uint32_t> _nameIndex;
        std::vector<std::string_view> _strings;
        // By chunk index. Null when no value refers to the chunk.
        std::vector<Resource> _chunks;
        std::vector<Resource> _extraChunks;
        std::vector<std::pair<std::string, Resource>> _resources;
    };

} // namespace PSB
