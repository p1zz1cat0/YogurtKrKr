//
// Core runtime lifecycle, TJS2 conversion, path lookup, and timeline stepping.
//

#include "RuntimeSupport.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>

#include "../psb/PsbValueHelpers.h"
#include "StorageIntf.h"
#include "tjsArray.h"
#include "tjsDictionary.h"

namespace motion::detail {

    void ensureRootNode(PlayerRuntime &runtime) {
        if(!runtime.nodes.empty()) {
            runtime.nodes.front().index = 0;
            runtime.nodes.front().parentIndex = -1;
            return;
        }
        MotionNode root;
        root.index = 0;
        root.parentIndex = -1;
        runtime.nodes.emplace_back(std::move(root));
    }

    void resetNodeTreeKeepRoot(PlayerRuntime &runtime) {
        ensureRootNode(runtime);
        auto &root = runtime.nodes.front();
        root.index = 0;
        root.parentIndex = -1;
        if(runtime.nodes.size() > 1) {
            runtime.nodes.erase(std::next(runtime.nodes.begin()),
                                runtime.nodes.end());
        }
        runtime.nodeClip = &kNoClipRecord;
    }

    std::shared_ptr<PlayerRuntime> makePlayerRuntime() {
        auto runtime = std::make_shared<PlayerRuntime>();
        // Assign a per-instance serial for diagnostic log attribution.
        static std::atomic<std::uint64_t> playerSerial{ 1 };
        runtime->diagPlayerId = playerSerial.fetch_add(1);
        ensureRootNode(*runtime);
        return runtime;
    }

    std::string narrow(const ttstr &value) { return value.AsStdString(); }

    ttstr widen(const std::string &value) { return ttstr{ value }; }

    ttstr widen(std::string_view value) {
        return ttstr{ std::string(value) };
    }

    std::vector<ttstr> buildMotionLookupCandidates(const ttstr &name) {
        std::vector<ttstr> candidates;
        if(name.IsEmpty()) {
            return candidates;
        }

        const auto raw = narrow(name);
        const bool hasPathSeparator = raw.find('/') != std::string::npos ||
            raw.find('\\') != std::string::npos;
        const bool hasKnownExtension = hasExtension(raw);
        if(hasPathSeparator || hasKnownExtension) {
            candidates.push_back(name);
        } else {
            candidates.emplace_back(ttstr{ raw + ".mtn" });
            candidates.emplace_back(ttstr{ raw + ".psb" });
            candidates.emplace_back(ttstr{ "motion/" + raw + ".mtn" });
            candidates.emplace_back(ttstr{ "motion/" + raw + ".psb" });
        }

        return candidates;
    }

    bool resolveExistingPath(const std::vector<ttstr> &candidates,
                             ttstr &resolved) {
        for(const auto &candidate : candidates) {
            if(const auto placed = TVPGetPlacedPath(candidate);
               !placed.IsEmpty()) {
                resolved = placed;
                return true;
            }
        }
        return false;
    }

    void appendEmbeddedSourceCandidates(const MotionSnapshot &snapshot,
                                        const std::string &source,
                                        std::vector<ttstr> &candidates) {
        if(source.empty()) {
            return;
        }

        for(const auto &alias : snapshot.resourceAliases) {
            candidates.emplace_back(ttstr{ TJS_W("psb://") } + widen(alias) +
                                    TJS_W("/") + widen(source));
        }
    }

    tTJSVariant makeArray(const std::vector<tTJSVariant> &items) {
        iTJSDispatch2 *array = TJSCreateArrayObject();
        static tjs_uint addHint = 0;
        for(const auto &item : items) {
            tTJSVariant value = item;
            tTJSVariant *args[] = { &value };
            array->FuncCall(0, TJS_W("add"), &addHint, nullptr, 1, args, array);
        }
        tTJSVariant result(array, array);
        array->Release();
        return result;
    }

    tTJSVariant makeDictionary(
        const std::vector<std::pair<std::string, tTJSVariant>> &entries) {
        iTJSDispatch2 *dic = TJSCreateDictionaryObject();
        for(const auto &[key, value] : entries) {
            tTJSVariant tmp = value;
            dic->PropSet(TJS_MEMBERENSURE, widen(key).c_str(), nullptr, &tmp,
                         dic);
        }
        tTJSVariant result(dic, dic);
        dic->Release();
        return result;
    }

    std::vector<tTJSVariant>
    stringsToVariants(const std::vector<std::string> &values) {
        std::vector<tTJSVariant> result;
        result.reserve(values.size());
        for(const auto &value : values) {
            result.emplace_back(widen(value));
        }
        return result;
    }

    std::vector<tTJSVariant>
    stringsToVariants(const CompiledMotion &motion,
                      std::span<const StringRef> refs) {
        std::vector<tTJSVariant> result;
        result.reserve(refs.size());
        for(const auto ref : refs) {
            result.emplace_back(widen(motion.string(ref)));
        }
        return result;
    }

    void
    primeTimelineStates(std::unordered_map<std::string, TimelineState> &states,
                        const MotionSnapshot &snapshot) {
        const auto &compiled = *snapshot.compiled;
        const auto primeOne = [&](std::string_view labelView) {
            const std::string label(labelView);
            auto &state = states[label];
            state.label = label;
            state.resetControl();
            if(const auto *clip = compiled.findClip(labelView)) {
                state.loopTime = clip->loopTime;
                state.loop = clip->loopTime >= 0.0;
                state.totalFrames = clip->totalFrames;
            } else {
                state.loop = false;
                state.loopTime = -1.0;
                state.totalFrames = 0.0;
            }
            state.loopOverrideSet = false;
            if(const auto *binding = compiled.findTimeline(labelView)) {
                state.control = binding;
                if(binding->lastTime >= 0.0) {
                    state.totalFrames =
                        std::max(state.totalFrames, binding->lastTime);
                }
                if(binding->loopBegin >= 0.0 &&
                   binding->loopEnd > binding->loopBegin) {
                    state.loop = true;
                    state.loopTime = binding->loopBegin;
                }
            }
        };

        for(const auto ref : compiled.mainTimelineLabels()) {
            primeOne(compiled.string(ref));
        }
        for(const auto ref : compiled.diffTimelineLabels()) {
            primeOne(compiled.string(ref));
        }
    }

} // namespace motion::detail
