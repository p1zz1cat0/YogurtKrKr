#include "PSBLz4Stream.h"

#include "ThreadIntf.h"
#include "UtilStreams.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

#include <lz4.h>

namespace PSB {
    namespace {

        constexpr size_t kHistorySize = 64 * 1024;

        struct Lz4Block {
            const char *Data;
            int Size;
            bool Stored;
        };

        struct Lz4Frame {
            size_t BlockSize = 0;
            bool IndependentBlocks = false;
            std::vector<Lz4Block> Blocks;
        };

        [[noreturn]] void throwInvalid() {
            throw std::runtime_error("Invalid LZ4 compressed stream.");
        }

        // The checksums are not verified.
        Lz4Frame parseFrame(const char *data, size_t size) {
            size_t position = 4; // The caller matched the magic number.
            const auto take = [&](size_t count) {
                if(count > size - position) {
                    throw std::runtime_error("EndOfStreamException");
                }
                const char *taken = data + position;
                position += count;
                return taken;
            };

            const auto flags = static_cast<tjs_uint8>(*take(1));
            const int blockSizeCode = (*take(1) >> 4) & 7;
            if(flags >> 6 != 1 || blockSizeCode < 4) {
                throwInvalid();
            }
            const bool hasBlockChecksum = flags & 0x10;
            const bool hasContentLength = flags & 8;
            const bool hasDictionaryId = flags & 1;
            take((hasContentLength ? 8 : 0) + (hasDictionaryId ? 4 : 0) + 1);

            Lz4Frame frame;
            frame.BlockSize = size_t{1} << (8 + 2 * blockSizeCode);
            frame.IndependentBlocks = flags & 0x20;
            for(;;) {
                tjs_uint32 header;
                std::memcpy(&header, take(4), 4);
                if(header == 0) {
                    return frame;
                }
                const size_t blockSize = header & 0x7FFFFFFF;
                if(blockSize > frame.BlockSize) {
                    throwInvalid();
                }
                frame.Blocks.push_back({ take(blockSize),
                                         static_cast<int>(blockSize),
                                         (header >> 31) != 0 });
                take(hasBlockChecksum ? 4 : 0);
            }
        }

        // The history is the output immediately before `output`.
        // Returns a negative value for a corrupt block.
        int decodeBlock(const Lz4Block &block, char *output, size_t capacity,
                        size_t history) {
            if(block.Stored) {
                std::memcpy(output, block.Data, block.Size);
                return block.Size;
            }
            return LZ4_decompress_safe_usingDict(
                block.Data, output, block.Size, static_cast<int>(capacity),
                output - history, static_cast<int>(history));
        }

        size_t decodeLinked(const Lz4Frame &frame, char *output) {
            size_t total = 0;
            for(const auto &block : frame.Blocks) {
                const int size =
                    decodeBlock(block, output + total, frame.BlockSize,
                                std::min(total, kHistorySize));
                if(size < 0) {
                    throwInvalid();
                }
                total += size;
            }
            return total;
        }

        size_t decodeIndependent(const Lz4Frame &frame, char *output) {
            const size_t count = frame.Blocks.size();
            std::vector<int> sizes(count);
            // Workers use only plain memory. TJS objects are not thread-safe.
            TVPExecThreadTask(static_cast<int>(count), [&](int i) {
                sizes[i] = decodeBlock(frame.Blocks[i],
                                       output + i * frame.BlockSize,
                                       frame.BlockSize, 0);
            });

            size_t total = 0;
            for(size_t i = 0; i < count; ++i) {
                if(sizes[i] < 0) {
                    throwInvalid();
                }
                // A flushed frame can have a short block before the last one.
                if(total != i * frame.BlockSize) {
                    std::memmove(output + total, output + i * frame.BlockSize,
                                 sizes[i]);
                }
                total += sizes[i];
            }
            return total;
        }

    } // namespace

    std::unique_ptr<tTVPMemoryStream>
    decompressLz4Stream(TJS::tTJSBinaryStream *input) {
        const auto inputSize = static_cast<tjs_uint>(input->GetSize());
        const auto data = std::make_unique_for_overwrite<char[]>(inputSize);
        input->SetPosition(0);
        input->ReadBuffer(data.get(), inputSize);

        const Lz4Frame frame = parseFrame(data.get(), inputSize);
        const size_t capacity = frame.Blocks.size() * frame.BlockSize;
        if(capacity > std::numeric_limits<tjs_uint>::max()) {
            throwInvalid();
        }
        auto stream = std::make_unique<tTVPMemoryStream>(
            nullptr, static_cast<tjs_uint>(capacity));
        auto *output = static_cast<char *>(stream->GetInternalBuffer());
        const size_t total = frame.IndependentBlocks
            ? decodeIndependent(frame, output)
            : decodeLinked(frame, output);
        stream->SetSize(static_cast<tjs_uint>(total));
        return stream;
    }

} // namespace PSB
