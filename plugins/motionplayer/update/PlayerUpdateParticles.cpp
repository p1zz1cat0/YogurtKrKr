// PlayerUpdateParticles.cpp — updateLayers particle emitter and particle system
#include "PlayerUpdateLayersInternal.h"

namespace motion {
    // sbec:section BEGIN Update Emitter Bindings and Offsets
    void Player::updateLayersPhase3_ParticleEmitter() {
        auto &nodes = _runtime->nodes;
        // Update particle emitter nodes (nodeType 6) when not in E-mote mode.
        if(_runtime->isEmoteMode)
            return;

        for(size_t ei = 1; ei < nodes.size(); ++ei) {
            auto &en = nodes[ei];
            if(en.nodeType != 6)
                continue;
            updateParticleEmitterNode(en);
        }
    }

    void Player::updateParticleEmitterNode(detail::MotionNode &en) {
        auto &emitter = en.ensureParticlePayload();
        const auto &slot = en.activeSlot();
        const auto &frame = *slot.frame;
        if(!en.accumulated.active || !frame.visible || frame.source == 0) {
            emitter.emitterActive = false;
            emitter.emitterSource = 0;
            emitter.emitterTimer = 0.0;
            return;
        }

        // A zero flag byte prevents rebinding even if the source changes.
        if(!en.flags ||
           (emitter.emitterActive && emitter.emitterSource == frame.source)) {
            emitter.emitterTimer += _frameLastTime;
        } else {
            emitter.emitterActive = true;
            emitter.emitterSource = frame.source;
            const double time =
                en.parameterEntry ? en.parameterEntry->value : _frameLoopTime;
            emitter.emitterTimer =
                (time - frame.time) +
                _runtime->nodeMotion->subMotion(frame.subMotionIndex)
                    .motionTimeOffset;
        }

        updateParticleEmitterOffset(en, emitter, slot);
    }

    void Player::updateParticleEmitterOffset(
        detail::MotionNode &en, detail::ParticleNodePayload &emitter,
        const detail::MotionNode::ClipSlot &slot) {
        auto &nodes = _runtime->nodes;
        const auto &frame = *slot.frame;
        const auto &compiled = *_runtime->nodeMotion;
        emitter.emitterOffsetActive = false;
        switch(compiled.particle(frame.particleIndex).prtTrigger) {
            case 4: {
                const int i =
                    compiled.subMotion(frame.subMotionIndex).motionTarget;
                if(i < 0 || static_cast<size_t>(i) >= nodes.size())
                    break;
                const auto &target = nodes[i].accumulated;
                emitter.emitterOffsetActive = true;
                emitter.emitterOffsetX = target.posX - en.accumulated.posX;
                emitter.emitterOffsetY = target.posY - en.accumulated.posY;
                emitter.emitterOffsetZ = target.posZ - en.accumulated.posZ;
                break;
            }
            case 2:
                if(!_noUpdateYet && emitter.emitterTimer != 0.0) {
                    emitter.emitterOffsetActive = true;
                    emitter.emitterOffsetX = en.deltaPosX;
                    emitter.emitterOffsetY = en.deltaPosY;
                    emitter.emitterOffsetZ = en.deltaPosZ;
                    break;
                }
                [[fallthrough]];
            case 3:
                if(frame.interpolates() && en.otherSlot().frame->visible) {
                    const auto delta =
                        crossfadeDelta(compiled, en, _clampedEvalTime);
                    emitter.emitterOffsetActive = true;
                    emitter.emitterOffsetX = delta[0];
                    emitter.emitterOffsetY = delta[1];
                    emitter.emitterOffsetZ = delta[2];
                }
                break;
        }
    }
    // sbec:section END Update Emitter Bindings and Offsets

    struct Player::ParticleUpdate {
        Player &parent;
        detail::MotionNode &pn;
        const double dt;
        detail::ParticleNodePayload &particle = pn.ensureParticlePayload();
        const detail::CompiledMotion &compiled = *parent._runtime->nodeMotion;
        const detail::ParticlePayloadRecord &prtFrame =
            compiled.particle(pn.activeSlot().frame->particleIndex);
        static constexpr double PI = 3.14159265358979323846;

        struct Offset {
            double x, y, z;
        };

        // sbec:section BEGIN Inherit Parent Motion
        void translateChildren(int childCount) const {
            for(int ci = 0; ci < childCount; ++ci) {
                auto *child = pn.getParticleChild(ci);
                if(!child || !child->_runtime || child->_runtime->nodes.empty())
                    continue;
                auto &cr = child->_runtime->nodes[0];
                cr.accumulated.posX += pn.deltaPosX;
                cr.accumulated.posY += pn.deltaPosY;
                cr.accumulated.posZ += pn.deltaPosZ;
            }
        }

        struct MatrixDelta {
            double curM11, curM21, curM12, curM22;
            double t11, t12, t21, t22;
            double angleDelta;
        };

        bool matrixChanged(double curM11, double curM21, double curM12,
                           double curM22) const {
            return curM11 != particle.prevM11 || curM21 != particle.prevM21 ||
                   curM12 != particle.prevM12 || curM22 != particle.prevM22;
        }

        MatrixDelta computeMatrixDelta(double curM11, double curM21,
                                       double curM12, double curM22) const {
            const double det = particle.prevM11 * particle.prevM22 -
                particle.prevM12 * particle.prevM21;
            const double id = 1.0 / det;
            const double id_m22 = particle.prevM22 * id;
            const double id_m21 = particle.prevM21 * id;
            const double id_m12 = particle.prevM12 * id;
            const double id_m11 = particle.prevM11 * id;
            const double t11 = curM11 * id_m22 - curM21 * id_m12;
            const double t12 = curM21 * id_m11 - curM11 * id_m21;
            const double t21 = curM12 * id_m22 - curM22 * id_m12;
            const double t22 = curM22 * id_m11 - curM12 * id_m21;

            const double curAngle = pn.accumulated.angle;
            double angleDelta = curAngle - particle.prevParticleAngle;
            if(pn.accumulated.flipX != pn.accumulated.flipY)
                angleDelta = -angleDelta;
            particle.prevParticleAngle = curAngle;

            return { curM11, curM21, curM12, curM22,
                     t11, t12, t21, t22, angleDelta };
        }

        void applyChildAngle(Player &child, detail::MotionNode &cr,
                             double angleDelta) const {
            // Rotate child angle unless directEdit manages it.
            if(child._directEdit) {
                return;
            }
            double cAngle = cr.accumulated.angle + angleDelta;
            while(cAngle < 0.0)
                cAngle += 360.0;
            while(cAngle >= 360.0)
                cAngle -= 360.0;
            cr.accumulated.angle = cAngle;
        }

        void applyChildPosition(detail::MotionNode &cr,
                                const MatrixDelta &delta, int coordMode,
                                double posXref, double posYref,
                                double posZref, double dPosX, double dPosY,
                                double dPosZ) const {
            // Transform child position by parent matrix delta.
            if(coordMode == 1) {
                double px = cr.accumulated.posX - posXref + dPosX;
                double pz = cr.accumulated.posZ - posZref + dPosZ;
                cr.accumulated.posX = posXref + delta.t11 * px + delta.t12 * pz;
                cr.accumulated.posZ = posZref + delta.t21 * px + delta.t22 * pz;
                cr.accumulated.posY += dPosY;
            } else {
                // 2D mode swaps X and Z components.
                double px = cr.accumulated.posX - posXref + dPosX;
                double py = cr.accumulated.posY - posYref + dPosY;
                cr.accumulated.posX = cr.accumulated.posZ + dPosZ;
                cr.accumulated.posY = posYref + delta.t21 * px + delta.t22 * py;
                cr.accumulated.posZ = posXref + delta.t11 * px + delta.t12 * py;
            }
        }

        void applyChildVelocity(Player &child, const MatrixDelta &delta,
                                int coordMode) const {
            // Transform child velocity by parent matrix delta.
            double vx = child._cameraVelocityX;
            double vy = (coordMode == 1) ? child._cameraVelocityZ
                                         : child._cameraVelocityY;
            double nvx = delta.t11 * vx + delta.t12 * vy;
            double nvy = delta.t21 * vx + delta.t22 * vy;
            child._cameraVelocityX = nvx;
            if(coordMode == 1)
                child._cameraVelocityZ = nvy;
            else
                child._cameraVelocityY = nvy;
        }

        void inheritMotion() const {
            const int childCount = pn.getParticleCount();
            if(particle.particleInheritVelocity != 2 || childCount < 1)
                return;
            const double curM11 = pn.accumulated.m11,
                         curM21 = pn.accumulated.m21;
            const double curM12 = pn.accumulated.m12,
                         curM22 = pn.accumulated.m22;

            if(!pn.activeSlot().frame->visible || !particle.particleInheritAngle ||
               !matrixChanged(curM11, curM21, curM12, curM22)) {
                translateChildren(childCount);
                return;
            }
            const MatrixDelta delta =
                computeMatrixDelta(curM11, curM21, curM12, curM22);

            const double posXref = pn.accumulated.posX;
            const double posYref = pn.accumulated.posY;
            const double posZref = pn.accumulated.posZ;
            const double dPosX = pn.deltaPosX, dPosY = pn.deltaPosY;
            const double dPosZ = pn.deltaPosZ;

            for(int ci = 0; ci < childCount; ++ci) {
                auto *child = pn.getParticleChild(ci);
                if(!child || !child->_runtime || child->_runtime->nodes.empty())
                    continue;
                auto &cr = child->_runtime->nodes[0];

                applyChildAngle(*child, cr, delta.angleDelta);

                const int coordMode = pn.coordinateMode;
                applyChildPosition(cr, delta, coordMode, posXref, posYref,
                                   posZref, dPosX, dPosY, dPosZ);
                applyChildVelocity(*child, delta, coordMode);
            }
            particle.prevM11 = delta.curM11;
            particle.prevM21 = delta.curM21;
            particle.prevM12 = delta.curM12;
            particle.prevM22 = delta.curM22;
        }
        // sbec:section END Inherit Parent Motion

        // sbec:section BEGIN Count Emissions
        // Equal endpoints must not consume a shared random value.
        double sample(double low, double high) const {
            return low == high ? low : low + (high - low) * parent.random();
        }

        double nextInterval() const {
            return sample(60.0 / prtFrame.prtFmin, 60.0 / prtFrame.prtF);
        }

        int emissionCount() const {
            if(!pn.accumulated.active) {
                particle.particleEmitterFlagActive = false;
                return 0;
            }
            if(!pn.activeSlot().frame->visible ||
               (prtFrame.prtTrigger == 0 && prtFrame.prtFmin == 0.0))
                return 0;
            const bool wasActive = particle.particleEmitterFlagActive;
            particle.particleEmitterFlagActive = true;
            if(particle.prtTrigger == 1 && pn.flags) {
                // A burst consumes a random value even when its endpoints
                // match.
                const double r = parent.random();
                return static_cast<int>(prtFrame.prtFmin +
                                        (prtFrame.prtF - prtFrame.prtFmin) * r);
            }
            if(particle.prtTrigger != 0)
                return 0;
            if(!wasActive)
                particle.emitterTimerAccum = nextInterval();
            particle.emitterTimerAccum -= dt;
            int count = 0;
            while(particle.emitterTimerAccum <= 0.0) {
                particle.emitterTimerAccum += nextInterval();
                ++count;
            }
            if(prtFrame.prtFmin > 0.0)
                particle.emitterTimerAccum = std::min(
                    60.0 / prtFrame.prtFmin, particle.emitterTimerAccum);
            return count;
        }
        // sbec:section END Count Emissions

        // sbec:section BEGIN Sample Spawn Position and Direction
        Offset spawnOffset() const {
            double offX = 0, offY = 0, offZ = 0;
            const int shape = particle.particleType;
            const bool has3D = particle.particleTriVolume;

            if(shape == 2) {
                // Sample X before Y. Only volumes use a third sample.
                offX = parent.random() * 32.0 - 16.0;
                offY = parent.random() * 32.0 - 16.0;
                if(has3D)
                    offZ = parent.random() * 32.0 - 16.0;
            } else if(shape == 1) {
                if(has3D) {
                    double r1 = parent.random(), r2 = parent.random(),
                           r3 = parent.random();
                    double phi = r2 * 2.0 * PI;
                    double theta = r1 * 2.0 * PI;
                    double radius = std::cbrt(r3) * 16.0;
                    double cosPhi = std::cos(phi);
                    offX = cosPhi * (radius * std::cos(theta));
                    offY = radius * (cosPhi * std::sin(theta));
                    offZ = radius * std::sin(phi);
                } else {
                    double angle2d = parent.random() * 2.0 * PI;
                    double radius = std::sqrt(parent.random()) * 16.0;
                    offX = std::cos(angle2d) * radius;
                    offY = radius * std::sin(angle2d);
                }
            }
            // Scale Z offset by sqrt(det(matrix)).
            if(offZ != 0.0) {
                const double det = pn.accumulated.m11 * pn.accumulated.m22 -
                    pn.accumulated.m12 * pn.accumulated.m21;
                offZ *= std::sqrt(det);
            }

            // Transform offset through parent 2x2 matrix.
            const double m11 = pn.accumulated.m11, m21 = pn.accumulated.m21;
            const double m12 = pn.accumulated.m12, m22 = pn.accumulated.m22;
            const double clipOX = pn.clipOriginX, clipOY = pn.clipOriginY;
            const double txOff = m11 * (offX - clipOX) + m12 * (offY - clipOY);
            const double tyOff = m21 * (offX - clipOX) + m22 * (offY - clipOY);

            return { txOff, tyOff, offZ };
        }

        struct Launch {
            double speed;
            double angle;
            double projection;
        };

        Launch launch(const Player &child, Offset offset) const {
            const auto [txOff, tyOff, offZ] = offset;
            double speed = sample(prtFrame.prtVmin, prtFrame.prtV);
            // Compute emission direction from particleFlyDirection mode.
            double direction = 0.0;
            const int flyDirection = particle.particleFlyDirection;

            if(flyDirection == 2) {
                double dist =
                    std::sqrt(txOff * txOff + tyOff * tyOff + offZ * offZ);
                double dirAngle = std::atan2(tyOff, txOff) * 360.0;
                double decay = particle.particleAccelRatio;
                double childTotalTime = child._cachedTotalFrames;
                double dtNorm = childTotalTime / 60.0;
                if(decay == 1.0) {
                    speed = (dtNorm > 0) ? dist / dtNorm : 0.0;
                } else if(decay > 0.0 && dtNorm > 0.0) {
                    speed = dist * std::log(decay) /
                        (std::pow(decay, dtNorm) - 1.0);
                }
                direction = dirAngle / (2.0 * PI) + 180.0;
                direction = direction * PI / 180.0;
                speed /= 60.0;
            } else if(flyDirection == 1) {
                direction =
                    std::atan2(tyOff, txOff) * 360.0 / (2.0 * PI) + 180.0;
                direction = direction * PI / 180.0;
            } else {
                direction = std::atan2(pn.accumulated.m12, pn.accumulated.m11) *
                    360.0 / (2.0 * PI);
                direction = direction * PI / 180.0;
            }

            // Apply angle spread.
            double range = prtFrame.prtRange;
            double spreadRandom = -range;
            if(range != -range)
                spreadRandom = (range + range) * parent.random() - range;
            const double dirRad = direction + spreadRandom * PI / 180.0;

            double zoomScale = 1.0;
            if(flyDirection >= 1 && flyDirection <= 2 &&
               (txOff != 0.0 || tyOff != 0.0) && offZ != 0.0) {
                double xyLen = std::sqrt(txOff * txOff + tyOff * tyOff);
                zoomScale = xyLen / std::sqrt(offZ * offZ + xyLen * xyLen);
            }

            return { speed, dirRad, zoomScale };
        }
        // sbec:section END Sample Spawn Position and Direction

        // sbec:section BEGIN Initialize Particle Appearance and Velocity
        double applyAppearance(Player &child, detail::MotionNode &cr,
                               double dirRad) const {
            if(cr.accumulated.flipX != pn.accumulated.flipX ||
               cr.accumulated.flipY != pn.accumulated.flipY) {
                cr.accumulated.flipX = pn.accumulated.flipX;
                cr.accumulated.flipY = pn.accumulated.flipY;
                cr.accumulated.dirty = true;
            }

            // Compute particle angle before zoom to preserve RNG draw order.

            const double prtAngle = sample(prtFrame.prtAmin, prtFrame.prtA);
            double childAngle = -prtAngle;
            if(pn.accumulated.flipX == pn.accumulated.flipY)
                childAngle = prtAngle;

            if(particle.particleInheritAngle) {
                double inheritedAngle = dirRad + PI;
                if(!pn.accumulated.flipX)
                    inheritedAngle = dirRad;
                childAngle += inheritedAngle * 360.0 / (2.0 * PI);
            }
            while(childAngle < 0.0)
                childAngle += 360.0;
            while(childAngle >= 360.0)
                childAngle -= 360.0;

            if(!child._directEdit && cr.accumulated.angle != childAngle) {
                cr.accumulated.dirty = true;
                cr.accumulated.angle = childAngle;
            }
            const double zoom = sample(prtFrame.prtZmin, prtFrame.prtZ);
            if(cr.accumulated.scaleX != zoom || cr.accumulated.scaleY != zoom) {
                cr.accumulated.dirty = true;
                cr.accumulated.scaleX = zoom;
                cr.accumulated.scaleY = zoom;
            }

            return zoom;
        }

        void applyVelocity(Player &child, Offset offset, Launch initial) const {
            const auto [txOff, tyOff, offZ] = offset;
            const auto [speed, dirRad, zoomScale] = initial;
            double velX = 0.0, velY = 0.0, velZ = 0.0;

            if(child._runtime && !child._runtime->nodes.empty()) {
                auto &cr = child._runtime->nodes[0];
                if(pn.coordinateMode == 1) {
                    cr.accumulated.posX = txOff + pn.accumulated.posX;
                    cr.accumulated.posY = offZ + pn.accumulated.posY;
                    cr.accumulated.posZ = tyOff + pn.accumulated.posZ;
                    velX = zoomScale * speed * std::cos(dirRad);
                    velY = speed * 0.0;
                    velZ = zoomScale * speed * std::sin(dirRad);
                } else if(pn.coordinateMode == 0) {
                    cr.accumulated.posX = txOff + pn.accumulated.posX;
                    cr.accumulated.posY = tyOff + pn.accumulated.posY;
                    cr.accumulated.posZ = offZ + pn.accumulated.posZ;
                    velX = zoomScale * speed * std::cos(dirRad);
                    velY = zoomScale * speed * std::sin(dirRad);
                    velZ = speed * 0.0;
                }

                const double zoom = applyAppearance(child, cr, dirRad);
                if(particle.particleFlyDirection != 2) {
                    if(particle.particleApplyZoomToVelocity == 1) {
                        velX *= zoom;
                        velY *= zoom;
                        velZ *= zoom;
                    } else if(particle.particleApplyZoomToVelocity == 2 &&
                              zoom != 0.0) {
                        velX /= zoom;
                        velY /= zoom;
                        velZ /= zoom;
                    }
                }
            }

            child._cameraVelocityX = velX;
            child._cameraVelocityY = velY;
            child._cameraVelocityZ = velZ;

            if(particle.particleInheritVelocity == 1 && dt != 0.0) {
                child._cameraVelocityX += pn.deltaPosX / dt;
                child._cameraVelocityY += pn.deltaPosY / dt;
                child._cameraVelocityZ += pn.deltaPosZ / dt;
            }

            child._cameraDamping = particle.particleAccelRatio;
        }
        // sbec:section END Initialize Particle Appearance and Velocity

        // sbec:section BEGIN Create Particle Players
        void bindParticle(Player &child, const std::string &selectedSrc) const {
            // Split "chara/motion" on the first slash.
            std::string particleChara;
            std::string motionPath;
            auto slashPos = selectedSrc.find('/');
            if(slashPos != std::string::npos) {
                particleChara = selectedSrc.substr(0, slashPos);
                motionPath = selectedSrc.substr(slashPos + 1);
            } else {
                motionPath = selectedSrc;
            }
            child.setChara(particleChara.empty()
                               ? parent._chara
                               : detail::widen(particleChara));
            child.onFindMotion(detail::widen(motionPath));
            child._stealthChara = parent._stealthChara;
            child._stealthMotion = parent._stealthMotion;
            if(!parent._stealthMotion.IsEmpty()) {
                child.onFindMotion(parent._stealthMotion, PlayFlagStealth);
            }
            {
                uint32_t packed;
                std::memcpy(&packed, &pn.colorBytes[0], sizeof(uint32_t));
                child._parentColorPacked = packed;
            }
            child._findMotionContextVariant = parent._findMotionContextVariant;
            child._zFactor = parent._zFactor;
            child._independentLayerInherit = parent._independentLayerInherit;

            if(child._runtime && !child._runtime->nodes.empty()) {
                auto &cr = child._runtime->nodes[0];
                auto blendVal = pn.activeSlot().frame->blendMode;
                if(cr.accumulated.blendMode != blendVal) {
                    cr.accumulated.dirty = true;
                    cr.accumulated.blendMode = blendVal;
                }
            }
        }

        bool spawnParticle() const {
            const auto motions = compiled.particleMotions(prtFrame);
            const int srcListCount = static_cast<int>(motions.size());
            if(srcListCount == 0) {
                return false;
            }

            int idx = static_cast<int>(parent.random() * srcListCount);
            if(idx >= srcListCount)
                idx = srcListCount - 1;
            const auto selectedSrc =
                parent._runtime->sourceName(static_cast<int>(motions[idx]));
            if(selectedSrc.empty())
                return false;

            auto child = std::make_unique<Player>(parent._resourceManagerNative,
                                                  &parent);
            bindParticle(*child, std::string(selectedSrc));
            const Offset offset = spawnOffset();
            applyVelocity(*child, offset, launch(*child, offset));
            pn.addParticleChild(child.get());
            child.release();
            // Enforce particleMaxNum by erasing the oldest particle.
            if(pn.getParticleCount() > particle.particleMaxNum) {
                pn.eraseParticleChild(0);
            }

            return true;
        }
        // sbec:section END Create Particle Players

        // sbec:section BEGIN Retire and Advance Particles
        bool shouldErase(const Player *child) const {
            if(!child || !child->_runtime || child->_runtime->nodes.empty() ||
               !child->_allplaying)
                return true;
            if(!particle.particleDeleteOutside)
                return false;
            const double bMinX = child->_boundsMinX;
            const double bMinY = child->_boundsMinY;
            const double bMaxX = child->_boundsMaxX;
            const double bMaxY = child->_boundsMaxY;

            return bMaxX >= bMinX && bMaxY >= bMinY &&
                !(bMaxY > 0.0 && bMinX < parent._runtime->width &&
                  bMaxX > 0.0 && bMinY < parent._runtime->height);
        }

        void advance(size_t pi) const {
            for(int i = 0; i < pn.getParticleCount();) {
                if(shouldErase(pn.getParticleChild(i)))
                    pn.eraseParticleChild(i);
                else
                    ++i;
            }
            const int meshParentIdx = pn.meshCombineEnabled
                ? static_cast<int>(pi)
                : pn.visibleAncestorIndex;
            const int count = pn.getParticleCount();
            for(int ci = 0; ci < count; ++ci) {
                auto *child = pn.getParticleChild(ci);
                if(!child || !child->_runtime)
                    continue;
                child->_zFactor = parent._zFactor;
                if(!child->_runtime->nodes.empty()) {
                    auto &cr = child->_runtime->nodes[0];
                    cr.parentClipIndex = pn.parentClipIndex;
                    cr.visibleAncestorIndex = meshParentIdx;
                    cr.forceVisible = pn.forceVisible;
                }
                child->frameProgress(parent._frameLastTime);
            }
        }

        void update(size_t index) const {
            inheritMotion();
            const int count = emissionCount();
            // Spawn one child at most. Defer physics only after a successful
            // multi-emission.
            const bool spawned = count > 0 && spawnParticle();
            if(spawned && count > 1)
                return;
            advance(index);
        }
        // sbec:section END Retire and Advance Particles
    };

    // sbec:section BEGIN Visit Particle Systems
    void Player::updateLayersPhase3_ParticleSystem(double currentTime) {
        // Update particle system nodes (nodeType 4) when not in E-mote mode.
        // Particle velocity is stored on each child Player's _cameraVelocity
        // fields and integrated during frameProgress +
        // updateLayersPhase1_PreLoop.
        if(_runtime->isEmoteMode)
            return;
        auto &nodes = _runtime->nodes;
        const double dt = _frameLastTime;
        for(size_t pi = 1; pi < nodes.size(); ++pi) {
            auto &pn = nodes[pi];
            if(pn.nodeType != 4)
                continue;

            ParticleUpdate{ *this, pn, dt }.update(pi);
        }
    }
    // sbec:section END Visit Particle Systems

} // namespace motion
