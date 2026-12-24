// PlayerUpdateLayerEval.cpp — updateLayers phase1 and phase2 evaluation
#include "PlayerUpdateLayersInternal.h"

#include <cmath>

namespace motion::internal {

    namespace {
        // sbec:section BEGIN Select Frames and Advance Clip Slots
        void setSlot(const detail::MotionNode &node,
                     detail::MotionNode::ClipSlot &slot, int frameIndex) {
            slot = {};
            if(frameIndex >= 0 &&
               frameIndex < static_cast<int>(node.frames.size())) {
                slot.frame = &node.frames[static_cast<std::size_t>(frameIndex)];
                slot.frameIndex = frameIndex;
                slot.x = slot.frame->x;
                slot.y = slot.frame->y;
            }
        }

        // The last pair of frames stays active after the end.
        int initialFrameIndex(const detail::MotionNode &node, double time) {
            const auto &frames = node.frames;
            std::size_t next = 0;
            while(next < frames.size() && !(time < frames[next].time)) {
                ++next;
            }
            const int last = std::max(0, static_cast<int>(frames.size()) - 2);
            return std::clamp(static_cast<int>(next) - 1, 0, last);
        }

        // The slots show new frames. The mark makes this pass evaluate them.
        void markFramesChanged(detail::MotionNode &node) {
            node.flags |= 0x01;
            node.hasTimelineEvalRatio = false;
        }
        // sbec:section END Select Frames and Advance Clip Slots
    } // namespace

    // sbec:section BEGIN Select Frames and Advance Clip Slots
    // Parameterized nodes read their axis instead of the playback clock. The
    // other nodes of an E-mote character stay on the first frame, because the
    // variables drive the character.
    double nodeTime(const detail::MotionNode &node, double currentTime,
                    bool emoteLike) {
        if(node.parameterizeIndex >= 0 && node.parameterEntry) {
            return node.parameterEntry->value;
        }
        if(!emoteLike) {
            return currentTime;
        }
        return node.holdsFirstFrame ? node.frames[0].time : 0.0;
    }

    // Move the clip slots to the frames around `time`.
    void selectFrames(detail::MotionNode &node, double time) {
        if(node.frames.empty()) {
            return;
        }
        if(node.activeSlot().frameIndex < 0 &&
           node.otherSlot().frameIndex < 0) {
            const int first = initialFrameIndex(node, time);
            node.activeSlotIndex = 0;
            setSlot(node, node.slots[0], first);
            setSlot(node, node.slots[1], first + 1);
            markFramesChanged(node);
        }
        const int lastStart = static_cast<int>(node.frames.size()) - 2;
        while(node.otherSlot().frameIndex >= 0 &&
              node.activeSlot().frameIndex < lastStart &&
              time >= node.otherSlot().frame->time) {
            node.activeSlotIndex ^= 1;
            setSlot(node, node.otherSlot(), node.activeSlot().frameIndex + 1);
            markFramesChanged(node);
        }
        while(node.activeSlot().frameIndex > 0 &&
              time < node.activeSlot().frame->time) {
            const int previous = node.activeSlot().frameIndex - 1;
            node.activeSlotIndex ^= 1;
            setSlot(node, node.activeSlot(), previous);
            markFramesChanged(node);
        }
    }
    // sbec:section END Select Frames and Advance Clip Slots

    namespace {
        // sbec:section BEGIN Evaluate Timeline
        // Resolve special coordinates against the effective region of the
        // node: NaN is the left or top edge, Inf the right or bottom edge. An
        // unsized region leaves them unchanged.
        void resolveEdgeCoordinates(detail::MotionNode::ClipSlot &slot,
                                    const detail::ScreenSize &lim) {
            const auto resolve = [](double &value, double origin,
                                    double size) {
                if(std::isnan(value)) {
                    value = -origin;
                } else if(std::isinf(value)) {
                    value = size - origin;
                }
            };
            if(lim.width > 0.0 && lim.height > 0.0) {
                resolve(slot.x, lim.originX, lim.width);
                resolve(slot.y, lim.originY, lim.height);
            }
        }

        detail::FrameTransformChannels
        slotChannels(const detail::MotionNode::ClipSlot &slot) {
            auto channels = toFrameTransformChannels(*slot.frame);
            channels.x = slot.x;
            channels.y = slot.y;
            return channels;
        }

        void sampleSlots(const detail::CompiledMotion &compiled,
                         detail::MotionNode &node, double ratio) {
            const auto &from = *node.activeSlot().frame;
            const auto &to = *node.otherSlot().frame;
            auto &out = node.interpolatedCache;
            static_cast<detail::FrameTransformChannels &>(out) =
                slotChannels(node.activeSlot());
            static_cast<detail::SurfaceStyle &>(out) = toSurfaceStyle(from);
            out.source = from.source;
            if(ratio > 0.0) {
                interpolateFrame(out, slotChannels(node.otherSlot()),
                                 compiled.easingCurves(from.curvesIndex),
                                 node.coordinateMode, ratio);
                if(out.source == 0) {
                    out.source = to.source;
                }
            }
            if(node.meshType == 1) {
                interpolateMesh(node.meshControlPoints,
                                compiled.meshPatch(from.meshIndex),
                                compiled.meshPatch(to.meshIndex), ratio);
            }
        }
        // sbec:section END Evaluate Timeline
    } // namespace

    // sbec:section BEGIN Evaluate Timeline
    // Sample the slots into interpolatedCache and start the accumulated state
    // from the sample. Return false when nothing changed.
    bool evaluateTimeline(const detail::CompiledMotion &compiled,
                          detail::MotionNode &node, bool dirtyArg, double time,
                          const detail::ScreenSize &lim) {
        const bool dirty = dirtyArg || node.flags != 0;
        auto &active = node.activeSlot();
        auto &other = node.otherSlot();
        resolveEdgeCoordinates(active, lim);
        resolveEdgeCoordinates(other, lim);
        if(!active.frame->visible) {
            return dirty;
        }

        double ratio = 0.0;
        bool ratioChanged = false;
        if(active.frame->interpolates() && other.frame->visible) {
            const double start = active.frame->time;
            const double duration = other.frame->time - start;
            ratio = duration != 0.0
                ? std::clamp((time - start) / duration, 0.0, 1.0)
                : 0.0;
            ratioChanged = !node.hasTimelineEvalRatio ||
                std::fabs(node.timelineEvalRatio - ratio) > 1.0e-12;
        }
        if(!dirty && !ratioChanged) {
            return false;
        }
        node.timelineEvalRatio = ratio;
        node.hasTimelineEvalRatio = true;

        sampleSlots(compiled, node, ratio);
        const auto &sample = node.interpolatedCache;
        static_cast<detail::TransformChannels &>(node.accumulated) =
            sample.toTransformChannels();
        node.accumulated.opacity = detail::toByteOpacity(sample.opacity);
        node.accumulated.blendMode = sample.blendMode;
        if(node.particlePayload) {
            node.particlePayload->prtTrigger =
                compiled.particle(active.frame->particleIndex).prtTrigger;
        }
        copyPackedColorsToBytes(node.colorBytes, sample.packedColors);
        return true;
    }
    // sbec:section END Evaluate Timeline
} // namespace motion::internal

namespace motion {
    // sbec:section BEGIN Update Camera and Root Node
    // Phase 1: Camera velocity, root evaluation, variable interpolation
    void Player::updateLayersPhase1_PreLoop(double currentTime) {
        auto &nodes = _runtime->nodes;
        // === PHASE 1: Pre-loop setup ===

        // Apply camera velocity to the root delta block.
        {
            auto &rootNode = nodes[0];
            if(_cameraVelocityX != 0.0) {
                rootNode.delta.dirty = true;
                rootNode.delta.posX += _frameLastTime * _cameraVelocityX;
            }
            if(_cameraVelocityY != 0.0) {
                rootNode.delta.dirty = true;
                rootNode.delta.posY += _frameLastTime * _cameraVelocityY;
            }
            if(_cameraVelocityZ != 0.0) {
                rootNode.delta.dirty = true;
                rootNode.delta.posZ += _frameLastTime * _cameraVelocityZ;
            }
            // Apply exponential camera friction.
            if(_cameraDamping != 1.0 && _frameLastTime > 0.0) {
                const double dampFactor =
                    std::pow(_cameraDamping, _frameLastTime / 60.0);
                _cameraVelocityX *= dampFactor;
                _cameraVelocityY *= dampFactor;
                _cameraVelocityZ *= dampFactor;
            }
        }

        // Save previous positions for delta calculation.
        for(auto &n : nodes) {
            n.prevPosX = n.accumulated.posX;
            n.prevPosY = n.accumulated.posY;
            n.prevPosZ = n.accumulated.posZ;
        }

        // Evaluate root node (index 0).
        auto &root = nodes[0];
        {
            root.delta.flipX = _rootFlipX;
            copyDeltaBlockToAccum(root.accumulated, root.delta);
            root.accumulated.blendMode = 16;
            root.delta.dirty = false;

            auto &sample = root.interpolatedCache;
            sample = {};
            sample.opacity = detail::toNormalizedOpacity(root.delta.opacity);
            sample.setFromTransformChannels(root.delta);
            copyPackedColorsToBytes(root.colorBytes, sample.packedColors);

            // Build root local 2x2 matrix.
            Affine2x3 rootAffine = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
            applyLocalTransform(rootAffine, root);
            root.accumulated.m11 = rootAffine[0];
            root.accumulated.m21 = rootAffine[1];
            root.accumulated.m12 = rootAffine[2];
            root.accumulated.m22 = rootAffine[3];
        }
    // sbec:section END Update Camera and Root Node

        bindFrameVariables();
    }

    namespace {
        struct ParentLookup {
            int parentIndex = 0;
            int walkSteps = 0;
        };

        // Walk up past parents that pass through inherited regions.
        ParentLookup resolveParentIndex(const detail::PlayerRuntime &runtime,
                                        const detail::MotionNode &node) {
            int parentIdx = node.parentIndex;
            int walkSteps = 0;
            while(parentIdx > 0 &&
                  parentIdx < static_cast<int>(runtime.nodes.size())) {
                if((runtime.nodes[parentIdx].inheritFlags & 0x00400000) == 0) {
                    break;
                }
                parentIdx = runtime.nodes[parentIdx].parentIndex;
                ++walkSteps;
            }
            if(parentIdx < 0 ||
               parentIdx >= static_cast<int>(runtime.nodes.size())) {
                parentIdx = 0;
            }
            return { parentIdx, walkSteps };
        }

        void writeRootEvalLim(detail::PlayerRuntime &runtime) {
            if(runtime.nodeRegions.empty()) {
                return;
            }
            // The root node uses PSB logicalScreen. Child regions are passed
            // parent first; a nested child Player uses its wrapper node
            // rectangle, and a missing or zero-sized wrapper falls back to
            // logicalScreen.
            runtime.nodeRegions[0] =
                (runtime.wrapperLim.width > 0.0 &&
                 runtime.wrapperLim.height > 0.0)
                    ? runtime.wrapperLim
                    : runtime.logicalScreen;
        }

        // No parameter axis: copy parent state and hide the node.
        bool hideNodeForAbsentParameter(detail::MotionNode &node,
                                        const detail::MotionNode &parent) {
            if(node.parameterizeIndex >= 0 &&
               node.parameterEntry == nullptr) {
                node.accumulated = parent.accumulated;
                node.accumulated.visible = false;
                node.accumulated.active = false;
                node.accumulated.dirty = true;
                return true;
            }
            return false;
        }

        void logParentLookupTrace(
            const std::string &motionPath,
            const std::shared_ptr<detail::MotionSnapshot> &activeMotion,
            const detail::MotionNode &node, const detail::MotionNode &parent,
            int origParentIdx, int parentIdx, int walkSteps,
            bool independentLayerInherit, double currentTime) {
            if(!detail::logoChainTraceEnabled(activeMotion)) {
                return;
            }
            detail::logoChainTraceLogf(
                motionPath, "updateLayers.phase2.parent_lookup",
                "phase2.parent_lookup", currentTime,
                "nodeIndex={} label={} type={} inheritFlags=0x{:x} "
                "origParentIdx={} resolvedParentIdx={} parentLabel={} "
                "parentType={} parentInheritFlags=0x{:x} walkSteps={} "
                "independentLayerInherit={}",
                node.index,
                node.layerName.empty() ? std::string_view("<root>")
                                       : node.layerName,
                node.nodeType, static_cast<unsigned>(node.inheritFlags),
                origParentIdx, parentIdx,
                parent.layerName.empty() ? std::string_view("<root>")
                                         : parent.layerName,
                parent.nodeType,
                static_cast<unsigned>(parent.inheritFlags), walkSteps,
                independentLayerInherit ? 1 : 0);
        }

        void logFrameSelectionTrace(
            const std::string &motionPath,
            const std::shared_ptr<detail::MotionSnapshot> &activeMotion,
            const detail::MotionNode &node, double currentTime) {
            const auto &a = node.activeSlot();
            const auto &b = node.otherSlot();
            if(!detail::logoChainTraceEnabled(activeMotion) ||
               a.frameIndex < 0) {
                return;
            }
            const auto &compiled = *activeMotion->compiled;
            const auto describe = [&](const detail::MotionNode::ClipSlot &slot) {
                const auto &frame = *slot.frame;
                return fmt::format(
                    "[index={},time={:.3f},type={},visible={},src={},"
                    "opacity={:.6f},scale=({:.6f},{:.6f})]",
                    slot.frameIndex, frame.time, frame.type,
                    frame.visible ? 1 : 0,
                    compiled.source(static_cast<std::uint32_t>(frame.source)),
                    frame.opacity, frame.scaleX, frame.scaleY);
            };
            detail::logoChainTraceLogf(
                motionPath, "updateLayers.phase2.framesel", "0x6926B4",
                currentTime,
                "nodeIndex={} label={} type={} frameA{} frameB{} t={:.6f}",
                node.index,
                node.layerName.empty() ? std::string_view("<root>")
                                       : node.layerName,
                node.nodeType, describe(a), describe(b),
                node.timelineEvalRatio);
        }

        void logAccumFinalTrace(
            const std::string &motionPath,
            const std::shared_ptr<detail::MotionSnapshot> &activeMotion,
            const detail::MotionNode &node, const detail::MotionNode &parent,
            int parentIdx, double currentTime) {
            if(!detail::logoChainTraceEnabled(activeMotion)) {
                return;
            }
            detail::logoChainTraceLogf(
                motionPath, "updateLayers.phase2.accum_final",
                "phase2.accum_final", currentTime,
                "nodeIndex={} label={} type={} parentIdx={} parentLabel={} "
                "sample[visible={},opacity={:.3f},scale=({:.3f}"
                ",{:.3f}),localPos=({:.3f},{:.3f},{:.3f})] "
                "parentAccum[pos=({:.3f},{:.3f},{:.3f}),m=({:.3f},{:.3f},{:"
                ".3f},{:.3f}),opacity={},visible={}] "
                "accum[pos=({:.3f},{:.3f},{:.3f}),m=({:.3f},{:.3f},{:.3f},{"
                ":.3f}),scale=({:.3f},{:.3f}),opacity={},visible={},active="
                "{}]",
                node.index,
                node.layerName.empty() ? std::string_view("<root>")
                                       : node.layerName,
                node.nodeType, parentIdx,
                parent.layerName.empty() ? std::string_view("<root>")
                                         : parent.layerName,
                node.activeSlot().frame->visible ? 1 : 0,
                node.interpolatedCache.opacity, node.interpolatedCache.scaleX,
                node.interpolatedCache.scaleY, node.interpolatedCache.x,
                node.interpolatedCache.y, node.interpolatedCache.z,
                parent.accumulated.posX, parent.accumulated.posY,
                parent.accumulated.posZ, parent.accumulated.m11,
                parent.accumulated.m21, parent.accumulated.m12,
                parent.accumulated.m22, parent.accumulated.opacity,
                parent.accumulated.visible ? 1 : 0, node.accumulated.posX,
                node.accumulated.posY, node.accumulated.posZ,
                node.accumulated.m11, node.accumulated.m21,
                node.accumulated.m12, node.accumulated.m22,
                node.accumulated.scaleX, node.accumulated.scaleY,
                node.accumulated.opacity, node.accumulated.visible ? 1 : 0,
                node.accumulated.active ? 1 : 0);
        }

        // Return true when the node is done for this pass.
        bool resolveLayerVisibility(detail::MotionNode &node,
                                    const detail::MotionNode &parent) {
            const auto &frame = *node.activeSlot().frame;
            auto &out = node.accumulated;
            if(!frame.visible) {
                out = parent.accumulated;
                out.active = false;
                out.dirty |= node.flags != 0;
                // An empty structural group keeps its parent's visibility.
                out.visible = out.visible && node.isStructuralGroup;
                return true;
            }
            if(frame.hasSync) {
                const int blendMode = out.blendMode;
                out = parent.accumulated;
                out.blendMode = blendMode;
                out.active = false;
                out.dirty |= node.flags != 0;
                return true;
            }
            out.dirty = true;
            out.visible = out.active = parent.accumulated.visible;
            return false;
        }

        void projectNodePosition(detail::MotionNode &node,
                                 const detail::MotionNode &parent) {
            if(parent.meshType != 0) {
                applyParentMeshDeform(parent, node);
            }

            auto &out = node.accumulated;
            const auto &p = parent.accumulated;
            const bool xz = parent.coordinateMode != 0;
            const double x = out.posX, y = xz ? out.posZ : out.posY;
            out.posX = p.m11 * x + p.m12 * y + p.posX;
            const double projected = p.m21 * x + p.m22 * y;
            out.posY = (xz ? out.posY : projected) + p.posY;
            out.posZ = (xz ? projected : out.posZ) + p.posZ;
            applyGroundCorrection(node, parent);
        }

        void applyInheritedOpacity(detail::MotionNode::AccumulatedState &out,
                                   const detail::MotionNode::AccumulatedState &parentAccum,
                                   const detail::MotionNode::AccumulatedState &rootAccum,
                                   int flags, bool independentLayerInherit) {
            if(flags & 0x400) {
                out.opacity = parentAccum.opacity * out.opacity / 255;
            } else if(!independentLayerInherit) {
                out.opacity = rootAccum.opacity * out.opacity / 255;
            }
        }

        void applyInheritedChannels(detail::MotionNode::AccumulatedState &out,
                                    const detail::MotionNode::AccumulatedState &from,
                                    int flags) {
            if(flags & 0x004) out.flipX ^= from.flipX;
            if(flags & 0x008) out.flipY ^= from.flipY;
            if(flags & 0x010) out.angle += from.angle;
            if(flags & 0x020) out.scaleX *= from.scaleX;
            if(flags & 0x040) out.scaleY *= from.scaleY;
            if(flags & 0x080) out.slantX += from.slantX;
            if(flags & 0x100) out.slantY += from.slantY;
        }

        void removeRootChannelsIfPartial(
            detail::MotionNode::AccumulatedState &out,
            const detail::MotionNode::AccumulatedState &rootAccum, int flags,
            bool full, bool independentLayerInherit) {
            if(full || independentLayerInherit) {
                return;
            }
            if(flags & 0x004) out.flipX ^= rootAccum.flipX;
            if(flags & 0x008) out.flipY ^= rootAccum.flipY;
            if(flags & 0x010) out.angle -= rootAccum.angle;
            if(flags & 0x020) out.scaleX /= rootAccum.scaleX;
            if(flags & 0x040) out.scaleY /= rootAccum.scaleY;
            if(flags & 0x080) out.slantX -= rootAccum.slantX;
            if(flags & 0x100) out.slantY -= rootAccum.slantY;
        }

        void composeLocalMatrix(detail::MotionNode &node,
                                detail::MotionNode::AccumulatedState &out,
                                const detail::MotionNode::AccumulatedState &parentAccum,
                                const detail::MotionNode::AccumulatedState &rootAccum,
                                int flags, bool full,
                                bool independentLayerInherit) {
            Affine2x3 local = { 1, 0, 0, 1, 0, 0 };
            applyLocalTransform(local, node);
            if(!full && independentLayerInherit) {
                out.m11 = local[0];
                out.m21 = local[1];
                out.m12 = local[2];
                out.m22 = local[3];
            } else {
                // The root corrects the scalar channels only. The matrix must
                // come from the parent, to keep all ancestors in the geometry.
                if(!full) applyInheritedChannels(out, rootAccum, flags);
                out.m11 = parentAccum.m11 * local[0] + parentAccum.m12 * local[1];
                out.m21 = parentAccum.m21 * local[0] + parentAccum.m22 * local[1];
                out.m12 = parentAccum.m11 * local[2] + parentAccum.m12 * local[3];
                out.m22 = parentAccum.m21 * local[2] + parentAccum.m22 * local[3];
                if(full) applyInheritedChannels(out, parentAccum, flags);
            }
        }

        void composeLayerTransforms(
            detail::MotionNode &node, const detail::MotionNode &parent,
            const detail::MotionNode::AccumulatedState &rootAccum,
            bool independentLayerInherit) {
            projectNodePosition(node, parent);

            auto &out = node.accumulated;
            const auto &p = parent.accumulated;
            const int flags = node.inheritFlags;
            applyInheritedOpacity(out, p, rootAccum, flags,
                                  independentLayerInherit);
            const bool full = (flags & 0x1FC) == 0x1FC;
            if(!full) applyInheritedChannels(out, p, flags);
            // Remove root channels only while building the partial local matrix.
            removeRootChannelsIfPartial(out, rootAccum, flags, full,
                                          independentLayerInherit);
            composeLocalMatrix(node, out, p, rootAccum, flags, full,
                               independentLayerInherit);
        }
    } // namespace

    // sbec:section BEGIN Evaluate Child Layers
    // Phase 2: Main node evaluation loop (non-root nodes)
    void Player::updateLayersPhase2_MainLoop(double currentTime) {
        auto &nodes = _runtime->nodes;
        const std::string motionPath = _runtime->activeMotion
            ? _runtime->activeMotion->path
            : std::string();
        const bool emoteLike = detail::isEmoteLikeMotion(*_runtime);
        writeRootEvalLim(*_runtime);
        for(size_t i = 1; i < nodes.size(); ++i) {
            auto &node = nodes[i];

            const int origParentIdx = node.parentIndex;
            const ParentLookup parentLookup =
                resolveParentIndex(*_runtime, node);
            const int parentIdx = parentLookup.parentIndex;
            const auto &parent = nodes[parentIdx];

            // A node's effective region comes from the resolved parent: sized
            // parents use their own rectangle, while unsized motion/layout/clip
            // parents pass through the inherited region. Sentinel coordinates use
            // that same parent-local frame.
            const auto nodeLim = detail::effectiveNodeLim(
                _runtime->nodeRegions[parentIdx],
                parent.clipW, parent.clipH, parent.originX, parent.originY);
            _runtime->nodeRegions[i] = nodeLim;

            // REF getTickByIdx returns -1 for an absent parameter axis;
            // parameterized nodes then have isNeedDraw=false. Do not select
            // their frameList using the ordinary player time instead.
            if(hideNodeForAbsentParameter(node, parent)) {
                continue;
            }

            logParentLookupTrace(motionPath, _runtime->activeMotion, node,
                                   parent, origParentIdx, parentIdx,
                                   parentLookup.walkSteps,
                                   _independentLayerInherit, currentTime);

            // Reset stencilType to the authored base each phase; frame-list
            // type belongs to the active slot and must not overwrite stencilType.
            node.stencilType = node.stencilTypeBase;

            const double time = nodeTime(node, currentTime, emoteLike);
            selectFrames(node, time);
            logFrameSelectionTrace(motionPath, _runtime->activeMotion, node,
                                   currentTime);
            const auto &compiled =
                _runtime->nodeMotion ? *_runtime->nodeMotion
                                     : *_runtime->activeMotion->compiled;
            if(!evaluateTimeline(compiled, node,
                                 node.groundCorrection ||
                                     parent.accumulated.dirty,
                                 time, nodeLim)) {
                continue;
            }
            refreshSourceGeometry(node, _runtime->activeMotion,
                                  node.interpolatedCache.source);
    // sbec:section END Evaluate Child Layers

            // sbec:section BEGIN Resolve Layer Visibility
            if(resolveLayerVisibility(node, parent)) {
                continue;
            }
            // sbec:section END Resolve Layer Visibility
            // sbec:section BEGIN Compose Layer Transforms
            composeLayerTransforms(node, parent, nodes[0].accumulated,
                                   _independentLayerInherit);
            // sbec:section END Compose Layer Transforms

            logAccumFinalTrace(motionPath, _runtime->activeMotion, node, parent,
                                 parentIdx, currentTime);
        }
    }


} // namespace motion
