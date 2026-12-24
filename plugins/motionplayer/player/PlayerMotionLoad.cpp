// PlayerMotionLoad.cpp — motion load and node tree build
#include "PlayerInternal.h"
#include "../emote/MotionTraceWeb.h"

using namespace motion::internal;

namespace motion {
    namespace {

        std::shared_ptr<detail::MotionSnapshot>
        projectSnapshot(const detail::PlayerRuntime &runtime,
                        const tTJSVariant &project) {
            if(project.Type() != tvtObject) {
                return nullptr;
            }
            const auto &local =
                runtime.activeMotion ? runtime.activeMotion : runtime.inheritedProject;
            if(local && local->moduleValue.Type() == tvtObject &&
               local->moduleValue.AsObjectNoAddRef() ==
                   project.AsObjectNoAddRef()) {
                return local;
            }
            return detail::lookupModuleSnapshot(project);
        }

        // Resolve a motion by label. Try the project snapshot first, then
        // "motion/<chara>/<motion>", then the raw motion name.
        std::shared_ptr<detail::MotionSnapshot> resolveRequestedSnapshot(
            detail::PlayerRuntime *runtime, const tTJSVariant &project,
            const ttstr &chara, const ttstr &name,
            ResourceManager &resourceManager) {
            const auto motionRaw = detail::narrow(name);
            const auto charaRaw = detail::narrow(chara);
            if(!runtime || name.IsEmpty()) {
                return nullptr;
            }
            if(auto local = projectSnapshot(*runtime, project);
               local && local->compiled->findRequestedClip(charaRaw, motionRaw)) {
                return local;
            }
            std::shared_ptr<detail::MotionSnapshot> snapshot;
            if(!charaRaw.empty() &&
               motionRaw.find('/') == std::string::npos &&
               motionRaw.find('\\') == std::string::npos) {
                const auto fullPath =
                    ttstr{ "motion/" + charaRaw + "/" + motionRaw };
                snapshot =
                    resolveMotion(*runtime, fullPath, &resourceManager);
                if(snapshot) {
                    cacheMotion(*runtime, motionRaw,
                                detail::narrow(fullPath), snapshot);
                }
            }
            if(!snapshot) {
                snapshot = resolveMotion(*runtime, name, &resourceManager);
            }
            return snapshot;
        }

        // Prime timeline states when none exist yet, then start the
        // requested timeline when it is authored. Settles the playing
        // flag to the real playing-timeline state.
        void startRequestedTimeline(Player &player,
                                    detail::PlayerRuntime &runtime,
                                    const ttstr &name, int playFlags) {
            if(runtime.activeMotion && runtime.timelines.empty()) {
                detail::primeTimelineStates(runtime.timelines,
                                            *runtime.activeMotion);
            }
            if(runtime.activeMotion && !runtime.timelines.empty()) {
                // Start the requested label only when it exists among
                // authored timelines. A base clip name starts no timeline;
                // pose timelines are driven explicitly by script.
                const auto requestedKey = detail::narrow(name);
                if(!requestedKey.empty() &&
                   runtime.timelines.find(requestedKey) !=
                       runtime.timelines.end()) {
                    player.playTimeline(name, playFlags);
                }
                // Emote-mode init paths set the playing flag
                // unconditionally; settle it so the game property is
                // false at idle and true while a pose timeline runs.
                player.setAllplaying(
                    !runtime.playingTimelineLabels.empty());
            }
        }

        // One-line diagnostic for the m2logo clip. Read-only.
        void traceSnapClipIfNeeded(const detail::PlayerRuntime &runtime,
                                   const ttstr &motionKey,
                                   std::string_view clipLabel) {
            if(runtime.activeMotion &&
               detail::logoSnapshotMarkEnabledForPath(
                   runtime.activeMotion->path) &&
               runtime.activeMotion->path.find("m2logo.mtn") !=
                   std::string::npos) {
                std::fprintf(stderr,
                             "SNAPCLIP motion=%s motionKey=%s clipLabel=%.*s "
                             "playing=%s clipCount=%zu\n",
                             runtime.activeMotion->path.c_str(),
                             detail::narrow(motionKey).c_str(),
                             clipLabel.empty() ? 6 : static_cast<int>(clipLabel.size()),
                             clipLabel.empty() ? "<none>" : clipLabel.data(),
                             runtime.playingTimelineLabels.empty()
                                 ? "<none>"
                                 : runtime.playingTimelineLabels.front().c_str(),
                             runtime.activeMotion->compiled->clips().size());
            }
        }

        // Per-node diagnostic for the logo chain trace. Read-only.
        void traceLogoBuiltNodes(const std::string &motionPath,
                                 double evalTime,
                                 std::string_view clipLabel,
                                 const detail::PlayerRuntime &runtime) {
            detail::logoChainTraceLogf(
                motionPath, "buildNodeTree", "Player::buildNodeTree",
                evalTime, "clipLabel={} nodeCount={}",
                clipLabel.empty() ? std::string_view("<root>") : clipLabel,
                runtime.nodes.size());
            for(const auto &node : runtime.nodes) {
                detail::logoChainTraceLogf(
                    motionPath, "buildNodeTree.node", "Player::buildNodeTree",
                    evalTime,
                    "nodeIndex={} label={} type={} parent={} hasSource={} "
                    "meshType={} inheritFlags=0x{:x} parameterizeIndex={} "
                    "objTriPriority={} parentClipIndex={} stencilType={}",
                    node.index,
                    node.layerName.empty() ? std::string_view("<root>")
                                           : node.layerName,
                    node.nodeType, node.parentIndex, node.hasSource ? 1 : 0,
                    node.meshType, node.inheritFlags, node.parameterizeIndex,
                    node.objTriPriority, node.parentClipIndex, node.stencilType);
            }
        }

    } // namespace

    // Resolve and load a motion by label. PlayFlagForce reloads an already
    // active motion; PlayFlagStealth stores the motion name without loading.
    void Player::onFindMotion(ttstr name, int flags) {
        // PlayFlagStealth (0x10): store as stealth motion without loading.
        if((flags & PlayFlagStealth) && _project.Type() == tvtVoid) {
            _stealthMotion = name;
            return;
        }

        // Reload only when force/as-can is set or the requested motion key
        // differs from the stored key.
        if(_runtime && _runtime->activeMotion && _motionKey == name &&
           (flags & (PlayFlagForce | PlayFlagAsCan)) == 0) {
            return;
        }

        // PlayFlagForce (0x01): force reload even if same motion is loaded.
        if((flags & PlayFlagForce) && _motionKey == name) {
            _motionKey =
                ttstr(); // clear to bypass same-motion guard in findMotion
        }

        // Store the requested motion key before loading so nested motion
        // players do not collapse back to the module's primary clip ordering.
        _motionKey = name;

        // Resolve motion using the current chara first
        // ("motion/<chara>/<motion>"), then fall back to the raw name.
        auto snapshot = resolveRequestedSnapshot(
            _runtime.get(), _project, _chara, name, _resourceManagerNative);

        if(snapshot) {
            activateMotion(*_runtime, snapshot);
            _motionKey = name;
            _project = snapshot->moduleValue;
            syncVariableKeysFromActiveMotion();
            initNonEmoteMotion(static_cast<std::uint32_t>(flags));
        }

        // Prime timelines and start playback when the requested label
        // matches an authored timeline.
        startRequestedTimeline(*this, *_runtime, name,
                               flags & ~PlayFlagStealth);

        // Consume any pending stealth motion.
        if(!_stealthMotion.IsEmpty()) {
            _stealthChara = _chara;
            _stealthMotion = ttstr();
        }
    }

    void Player::resetNodeTreeForBuild() {
        if(!_runtime) {
            return;
        }
        detail::ensureRootNode(*_runtime);
        for(size_t i = 1; i < _runtime->nodes.size(); ++i) {
            auto &node = _runtime->nodes[i];
            _resourceManagerNative.releaseLayerId(node.layerId1);
            _resourceManagerNative.releaseLayerId(node.layerId2);
        }
        detail::resetNodeTreeKeepRoot(*_runtime);
    }

    void Player::inheritChildPlayerState(detail::MotionNode &node) {
        if(auto *child = node.getChildPlayer()) {
            child->_resourceManagerNative = _resourceManagerNative;
            child->inheritRandomFrom(*this);
            child->_project = _project.Type() == tvtObject
                ? _project
                : (_runtime && _runtime->activeMotion
                       ? _runtime->activeMotion->moduleValue
                       : tTJSVariant{});
            if(child->_runtime) {
                if(_runtime) {
                    child->_runtime->inheritedProject =
                        projectSnapshot(*_runtime, child->_project);
                }
                detail::ensureRootNode(*child->_runtime);
                auto &root = child->_runtime->nodes.front();
                root.coordinateMode = node.coordinateMode;
                for(int i = 0; i < 4; ++i) {
                    root.transformOrder[i] = node.transformOrder[i];
                }
                root.delta.dirty = true;
            }
        }
    }

    // Build the node tree synchronously for the active motion. No-op when no
    // motion is loaded.
    void Player::buildNodeTree() {
        if(!_runtime || !_runtime->activeMotion) {
            return;
        }

        resetNodeTreeForBuild();

        const auto &compiled = *_runtime->activeMotion->compiled;
        const auto &clip =
            _runtime->activeClip ? *_runtime->activeClip : detail::kNoClipRecord;
        const auto clipLabel = compiled.string(clip.label);

        traceSnapClipIfNeeded(*_runtime, _motionKey, clipLabel);

        detail::buildNodeTree(*_runtime, compiled, clip,
                              &_resourceManagerNative, this, _completionType);

        if(!_runtime->nodes.empty()) {
            auto &root = _runtime->nodes[0];
            // Apply pending root delta transforms (flipX, pos, scale, angle).
            root.delta.flipX = _rootFlipX;
            if(_hasPendingRootPos) {
                root.delta.posX = _pendingRootX;
                root.delta.posY = _pendingRootY;
            }
            if(_emoteScaleState.value > 0.0) {
                root.delta.scaleX = _emoteScaleState.value;
                root.delta.scaleY = _emoteScaleState.value;
            }
            if(_emoteRotState.value != 0.0) {
                root.delta.angle = _emoteRotState.value;
            }
            root.delta.dirty = true;
        }

        if(detail::logoChainTraceEnabled(_runtime->activeMotion)) {
            traceLogoBuiltNodes(_runtime->activeMotion->path,
                                _clampedEvalTime, clipLabel, *_runtime);
        }
    }

} // namespace motion
