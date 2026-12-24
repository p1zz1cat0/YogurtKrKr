// PlayerUpdateAnchor.cpp — updateLayers anchor node phase
#include "PlayerUpdateLayersInternal.h"

namespace motion {
    namespace {
        // Anchor nodes have no image. Their region is a fixed square.
        constexpr double kAnchorSize = 32.0;

        void setupAnchorClip(detail::MotionNode &an) {
            an.clipW = an.clipH = kAnchorSize;
            an.originX = an.originY = kAnchorSize * 0.5;
        }

        // Damp angle toward 0 along the shorter arc.
        double dampAnchorAngle(double angle, double dampPow) {
            if(angle >= 180.0)
                return 360.0 - (360.0 - angle) * dampPow;
            return angle * dampPow;
        }

        void dampAnchorTransform(detail::MotionNode &an, double dampPow) {
            an.accumulated.angle = dampAnchorAngle(an.accumulated.angle, dampPow);

            // Damp scale and slant.
            an.accumulated.scaleX = std::pow(an.accumulated.scaleX, dampPow);
            an.accumulated.scaleY = std::pow(an.accumulated.scaleY, dampPow);
            an.accumulated.slantX *= dampPow;
            an.accumulated.slantY *= dampPow;

            // Rebuild local 2x2 matrix.
            Affine2x3 la = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
            applyLocalTransform(la, an);
            an.accumulated.m11 = la[0];
            an.accumulated.m21 = la[1];
            an.accumulated.m12 = la[2];
            an.accumulated.m22 = la[3];
        }

        // Compose with root matrix when layer inheritance is coupled.
        void composeAnchorWithRoot(detail::MotionNode &an,
                                   const detail::MotionNode &rn) {
            const double nm11 = an.accumulated.m11,
                         nm12 = an.accumulated.m12;
            const double nm21 = an.accumulated.m21,
                         nm22 = an.accumulated.m22;
            an.accumulated.m11 =
                rn.accumulated.m11 * nm11 + rn.accumulated.m12 * nm21;
            an.accumulated.m21 =
                rn.accumulated.m21 * nm11 + rn.accumulated.m22 * nm21;
            an.accumulated.m12 =
                rn.accumulated.m11 * nm12 + rn.accumulated.m12 * nm22;
            an.accumulated.m22 =
                rn.accumulated.m21 * nm12 + rn.accumulated.m22 * nm22;
        }

        // Damp opacity with residual scale tracking.
        void dampAnchorOpacity(detail::MotionNode &an,
                               detail::AnchorNodePayload &anchor,
                               double dampPow) {
            int opa = an.accumulated.opacity;
            double opaF = static_cast<double>(opa) / 255.0;
            if(opa == 0)
                opaF = 1.0 / 255.0;
            double newOpa =
                std::pow(opaF, dampPow) * 255.0 * anchor.anchorOpaScale;
            newOpa = std::clamp(newOpa, 0.0, 255.0);
            an.accumulated.opacity = static_cast<int>(newOpa);
            double denom = newOpa;
            if(static_cast<int>(newOpa) < 0)
                denom += 4294967296.0;
            if(denom != 0.0)
                anchor.anchorOpaScale = newOpa / denom;
        }

        // Damp one RGB byte. Zero maps to 1.0 before the scale is taken.
        void dampAnchorColorChannel(detail::MotionNode &an,
                                    detail::AnchorNodePayload &anchor,
                                    int byteIndex, double dampPow) {
            const double base = 255.0;
            double v = static_cast<double>(an.colorBytes[byteIndex]);
            if(v == 0.0)
                v = 1.0;
            double res = base * std::pow(v / base, dampPow) *
                anchor.anchorColorScale[byteIndex];
            res = std::clamp(res, 0.0, 255.0);
            int ir = static_cast<int>(res);
            double dr = static_cast<double>(ir);
            if(dr != 0.0)
                anchor.anchorColorScale[byteIndex] = res / dr;
            an.colorBytes[byteIndex] = static_cast<uint8_t>(ir);
        }

        // Damp the alpha byte. Zero maps to 1/255 before the scale is taken.
        void dampAnchorAlphaChannel(detail::MotionNode &an,
                                    detail::AnchorNodePayload &anchor,
                                    int byteIndex, double dampPow) {
            double av =
                static_cast<double>(an.colorBytes[byteIndex]) / 255.0;
            if(av == 0.0)
                av = 1.0 / 255.0;
            double ares = std::pow(av, dampPow) * 255.0 *
                anchor.anchorColorScale[byteIndex];
            ares = std::clamp(ares, 0.0, 255.0);
            int iar = static_cast<int>(ares);
            double dar = static_cast<double>(iar);
            if(dar != 0.0)
                anchor.anchorColorScale[byteIndex] = ares / dar;
            an.colorBytes[byteIndex] = static_cast<uint8_t>(iar);
        }

        // Damp packed RGBA corner colors per channel.
        void dampAnchorColors(detail::MotionNode &an,
                              detail::AnchorNodePayload &anchor,
                              double dampPow) {
            const auto packedColors =
                copyPackedColorsFromBytes(an.colorBytes);
            const bool allEqual = packedColors[0] == packedColors[1] &&
                packedColors[1] == packedColors[2] &&
                packedColors[2] == packedColors[3];
            if(allEqual && packedColors[0] == 0xFF808080u) {
                return;
            }
            int iters = allEqual ? 1 : 4;
            for(int ci = 0; ci < iters && ci < 4; ++ci) {
                for(int chn = 0; chn < 3; ++chn) {
                    dampAnchorColorChannel(an, anchor, ci * 4 + chn, dampPow);
                }
                dampAnchorAlphaChannel(an, anchor, ci * 4 + 3, dampPow);
            }
            if(allEqual) {
                std::memcpy(&an.colorBytes[4], &an.colorBytes[0], 4);
                std::memcpy(&an.colorBytes[8], &an.colorBytes[0], 4);
                std::memcpy(&an.colorBytes[12], &an.colorBytes[0], 4);
            }
        }

        // Lerp position toward root.
        void lerpAnchorPositionToRoot(detail::MotionNode &an,
                                      const detail::MotionNode &rn,
                                      double dampPow) {
            an.accumulated.posX = rn.accumulated.posX +
                dampPow * (an.accumulated.posX - rn.accumulated.posX);
            an.accumulated.posY = rn.accumulated.posY +
                dampPow * (an.accumulated.posY - rn.accumulated.posY);
            an.accumulated.posZ = rn.accumulated.posZ +
                dampPow * (an.accumulated.posZ - rn.accumulated.posZ);
        }
    } // namespace

    void Player::updateLayersPhase3_AnchorNode() {
        auto &nodes = _runtime->nodes;
        // Apply exponential damping toward root values for active anchor nodes (nodeType 10).
        for(size_t ai = 1; ai < nodes.size(); ++ai) {
            auto &an = nodes[ai];
            if(an.nodeType != 10 || !an.accumulated.active)
                continue;
            auto &anchor = an.ensureAnchorPayload();
            _needsInternalAssignImages = true;
            if(_frameLastTime == 0.0) {
                anchor.anchorEnabled = false;
                an.participatesInBounds = false;
                continue;
            }
            anchor.anchorEnabled = true;
            an.participatesInBounds = true;

            setupAnchorClip(an);
            const double dampPow = std::abs(_frameLastTime) / 60.0 /
                std::max(anchor.anchorDamping, 0.001);

            dampAnchorTransform(an, dampPow);
            if(!_independentLayerInherit && !nodes.empty()) {
                composeAnchorWithRoot(an, nodes[0]);
            }
            dampAnchorOpacity(an, anchor, dampPow);
            if(!nodes.empty()) {
                lerpAnchorPositionToRoot(an, nodes[0], dampPow);
            }
            dampAnchorColors(an, anchor, dampPow);
        }
    }

} // namespace motion
