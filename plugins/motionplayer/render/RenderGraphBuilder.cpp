// RenderGraphBuilder.cpp — direct MotionNode tree to RenderGraph translation
#include "RenderGraphBuilder.h"

#include "../emote/EmoteCompatInternal.h"
#include "../player/PlayerInternal.h"
#include "../psb/SourceCache.h"
#include "LayerBitmapIntf.h"
#include "RenderManager.h"
#include "RenderGraphBuilderCommands.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace motion {

    // sbec:section BEGIN Calculate Player Bounds
    namespace {

        // Detect parent/child Player cycles while walking nested motions.
        thread_local std::unordered_set<Player *> gActiveBuildPlayers;

        class BuildPlayerScope {
        public:
            explicit BuildPlayerScope(Player *player) : _player(player) {
                if(_player) {
                    _active = gActiveBuildPlayers.insert(_player).second;
                }
            }
            ~BuildPlayerScope() {
                if(_player && _active) {
                    gActiveBuildPlayers.erase(_player);
                }
            }
            BuildPlayerScope(const BuildPlayerScope &) = delete;
            BuildPlayerScope &operator=(const BuildPlayerScope &) = delete;
            bool active() const noexcept { return _active; }

        private:
            Player *_player = nullptr;
            bool _active = false;
        };

        inline std::array<std::uint32_t, 4>
        copyPackedColorsFromBytes(const std::uint8_t (&colorBytes)[16]) {
            std::array<std::uint32_t, 4> packedColors{};
            std::memcpy(packedColors.data(), colorBytes,
                        sizeof(std::uint32_t) * packedColors.size());
            return packedColors;
        }

        // Merge one box into the running bounds. Empty boxes are ignored.
        void mergeBoundValues(double &minX, double &minY, double &maxX,
                              double &maxY, bool &haveBounds, double inMinX,
                              double inMinY, double inMaxX, double inMaxY) {
            if(inMinX > inMaxX || inMinY > inMaxY) {
                return;
            }
            if(!haveBounds) {
                minX = inMinX;
                minY = inMinY;
                maxX = inMaxX;
                maxY = inMaxY;
                haveBounds = true;
                return;
            }
            minX = std::min(minX, inMinX);
            minY = std::min(minY, inMinY);
            maxX = std::max(maxX, inMaxX);
            maxY = std::max(maxY, inMaxY);
        }

        void extendPointBounds(double &minX, double &minY, double &maxX,
                               double &maxY, bool &haveBounds, double x,
                               double y) {
            if(!haveBounds) {
                minX = maxX = x;
                minY = maxY = y;
                haveBounds = true;
                return;
            }
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
        }

        // Collect the points that define one node's bounds.
        void collectNodePointBounds(const detail::MotionNode &node,
                                    double &minX, double &minY, double &maxX,
                                    double &maxY, bool &haveBounds) {
            if(!node.meshRenderPoints.empty()) {
                for(std::size_t pi = 0;
                    pi + 1 < node.meshRenderPoints.size(); pi += 2) {
                    extendPointBounds(minX, minY, maxX, maxY, haveBounds,
                                      node.meshRenderPoints[pi],
                                      node.meshRenderPoints[pi + 1]);
                }
            } else if(node.clipW > 0.0 || node.clipH > 0.0) {
                for(int ci = 0; ci < 4; ++ci) {
                    extendPointBounds(minX, minY, maxX, maxY, haveBounds,
                                      node.vertices[ci * 2],
                                      node.vertices[ci * 2 + 1]);
                }
            } else {
                extendPointBounds(minX, minY, maxX, maxY, haveBounds,
                                  node.vertexPosX, node.vertexPosY);
            }
        }

        // Reset one node's bounds, then merge it when the node joins bounds.
        void calcSingleNodeBounds(detail::MotionNode &node, int visBitmask,
                                  double &boundsMinX, double &boundsMinY,
                                  double &boundsMaxX, double &boundsMaxY,
                                  bool &haveBounds) {
            node.bounds[0] = 1.0f;
            node.bounds[1] = 1.0f;
            node.bounds[2] = -1.0f;
            node.bounds[3] = -1.0f;

            if(((1 << node.nodeType) & visBitmask) == 0 ||
               !node.participatesInBounds || !node.hasSource) {
                return;
            }

            bool haveNodeBounds = false;
            double minX = 0.0;
            double minY = 0.0;
            double maxX = 0.0;
            double maxY = 0.0;
            collectNodePointBounds(node, minX, minY, maxX, maxY,
                                   haveNodeBounds);
            if(!haveNodeBounds) {
                return;
            }

            node.bounds[0] = static_cast<float>(std::floor(minX));
            node.bounds[1] = static_cast<float>(std::floor(minY));
            node.bounds[2] = static_cast<float>(std::ceil(maxX));
            node.bounds[3] = static_cast<float>(std::ceil(maxY));
            mergeBoundValues(boundsMinX, boundsMinY, boundsMaxX, boundsMaxY,
                             haveBounds, node.bounds[0], node.bounds[1],
                             node.bounds[2], node.bounds[3]);
        }

        // Return the merged child Player, or null when it must be skipped.
        Player *mergedChildPlayer(const detail::PlayerRuntime &runtime,
                                  const detail::MotionNode &node,
                                  bool emoteLike) {
            if(emoteLike &&
               (!node.accumulated.visible ||
                !detail::shouldMergeEmoteBoundedChild(node.nodeType))) {
                return nullptr;
            }
            auto *child = node.getChildPlayer();
            if(!child || gActiveBuildPlayers.count(child) != 0) {
                return nullptr;
            }
            return child;
        }

        // Save the new bounds, or restore the last good bounds.
        void finishPlayerBounds(double &minX, double &minY, double &maxX,
                                double &maxY, bool haveBounds,
                                bool &hasLastGoodBounds, double &lastMinX,
                                double &lastMinY, double &lastMaxX,
                                double &lastMaxY) {
            if(!haveBounds) {
                if(hasLastGoodBounds) {
                    minX = lastMinX;
                    minY = lastMinY;
                    maxX = lastMaxX;
                    maxY = lastMaxY;
                } else {
                    minX = 0.0;
                    minY = 0.0;
                    maxX = 0.0;
                    maxY = 0.0;
                }
                return;
            }
            lastMinX = minX;
            lastMinY = minY;
            lastMaxX = maxX;
            lastMaxY = maxY;
            hasLastGoodBounds = true;
        }

    } // namespace

    void Player::calcBounds() {
        if(!_runtime || !_runtime->activeMotion) {
            _boundsMinX = 0.0;
            _boundsMinY = 0.0;
            _boundsMaxX = 0.0;
            _boundsMaxY = 0.0;
            _hasLastGoodBounds = false;
            return;
        }
        BuildPlayerScope selfScope(this);
        if(!selfScope.active()) {
            return;
        }

        _boundsMinX = 1e308;
        _boundsMinY = 1e308;
        _boundsMaxX = -1e308;
        _boundsMaxY = -1e308;

        bool haveBounds = false;
        const int visBitmaskCalc = _completionType ? 0x1449 : 0x1441;
        for(auto &node : _runtime->nodes) {
            calcSingleNodeBounds(node, visBitmaskCalc, _boundsMinX,
                                 _boundsMinY, _boundsMaxX, _boundsMaxY,
                                 haveBounds);
        }

        const bool emoteLike = detail::isEmoteLikeMotion(*_runtime);
        for(std::size_t ni = 1; ni < _runtime->nodes.size(); ++ni) {
            auto &node = _runtime->nodes[ni];
            if(node.nodeType == 3) {
                if(auto *child = mergedChildPlayer(*_runtime, node,
                                                    emoteLike)) {
                    child->calcBounds();
                    mergeBoundValues(_boundsMinX, _boundsMinY, _boundsMaxX,
                                     _boundsMaxY, haveBounds,
                                     child->_boundsMinX, child->_boundsMinY,
                                     child->_boundsMaxX, child->_boundsMaxY);
                }
            } else if(node.nodeType == 4 && !emoteLike) {
                const int particleCount = node.getParticleCount();
                for(int pi = 0; pi < particleCount; ++pi) {
                    if(auto *child = node.getParticleChild(pi)) {
                        child->calcBounds();
                        mergeBoundValues(_boundsMinX, _boundsMinY,
                                         _boundsMaxX, _boundsMaxY, haveBounds,
                                         child->_boundsMinX,
                                         child->_boundsMinY, child->_boundsMaxX,
                                         child->_boundsMaxY);
                    }
                }
            }
        }

        finishPlayerBounds(_boundsMinX, _boundsMinY, _boundsMaxX,
                           _boundsMaxY, haveBounds, _hasLastGoodBounds,
                           _lastGoodBoundsMinX, _lastGoodBoundsMinY,
                           _lastGoodBoundsMaxX, _lastGoodBoundsMaxY);
    }
    // sbec:section END Calculate Player Bounds

} // namespace motion

namespace motion::render {

    using namespace builder;
    using ScopeMap = std::unordered_map<const detail::PlayerRuntime *, ScopeId>;
    struct RenderGraphBuilder::BuildContext {
        Player &player;
        detail::PlayerRuntime &runtime;
        ScopeId localScopeId;
        DrawTransform transform;
        bool inheritedPriorDraw;
        RenderGraph &graph;
        ScopeMap &scopeByRuntime;
        std::vector<BuildEntry> &entries;
        const decltype(runtime.nodes) &nodes = runtime.nodes;
        const bool emoteLike = detail::isEmoteLikeMotion(runtime);
        // Include icon and mouth nodes for E-mote.
        const int bitmask = emoteLike ? 6153 : 6145;
        const bool preview = player._preview;
        int nextMergedNodeIndex = static_cast<int>(nodes.size());
        std::unordered_set<int> requiredGroupNodeIndices;

        // sbec:section BEGIN Collect Player Entries
        static void collectPlayerEntries(
            Player &player, const std::array<double, 6> &drawAffine,
            bool inheritedPriorDraw, RenderGraph &graph,
            ScopeMap &scopeByRuntime, std::vector<BuildEntry> &entries) {
            if(!player._runtime || !player._runtime->activeMotion) {
                return;
            }
            BuildPlayerScope selfScope(&player);
            if(!selfScope.active()) {
                return;
            }

            auto &runtime = *player._runtime;
            const auto *localRuntime = player._runtime.get();
            ScopeId localScopeId = ScopeId::invalid();
            if(const auto it = scopeByRuntime.find(localRuntime);
               it != scopeByRuntime.end()) {
                localScopeId = it->second;
            } else {
                const auto stableKey = static_cast<std::uint64_t>(
                    reinterpret_cast<std::uintptr_t>(localRuntime));
                localScopeId =
                    graph.addScope(stableKey, runtime.activeMotion->path);
                scopeByRuntime.emplace(localRuntime, localScopeId);
            }

            BuildContext ctx{ player,
                              runtime,
                              localScopeId,
                              { drawAffine },
                              inheritedPriorDraw,
                              graph,
                              scopeByRuntime,
                              entries };
            ctx.collect();
        }

        void collect() {
            for(auto &node : runtime.nodes) {
                node.drawnThisFrame = false;
            }

            findRequiredGroups();
            const auto drawOrder =
                runtime.nodeMotion && runtime.nodeClip
                ? runtime.nodeMotion->clipDrawOrder(*runtime.nodeClip)
                : std::span<const std::uint32_t>{};
            const bool useDrawOrder = drawOrder.size() == nodes.size();
            for(std::size_t orderIndex = 0; orderIndex < nodes.size();
                ++orderIndex) {
                const std::size_t i = useDrawOrder
                    ? static_cast<std::size_t>(drawOrder[orderIndex])
                    : orderIndex;

                collectNode(i);
            }
            propagateLocalBounds();
        }

        bool hasRenderableSource(const detail::MotionNode &node) const {
            if(!node.hasSource || node.interpolatedCache.source == 0) {
                return false;
            }
            if(!emoteLike) {
                return true;
            }
            const auto &source =
                runtime.sourceName(node.interpolatedCache.source);
            return source != "layout" && source != "clip" &&
                source.rfind("blank/", 0) != 0 &&
                source.rfind("motion/", 0) != 0;
        }

        const detail::MotionNode *tryGetLocalNode(int nodeIndex) const {
            if(nodeIndex < 0 ||
               static_cast<std::size_t>(nodeIndex) >= nodes.size()) {
                return nullptr;
            }
            return &nodes[static_cast<std::size_t>(nodeIndex)];
        }

        bool isRequiredGroupCandidate(const detail::MotionNode &node) const {
            if(!node.accumulated.active) {
                return false;
            }
            if(!node.forceVisible &&
               (((1 << node.nodeType) & bitmask) == 0)) {
                return false;
            }
            return hasRenderableSource(node);
        }

        bool hasOtherVisibleAncestor(const detail::MotionNode &node) const {
            return node.visibleAncestorIndex >= 0 &&
                node.visibleAncestorIndex != node.index &&
                tryGetLocalNode(node.visibleAncestorIndex) != nullptr;
        }

        void insertRequiredAncestorGroups(const detail::MotionNode &node) {
            int ancestorIndex = node.visibleAncestorIndex;
            for(int guard = 0; ancestorIndex >= 0 && guard < 256; ++guard) {
                const auto *ancestor = tryGetLocalNode(ancestorIndex);
                if(!ancestor)
                    break;
                if(ancestor->nodeType == 12 || ancestor->nodeType == 7)
                    requiredGroupNodeIndices.insert(ancestorIndex);
                if(ancestor->visibleAncestorIndex == ancestorIndex)
                    break;
                ancestorIndex = ancestor->visibleAncestorIndex;
            }
        }

        void findRequiredGroups() {
            for(std::size_t i = 0; i < nodes.size(); ++i) {
                const auto &node = nodes[i];
                if(!node.stencilCompositeMaskNodeIndices.empty()) {
                    requiredGroupNodeIndices.insert(static_cast<int>(i));
                }
                if(!isRequiredGroupCandidate(node)) {
                    continue;
                }
                if(hasOtherVisibleAncestor(node)) {
                    requiredGroupNodeIndices.insert(node.visibleAncestorIndex);
                }
                insertRequiredAncestorGroups(node);
            }
        }

        bool isMergedBoundedChild(const detail::MotionNode &node) const {
            return !preview && node.accumulated.visible &&
                detail::shouldMergeEmoteBoundedChild(node.nodeType);
        }

        void appendNonMergedChildEntries(const detail::MotionNode &node,
                                         bool mergedBoundedChild,
                                         int nodeIndex) {
            if(!preview && !emoteLike) {
                if(node.nodeType == 3 && !mergedBoundedChild) {
                    appendChildEntries(node.getChildPlayer(),
                                       node.priorDraw != 0, nodeIndex);
                } else if(node.nodeType == 4) {
                    const int particleCount = node.getParticleCount();
                    for(int pi = 0; pi < particleCount; ++pi) {
                        appendChildEntries(node.getParticleChild(pi),
                                           node.priorDraw != 0, nodeIndex);
                    }
                }
            }
        }

        void collectNode(std::size_t i) {
            const auto &node = nodes[i];

            // Merge bounded E-mote sub-players before checking wrapper
            // active state so nested head/face motions stay visible.
            const bool mergedBoundedChild = isMergedBoundedChild(node);
            if(mergedBoundedChild) {
                appendChildEntries(node.getChildPlayer(), node.priorDraw != 0,
                                   static_cast<int>(i));
            }
            if(!node.accumulated.active) {
                return;
            }
            appendNonMergedChildEntries(node, mergedBoundedChild,
                                        static_cast<int>(i));

            const bool hasOwnSource = hasRenderableSource(node);
            const bool needsGroupEntry =
                requiredGroupNodeIndices.find(static_cast<int>(i)) !=
                requiredGroupNodeIndices.end();
            const bool drawableType =
                node.forceVisible || ((1 << node.nodeType) & bitmask) != 0;
            if(!needsGroupEntry && (!drawableType || !hasOwnSource))
                return;
            const bool syntheticParentOnly = !hasOwnSource && !drawableType;
            BuildEntry entry = makeEntry(i, hasOwnSource, needsGroupEntry,
                                         syntheticParentOnly);
            setGeometry(entry, node, syntheticParentOnly);
            runtime.nodes[i].drawnThisFrame = true;
            entries.push_back(std::move(entry));
        }
        // sbec:section END Collect Player Entries

        // sbec:section BEGIN Merge Nested Players
        // Find the external ancestor that owns merged child entries.
        void findExternalAncestor(int parentNodeIndex,
                                  int &externalAncestorNodeIndex,
                                  bool &forceExternalAncestorForRoot) const {
            if(parentNodeIndex < 0 ||
               parentNodeIndex >= static_cast<int>(nodes.size())) {
                return;
            }
            const auto &parentNode =
                nodes[static_cast<std::size_t>(parentNodeIndex)];
            forceExternalAncestorForRoot = parentNode.meshCombineEnabled;
            int stencilCompositeAncestorIndex = -1;
            int ancestorIndex = parentNode.visibleAncestorIndex;
            for(int guard = 0; ancestorIndex >= 0 &&
                ancestorIndex < static_cast<int>(nodes.size()) &&
                guard < 256;
                ++guard) {
                const auto &ancestor =
                    nodes[static_cast<std::size_t>(ancestorIndex)];
                if(ancestor.nodeType == 12) {
                    stencilCompositeAncestorIndex = ancestorIndex;
                    break;
                }
                const int nextAncestorIndex = ancestor.visibleAncestorIndex;
                if(nextAncestorIndex == ancestorIndex) {
                    break;
                }
                ancestorIndex = nextAncestorIndex;
            }
            externalAncestorNodeIndex =
                parentNode.meshCombineEnabled
                    ? parentNodeIndex
                    : (stencilCompositeAncestorIndex >= 0
                           ? stencilCompositeAncestorIndex
                           : parentNode.visibleAncestorIndex);
        }

        void appendChildEntries(Player *child, bool nodePriorDraw,
                                int parentNodeIndex) {
            if(!child || !child->_runtime || !child->_runtime->activeMotion) {
                return;
            }
            if(gActiveBuildPlayers.count(child) != 0) {
                return;
            }
            std::vector<BuildEntry> childEntries;
            collectPlayerEntries(*child, transform.drawAffine,
                                 inheritedPriorDraw || nodePriorDraw, graph,
                                 scopeByRuntime, childEntries);
            if(childEntries.empty()) {
                return;
            }

            int externalAncestorNodeIndex = -1;
            bool forceExternalAncestorForRoot = false;
            findExternalAncestor(parentNodeIndex, externalAncestorNodeIndex,
                                 forceExternalAncestorForRoot);

            rebaseChildren(childEntries, nextMergedNodeIndex, &runtime,
                           externalAncestorNodeIndex,
                           forceExternalAncestorForRoot);
            entries.insert(entries.end(),
                           std::make_move_iterator(childEntries.begin()),
                           std::make_move_iterator(childEntries.end()));
        }
        // sbec:section END Merge Nested Players

        // sbec:section BEGIN Build Entry Geometry
        BuildEntry makeEntry(std::size_t i, bool hasOwnSource,
                             bool needsGroupEntry, bool syntheticParentOnly) {
            const auto &node = nodes[i];
            // Keep duplicate hair layers. They can draw on opposite sides of
            // facial features.
            BuildEntry entry;
            entry.nodeType = node.nodeType;
            entry.flatNodeIndex = static_cast<int>(i);
            entry.ownerRuntime = &runtime;
            entry.scopeId = localScopeId;
            entry.scopedNodeIndex = static_cast<int>(i);
            entry.label = node.layerName;
            entry.sourceMotion = runtime.activeMotion;
            entry.hasOwnSource = hasOwnSource;
            entry.groupOnly = !hasOwnSource && needsGroupEntry;
            entry.stencilMaskReferenced = node.stencilCompositeMaskReferenced;
            entry.stencilMaskNodeIndices = node.stencilCompositeMaskNodeIndices;
            entry.scopedStencilMaskInputs = node.stencilCompositeMaskOwners;

            if(hasOwnSource) {
                entry.sourceKey =
                    runtime.sourceName(node.interpolatedCache.source);
                entry.srcRef =
                    player.findSource(detail::widen(entry.sourceKey));
            }

            entry.drawFlag = node.drawFlag ||
                node.stencilCompositeMaskReferenced || needsGroupEntry;
            entry.suppressRender = node.suppressRender;
            const int skipTypeBitmask =
                emoteLike ? 6153 : (preview ? 1097 : 1089);
            entry.skipByType = ((skipTypeBitmask & (1 << node.nodeType)) == 0);
            entry.previewOnlySkip =
                !(inheritedPriorDraw || (node.priorDraw != 0));

            if(syntheticParentOnly) {
                entry.blendMode = 0;
                entry.paintBox = kInvalidPaintBox;
                entry.hasViewport = false;
                entry.visibleAncestorIndex = -1;
                if(node.nodeType == 12 && (node.stencilType & 4) != 0) {
                    entry.selfSeedChildList = true;
                }
            } else {
                entry.sortKey = node.accumulated.posZ;
                entry.blendMode = node.accumulated.blendMode;
                entry.packedColors = copyPackedColorsFromBytes(node.colorBytes);
                entry.opacity = node.accumulated.opacity;
                entry.compositeFlags = node.stencilType;
                entry.visibleAncestorIndex = node.visibleAncestorIndex;
                entry.meshType = node.meshRenderPoints.empty()
                    ? 0
                    : (node.meshType == 1 ? 1 : 2);
                entry.meshDivX = node.meshDivX;
                entry.meshDivY = node.meshDivY;
            }

            if(entry.visibleAncestorIndex >= 0) {
                entry.parentScopeRuntime = &runtime;
                entry.scopedParentNodeIndex = entry.visibleAncestorIndex;
            }
            return entry;
        }

        // Fill world geometry and the paint box from the node's source.
        void updateSourcePaintBox(BuildEntry &entry,
                                  const detail::MotionNode &node,
                                  bool &havePaintBox) const {
            const bool hasOwnSource = entry.hasOwnSource;
            if(hasOwnSource && node.clipW > 0.0 && node.clipH > 0.0) {
                transform.transformPoints(node.vertices, entry.worldCorners,
                                          havePaintBox, entry);
            }
            if(hasOwnSource && !node.meshRenderPoints.empty()) {
                entry.worldMeshPoints.resize(node.meshRenderPoints.size());
                transform.transformPoints(node.meshRenderPoints,
                                          entry.worldMeshPoints, havePaintBox,
                                          entry);
            }
            if(!havePaintBox && hasOwnSource &&
               node.bounds[2] >= node.bounds[0] &&
               node.bounds[3] >= node.bounds[1]) {
                entry.paintBox = transform.transformBounds(node.bounds);
                havePaintBox = true;
            }
        }

        void applyParentViewport(BuildEntry &entry,
                                 const detail::MotionNode &node,
                                 bool syntheticParentOnly) const {
            if(!syntheticParentOnly && node.parentClipIndex >= 0 &&
               node.parentClipIndex < static_cast<int>(nodes.size())) {
                const auto &clipNode =
                    nodes[static_cast<std::size_t>(node.parentClipIndex)];
                if(clipNode.shapeAABB[2] >= clipNode.shapeAABB[0] &&
                   clipNode.shapeAABB[3] >= clipNode.shapeAABB[1]) {
                    entry.viewport =
                        transform.transformBounds(clipNode.shapeAABB);
                    entry.hasViewport = true;
                }
            }
        }

        void setGeometry(BuildEntry &entry, const detail::MotionNode &node,
                         bool syntheticParentOnly) const {
            bool havePaintBox = false;
            updateSourcePaintBox(entry, node, havePaintBox);

            if(!havePaintBox) {
                entry.paintBox = kInvalidPaintBox;
            } else {
                entry.paintBox = {
                    std::floor(entry.paintBox[0]),
                    std::floor(entry.paintBox[1]),
                    std::ceil(entry.paintBox[2]),
                    std::ceil(entry.paintBox[3]),
                };
            }

            applyParentViewport(entry, node, syntheticParentOnly);
        }

        using EntryIndexByNode = std::unordered_map<int, std::size_t>;

        // Propagate one local child's paint box up its local ancestors.
        void propagateToLocalAncestors(
            const BuildEntry &childEntry,
            const EntryIndexByNode &entryIndexByNode) {
            for(int ancestorIndex = childEntry.visibleAncestorIndex;
                ancestorIndex >= 0;) {
                const detail::MotionNode *ancestorNode =
                    tryGetLocalNode(ancestorIndex);
                if(!ancestorNode) {
                    break;
                }
                const auto parentIt = entryIndexByNode.find(ancestorIndex);
                if(parentIt != entryIndexByNode.end()) {
                    auto &parentEntry = entries[parentIt->second];
                    if(parentEntry.ownerRuntime == &runtime) {
                        unionPaintBox(parentEntry, childEntry);
                    }
                }
                const int nextAncestorIndex =
                    ancestorNode->visibleAncestorIndex;
                if(nextAncestorIndex == ancestorIndex) {
                    break;
                }
                ancestorIndex = nextAncestorIndex;
            }
        }

        // Propagate one child's paint box into local group containers.
        void propagateToGroupAncestors(
            const BuildEntry &childEntry,
            const EntryIndexByNode &entryIndexByNode) {
            int ancestorIndex = childEntry.visibleAncestorIndex;
            for(int guard = 0; ancestorIndex >= 0 && guard < 256; ++guard) {
                const auto parentIt = entryIndexByNode.find(ancestorIndex);
                if(parentIt == entryIndexByNode.end()) {
                    break;
                }
                auto &parentEntry = entries[parentIt->second];
                if(!parentEntry.groupOnly || &parentEntry == &childEntry) {
                    break;
                }
                unionPaintBox(parentEntry, childEntry);
                const int nextAncestorIndex =
                    parentEntry.visibleAncestorIndex;
                if(nextAncestorIndex == ancestorIndex) {
                    break;
                }
                ancestorIndex = nextAncestorIndex;
            }
        }

        // Propagate one child's paint box into outer group containers.
        void propagateToOuterAncestors(
            const BuildEntry &childEntry,
            const EntryIndexByNode &entryIndexByNode) {
            for(const auto &outerAncestor : childEntry.outerAncestorChain) {
                if(outerAncestor.scopedNodeIndex < 0 ||
                   outerAncestor.scopeRuntime != &runtime) {
                    continue;
                }
                const auto parentIt =
                    entryIndexByNode.find(outerAncestor.scopedNodeIndex);
                if(parentIt == entryIndexByNode.end()) {
                    continue;
                }
                auto &parentEntry = entries[parentIt->second];
                if(parentEntry.groupOnly && &parentEntry != &childEntry) {
                    unionPaintBox(parentEntry, childEntry);
                }
            }
        }

        void propagateLocalBounds() {
            if(entries.empty()) {
                return;
            }

            EntryIndexByNode entryIndexByNode;
            entryIndexByNode.reserve(entries.size());
            for(std::size_t i = 0; i < entries.size(); ++i) {
                if(entries[i].ownerRuntime == &runtime) {
                    entryIndexByNode.emplace(entries[i].flatNodeIndex, i);
                }
            }

            // Pass A: propagate local child paint boxes up local ancestors.
            for(const auto &childEntry : entries) {
                if(childEntry.ownerRuntime == &runtime) {
                    propagateToLocalAncestors(childEntry, entryIndexByNode);
                }
            }

            // Pass B: propagate merged and cross-scope child paint boxes into
            // group containers.
            for(const auto &childEntry : entries) {
                propagateToGroupAncestors(childEntry, entryIndexByNode);
                propagateToOuterAncestors(childEntry, entryIndexByNode);
            }
        }
        // sbec:section END Build Entry Geometry
    };
    namespace builder {

        // sbec:section BEGIN Resolve Ancestor Scopes
        using MaskGroupByScopedNode = std::unordered_map<
            RuntimeNodeKey, std::size_t, RuntimeNodeKeyHash>;

        static MaskGroupByScopedNode
        buildMaskGroupByScopedNode(const std::vector<BuildEntry> &entries) {
            MaskGroupByScopedNode maskGroupByScopedNode;
            for(std::size_t gi = 0; gi < entries.size(); ++gi) {
                const auto &group = entries[gi];
                if(group.stencilMaskNodeIndices.empty() ||
                   !group.ownerRuntime || group.scopedNodeIndex < 0) {
                    continue;
                }
                maskGroupByScopedNode.emplace(
                    RuntimeNodeKey{ group.ownerRuntime,
                                    group.scopedNodeIndex },
                    gi);
            }
            return maskGroupByScopedNode;
        }

        static int nextLocalAncestorIndex(
            const std::vector<BuildEntry> &entries,
            const std::unordered_map<int, std::size_t> &entryIndexByFlatNode,
            const detail::PlayerRuntime &runtime, int ancestorIndex) {
            const auto it = entryIndexByFlatNode.find(ancestorIndex);
            if(it != entryIndexByFlatNode.end()) {
                return entries[it->second].visibleAncestorIndex;
            }
            if(ancestorIndex < static_cast<int>(runtime.nodes.size())) {
                return runtime
                    .nodes[static_cast<std::size_t>(ancestorIndex)]
                    .visibleAncestorIndex;
            }
            return -1;
        }

        static void attachToLocalMaskAncestor(
            std::vector<BuildEntry> &entries,
            const std::unordered_map<int, std::size_t> &entryIndexByFlatNode,
            const detail::PlayerRuntime &runtime, std::size_t ci) {
            auto &candidate = entries[ci];
            int ancestorIndex = candidate.visibleAncestorIndex;
            for(int guard = 0; ancestorIndex >= 0 && guard < 256; ++guard) {
                const auto it = entryIndexByFlatNode.find(ancestorIndex);
                const bool hasAncestorEntry =
                    it != entryIndexByFlatNode.end();
                if(hasAncestorEntry && it->second == ci) {
                    break;
                }
                if(hasAncestorEntry &&
                   !entries[it->second].stencilMaskNodeIndices.empty()) {
                    if(candidate.preparedParent ==
                       EntryGroups::kInvalidEntry) {
                        candidate.preparedParent = it->second;
                    }
                    appendUniqueIndex(entries[it->second].preparedChildren,
                                      ci);
                    break;
                }
                const int nextAncestorIndex = nextLocalAncestorIndex(
                    entries, entryIndexByFlatNode, runtime, ancestorIndex);
                if(nextAncestorIndex == ancestorIndex) {
                    break;
                }
                ancestorIndex = nextAncestorIndex;
            }
        }

        static void
        attachToOuterMaskGroup(std::vector<BuildEntry> &entries,
                               const MaskGroupByScopedNode &maskGroupByScopedNode,
                               std::size_t ci) {
            auto &candidate = entries[ci];
            for(const auto &ancestorRef : candidate.outerAncestorChain) {
                if(!ancestorRef.scopeRuntime ||
                   ancestorRef.scopedNodeIndex < 0) {
                    continue;
                }
                const auto groupIt = maskGroupByScopedNode.find(
                    RuntimeNodeKey{ ancestorRef.scopeRuntime,
                                    ancestorRef.scopedNodeIndex });
                if(groupIt == maskGroupByScopedNode.end() ||
                   groupIt->second == ci) {
                    continue;
                }
                candidate.preparedParent = groupIt->second;
                appendUniqueIndex(entries[groupIt->second].preparedChildren,
                                  ci);
                break;
            }
        }

        void
        EntryGroups::attachDescendants(const detail::PlayerRuntime &runtime) {
            // Attach drawable descendants to the nearest type-12 mask group,
            // crossing intermediate transform-only nodes and nested Player
            // scopes.
            const auto maskGroupByScopedNode =
                buildMaskGroupByScopedNode(entries);
            for(std::size_t ci = 0; ci < entries.size(); ++ci) {
                auto &candidate = entries[ci];
                if(candidate.stencilMaskReferenced ||
                   !candidate.stencilMaskNodeIndices.empty()) {
                    continue;
                }
                attachToLocalMaskAncestor(entries, entryIndexByFlatNode,
                                          runtime, ci);
                if(candidate.preparedParent != kInvalidEntry) {
                    continue;
                }
                attachToOuterMaskGroup(entries, maskGroupByScopedNode, ci);
            }
        }

        std::size_t CommandBuilder::findNearestAncestorCommandIndex(
            const detail::PlayerRuntime *scopeRuntime, int scopedNodeIndex,
            int flatNodeIndex, const std::vector<OuterAncestorRef> &outerChain,
            std::unordered_set<RuntimeNodeKey, RuntimeNodeKeyHash>
                &visitedScopedNodes) const {
            auto walkScoped = [&](const detail::PlayerRuntime *candScope,
                                  int candScopedNode,
                                  int candFlatNode) -> std::size_t {
                while(true) {
                    const std::size_t ci = findCommandIndex(
                        candScope, candScopedNode, candFlatNode);
                    if(ci < cmdCount) {
                        return ci;
                    }
                    if(!candScope || candScopedNode < 0 ||
                       !visitedScopedNodes
                            .insert(RuntimeNodeKey{ candScope, candScopedNode })
                            .second) {
                        break;
                    }
                    if(candScopedNode >=
                       static_cast<int>(candScope->nodes.size())) {
                        break;
                    }
                    const int nextScopedNode =
                        candScope
                            ->nodes[static_cast<std::size_t>(candScopedNode)]
                            .visibleAncestorIndex;
                    if(nextScopedNode == candScopedNode) {
                        break;
                    }
                    candScopedNode = nextScopedNode;
                    candFlatNode = -1;
                }
                return cmdCount;
            };

            std::size_t ci =
                walkScoped(scopeRuntime, scopedNodeIndex, flatNodeIndex);
            if(ci < cmdCount) {
                return ci;
            }
            for(const auto &outer : outerChain) {
                ci = walkScoped(outer.scopeRuntime, outer.scopedNodeIndex, -1);
                if(ci < cmdCount) {
                    return ci;
                }
            }
            return cmdCount;
        }
        // sbec:section END Resolve Ancestor Scopes

        // sbec:section BEGIN Resolve Mask Wrappers
        static std::unordered_set<int>
        wrapperDescendants(const detail::PlayerRuntime *ownerScope,
                           int scopedNodeIndex) {
            std::unordered_set<int> subtreeNodes;
            for(std::size_t ni = 0; ni < ownerScope->nodes.size(); ++ni) {
                int ancestor = ownerScope->nodes[ni].parentIndex;
                for(int guard = 0; ancestor >= 0 &&
                    ancestor < static_cast<int>(ownerScope->nodes.size()) &&
                    guard < 256;
                    ++guard) {
                    if(ancestor == scopedNodeIndex) {
                        subtreeNodes.insert(static_cast<int>(ni));
                        break;
                    }
                    const int next =
                        ownerScope->nodes[static_cast<std::size_t>(ancestor)]
                            .parentIndex;
                    if(next == ancestor) {
                        break;
                    }
                    ancestor = next;
                }
            }
            return subtreeNodes;
        }

        static bool entryInWrapperSubtree(
            const BuildEntry &entry,
            const detail::PlayerRuntime *ownerScope,
            const std::unordered_set<int> &subtreeNodes, int scopedNodeIndex,
            int wrapperParentIndex) {
            bool inWrapperSubtree = entry.ownerRuntime == ownerScope &&
                subtreeNodes.count(entry.scopedNodeIndex) != 0;
            if(!inWrapperSubtree) {
                inWrapperSubtree = std::any_of(
                    entry.outerAncestorChain.begin(),
                    entry.outerAncestorChain.end(),
                    [&](const OuterAncestorRef &ancestor) {
                        return ancestor.scopeRuntime == ownerScope &&
                            (ancestor.scopedNodeIndex == scopedNodeIndex ||
                             (wrapperParentIndex >= 0 &&
                              ancestor.scopedNodeIndex == wrapperParentIndex));
                    });
            }
            return inWrapperSubtree;
        }

        bool CommandBuilder::appendFirstWrapperSubtreeMaskInput(
            const detail::PlayerRuntime *ownerScope,
            const std::unordered_set<int> &subtreeNodes,
            std::size_t selfIndex) {
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                const auto &e = entries[cmdMeta[ci].entryIndex];
                if(ci != selfIndex && e.ownerRuntime == ownerScope &&
                   subtreeNodes.count(e.scopedNodeIndex)) {
                    appendUniqueCommand(
                        graph.commands[selfIndex].stencilMaskInputs,
                        CommandId{ static_cast<std::uint32_t>(ci) });
                    return true;
                }
            }
            return false;
        }

        void CommandBuilder::attachWrapperChildren(
            const detail::PlayerRuntime *ownerScope, int scopedNodeIndex,
            std::size_t selfIndex, int wrapperParentIndex,
            const std::unordered_set<int> &subtreeNodes) {
            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                if(ci == selfIndex) {
                    continue;
                }
                const auto &e = entries[cmdMeta[ci].entryIndex];
                if(!entryInWrapperSubtree(e, ownerScope, subtreeNodes,
                                          scopedNodeIndex,
                                          wrapperParentIndex)) {
                    continue;
                }
                appendUniqueCommand(
                    graph.commands[selfIndex].children,
                    CommandId{ static_cast<std::uint32_t>(ci) });
            }
        }

        void CommandBuilder::attachWrapperMask(
            const detail::PlayerRuntime *ownerScope, int scopedNodeIndex,
            std::size_t selfIndex, bool useChildren) {
            if(!ownerScope || scopedNodeIndex < 0 ||
               scopedNodeIndex >= static_cast<int>(ownerScope->nodes.size()))
                return;
            const auto &wrapper =
                ownerScope->nodes[static_cast<std::size_t>(scopedNodeIndex)];
            if(wrapper.nodeType != 3) {
                // Only a disabled drawable can suppress the whole group.
                if(!useChildren)
                    graph.commands[selfIndex].hasDisabledAuthoredMaskInput =
                        true;
                return;
            }
            const auto subtreeNodes =
                wrapperDescendants(ownerScope, scopedNodeIndex);
            if(!useChildren) {
                if(subtreeNodes.empty())
                    return;
                if(appendFirstWrapperSubtreeMaskInput(ownerScope,
                                                       subtreeNodes,
                                                       selfIndex)) {
                    return;
                }
                // An authored self-reference can still have children in outer
                // scopes.
            }
            const int wrapperParentIndex = wrapper.parentIndex;
            attachWrapperChildren(ownerScope, scopedNodeIndex, selfIndex,
                                  wrapperParentIndex, subtreeNodes);
        }

        void CommandBuilder::attachMasks() {
            for(std::size_t gi = 0; gi < cmdCount; ++gi) {
                auto &cmd = graph.commands[gi];
                const auto &entry = entries[cmdMeta[gi].entryIndex];
                for(const auto &input : cmdMeta[gi].authoredMaskInputs) {
                    const auto *inputScope =
                        static_cast<const detail::PlayerRuntime *>(
                            input.second);
                    const auto *fallbackScope =
                        inputScope ? inputScope : entry.ownerRuntime;
                    const bool localInput =
                        !inputScope || inputScope == entry.ownerRuntime;
                    if(cmd.groupOnly && localInput &&
                       input.first == entry.visibleAncestorIndex) {
                        attachWrapperMask(fallbackScope, input.first, gi, true);
                        continue;
                    }
                    std::size_t maskCi =
                        findCommandIndex(inputScope, input.first, input.first);
                    if(maskCi >= cmdCount && localInput) {
                        maskCi = findCommandIndex(entry.ownerRuntime,
                                                  input.first, -1);
                    }
                    if(maskCi >= cmdCount || maskCi == gi) {
                        attachWrapperMask(fallbackScope, input.first, gi,
                                          false);
                        continue;
                    }
                    appendUniqueCommand(
                        cmd.stencilMaskInputs,
                        CommandId{ static_cast<std::uint32_t>(maskCi) });
                }
            }
        }
        // sbec:section END Resolve Mask Wrappers

        // sbec:section BEGIN Resolve Frame Sources
        struct SourceDedupKey {
            std::string key;
            int blendMode = 0;
            std::array<std::uint32_t, 4> packedColors{};
            const detail::MotionSnapshot *motion = nullptr;
            bool operator==(const SourceDedupKey &other) const noexcept {
                return blendMode == other.blendMode && motion == other.motion &&
                    packedColors == other.packedColors && key == other.key;
            }
        };

        struct SourceDedupKeyHash {
            std::size_t operator()(const SourceDedupKey &k) const noexcept {
                std::size_t seed = std::hash<std::string>{}(k.key);
                seed ^= std::hash<int>{}(k.blendMode) + 0x9e3779b9u +
                    (seed << 6) + (seed >> 2);
                seed ^= std::hash<const void *>{}(k.motion) + 0x9e3779b9u +
                    (seed << 6) + (seed >> 2);
                for(const auto c : k.packedColors) {
                    seed ^= std::hash<std::uint32_t>{}(c) + 0x9e3779b9u +
                        (seed << 6) + (seed >> 2);
                }
                return seed;
            }
        };

        static RenderSourceEntry resolveFrameSource(
            SourceCache &cache, const BuildEntry &entry, SourceMode mode) {
            RenderSourceEntry srcEntry;
            srcEntry.key = entry.sourceKey;
            const SourceCache::RenderRequest request{
                entry.sourceKey, entry.srcRef, entry.blendMode,
                entry.packedColors, entry.sourceMotion };
            if(mode == SourceMode::Texture) {
                const auto view = cache.loadRenderSourceTextureView(request);
                if(view.texture && !view.srcRect.empty()) {
                    srcEntry.texture = view.texture;
                    srcEntry.srcRect = { view.srcRect.left, view.srcRect.top,
                                         view.srcRect.right,
                                         view.srcRect.bottom };
                    srcEntry.width = srcEntry.srcRect.width();
                    srcEntry.height = srcEntry.srcRect.height();
                }
            } else {
                iTVPBaseBitmap *meshImage = nullptr;
                auto bmp = cache.loadRenderSourceBitmapByName(
                    request, &meshImage);
                if(bmp) {
                    srcEntry.width =
                        static_cast<std::int32_t>(bmp->GetWidth());
                    srcEntry.height =
                        static_cast<std::int32_t>(bmp->GetHeight());
                    srcEntry.opaque = bmp->IsOpaque();
                    srcEntry.meshImage = meshImage;
                    srcEntry.texture = meshImage
                        ? meshImage->GetTexture()
                        : bmp->GetTexture();
                    srcEntry.bitmap = std::move(bmp);
                }
            }

            return srcEntry;
        }

        void CommandBuilder::resolveSources(detail::PlayerRuntime &runtime,
                                            SourceMode mode) {
            // Resolve sources into RenderGraph::sources via SourceCache.
            auto *cache = runtime.sourceCacheNative;
            if(!cache) {
                return;
            }
            std::unordered_map<SourceDedupKey, SourceId, SourceDedupKeyHash>
                resolvedSources;
            resolvedSources.reserve(cmdCount);

            for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                auto &cmd = graph.commands[ci];
                const auto &entry = entries[cmdMeta[ci].entryIndex];
                if(!entry.hasOwnSource || entry.sourceKey.empty()) {
                    continue;
                }

                const SourceDedupKey key{ entry.sourceKey, entry.blendMode,
                                          entry.packedColors,
                                          entry.sourceMotion.get() };
                if(const auto it = resolvedSources.find(key);
                   it != resolvedSources.end()) {
                    cmd.source = it->second;
                    continue;
                }

                const SourceId srcId =
                    graph.addSource(resolveFrameSource(*cache, entry, mode));
                resolvedSources.emplace(key, srcId);
                cmd.source = srcId;
            }
        }
        // sbec:section END Resolve Frame Sources

        // sbec:section BEGIN Diagnose Empty Frames
        void CommandBuilder::dumpCommands() const {
            static const bool cmdDump = [] {
                const char *e = std::getenv("KRKR_EMOTE_CMD_DUMP");
                return e && e[0] != '\0' && e[0] != '0';
            }();
            if(cmdDump) {
                const auto joinCmdIds = [](const std::vector<CommandId> &v) {
                    std::string s;
                    for(const CommandId id : v) {
                        if(!s.empty()) {
                            s += ",";
                        }
                        s += std::to_string(id.value);
                    }
                    return s;
                };
                for(std::size_t ci = 0; ci < cmdCount; ++ci) {
                    const auto &cmd = graph.commands[ci];
                    const auto &entry = entries[cmdMeta[ci].entryIndex];
                    const auto *src = graph.source(cmd.source);
                    spdlog::warn(
                        "EMCMD i={} node={} label={} src={} comp={} mr={} "
                        "mw={} hasParent={} parentNode={} maskIn={} "
                        "maskCmd=[{}] modCmd=[{}] childCmd=[{}] emptyMask={} "
                        "alphaOnly={} implicitGroup={}",
                        ci, cmd.scopedNode.node.value,
                        cmd.label.empty() ? std::string("<none>") : cmd.label,
                        (src && !src->key.empty()) ? src->key
                                                   : std::string("<none>"),
                        cmd.compositeFlags,
                        static_cast<int>(cmd.stencilMaskRef),
                        static_cast<int>(cmd.stencilWriteRef),
                        cmd.parent.valid() ? 1 : 0, entry.visibleAncestorIndex,
                        static_cast<int>(cmdMeta[ci].authoredMaskInputs.size()),
                        joinCmdIds(cmd.stencilMaskInputs),
                        joinCmdIds(cmd.stencilModifierInputs),
                        joinCmdIds(cmd.children),
                        cmd.hasEmptyAuthoredMask() ? 1 : 0,
                        cmd.alphaMaskOnly ? 1 : 0,
                        cmd.implicitVisibleStencilGroup ? 1 : 0);
                }
            }
        }

        static void diagnoseEmptyFrame(detail::PlayerRuntime &runtime,
                                       const RenderGraph &graph,
                                       const std::vector<BuildEntry> &entries) {
            constexpr int kEmptyDrawFrames = 60;
            int skipped = 0, transparent = 0, noSource = 0, drawable = 0;
            for(const auto &entry : entries) {
                if(entry.skipByType || entry.suppressRender) {
                    ++skipped;
                } else if(entry.opacity <= 0) {
                    ++transparent;
                } else if(entry.sourceKey.empty()) {
                    ++noSource;
                } else {
                    ++drawable;
                }
            }
            const auto *motion = runtime.activeMotion.get();
            const auto *clip = runtime.activeClip;
            if(drawable > 0) {
                runtime.emptyDrawFrames = 0;
            } else if(++runtime.emptyDrawFrames >= kEmptyDrawFrames &&
                      (runtime.emptyDrawWarnedMotion != motion ||
                       runtime.emptyDrawWarnedClip != clip)) {
                runtime.emptyDrawWarnedMotion = motion;
                runtime.emptyDrawWarnedClip = clip;
                LOGGER->warn(
                    "emote.empty.draw path={} clip={} frames={} items={} "
                    "skip={} opacity0={} noSource={} nodes={} time={:.2f}",
                    graph.frame.motionPath,
                    clip ? runtime.activeMotion->compiled->string(clip->label)
                         : std::string_view("<none>"),
                    runtime.emptyDrawFrames, entries.size(), skipped,
                    transparent, noSource, runtime.nodes.size(),
                    graph.frame.evalTime);
            }
        }
        // sbec:section END Diagnose Empty Frames

        // sbec:section BEGIN Capture Draw Bounds
        static void applyCamera(detail::PlayerRuntime &runtime,
                                std::vector<BuildEntry> &entries, double ofsX,
                                double ofsY) {
            bool haveDrawBounds = false;
            std::array<double, 4> drawBounds{};
            for(auto &entry : entries) {
                auto translateArray = [&](auto &coords) {
                    for(std::size_t i = 0; i + 1 < coords.size(); i += 2) {
                        coords[i] = static_cast<float>(coords[i] + ofsX);
                        coords[i + 1] =
                            static_cast<float>(coords[i + 1] + ofsY);
                    }
                };
                translateArray(entry.worldCorners);
                translateArray(entry.paintBox);
                if(detail::boundsAreUsable(entry.paintBox[0], entry.paintBox[1],
                                           entry.paintBox[2],
                                           entry.paintBox[3])) {
                    if(!haveDrawBounds) {
                        drawBounds = { entry.paintBox[0], entry.paintBox[1],
                                       entry.paintBox[2], entry.paintBox[3] };
                        haveDrawBounds = true;
                    } else {
                        drawBounds[0] =
                            std::min(drawBounds[0],
                                     static_cast<double>(entry.paintBox[0]));
                        drawBounds[1] =
                            std::min(drawBounds[1],
                                     static_cast<double>(entry.paintBox[1]));
                        drawBounds[2] =
                            std::max(drawBounds[2],
                                     static_cast<double>(entry.paintBox[2]));
                        drawBounds[3] =
                            std::max(drawBounds[3],
                                     static_cast<double>(entry.paintBox[3]));
                    }
                }
                if(entry.hasViewport) {
                    translateArray(entry.viewport);
                }
                translateArray(entry.worldMeshPoints);
            }
            if(haveDrawBounds) {
                runtime.lastPreparedDrawBounds = drawBounds;
                runtime.hasLastPreparedDrawBounds = true;
            }
        }
        // sbec:section END Capture Draw Bounds
    } // namespace builder

    // sbec:section BEGIN Build Frame Graph
    RenderGraph RenderGraphBuilder::build(Player &player,
                                          const Viewport &viewport) {
        RenderGraph graph;
        if(!player._runtime || !player._runtime->activeMotion) {
            return graph;
        }

        auto &runtime = *player._runtime;
        const bool emoteLike = detail::isEmoteLikeMotion(runtime);
        graph.frame.canvasWidth = viewport.canvasWidth;
        graph.frame.canvasHeight = viewport.canvasHeight;
        graph.frame.clearColor = viewport.clearColor;
        graph.frame.clearEnabled = viewport.clearEnabled;
        graph.frame.maskMode = player._maskMode;
        graph.frame.preview = player._preview;
        graph.frame.emoteLike = emoteLike;
        graph.frame.continuousMask =
            detail::shouldUseContinuousEmoteMask(emoteLike, player._maskMode);
        graph.frame.motionPath = runtime.activeMotion->path;
        graph.frame.clipLabel = runtime.activeClip
            ? std::string(runtime.activeMotion->compiled->string(
                  runtime.activeClip->label))
            : std::string{};
        graph.frame.evalTime = player._clampedEvalTime;

        ScopeMap scopeByRuntime;
        std::vector<BuildEntry> entries;
        BuildContext::collectPlayerEntries(player, runtime.drawAffineMatrix,
                                           false, graph, scopeByRuntime,
                                           entries);
        if(entries.empty()) {
            return graph;
        }

        // Preserve clip draw order for equal Z depth.
        std::stable_sort(entries.begin(), entries.end(),
                         [](const BuildEntry &a, const BuildEntry &b) {
                             return a.sortKey < b.sortKey;
                         });

        {
            EntryGroups groups(entries);
            groups.aggregate(&runtime, player._preview);
            groups.attachWrappers();
            groups.attachMaskInputs();
            groups.attachDescendants(runtime);
            groups.expandBounds();
        }
        if(!player._parentPlayer)
            diagnoseEmptyFrame(runtime, graph, entries);
        applyCamera(runtime, entries, player._cameraOffsetX,
                    player._cameraOffsetY);
        // Bounds-only build (no-arg Player::draw) stops before clipping.
        if(viewport.canvasWidth <= 0 || viewport.canvasHeight <= 0) {
            return graph;
        }

        clipEntries(entries, viewport);
        CommandBuilder(graph, entries).build(runtime, viewport.sourceMode);
        return graph;
    }
    // sbec:section END Build Frame Graph

} // namespace motion::render
