//
// Values between two compiled keyframes.
//
#pragma once

#include <array>
#include <vector>

#include "../motion/MotionChannels.h"
#include "../player/PlayerCurves.h"

namespace motion::internal {

    // Return t when the curve is not usable.
    double evaluateBezierCurve(const BezierCurveView &curve, double t);

    // Move from srcPos to dstPos with the easing curve and the rotation spline
    // of the first keyframe. Coordinate mode 0 turns in the XY plane, mode 1
    // in the XZ plane.
    std::array<double, 3>
    interpolatePosition(const std::array<double, 3> &srcPos,
                        const std::array<double, 3> &dstPos,
                        const EasingCurvesView &curves, int coordinateMode,
                        double t);

    // Move `state` toward `next`. Flips keep the value of the first keyframe.
    void interpolateFrame(detail::FrameTransformChannels &state,
                          const detail::FrameTransformChannels &next,
                          const EasingCurvesView &curves, int coordinateMode,
                          double t);

    // A null patch is the rest pose.
    void interpolateMesh(std::vector<float> &points,
                         const detail::MeshPatch *from,
                         const detail::MeshPatch *to, double t);

} // namespace motion::internal
