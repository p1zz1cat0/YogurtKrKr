// PlayerUpdateLayers.cpp — updateLayers dispatcher and native phase order
#include "../player/PlayerInternal.h"
#include "../emote/MotionTraceWeb.h"

using namespace motion::internal;

namespace motion {
    // Three-phase update pipeline over the persistent MotionNode deque.
    void Player::updateLayersEmote() {
        auto &nodes = _runtime->nodes;
        if(nodes.empty()) {
            finishProgressTransaction();
            return;
        }
        const double currentTime = _clampedEvalTime;

        _runtime->nodeRegions.resize(nodes.size());

        updateLayersPhase1_PreLoop(currentTime);
        updateLayersPhase2_MainLoop(currentTime);
        // e-mote 须与全量 Phase3 一致地计算顶点/形状，否则 prepare 的
        // corners/paintBox 无效，child merge（Phase 2）在画面上无变化。
        updateLayersPhase3_CameraConstraint();
        updateLayersPhase3_VertexComputation();
        updateLayersPhase3_Visibility();
        updateLayersPhase3_CameraNode();
        updateLayersPhase3_ShapeAABB();
        updateLayersPhase3_ShapeGeometry();
        updateLayersPhase3_MotionSubNode(currentTime);
        logEmoteFirstEvalDiagnosticsOnce();

        _noUpdateYet = false;
        _queuing = false;
        for(size_t ci = 1; ci < nodes.size(); ++ci) {
            nodes[ci].flags &= ~0x01;
            nodes[ci].accumulated.dirty = false;
        }
        // REF layerStateGeneration bump (PlayerUpdateLayers.cpp 4359): the
        // emote-like branch must bump too — every prepare-consuming cache
        // (nested-child reuse gate, command output signature) keys on this
        // counter. Placing the bump only in the non-emote branch froze all
        // emote renders at their first frame.
        ++_runtime->layerStateGeneration;
        finishProgressTransaction();
    }

    void Player::logUpdateLayersNodeTrace(
        const std::string &motionPath, double currentTime,
        const detail::MotionNode &node,
        const std::deque<detail::MotionNode> &nodes) {
        const auto &ic = node.interpolatedCache;
        const auto &ac = node.accumulated;
        const bool hasParent = node.parentIndex >= 0 &&
            node.parentIndex < static_cast<int>(nodes.size());
        const auto &pc = hasParent ? nodes[node.parentIndex].accumulated
                                   : nodes[0].accumulated;
        detail::logoChainTraceLogf(
            motionPath, "updateLayers.phase2.node", "0x6BB33C",
            currentTime,
            "nodeIndex={} label={} type={} parent={} src={} "
            "inherit=0x{:x} indep={} "
            "interp[x={:.3f},y={:.3f},ox={:.3f},oy={:.3f},"
            "opacity={:.6f},angle={:.3f},scale=({:.6f},{:.6f}),"
            "slant=({:.6f},{:.6f}),flip=({},{}) blend={}] "
            "parentAccum[pos=({:.3f},{:.3f},{:.3f}),scale=({:.6f},{:."
            "6f}),slant=({:.6f},{:.6f}),matrix=({:.6f},{:.6f},{:.6f},{:"
            ".6f}),opacity={},blend={}] "
            "accum[pos=({:.3f},{:.3f},{:.3f}),scale=({:.6f},{:.6f}),"
            "slant=({:.6f},{:.6f}),matrix=({:.6f},{:.6f},{:.6f},{:.6f})"
            ",opacity={},blend={},active={},visible={}]",
            node.index,
            node.layerName.empty() ? std::string_view("<root>")
                                   : node.layerName,
            node.nodeType, node.parentIndex,
            ic.source == 0 ? std::string_view("<none>")
                           : _runtime->sourceName(ic.source),
            node.inheritFlags, _independentLayerInherit ? 1 : 0, ic.x,
            ic.y, ic.ox, ic.oy, ic.opacity,
            ic.angle, ic.scaleX, ic.scaleY, ic.slantX, ic.slantY,
            ic.flipX ? 1 : 0, ic.flipY ? 1 : 0, ic.blendMode, pc.posX,
            pc.posY, pc.posZ, pc.scaleX,
            pc.scaleY, pc.slantX, pc.slantY, pc.m11, pc.m12, pc.m21,
            pc.m22, pc.opacity, pc.blendMode, ac.posX, ac.posY, ac.posZ,
            ac.scaleX, ac.scaleY, ac.slantX, ac.slantY, ac.m11, ac.m12,
            ac.m21, ac.m22, ac.opacity, ac.blendMode, ac.active ? 1 : 0,
            ac.visible ? 1 : 0);
    }

    void Player::logUpdateLayersTrace(const std::string &motionPath,
                                      double currentTime) {
        if(!detail::logoChainTraceEnabled(_runtime->activeMotion)) {
            return;
        }
        const auto &nodes = _runtime->nodes;
        const auto &root = nodes[0];
        detail::logoChainTraceLogf(
            motionPath, "updateLayers.phase1", "0x6BB33C", currentTime,
            "rootPos=({:.3f},{:.3f},{:.3f}) "
            "cameraVel=({:.3f},{:.3f},{:.3f}) damping={:.6f}",
            root.accumulated.posX, root.accumulated.posY,
            root.accumulated.posZ, _cameraVelocityX, _cameraVelocityY,
            _cameraVelocityZ, _cameraDamping);
        const auto &variables = _runtime->variables;
        for(int slot = 0; slot < variables.requested.slotCount(); ++slot) {
            if(const auto *value = variables.requested.find(slot)) {
                detail::logoChainTraceLogf(
                    motionPath, "updateLayers.phase1.var", "0x6BB33C",
                    currentTime, "label={} value={:.6f}",
                    variables.space->label(slot), *value);
            }
        }
        for(const auto &node : nodes) {
            logUpdateLayersNodeTrace(motionPath, currentTime, node, nodes);
        }
    }

    void Player::updateLayers() {
        detail::motionTraceRecordUpdatePlayer(this);
        auto &nodes = _runtime->nodes;
        if(nodes.empty()) {
            finishProgressTransaction();
            return;
        }
        if(detail::isEmoteLikeMotion(*_runtime)) {
            updateLayersEmote();
            return;
        }
        const auto motionPath = _runtime && _runtime->activeMotion
            ? _runtime->activeMotion->path
            : std::string{};
        const double currentTime = _clampedEvalTime;

        _runtime->nodeRegions.resize(nodes.size());

        updateLayersPhase1_PreLoop(currentTime);
        updateLayersPhase2_MainLoop(currentTime);
        logUpdateLayersTrace(motionPath, currentTime);

        // Phase 3: Post-loop geometry, visibility, camera, child, particle, and anchor passes.
        updateLayersPhase3_CameraConstraint();
        updateLayersPhase3_VertexComputation();
        updateLayersPhase3_Visibility();
        updateLayersPhase3_CameraNode();
        updateLayersPhase3_ShapeAABB();
        updateLayersPhase3_ShapeGeometry();
        updateLayersPhase3_MotionSubNode(currentTime);
        updateLayersPhase3_ParticleEmitter();
        updateLayersPhase3_ParticleSystem(currentTime);
        updateLayersPhase3_AnchorNode();
        logEmoteFirstEvalDiagnosticsOnce();

        // Clear per-frame dirty flags and timeline queuing state.
        _noUpdateYet = false;
        _queuing = false;
        for(size_t ci = 1; ci < nodes.size(); ++ci) {
            nodes[ci].flags &= ~0x01;
            nodes[ci].accumulated.dirty = false;
        }

        // REF layerStateGeneration bump: the non-emote branch needs it too —
        // vanilla PSBs report emoteMode=0 yet consume the same reuse gate
        // and command-output signature.
        ++_runtime->layerStateGeneration;
        finishProgressTransaction();
    }

} // namespace motion
