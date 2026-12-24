// PlayerCore.cpp — Constructor, setMotion, core properties
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "PlayerInternal.h"
#include "../motion/MotionRandom.h"
#include "../psb/SourceCache.h"
#include "ncbind.hpp"
#include "telemetry/YoghourtMotionFrame.h"

using namespace motion::internal;

namespace {
    std::uint32_t swapPackedRb(std::uint32_t packedColor) {
        return (packedColor & 0xFF00FF00u) | ((packedColor >> 16) & 0xFFu) |
            ((packedColor & 0xFFu) << 16);
    }

    // Total frames fallback from timeline control bindings when the active
    // clip is missing: the furthest authored control time wins.
    double emoteFramesFromTimelineControl(
        const motion::detail::MotionSnapshot &motion) {
        double totalFrames = 0.0;
        for(const auto &binding : motion.compiled->timelines()) {
            totalFrames = std::max(totalFrames, binding.lastTime);
            if(binding.loopEnd >= binding.loopBegin) {
                totalFrames = std::max(totalFrames, binding.loopEnd);
            }
        }
        return totalFrames;
    }

    bool isEmoteLikeRuntime(const motion::detail::PlayerRuntime &runtime) {
        return runtime.isEmoteMode ||
            !runtime.parameterEntries.empty() ||
            !runtime.activeMotion->compiled->listedLabels().empty();
    }

    void appendDiagSeparator(std::string &sample) {
        if(!sample.empty()) {
            sample += ", ";
        }
    }

    std::string diagNodeName(std::string_view name) {
        return name.empty() ? std::string("<none>") : std::string(name);
    }

    std::string diagSrcText(const motion::detail::PlayerRuntime &runtime,
                            const motion::detail::MotionNode &node) {
        return node.interpolatedCache.source == 0
            ? std::string("n")
            : std::string(runtime.sourceName(node.interpolatedCache.source));
    }

    // Parameter id for a diag sample line. Tick receives the entry value.
    std::string diagParamIdText(const motion::detail::PlayerRuntime &runtime,
                                const motion::detail::MotionNode &node,
                                double &tick) {
        tick = 0.0;
        if(!node.parameterEntry) {
            return "?";
        }
        tick = node.parameterEntry->value;
        const auto *axis = node.parameterEntry->axis;
        if(!axis || !runtime.nodeMotion) {
            return "?";
        }
        const auto id = runtime.nodeMotion->string(axis->id);
        return id.empty() ? std::string("?") : std::string(id);
    }

    // Each clone starts about 35 clips. The statistics and the log lines use
    // time in the frame that has the most work.
    bool emoteInitDiagnosticsEnabled() {
        static const bool enabled = [] {
            const char *value = std::getenv("KRKR_EMOTE_INIT_DIAG");
            return value && *value && std::strcmp(value, "0") != 0;
        }();
        return enabled;
    }

    struct EmoteInitDiagStats {
        int paramNodeCount = 0;
        int sourcedCount = 0;
        int stencilZeroCount = 0;
        int paramNodeEmptySrc = 0;
        std::string paramNodeSample;
    };

    EmoteInitDiagStats collectEmoteInitNodeStats(
        const motion::detail::PlayerRuntime &runtime) {
        EmoteInitDiagStats stats;
        for(size_t i = 1; i < runtime.nodes.size(); ++i) {
            const auto &node = runtime.nodes[i];
            if(node.hasSource) {
                ++stats.sourcedCount;
            }
            if(node.hasSource && node.stencilType == 0) {
                ++stats.stencilZeroCount;
            }
            if(node.parameterizeIndex < 0) {
                continue;
            }
            ++stats.paramNodeCount;
            if(node.hasSource && node.interpolatedCache.source == 0) {
                ++stats.paramNodeEmptySrc;
            }
            if(node.parameterizeIndex >= 0 &&
               static_cast<size_t>(node.parameterizeIndex) >=
                   runtime.parameterEntries.size()) {
                ++stats.paramNodeEmptySrc;
            }
            if(stats.paramNodeSample.size() < 240) {
                appendDiagSeparator(stats.paramNodeSample);
                double tick = 0.0;
                if(node.parameterEntry) {
                    tick = node.parameterEntry->value;
                }
                stats.paramNodeSample += fmt::format(
                    "{}[p{} tick={:.2f} src={} stencil={}]",
                    diagNodeName(node.layerName),
                    node.parameterizeIndex, tick, node.hasSource ? "y" : "n",
                    node.stencilType);
            }
        }
        return stats;
    }

    std::string buildEmoteParamTableSample(
        const motion::detail::PlayerRuntime &runtime) {
        std::string sample;
        if(!runtime.nodeMotion) {
            return sample;
        }
        for(size_t i = 0; i < runtime.parameterEntries.size() &&
             sample.size() < 240;
             ++i) {
            const auto &entry = runtime.parameterEntries[i];
            appendDiagSeparator(sample);
            sample += fmt::format("{}={:.2f}",
                                  runtime.nodeMotion->string(entry.axis->id),
                                  entry.value);
        }
        return sample;
    }

    bool isFacePartNodeName(std::string_view name) {
        static const char *const tokens[] = {
            "mouth", "Mouth", "nose", "Nose", "eye", "Eye",
            "口", "鼻", "目",
        };
        for(const auto *token : tokens) {
            if(name.find(token) != std::string_view::npos) {
                return true;
            }
        }
        return false;
    }

    struct EmoteFirstEvalStats {
        int inactiveActive = 0;
        int paramNodeCount = 0;
        int emptySrcCount = 0;
        int hiddenCount = 0;
        std::string sample;
        std::string faceSample;
    };

    EmoteFirstEvalStats collectEmoteFirstEvalStats(
        const motion::detail::PlayerRuntime &runtime) {
        EmoteFirstEvalStats stats;
        for(size_t i = 1; i < runtime.nodes.size(); ++i) {
            const auto &node = runtime.nodes[i];
            const auto &name = node.layerName;
            const bool facePart = isFacePartNodeName(name);
            if(node.parameterizeIndex < 0) {
                if(facePart && stats.faceSample.size() < 200) {
                    appendDiagSeparator(stats.faceSample);
                    stats.faceSample += fmt::format(
                        "{}[p=-1 src={} draw={}]", diagNodeName(name),
                        diagSrcText(runtime, node), node.drawFlag ? "y" : "n");
                }
                continue;
            }
            ++stats.paramNodeCount;
            if(node.hasSource && node.interpolatedCache.source == 0) {
                ++stats.emptySrcCount;
            }
            if(!node.drawFlag) {
                ++stats.hiddenCount;
            }
            if(!node.accumulated.active) {
                ++stats.inactiveActive;
            }
            if(facePart && stats.faceSample.size() < 320) {
                appendDiagSeparator(stats.faceSample);
                double tick = 0.0;
                const auto paramId = diagParamIdText(runtime, node, tick);
                stats.faceSample += fmt::format(
                    "{}[p{} id={} tick={:.2f} src={} draw={}]",
                    diagNodeName(name), node.parameterizeIndex, paramId,
                    tick, diagSrcText(runtime, node), node.drawFlag ? "y" : "n");
            }
            if(stats.sample.size() < 320) {
                appendDiagSeparator(stats.sample);
                double tick = 0.0;
                const auto paramId = diagParamIdText(runtime, node, tick);
                stats.sample += fmt::format(
                    "{}[p{} id={} tick={:.2f} src={} draw={} stencil={}]",
                    diagNodeName(node.layerName), node.parameterizeIndex,
                    paramId, tick, diagSrcText(runtime, node),
                    node.drawFlag ? "y" : "n", node.stencilType);
            }
        }
        return stats;
    }

    const motion::detail::ClipRecord *findClipByLabels(
        const motion::detail::CompiledMotion &motion,
        const std::vector<std::string> &labels) {
        for(const auto &label : labels) {
            if(const auto *clip = motion.findClip(label)) {
                return clip;
            }
        }
        return nullptr;
    }

    const motion::detail::ClipRecord *findClipByLabelRefs(
        const motion::detail::CompiledMotion &motion,
        std::span<const motion::detail::StringRef> refs) {
        for(const auto ref : refs) {
            if(const auto *clip = motion.findClip(motion.string(ref))) {
                return clip;
            }
        }
        return nullptr;
    }

} // namespace

namespace motion {

    void Player::setSelectorEnabled(bool v) {
        if(_selectorEnabled == v) {
            return;
        }
        _selectorEnabled = v;
        syncSelectorControls();
    }

    tjs_int Player::getColorWeight() const {
        return static_cast<tjs_int>(swapPackedRb(_colorWeightPacked));
    }

    void Player::setColorWeight(tjs_int v) {
        _colorWeightPacked = swapPackedRb(static_cast<std::uint32_t>(v));
    }

    tjs_int Player::getMaskMode() const { return _maskMode; }

    void Player::setMaskMode(tjs_int v) { _maskMode = v; }

    void Player::setIndependentLayerInherit(bool v) {
        if(_independentLayerInherit == v) {
            return;
        }

        _independentLayerInherit = v;
        if(!_runtime) {
            return;
        }

        // Mark all nodes dirty so the next update re-evaluates inheritance.
        for(auto &node : _runtime->nodes) {
            node.accumulated.dirty = true;
        }
    }

    Player::Player(ResourceManager rm, Player *parentPlayer) :
        _runtime(detail::makePlayerRuntime()),
        _resourceManagerNative(std::move(rm)), _parentPlayer(parentPlayer) {
        _runtime->variables.space = parentPlayer
            ? parentPlayer->_runtime->variables.space
            : std::make_shared<detail::VariableSpace>();
        const char *cuteMode = std::getenv("KRKR_EMOTE_CUTE_MODE");
        if(cuteMode && std::strcmp(cuteMode, "1") == 0) {
            _zFactor = 1.0;
        }
        LOGGER->debug("Motion.Player constructor called");
        using ResourceManagerAdaptor = ncbInstanceAdaptor<ResourceManager>;
        if(auto *dispatch = ResourceManagerAdaptor::CreateAdaptor(
               new ResourceManager(_resourceManagerNative))) {
            _resourceManager = tTJSVariant(dispatch, dispatch);
            dispatch->Release();
        }
        // Store a TJS SourceCache object and resolve sources through it.
        using SourceCacheAdaptor = ncbInstanceAdaptor<SourceCache>;
        auto *sourceCache = new SourceCache();
        sourceCache->bindRuntime(_runtime.get(), &_resourceManagerNative);
        if(auto *dispatch = SourceCacheAdaptor::CreateAdaptor(sourceCache)) {
            _runtime->sourceCacheNative = sourceCache;
            _runtime->sourceCacheObject = tTJSVariant(dispatch, dispatch);
            dispatch->Release();
        } else {
            delete sourceCache;
        }
        // Share the parent Player's random generator when available. Root
        // Players detect once whether script replaced Math.RandomGenerator.
        if(parentPlayer != nullptr && parentPlayer->_random) {
            _random = parentPlayer->_random;
        } else {
            _random = detail::MotionRandom::createForRoot();
        }
    }

    Player::~Player() = default;

    bool Player::getPlaying() const {
        static int traceCount = 0;
        if(_runtime && detail::logoChainTraceEnabled(_runtime->activeMotion) &&
           traceCount < 80) {
            ++traceCount;
            detail::logoChainTraceLogf(
                _runtime->activeMotion->path, "getPlaying", "Player::getPlaying",
                _clampedEvalTime, "value={} timelineCount={} playingLabels={}",
                _allplaying ? 1 : 0, _runtime->timelines.size(),
                _runtime->playingTimelineLabels.size());
        }
        return _allplaying;
    }

    bool Player::getAllplaying() const {
        // Child motion players can keep the aggregate playing state true after
        // the owner-level flag is clear.
        static int traceCount = 0;
        if(_runtime) {
            for(const auto &node : _runtime->nodes) {
                if(auto *child = node.getChildPlayer()) {
                    if(child->getAllplaying()) {
                        if(detail::logoChainTraceEnabled(
                               _runtime->activeMotion) &&
                           traceCount < 80) {
                            ++traceCount;
                            detail::logoChainTraceLogf(
                                _runtime->activeMotion->path, "getAllplaying",
                                "Player::getAllplaying", _clampedEvalTime,
                                "value=1 reason=child nodeIndex={} "
                                "localPlaying={} labels={}",
                                node.index, _allplaying ? 1 : 0,
                                _runtime->playingTimelineLabels.size());
                        }
                        return true;
                    }
                }
            }
        }
        if(_runtime && detail::logoChainTraceEnabled(_runtime->activeMotion) &&
           traceCount < 80) {
            ++traceCount;
            detail::logoChainTraceLogf(
                _runtime->activeMotion->path, "getAllplaying",
                "Player::getAllplaying", _clampedEvalTime,
                "value={} reason=local labels={}", _allplaying ? 1 : 0,
                _runtime->playingTimelineLabels.size());
        }
        return _allplaying;
    }

    bool Player::timelineLoopsForever(const detail::TimelineState &state) {
        if(!state.control) {
            // No authored control window: only an explicit loop time wraps.
            return detail::effectiveLoopTime(state) >= 0.0;
        }
        if(state.loopOverrideSet && !state.loop) {
            return false;
        }
        if(state.control->loopBegin < 0.0) {
            return state.loop;
        }
        // The authored loop interval wraps forever unless a blend-out retires
        // the timeline (fadeOutTimeline / stopWhenBlendDone).
        return state.control->loopEnd > state.control->loopBegin &&
            !state.blendAutoStop;
    }

    bool Player::hasAnimatingTimeline() const {
        const auto &labels = _runtime->playingTimelineLabels;
        return std::any_of(
            labels.begin(), labels.end(), [this](const std::string &label) {
                const auto it = _runtime->timelines.find(label);
                return it != _runtime->timelines.end() &&
                    !timelineLoopsForever(it->second);
            });
    }

    bool Player::getAnimating() const {
        // Aligned to the original EmotePlayer.animating (VM oracle
        // after-oracle-trace-pass2, player 6): the property is true only while
        // a timeline that can still finish is playing. NEKOPARA keeps the idle
        // loop 待機ループ00 playing forever, so the original reports 0 at idle
        // and the game's onUpdate sees the 1 -> 0 edge that fires
        // onAnimationStop/onSync. Nested motion players aggregate the same way
        // Nested motion players aggregate the same way getAllplaying aggregates
        // the playing family.
        if(_runtime) {
            for(const auto &node : _runtime->nodes) {
                if(auto *child = node.getChildPlayer()) {
                    if(child->getAnimating()) {
                        return true;
                    }
                }
            }
        }
        return hasAnimatingTimeline();
    }

    // Root position accessors write the root delta and mark the root dirty.
    double Player::getX() const {
        if(_runtime && !_runtime->nodes.empty())
            return _runtime->nodes[0].delta.posX;
        return _hasPendingRootPos ? _pendingRootX : 0.0;
    }
    void Player::setX(double v) {
        _pendingRootX = v;
        _hasPendingRootPos = true;
        if(_runtime && !_runtime->nodes.empty()) {
            auto &root = _runtime->nodes[0];
            if(root.delta.posX != v) {
                root.delta.posX = v;
                root.delta.dirty = true;
            }
        }
    }
    double Player::getY() const {
        if(_runtime && !_runtime->nodes.empty())
            return _runtime->nodes[0].delta.posY;
        return _hasPendingRootPos ? _pendingRootY : 0.0;
    }
    void Player::setY(double v) {
        _pendingRootY = v;
        _hasPendingRootPos = true;
        if(_runtime && !_runtime->nodes.empty()) {
            auto &root = _runtime->nodes[0];
            if(root.delta.posY != v) {
                root.delta.posY = v;
                root.delta.dirty = true;
            }
        }
    }

    // Set activeMotion directly from a pre-loaded snapshot without file I/O.
    // Used by EmotePlayer.setModule() to bridge loaded PSB data.
    void
    Player::loadFromSnapshot(std::shared_ptr<detail::MotionSnapshot> snapshot) {
        // EmotePlayer instances are reusable; rebinding starts a fresh local
        // timeline with motion clocks and playing bits reset, so identical scripts
        // enter the replacement pose at time zero.
        _frameLastTime = 0.0;
        _frameLoopTime = 0.0;
        _loopTime = 0.0;
        _clampedEvalTime = 0.0;
        _cachedTotalFrames = 0.0;
        _frameTickCount = 0.0;
        _queuing = false;
        _allplaying = false;
        _syncActive = false;
        ++_runtime->motionGeneration;
        _runtime->activeMotion.reset();
        _runtime->activeMotionHasPrivateComposition = false;
        _runtime->hasLastPreparedDrawBounds = false;
        // The null-snapshot reset does not pass through activateMotion; drop
        // retained command outputs here as well.
        _runtime->renderExecutor.clearCache();
        _hasLastGoodBounds = false;
        _boundsMinX = 0.0;
        _boundsMinY = 0.0;
        _boundsMaxX = 0.0;
        _boundsMaxY = 0.0;
        if(!snapshot) {
            _controllerState.reset();
            _progressTransactionOpen = false;
            _progressTransactionDt = 0.0;
            _project.Clear();
        }
        _runtime->timelines.clear();
        _runtime->playingTimelineLabels.clear();
        _runtime->drawAffineMatrix = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        _variableKeys.Clear();
        _runtime->variables.clear();

        if(snapshot) {
            _project = snapshot->moduleValue;
            activateMotion(*_runtime, snapshot, &_resourceManagerNative);
            syncVariableKeysFromActiveMotion();
        }
    }

    bool Player::loadCloneMotion(const Player &source) {
        const auto snapshot = source._runtime->activeMotion;
        if(!snapshot) {
            return false;
        }
        loadFromSnapshot(snapshot);
        if(source._runtime->activeClip) {
            _chara = source._chara;
            playMotion(source._motionKey, PlayFlagForce);
        }
        return true;
    }

    void
    Player::addEmoteFile(std::shared_ptr<detail::MotionSnapshot> snapshot) {
        if(!_runtime || !_runtime->activeMotion || !snapshot) {
            return;
        }
        if(sameMotionSnapshot(snapshot, _runtime->activeMotion)) {
            return;
        }

        if(!_runtime->activeMotionHasPrivateComposition) {
            auto privateSnapshot =
                std::make_shared<detail::MotionSnapshot>(
                    *_runtime->activeMotion);
            privateSnapshot->attachedSnapshots.clear();
            _runtime->activeMotion = std::move(privateSnapshot);
            _runtime->activeMotionHasPrivateComposition = true;
        }

        auto &attached = _runtime->activeMotion->attachedSnapshots;
        for(const auto &existing : attached) {
            if(sameMotionSnapshot(existing, snapshot)) {
                return;
            }
        }
        attached.push_back(std::move(snapshot));
        detail::mergeAttachedSnapshotResources(*_runtime->activeMotion,
                                               *attached.back());
        LOGGER->debug(
            "Player::addEmoteFile({}): attached to primary path={} (count={})",
            attached.back()->path, _runtime->activeMotion->path,
            attached.size());
    }

    void Player::bindMotionModuleKey(ttstr storageKey) {
        // 参考 sdl3/emoteplayerclass.cpp（不编译）: set_motionKey()
        //   _currentfile = _resourceManager->GetPlayerByName(motionKey);
        // Does NOT start playback — that is play()'s job.
        const auto loaded = _resourceManagerNative.findLoadedModule(storageKey);
        if(loaded.Type() != tvtObject) {
            LOGGER->warn(
                "Player::bindMotionModuleKey({}): module not in "
                "ResourceManager cache; call ResourceManager.load() first",
                storageKey.AsStdString());
            return;
        }

        _project = loaded;
        if(const auto snapshot = detail::lookupModuleSnapshot(loaded)) {
            loadFromSnapshot(snapshot);
            LOGGER->debug(
                "Player::bindMotionModuleKey({}): bound snapshot path={}",
                storageKey.AsStdString(), snapshot->path);
            return;
        }

        // Fallback: resolve via file path (decompiled libkrkr2.so path).
        if(const auto snapshot =
               resolveMotion(*_runtime, storageKey, &_resourceManagerNative)) {
            activateMotion(*_runtime, snapshot, &_resourceManagerNative);
            syncVariableKeysFromActiveMotion();
            LOGGER->debug(
                "Player::bindMotionModuleKey({}): resolved snapshot path={}",
                storageKey.AsStdString(), snapshot->path);
            return;
        }

        LOGGER->error(
            "Player::bindMotionModuleKey({}): loaded object has no motion "
            "snapshot",
            storageKey.AsStdString());
        throw std::runtime_error(
            "motionplayer: motionKey module has no parseable motion snapshot");
    }

    double Player::getActiveMotionWidth() const {
        return _runtime->activeMotion
            ? _runtime->activeMotion->compiled->screenSize().width
            : 0.0;
    }

    double Player::getActiveMotionHeight() const {
        return _runtime->activeMotion
            ? _runtime->activeMotion->compiled->screenSize().height
            : 0.0;
    }

    void Player::setMotion(ttstr v) {
        if(_motionKey == v) {
            return;
        }
        _motionKey = v;
        ++_runtime->motionGeneration;
        _runtime->activeMotion.reset();
        _runtime->activeMotionHasPrivateComposition = false;
        _runtime->hasLastPreparedDrawBounds = false;
        _runtime->timelines.clear();
        _runtime->playingTimelineLabels.clear();
        _runtime->drawAffineMatrix = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        _variableKeys.Clear();
        _runtime->variables.clear();
        if(ensureMotionLoaded()) {
            initNonEmoteMotion(0);
        }
    }

    // Motion setter calls objthis.onFindMotion({chara, motion}) so script can
    // customize path resolution before loading the PSB.
    tjs_error Player::setMotionCompat(tTJSVariant *result, tjs_int numparams,
                                      tTJSVariant **param,
                                      iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self)
            return TJS_E_INVALIDOBJECT;

        ttstr motionValue;
        if(numparams > 0 && param[0] && param[0]->Type() != tvtVoid) {
            motionValue = *param[0];
        }

        if(self->_motionKey == motionValue) {
            return TJS_S_OK;
        }

        // Build dict {chara, motion} and call objthis.onFindMotion(dict).
        tTJSVariant dictVar =
            detail::makeDictionary({ { "chara", tTJSVariant(self->_chara) },
                                     { "motion", tTJSVariant(motionValue) } });
        tTJSVariant onFindResult;
        tTJSVariant *args[] = { &dictVar };
        tjs_error hr = objthis->FuncCall(0, TJS_W("onFindMotion"), nullptr,
                                         &onFindResult, 1, args, objthis);

        // Read back (possibly modified) chara and motion from result
        if(TJS_SUCCEEDED(hr) && onFindResult.Type() == tvtObject) {
            iTJSDispatch2 *resObj = onFindResult.AsObjectNoAddRef();
            if(resObj) {
                tTJSVariant charaVal, motionVal;
                if(TJS_SUCCEEDED(resObj->PropGet(TJS_MEMBERMUSTEXIST,
                                                 TJS_W("chara"), nullptr,
                                                 &charaVal, resObj)) &&
                   charaVal.Type() != tvtVoid) {
                    self->_chara = ttstr(charaVal);
                }
                if(TJS_SUCCEEDED(resObj->PropGet(TJS_MEMBERMUSTEXIST,
                                                 TJS_W("motion"), nullptr,
                                                 &motionVal, resObj)) &&
                   motionVal.Type() != tvtVoid) {
                    motionValue = ttstr(motionVal);
                }
            }
        }

        // Reset state and load
        self->_motionKey = motionValue;
        ++self->_runtime->motionGeneration;
        self->_runtime->activeMotion.reset();
        self->_runtime->activeMotionHasPrivateComposition = false;
        self->_runtime->hasLastPreparedDrawBounds = false;
        self->_runtime->timelines.clear();
        self->_runtime->playingTimelineLabels.clear();
        self->_runtime->drawAffineMatrix = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        self->_variableKeys.Clear();
        self->_runtime->variables.clear();
        if(self->ensureMotionLoaded()) {
            self->initNonEmoteMotion(0);
        }

        return TJS_S_OK;
    }

    tjs_error Player::getMotionCompat(tTJSVariant *result, tjs_int,
                                      tTJSVariant **, iTJSDispatch2 *objthis) {
        auto *self =
            ncbInstanceAdaptor<Player>::GetNativeInstance(objthis, true);
        if(!self)
            return TJS_E_INVALIDOBJECT;
        if(result)
            *result = tTJSVariant(self->_motionKey);
        return TJS_S_OK;
    }

    bool Player::ensureMotionLoaded() {
        if(_runtime->activeMotion) {
            return true;
        }

        const auto motionKey = detail::narrow(_motionKey);
        const bool motionKeyLooksLikeStorage =
            motionKey.find('/') != std::string::npos ||
            motionKey.find('\\') != std::string::npos ||
            motionKey.find('.') != std::string::npos;

        if(_project.Type() == tvtObject) {
            if(const auto snapshot = detail::lookupModuleSnapshot(_project)) {
                activateMotion(*_runtime, snapshot, &_resourceManagerNative);
                syncVariableKeysFromActiveMotion();
                return true;
            }
        }

        if(motionKeyLooksLikeStorage) {
            if(const auto snapshot = resolveMotion(*_runtime, _motionKey,
                                                   &_resourceManagerNative)) {
                activateMotion(*_runtime, snapshot, &_resourceManagerNative);
                syncVariableKeysFromActiveMotion();
                return true;
            }
        }

        if(const auto loaded = _resourceManagerNative.getLastLoadedModule();
           loaded.Type() == tvtObject) {
            if(const auto snapshot = detail::lookupModuleSnapshot(loaded)) {
                activateMotion(*_runtime, snapshot, &_resourceManagerNative);
                syncVariableKeysFromActiveMotion();
                return true;
            }
        }

        if(_motionKey.IsEmpty()) {
            return false;
        }

        if(const auto snapshot =
               resolveMotion(*_runtime, _motionKey, &_resourceManagerNative)) {
            activateMotion(*_runtime, snapshot, &_resourceManagerNative);
            syncVariableKeysFromActiveMotion();
            return true;
        }

        return false;
    }

    void Player::initNonEmoteMotion(std::uint32_t playFlags) {
        if(!_runtime || !_runtime->activeMotion) {
            return;
        }
        // PSB metadata belongs to the root character player and is shared by
        // motion/ sub-players. A child must still initialize from its own clip
        // parameter[] table; treating every child as the metadata owner makes
        // face-part parameterize indices address the wrong table.
        if(_runtime->isEmoteMode ||
           (_parentPlayer == nullptr &&
            !_runtime->activeMotion->compiled->listedLabels().empty())) {
            initEmoteMotion(playFlags);
            return;
        }

        startClip(false);

        if((playFlags & PlayFlagChain) == 0) {
            _frameLoopTime = 0.0;
            _clampedEvalTime = std::min(_cachedTotalFrames, 0.0);
            _queuing = true;
            _allplaying = true;
        }
        _allplaying = true;
    }

    void Player::initEmoteMotion(std::uint32_t playFlags) {
        if(!_runtime || !_runtime->activeMotion) {
            return;
        }

        startClip(true);

        if((playFlags & PlayFlagChain) == 0) {
            _frameLoopTime = 0.0;
            _clampedEvalTime = 0.0;
            _queuing = true;
        }
        _speed = true;
        _allplaying = true;

        if(_runtime->nodes.size() <= 1) {
            LOGGER->warn(
                "Player::initEmoteMotion: node tree empty for "
                "{} — check clip.layer[] index resolution (C-1)",
                _runtime->activeMotion->path);
        }
    }

    void Player::startClip(bool emoteLike) {
        const yoghourt_telemetry::motion_frame::Scope scope("init.clip");
        const auto *clip = selectActiveClip();
        _runtime->activeClip = clip;
        if(clip) {
            _loopTime = clip->loopTime;
            _cachedTotalFrames = clip->totalFrames;
        } else if(emoteLike) {
            _cachedTotalFrames =
                emoteFramesFromTimelineControl(*_runtime->activeMotion);
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        bindParameterAxes(compiled, clip ? *clip : detail::kNoClipRecord,
                          emoteLike);
        buildNodeTree();
        seedEmoteVariableDefaults();
        syncParameterEntriesFromVariables();
        logEmoteInitDiagnosticsOnce();
    }

    void Player::seedEmoteVariableDefaults() {
        if(!_runtime || !_runtime->activeMotion) {
            return;
        }
        // Listed variables start at zero, not at their first authored frame.
        auto &variables = _runtime->variables;
        const auto entries = variables.motion->variables();
        for(size_t id = 0; id < entries.size(); ++id) {
            const int slot = variables.slotOf(static_cast<int>(id));
            if(entries[id].listed && !variables.requested.find(slot)) {
                variables.requested.set(slot, 0.0);
            }
        }
    }

    void Player::logEmoteInitDiagnosticsOnce() {
        if(!emoteInitDiagnosticsEnabled() || !_runtime || !_runtime->activeMotion) {
            return;
        }
        if(!isEmoteLikeRuntime(*_runtime)) {
            return;
        }
        const auto *clip = _runtime->activeClip;
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto clipLabel = clip ? compiled.string(clip->label)
                                    : std::string_view{};
        if(_runtime->emoteDiagLogged &&
           _runtime->emoteDiagMotionPath == _runtime->activeMotion->path &&
           clip != nullptr && clipLabel == _runtime->emoteDiagLoggedClip) {
            return;
        }
        _runtime->emoteDiagLogged = true;
        _runtime->emoteDiagMotionPath = _runtime->activeMotion->path;
        _runtime->emoteDiagLoggedClip = std::string(clipLabel);
        const auto stats = collectEmoteInitNodeStats(*_runtime);
        const auto paramTableSample =
            buildEmoteParamTableSample(*_runtime);

        LOGGER->warn(
            "emote init diag: emoteMode={} path={} clip={} nodes={} "
            "clipNodes={} "
            "params={} paramNodes={} sourced={} stencil0={} "
            "paramOOR={} paramTable=[{}] paramNodesSample=[{}]",
            _runtime->isEmoteMode ? 1 : 0, _runtime->activeMotion->path,
            clip ? clipLabel : std::string_view("<none>"),
            _runtime->nodes.size(),
            clip ? (clip->nodes.end - clip->nodes.first) - 1 : 0,
            _runtime->parameterEntries.size(), stats.paramNodeCount,
            stats.sourcedCount, stats.stencilZeroCount,
            stats.paramNodeEmptySrc, paramTableSample,
            stats.paramNodeSample);
        if(_runtime->parameterEntries.empty()) {
            LOGGER->warn(
                "emote init diag: parameter table empty for {} — check "
                "clip/root parameter[] (对照 sdl3 emotemotion::parameter)",
                _runtime->activeMotion->path);
        }
    }

    void Player::logEmoteFirstEvalDiagnosticsOnce() {
        if(!emoteInitDiagnosticsEnabled() || !_runtime || !_runtime->activeMotion) {
            return;
        }
        if(!isEmoteLikeRuntime(*_runtime)) {
            return;
        }
        const auto *clip = _runtime->activeClip;
        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto clipLabel = clip ? compiled.string(clip->label)
                                    : std::string_view{};
        if(clip && clipLabel != "頭部変形基礎" &&
           _runtime->nodes.size() < 80) {
            return;
        }
        if(_runtime->emoteFirstEvalDiagLogged &&
           _runtime->emoteDiagMotionPath == _runtime->activeMotion->path) {
            return;
        }
        _runtime->emoteFirstEvalDiagLogged = true;
        _runtime->emoteDiagMotionPath = _runtime->activeMotion->path;

        const auto stats = collectEmoteFirstEvalStats(*_runtime);

        LOGGER->warn(
            "emote first eval: emoteMode={} path={} clip={} paramNodes={} "
            "emptySrc={} hidden={} inactiveActive={} face=[{}] sample=[{}]",
            _runtime->isEmoteMode ? 1 : 0, _runtime->activeMotion->path,
            clip ? clipLabel : std::string_view("<none>"),
            stats.paramNodeCount, stats.emptySrcCount, stats.hiddenCount,
            stats.inactiveActive, stats.faceSample, stats.sample);
        if(stats.emptySrcCount > 0 || stats.hiddenCount > 0) {
            LOGGER->warn(
                "emote first eval: {} param nodes missing src, {} hidden, {} "
                "inactive accumulated.active (口/眼: delta.visibleOverride / "
                "parent.visible / stencilType)",
                stats.emptySrcCount, stats.hiddenCount,
                stats.inactiveActive);
        }
    }

    void Player::syncVariableKeysFromActiveMotion() {
        if(!_runtime->activeMotion) {
            _variableKeys = detail::makeArray({});
            return;
        }

        const auto &compiled = *_runtime->activeMotion->compiled;
        _variableKeys = detail::makeArray(
            detail::stringsToVariants(compiled, compiled.listedLabels()));
        // Selector state synchronizes on explicit events. This helper runs after
        // every motion activation, including repeated child-player bootstrap, so
        // per-frame selector sweeps preserve live diff-timeline contributions.
    }

    const detail::TimelineState *Player::primaryTimelineState() const {
        if(!_runtime->activeMotion) {
            return nullptr;
        }

        const auto &compiled = *_runtime->activeMotion->compiled;
        for(const auto ref : compiled.primaryTimelines()) {
            const std::string label(compiled.string(ref));
            if(const auto it = _runtime->timelines.find(label);
               it != _runtime->timelines.end()) {
                return &it->second;
            }
        }

        if(!_motionKey.IsEmpty()) {
            if(const auto it =
                   _runtime->timelines.find(detail::narrow(_motionKey));
               it != _runtime->timelines.end()) {
                return &it->second;
            }
        }

        return !_runtime->timelines.empty()
            ? &(_runtime->timelines.begin()->second)
            : nullptr;
    }

    void Player::resetControllerState() {
        // Clear runtime controller state, eval sinks, and mark the root node
        // dirty after a mirror change.
        _runtime->variables.clearEvaluation();

        if(_runtime && !_runtime->nodes.empty()) {
            auto &root = _runtime->nodes.front();
            root.delta.flipX = _rootFlipX;
            root.delta.dirty = true;
            root.interpolatedCache.flipX = _rootFlipX;
        }

        if(_selectorEnabled) {
            syncSelectorControls();
        }
    }

    const detail::ClipRecord *Player::selectActiveClip() const {
        if(!_runtime->activeMotion) {
            return nullptr;
        }
        const auto &motion = *_runtime->activeMotion;
        const auto &compiled = *motion.compiled;

        // The requested motion wins over the playing timelines and over the
        // primary timelines.
        if(!_motionKey.IsEmpty()) {
            if(const auto *clip = compiled.findRequestedClip(
                   detail::narrow(_chara), detail::narrow(_motionKey))) {
                return clip;
            }
        }
        if(const auto *clip = findClipByLabels(
               compiled, _runtime->playingTimelineLabels)) {
            return clip;
        }
        if(const auto *clip =
               findClipByLabelRefs(compiled, compiled.primaryTimelines())) {
            return clip;
        }
        const auto clips = compiled.clips();
        return clips.empty() ? nullptr : &clips.front();
    }

    std::vector<std::string> Player::activeSourceCandidates() const {
        if(!_runtime->activeMotion) {
            return {};
        }
        const auto &compiled = *_runtime->activeMotion->compiled;
        if(const auto *clip = selectActiveClip()) {
            const auto indices = compiled.clipSourceIndices(*clip);
            if(!indices.empty()) {
                std::vector<std::string> result;
                result.reserve(indices.size());
                for(const auto index : indices) {
                    result.emplace_back(compiled.source(index));
                }
                return result;
            }
        }

        return _runtime->activeMotion->sourceCandidates;
    }

    tTJSVariant Player::getVariableKeys() {
        ensureMotionLoaded();
        if(_variableKeys.Type() == tvtVoid) {
            return detail::makeArray({});
        }
        return _variableKeys;
    }

    void Player::setProgressCompat(double v) {
        ensureMotionLoaded();
        const auto progress = std::clamp(v, 0.0, 1.0);
        _runtime->playingTimelineLabels.clear();
        for(auto &[_, state] : _runtime->timelines) {
            if(state.totalFrames > 0.0) {
                state.currentTime = state.totalFrames * progress;
            } else {
                state.currentTime = progress;
            }
            if(progress >= 1.0 && !state.loop) {
                state.playing = false;
            }
            state.resetControl();
            if(state.playing) {
                _runtime->playingTimelineLabels.push_back(state.label);
            }
        }
        _allplaying = !_runtime->playingTimelineLabels.empty();
    }

    double Player::getProgressCompat() const {
        bool sawTimeline = false;
        bool anyPlaying = false;
        double progress = 0.0;

        for(const auto &[_, state] : _runtime->timelines) {
            sawTimeline = true;
            anyPlaying = anyPlaying || state.playing;
            if(state.totalFrames > 0.0) {
                progress =
                    std::max(progress,
                             std::clamp(state.currentTime / state.totalFrames,
                                        0.0, 1.0));
            } else if(!state.playing) {
                progress = std::max(progress, 1.0);
            }
        }

        if(!sawTimeline) {
            return _allplaying ? 0.0 : 1.0;
        }
        if(!anyPlaying) {
            return 1.0;
        }
        return progress;
    }

    // --- Core methods ---
    double Player::random() {
        return _random ? _random->nextDouble() : 0.0;
    }

    void Player::inheritRandomFrom(const Player &parent) {
        if(parent._random) {
            _random = parent._random;
        }
    }

    // Store the coord animator payload on Player and keep root x/y in sync.
    void Player::setEmoteCoord(double x, double y, double transition,
                               double ease) {
        _emoteCoordState.x = x;
        _emoteCoordState.y = y;
        _emoteCoordState.transition = transition;
        _emoteCoordState.ease = ease;
        setX(x);
        setY(y);
    }

    // Store the scale animator payload and apply the scale to the root delta.
    void Player::setEmoteScale(double scale, double transition, double ease) {
        (void)transition;
        (void)ease;
        _emoteScaleState.value = scale;
        _emoteScaleState.transition = transition;
        _emoteScaleState.ease = ease;
        if(_runtime && !_runtime->nodes.empty()) {
            auto &root = _runtime->nodes[0];
            if(root.delta.scaleX != scale || root.delta.scaleY != scale) {
                root.delta.scaleX = scale;
                root.delta.scaleY = scale;
                root.delta.dirty = true;
            }
        }
    }

    // The script API passes rotation in radians. Node angles and physics use
    // degrees, so convert here at the entry point.
    void Player::setRotate(double rot, double transition, double ease) {
        (void)transition;
        (void)ease;
        rot = rot * 180.0 / 3.14159265358979323846;
        _rotateAngle = rot;
        _emoteRotState.value = rot;
        _emoteRotState.transition = transition;
        _emoteRotState.ease = ease;
        if(_runtime && !_runtime->nodes.empty()) {
            auto &root = _runtime->nodes[0];
            if(root.delta.angle != rot) {
                root.delta.angle = rot;
                root.delta.dirty = true;
            }
        }
    }

    // Unpack AARRGGBB into four float byte values for the color animator state.
    void Player::setEmoteColor(tjs_uint32 color, double transition,
                               double ease) {
        _emoteColorState.packed = color;
        _emoteColorState.rgbaBytes[0] =
            static_cast<float>(static_cast<std::uint8_t>(color));
        _emoteColorState.rgbaBytes[1] =
            static_cast<float>(static_cast<std::uint8_t>(color >> 8));
        _emoteColorState.rgbaBytes[2] =
            static_cast<float>(static_cast<std::uint8_t>(color >> 16));
        _emoteColorState.rgbaBytes[3] =
            static_cast<float>(static_cast<std::uint8_t>(color >> 24));
        _emoteColorState.transition = transition;
        _emoteColorState.ease = ease;
    }

    void Player::setMirror(bool mirror) {
        if(_rootFlipX == mirror && _mirrorEvalEnabled == mirror) {
            return;
        }

        _rootFlipX = mirror;
        _mirrorEvalEnabled = mirror;
        resetControllerState();
    }

    void Player::setEmoteMeshDivisionRatio(double v) {
        _emoteMeshDivisionRatio = v;
    }

    void Player::setHairScale(double s) { _hairScale = s; }
    void Player::setPartsScale(double s) { _partsScale = s; }
    void Player::setBustScale(double s) { _bustScale = s; }

    // The full 6-parameter matrix version is handled by
    // setDrawAffineTranslateMatrixCompat.
    void Player::setDrawAffineTranslateMatrix(tTJSVariant) {
        // Single-param variant: compat handler does the real work via
        // NCB_METHOD_RAW
    }

    tTJSVariant Player::getCameraOffset() { return _cameraPosition; }

    void Player::setCameraOffset(tTJSVariant offset) {
        _cameraPosition = offset;
        // Read x and y fields from the Point-like script object.
        if(offset.Type() == tvtObject) {
            auto *obj = offset.AsObjectNoAddRef();
            if(obj) {
                tTJSVariant xv, yv;
                if(obj->PropGet(0, TJS_W("x"), nullptr, &xv, obj) == TJS_S_OK)
                    _cameraOffsetX = static_cast<float>(xv.AsReal());
                if(obj->PropGet(0, TJS_W("y"), nullptr, &yv, obj) == TJS_S_OK)
                    _cameraOffsetY = static_cast<float>(yv.AsReal());
            }
        }
    }

    void Player::modifyRoot(tTJSVariant data) { _project = data; }

    void Player::debugPrint() {
        LOGGER->info("motionKey={}, motions={}, sources={}, timelines={}",
                     _motionKey.AsStdString(), _runtime->motionsByKey.size(),
                     _runtime->sourceCacheNative
                         ? _runtime->sourceCacheNative->size()
                         : 0,
                     _runtime->timelines.size());
    }


} // namespace motion
