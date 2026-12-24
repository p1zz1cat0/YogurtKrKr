#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace motion::internal {

    struct CurveValueRange {
        std::uint32_t first = 0;
        std::uint32_t end = 0;
    };
    static_assert(sizeof(CurveValueRange) == 8);

    struct SplineSegmentRecord {
        CurveValueRange x;
        CurveValueRange y;
        CurveValueRange p;
    };
    static_assert(sizeof(SplineSegmentRecord) == 24);

    // Zero-allocation read-only curve views backed by Motion Image storage.
    struct BezierCurveView {
        std::span<const double> x;
        std::span<const double> y;

        [[nodiscard]] bool empty() const noexcept { return x.empty(); }
    };

    struct SplineSegmentView {
        std::span<const double> x;
        std::span<const double> y;
        std::span<const double> p;
    };

    struct ControlPointCurveView {
        std::span<const double> x;
        std::span<const double> y;
        std::span<const double> t;
        std::span<const SplineSegmentRecord> segments;
        std::span<const double> values;

        [[nodiscard]] bool empty() const noexcept { return t.empty(); }
        [[nodiscard]] std::size_t segmentCount() const noexcept {
            return segments.size();
        }
        [[nodiscard]] SplineSegmentView
        segment(std::size_t index) const noexcept {
            const auto &seg = segments[index];
            return {
                values.subspan(seg.x.first, seg.x.end - seg.x.first),
                values.subspan(seg.y.first, seg.y.end - seg.y.first),
                values.subspan(seg.p.first, seg.p.end - seg.p.first),
            };
        }
    };

    struct EasingCurvesView {
        BezierCurveView ccc; // Position and color easing curve.
        BezierCurveView acc; // Angle easing curve.
        BezierCurveView zcc; // Zoom easing curve.
        BezierCurveView scc; // Slant easing curve.
        ControlPointCurveView cp; // Rotation spline curve.

        [[nodiscard]] bool empty() const noexcept {
            return ccc.empty() && acc.empty() && zcc.empty() && scc.empty() &&
                cp.empty();
        }
    };

} // namespace motion::internal
