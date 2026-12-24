#include "PlayerInternal.h"

namespace motion {

    using detail::PlaybackState;

    namespace {
        using Timeline = PlaybackState::Timeline;

        std::vector<Timeline> captureTimelines(const detail::PlayerRuntime &runtime) {
            std::vector<Timeline> result;
            result.reserve(runtime.playingTimelineLabels.size());
            for(const auto &label : runtime.playingTimelineLabels) {
                const auto it = runtime.timelines.find(label);
                if(it != runtime.timelines.end() && it->second.playing) {
                    const auto &t = it->second;
                    result.push_back({ label, t.flags, t.loop, t.loopOverrideSet,
                                       t.currentTime, t.totalFrames, t.blendRatio });
                }
            }
            return result;
        }

        void replacePlayingSet(detail::PlayerRuntime &runtime) {
            if(runtime.activeMotion && runtime.timelines.empty()) {
                detail::primeTimelineStates(runtime.timelines, *runtime.activeMotion);
            }
            for(auto &[_, timeline] : runtime.timelines) {
                timeline.playing = false;
            }
            runtime.playingTimelineLabels.clear();
        }

        detail::TimelineState *resumeTimeline(detail::PlayerRuntime &runtime,
                                              const std::string &label) {
            const auto it = runtime.timelines.find(label);
            if(it == runtime.timelines.end()) {
                return nullptr;
            }
            auto &timeline = it->second;
            if(!timeline.playing) {
                timeline.playing = true;
                runtime.playingTimelineLabels.push_back(label);
            }
            timeline.resetControl();
            return &timeline;
        }
    } // namespace

    PlaybackState Player::capturePlayback() const {
        PlaybackState state;
        state.chara = detail::narrow(_chara);
        state.motion = detail::narrow(_motionKey);
        state.outline = detail::narrow(_outline);
        state.tickMs = getTickCount();
        state.speed = _speed;
        state.timelines = captureTimelines(*_runtime);

        // Store the script-space base, not the published output: the live
        // diff-timeline offset and mirror are re-applied by the restored
        // timelines and wrapper state. Baking them in made a KAG layer copy
        // keep the idle sway offset after the diff loop stopped.
        const auto &variableState = _runtime->variables;
        const auto baseValue = [&](int slot, double published) {
            if(isTalkInput(slot)) {
                return 0.0;
            }
            const auto *output = variableState.outputs.find(slot);
            return output ? output->value - output->pendingDiff : published;
        };
        const auto append = [&](int slot, double published) {
            state.variables.emplace_back(variableState.space->label(slot),
                                         baseValue(slot, published));
        };
        if(variableState.motion) {
            const auto &compiled = *variableState.motion;
            const auto labels = compiled.listedLabels();
            state.variables.reserve(labels.size());
            for(const auto ref : labels) {
                const int slot =
                    variableState.space->slot(std::string(compiled.string(ref)));
                append(slot, requestedValue(slot));
            }
        }
        for(int slot = 0; slot < variableState.requested.slotCount(); ++slot) {
            const auto *authored = variableState.authored(slot);
            const auto *value = variableState.requested.find(slot);
            if(value && !(authored && authored->listed)) {
                append(slot, *value);
            }
        }

        return state;
    }

    void Player::restorePlayback(const PlaybackState &state) {
        _chara = detail::widen(state.chara);
        _motionKey = detail::widen(state.motion);
        _outline = detail::widen(state.outline);
        setTickCount(state.tickMs);
        _speed = state.speed;
        restoreVariables(state.variables);
        replacePlayingSet(*_runtime);
        for(const auto &saved : state.timelines) {
            if(auto *t = resumeTimeline(*_runtime, saved.label)) {
                t->flags = saved.flags;
                t->currentTime = saved.currentTime;
                t->blendRatio = saved.blendRatio;
                t->loopOverrideSet = saved.loopOverride;
                t->loop = saved.loop;
            }
        }
        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

    void Player::restoreVariables(const PlaybackState::Variables &values) {
        // A selector sets all its options. Apply explicit option values last,
        // independent of the order in the script dictionary.
        auto &variables = _runtime->variables;
        std::vector<std::pair<int, double>> remaining;
        remaining.reserve(values.size());
        for(const auto &[label, value] : values) {
            const int slot = variables.space->slot(label);
            const auto *entry = variables.authored(slot);
            if(entry && entry->selectorIndex != detail::kInvalidIndex) {
                requestVariable(slot, value, 0.0, 1.0);
            } else {
                remaining.emplace_back(slot, value);
            }
        }
        for(const auto &[slot, value] : remaining) {
            requestVariable(slot, value, 0.0, 1.0);
        }
    }

    namespace {
        tTJSVariant timelineArray(const std::vector<Timeline> &timelines) {
            std::vector<tTJSVariant> items;
            items.reserve(timelines.size());
            for(const auto &t : timelines) {
                items.push_back(detail::makeDictionary({
                    { "label", detail::widen(t.label) },
                    { "flags", static_cast<tjs_int>(t.flags) },
                    { "loop", t.loop },
                    { "loopOverride", t.loopOverride },
                    { "playing", true },
                    { "currentTime", t.currentTime },
                    { "totalFrames", t.totalFrames },
                    { "blendRatio", t.blendRatio },
                }));
            }
            return detail::makeArray(items);
        }
    } // namespace

    tTJSVariant Player::getPlayingTimelineInfoList() {
        ensureMotionLoaded();
        return timelineArray(captureTimelines(*_runtime));
    }

    tTJSVariant Player::serialize() {
        ensureMotionLoaded();
        const auto state = capturePlayback();
        std::vector<std::pair<std::string, tTJSVariant>> variables;
        variables.reserve(state.variables.size());
        for(const auto &[name, value] : state.variables) {
            variables.emplace_back(name, value);
        }
        return detail::makeDictionary({
            { "chara", detail::widen(state.chara) },
            { "motion", detail::widen(state.motion) },
            { "tickcount", state.tickMs },
            { "speed", state.speed },
            { "outline", detail::widen(state.outline) },
            { "variables", detail::makeDictionary(variables) },
            { "timelines", timelineArray(state.timelines) },
        });
    }

    namespace {
        bool hasSerializedField(const tTJSVariant &object,
                                const tjs_char *name, tTJSVariant &result) {
            return internal::getObjectProperty(object, name, result) &&
                result.Type() != tvtVoid;
        }

        bool isObject(const tTJSVariant &value) {
            return value.Type() == tvtObject && value.AsObjectNoAddRef();
        }

        // Scripts can omit individual fields. Preserve the other values.
        void restoreTimelineFields(detail::PlayerRuntime &runtime,
                                   const tTJSVariant &item) {
            tTJSVariant value;
            if(!hasSerializedField(item, TJS_W("label"), value)) {
                return;
            }
            auto *t = resumeTimeline(runtime, detail::narrow(value));
            if(!t) {
                return;
            }
            if(hasSerializedField(item, TJS_W("flags"), value)) {
                t->flags = value.AsInteger();
            }
            if(hasSerializedField(item, TJS_W("currentTime"), value)) {
                t->currentTime = value.AsReal();
            }
            if(hasSerializedField(item, TJS_W("blendRatio"), value)) {
                t->blendRatio = value.AsReal();
            }
            if(hasSerializedField(item, TJS_W("loopOverride"), value)) {
                t->loopOverrideSet = value.operator bool();
                if(hasSerializedField(item, TJS_W("loop"), value)) {
                    t->loop = value.operator bool();
                }
            }
        }
    } // namespace

    void Player::unserialize(tTJSVariant data) {
        if(!isObject(data)) {
            return;
        }

        tTJSVariant value;
        if(hasSerializedField(data, TJS_W("chara"), value)) {
            _chara = value;
        }
        if(hasSerializedField(data, TJS_W("motion"), value)) {
            _motionKey = value;
            ensureMotionLoaded();
        }
        if(hasSerializedField(data, TJS_W("tickcount"), value)) {
            setTickCount(value.AsReal());
        }
        if(hasSerializedField(data, TJS_W("speed"), value)) {
            _speed = value.AsReal();
        }
        if(hasSerializedField(data, TJS_W("outline"), value)) {
            _outline = ttstr(value);
        }

        if(hasSerializedField(data, TJS_W("variables"), value) && isObject(value)) {
            internal::DictionaryEnumerator callback;
            tTJSVariantClosure closure(&callback, nullptr);
            auto *variables = value.AsObjectNoAddRef();
            variables->EnumMembers(TJS_IGNOREPROP, &closure, variables);
            PlaybackState::Variables values;
            values.reserve(callback.entries.size());
            for(const auto &[label, stored] : callback.entries) {
                if(stored.Type() != tvtVoid) {
                    values.emplace_back(detail::narrow(label), stored.AsReal());
                }
            }
            restoreVariables(values);
        }

        // An explicit empty list stops all timelines. Only an absent list
        // requests the default timelines of the motion.
        if(hasSerializedField(data, TJS_W("timelines"), value) && isObject(value)) {
            ensureMotionLoaded();
            replacePlayingSet(*_runtime);
            const auto count = internal::getObjectCount(value);
            for(tjs_int i = 0; i < count; ++i) {
                tTJSVariant item;
                if(internal::getArrayItem(value, i, item) && isObject(item)) {
                    restoreTimelineFields(*_runtime, item);
                }
            }
        } else if(ensureMotionLoaded()) {
            const auto &motion = *_runtime->activeMotion;
            if(_runtime->timelines.empty()) {
                detail::primeTimelineStates(_runtime->timelines, motion);
            }
            const auto &compiled = *motion.compiled;
            for(const auto ref : compiled.primaryTimelines()) {
                playTimeline(detail::widen(compiled.string(ref)),
                             PlayFlagForce);
            }
        }
        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

} // namespace motion
