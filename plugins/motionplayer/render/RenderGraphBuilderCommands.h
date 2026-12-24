#pragma once
#include "RenderGraphBuilderEntries.h"
#include <climits>
#include <unordered_set>

namespace motion::render::builder {
    inline void appendUniqueCommand(std::vector<CommandId> &list,
                                    CommandId value) {
        if(std::find(list.begin(), list.end(), value) == list.end()) {
            list.push_back(value);
        }
    }

    class CommandBuilder {
        struct CommandBuildMeta {
            std::size_t entryIndex = 0;
            std::vector<std::pair<int, const void *>> authoredMaskInputs;
        };

        RenderGraph &graph;
        const std::vector<BuildEntry> &entries;
        std::size_t cmdCount = 0;
        std::vector<CommandBuildMeta> cmdMeta;
        std::unordered_map<std::size_t, std::size_t> cmdIndexByEntry;
        // Scoped and flat command lookup tables. Scoped lookups take priority
        // so duplicate node indices across nested Players do not collide.
        std::unordered_map<int, std::size_t> cmdIndexByFlatNode;
        std::unordered_map<RuntimeNodeKey, std::size_t, RuntimeNodeKeyHash>
            cmdIndexByScopedNode;

    public:
        CommandBuilder(RenderGraph &output,
                       const std::vector<BuildEntry> &items) :
            graph(output), entries(items) {}

        void build(detail::PlayerRuntime &runtime, SourceMode mode) {
            emitCommands();
            if(!cmdCount)
                return;
            indexCommands();
            attachGroups();
            attachModifiers();
            attachMasks();
            projectEdges();
            propagateBounds();
            linkParents();
            resolveSources(runtime, mode);
            dumpCommands();
        }

    private:
        // sbec:section BEGIN Emit Render Commands
        void emitCommands() {
            cmdMeta.reserve(entries.size());
            cmdIndexByEntry.reserve(entries.size());

            for(std::size_t ei = 0; ei < entries.size(); ++ei) {
                const auto &entry = entries[ei];
                if(!entry.drawFlag || entry.skipByType ||
                   (graph.frame.preview && entry.previewOnlySkip) ||
                   (entry.opacity <= 0 && !entry.stencilMaskReferenced)) {
                    continue;
                }
                if(!entry.hasValidClip) {
                    const bool authorMaskedGroup = entry.groupOnly &&
                        !entry.stencilMaskNodeIndices.empty();
                    const bool maskWrapperRoot =
                        entry.groupOnly && entry.stencilMaskReferenced;
                    if(!authorMaskedGroup && !maskWrapperRoot) {
                        continue;
                    }
                }

                RenderCommand cmd = makeCommand(entry);
                CommandBuildMeta meta;
                meta.entryIndex = ei;
                meta.authoredMaskInputs = entry.scopedStencilMaskInputs;
                if(meta.authoredMaskInputs.empty()) {
                    for(const int maskNodeIndex :
                        entry.stencilMaskNodeIndices) {
                        meta.authoredMaskInputs.push_back(
                            { maskNodeIndex, nullptr });
                    }
                }

                const std::size_t ci = graph.commands.size();
                graph.addCommand(std::move(cmd));
                cmdMeta.push_back(std::move(meta));
                cmdIndexByEntry.emplace(ei, ci);
            }
            cmdCount = graph.commands.size();
        }

        RenderCommand makeCommand(const BuildEntry &entry) {
            RenderCommand cmd;
            cmd.scopedNode = { entry.scopeId, NodeId{ entry.scopedNodeIndex } };
            cmd.flatNodeIndex = entry.flatNodeIndex;
            cmd.label = entry.label;
            cmd.clipRect = entry.clipRect;
            cmd.hasValidClip = entry.hasValidClip;
            cmd.paintBox = { entry.paintBox[0], entry.paintBox[1],
                             entry.paintBox[2], entry.paintBox[3] };
            cmd.viewport = { entry.viewport[0], entry.viewport[1],
                             entry.viewport[2], entry.viewport[3] };
            cmd.hasViewport = entry.hasViewport;
            cmd.requiresLocalClip = cmd.computeRequiresLocalClip();
            cmd.meshType = static_cast<MeshType>(entry.meshType);
            cmd.meshDivX = entry.meshDivX;
            cmd.meshDivY = entry.meshDivY;
            cmd.blendMode = entry.blendMode;
            cmd.opacity = entry.opacity;
            cmd.packedColors = entry.packedColors;
            cmd.compositeFlags = entry.compositeFlags;
            cmd.groupOnly = entry.groupOnly;
            cmd.hasOwnSource = entry.hasOwnSource;
            cmd.skipDraw = entry.skipByType || entry.suppressRender;
            cmd.previewOnlySkip = entry.previewOnlySkip;

            cmd.worldQuad = appendQuad(entry.worldCorners);
            if(entry.hasValidClip)
                cmd.localQuad = appendQuad(entry.localCorners);
            cmd.worldMesh = appendMesh(entry.worldMeshPoints);
            cmd.localMesh = appendMesh(entry.localMeshPoints);
            return cmd;
        }

        PointSlice appendQuad(const std::array<float, 8> &coords) {
            std::array<Point2f, 4> points{};
            for(std::size_t i = 0; i < points.size(); ++i) {
                points[i] = { coords[2 * i], coords[2 * i + 1] };
            }
            return graph.appendQuad(points);
        }

        PointSlice appendMesh(const std::vector<float> &coords) {
            if(coords.empty())
                return {};
            std::vector<Point2f> points;
            points.reserve(coords.size() / 2);
            for(std::size_t i = 0; i + 1 < coords.size(); i += 2) {
                points.push_back({ coords[i], coords[i + 1] });
            }
            return graph.appendPoints(points.data(), points.size());
        }
        // sbec:section END Emit Render Commands

        // sbec:section BEGIN Resolve Scoped Commands
        void indexCommands() {
            cmdIndexByFlatNode.reserve(cmdCount);
            cmdIndexByScopedNode.reserve(cmdCount);
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                const auto &entry = entries[cmdMeta[ci].entryIndex];
                cmdIndexByFlatNode.emplace(entry.flatNodeIndex, ci);
                if(entry.ownerRuntime && entry.scopedNodeIndex >= 0) {
                    cmdIndexByScopedNode.emplace(
                        RuntimeNodeKey{ entry.ownerRuntime,
                                        entry.scopedNodeIndex },
                        ci);
                }
            }
        }

        std::size_t findCommandIndex(const detail::PlayerRuntime *scopeRuntime,
                                     int scopedNodeIndex,
                                     int flatNodeIndex) const {
            if(scopeRuntime && scopedNodeIndex >= 0) {
                const auto it = cmdIndexByScopedNode.find(
                    RuntimeNodeKey{ scopeRuntime, scopedNodeIndex });
                if(it != cmdIndexByScopedNode.end()) {
                    return it->second;
                }
            }
            const auto flatIt = cmdIndexByFlatNode.find(flatNodeIndex);
            return flatIt == cmdIndexByFlatNode.end() ? cmdCount
                                                      : flatIt->second;
        }

        std::size_t findNearestAncestorCommandIndex(
            const detail::PlayerRuntime *scopeRuntime, int scopedNodeIndex,
            int flatNodeIndex, const std::vector<OuterAncestorRef> &outerChain,
            std::unordered_set<RuntimeNodeKey, RuntimeNodeKeyHash>
                &visitedScopedNodes) const;

        void attachGroups() {
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                const auto &entry = entries[cmdMeta[ci].entryIndex];
                int ancestorFlatNode = entry.visibleAncestorIndex;
                const detail::PlayerRuntime *ancestorScope =
                    entry.parentScopeRuntime;
                int ancestorScopedNode = entry.scopedParentNodeIndex;
                const auto *ancestorOuterChain = &entry.outerAncestorChain;

                std::unordered_set<std::size_t> visitedAncestorCmds;
                std::unordered_set<RuntimeNodeKey, RuntimeNodeKeyHash>
                    visitedScopedAncestors;
                while(ancestorFlatNode >= 0 ||
                      (ancestorScope != nullptr && ancestorScopedNode >= 0)) {
                    const std::size_t ancestorCi =
                        findNearestAncestorCommandIndex(
                            ancestorScope, ancestorScopedNode, ancestorFlatNode,
                            *ancestorOuterChain, visitedScopedAncestors);
                    if(ancestorCi >= cmdCount ||
                       !visitedAncestorCmds.insert(ancestorCi).second) {
                        break;
                    }
                    auto &ancestorCmd = graph.commands[ancestorCi];
                    if(ancestorCmd.groupOnly) {
                        const bool isStandaloneAlphaModifier =
                            cmdMeta[ancestorCi].authoredMaskInputs.empty() &&
                            (ancestorCmd.compositeFlags & 7) == 6;
                        if(!cmdMeta[ancestorCi].authoredMaskInputs.empty() ||
                           isStandaloneAlphaModifier) {
                            appendUniqueCommand(
                                ancestorCmd.children,
                                CommandId{ static_cast<std::uint32_t>(ci) });
                        }
                        break;
                    }
                    const auto &ancestorEntry =
                        entries[cmdMeta[ancestorCi].entryIndex];
                    if(ancestorEntry.visibleAncestorIndex == ancestorFlatNode &&
                       ancestorEntry.parentScopeRuntime == ancestorScope &&
                       ancestorEntry.scopedParentNodeIndex ==
                           ancestorScopedNode) {
                        break;
                    }
                    ancestorFlatNode = ancestorEntry.visibleAncestorIndex;
                    ancestorScope = ancestorEntry.parentScopeRuntime;
                    ancestorScopedNode = ancestorEntry.scopedParentNodeIndex;
                    ancestorOuterChain = &ancestorEntry.outerAncestorChain;
                }
            }
        }

        void attachModifiers() {
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                const auto &modifierCmd = graph.commands[ci];
                const auto &modifierEntry = entries[cmdMeta[ci].entryIndex];
                if(!modifierCmd.groupOnly ||
                   !cmdMeta[ci].authoredMaskInputs.empty() ||
                   (modifierCmd.compositeFlags & 7) != 6 ||
                   modifierEntry.visibleAncestorIndex < 0) {
                    continue;
                }
                std::unordered_set<RuntimeNodeKey, RuntimeNodeKeyHash>
                    visitedScopes;
                const std::size_t parentCi = findNearestAncestorCommandIndex(
                    modifierEntry.parentScopeRuntime,
                    modifierEntry.scopedParentNodeIndex,
                    modifierEntry.visibleAncestorIndex,
                    modifierEntry.outerAncestorChain, visitedScopes);
                if(parentCi >= cmdCount || parentCi == ci) {
                    continue;
                }
                appendUniqueCommand(
                    graph.commands[parentCi].stencilModifierInputs,
                    CommandId{ static_cast<std::uint32_t>(ci) });
            }
        }

        bool appendFirstWrapperSubtreeMaskInput(
            const detail::PlayerRuntime *ownerScope,
            const std::unordered_set<int> &subtreeNodes,
            std::size_t selfIndex);
        void attachWrapperChildren(
            const detail::PlayerRuntime *ownerScope, int scopedNodeIndex,
            std::size_t selfIndex, int wrapperParentIndex,
            const std::unordered_set<int> &subtreeNodes);
        void attachWrapperMask(const detail::PlayerRuntime *ownerScope,
                               int scopedNodeIndex, std::size_t selfIndex,
                               bool useChildren);
        void attachMasks();
        // sbec:section END Resolve Scoped Commands

        // sbec:section BEGIN Finalize Command Edges
        void projectEdges() {
            // Project native aggregation edges into command children / masks.
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                auto &cmd = graph.commands[ci];
                const auto &entry = entries[cmdMeta[ci].entryIndex];
                auto projectEdge = [&](std::size_t relatedEntryIdx,
                                       bool maskEdge) {
                    const auto it = cmdIndexByEntry.find(relatedEntryIdx);
                    if(it == cmdIndexByEntry.end() || it->second == ci) {
                        return;
                    }
                    auto &list =
                        maskEdge ? cmd.stencilMaskInputs : cmd.children;
                    appendUniqueCommand(
                        list,
                        CommandId{ static_cast<std::uint32_t>(it->second) });
                };
                for(const std::size_t childEntryIdx : entry.preparedChildren) {
                    projectEdge(childEntryIdx, false);
                }
                for(const std::size_t maskEntryIdx :
                    entry.preparedStencilMasks) {
                    projectEdge(maskEntryIdx, true);
                }
            }
        }

        void propagateBounds() {
            // Two-round union bounding-box propagation for scope-split type-12
            // stencil groups and mask wrapper roots.
            for(int round = 0; round < 2; ++round) {
                for(auto &cmd : graph.commands) {
                    if(cmd.hasValidClip || !cmd.groupOnly) {
                        continue;
                    }
                    std::int32_t unionLeft = INT_MAX;
                    std::int32_t unionTop = INT_MAX;
                    std::int32_t unionRight = INT_MIN;
                    std::int32_t unionBottom = INT_MIN;
                    auto absorb = [&](CommandId sourceCmdId) {
                        const auto *srcCmd = graph.command(sourceCmdId);
                        if(!srcCmd || !srcCmd->hasValidClip) {
                            return;
                        }
                        unionLeft = std::min(unionLeft, srcCmd->clipRect.left);
                        unionTop = std::min(unionTop, srcCmd->clipRect.top);
                        unionRight =
                            std::max(unionRight, srcCmd->clipRect.right);
                        unionBottom =
                            std::max(unionBottom, srcCmd->clipRect.bottom);
                    };
                    for(const CommandId maskId : cmd.stencilMaskInputs) {
                        absorb(maskId);
                    }
                    for(const CommandId childId : cmd.children) {
                        absorb(childId);
                    }
                    if(unionLeft >= unionRight || unionTop >= unionBottom) {
                        continue;
                    }
                    cmd.clipRect = { unionLeft, unionTop, unionRight,
                                     unionBottom };
                    cmd.paintBox = { static_cast<float>(unionLeft),
                                     static_cast<float>(unionTop),
                                     static_cast<float>(unionRight),
                                     static_cast<float>(unionBottom) };
                    const std::array<Point2f, 4> unionQuad = { {
                        { static_cast<float>(unionLeft),
                          static_cast<float>(unionTop) },
                        { static_cast<float>(unionRight),
                          static_cast<float>(unionTop) },
                        { static_cast<float>(unionRight),
                          static_cast<float>(unionBottom) },
                        { static_cast<float>(unionLeft),
                          static_cast<float>(unionBottom) },
                    } };
                    cmd.worldQuad = graph.appendQuad(unionQuad);
                    cmd.hasValidClip = true;
                }
            }
        }

        void linkParents() {
            // Resolve parent CommandId links on children and mask inputs.
            // Mask inputs receive parent links so they materialize buffered
            // surfaces for mask sampling, while RenderExecutor never marks them
            // consumed so they still draw visibly in the main pass.
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                const auto &cmd = graph.commands[ci];
                if(cmd.isPassThroughGroup())
                    continue;
                const CommandId groupId{ static_cast<std::uint32_t>(ci) };
                for(const auto *links :
                    { &cmd.children, &cmd.stencilMaskInputs }) {
                    for(const CommandId id : *links) {
                        if(auto *child = graph.command(id);
                           child && !child->parent.valid())
                            child->parent = groupId;
                    }
                }
            }
        }
        // sbec:section END Finalize Command Edges

        void resolveSources(detail::PlayerRuntime &runtime, SourceMode mode);
        void dumpCommands() const;
    };
} // namespace motion::render::builder
