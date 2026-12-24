//
// Structural, integrity, and cross-table verifier for a relocatable Motion
// Image.
//
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include "Format.h"

namespace motion::detail {

    enum class ImageVerifyError : std::uint32_t {
        Ok = 0,
        TooSmall,
        TooLarge,
        UnalignedBase,
        BadMagic,
        BadVersion,
        BadByteOrder,
        BadHeaderSize,
        BadTotalSize,
        BadFlags,
        BadHeaderReserved,
        BadSectionCount,
        FingerprintMismatch,
        BadSectionDesc,
        SectionOverlap,
        BadChecksum,
        BadStringPool,
        BadStringRef,
        BadSources,
        BadSortedIndex,
        BadRange,
        BadIndex,
        BadBoolByte,
        BadRecordReserved,
        BadEnumValue,
        BadClipStructure,
        BadNodeHierarchy,
        BadDrawOrder,
        BadTimelineTrack,
        BadSubMotionTarget,
    };

    [[nodiscard]] const char *imageVerifyErrorName(ImageVerifyError err) noexcept;

    // Checks the header and the section layout, then the checksum, then the
    // records. Writes `tables` (views into `bytes`) only when the result is Ok.
    [[nodiscard]] ImageVerifyError
    verifyMotionImage(std::span<const std::uint8_t> bytes,
                      const ImageFingerprint *expectedFingerprint = nullptr,
                      std::string *errorOut = nullptr,
                      ImageTables *tables = nullptr) noexcept;

} // namespace motion::detail
