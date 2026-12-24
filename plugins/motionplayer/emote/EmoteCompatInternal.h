#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace motion {
    namespace detail {

        // E-mote 零件是高分辨率插画网格，不是像素画。Affine/Mesh 复制必须走
        // 双线性，否则旋转和缩放后立绘边缘会呈锯齿。数值对齐
        // tTVPBBStretchType::stFastLinear。
        constexpr int kEmoteRasterStretchType = 1;

        // A node joins the parent bounds and render graph only when it owns a
        // child Player created from the PSB motion-reference structure
        // (nodeType == 3). Source prefixes and labels are excluded from this
        // decision.
        inline bool shouldMergeEmoteBoundedChild(int nodeType) {
            return nodeType == 3;
        }

        inline bool clipLabelMatchesRequest(const std::string &label,
                                            const std::string &requested) {
            if(label == requested) {
                return true;
            }
            return !requested.empty() && label.size() > requested.size() &&
                label.compare(0, requested.size(), requested) == 0 &&
                label[requested.size()] == '(';
        }

        struct MultiCacheCandidate {
            std::string chara;
            std::string motion;
            std::uint64_t loadGeneration = 0;
            bool mostRecentlyLoaded = false;
            bool hasSnapshot = false;
        };

        inline std::size_t selectMultiCacheCandidate(
            const std::vector<MultiCacheCandidate> &candidates,
            const std::string &requestedChara,
            const std::string &requestedMotion) {
            std::size_t selected = std::numeric_limits<std::size_t>::max();
            bool bestIsMostRecentlyLoaded = false;
            std::uint64_t bestGeneration = 0;
            for(std::size_t index = 0; index < candidates.size(); ++index) {
                const auto &candidate = candidates[index];
                if(!candidate.hasSnapshot || candidate.chara.empty() ||
                   candidate.motion.empty() ||
                   (!requestedChara.empty() &&
                    candidate.chara != requestedChara) ||
                   (!requestedMotion.empty() &&
                    candidate.motion != requestedMotion)) {
                    continue;
                }

                if(selected == std::numeric_limits<std::size_t>::max() ||
                   (candidate.mostRecentlyLoaded &&
                    !bestIsMostRecentlyLoaded) ||
                   (candidate.mostRecentlyLoaded ==
                        bestIsMostRecentlyLoaded &&
                    candidate.loadGeneration > bestGeneration)) {
                    selected = index;
                    bestIsMostRecentlyLoaded = candidate.mostRecentlyLoaded;
                    bestGeneration = candidate.loadGeneration;
                }
            }
            return selected;
        }

        // E-mote authored masks are antialiased alpha composites. Only an
        // E-mote-like runtime in alpha mask mode uses the continuous mask path.
        inline bool shouldUseContinuousEmoteMask(bool emoteLike,
                                                  int maskMode) {
            return emoteLike && maskMode != 0;
        }

        inline std::uint8_t applyMotionMaskAlpha(
            std::uint8_t destinationAlpha, std::uint8_t sourceAlpha,
            int itemFlags, int maskMode, int threshold) {
            const int src = static_cast<int>(sourceAlpha);
            const int dst = static_cast<int>(destinationAlpha);
            if(maskMode == 0) {
                switch(itemFlags) {
                    case 1:
                        return src < threshold ? 0 : destinationAlpha;
                    case 2:
                        return src >= threshold ? 0 : destinationAlpha;
                    case 5:
                    case 6:
                        return src >= threshold ? 255 : destinationAlpha;
                    default:
                        return destinationAlpha;
                }
            }

            switch(itemFlags) {
                case 1:
                    return static_cast<std::uint8_t>((dst * src) / 255);
                case 2:
                    return static_cast<std::uint8_t>(((255 - src) * dst) /
                                                     255);
                case 5:
                case 6:
                    return static_cast<std::uint8_t>(
                        src + (((255 - src) * dst) / 255));
                default:
                    return destinationAlpha;
            }
        }

        inline std::uint8_t unionMotionMaskAlpha(
            std::uint8_t accumulatedAlpha, std::uint8_t sourceAlpha,
            int maskMode, int threshold) {
            if(maskMode == 0) {
                return sourceAlpha >= threshold ? 255 : accumulatedAlpha;
            }
            const int accumulated = static_cast<int>(accumulatedAlpha);
            const int source = static_cast<int>(sourceAlpha);
            return static_cast<std::uint8_t>(
                accumulated + (((255 - accumulated) * source) / 255));
        }

        // 一个 mask surface 与目标矩形的交集，输出目标局部坐标的 dst 位置与
        // surface 局部坐标的 src 位置。覆盖判定与 CPU 逐像素版一致：
        // surface 像素被采用当且仅当 sourceX/Y 落在 surface 尺寸内且目标
        // 坐标落在目标矩形内。无交集返回 false。
        struct MotionMaskSurfaceRect {
            int dstLeft = 0;
            int dstTop = 0;
            int srcLeft = 0;
            int srcTop = 0;
            int width = 0;
            int height = 0;
        };

        inline bool motionMaskSurfaceRect(int dstWorldLeft, int dstWorldTop,
                                          int dstWidth, int dstHeight,
                                          int surfaceWorldLeft,
                                          int surfaceWorldTop,
                                          int surfaceWidth, int surfaceHeight,
                                          MotionMaskSurfaceRect &out) {
            const int left = std::max(0, surfaceWorldLeft - dstWorldLeft);
            const int top = std::max(0, surfaceWorldTop - dstWorldTop);
            const int right = std::min(
                dstWidth, surfaceWorldLeft + surfaceWidth - dstWorldLeft);
            const int bottom = std::min(
                dstHeight, surfaceWorldTop + surfaceHeight - dstWorldTop);
            if(left >= right || top >= bottom) {
                return false;
            }
            out.dstLeft = left;
            out.dstTop = top;
            out.srcLeft = left + dstWorldLeft - surfaceWorldLeft;
            out.srcTop = top + dstWorldTop - surfaceWorldTop;
            out.width = right - left;
            out.height = bottom - top;
            return true;
        }

        inline std::uint8_t applyMotionCompositeMaskAlpha(
            std::uint8_t destinationAlpha, std::uint8_t unionAlpha,
            int compositeFlags, int maskMode, int threshold) {
            return applyMotionMaskAlpha(destinationAlpha, unionAlpha,
                                        compositeFlags & 3, maskMode,
                                        threshold);
        }

        inline std::string renderSourceCacheIdentity(
            const std::string &motionPath, const std::string &sourceKey) {
            return motionPath + '\n' + sourceKey;
        }

        // Preserve Bezier/mesh deformation when the node has parameterized
        // data, an authored frame `bp`, or an ancestor mesh surface.
        inline bool nodeKeepsEmoteDeformation(bool parameterized,
                                              bool hasFrameBp,
                                              bool hasMeshAncestor) {
            return parameterized || hasFrameBp || hasMeshAncestor;
        }

        struct MeshDivisionPlan {
            int divX = 2;
            int divY = 2;
            bool useAffineGrid = true;
        };

        inline MeshDivisionPlan
        planEmoteMeshDivision(int authoredDivision, double meshDivisionRatio,
                              bool hasUnitBp, bool unitBpNearIdentity,
                              bool keepDeformation, double clipW,
                              double clipH) {
            // Clamp meshDivision to 1...50, then derive divX/divY from icon
            // dimensions. TJS meshDivisionRatio scales the authored division.
            // hasUnitBp and unitBpNearIdentity remain compatibility accessors
            // outside mesh selection.
            constexpr int kMeshDivHardCap = 50;

            const double ratio = (std::isfinite(meshDivisionRatio) &&
                                  meshDivisionRatio > 0.0)
                ? meshDivisionRatio
                : 1.0;
            int divTotal = static_cast<int>(std::lround(
                static_cast<double>(std::max(authoredDivision, 0)) * ratio));
            if(divTotal < 1) {
                divTotal = 4;
            }
            if(divTotal > kMeshDivHardCap) {
                divTotal = kMeshDivHardCap;
            }

            MeshDivisionPlan plan;
            plan.useAffineGrid = !keepDeformation;
            (void)hasUnitBp;
            (void)unitBpNearIdentity;
            if(plan.useAffineGrid) {
                plan.divX = 2;
                plan.divY = 2;
                return plan;
            }

            const double width = clipW > 0.0 ? clipW : 1.0;
            const double height = clipH > 0.0 ? clipH : 1.0;
            plan.divX = static_cast<int>(static_cast<double>(divTotal) * width /
                                         (width + height)) +
                1;
            plan.divY = divTotal - plan.divX + 2;
            if(plan.divX < 2) {
                plan.divX = 2;
            }
            if(plan.divY < 2) {
                plan.divY = 2;
            }
            return plan;
        }

        inline std::array<float, 8> quadCornersToMeshPoints(
            const std::array<float, 8> &corners) {
            // MeshCopy 2x2 is row-major: TL, TR, BL, BR. MotionNode corners
            // are TL, TR, BR, BL.
            return { corners[0], corners[1], corners[2], corners[3],
                     corners[6], corners[7], corners[4], corners[5] };
        }

        // A flattened plain bitmap root is already a complete colour draw.
        // Only items that had an authored render parent in their own Player
        // may carry that relationship across the outer Player boundary;
        // otherwise a later composite group can absorb and cover unrelated
        // sticker/eye-white variants that merely share the wrapper slot.
        inline bool flattenedItemKeepsOuterRenderAncestor(
            bool hadScopedRenderParent) {
            return hadScopedRenderParent;
        }

        inline bool boundsAreUsable(double minX, double minY, double maxX,
                                    double maxY) {
            return std::isfinite(minX) && std::isfinite(minY) &&
                std::isfinite(maxX) && std::isfinite(maxY) && maxX > minX &&
                maxY > minY && std::fabs(minX) < 1.0e307 &&
                std::fabs(minY) < 1.0e307 && std::fabs(maxX) < 1.0e307 &&
                std::fabs(maxY) < 1.0e307;
        }

        inline bool pointInAabb(double x, double y, double minX, double minY,
                                double maxX, double maxY) {
            return boundsAreUsable(minX, minY, maxX, maxY) && x >= minX &&
                x <= maxX && y >= minY && y <= maxY;
        }

        // 慢帧归因阈值（毫秒）。稳态下 draw/progress 各 1~3ms，而尖峰帧的
        // tickMs 有 100~440ms；既有的 sla.*.stats 是 3 秒窗平均，按构造会把
        // 离群帧抹平，所以慢帧要单独逐次打点。默认一个 vsync 帧预算：超过它
        // 的单次调用本身就等于一帧掉帧，不需要再挑经验值。
        constexpr double kSlowPhaseDefaultMs = 16.0;

        // env 为空/不可解析 → 默认值；<= 0 → 关闭（返回 0）。故意不接受负数
        // 当“无限大”，关闭要显式写 0 或负数，避免手滑写成 -1 反而全量打点。
        inline double slowPhaseThresholdMs(const char *env) {
            if(env == nullptr || env[0] == '\0') {
                return kSlowPhaseDefaultMs;
            }
            char *end = nullptr;
            const double parsed = std::strtod(env, &end);
            if(end == env || !std::isfinite(parsed)) {
                return kSlowPhaseDefaultMs;
            }
            return parsed > 0.0 ? parsed : 0.0;
        }

    } // namespace detail
} // namespace motion
