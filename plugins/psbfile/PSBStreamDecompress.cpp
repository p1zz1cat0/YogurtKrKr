#include "PSBStreamDecompress.h"

#include "UtilStreams.h"

#include <cstring>
#include <memory>

#include <zlib.h>

#include "PSBLz4Stream.h"

namespace PSB {
    namespace {

        std::unique_ptr<tTVPMemoryStream>
        decompressMdfStream(TJS::tTJSBinaryStream *orgStream, size_t readSize) {
            const tjs_uint declaredSize = orgStream->ReadI32LE();
            uLongf uncompressedSize = declaredSize;
            std::vector<tjs_uint8> compressed(readSize - 8);
            orgStream->Read(compressed.data(), readSize - 8);
            auto stream = std::make_unique<tTVPMemoryStream>();
            stream->SetSize(declaredSize);
            if(uncompress(static_cast<Bytef *>(stream->GetInternalBuffer()),
                          &uncompressedSize, compressed.data(),
                          static_cast<uLong>(readSize - 8)) != Z_OK) {
                return nullptr;
            }
            if(uncompressedSize != declaredSize) {
                stream->SetSize(static_cast<tjs_uint>(uncompressedSize));
            }
            stream->SetPosition(0);
            return stream;
        }

    } // namespace

    std::unique_ptr<tTVPMemoryStream>
    openDecompressedStream(TJS::tTJSBinaryStream *input) {
        const size_t readSize = input->GetSize();
        if(readSize < 9) {
            return nullptr;
        }

        char sign[5]{};
        input->Read(sign, 5);
        sign[4] = '\0';
        const char lzfs[] = { 0x04, 0x22, 0x4d, 0x18, 0x00 };
        if(std::memcmp(sign, lzfs, 5) == 0) {
            input->SetPosition(0);
            return decompressLz4Stream(input);
        }

        sign[3] = '\0';
        // Several Kirikiri mobile ports emit the same zlib-backed MDF
        // container with a lowercase "mdf" signature. The Windows plugin
        // accepts those scenario files as MDF too.
        if((sign[0] == 'M' || sign[0] == 'm') &&
           (sign[1] == 'D' || sign[1] == 'd') &&
           (sign[2] == 'F' || sign[2] == 'f')) {
            input->SetPosition(4);
            return decompressMdfStream(input, readSize);
        }

        auto stream = std::make_unique<tTVPMemoryStream>(
            nullptr, static_cast<tjs_uint>(readSize));
        input->SetPosition(0);
        input->ReadBuffer(stream->GetInternalBuffer(), readSize);
        stream->SetPosition(0);
        return stream;
    }

} // namespace PSB
