//
// Umbrella header for motionplayer/emoteplayer runtime state and helpers.
//
#pragma once

#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "../emote/LogoChainTrace.h"
#include "MotionTypes.h"
#include "../player/PlayerRuntime.h"
#include "../psb/PsbSnapshotScanner.h"
#include "../psb/SnapshotCache.h"
#include "tjs.h"

namespace motion::detail {

    std::string narrow(const ttstr &value);
    ttstr widen(const std::string &value);
    ttstr widen(std::string_view value);

    std::vector<ttstr> buildMotionLookupCandidates(const ttstr &name);
    bool resolveExistingPath(const std::vector<ttstr> &candidates,
                             ttstr &resolved);
    void appendEmbeddedSourceCandidates(const MotionSnapshot &snapshot,
                                        const std::string &source,
                                        std::vector<ttstr> &candidates);

    tTJSVariant makeArray(const std::vector<tTJSVariant> &items);
    tTJSVariant makeDictionary(
        const std::vector<std::pair<std::string, tTJSVariant>> &entries);
    std::vector<tTJSVariant>
    stringsToVariants(const std::vector<std::string> &values);
    std::vector<tTJSVariant>
    stringsToVariants(const CompiledMotion &motion,
                      std::span<const StringRef> refs);

    void
    primeTimelineStates(std::unordered_map<std::string, TimelineState> &states,
                        const MotionSnapshot &snapshot);

} // namespace motion::detail
