#pragma once

#include "FrameSampling.h"
#include "../player/PlayerInternal.h"
#include "../emote/MotionTraceWeb.h"
#include "tjsArray.h"
#ifdef __EMSCRIPTEN__
#include <wasm_simd128.h>
#endif

#if defined(__clang__) || defined(__GNUC__)
#define MOTIONPLAYER_NOINLINE __attribute__((noinline))
#else
#define MOTIONPLAYER_NOINLINE
#endif

namespace motion::internal {
    double nodeTime(const detail::MotionNode &node, double currentTime,
                    bool emoteLike);
    void selectFrames(detail::MotionNode &node, double time);
    bool evaluateTimeline(const detail::CompiledMotion &compiled,
                          detail::MotionNode &node, bool dirtyArg, double time,
                          const detail::ScreenSize &lim);
}

using namespace motion::internal;

namespace {
    inline motion::detail::FrameTransformChannels
    toFrameTransformChannels(const motion::detail::FrameRecord &frame) noexcept {
        return { frame.x,       frame.y,       frame.z,
                 frame.ox,      frame.oy,      frame.opacity,
                 frame.angle,   frame.scaleX,  frame.scaleY,
                 frame.slantX,  frame.slantY,  frame.flipX != 0,
                 frame.flipY != 0 };
    }

    inline motion::detail::SurfaceStyle
    toSurfaceStyle(const motion::detail::FrameRecord &frame) noexcept {
        return {
            frame.blendMode,
            { frame.packedColors[0], frame.packedColors[1],
              frame.packedColors[2], frame.packedColors[3] },
        };
    }

    inline void
    copyPackedColorsToBytes(uint8_t (&colorBytes)[16],
                            const std::array<std::uint32_t, 4> &packedColors) {
        std::memcpy(colorBytes, packedColors.data(),
                    sizeof(std::uint32_t) * 4u);
    }

    inline std::array<std::uint32_t, 4>
    copyPackedColorsFromBytes(const uint8_t (&colorBytes)[16]) {
        std::array<std::uint32_t, 4> packedColors{};
        std::memcpy(packedColors.data(), colorBytes,
                    sizeof(std::uint32_t) * packedColors.size());
        return packedColors;
    }

    // Sample both sides of the last interval at the end of a crossfade.
    inline std::array<double, 3>
    crossfadeDelta(const motion::detail::CompiledMotion &compiled,
                   const motion::detail::MotionNode &node, double time) {
        const auto &a = node.activeSlot();
        const auto &b = node.otherSlot();
        double t = (time - a.frame->time) / (b.frame->time - a.frame->time);
        const double next = t + 0.0001;
        if(next >= 1.0) t = 0.9999;
        const std::array from{ a.x, a.y, a.frame->z };
        const std::array to{ b.x, b.y, b.frame->z };
        const auto curves = compiled.easingCurves(a.frame->curvesIndex);
        const auto p =
            interpolatePosition(from, to, curves, node.coordinateMode, t);
        const auto q = interpolatePosition(from, to, curves,
                                           node.coordinateMode,
                                           std::min(next, 1.0));
        return { q[0] - p[0], q[1] - p[1], q[2] - p[2] };
    }

    inline void
    copyDeltaBlockToAccum(motion::detail::MotionNode::AccumulatedState &accum,
                          const motion::detail::MotionNode::DeltaState &delta) {
        static_cast<motion::detail::TransformChannels &>(accum) =
            static_cast<const motion::detail::TransformChannels &>(delta);
        accum.dirty = delta.dirty;
        accum.active = delta.activeOverride;
        accum.visible = delta.visibleOverride;
        accum.opacity = delta.opacity;
    }

    // `source` is an index in CompiledMotion::sources.
    inline void refreshSourceGeometry(
        motion::detail::MotionNode &node,
        const std::shared_ptr<motion::detail::MotionSnapshot> &snapshot,
        int source) {
        if(!snapshot || source == 0 ||
           (node.geometrySnapshot == snapshot.get() &&
            node.geometrySource == source)) {
            return;
        }
        node.geometrySnapshot = snapshot.get();
        node.geometrySource = source;
        int width = 0;
        int height = 0;
        findPSBResourceBySourceName(
            *snapshot,
            std::string(
                snapshot->compiled->source(static_cast<std::uint32_t>(source))),
            width, height, node.originX, node.originY);
        node.clipW = width;
        node.clipH = height;
    }

    using Affine2x3 = std::array<double, 6>;

    // Build local 2x2 matrix via left-multiplication in transformOrder
    // (0=Flip, 1=Angle, 2=Zoom, 3=Slant), then right-multiply into affine.
    inline void applyLocalTransform(Affine2x3 &a, bool flipX, bool flipY,
                                    double angle, double scaleX, double scaleY,
                                    double slantX, double slantY,
                                    const int (&transformOrder)[4]) {
        double l11 = 1.0, l12 = 0.0, l21 = 0.0, l22 = 1.0;

        for(int step = 0; step < 4; step++) {
            const int op = transformOrder[step];
            switch(op) {
                case 0: // Flip.
                    if(flipX) {
                        l11 = -l11;
                        l12 = -l12;
                    }
                    if(flipY) {
                        l21 = -l21;
                        l22 = -l22;
                    }
                    break;
                case 1: // Rotation angle in degrees.
                    if(angle != 0.0) {
                        const double rad =
                            angle * 2.0 * 3.14159265358979323846 / 360.0;
                        const double c = std::cos(rad);
                        const double s = std::sin(rad);
                        const double t11 = c * l11 - s * l21;
                        const double t12 = c * l12 - s * l22;
                        const double t21 = s * l11 + c * l21;
                        const double t22 = s * l12 + c * l22;
                        l11 = t11;
                        l12 = t12;
                        l21 = t21;
                        l22 = t22;
                    }
                    break;
                case 2: // Scale.
                    if(scaleX != 1.0 || scaleY != 1.0) {
                        l11 *= scaleX;
                        l12 *= scaleX;
                        l21 *= scaleY;
                        l22 *= scaleY;
                    }
                    break;
                case 3: // Slant.
                    if(slantX != 0.0 || slantY != 0.0) {
                        const double t12 = l22 * slantX + l12;
                        const double t21 = l11 * slantY + l21;
                        const double t22 = l22 + l12 * slantY;
                        const double t11 = l11 + slantX * l21;
                        l11 = t11;
                        l12 = t12;
                        l21 = t21;
                        l22 = t22;
                    }
                    break;
            }
        }

        const double m11 = a[0] * l11 + a[2] * l21;
        const double m21 = a[1] * l11 + a[3] * l21;
        const double m12 = a[0] * l12 + a[2] * l22;
        const double m22 = a[1] * l12 + a[3] * l22;
        a[0] = m11;
        a[1] = m21;
        a[2] = m12;
        a[3] = m22;
    }

    inline void applyLocalTransform(Affine2x3 &a,
                                    const motion::detail::MotionNode &node) {
        applyLocalTransform(a, node.accumulated.flipX, node.accumulated.flipY,
                            node.accumulated.angle, node.accumulated.scaleX,
                            node.accumulated.scaleY, node.accumulated.slantX,
                            node.accumulated.slantY, node.transformOrder);
    }

    // Deform child position and optional angle/scale through the parent's unit
    // Bezier patch. Child positions stay parent-local; dense draw geometry lives
    // in the separate meshRenderPoints buffer. The original engine uses only the
    // origin of the parent, not the ox/oy of its frame, and writes X and Y in
    // all coordinate modes.
    inline void applyParentMeshDeform(const motion::detail::MotionNode &parent,
                                      motion::detail::MotionNode &node) {
        if(parent.meshType != 1 || (parent.meshFlags & 1) == 0 ||
           !node.accumulated.active || !node.hasSource)
            return;
        const double pw = parent.clipW > 0.0 ? parent.clipW : 1.0;
        const double ph = parent.clipH > 0.0 ? parent.clipH : 1.0;
        const double normX = (node.accumulated.posX + parent.originX) / pw;
        const double normY = (node.accumulated.posY + parent.originY) / ph;

        auto evalBezierPatch = [](const float *mesh, float u, float v,
                                  float &outX, float &outY) {
            const float su = 1.0f - u, sv = 1.0f - v;
            const float bu[4] = { su * su * su, 3.0f * su * su * u,
                                  3.0f * su * u * u, u * u * u };
            const float bv[4] = { sv * sv * sv, 3.0f * sv * sv * v,
                                  3.0f * sv * v * v, v * v * v };
            outX = 0;
            outY = 0;
            for(int i = 0; i < 16; ++i) {
                float w = bv[i >> 2] * bu[i & 3];
                outX += mesh[i * 2] * w;
                outY += mesh[i * 2 + 1] * w;
            }
        };

        if(parent.meshControlPoints.size() < 32)
            return;
        const float *mesh = parent.meshControlPoints.data();

        float defX = static_cast<float>(normX);
        float defY = static_cast<float>(normY);
        evalBezierPatch(mesh, defX, defY, defX, defY);
        node.accumulated.posX = static_cast<double>(defX) * pw - parent.originX;
        node.accumulated.posY = static_cast<double>(defY) * ph - parent.originY;

        if((parent.meshFlags & 2) != 0 && (node.inheritFlags & 0x10) != 0) {
            const float eps = 0.0001f;
            float x1, y1, x2, y2, x3, y3, x4, y4;
            // Sample the deformed coordinates to compute patch tangent rotation.
            evalBezierPatch(mesh, defX - eps, defY, x1, y1);
            evalBezierPatch(mesh, defX + eps, defY, x2, y2);
            evalBezierPatch(mesh, defX, defY - eps, x3, y3);
            evalBezierPatch(mesh, defX, defY + eps, x4, y4);
            double a1 = std::atan2(static_cast<double>(y3 - y4),
                                   static_cast<double>(x4 - x3));
            double a2 = std::atan2(static_cast<double>(x2 - x1),
                                   static_cast<double>(y2 - y1));
            node.accumulated.angle += (a1 + a2) * 0.5 * 360.0 / 6.28318531;
        }

        if((parent.meshFlags & 4) != 0 && (node.inheritFlags & 0x60) != 0) {
            const float eps = 0.0001f;
            float x1, y1, x2, y2, x3, y3, x4, y4;
            evalBezierPatch(mesh, defX - eps, defY, x1, y1);
            evalBezierPatch(mesh, defX + eps, defY, x2, y2);
            evalBezierPatch(mesh, defX, defY - eps, x3, y3);
            evalBezierPatch(mesh, defX, defY + eps, x4, y4);
            double dx1 = x2 - x1;
            double dy1 = y2 - y1;
            double area1 = std::fabs(dx1 * (y4 - y1) - dy1 * (x4 - x1)) * 0.5;
            double area2 = std::fabs(dx1 * (y3 - y1) - dy1 * (x3 - x1)) * 0.5;
            double scaleFactor =
                std::sqrt(area1 + area2 + area2 + area1) / 0.0002;
            if(node.inheritFlags & 0x020)
                node.accumulated.scaleX *= scaleFactor;
            if(node.inheritFlags & 0x040)
                node.accumulated.scaleY *= scaleFactor;
        }
    }

    // Invoke the optional TJS onGroundCorrection callback on the node's layer object.
    inline void
    applyGroundCorrection(motion::detail::MotionNode &node,
                          const motion::detail::MotionNode &parent) {
        if(!node.groundCorrection || !node.tjsLayerObject) {
            return;
        }
        auto *tjsObj = static_cast<iTJSDispatch2 *>(node.tjsLayerObject);
        try {
            iTJSDispatch2 *parentArr = TJSCreateArrayObject();
            tTJSVariant pxv(parent.accumulated.posX);
            tTJSVariant pyv(parent.accumulated.posY);
            tTJSVariant pzv(parent.accumulated.posZ);
            tTJSVariant *pargs[] = { &pxv };
            parentArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, pargs,
                                parentArr);
            pargs[0] = &pyv;
            parentArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, pargs,
                                parentArr);
            pargs[0] = &pzv;
            parentArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, pargs,
                                parentArr);

            iTJSDispatch2 *childArr = TJSCreateArrayObject();
            tTJSVariant cxv(node.accumulated.posX);
            tTJSVariant cyv(node.accumulated.posY);
            tTJSVariant czv(node.accumulated.posZ);
            tTJSVariant *cargs[] = { &cxv };
            childArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, cargs,
                               childArr);
            cargs[0] = &cyv;
            childArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, cargs,
                               childArr);
            cargs[0] = &czv;
            childArr->FuncCall(0, TJS_W("add"), nullptr, nullptr, 1, cargs,
                               childArr);

            tTJSVariant parentVar(parentArr, parentArr);
            tTJSVariant childVar(childArr, childArr);
            tTJSVariant *callArgs[] = { &parentVar, &childVar };
            tTJSVariant result;
            tjsObj->FuncCall(0, TJS_W("onGroundCorrection"), nullptr, &result,
                             2, callArgs, tjsObj);

            if(result.Type() == tvtObject) {
                iTJSDispatch2 *resObj = result.AsObjectNoAddRef();
                if(resObj) {
                    tTJSVariant rv;
                    resObj->PropGetByNum(0, 0, &rv, resObj);
                    node.accumulated.posX = static_cast<double>(rv);
                    resObj->PropGetByNum(0, 1, &rv, resObj);
                    node.accumulated.posY = static_cast<double>(rv);
                    resObj->PropGetByNum(0, 2, &rv, resObj);
                    node.accumulated.posZ = static_cast<double>(rv);
                }
            }
            parentArr->Release();
            childArr->Release();
        } catch(...) {
            // Ignore TJS callback exceptions.
        }
    }
} // anonymous namespace
