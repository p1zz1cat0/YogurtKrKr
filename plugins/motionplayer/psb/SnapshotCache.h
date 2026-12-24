//
// Process-level PSB snapshot registry, ownership ref-counts, and LRU cache.
//
#pragma once

#include <cstdint>
#include <memory>

#include "../motion/MotionTypes.h"
#include "tjs.h"

namespace motion::detail {

    struct MotionImageCacheStats {
        std::uint64_t inProcessHits = 0;
        std::uint64_t diskHits = 0;
        std::uint64_t diskMisses = 0;
        std::uint64_t diskCorruptRejects = 0;
        std::uint64_t diskWriteSuccess = 0;
        std::uint64_t diskWriteFailures = 0;
        std::uint64_t memoryOnlyCount = 0;
        std::uint64_t compileCalls = 0;
        std::uint64_t mmapValidations = 0;
        std::uint64_t mmapValidationFailures = 0;
    };

    MotionImageCacheStats motionImageCacheStats();
    void resetMotionImageCacheStats();

    // MultiCache composite: merge attached PSB resources into primary snapshot
    // (参考 sdl3 emotefile::_attach resource lookup).
    void mergeAttachedSnapshotResources(MotionSnapshot &primary,
                                        const MotionSnapshot &attached);

    // A valid PSB that is not a motion file gives null. When `otherDocument` is
    // not null, it receives the document of such a file.
    std::shared_ptr<MotionSnapshot> loadMotionSnapshot(
        const ttstr &path, tjs_int decryptSeed,
        std::shared_ptr<const PSB::PSBDocument> *otherDocument = nullptr);
    tTJSVariant loadPSBVariant(const ttstr &path, tjs_int decryptSeed);

    void
    registerModuleSnapshot(const tTJSVariant &module,
                           const std::shared_ptr<MotionSnapshot> &snapshot);
    void retainModuleSnapshot(const tTJSVariant &module);
    void releaseModuleSnapshot(const tTJSVariant &module);
    std::shared_ptr<MotionSnapshot>
    lookupModuleSnapshot(const tTJSVariant &module);
    void unregisterModuleSnapshot(const tTJSVariant &module);
    void clearModuleSnapshots();

} // namespace motion::detail
