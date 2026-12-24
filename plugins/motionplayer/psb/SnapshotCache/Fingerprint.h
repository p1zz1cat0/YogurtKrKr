#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "psbfile/PSBHeader.h"

namespace motion::detail {

    using ImageFingerprintBytes = std::array<std::uint8_t, 32>;

    // Compute the deterministic SHA-256 fingerprint for a decrypted PSB document
    // and motion image compiler versions.
    [[nodiscard]] ImageFingerprintBytes computeMotionImageFingerprint(
        std::uint32_t formatVersion, std::uint32_t compilerSemanticVersion,
        const PSB::PSBHeader &header, std::span<const std::uint8_t> rawBytes);

    [[nodiscard]] std::string
    fingerprintToHex(const ImageFingerprintBytes &fingerprint);

} // namespace motion::detail
