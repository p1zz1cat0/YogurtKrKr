#pragma once
#include "RenderGraphBuilder.h"
#include "../emote/EmoteCompatInternal.h"
#include "tjs.h"
#include <algorithm>
#include <unordered_map>
#include <utility>

namespace motion::detail {
    struct PlayerRuntime;
    struct MotionSnapshot;
} // namespace motion::detail

namespace motion::render::builder {

    // sbec:section BEGIN Frame Entries
    constexpr std::array<float, 4> kInvalidPaintBox = { 1.0f, 1.0f, -1.0f,
                                                        -1.0f };

    struct OuterAncestorRef {
        const detail::PlayerRuntime *scopeRuntime = nullptr;
        int scopedNodeIndex = -1;
    };

    // Frame-local transient record used only during RenderGraphBuilder::build.
    // Discarded once the immutable RenderGraph is built.
    struct BuildEntry {
        int flatNodeIndex = -1;
        int nodeType = -1;
        const detail::PlayerRuntime *ownerRuntime = nullptr;
        ScopeId scopeId = ScopeId::invalid();
        int scopedNodeIndex = -1;
        const detail::PlayerRuntime *parentScopeRuntime = nullptr;
        int scopedParentNodeIndex = -1;
        std::vector<OuterAncestorRef> outerAncestorChain;

        std::string label;
        std::string sourceKey;
        tTJSVariant srcRef;
        std::shared_ptr<detail::MotionSnapshot> sourceMotion;

        bool hasOwnSource = false;
        bool groupOnly = false;
        bool selfSeedChildList = false;
        bool drawFlag = false;
        bool suppressRender = false;
        bool skipByType = false;
        bool previewOnlySkip = false;
        bool hasValidClip = false;
        bool stencilMaskReferenced = false;

        double sortKey = 0.0;
        int blendMode = 16;
        int opacity = 255;
        int compositeFlags = 0;
        int visibleAncestorIndex = -1;
        int meshType = 0;
        int meshDivX = 0;
        int meshDivY = 0;
        std::array<std::uint32_t, 4> packedColors = { 0xFF808080u, 0xFF808080u,
                                                      0xFF808080u,
                                                      0xFF808080u };

        std::array<float, 8> worldCorners{};
        std::array<float, 8> localCorners{};
        std::vector<float> worldMeshPoints;
        std::vector<float> localMeshPoints;
        std::array<float, 4> paintBox = kInvalidPaintBox;
        std::array<float, 4> viewport = { 1.0f, 1.0f, -1.0f, -1.0f };
        bool hasViewport = false;
        RectI clipRect;

        std::vector<int> stencilMaskNodeIndices;
        std::vector<std::pair<int, const void *>> scopedStencilMaskInputs;

        // Index-only aggregation edges resolved before command creation.
        std::size_t preparedParent = static_cast<std::size_t>(-1);
        std::vector<std::size_t> preparedChildren;
        std::vector<std::size_t> preparedStencilMasks;
    };

    inline void unionPaintBox(BuildEntry &parent, const BuildEntry &child) {
        auto &box = parent.paintBox;
        const auto &other = child.paintBox;
        if(other[2] < other[0] || other[3] < other[1]) {
            return;
        }
        if(box[2] < box[0] || box[3] < box[1]) {
            box = other;
            return;
        }
        box[0] = std::min(box[0], other[0]);
        box[1] = std::min(box[1], other[1]);
        box[2] = std::max(box[2], other[2]);
        box[3] = std::max(box[3], other[3]);
    }

    inline void appendUniqueIndex(std::vector<std::size_t> &list,
                                  std::size_t value) {
        if(std::find(list.begin(), list.end(), value) == list.end()) {
            list.push_back(value);
        }
    }

    struct RuntimeNodeKey {
        const detail::PlayerRuntime *runtime = nullptr;
        int nodeIndex = -1;
        bool operator==(const RuntimeNodeKey &other) const noexcept {
            return runtime == other.runtime && nodeIndex == other.nodeIndex;
        }
    };

    struct RuntimeNodeKeyHash {
        std::size_t operator()(const RuntimeNodeKey &key) const noexcept {
            const std::size_t h1 = std::hash<const void *>{}(key.runtime);
            const std::size_t h2 = std::hash<int>{}(key.nodeIndex);
            return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };
    // sbec:section END Frame Entries

    // sbec:section BEGIN Transform Draw Geometry
    struct DrawTransform {
        const std::array<double, 6> &drawAffine;

        Point2f transformPoint(float x, float y) const {
            return {
                static_cast<float>(drawAffine[0] * static_cast<double>(x) +
                                   drawAffine[2] * static_cast<double>(y) +
                                   drawAffine[4]),
                static_cast<float>(drawAffine[1] * static_cast<double>(x) +
                                   drawAffine[3] * static_cast<double>(y) +
                                   drawAffine[5]),
            };
        }

        static void updatePaintBox(BuildEntry &entry, float x, float y,
                                   bool firstPoint) {
            if(firstPoint) {
                entry.paintBox = { x, y, x, y };
                return;
            }
            entry.paintBox[0] = std::min(entry.paintBox[0], x);
            entry.paintBox[1] = std::min(entry.paintBox[1], y);
            entry.paintBox[2] = std::max(entry.paintBox[2], x);
            entry.paintBox[3] = std::max(entry.paintBox[3], y);
        }

        std::array<float, 4> transformBounds(const float (&box)[4]) const {
            const Point2f p0 = transformPoint(box[0], box[1]);
            const Point2f p1 = transformPoint(box[2], box[1]);
            const Point2f p2 = transformPoint(box[2], box[3]);
            const Point2f p3 = transformPoint(box[0], box[3]);
            return {
                std::min(std::min(p0.x, p1.x), std::min(p2.x, p3.x)),
                std::min(std::min(p0.y, p1.y), std::min(p2.y, p3.y)),
                std::max(std::max(p0.x, p1.x), std::max(p2.x, p3.x)),
                std::max(std::max(p0.y, p1.y), std::max(p2.y, p3.y)),
            };
        }
        template <class Points, class Output>
        void transformPoints(const Points &points, Output &out,
                             bool &havePaintBox, BuildEntry &entry) const {
            for(std::size_t i = 0; i + 1 < out.size(); i += 2) {
                auto pt = transformPoint(points[i], points[i + 1]);
                out[i] = pt.x;
                out[i + 1] = pt.y;
                updatePaintBox(entry, pt.x, pt.y, !havePaintBox);
                havePaintBox = true;
            }
        }
    };
    // sbec:section END Transform Draw Geometry

    // sbec:section BEGIN Merge Child Indices
    inline int
    maxRebasedNodeIndex(const std::vector<BuildEntry> &childEntries) {
        int maxChildNodeIndex = -1;
        for(const auto &entry : childEntries) {
            maxChildNodeIndex =
                std::max(maxChildNodeIndex, entry.flatNodeIndex);
            maxChildNodeIndex =
                std::max(maxChildNodeIndex, entry.visibleAncestorIndex);
            for(const int maskNodeIndex : entry.stencilMaskNodeIndices) {
                maxChildNodeIndex = std::max(maxChildNodeIndex, maskNodeIndex);
            }
        }
        return maxChildNodeIndex;
    }

    inline void offsetEntryFlatAndAncestorIndices(BuildEntry &entry,
                                                  int nodeIndexOffset) {
        if(entry.flatNodeIndex >= 0) {
            entry.flatNodeIndex += nodeIndexOffset;
        }
        if(entry.visibleAncestorIndex >= 0) {
            entry.visibleAncestorIndex += nodeIndexOffset;
        }
    }

    inline void attachExternalAncestor(
        BuildEntry &entry, bool hadScopedParent,
        const detail::PlayerRuntime *localRuntime,
        int externalAncestorNodeIndex, bool forceExternalAncestorForRoot) {
        if(detail::flattenedItemKeepsOuterRenderAncestor(hadScopedParent) &&
           externalAncestorNodeIndex >= 0 &&
           (entry.outerAncestorChain.empty() ||
            entry.outerAncestorChain.back().scopeRuntime != localRuntime ||
            entry.outerAncestorChain.back().scopedNodeIndex !=
                externalAncestorNodeIndex)) {
            entry.outerAncestorChain.push_back(
                { localRuntime, externalAncestorNodeIndex });
        }
        if(entry.visibleAncestorIndex < 0 &&
           externalAncestorNodeIndex >= 0 &&
           (entry.groupOnly || forceExternalAncestorForRoot)) {
            entry.visibleAncestorIndex = externalAncestorNodeIndex;
            entry.parentScopeRuntime = localRuntime;
            entry.scopedParentNodeIndex = externalAncestorNodeIndex;
        }
    }

    inline void offsetEntryMaskNodeIndices(BuildEntry &entry,
                                           int nodeIndexOffset) {
        for(int &maskNodeIndex : entry.stencilMaskNodeIndices) {
            if(maskNodeIndex >= 0) {
                maskNodeIndex += nodeIndexOffset;
            }
        }
    }

    inline void rebaseChildren(std::vector<BuildEntry> &childEntries,
                               int &nextMergedNodeIndex,
                               const detail::PlayerRuntime *localRuntime,
                               int externalAncestorNodeIndex,
                               bool forceExternalAncestorForRoot) {
        // Isolate flattened child indices into a fresh numeric range
        // while keeping scoped identities untouched.
        const int maxChildNodeIndex = maxRebasedNodeIndex(childEntries);

        if(maxChildNodeIndex >= 0) {
            const int nodeIndexOffset = nextMergedNodeIndex;
            for(auto &entry : childEntries) {
                const bool hadScopedParent =
                    entry.parentScopeRuntime != nullptr &&
                    entry.scopedParentNodeIndex >= 0;
                offsetEntryFlatAndAncestorIndices(entry, nodeIndexOffset);
                attachExternalAncestor(entry, hadScopedParent, localRuntime,
                                       externalAncestorNodeIndex,
                                       forceExternalAncestorForRoot);
                offsetEntryMaskNodeIndices(entry, nodeIndexOffset);
            }
            nextMergedNodeIndex += maxChildNodeIndex + 1;
        }
    }
    // sbec:section END Merge Child Indices

    // sbec:section BEGIN Aggregate Composite Groups
    struct EntryGroups {
        std::vector<BuildEntry> &entries;
        static constexpr std::size_t kInvalidEntry =
            static_cast<std::size_t>(-1);
        std::unordered_map<int, std::size_t> entryIndexByFlatNode;

        explicit EntryGroups(std::vector<BuildEntry> &items) : entries(items) {
            entryIndexByFlatNode.reserve(entries.size());
            for(std::size_t i = 0; i < entries.size(); ++i) {
                entryIndexByFlatNode.emplace(entries[i].flatNodeIndex, i);
                if(entries[i].selfSeedChildList) {
                    entries[i].preparedChildren.push_back(i);
                }
            }
        }

        void aggregate(const detail::PlayerRuntime *rootRuntime, bool preview) {
            // Attach children in draw order.
            for(std::size_t pi = 0; pi < entries.size(); ++pi) {
                auto &parentEntry = entries[pi];
                if(!parentEntry.selfSeedChildList ||
                   !parentEntry.ownerRuntime) {
                    continue;
                }
                const int parentFlatNode = parentEntry.flatNodeIndex;
                for(std::size_t ci = 0; ci < entries.size(); ++ci) {
                    auto &candidate = entries[ci];
                    if(candidate.flatNodeIndex == parentFlatNode ||
                       candidate.visibleAncestorIndex != parentFlatNode ||
                       candidate.ownerRuntime != parentEntry.ownerRuntime)
                        continue;
                    const int candidateType = candidate.nodeType;
                    if(candidateType == 0 ||
                       (candidateType == 3 &&
                        (preview || candidate.ownerRuntime != rootRuntime))) {
                        candidate.preparedParent = pi;
                        parentEntry.preparedChildren.push_back(ci);
                    } else if(candidateType == 3) {
                        for(const std::size_t grandChild :
                            candidate.preparedChildren) {
                            if(grandChild < entries.size()) {
                                entries[grandChild].preparedParent = pi;
                                parentEntry.preparedChildren.push_back(
                                    grandChild);
                            }
                        }
                    }
                }
            }
        }

        void attachWrappers() {
            for(std::size_t i = 0; i < entries.size(); ++i) {
                auto &entry = entries[i];
                if(entry.preparedParent != kInvalidEntry ||
                   entry.nodeType != 3 || entry.visibleAncestorIndex < 0) {
                    continue;
                }
                const auto it =
                    entryIndexByFlatNode.find(entry.visibleAncestorIndex);
                if(it != entryIndexByFlatNode.end() && it->second != i) {
                    entry.preparedParent = it->second;
                }
            }
        }

        void attachMaskInputs() {
            // Materialize authored stencil inputs in the flattened namespace.
            for(std::size_t gi = 0; gi < entries.size(); ++gi) {
                auto &group = entries[gi];
                if(group.stencilMaskNodeIndices.empty()) {
                    continue;
                }
                for(const int maskNodeIndex : group.stencilMaskNodeIndices) {
                    const auto it = entryIndexByFlatNode.find(maskNodeIndex);
                    if(it == entryIndexByFlatNode.end() || it->second == gi) {
                        continue;
                    }
                    auto &mask = entries[it->second];
                    mask.stencilMaskReferenced = true;
                    appendUniqueIndex(group.preparedStencilMasks, it->second);
                    if(mask.preparedParent == kInvalidEntry) {
                        mask.preparedParent = gi;
                    }
                }
            }
        }

        void attachDescendants(const detail::PlayerRuntime &runtime);

        void expandBounds() {
            // Expand mask group paint boxes to cover all children and mask
            // inputs.
            for(auto &group : entries) {
                if(group.stencilMaskNodeIndices.empty()) {
                    continue;
                }
                for(const std::size_t childIdx : group.preparedChildren) {
                    if(childIdx < entries.size()) {
                        unionPaintBox(group, entries[childIdx]);
                    }
                }
                for(const std::size_t maskIdx : group.preparedStencilMasks) {
                    if(maskIdx < entries.size()) {
                        unionPaintBox(group, entries[maskIdx]);
                    }
                }
            }
        }
    };
    // sbec:section END Aggregate Composite Groups

    // sbec:section BEGIN Clip Entry Geometry
    inline bool computeEntryClipRect(const BuildEntry &entry, int canvasWidth,
                                     int canvasHeight, RectI &out) {
        float clipLeft = std::max(0.0f, entry.paintBox[0]);
        float clipTop = std::max(0.0f, entry.paintBox[1]);
        float clipRight =
            std::min(static_cast<float>(canvasWidth), entry.paintBox[2]);
        float clipBottom =
            std::min(static_cast<float>(canvasHeight), entry.paintBox[3]);

        if(entry.hasViewport && entry.viewport[2] >= entry.viewport[0] &&
           entry.viewport[3] >= entry.viewport[1]) {
            clipLeft = std::max(clipLeft, std::floor(entry.viewport[0]));
            clipTop = std::max(clipTop, std::floor(entry.viewport[1]));
            clipRight = std::min(clipRight, std::ceil(entry.viewport[2]));
            clipBottom = std::min(clipBottom, std::ceil(entry.viewport[3]));
        }

        if(!(clipLeft < clipRight && clipTop < clipBottom)) {
            return false;
        }

        // Truncate canvas-clamped bounds so animated edges do not shift
        // scratch origin by one pixel when crossing integer coordinates.
        out.left = static_cast<std::int32_t>(clipLeft);
        out.top = static_cast<std::int32_t>(clipTop);
        out.right = static_cast<std::int32_t>(clipRight);
        out.bottom = static_cast<std::int32_t>(clipBottom);
        return !out.empty();
    }

    inline void clipEntries(std::vector<BuildEntry> &entries,
                            const Viewport &viewport) {
        // Compute per-entry clip rects and local geometry.
        for(auto &entry : entries) {
            const bool drawableGate = entry.drawFlag && !entry.suppressRender;
            RectI clipScratch;
            if(!drawableGate ||
               !computeEntryClipRect(entry, viewport.canvasWidth,
                                     viewport.canvasHeight, clipScratch)) {
                entry.hasValidClip = false;
                continue;
            }
            entry.hasValidClip = true;
            entry.clipRect = clipScratch;
            for(std::size_t ci = 0; ci < entry.worldCorners.size(); ci += 2) {
                entry.localCorners[ci] = entry.worldCorners[ci] - 0.5f -
                    static_cast<float>(clipScratch.left);
                entry.localCorners[ci + 1] = entry.worldCorners[ci + 1] - 0.5f -
                    static_cast<float>(clipScratch.top);
            }
            entry.localMeshPoints.clear();
            entry.localMeshPoints.reserve(entry.worldMeshPoints.size());
            for(std::size_t pi = 0; pi + 1 < entry.worldMeshPoints.size();
                pi += 2) {
                entry.localMeshPoints.push_back(
                    entry.worldMeshPoints[pi] - 0.5f -
                    static_cast<float>(clipScratch.left));
                entry.localMeshPoints.push_back(
                    entry.worldMeshPoints[pi + 1] - 0.5f -
                    static_cast<float>(clipScratch.top));
            }
        }
    }
    // sbec:section END Clip Entry Geometry

} // namespace motion::render::builder
