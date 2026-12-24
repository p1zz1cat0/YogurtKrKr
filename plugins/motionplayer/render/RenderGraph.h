#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

class tTVPBaseBitmap;
class iTVPBaseBitmap;
class iTVPTexture2D;

namespace motion::render {

    // Strongly typed index into RenderGraph::scopes.
    struct ScopeId {
        static constexpr std::uint32_t kInvalid =
            std::numeric_limits<std::uint32_t>::max();

        std::uint32_t value = kInvalid;

        constexpr bool valid() const noexcept { return value != kInvalid; }
        static constexpr ScopeId invalid() noexcept { return { kInvalid }; }
        constexpr bool operator==(const ScopeId &other) const noexcept {
            return value == other.value;
        }
        constexpr bool operator!=(const ScopeId &other) const noexcept {
            return value != other.value;
        }
    };

    // Strongly typed node index local to one Player scope.
    struct NodeId {
        static constexpr std::int32_t kInvalid = -1;

        std::int32_t value = kInvalid;

        constexpr bool valid() const noexcept { return value >= 0; }
        static constexpr NodeId invalid() noexcept { return { kInvalid }; }
        constexpr bool operator==(const NodeId &other) const noexcept {
            return value == other.value;
        }
        constexpr bool operator!=(const NodeId &other) const noexcept {
            return value != other.value;
        }
    };

    // Unique node identity across nested Player scopes within a frame.
    struct ScopedNodeId {
        ScopeId scope = ScopeId::invalid();
        NodeId node = NodeId::invalid();

        constexpr bool valid() const noexcept {
            return scope.valid() && node.valid();
        }
        static constexpr ScopedNodeId invalid() noexcept { return {}; }
        constexpr bool operator==(const ScopedNodeId &other) const noexcept {
            return scope == other.scope && node == other.node;
        }
        constexpr bool operator!=(const ScopedNodeId &other) const noexcept {
            return !(*this == other);
        }
    };

    // Strongly typed index into RenderGraph::commands.
    struct CommandId {
        static constexpr std::uint32_t kInvalid =
            std::numeric_limits<std::uint32_t>::max();

        std::uint32_t value = kInvalid;

        constexpr bool valid() const noexcept { return value != kInvalid; }
        static constexpr CommandId invalid() noexcept { return { kInvalid }; }
        constexpr bool operator==(const CommandId &other) const noexcept {
            return value == other.value;
        }
        constexpr bool operator!=(const CommandId &other) const noexcept {
            return value != other.value;
        }
    };

    // Strongly typed index into RenderGraph::sources.
    struct SourceId {
        static constexpr std::uint32_t kInvalid =
            std::numeric_limits<std::uint32_t>::max();

        std::uint32_t value = kInvalid;

        constexpr bool valid() const noexcept { return value != kInvalid; }
        static constexpr SourceId invalid() noexcept { return { kInvalid }; }
        constexpr bool operator==(const SourceId &other) const noexcept {
            return value == other.value;
        }
        constexpr bool operator!=(const SourceId &other) const noexcept {
            return value != other.value;
        }
    };

    // Integer rectangle in canvas or local pixel coordinates.
    struct RectI {
        std::int32_t left = 0;
        std::int32_t top = 0;
        std::int32_t right = 0;
        std::int32_t bottom = 0;

        constexpr std::int32_t width() const noexcept { return right - left; }
        constexpr std::int32_t height() const noexcept { return bottom - top; }
        constexpr bool empty() const noexcept {
            return left >= right || top >= bottom;
        }
        constexpr bool operator==(const RectI &other) const noexcept {
            return left == other.left && top == other.top &&
                right == other.right && bottom == other.bottom;
        }
        constexpr bool operator!=(const RectI &other) const noexcept {
            return !(*this == other);
        }
    };

    // Floating-point rectangle in canvas coordinates.
    struct RectF {
        float left = 0.0f;
        float top = 0.0f;
        float right = 0.0f;
        float bottom = 0.0f;

        constexpr float width() const noexcept { return right - left; }
        constexpr float height() const noexcept { return bottom - top; }
        constexpr bool empty() const noexcept {
            return left >= right || top >= bottom;
        }
    };

    // Two-dimensional floating-point vertex position.
    struct Point2f {
        float x = 0.0f;
        float y = 0.0f;
    };

    // Contiguous slice inside RenderGraph::points.
    struct PointSlice {
        std::uint32_t offset = 0;
        std::uint32_t count = 0;

        constexpr bool empty() const noexcept { return count == 0; }
    };

    // Mesh rasterization topology for a render command.
    enum class MeshType : std::uint8_t {
        None = 0,
        Grid = 1,
        Bezier = 2,
    };

    // Owning Player scope entry with a stable cross-frame cache key.
    struct ScopeEntry {
        std::uint64_t stableKey = 0;
        std::string debugName;
    };

    // Resolved source handles for one render command source.
    struct RenderSourceEntry {
        std::string key;
        std::shared_ptr<tTVPBaseBitmap> bitmap;
        // Render-manager view for GPU mesh draws. Null under software manager.
        iTVPBaseBitmap *meshImage = nullptr;
        // GPU texture handle for direct texture/stencil draws.
        iTVPTexture2D *texture = nullptr;
        // Source sub-rectangle in pixels inside texture. Empty means full size.
        RectI srcRect{};
        std::int32_t width = 0;
        std::int32_t height = 0;
        bool opaque = false;

        RectI effectiveSrcRect() const noexcept {
            return !srcRect.empty() ? srcRect : RectI{ 0, 0, width, height };
        }
        bool hasBitmap() const noexcept {
            return bitmap != nullptr && width > 0 && height > 0;
        }
        bool hasTexture() const noexcept {
            return texture != nullptr && width > 0 && height > 0;
        }
    };

    // Per-frame configuration shared across all commands in a RenderGraph.
    struct RenderFrameConfig {
        std::int32_t canvasWidth = 0;
        std::int32_t canvasHeight = 0;
        std::uint32_t clearColor = 0x00000000u;
        bool clearEnabled = false;
        std::int32_t maskMode = 0;
        bool preview = false;
        bool emoteLike = false;
        bool continuousMask = false;
        std::string motionPath;
        std::string clipLabel;
        double evalTime = 0.0;
    };

    // Immutable render command node in a frame RenderGraph.
    struct RenderCommand {
        ScopedNodeId scopedNode = ScopedNodeId::invalid();
        std::int32_t flatNodeIndex = -1;
        std::string label;

        SourceId source = SourceId::invalid();
        CommandId parent = CommandId::invalid();
        std::vector<CommandId> children;
        std::vector<CommandId> stencilMaskInputs;
        std::vector<CommandId> stencilModifierInputs;
        std::vector<CommandId> differenceAlphaMaskSources;
        std::vector<CommandId> differenceAlphaMaskGroups;
        std::vector<CommandId> differenceAlphaMaskInputs;
        std::int32_t differenceAlphaMaskOperation = 0;

        RectI clipRect;
        bool hasValidClip = false;
        RectF paintBox;
        RectF viewport;
        bool hasViewport = false;
        bool requiresLocalClip = false;

        MeshType meshType = MeshType::None;
        std::int32_t meshDivX = 0;
        std::int32_t meshDivY = 0;
        PointSlice worldQuad;
        PointSlice localQuad;
        PointSlice worldMesh;
        PointSlice localMesh;

        std::int32_t blendMode = 0;
        std::int32_t opacity = 255;
        std::array<std::uint32_t, 4> packedColors = {
            0xFF808080u, 0xFF808080u, 0xFF808080u, 0xFF808080u
        };
        std::int32_t compositeFlags = 0;

        bool groupOnly = false;
        bool hasOwnSource = false;
        bool alphaMaskOnly = false;
        bool hasDisabledAuthoredMaskInput = false;
        bool skipDraw = false;
        bool previewOnlySkip = false;
        bool implicitVisibleStencilGroup = false;

        std::uint8_t stencilMaskRef = 0;
        std::uint8_t stencilWriteRef = 0;

        // Return true when an authored mask became empty on this frame.
        // Bit 4 unions masks: a disabled input leaves other apertures active,
        // and only drops the group when no mask inputs remain.
        bool hasEmptyAuthoredMask() const noexcept {
            return hasDisabledAuthoredMaskInput &&
                ((compositeFlags & 4) == 0 || stencilMaskInputs.empty());
        }

        // Return true when this group forwards its children without clipping,
        // masking, own source, or reduced opacity.
        // Groups with an empty authored mask are never pass-through groups.
        bool isPassThroughGroup() const noexcept {
            return groupOnly &&
                !hasEmptyAuthoredMask() &&
                !hasOwnSource &&
                !source.valid() &&
                !children.empty() &&
                stencilMaskInputs.empty() &&
                stencilModifierInputs.empty() &&
                opacity >= 255;
        }

        // Return true when a 2x2 grid mesh can draw as a single affine quad.
        bool meshAsAffine() const noexcept {
            return meshType == MeshType::Grid && meshDivX <= 2 &&
                meshDivY <= 2;
        }

        // Return true when the viewport strictly shrinks the paint box.
        bool computeRequiresLocalClip() const noexcept {
            if(!hasViewport) {
                return false;
            }
            return viewport.left > paintBox.left + 0.01f ||
                viewport.top > paintBox.top + 0.01f ||
                viewport.right < paintBox.right - 0.01f ||
                viewport.bottom < paintBox.bottom - 0.01f;
        }
    };

    // Self-contained, read-only frame render graph decoupled from MotionNode
    // and Player state.
    struct RenderGraph {
        RenderFrameConfig frame;
        std::vector<ScopeEntry> scopes;
        std::vector<RenderSourceEntry> sources;
        std::vector<Point2f> points;
        std::vector<RenderCommand> commands;

        bool empty() const noexcept { return commands.empty(); }

        void clear() {
            frame = {};
            scopes.clear();
            sources.clear();
            points.clear();
            commands.clear();
        }

        ScopeId addScope(std::uint64_t stableKey,
                         std::string debugName = {}) {
            const auto id =
                ScopeId{ static_cast<std::uint32_t>(scopes.size()) };
            scopes.push_back({ stableKey, std::move(debugName) });
            return id;
        }

        SourceId addSource(RenderSourceEntry entry) {
            const auto id =
                SourceId{ static_cast<std::uint32_t>(sources.size()) };
            sources.push_back(std::move(entry));
            return id;
        }

        CommandId addCommand(RenderCommand command) {
            const auto id =
                CommandId{ static_cast<std::uint32_t>(commands.size()) };
            commands.push_back(std::move(command));
            return id;
        }

        PointSlice appendPoints(const Point2f *data, std::size_t count) {
            if(!data || count == 0) {
                return {};
            }
            const auto offset = static_cast<std::uint32_t>(points.size());
            points.insert(points.end(), data, data + count);
            return { offset, static_cast<std::uint32_t>(count) };
        }

        PointSlice appendQuad(const std::array<Point2f, 4> &quad) {
            return appendPoints(quad.data(), quad.size());
        }

        const Point2f *sliceData(PointSlice slice) const noexcept {
            if(slice.empty()) {
                return nullptr;
            }
            if(static_cast<std::size_t>(slice.offset) + slice.count >
               points.size()) {
                return nullptr;
            }
            return points.data() + slice.offset;
        }

        bool hasValidQuad(PointSlice slice) const noexcept {
            return slice.count == 4 && sliceData(slice) != nullptr;
        }

        bool hasValidMesh(PointSlice slice, std::int32_t divX,
                          std::int32_t divY) const noexcept {
            if(divX < 2 || divY < 2) {
                return false;
            }
            const auto required = static_cast<std::size_t>(divX) *
                static_cast<std::size_t>(divY);
            return slice.count >= required && sliceData(slice) != nullptr;
        }

        const RenderCommand *command(CommandId id) const noexcept {
            if(!id.valid() || id.value >= commands.size()) {
                return nullptr;
            }
            return &commands[id.value];
        }

        RenderCommand *command(CommandId id) noexcept {
            if(!id.valid() || id.value >= commands.size()) {
                return nullptr;
            }
            return &commands[id.value];
        }

        const RenderSourceEntry *source(SourceId id) const noexcept {
            if(!id.valid() || id.value >= sources.size()) {
                return nullptr;
            }
            return &sources[id.value];
        }

        const ScopeEntry *scope(ScopeId id) const noexcept {
            if(!id.valid() || id.value >= scopes.size()) {
                return nullptr;
            }
            return &scopes[id.value];
        }

        std::uint64_t stableScopeKey(ScopeId id) const noexcept {
            const auto *entry = scope(id);
            return entry ? entry->stableKey : 0u;
        }

        // Return true when any active command uses a Photoshop blend mode.
        bool hasPhotoshopBlend() const noexcept {
            for(const auto &cmd : commands) {
                if((cmd.blendMode & 0x0F) != 0) {
                    return true;
                }
            }
            return false;
        }
    };

} // namespace motion::render

namespace std {

    template <>
    struct hash<motion::render::ScopeId> {
        std::size_t operator()(motion::render::ScopeId id) const noexcept {
            return std::hash<std::uint32_t>{}(id.value);
        }
    };

    template <>
    struct hash<motion::render::NodeId> {
        std::size_t operator()(motion::render::NodeId id) const noexcept {
            return std::hash<std::int32_t>{}(id.value);
        }
    };

    template <>
    struct hash<motion::render::ScopedNodeId> {
        std::size_t
        operator()(const motion::render::ScopedNodeId &id) const noexcept {
            const std::size_t h1 = std::hash<std::uint32_t>{}(id.scope.value);
            const std::size_t h2 = std::hash<std::int32_t>{}(id.node.value);
            return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
        }
    };

    template <>
    struct hash<motion::render::CommandId> {
        std::size_t operator()(motion::render::CommandId id) const noexcept {
            return std::hash<std::uint32_t>{}(id.value);
        }
    };

    template <>
    struct hash<motion::render::SourceId> {
        std::size_t operator()(motion::render::SourceId id) const noexcept {
            return std::hash<std::uint32_t>{}(id.value);
        }
    };

} // namespace std
