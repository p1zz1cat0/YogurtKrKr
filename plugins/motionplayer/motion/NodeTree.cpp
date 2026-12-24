// Bind a compiled clip to the persistent nodes of a Player.

#include "NodeTree.h"
#include "MotionNode.h"
#include "RuntimeSupport.h"
#include "../player/Player.h"

namespace motion::detail {

    // Mask-label search. Friended in Player.h so that it can reach the runtimes
    // of child and ancestor Players.
    PlayerRuntime *findMaskRuntimeInChildren(PlayerRuntime &runtime,
                                             std::string_view label);
    PlayerRuntime *findMaskRuntimeInAncestors(const Player *ownerPlayer,
                                              std::string_view label);

    namespace {

        // Nodes without their own axis use the default axis of the clip. An
        // axis outside of the table gives a null entry, which hides the node.
        void bindParameter(MotionNode &node, const PlayerRuntime &runtime) {
            if(node.parameterizeIndex < 0) {
                node.parameterizeIndex = runtime.defaultParameterAxis;
            }
            if(node.parameterizeIndex < 0) {
                node.parameterEntry = &kNoParameter;
                return;
            }
            const auto axis = static_cast<std::size_t>(node.parameterizeIndex);
            node.parameterEntry = axis < runtime.parameterEntries.size()
                ? &runtime.parameterEntries[axis]
                : nullptr;
        }

        void createPayloads(MotionNode &node, const CompiledMotion &motion,
                            const ClipRecord &clip,
                            const NodeRecord &record,
                            ResourceManager *resourceManager, Player *ownerPlayer,
                            int parentCompletionType) {
            if(node.nodeType == 3) {
                // A nested motion renders as an independent item when the
                // owner has a completion type.
                if(parentCompletionType != 0) {
                    node.stencilType &= ~4;
                }
                // The TJS adaptor is created when a script asks for it.
                node.setChildPlayer(new Player(
                    resourceManager ? *resourceManager : ResourceManager{},
                    ownerPlayer));
                if(ownerPlayer) {
                    ownerPlayer->inheritChildPlayerState(node);
                }
            } else if(const auto *settings =
                          motion.nodeParticleSettings(clip, record)) {
                static_cast<ParticleSettingsRecord &>(
                    node.ensureParticlePayload()) = *settings;
            }
        }

        // Resolve a mask within this clip directly through `motion` and `clip`
        // so direct buildNodeTree callers do not need runtime.nodeMotion set.
        // Cross-Player masks (mask.node < 0) search children, then ancestors.
        void resolveStencilMasks(MotionNode &node, PlayerRuntime &runtime,
                                 const Player *ownerPlayer,
                                 const CompiledMotion &motion,
                                 const ClipRecord &clip) {
            if((node.stencilType & 4) == 0 || node.index <= 0) {
                return;
            }
            const auto clipNodes = motion.clipNodes(clip);
            const auto &record = clipNodes[static_cast<std::size_t>(node.index)];
            for(const auto &mask : motion.nodeMasks(record)) {
                PlayerRuntime *owner = nullptr;
                MotionNode *target = nullptr;
                if(mask.node >= 0) {
                    const auto index = static_cast<std::size_t>(mask.node);
                    owner = &runtime;
                    target = index < runtime.nodes.size()
                        ? &runtime.nodes[index]
                        : nullptr;
                } else {
                    const auto label = motion.string(mask.label);
                    owner = findMaskRuntimeInChildren(runtime, label);
                    if(!owner) {
                        owner = findMaskRuntimeInAncestors(ownerPlayer, label);
                    }
                    target = owner ? owner->findNode(label) : nullptr;
                }
                if(target && (target->nodeType == 0 || target->nodeType == 3)) {
                    target->stencilCompositeMaskReferenced = true;
                    node.stencilCompositeMaskNodeIndices.push_back(
                        target->index);
                    node.stencilCompositeMaskOwners.push_back(
                        { target->index, owner });
                }
            }
        }

    } // anonymous namespace

    // Depth-first in node order. A child is checked before its own children.
    PlayerRuntime *findMaskRuntimeInChildren(PlayerRuntime &runtime,
                                             std::string_view label) {
        for(const auto &node : runtime.nodes) {
            const auto *child =
                node.nodeType == 3 ? node.getChildPlayer() : nullptr;
            if(!child || !child->_runtime) {
                continue;
            }
            if(child->_runtime->findNode(label)) {
                return child->_runtime.get();
            }
            if(auto *found =
                   findMaskRuntimeInChildren(*child->_runtime, label)) {
                return found;
            }
        }
        return nullptr;
    }

    PlayerRuntime *findMaskRuntimeInAncestors(const Player *ownerPlayer,
                                              std::string_view label) {
        for(const auto *player = ownerPlayer; player;
            player = player->parentPlayer()) {
            if(player->_runtime && player->_runtime->findNode(label)) {
                return player->_runtime.get();
            }
        }
        return nullptr;
    }

    void buildNodeTree(PlayerRuntime &runtime, const CompiledMotion &motion,
                       const ClipRecord &clip,
                       ResourceManager *resourceManager, Player *ownerPlayer,
                       int parentCompletionType) {
        ensureRootNode(runtime);
        runtime.nodeClip = &clip;
        // Clips with a parameter table are parts of an E-mote character.
        const bool emoteLike =
            isEmoteLikeMotion(runtime) || !runtime.parameterEntries.empty();
        const auto clipNodes = motion.clipNodes(clip);
        for(std::size_t i = 1; i < clipNodes.size(); ++i) {
            auto &node = runtime.nodes.emplace_back(motion, clip, i);
            if(resourceManager) {
                node.layerId1 = resourceManager->requireLayerId();
                node.layerId2 = resourceManager->requireLayerId();
            }
            // E-mote layers with a source image must stay drawable.
            if(emoteLike && node.hasSource && node.stencilTypeBase == 0) {
                node.stencilTypeBase = node.stencilType = 1;
            }
            bindParameter(node, runtime);
            createPayloads(node, motion, clip, clipNodes[i], resourceManager,
                           ownerPlayer, parentCompletionType);
        }
        for(auto &node : runtime.nodes) {
            resolveStencilMasks(node, runtime, ownerPlayer, motion, clip);
        }
    }

} // namespace motion::detail
