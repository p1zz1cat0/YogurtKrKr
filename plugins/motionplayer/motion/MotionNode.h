// Persistent per-node runtime state for the MotionPlayer update pipeline.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "CompiledMotion.h"
#include "tjs.h"

namespace motion {
    class Player;
}

namespace motion::detail {

    struct MotionParameterEntry;
    struct MotionSnapshot;

    // Custom deleter for native child Player instances.
    // Implemented in MotionNodeBridge.cpp to keep MotionNode.h independent of Player.h.
    struct PlayerDeleter {
        void operator()(Player *player) const noexcept;
    };

    using OwnedPlayerPtr = std::unique_ptr<Player, PlayerDeleter>;

    // Owns a native child Player and lazily caches a non-owning (sticky) TJS adaptor
    // when script requests it through LayerGetter.
    struct OwnedChildPlayer {
        OwnedPlayerPtr player;
        mutable tTJSVariant cachedAdaptor;

        OwnedChildPlayer() = default;
        explicit OwnedChildPlayer(Player *raw) noexcept : player(raw) {}
        OwnedChildPlayer(OwnedChildPlayer &&) noexcept = default;
        OwnedChildPlayer &operator=(OwnedChildPlayer &&other) noexcept;
        OwnedChildPlayer(const OwnedChildPlayer &) = delete;
        OwnedChildPlayer &operator=(const OwnedChildPlayer &) = delete;
        ~OwnedChildPlayer();

        // Clear the native pointer on any cached TJS adaptor before deleting the Player.
        void detachAdaptor() const noexcept;

        // Return a sticky TJS Player adaptor, creating it on first demand.
        tTJSVariant getOrCreateAdaptor() const;
    };

    // Persistent child motion ownership allocated only on nodeType 3.
    struct SubMotionNodePayload {
        OwnedChildPlayer child;
    };

    // Persistent particle system and emitter state allocated only on nodeType 4 and 6.
    struct ParticleNodePayload : ParticleSettingsRecord {
        // Previous frame transform state for particle matrix-delta updates.
        double prevM11 = 1.0;
        double prevM21 = 0.0;
        double prevM12 = 0.0;
        double prevM22 = 1.0;
        double prevParticleAngle = 0.0;
        double emitterTimerAccum = 0.0;
        bool particleEmitterFlagActive = false;
        int prtTrigger = 0;

        // Native C++ particle children (nodeType 4).
        std::vector<OwnedChildPlayer> particles;

        // Particle emitter state (nodeType 6).
        bool emitterActive = false;
        double emitterTimer = 0.0;
        // Source that the emitter runs for, as an index in
        // CompiledMotion::sources.
        int emitterSource = 0;
        bool emitterOffsetActive = false;
        double emitterOffsetX = 0.0;
        double emitterOffsetY = 0.0;
        double emitterOffsetZ = 0.0;
    };

    struct MotionNode {
        MotionNode() = default;
        MotionNode(const CompiledMotion &motion, const ClipRecord &clip,
                   std::size_t nodeIndex) {
            const auto &record = motion.clipNodes(clip)[nodeIndex];
            layerName = motion.string(record.layerName);
            parentIndex = record.parentIndex;
            nodeType = record.nodeType;
            coordinateMode = record.coordinateMode;
            parameterizeIndex = record.parameterizeIndex;
            objTriPriority = record.objTriPriority;
            inheritFlags = record.inheritFlags;
            for(int i = 0; i < 4; ++i) {
                transformOrder[i] = record.transformOrder[i];
            }
            meshType = record.meshType;
            meshFlags = record.meshFlags;
            meshDivision = record.meshDivision;
            stencilTypeBase = record.stencilTypeBase;
            shapeType = record.shapeType;
            anchorType = record.anchorType;
            forcedPriorDraw = record.forcedPriorDraw;
            groundCorrection = record.groundCorrection != 0;
            hasSource = record.hasSource != 0;
            isStructuralGroup = record.isStructuralGroup != 0;
            holdsFirstFrame = record.holdsFirstFrame != 0;
            frames = motion.nodeFrames(record);
            index = static_cast<int>(nodeIndex);
            stencilType = stencilTypeBase;
        }
        MotionNode(MotionNode &&) noexcept = default;
        MotionNode &operator=(MotionNode &&) noexcept = default;
        MotionNode(const MotionNode &) = delete;
        MotionNode &operator=(const MotionNode &) = delete;
        ~MotionNode() = default;

        // Points into PlayerRuntime::nodeMotion's null-terminated string pool.
        std::string_view layerName;
        int parentIndex = -1;
        int nodeType = 0;
        int coordinateMode = 0;
        int parameterizeIndex = -1;
        int objTriPriority = 0;
        int inheritFlags = 0x1FC;
        int transformOrder[4] = { 0, 1, 2, 3 };
        int meshType = 0;
        int meshFlags = 0;
        int meshDivision = 0;
        int stencilTypeBase = 0;
        int shapeType = 0;
        int anchorType = 0;
        int forcedPriorDraw = 0;
        bool groundCorrection = false;
        bool hasSource = false;
        bool isStructuralGroup = false;
        bool holdsFirstFrame = false;

        std::span<const FrameRecord> frames;
        int index = 0;
        int layerId1 = 0;
        int layerId2 = 0;
        uint8_t flags = 0;
        // Non-owning iTJSDispatch2* for ground-correction and forceVisible callbacks.
        void *tjsLayerObject = nullptr;
        // Null when the authored axis does not exist. Then the node is hidden.
        const MotionParameterEntry *parameterEntry = nullptr;

        // Mesh deformation state.
        int meshDivX = 0;
        int meshDivY = 0;
        double meshInvM11 = 0.0, meshInvM12 = 0.0;
        double meshInvM21 = 0.0, meshInvM22 = 0.0;
        float meshInvOffX = 0.0f, meshInvOffY = 0.0f;
        bool hasMeshData = false;
        // Derived latch: an inherited Bezier patch keeps its tessellation active for the
        // patch lifetime so transient slot/flag clears do not flash back to an affine quad.
        bool patchMeshAlive = false;
        bool stencilCompositeMaskReferenced = false;
        // Resolved mask node indices and their owning PlayerRuntime scopes for type-12 groups.
        std::vector<int> stencilCompositeMaskNodeIndices;
        std::vector<std::pair<int, const void *>> stencilCompositeMaskOwners;
        bool meshCombineEnabled = false;
        int meshAncestorIndex = -1;
        int stencilType = 0;

        // Three coordinate-distinct mesh buffers:
        //   meshControlPoints: 16 authored unit-space XY pairs
        //   meshRenderPoints: dense world-space XY pairs for rendering
        //   meshWorldControlPoints: 16 world-space XY pairs
        std::vector<float> meshControlPoints;
        std::vector<float> meshRenderPoints;
        std::vector<float> meshWorldControlPoints;

        // forcedPriorDraw while a script forces the node visible, else zero.
        int priorDraw = 0;

        // One of the two keyframes that the timeline is between.
        struct ClipSlot {
            const FrameRecord *frame = &kNoFrameRecord;
            int frameIndex = -1;
            // Authored position with the screen-edge sentinels resolved.
            double x = 0.0;
            double y = 0.0;
        };

        ClipSlot slots[2];
        int activeSlotIndex = 0;
        ClipSlot &activeSlot() { return slots[activeSlotIndex]; }
        const ClipSlot &activeSlot() const { return slots[activeSlotIndex]; }
        ClipSlot &otherSlot() { return slots[activeSlotIndex ^ 1]; }
        const ClipSlot &otherSlot() const { return slots[activeSlotIndex ^ 1]; }

        double timelineEvalRatio = 0.0;
        bool hasTimelineEvalRatio = false;

        // Pose that the owner of the Player sets. Only the root node uses it
        // (byte opacity domain 0..255).
        struct DeltaState : TransformChannels {
            bool dirty = true;
            bool activeOverride = true;
            bool visibleOverride = true;
            int opacity = 255;
        } delta;

        // Accumulated world transform state (byte opacity domain 0..255).
        struct AccumulatedState : TransformChannels {
            bool visible = true;
            bool active = true;
            bool dirty = true;
            int opacity = 255;
            int blendMode = 16;
            double m11 = 1.0;
            double m12 = 0.0;
            double m21 = 0.0;
            double m22 = 1.0;
        } accumulated;

        // Previous frame position for per-frame delta computation.
        double prevPosX = 0.0;
        double prevPosY = 0.0;
        double prevPosZ = 0.0;

        bool drawFlag = false;
        bool drawnThisFrame = false;
        int forceVisible = 0;
        int visibleAncestorIndex = -1;

        // Optional node-type-specific payloads (null on ordinary layer nodes).
        std::unique_ptr<SubMotionNodePayload> subMotionPayload;
        std::unique_ptr<ParticleNodePayload> particlePayload;
        std::unique_ptr<AnchorNodePayload> anchorPayload;

        // Shape and clip geometry state.
        float shapeAABB[4] = {};
        int shapeGeomType = 0;
        double shapeVertices[16] = {};

        // Computed vertex origin, 4-corner quad, and local bounds.
        double vertexPosX = 0.0;
        double vertexPosY = 0.0;
        double vertexPosZ = 0.0;
        float vertices[8] = {};
        float bounds[4] = { 1.0f, 1.0f, -1.0f, -1.0f };

        // Source geometry cache.
        double originX = 0.0;
        double originY = 0.0;
        double clipW = 0.0;
        double clipH = 0.0;
        const MotionSnapshot *geometrySnapshot = nullptr;
        int geometrySource = 0;

        // Per-frame position delta (accumulated - prev).
        double deltaPosX = 0.0;
        double deltaPosY = 0.0;
        double deltaPosZ = 0.0;

        // Local clip origin offset from the active slot.
        double clipOriginX = 0.0;
        double clipOriginY = 0.0;

        int parentClipIndex = -1;

        // Bounds participation and render suppression flags.
        bool participatesInBounds = false;
        bool suppressRender = false;

        // Four RGBA corner colors stored as 16 bytes for rendering and anchor damping.
        uint8_t colorBytes[16] = { 0x80, 0x80, 0x80, 0xFF, 0x80, 0x80,
                                   0x80, 0xFF, 0x80, 0x80, 0x80, 0xFF,
                                   0x80, 0x80, 0x80, 0xFF };

        // Frame values at the current time.
        struct InterpolatedCache : FrameTransformChannels, SurfaceStyle {
            // Index in CompiledMotion::sources.
            int source = 0;
        } interpolatedCache;

        // Payload access helpers.
        ParticleNodePayload &ensureParticlePayload() {
            if(!particlePayload) {
                particlePayload = std::make_unique<ParticleNodePayload>();
            }
            return *particlePayload;
        }

        AnchorNodePayload &ensureAnchorPayload() {
            if(!anchorPayload) {
                anchorPayload = std::make_unique<AnchorNodePayload>();
            }
            return *anchorPayload;
        }

        // Native child Player ownership helpers (implemented in MotionNodeBridge.cpp).
        void setChildPlayer(Player *player);
        Player *getChildPlayer() const;
        tTJSVariant getChildPlayerVariant() const;

        // Native particle children helpers (implemented in MotionNodeBridge.cpp).
        int getParticleCount() const;
        Player *getParticleChild(int index) const;
        void addParticleChild(Player *player);
        void eraseParticleChild(int index);
        tTJSVariant getParticleArrayVariant() const;
    };

} // namespace motion::detail
