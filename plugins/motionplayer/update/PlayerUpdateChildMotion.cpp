// PlayerUpdateChildMotion.cpp — updateLayers motion sub-node phase
#include "PlayerUpdateLayersInternal.h"

namespace motion {
    struct Player::ChildMotionUpdate {
        Player &parent;
        detail::MotionNode &mn;
        const std::string &motionPath;
        double currentTime;

        struct Orientation {
            bool specified = false;
            double angle = 0.0;
        };

        [[nodiscard]] const detail::CompiledMotion &compiled() const {
            return *parent._runtime->nodeMotion;
        }

        [[nodiscard]] std::string_view sourceName() const {
            return parent._runtime->sourceName(mn.activeSlot().frame->source);
        }

        // sbec:section BEGIN Trace Child Playback
        bool traceEnabled(double start) const {
            return detail::logoSnapshotMarkEnabledForPath(motionPath) &&
                motionPath.find("m2logo.mtn") != std::string::npos &&
                currentTime >= start && currentTime <= 50.0;
        }

        void traceBinding(Player &child, std::string_view src) const {
            if(!traceEnabled(0.0))
                return;
            std::fprintf(stderr,
                         "SNAPPLAY frame=%.3f nodeIndex=%d src=%.*s "
                         "childMotionKey=%s childActiveMotion=%s "
                         "childNodesBuilt=%d childPlaying=%d\n",
                         currentTime, mn.index, static_cast<int>(src.size()),
                         src.data(),
                         detail::narrow(child.getMotion()).c_str(),
                         child._runtime && child._runtime->activeMotion
                             ? child._runtime->activeMotion->path.c_str()
                             : "<none>",
                         child._runtime && child._runtime->nodes.size() > 1 ? 1
                                                                            : 0,
                         child._allplaying ? 1 : 0);
        }

        void traceProgress(Player &child) const {
            if(!traceEnabled(30.0))
                return;
            const auto *activeClip = child.selectActiveClip();
            const auto activeClipLabel =
                activeClip && child._runtime && child._runtime->activeMotion
                ? child._runtime->activeMotion->compiled->string(
                      activeClip->label)
                : std::string_view{};
            const auto src = sourceName();
            std::fprintf(
                stderr,
                "SNAPCHILD phase=runtime frame=%.3f nodeIndex=%d "
                "src=%.*s parameterizeIndex=%d childActiveMotion=%s "
                "childMotionKey=%s childClip=%.*s childAllPlaying=%d "
                "childQueuing=%d childNodesBuilt=%d childNodeCount=%zu "
                "childNeedsAssignImages=%d\n",
                currentTime, mn.index,
                src.empty() ? 6 : static_cast<int>(src.size()),
                src.empty() ? "<none>" : src.data(),
                mn.parameterizeIndex,
                child._runtime && child._runtime->activeMotion
                    ? child._runtime->activeMotion->path.c_str()
                    : "<none>",
                detail::narrow(child.getMotion()).c_str(),
                activeClipLabel.empty() ? 6
                                        : static_cast<int>(activeClipLabel.size()),
                activeClipLabel.empty() ? "<none>" : activeClipLabel.data(),
                child._allplaying ? 1 : 0, child._queuing ? 1 : 0,
                child._runtime && child._runtime->nodes.size() > 1 ? 1 : 0,
                child._runtime ? child._runtime->nodes.size() : 0,
                child._needsInternalAssignImages ? 1 : 0);
        }
        // sbec:section END Trace Child Playback

        // sbec:section BEGIN Bind and Synchronize Child Motion
        void synchronize(Player &child) const {
            if(!child._allplaying || !child._queuing)
                return;
            double childTime = parent._frameLoopTime -
                mn.activeSlot().frame->time +
                compiled()
                    .subMotion(mn.activeSlot().frame->subMotionIndex)
                    .motionTimeOffset;
            if(parent._frameLastTime < 0.0) {
                double loopEnd = child._loopTime;
                if(loopEnd >= 0.0) {
                    childTime = detail::wrapTimelineCurrentTimeValue(
                        childTime, child._cachedTotalFrames, loopEnd);
                }
            }
            double totalFrames = child._cachedTotalFrames;
            childTime = std::max(childTime, 0.0);
            child._frameLoopTime = childTime;
            if(childTime > totalFrames)
                childTime = totalFrames;
            child._clampedEvalTime = childTime;
            child._allplaying = true;
            child._queuing = true;
            if(!parent._queuing) {
                child._needsInternalAssignImages = true;
            }
        }

        void bind(Player &child, int priorDraw) const {
            const auto src = sourceName();
            mn.flags |= 1;
            // Accept name, character/name, and prefix/character/name.
            auto part = [&](size_t start) {
                return src.substr(start, src.find('/', start) - start);
            };
            const auto first = src.find('/');
            const auto second =
                first == std::string_view::npos ? first
                                                : src.find('/', first + 1);
            const bool prefixed = second != std::string_view::npos;
            const auto character = part(prefixed ? first + 1 : 0);
            const auto motion = first == std::string_view::npos
                ? src
                : part((prefixed ? second : first) + 1);
            child.setChara(detail::widen(character));
            child.onFindMotion(
                detail::widen(motion),
                compiled()
                        .subMotion(mn.activeSlot().frame->subMotionIndex)
                        .motionFlags |
                    priorDraw);
            if(!child._stealthMotion.IsEmpty()) {
                child.onFindMotion(child._stealthMotion, PlayFlagStealth);
                child._stealthMotion.Clear();
            }

            traceBinding(child, src);
            synchronize(child);
        }
        // sbec:section END Bind and Synchronize Child Motion

        // sbec:section BEGIN Resolve Child Orientation
        double interpolatedOffset(double parentTime) const {
            const auto &img = compiled();
            const auto &activeSubMotion =
                img.subMotion(mn.activeSlot().frame->subMotionIndex);
            const auto &otherSubMotion =
                img.subMotion(mn.otherSlot().frame->subMotionIndex);
            const double dofst = activeSubMotion.motionDofst;

            // Interpolate dofst across active and other slots during crossfade.
            double angleOffset = dofst;
            if(activeSubMotion.motionDocmpl && mn.activeSlot().frame->interpolates() &&
               mn.otherSlot().frame->visible && otherSubMotion.motionDt != 0) {
                double currentStart = mn.activeSlot().frame->time;
                double otherStart = mn.otherSlot().frame->time;
                double denom = otherStart - currentStart;
                double ratio = (parentTime - currentStart) / denom;
                const auto easing =
                    img.easingCurves(mn.activeSlot().frame->curvesIndex).acc;
                if(!easing.empty()) {
                    ratio = evaluateBezierCurve(easing, ratio);
                }
                double otherDofst = otherSubMotion.motionDofst;
                if(dofst >= otherDofst) {
                    if(dofst - otherDofst > 180.0)
                        otherDofst += 360.0;
                } else {
                    if(otherDofst - dofst > 180.0)
                        otherDofst -= 360.0;
                }
                angleOffset = otherDofst * ratio + dofst * (1.0 - ratio);
                if(angleOffset < 0.0)
                    angleOffset += 360.0;
                if(angleOffset >= 360.0)
                    angleOffset -= 360.0;
            }

            return angleOffset;
        }

        Orientation angleFromDeltaMode(int effectiveMode,
                                       double angleOffset,
                                       double parentTime) const {
            std::array<double, 3> delta{ mn.deltaPosX, mn.deltaPosY,
                                         mn.deltaPosZ };
            if(effectiveMode == 3) {
                if(!mn.activeSlot().frame->interpolates() || !mn.otherSlot().frame->visible)
                    return {};
                delta = crossfadeDelta(compiled(), mn, parentTime);
            }
            double computedAngle = 0.0;
            if(mn.coordinateMode == 0 || mn.coordinateMode == 1)
                computedAngle = angleOffset +
                    std::atan2(delta[1 + mn.coordinateMode], delta[0]) *
                        360.0 / 6.28318531;
            return { true, computedAngle };
        }

        Orientation angleFromTarget(double angleOffset) const {
            const int targetIdx =
                compiled()
                    .subMotion(mn.activeSlot().frame->subMotionIndex)
                    .motionTarget;
            if(targetIdx < 0)
                return {};
            const auto &target = parent._runtime->nodes[targetIdx];
            double dy;
            const double dx =
                target.accumulated.posX - mn.accumulated.posX;
            if(mn.coordinateMode == 1) {
                dy = target.accumulated.posZ - mn.accumulated.posZ;
            } else if(mn.coordinateMode == 0) {
                dy = target.accumulated.posY - mn.accumulated.posY;
            } else {
                return { true, 0.0 };
            }
            double computedAngle =
                angleOffset + std::atan2(dy, dx) * 360.0 / 6.28318531;
            return { true, computedAngle };
        }

        Orientation orientation(const Player &child, double parentTime) const {
            const auto &activeSubMotion =
                compiled().subMotion(mn.activeSlot().frame->subMotionIndex);
            int angleMode = activeSubMotion.motionDt;
            const double dofst = activeSubMotion.motionDofst;

            const double angleOffset = interpolatedOffset(parentTime);
            // On the first frame, fall through from delta mode (2) to
            // crossfade derivative mode (3) because no prior delta exists.
            int effectiveMode = angleMode;
            if(angleMode == 2 && child._noUpdateYet) {
                effectiveMode = 3;
            }

            Orientation result;
            switch(effectiveMode) {
                case 1:
                    result = { true, dofst + mn.accumulated.angle };
                    break;
                case 2:
                case 3:
                    result = angleFromDeltaMode(effectiveMode, angleOffset,
                                                parentTime);
                    break;
                case 4:
                    result = angleFromTarget(angleOffset);
                    break;
                default:
                    break;
            }
            // Keep the authored angle for mode 1.
            if(effectiveMode != 1) {
                while(result.angle < 0.0)
                    result.angle += 360.0;
                while(result.angle >= 360.0)
                    result.angle -= 360.0;
            }

            return result;
        }
        // sbec:section END Resolve Child Orientation

        // sbec:section BEGIN Apply Wrapper Transform
        // Apply local origin offset in the node's coordinate plane.
        void applyLocalOriginOffset(double &posX, double &posY,
                                    double &posZ) const {
            const double originX = mn.activeSlot().frame->ox;
            const double originY = mn.activeSlot().frame->oy;
            if(originX == 0.0 && originY == 0.0) {
                return;
            }
            const double negOY = -originY;
            const double vx =
                mn.accumulated.m12 * negOY - originX * mn.accumulated.m11;
            const double vy =
                mn.accumulated.m22 * negOY - originX * mn.accumulated.m21;
            if(mn.coordinateMode == 1) {
                posX += vx;
                posZ += vy;
            } else {
                posX += vx;
                posY += vy;
            }
        }

        void copyPoseToChildDelta(Player &child, detail::MotionNode &cr,
                                  Orientation rotation) const {
            const auto &pose = mn.accumulated;
            cr.delta.flipX = pose.flipX;
            cr.delta.flipY = pose.flipY;
            if(cr.delta.scaleX != pose.scaleX ||
               cr.delta.scaleY != pose.scaleY) {
                cr.delta.scaleX = pose.scaleX;
                cr.delta.scaleY = pose.scaleY;
            }
            if(cr.delta.slantX != pose.slantX ||
               cr.delta.slantY != pose.slantY) {
                cr.delta.slantX = pose.slantX;
                cr.delta.slantY = pose.slantY;
            }
            cr.delta.opacity = pose.opacity;
            cr.delta.activeOverride = pose.active;
            cr.delta.visibleOverride = pose.visible;
            std::memcpy(&child._parentColorPacked, mn.colorBytes,
                        sizeof(uint32_t));
            child._zFactor = parent._zFactor;
            if(rotation.specified && !child._runtime->isEmoteMode &&
               cr.delta.angle != rotation.angle)
                cr.delta.angle = rotation.angle;
        }

        void applyParentMatrix(Player &child, detail::MotionNode &cr,
                               Orientation rotation) const {
            // Propagate parent 2x2 matrix to the child root node.
            if(rotation.specified || rotation.angle == mn.accumulated.angle ||
               child._directEdit) {
                cr.accumulated.m11 = mn.accumulated.m11;
                cr.accumulated.m12 = mn.accumulated.m12;
                cr.accumulated.m21 = mn.accumulated.m21;
                cr.accumulated.m22 = mn.accumulated.m22;
            } else {
                // Rotate by the angle delta between computed and accumulated
                // angle.
                double delta = (rotation.angle - mn.accumulated.angle) *
                    3.14159265 * 2.0 / 360.0;
                if(mn.accumulated.flipX != mn.accumulated.flipY)
                    delta = -delta;
                const double c = std::cos(delta);
                const double s = std::sin(delta);
                cr.accumulated.m11 =
                    c * mn.accumulated.m11 + s * mn.accumulated.m12;
                cr.accumulated.m12 =
                    c * mn.accumulated.m12 - mn.accumulated.m11 * s;
                cr.accumulated.m21 =
                    c * mn.accumulated.m21 + s * mn.accumulated.m22;
                cr.accumulated.m22 =
                    c * mn.accumulated.m22 - mn.accumulated.m21 * s;
            }
        }

        void applyRoot(Player &child, Orientation rotation) const {
            if(child._runtime->nodes.empty())
                return;
            double posX = mn.accumulated.posX;
            double posY = mn.accumulated.posY;
            double posZ = mn.accumulated.posZ;

            applyLocalOriginOffset(posX, posY, posZ);

            auto &cr = child._runtime->nodes[0];
            cr.delta.posX = posX;
            cr.delta.posY = posY;
            cr.delta.posZ = posZ;

            copyPoseToChildDelta(child, cr, rotation);
            applyParentMatrix(child, cr, rotation);
            cr.delta.dirty = true;
        }
        // sbec:section END Apply Wrapper Transform

        // sbec:section BEGIN Advance Child Playback
        void advanceEmote(Player &child, size_t i) const {
            const auto &nodes = parent._runtime->nodes;
            child._externalMeshParents.clear();
            int meshParentIndex = mn.meshCombineEnabled ? static_cast<int>(i)
                                                        : mn.meshAncestorIndex;
            for(int guard = 0; meshParentIndex >= 0 &&
                meshParentIndex < static_cast<int>(nodes.size()) && guard < 256;
                ++guard) {
                const auto &meshParent =
                    nodes[static_cast<size_t>(meshParentIndex)];
                child._externalMeshParents.push_back(&meshParent);
                if(meshParent.meshAncestorIndex == meshParentIndex) {
                    break;
                }
                meshParentIndex = meshParent.meshAncestorIndex;
            }
            // Preserve the full nearest-to-farthest chain across
            // nested Players. The child first traverses this Player's
            // local mesh parents, then the mesh parents inherited by
            // this Player from its own wrapper.
            child._externalMeshParents.insert(
                child._externalMeshParents.end(),
                parent._externalMeshParents.begin(),
                parent._externalMeshParents.end());
            child._clampedEvalTime = 0.0;
            try {
                child.frameProgress(0.0);
            } catch(...) {
                child._externalMeshParents.clear();
                throw;
            }
            child._externalMeshParents.clear();
        }

        void advance(Player &child, size_t i) const {
            const bool emoteLike = detail::isEmoteLikeMotion(*parent._runtime);
            traceProgress(child);
            if(child._runtime && !child._runtime->nodes.empty()) {
                auto &cr = child._runtime->nodes[0];
                // Propagate parent clip and visibility metadata to the child
                // root.
                cr.parentClipIndex = mn.parentClipIndex;
                // E-mote child Players own separate node indices; do not copy
                // parent-tree node indices into a child tree.
                if(emoteLike) {
                    cr.visibleAncestorIndex = -1;
                } else if(mn.meshCombineEnabled) {
                    cr.visibleAncestorIndex = static_cast<int>(i);
                } else {
                    cr.visibleAncestorIndex = mn.visibleAncestorIndex;
                }
                cr.forceVisible = mn.forceVisible;
            }
            // A child motion's effective region is the wrapper node's current
            // (originX, originY, width, height). A zero-sized wrapper falls
            // back to the child PSB's screenSize.
            const auto inheritedWrapperLim =
                (i < parent._runtime->nodeRegions.size())
                ? parent._runtime->nodeRegions[i]
                : parent._runtime->logicalScreen;
            child._runtime->wrapperLim =
                detail::effectiveNodeLim(inheritedWrapperLim, mn.clipW,
                                         mn.clipH, mn.originX, mn.originY);

            if(emoteLike)
                advanceEmote(child, i);
            else
                child.frameProgress(parent._frameLastTime);
        }

        // Bind and apply the wrapper pose to the child. Return true when
        // the slot is done and the caller must stop without advancing.
        bool prepareChild(Player &child, bool emoteLike, int priorDraw,
                          bool bootstrap) const {
            if(!mn.activeSlot().frame->visible) {
                child._allplaying = false;
                if(child._runtime) {
                    child._runtime->timelines.clear();
                    child.resetNodeTreeForBuild();
                }
                return true;
            }
            // A replay clears inherited inputs on an E-mote child.
            if(mn.activeSlot().frame->source != 0 &&
               ((mn.flags & 1) || bootstrap ||
                (!emoteLike && (priorDraw & 5))))
                bind(child, priorDraw);
            if(child._runtime) {
                const double time = mn.parameterEntry
                    ? mn.parameterEntry->value
                    : parent._clampedEvalTime;
                applyRoot(child, orientation(child, time));
            }
            return false;
        }

        void update(size_t index, bool emoteLike) const {
            auto *child = mn.getChildPlayer();
            if(!child)
                return;
            // Use the wrapper flag. The parameter mode can stay unchanged
            // across a slot switch.
            const int priorDraw = mn.tjsLayerObject
                ? mn.priorDraw
                : static_cast<int>(parent._priorDraw);
            const bool bootstrap =
                !child->hasActiveMotion() && mn.activeSlot().frame->source != 0;
            if(priorDraw || mn.accumulated.visible || bootstrap) {
                if(prepareChild(*child, emoteLike, priorDraw, bootstrap)) {
                    return;
                }
            }
            // A skipped binding still advances the child. Resolve it again
            // after binding.
            if(auto *active = mn.getChildPlayer(); active && active->_runtime)
                advance(*active, index);
        }
        // sbec:section END Advance Child Playback
    };

    // sbec:section BEGIN Visit Motion Wrappers
    void Player::updateLayersPhase3_MotionSubNode(double currentTime) {
        auto &nodes = _runtime->nodes;
        const auto motionPath = _runtime->activeMotion
            ? _runtime->activeMotion->path
            : std::string{};
        const bool emoteLike = detail::isEmoteLikeMotion(*_runtime);
        // Process nested motion sub-nodes (nodeType 3) when not in E-mote mode.
        if(_runtime->isEmoteMode)
            return;

        for(size_t i = 1; i < nodes.size(); ++i) {
            auto &mn = nodes[i];
            if(mn.nodeType != 3)
                continue;
            // An unresolved parameter axis hides its node in phase 2. E-mote
            // child progress must also stop at an invisible wrapper; otherwise
            // a hidden self-referencing submotion can recursively re-enter the
            // same clip without producing a drawable frame.
            if(emoteLike && !mn.accumulated.visible)
                continue;

            ChildMotionUpdate{ *this, mn, motionPath, currentTime }.update(
                i, emoteLike);
        }
    }
    // sbec:section END Visit Motion Wrappers

} // namespace motion
