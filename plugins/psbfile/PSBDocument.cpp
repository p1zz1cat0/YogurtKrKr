#include "PSBDocument.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

#include "tjsArray.h"
#include "tjsDictionary.h"

namespace PSB {

    namespace {

        using Byte = std::uint8_t;

        // Position of `type` in a range of types that starts with N1.
        int widthOf(PSBObjType type, PSBObjType first) {
            return static_cast<int>(type) - static_cast<int>(first) + 1;
        }
        bool isBetween(PSBObjType type, PSBObjType first, PSBObjType last) {
            return type >= first && type <= last;
        }
        bool isArray(PSBObjType type) {
            return isBetween(type, PSBObjType::ArrayN1, PSBObjType::ArrayN8);
        }

        std::uint32_t readUnsigned(const Byte *at, int bytes) {
            return PSBTable{ at, 1, static_cast<Byte>(bytes) }[0];
        }

        template <typename T>
        T readAs(const Byte *at) {
            T value;
            std::memcpy(&value, at, sizeof(value));
            return value;
        }

        [[noreturn]] void damaged(const char *what) {
            throw std::runtime_error(std::string("damaged PSB: ") + what);
        }

    } // namespace

    PSBTable PSBTable::read(const Byte *at, const Byte *end) {
        const auto need = [&](std::size_t bytes) {
            if(at > end || static_cast<std::size_t>(end - at) < bytes) {
                damaged("a table is outside of the file");
            }
        };
        need(1);
        const int countBytes =
            widthOf(static_cast<PSBObjType>(*at++), PSBObjType::ArrayN1);
        if(countBytes < 1 || countBytes > 4) {
            damaged("a table has a bad count size");
        }
        need(countBytes + 1);
        PSBTable table;
        table.count = readUnsigned(at, countBytes);
        at += countBytes;
        const int width = *at++ - static_cast<int>(PSBObjType::NumberN8);
        // Entries without bytes give a count that the file size does not limit.
        if(width < 0 || width > 4 || (width == 0 && table.count > 0)) {
            damaged("a table has a bad entry size");
        }
        need(std::size_t{ table.count } * width);
        table.width = static_cast<Byte>(width);
        table.data = at;
        return table;
    }

    // --- Views ---------------------------------------------------------------

    std::int64_t PSBView::integer(int bytes) const {
        std::uint64_t value = 0;
        for(int i = 0; i < bytes; ++i) {
            value |= std::uint64_t{ _at[1 + i] } << i * 8;
        }
        const int unused = 64 - bytes * 8;
        return bytes == 0 ? 0
                          : static_cast<std::int64_t>(value << unused) >> unused;
    }

    std::optional<double> PSBView::number() const {
        const auto kind = type();
        if(isBetween(kind, PSBObjType::NumberN0, PSBObjType::NumberN8)) {
            return static_cast<double>(
                integer(widthOf(kind, PSBObjType::NumberN1)));
        }
        switch(kind) {
            case PSBObjType::False:
            case PSBObjType::Float0:
                return 0.0;
            case PSBObjType::True:
                return 1.0;
            case PSBObjType::Float:
                return readAs<float>(_at + 1);
            case PSBObjType::Double:
                return readAs<double>(_at + 1);
            default:
                return std::nullopt;
        }
    }

    std::optional<std::string_view> PSBView::string() const {
        const auto kind = type();
        if(!isBetween(kind, PSBObjType::StringN1, PSBObjType::StringN4)) {
            return std::nullopt;
        }
        return _document->_strings[readUnsigned(
            _at + 1, widthOf(kind, PSBObjType::StringN1))];
    }

    std::optional<PSBTable> PSBView::array() const {
        if(!isArray(type())) {
            return std::nullopt;
        }
        return PSBTable::readUnchecked(_at);
    }

    PSBView PSBView::operator[](std::string_view key) const {
        if(!isDictionary()) {
            return {};
        }
        const auto found = _document->_nameIndex.find(key);
        if(found == _document->_nameIndex.end()) {
            return {};
        }
        const auto all = members();
        const auto target = found->second;
        if(target == PSBDocument::kDuplicateName) {
            for(std::uint32_t i = 0; i < all.size(); ++i) {
                if(all.name(i) == key) {
                    return all.value(i);
                }
            }
            return {};
        }
        for(std::uint32_t i = 0; i < all.size(); ++i) {
            if(all.nameIndex(i) == target) {
                return all.value(i);
            }
        }
        return {};
    }

    PSBView::Items PSBView::items() const {
        Items result;
        if(isList()) {
            result._document = _document;
            result._offsets = PSBTable::readUnchecked(_at + 1);
        }
        return result;
    }

    PSBView::Members PSBView::members() const {
        Members result;
        if(isDictionary()) {
            const auto *at = _at + 1;
            result._document = _document;
            if(_document->_version != 1) {
                result._names = PSBTable::readUnchecked(at);
                at = result._names.end();
            }
            result._offsets = PSBTable::readUnchecked(at);
        }
        return result;
    }

    std::uint32_t PSBView::Members::nameIndex(std::uint32_t index) const {
        if(_document->_version != 1) {
            return _names[index];
        }
        const auto *at = _offsets.end() + _offsets[index];
        return readUnsigned(at + 1, value(index)._at - at - 1);
    }

    std::string_view PSBView::Members::name(std::uint32_t index) const {
        return _document->_names[nameIndex(index)];
    }

    PSBView PSBView::Members::value(std::uint32_t index) const {
        const auto *at = _offsets.end() + _offsets[index];
        if(_document->_version == 1) {
            // An index of N bytes has a number type or a key name type.
            const auto kind = static_cast<PSBObjType>(*at);
            at += 1 +
                (kind >= PSBObjType::KeyNameN1
                     ? widthOf(kind, PSBObjType::KeyNameN1)
                     : widthOf(kind, PSBObjType::NumberN1));
        }
        return { _document, at };
    }

    tTJSVariant PSBView::toTJSVal() const {
        const auto kind = type();
        if(isBetween(kind, PSBObjType::NumberN0, PSBObjType::NumberN4)) {
            return static_cast<tjs_int32>(
                integer(widthOf(kind, PSBObjType::NumberN1)));
        }
        if(isBetween(kind, PSBObjType::NumberN5, PSBObjType::NumberN8)) {
            return static_cast<tjs_int64>(
                integer(widthOf(kind, PSBObjType::NumberN1)));
        }
        if(kind == PSBObjType::False || kind == PSBObjType::True) {
            return kind == PSBObjType::True;
        }
        if(const auto value = number()) {
            return *value;
        }
        if(const auto value = string()) {
            return ttstr{ std::string(*value) };
        }
        if(isBetween(kind, PSBObjType::ResourceN1, PSBObjType::ResourceN4)) {
            return _document
                ->_chunks[readUnsigned(
                    _at + 1, widthOf(kind, PSBObjType::ResourceN1))]
                ->toTJSVal();
        }
        if(isBetween(kind, PSBObjType::ExtraChunkN1,
                     PSBObjType::ExtraChunkN4)) {
            return _document
                ->_extraChunks[readUnsigned(
                    _at + 1, widthOf(kind, PSBObjType::ExtraChunkN1))]
                ->toTJSVal();
        }
        if(isDictionary()) {
            iTJSDispatch2 *object = TJSCreateDictionaryObject();
            tTJSVariant result(object, object);
            object->Release();
            for(const auto [name, value] : members()) {
                if(value) {
                    tTJSVariant member = value.toTJSVal();
                    object->PropSet(TJS_MEMBERENSURE,
                                    ttstr{ std::string(name) }.c_str(), nullptr,
                                    &member, object);
                }
            }
            return result;
        }
        const auto numbers = array();
        if(!numbers && !isList()) {
            return {};
        }
        iTJSDispatch2 *object = TJSCreateArrayObject();
        tTJSVariant result(object, object);
        object->Release();
        const auto add = [object](tTJSVariant item) {
            static tjs_uint hint = 0;
            tTJSVariant *arguments[] = { &item };
            object->FuncCall(0, TJS_W("add"), &hint, nullptr, 1, arguments,
                             object);
        };
        for(std::uint32_t i = 0; numbers && i < numbers->count; ++i) {
            add(static_cast<tjs_int32>((*numbers)[i]));
        }
        for(const auto item : items()) {
            add(item.toTJSVal());
        }
        return result;
    }

    // --- Load ----------------------------------------------------------------

    class PSBDocument::Loader {
    public:
        Loader(PSBDocument &document, const PSBHeader &header,
               TJS::tTJSBinaryStream &stream) :
            _document(document), _header(header), _stream(stream) {}

        void load() {
            _document._header = _header;
            _document._version = _header.version;
            readBytes();
            if(_header.version == 1) {
                readPlainNames();
            } else {
                readNameTrie();
            }
            indexNames();
            readStrings();
            _chunks = { tableAt(_header.offsetChunkOffsets),
                        tableAt(_header.offsetChunkLengths),
                        _header.offsetChunkData };
            _document._chunks.resize(_chunks.lengths.count);
            if(_header.version >= 4) {
                _extraChunks = { tableAt(_header.offsetExtraChunkOffsets),
                                 tableAt(_header.offsetExtraChunkLengths),
                                 _header.offsetExtraChunkData };
                _document._extraChunks.resize(_extraChunks.lengths.count);
            }
            _document._root = at(_header.offsetEntries);
            scan(_document.root(), {}, 0);
        }

    private:
        struct Chunks {
            PSBTable offsets;
            PSBTable lengths;
            std::uint32_t data = 0;
        };
        // One step of the path from the root to a value.
        struct Step {
            const Step *parent = nullptr;
            std::string_view name;
            std::uint32_t index = 0; // For a list item, which has no name.
        };

        [[nodiscard]] const Byte *end() const {
            return _document._bytes.data() + _document._bytes.size();
        }
        [[nodiscard]] const Byte *at(std::uint32_t offset) const {
            if(offset >= _document._bytes.size()) {
                damaged("an offset is outside of the file");
            }
            return _document._bytes.data() + offset;
        }
        [[nodiscard]] PSBTable tableAt(std::uint32_t offset) const {
            return PSBTable::read(at(offset), end());
        }

        // Chunks are large and are usually last. Do not keep their bytes when
        // all other parts start before them.
        void readBytes() {
            auto size = static_cast<std::size_t>(_stream.GetSize());
            const auto parts = { _header.offsetEncrypt,
                                 _header.offsetNames,
                                 _header.offsetStrings,
                                 _header.offsetStringsData,
                                 _header.offsetChunkOffsets,
                                 _header.offsetChunkLengths,
                                 _header.offsetEntries,
                                 _header.offsetExtraChunkOffsets,
                                 _header.offsetExtraChunkLengths };
            if(std::max(parts) < _header.offsetChunkData) {
                size = std::min<std::size_t>(size, _header.offsetChunkData);
            }
            _document._bytes.resize(size);
            _stream.SetPosition(0);
            _stream.ReadBuffer(_document._bytes.data(),
                               static_cast<tjs_uint>(size));
        }

        // Empty when the string has no end.
        [[nodiscard]] std::string_view textAt(std::size_t offset) const {
            const auto &bytes = _document._bytes;
            if(offset >= bytes.size()) {
                return {};
            }
            const auto *text = bytes.data() + offset;
            const auto *zero = static_cast<const Byte *>(
                std::memchr(text, 0, bytes.size() - offset));
            return zero ? std::string_view(reinterpret_cast<const char *>(text),
                                           zero - text)
                        : std::string_view{};
        }

        void readPlainNames() {
            const auto start = _header.offsetEncrypt < _document._bytes.size()
                ? _header.offsetEncrypt
                : _header.GetHeaderLength();
            const auto offsets = tableAt(start);
            _document._names.reserve(offsets.count);
            for(std::uint32_t i = 0; i < offsets.count; ++i) {
                _document._names.push_back(
                    textAt(std::size_t{ _header.offsetNames } + offsets[i]));
            }
        }

        // The names are the leaves of a double-array trie. Read each name from
        // its leaf to the root.
        void readNameTrie() {
            const auto bases = tableAt(_header.offsetNames);
            const auto parents = PSBTable::read(bases.end(), end());
            const auto leaves = PSBTable::read(parents.end(), end());
            const auto parentOf = [&](std::uint32_t node) {
                if(node >= parents.count) {
                    damaged("a name is outside of the name table");
                }
                return parents[node];
            };
            // Bound total decoded bytes: many leaves can share one long chain.
            const std::size_t maxTotalBytes =
                std::max<std::size_t>(65536, _document._bytes.size() * 4);
            std::vector<std::pair<std::size_t, std::size_t>> spans;
            spans.reserve(leaves.count);
            std::string scratch;
            for(std::uint32_t i = 0; i < leaves.count; ++i) {
                scratch.clear();
                for(auto node = parentOf(leaves[i]); node != 0;) {
                    const auto parent = parentOf(node);
                    if(parent >= bases.count ||
                       scratch.size() > parents.count) {
                        damaged("a name is outside of the name table");
                    }
                    if(_document._nameStorage.size() + scratch.size() >=
                       maxTotalBytes) {
                        damaged("the name table is too large");
                    }
                    scratch.push_back(
                        static_cast<char>(node - bases[parent]));
                    node = parent;
                }
                std::reverse(scratch.begin(), scratch.end());
                spans.emplace_back(_document._nameStorage.size(),
                                   scratch.size());
                _document._nameStorage.append(scratch);
            }
            _document._names.reserve(spans.size());
            const char *base = _document._nameStorage.data();
            for(const auto &[start, length] : spans) {
                _document._names.emplace_back(base + start, length);
            }
        }

        void indexNames() {
            _document._nameIndex.reserve(_document._names.size());
            for(std::uint32_t i = 0; i < _document._names.size(); ++i) {
                const auto [it, inserted] =
                    _document._nameIndex.try_emplace(_document._names[i], i);
                if(!inserted) {
                    it->second = PSBDocument::kDuplicateName;
                }
            }
        }

        void readStrings() {
            const auto offsets = tableAt(_header.offsetStrings);
            _document._strings.reserve(offsets.count);
            for(std::uint32_t i = 0; i < offsets.count; ++i) {
                _document._strings.push_back(textAt(
                    std::size_t{ _header.offsetStringsData } + offsets[i]));
            }
        }

        // Child offsets are unsigned and count from the end of the parent
        // table. Thus a value cannot contain itself. But values can share a
        // child, and then a small file can expand to an exponential tree. The
        // limit also protects the code that later reads the complete tree.
        void scan(PSBView view, const Step &step, int depth) {
            constexpr int kDepthLimit = 512;
            if(depth > kDepthLimit) {
                damaged("the values are too deep");
            }
            if(++_values > std::max<std::size_t>(1 << 20,
                                                _document._bytes.size() * 8)) {
                damaged("the file has too many values");
            }
            need(view._at, 1);
            const auto kind = view.type();
            if(view.isDictionary()) {
                const Byte *cursor = view._at + 1;
                PSBTable names{};
                if(_header.version != 1) {
                    names = PSBTable::read(cursor, end());
                    cursor = names.end();
                }
                const auto offsets = PSBTable::read(cursor, end());
                if(_header.version != 1 && names.count != offsets.count) {
                    damaged("a dictionary has a different number of names");
                }
                const Byte *base = offsets.end();
                for(std::uint32_t i = 0; i < offsets.count; ++i) {
                    const Byte *entry = base + offsets[i];
                    std::uint32_t nameId = 0;
                    const Byte *child = entry;
                    if(_header.version == 1) {
                        need(entry, 1);
                        const auto type = static_cast<PSBObjType>(*entry);
                        if(!isBetween(type, PSBObjType::NumberN0,
                                      PSBObjType::NumberN4) &&
                           !isBetween(type, PSBObjType::KeyNameN1,
                                      PSBObjType::KeyNameN4)) {
                            damaged("a name has a bad type");
                        }
                        const int nameBytes = type >= PSBObjType::KeyNameN1
                            ? widthOf(type, PSBObjType::KeyNameN1)
                            : widthOf(type, PSBObjType::NumberN1);
                        need(entry + 1, nameBytes);
                        nameId = readUnsigned(entry + 1, nameBytes);
                        child = entry + 1 + nameBytes;
                    } else {
                        nameId = names[i];
                    }
                    if(nameId >= _document._names.size()) {
                        damaged("a name index is too large");
                    }
                    scan({ &_document, child },
                         { &step, _document._names[nameId] }, depth + 1);
                }
            } else if(view.isList()) {
                const auto offsets = PSBTable::read(view._at + 1, end());
                const Byte *base = offsets.end();
                for(std::uint32_t i = 0; i < offsets.count; ++i) {
                    scan({ &_document, base + offsets[i] }, { &step, {}, i },
                         depth + 1);
                }
            } else if(isArray(kind)) {
                PSBTable::read(view._at, end());
            } else if(isBetween(kind, PSBObjType::NumberN1,
                                PSBObjType::NumberN8)) {
                need(view._at + 1, widthOf(kind, PSBObjType::NumberN1));
            } else if(kind == PSBObjType::Float) {
                need(view._at + 1, sizeof(float));
            } else if(kind == PSBObjType::Double) {
                need(view._at + 1, sizeof(double));
            } else if(isBetween(kind, PSBObjType::StringN1,
                                PSBObjType::StringN4)) {
                if(index(view, PSBObjType::StringN1) >=
                   _document._strings.size()) {
                    damaged("a string index is too large");
                }
            } else if(isBetween(kind, PSBObjType::ResourceN1,
                                PSBObjType::ResourceN4)) {
                addResource(index(view, PSBObjType::ResourceN1), false, step);
            } else if(isBetween(kind, PSBObjType::ExtraChunkN1,
                                PSBObjType::ExtraChunkN4)) {
                addResource(index(view, PSBObjType::ExtraChunkN1), true, step);
            } else if(!isBetween(kind, PSBObjType::None,
                                 PSBObjType::NumberN0) &&
                      kind != PSBObjType::Float0) {
                damaged("a value has an unknown type");
            }
        }

        void need(const Byte *from, std::size_t bytes) const {
            if(from >= end() ||
               static_cast<std::size_t>(end() - from) < bytes) {
                damaged("a value is outside of the file");
            }
        }

        [[nodiscard]] std::uint32_t index(PSBView view,
                                          PSBObjType first) const {
            const int bytes = widthOf(view.type(), first);
            need(view._at + 1, bytes);
            return readUnsigned(view._at + 1, bytes);
        }

        void addResource(std::uint32_t index, bool isExtra, const Step &step) {
            const auto &chunks = isExtra ? _extraChunks : _chunks;
            auto &loaded =
                isExtra ? _document._extraChunks : _document._chunks;
            if(index >= loaded.size() || index >= chunks.offsets.count) {
                damaged("a chunk index is too large");
            }
            if(!loaded[index]) {
                const auto offset =
                    std::uint64_t{ chunks.data } + chunks.offsets[index];
                const auto length = chunks.lengths[index];
                // Check first: the length is also an allocation size.
                if(offset + length > _stream.GetSize()) {
                    damaged("a chunk is outside of the file");
                }
                auto resource = std::make_shared<PSBResource>();
                resource->isExtra = isExtra;
                resource->index = index;
                _stream.SetPosition(offset);
                resource->data = PSBBytes::readFrom(&_stream, length);
                loaded[index] = std::move(resource);
            }
            std::string path;
            appendPath(path, step);
            _document._resources.emplace_back(std::move(path), loaded[index]);
        }

        static void appendPath(std::string &path, const Step &step) {
            if(!step.parent) {
                return;
            }
            appendPath(path, *step.parent);
            if(!path.empty()) {
                path += '/';
            }
            if(step.name.data()) {
                path += step.name;
            } else {
                path += std::to_string(step.index);
            }
        }

        PSBDocument &_document;
        const PSBHeader &_header;
        TJS::tTJSBinaryStream &_stream;
        Chunks _chunks;
        Chunks _extraChunks;
        std::size_t _values = 0;
    };

    PSBDocument::PSBDocument(const PSBHeader &header,
                             TJS::tTJSBinaryStream &stream) {
        Loader(*this, header, stream).load();
    }

} // namespace PSB
