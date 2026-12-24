#include "Fingerprint.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string_view>

#if defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#endif

namespace motion::detail {

    namespace {

        constexpr std::string_view kFingerprintDomain =
            "YOGHOURT-MOTION-IMAGE-FP-V1";

        constexpr void appendLe16(std::uint8_t *&out,
                                  std::uint16_t value) noexcept {
            out[0] = static_cast<std::uint8_t>(value & 0xFFu);
            out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
            out += 2;
        }

        constexpr void appendLe32(std::uint8_t *&out,
                                  std::uint32_t value) noexcept {
            out[0] = static_cast<std::uint8_t>(value & 0xFFu);
            out[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
            out[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
            out[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
            out += 4;
        }

        constexpr void appendLe64(std::uint8_t *&out,
                                  std::uint64_t value) noexcept {
            for(int i = 0; i < 8; ++i) {
                out[i] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFu);
            }
            out += 8;
        }

        // Fixed-width little-endian encoding of all decrypted PSBHeader fields.
        // Unused fields for older versions are normalized to zero so uninitialized
        // caller bytes do not change the fingerprint.
        std::array<std::uint8_t, 56> encodeHeader(const PSB::PSBHeader &header) {
            std::array<std::uint8_t, 56> buf{};
            auto *out = buf.data();
            std::memcpy(out, header.signature, sizeof(header.signature));
            out += sizeof(header.signature);
            appendLe16(out, header.version);
            appendLe16(out, header.encrypt);
            appendLe32(out, header.offsetEncrypt);
            appendLe32(out, header.offsetNames);
            appendLe32(out, header.offsetStrings);
            appendLe32(out, header.offsetStringsData);
            appendLe32(out, header.offsetChunkOffsets);
            appendLe32(out, header.offsetChunkLengths);
            appendLe32(out, header.offsetChunkData);
            appendLe32(out, header.offsetEntries);
            appendLe32(out, header.version >= 3 ? header.checksum : 0u);
            appendLe32(
                out, header.version >= 4 ? header.offsetExtraChunkOffsets : 0u);
            appendLe32(
                out, header.version >= 4 ? header.offsetExtraChunkLengths : 0u);
            appendLe32(
                out, header.version >= 4 ? header.offsetExtraChunkData : 0u);
            return buf;
        }

#if defined(__APPLE__)

        class Sha256Hasher {
        public:
            Sha256Hasher() noexcept { CC_SHA256_Init(&_ctx); }

            void update(const std::uint8_t *data, std::size_t size) noexcept {
                constexpr std::size_t kMaxChunk =
                    std::numeric_limits<CC_LONG>::max();
                while(size > 0) {
                    const auto chunk = std::min(size, kMaxChunk);
                    CC_SHA256_Update(&_ctx, data, static_cast<CC_LONG>(chunk));
                    data += chunk;
                    size -= chunk;
                }
            }

            void update(std::span<const std::uint8_t> bytes) noexcept {
                if(!bytes.empty()) {
                    update(bytes.data(), bytes.size());
                }
            }

            [[nodiscard]] ImageFingerprintBytes finalize() noexcept {
                ImageFingerprintBytes digest{};
                CC_SHA256_Final(digest.data(), &_ctx);
                return digest;
            }

        private:
            CC_SHA256_CTX _ctx{};
        };

#else

        // Self-contained FIPS 180-4 SHA-256 for non-Apple platforms.
        class Sha256Hasher {
        public:
            Sha256Hasher() noexcept = default;

            void update(const std::uint8_t *data, std::size_t size) noexcept {
                if(size == 0) {
                    return;
                }
                _totalBits += static_cast<std::uint64_t>(size) * 8u;
                while(size > 0) {
                    const std::size_t space = _buffer.size() - _bufferUsed;
                    const std::size_t take = std::min(size, space);
                    std::memcpy(_buffer.data() + _bufferUsed, data, take);
                    _bufferUsed += take;
                    data += take;
                    size -= take;
                    if(_bufferUsed == _buffer.size()) {
                        compress(_buffer.data());
                        _bufferUsed = 0;
                    }
                }
            }

            void update(std::span<const std::uint8_t> bytes) noexcept {
                if(!bytes.empty()) {
                    update(bytes.data(), bytes.size());
                }
            }

            [[nodiscard]] ImageFingerprintBytes finalize() noexcept {
                _buffer[_bufferUsed++] = 0x80u;
                if(_bufferUsed > 56u) {
                    std::memset(_buffer.data() + _bufferUsed, 0,
                                _buffer.size() - _bufferUsed);
                    compress(_buffer.data());
                    _bufferUsed = 0;
                }
                std::memset(_buffer.data() + _bufferUsed, 0, 56u - _bufferUsed);
                for(int i = 0; i < 8; ++i) {
                    _buffer[56 + i] = static_cast<std::uint8_t>(
                        (_totalBits >> (56 - i * 8)) & 0xFFu);
                }
                compress(_buffer.data());

                ImageFingerprintBytes digest{};
                for(std::size_t i = 0; i < _state.size(); ++i) {
                    digest[i * 4 + 0] =
                        static_cast<std::uint8_t>((_state[i] >> 24) & 0xFFu);
                    digest[i * 4 + 1] =
                        static_cast<std::uint8_t>((_state[i] >> 16) & 0xFFu);
                    digest[i * 4 + 2] =
                        static_cast<std::uint8_t>((_state[i] >> 8) & 0xFFu);
                    digest[i * 4 + 3] =
                        static_cast<std::uint8_t>(_state[i] & 0xFFu);
                }
                return digest;
            }

        private:
            static constexpr std::uint32_t rotr(std::uint32_t x,
                                                unsigned int n) noexcept {
                return (x >> n) | (x << (32u - n));
            }

            void compress(const std::uint8_t block[64]) noexcept {
                static constexpr std::array<std::uint32_t, 64> kRoundConstants = {
                    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
                    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
                    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
                    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
                    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
                    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
                    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
                    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
                    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
                    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
                    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
                    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
                    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
                    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
                    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
                    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
                };

                std::uint32_t w[64];
                for(std::size_t i = 0; i < 16; ++i) {
                    w[i] = (std::uint32_t{ block[i * 4 + 0] } << 24) |
                        (std::uint32_t{ block[i * 4 + 1] } << 16) |
                        (std::uint32_t{ block[i * 4 + 2] } << 8) |
                        std::uint32_t{ block[i * 4 + 3] };
                }
                for(std::size_t i = 16; i < 64; ++i) {
                    const std::uint32_t s0 =
                        rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^
                        (w[i - 15] >> 3);
                    const std::uint32_t s1 =
                        rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^
                        (w[i - 2] >> 10);
                    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
                }

                std::uint32_t a = _state[0];
                std::uint32_t b = _state[1];
                std::uint32_t c = _state[2];
                std::uint32_t d = _state[3];
                std::uint32_t e = _state[4];
                std::uint32_t f = _state[5];
                std::uint32_t g = _state[6];
                std::uint32_t h = _state[7];

                for(std::size_t i = 0; i < 64; ++i) {
                    const std::uint32_t s1 =
                        rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                    const std::uint32_t ch = (e & f) ^ ((~e) & g);
                    const std::uint32_t temp1 =
                        h + s1 + ch + kRoundConstants[i] + w[i];
                    const std::uint32_t s0 =
                        rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
                    const std::uint32_t temp2 = s0 + maj;

                    h = g;
                    g = f;
                    f = e;
                    e = d + temp1;
                    d = c;
                    c = b;
                    b = a;
                    a = temp1 + temp2;
                }

                _state[0] += a;
                _state[1] += b;
                _state[2] += c;
                _state[3] += d;
                _state[4] += e;
                _state[5] += f;
                _state[6] += g;
                _state[7] += h;
            }

            std::array<std::uint32_t, 8> _state = {
                0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
            };
            std::array<std::uint8_t, 64> _buffer{};
            std::size_t _bufferUsed = 0;
            std::uint64_t _totalBits = 0;
        };

#endif

    } // namespace

    ImageFingerprintBytes computeMotionImageFingerprint(
        std::uint32_t formatVersion, std::uint32_t compilerSemanticVersion,
        const PSB::PSBHeader &header, std::span<const std::uint8_t> rawBytes) {
        Sha256Hasher hasher;

        hasher.update(reinterpret_cast<const std::uint8_t *>(
                          kFingerprintDomain.data()),
                      kFingerprintDomain.size());

        std::array<std::uint8_t, 8> versions{};
        auto *versionOut = versions.data();
        appendLe32(versionOut, formatVersion);
        appendLe32(versionOut, compilerSemanticVersion);
        hasher.update(versions);

        const auto encodedHeader = encodeHeader(header);
        hasher.update(encodedHeader);

        std::array<std::uint8_t, 8> lengthBytes{};
        auto *lengthOut = lengthBytes.data();
        appendLe64(lengthOut, static_cast<std::uint64_t>(rawBytes.size()));
        hasher.update(lengthBytes);

        hasher.update(rawBytes);
        return hasher.finalize();
    }

    std::string fingerprintToHex(const ImageFingerprintBytes &fingerprint) {
        static constexpr char kHexDigits[] = "0123456789abcdef";
        std::string hex;
        hex.resize(fingerprint.size() * 2u);
        for(std::size_t i = 0; i < fingerprint.size(); ++i) {
            hex[i * 2u + 0u] = kHexDigits[(fingerprint[i] >> 4) & 0x0Fu];
            hex[i * 2u + 1u] = kHexDigits[fingerprint[i] & 0x0Fu];
        }
        return hex;
    }

} // namespace motion::detail
