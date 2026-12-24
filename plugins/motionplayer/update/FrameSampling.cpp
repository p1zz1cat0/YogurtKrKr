#include "FrameSampling.h"

#include <algorithm>
#include <cmath>

namespace motion::internal {

    namespace {

        // Find the control point segment for inputT in t[]. segIdx is the
        // segment index into s[], mainIdx advances by 3 per knot and points
        // at the shared bezier endpoint control point. Returns false when
        // segIdx is outside the segment list.
        bool findControlPointSegment(const ControlPointCurveView &cp,
                                     double inputT, int &segIdx,
                                     int &mainIdx) {
            segIdx = 0;
            mainIdx = 0;
            for(size_t i = 1; i < cp.t.size(); ++i) {
                mainIdx += 3;
                if(cp.t[i] >= inputT) {
                    segIdx = static_cast<int>(i) - 1;
                    break;
                }
                segIdx = static_cast<int>(i) - 1;
            }
            return segIdx >= 0 && segIdx < static_cast<int>(cp.segmentCount());
        }

        // Knot interval position of inputT within segment segIdx, in [0, 1]
        // for in-range input. A zero-width interval yields 0.
        double controlPointLocalT(const ControlPointCurveView &cp, int segIdx,
                                  double inputT) {
            const double tStart = cp.t[segIdx];
            const double tEnd = (segIdx + 1 < static_cast<int>(cp.t.size()))
                ? cp.t[segIdx + 1]
                : tStart;
            return (tEnd != tStart) ? (inputT - tStart) / (tEnd - tStart) : 0.0;
        }

        // Evaluate one segment spline to get the bezier parameter. Starts
        // from localT and only replaces it when the segment data is usable.
        double evaluateSegmentSplineParam(const SplineSegmentView &seg,
                                          double localT) {
            double param = localT;
            if(seg.x.empty() || seg.x.size() != seg.y.size()) {
                return param;
            }
            if(seg.x[0] >= localT) {
                return seg.y[0];
            }
            if(seg.x.back() <= localT) {
                return seg.y.back();
            }
            // Find sub-segment in seg.x.
            int subIdx = 0;
            for(size_t i = 1; i < seg.x.size(); ++i) {
                if(seg.x[i] >= localT) {
                    subIdx = static_cast<int>(i) - 1;
                    break;
                }
                subIdx = static_cast<int>(i) - 1;
            }
            if(subIdx < 0 || subIdx + 1 >= static_cast<int>(seg.x.size()) ||
               subIdx + 1 >= static_cast<int>(seg.y.size())) {
                return param;
            }
            const double x0 = seg.x[subIdx], x1 = seg.x[subIdx + 1];
            const double y0 = seg.y[subIdx], y1 = seg.y[subIdx + 1];
            const double dx = x1 - x0;
            if(dx == 0.0) {
                return param;
            }
            const double u = (localT - x0) / dx;
            const double p0 =
                (subIdx < static_cast<int>(seg.p.size())) ? seg.p[subIdx] : 0.0;
            const double p1 = (subIdx + 1 < static_cast<int>(seg.p.size()))
                ? seg.p[subIdx + 1]
                : 0.0;
            // Cubic spline formula.
            return dx * dx *
                ((u * u * u - u) * p1 +
                 ((1 - u) * (1 - u) * (1 - u) - (1 - u)) * p0) /
                6.0 +
                u * y1 + (1 - u) * y0;
        }

        // Evaluate a control point curve for spline rotation.
        // Writes a 2D (cos, sin) direction pair to outXY.
        void evaluateControlPointCurve(double outXY[2],
                                       const ControlPointCurveView &cp,
                                       double inputT) {
            if(cp.t.size() < 2 || cp.x.size() < 4 || cp.y.size() < 4)
                return;
            int segIdx = 0;
            int mainIdx = 0;
            if(!findControlPointSegment(cp, inputT, segIdx, mainIdx))
                return;
            const double localT = controlPointLocalT(cp, segIdx, inputT);
            const double param =
                evaluateSegmentSplineParam(cp.segment(segIdx), localT);
            // Evaluate main cubic bezier with param.
            if(mainIdx >= 3 && mainIdx < static_cast<int>(cp.x.size()) &&
               mainIdx < static_cast<int>(cp.y.size())) {
                double px0 = cp.x[mainIdx - 3], py0 = cp.y[mainIdx - 3];
                double px1 = cp.x[mainIdx - 2], py1 = cp.y[mainIdx - 2];
                double px2 = cp.x[mainIdx - 1], py2 = cp.y[mainIdx - 1];
                double px3 = cp.x[mainIdx], py3 = cp.y[mainIdx];
                double u = 1.0 - param;
                outXY[0] = u * u * u * px0 + 3 * u * u * param * px1 +
                    3 * u * param * param * px2 + param * param * param * px3;
                outXY[1] = u * u * u * py0 + 3 * u * u * param * py1 +
                    3 * u * param * param * py2 + param * param * param * py3;
            }
        }

        double lerp(double a, double b, double t) {
            return a * (1.0 - t) + b * t;
        }

        // Equal ends give the exact authored value.
        void lerpIfChanged(double &field, double target, double t) {
            if(field != target) {
                field = lerp(field, target, t);
            }
        }

        double easedRatio(const BezierCurveView &curve, double t) {
            return curve.empty() ? t : evaluateBezierCurve(curve, t);
        }

        // Interpolate opacity in byte units and round half away from zero.
        double interpolateOpacity(double a, double b, double t) {
            if(a == b) {
                return a;
            }
            return detail::toNormalizedOpacity(
                static_cast<int>(std::round(lerp(a * 255.0, b * 255.0, t))));
        }

        // Interpolate along the shorter arc.
        double interpolateAngle(double a, double b, double t) {
            if(a == b) {
                return a;
            }
            if(a - b > 180.0) {
                b += 360.0;
            } else if(b - a > 180.0) {
                b -= 360.0;
            }
            const double angle = lerp(a, b, t);
            return angle < 0.0   ? angle + 360.0
                : angle >= 360.0 ? angle - 360.0
                                 : angle;
        }

    } // namespace

    // Evaluate a cubic bezier curve at parameter t.
    // x[] holds time control points, y[] holds value control points,
    // arranged in segments of 4 points with step 3 (shared endpoints).
    double evaluateBezierCurve(const BezierCurveView &curve, double t) {
        if(curve.x.size() < 2 || curve.y.size() < 2)
            return t;
        if(curve.x.size() != curve.y.size())
            return t;
        const size_t n = curve.x.size();
        if(curve.x[0] >= t)
            return curve.y[0];
        if(curve.x[n - 1] <= t)
            return curve.y[n - 1];
        // Find the cubic segment where x[i] >= t (step 3).
        size_t i = 0;
        while(i < n && curve.x[i] < t)
            i += 3;
        if(i < 3 || i >= n)
            return t;
        // Cubic bezier: P0=y[i-3], P1=y[i-2], P2=y[i-1], P3=y[i]
        const double p0 = curve.y[i - 3];
        const double p1 = curve.y[i - 2];
        const double p2 = curve.y[i - 1];
        const double p3 = curve.y[i];
        const double u = 1.0 - t;
        return u * u * u * p0 + 3.0 * u * u * t * p1 + 3.0 * u * t * t * p2 +
            t * t * t * p3;
    }

    // Interpolate position with optional easing (ccc) and spline rotation
    // (cp).
    std::array<double, 3>
    interpolatePosition(const std::array<double, 3> &srcPos,
                        const std::array<double, 3> &dstPos,
                        const EasingCurvesView &curves, int coordinateMode,
                        double t) {
        const auto &easingCurve = curves.ccc;
        const auto &rotationCurve = curves.cp;
        std::array<double, 3> outPos{};
        // Skip interpolation when endpoints are identical.
        if(srcPos == dstPos) {
            return srcPos;
        }
        // Apply easing curve if present.
        double et =
            !easingCurve.empty() ? evaluateBezierCurve(easingCurve, t) : t;
        if(rotationCurve.empty()) {
            // Linear interpolation path.
            for(int i = 0; i < 3; ++i)
                outPos[i] = (srcPos[i] != dstPos[i])
                    ? srcPos[i] * (1 - et) + dstPos[i] * et
                    : srcPos[i];
            return outPos;
        }
        // Spline rotation path.
        double rot[2] = { 1.0, 0.0 };
        evaluateControlPointCurve(rot, rotationCurve, et);
        double cosA = rot[0], sinA = rot[1];
        if(coordinateMode == 0) {
            double dx = dstPos[0] - srcPos[0], dy = dstPos[1] - srcPos[1];
            outPos[0] = srcPos[0] + dx * cosA - dy * sinA;
            outPos[1] = srcPos[1] + dx * sinA + dy * cosA;
            outPos[2] = (srcPos[2] != dstPos[2])
                ? srcPos[2] * (1 - et) + dstPos[2] * et
                : srcPos[2];
        } else if(coordinateMode == 1) {
            double dx = dstPos[0] - srcPos[0], dz = dstPos[2] - srcPos[2];
            outPos[0] = srcPos[0] + dx * cosA - dz * sinA;
            outPos[1] = (srcPos[1] != dstPos[1])
                ? srcPos[1] * (1 - et) + dstPos[1] * et
                : srcPos[1];
            outPos[2] = srcPos[2] + dz * cosA + dx * sinA;
        } else {
            outPos[0] = srcPos[0];
            outPos[1] = srcPos[1];
            outPos[2] = srcPos[2];
        }
        return outPos;
    }

    void interpolateFrame(detail::FrameTransformChannels &state,
                          const detail::FrameTransformChannels &next,
                          const EasingCurvesView &curves, int coordinateMode,
                          double t) {
        const auto position = interpolatePosition({ state.x, state.y, state.z },
                                                  { next.x, next.y, next.z },
                                                  curves, coordinateMode, t);
        state.x = position[0];
        state.y = position[1];
        state.z = position[2];
        state.ox = lerp(state.ox, next.ox, t);
        state.oy = lerp(state.oy, next.oy, t);
        state.opacity = interpolateOpacity(state.opacity, next.opacity, t);
        state.angle = interpolateAngle(state.angle, next.angle,
                                       easedRatio(curves.acc, t));
        const double zoom = easedRatio(curves.zcc, t);
        lerpIfChanged(state.scaleX, next.scaleX, zoom);
        lerpIfChanged(state.scaleY, next.scaleY, zoom);
        const double slant = easedRatio(curves.scc, t);
        lerpIfChanged(state.slantX, next.slantX, slant);
        lerpIfChanged(state.slantY, next.slantY, slant);
    }

    void interpolateMesh(std::vector<float> &points,
                         const detail::MeshPatch *from,
                         const detail::MeshPatch *to, double t) {
        points.resize(detail::kRestMeshPatch.size());
        const auto &a = from ? *from : detail::kRestMeshPatch;
        if(t <= 0.0 || (!from && !to)) {
            std::transform(a.begin(), a.end(), points.begin(),
                           [](double v) { return static_cast<float>(v); });
            return;
        }
        const auto &b = to ? *to : detail::kRestMeshPatch;
        std::transform(a.begin(), a.end(), b.begin(), points.begin(),
                       [t](double from, double to) {
                           return static_cast<float>(lerp(from, to, t));
                       });
    }

} // namespace motion::internal
