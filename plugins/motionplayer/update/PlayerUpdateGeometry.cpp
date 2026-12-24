// PlayerUpdateGeometry.cpp — updateLayers geometry, visibility, camera, and
// Geometry update phases.
#include "PlayerUpdateLayersInternal.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <vector>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#endif

namespace motion {
    namespace {
        // One dense mesh grid to build after the vertex loop.
        struct MeshGridJob {
            detail::MotionNode *node;
            double orgX, orgY;
            double mw11, mw12, mw21, mw22;
            bool ownMesh;
            size_t chainBegin, chainEnd; // range in the shared chain list
        };

        void evalPatchPoint(const float *mesh, float u, float v, float &outX,
                            float &outY) {
            // Accumulate in row order before writing either output.
            const float su = 1.f - u, sv = 1.f - v;
            const float bu[4] = { su * su * su, 3.f * su * su * u,
                                  3.f * su * u * u, u * u * u };
            const float bv[4] = { sv * sv * sv, 3.f * sv * sv * v,
                                  3.f * sv * v * v, v * v * v };
            float resultX = 0;
            float resultY = 0;
            for(int i = 0; i < 16; ++i) {
                const float w = bv[i >> 2] * bu[i & 3];
                resultX += mesh[i * 2] * w;
                resultY += mesh[i * 2 + 1] * w;
            }
            outX = resultX;
            outY = resultY;
        }

        using MeshChainList = std::vector<const detail::MotionNode *>;

        void buildMeshGrid(const MeshGridJob &job,
                           const MeshChainList &chains) {
            auto &vn = *job.node;
            float *grid = vn.meshRenderPoints.data();
            for(int gy = 0; gy < vn.meshDivY; ++gy) {
                const float v = vn.meshDivY > 1
                    ? static_cast<float>(gy) / (vn.meshDivY - 1)
                    : 0.0f;
                for(int gx = 0; gx < vn.meshDivX; ++gx) {
                    const float u = vn.meshDivX > 1
                        ? static_cast<float>(gx) / (vn.meshDivX - 1)
                        : 0.0f;
                    float px = static_cast<float>(job.orgX + u * job.mw11 +
                                                  v * job.mw12);
                    float py = static_cast<float>(job.orgY + u * job.mw21 +
                                                  v * job.mw22);
                    if(job.ownMesh) {
                        evalPatchPoint(vn.meshWorldControlPoints.data(), u,
                                       v, px, py);
                    }
                    const size_t point =
                        static_cast<size_t>(gy * vn.meshDivX + gx) * 2;
                    grid[point] = px;
                    grid[point + 1] = py;
                }
            }
            const size_t gridCount = vn.meshRenderPoints.size() / 2;
            for(size_t c = job.chainBegin; c < job.chainEnd; ++c) {
                const auto &a = *chains[c];
                // Locals let the compiler keep the patch in registers. The
                // grid stores are floats and could alias the vector data.
                float patch[32];
                std::copy_n(a.meshWorldControlPoints.data(), 32, patch);
                const float offX = a.meshInvOffX, offY = a.meshInvOffY;
                const double inv11 = a.meshInvM11, inv12 = a.meshInvM12;
                const double inv21 = a.meshInvM21, inv22 = a.meshInvM22;
                for(size_t point = 0; point < gridCount; ++point) {
                    const float x = grid[point * 2] + offX;
                    const float y = grid[point * 2 + 1] + offY;
                    const float u = static_cast<float>(inv11 * x + inv12 * y);
                    const float v = static_cast<float>(inv21 * x + inv22 * y);
                    evalPatchPoint(patch, u, v, grid[point * 2],
                                   grid[point * 2 + 1]);
                }
            }
        }

        // Each job writes only its own node grid and reads only finished
        // ancestor patches, so the jobs are independent.
        void runMeshGridJobs(const std::vector<MeshGridJob> &jobs,
                             const MeshChainList &chains,
                             size_t work) {
            // Below this many point evaluations the dispatch costs more than it
            // saves.
            constexpr size_t kParallelWork = 16384;
    #if defined(__APPLE__)
            if(work >= kParallelWork && jobs.size() > 1) {
                struct Context {
                    const std::vector<MeshGridJob> *jobs;
                    const MeshChainList *chains;
                } context{ &jobs, &chains };
                dispatch_apply_f(jobs.size(), DISPATCH_APPLY_AUTO, &context,
                                 [](void *raw, size_t index) {
                                     const auto *ctx =
                                         static_cast<const Context *>(raw);
                                     buildMeshGrid((*ctx->jobs)[index],
                                                   *ctx->chains);
                                 });
                return;
            }
    #endif
            (void)work;
            for(const auto &job : jobs) {
                buildMeshGrid(job, chains);
            }
        }

        using MotionNodeDeque = std::deque<detail::MotionNode>;

        struct CameraAxisConstraint {
            double minValue = 3.4e38;
            double maxValue = -3.4e38;
            double trackValue = 0;
            bool hasMin = false;
            bool hasMax = false;
            bool hasTrack = false;
        };

        struct QuadVertexParams {
            double fx, fy;
            double m11, m12, m21, m22;
            double cw, ch;
        };

        struct MeshGridParams {
            double orgX, orgY;
            double mw11, mw12, mw21, mw22;
            double cw, ch;
            bool ownMesh;
        };

        struct VertexComputationContext {
            const MotionNodeDeque &nodes;
            const std::vector<const detail::MotionNode *> &externalMeshParents;
            const std::shared_ptr<detail::MotionSnapshot> &activeMotion;
            // References keep per-node member reads at their original points.
            double &zFactor;
            double &emoteMeshDivisionRatio;
            double &clampedEvalTime;
            int &processedMeshVerticesNum;
            std::vector<MeshGridJob> &gridJobs;
            MeshChainList &gridChains;
            size_t &gridWorkTotal;
        };

        // Evaluate one ancestor patch at a point. Keep the exact float
        // operation order: offset add, inverse matrix, patch accumulate.
        void evalAncestorPatchPoint(const detail::MotionNode &ancestor,
                                    double &posX, double &posY) {
            const float tx = static_cast<float>(posX) + ancestor.meshInvOffX;
            const float ty = static_cast<float>(posY) + ancestor.meshInvOffY;
            const float u = static_cast<float>(ancestor.meshInvM11 * tx +
                                               ancestor.meshInvM12 * ty);
            const float v = static_cast<float>(ancestor.meshInvM21 * tx +
                                               ancestor.meshInvM22 * ty);
            float outX = 0.0f, outY = 0.0f;
            evalPatchPoint(ancestor.meshWorldControlPoints.data(), u, v, outX,
                           outY);
            posX = outX;
            posY = outY;
        }

        void updateMeshDataFlags(detail::MotionNode &vn) {
            vn.hasMeshData = vn.activeSlot().frame->visible && vn.accumulated.active &&
                vn.meshType != 0 && vn.meshControlPoints.size() == 32 &&
                (vn.meshFlags & 0x8) != 0;
            // Patch lifetime latch (see MotionNode.h). Cleared only when the node
            // stops carrying a patch or goes inactive, not when one frame's
            // slot/flags clear hasMeshData.
            vn.patchMeshAlive = vn.hasMeshData ||
                (vn.patchMeshAlive && vn.accumulated.active &&
                 vn.meshControlPoints.size() == 32);
        }

        void updateMeshChainState(detail::MotionNode &vn,
                                  const detail::MotionNode &parentNode,
                                  int parentIdx, size_t nodeCount) {
            // meshAncestorIndex stores the nearest inherited mesh-chain node,
            // distinct from the shape/stencil parent. A combine boundary stays
            // in the chain even when it has no patch of its own.
            if(parentIdx > 0 && parentIdx < static_cast<int>(nodeCount)) {
                vn.meshAncestorIndex =
                    (parentNode.hasMeshData || parentNode.meshCombineEnabled ||
                     parentNode.patchMeshAlive)
                        ? parentIdx
                        : parentNode.meshAncestorIndex;
            } else {
                vn.meshAncestorIndex = -1;
            }
            updateMeshDataFlags(vn);
            vn.meshCombineEnabled = vn.meshAncestorIndex >= 0 &&
                (vn.inheritFlags & 0x02000000) == 0;
            // A node without inherit bit 0x02000000 ignores the parent mesh
            // deformation (After ココナツ "■腕L_親変形無視"). It starts a new mesh
            // chain: its descendants stop here and do not apply the arm
            // patches above it. When the chain continued, hand points outside
            // the arm patch were extrapolated, and the fingers stretched as
            // body_LR moved away from 0.
            if(vn.meshCombineEnabled) {
                vn.meshAncestorIndex = -1;
            }
        }

        // Evaluate shape and camera positions through the inherited chain.
        void applyInheritedMeshChainToVertexPos(const MotionNodeDeque &nodes,
                                                detail::MotionNode &vn) {
            if(((1 << vn.nodeType) & 0x22) == 0) {
                return;
            }
            double px = vn.accumulated.posX;
            double py = vn.accumulated.posY;
            int clipWalk = vn.meshAncestorIndex;
            size_t clipDepth = 0;
            while(clipWalk >= 0 &&
                  clipWalk < static_cast<int>(nodes.size()) &&
                  clipDepth++ < nodes.size()) {
                const auto &cn = nodes[clipWalk];
                if(cn.meshWorldControlPoints.size() == 32) {
                    evalAncestorPatchPoint(cn, px, py);
                }
                clipWalk = cn.meshAncestorIndex;
            }
            vn.vertexPosX = px;
            vn.vertexPosY = py;
            vn.vertexPosZ = vn.accumulated.posZ;
        }

        int correctedCameraConstraintType(const detail::MotionNode &cn) {
            int ctype = cn.anchorType;
            // Adjust constraint axis polarity when the node is flipped.
            if(cn.accumulated.flipX) {
                if(ctype == 0)
                    ctype = 2;
                else if(ctype == 2)
                    ctype = 0;
            }
            if(cn.accumulated.flipY) {
                if(ctype == 3)
                    ctype = 5;
                else if(ctype == 5)
                    ctype = 3;
            }
            return ctype;
        }

        // Types 0..8 group as axis * 3 + kind, kind 0=min, 1=track, 2=max.
        void applyCameraConstraint(CameraAxisConstraint axes[3], int ctype,
                                   const detail::MotionNode &target,
                                   const detail::MotionNode &cn) {
            if(ctype < 0 || ctype > 8) {
                return;
            }
            const int axisIndex = ctype / 3;
            CameraAxisConstraint &axis = axes[axisIndex];
            const double targetPos[3] = { target.accumulated.posX,
                                          target.accumulated.posY,
                                          target.accumulated.posZ };
            const double nodePos[3] = { cn.accumulated.posX,
                                        cn.accumulated.posY,
                                        cn.accumulated.posZ };
            const double d = targetPos[axisIndex] - nodePos[axisIndex];
            switch(ctype % 3) {
                case 0:
                    if(d < 0 && d < axis.minValue) {
                        axis.minValue = d;
                        axis.hasMin = true;
                    }
                    break;
                case 1:
                    axis.trackValue = d;
                    axis.hasTrack = true;
                    break;
                default:
                    if(d > 0 && d > axis.maxValue) {
                        axis.maxValue = d;
                        axis.hasMax = true;
                    }
                    break;
            }
        }

        // Priority: track > max > min > 0.
        double resolveCameraAxisOffset(const CameraAxisConstraint &axis) {
            if(axis.hasTrack)
                return axis.trackValue;
            if(axis.hasMax)
                return axis.maxValue;
            if(axis.hasMin)
                return axis.minValue;
            return 0;
        }

        void buildOwnMeshWorldPoints(detail::MotionNode &vn, double orgX,
                                     double orgY, double mw11, double mw12,
                                     double mw21, double mw22, bool ownMesh) {
            if(!ownMesh) {
                vn.meshWorldControlPoints.clear();
                return;
            }
            const double det = mw11 * mw22 - mw12 * mw21;
            if(std::fabs(det) > 1e-10) {
                vn.meshInvM11 = mw22 / det;
                vn.meshInvM12 = -mw12 / det;
                vn.meshInvM21 = -mw21 / det;
                vn.meshInvM22 = mw11 / det;
                vn.meshInvOffX = -static_cast<float>(orgX);
                vn.meshInvOffY = -static_cast<float>(orgY);
            }
            vn.meshWorldControlPoints.resize(32);
            for(size_t point = 0; point < 16; ++point) {
                const double u = vn.meshControlPoints[point * 2];
                const double v = vn.meshControlPoints[point * 2 + 1];
                vn.meshWorldControlPoints[point * 2] =
                    static_cast<float>(orgX + u * mw11 + v * mw12);
                vn.meshWorldControlPoints[point * 2 + 1] =
                    static_cast<float>(orgY + u * mw21 + v * mw22);
            }
        }

        const detail::MotionNode *resolveMeshDivisionNode(
            const MotionNodeDeque &nodes, size_t nodeIndex,
            const detail::MotionNode &vn, bool ownMesh,
            const std::vector<const detail::MotionNode *> &externalParents) {
            int divisionSource = ownMesh ? static_cast<int>(nodeIndex)
                                         : vn.meshAncestorIndex;
            while(!ownMesh && divisionSource >= 0 &&
                  divisionSource < static_cast<int>(nodes.size()) &&
                  !nodes[divisionSource].hasMeshData &&
                  !nodes[divisionSource].patchMeshAlive) {
                divisionSource = nodes[divisionSource].meshAncestorIndex;
            }
            if(divisionSource >= 0 &&
               divisionSource < static_cast<int>(nodes.size())) {
                return &nodes[divisionSource];
            }
            if(!externalParents.empty()) {
                return externalParents.front();
            }
            return nullptr;
        }

        int computeMeshDivTotal(const detail::MotionNode *divisionNode,
                                bool ownMesh, double cw, double ch,
                                double emoteMeshDivisionRatio) {
            int divTotal = 1;
            if(!divisionNode) {
                return divTotal;
            }
            divTotal = std::clamp(static_cast<int>(
                emoteMeshDivisionRatio *
                static_cast<double>(divisionNode->meshDivision)), 1, 50);
            if(!ownMesh) {
                const double extent =
                    divisionNode->clipW + divisionNode->clipH;
                if(extent > 0.0) {
                    divTotal = std::clamp(static_cast<int>(
                        static_cast<double>(divTotal) *
                        (cw + ch) / extent), 1, 50);
                }
            }
            return divTotal;
        }

        void cascadeOriginThroughAncestor(const detail::MotionNode &ancestor,
                                          double &cascadeOrgX,
                                          double &cascadeOrgY,
                                          MeshChainList &chains, int numPts,
                                          int &processedMeshVerticesNum) {
            if((!ancestor.hasMeshData && !ancestor.patchMeshAlive) ||
               ancestor.meshWorldControlPoints.size() != 32) {
                return;
            }
            chains.push_back(&ancestor);
            evalAncestorPatchPoint(ancestor, cascadeOrgX, cascadeOrgY);
            processedMeshVerticesNum += numPts + 1;
        }

        void cascadeOriginThroughAncestors(
            const MotionNodeDeque &nodes, const detail::MotionNode &vn,
            const std::vector<const detail::MotionNode *> &externalParents,
            MeshChainList &chains, int numPts, int &processedMeshVerticesNum,
            double &cascadeOrgX, double &cascadeOrgY) {
            int meshWalk = vn.meshAncestorIndex;
            size_t meshDepth = 0;
            while(meshWalk >= 0 &&
                  meshWalk < static_cast<int>(nodes.size()) &&
                  meshDepth++ < nodes.size()) {
                const auto &ancestor = nodes[meshWalk];
                cascadeOriginThroughAncestor(ancestor, cascadeOrgX,
                                             cascadeOrgY, chains, numPts,
                                             processedMeshVerticesNum);
                meshWalk = ancestor.meshAncestorIndex;
            }
            for(const auto *ancestor : externalParents) {
                if(ancestor) {
                    cascadeOriginThroughAncestor(*ancestor, cascadeOrgX,
                                                 cascadeOrgY, chains, numPts,
                                                 processedMeshVerticesNum);
                }
            }
        }

        void prepareMeshGrid(detail::MotionNode &vn, size_t nodeIndex,
                             const VertexComputationContext &ctx,
                             const MeshGridParams &grid) {
            const detail::MotionNode *divisionNode = resolveMeshDivisionNode(
                ctx.nodes, nodeIndex, vn, grid.ownMesh, ctx.externalMeshParents);
            const int divTotal = computeMeshDivTotal(
                divisionNode, grid.ownMesh, grid.cw, grid.ch,
                ctx.emoteMeshDivisionRatio);
            const int xSegments = std::clamp(static_cast<int>(
                static_cast<double>(divTotal) * grid.cw / (grid.cw + grid.ch)),
                0, divTotal);
            vn.meshDivX = xSegments + 1;
            vn.meshDivY = divTotal - xSegments + 1;
            const int numPts = vn.meshDivX * vn.meshDivY;
            vn.meshRenderPoints.resize(static_cast<size_t>(numPts) * 2);

            // Only the cascaded origin is needed in this loop. It
            // costs one patch evaluation for each ancestor. The
            // dense grid costs one for each grid point and
            // ancestor, so it goes to gridJobs and runs after the
            // loop. The ancestors are earlier nodes, thus their
            // patches are final when the job runs.
            const size_t chainBegin = ctx.gridChains.size();
            double cascadeOrgX = grid.orgX;
            double cascadeOrgY = grid.orgY;
            cascadeOriginThroughAncestors(ctx.nodes, vn,
                                          ctx.externalMeshParents,
                                          ctx.gridChains, numPts,
                                          ctx.processedMeshVerticesNum,
                                          cascadeOrgX, cascadeOrgY);
            ctx.gridJobs.push_back({ &vn, grid.orgX, grid.orgY, grid.mw11,
                                     grid.mw12, grid.mw21, grid.mw22,
                                     grid.ownMesh, chainBegin,
                                     ctx.gridChains.size() });
            ctx.gridWorkTotal += static_cast<size_t>(numPts) *
                (ctx.gridChains.size() - chainBegin + 1);
            vn.vertexPosX = cascadeOrgX;
            vn.vertexPosY = cascadeOrgY;
        }

        void writeQuadVertices(detail::MotionNode &vn,
                               const QuadVertexParams &quad) {
            const double fx = quad.fx, fy = quad.fy;
            const double m11 = quad.m11, m12 = quad.m12;
            const double m21 = quad.m21, m22 = quad.m22;
            const double cw = quad.cw, ch = quad.ch;
            vn.vertices[0] = static_cast<float>(fx);
            vn.vertices[1] = static_cast<float>(fy);
            vn.vertices[2] = static_cast<float>(fx + m11 * cw);
            vn.vertices[3] = static_cast<float>(fy + m21 * cw);
            vn.vertices[4] =
                static_cast<float>(fx + m11 * cw + m12 * ch);
            vn.vertices[5] =
                static_cast<float>(fy + m21 * cw + m22 * ch);
            vn.vertices[6] = static_cast<float>(fx + m12 * ch);
            vn.vertices[7] = static_cast<float>(fy + m22 * ch);
        }

        void traceQuadVertices(const detail::MotionNode &vn,
                               const std::shared_ptr<detail::MotionSnapshot>
                                   &activeMotion,
                               double clampedEvalTime,
                               const QuadVertexParams &quad) {
            if(!detail::logoChainTraceEnabled(activeMotion)) {
                return;
            }
            const auto motionPath = activeMotion->path;
            const double fx = quad.fx, fy = quad.fy;
            const double m11 = quad.m11, m12 = quad.m12;
            const double m21 = quad.m21, m22 = quad.m22;
            const double cw = quad.cw, ch = quad.ch;
            const std::array<float, 8> expectedVertices = {
                static_cast<float>(fx),
                static_cast<float>(fy),
                static_cast<float>(fx + m11 * cw),
                static_cast<float>(fy + m21 * cw),
                static_cast<float>(fx + m11 * cw + m12 * ch),
                static_cast<float>(fy + m21 * cw + m22 * ch),
                static_cast<float>(fx + m12 * ch),
                static_cast<float>(fy + m22 * ch)
            };
            bool ok = true;
            for(size_t ei = 0; ei < expectedVertices.size(); ++ei) {
                if(std::fabs(vn.vertices[ei] -
                             expectedVertices[ei]) > 0.01f) {
                    ok = false;
                    break;
                }
            }
            detail::logoChainTraceCheck(
                motionPath, "updateLayers.phase3.vertices",
                "phase3.vertices", clampedEvalTime,
                fmt::format(
                    "pos=({:.3f},{:.3f}) clip=({:.3f},{:.3f}) "
                    "m=({:.6f},{:.6f},{:.6f},{:.6f}) "
                    "exp=[{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:"
                    ".3f},{:.3f},{:.3f}]",
                    fx, fy, cw, ch, m11, m12, m21, m22,
                    expectedVertices[0], expectedVertices[1],
                    expectedVertices[2], expectedVertices[3],
                    expectedVertices[4], expectedVertices[5],
                    expectedVertices[6], expectedVertices[7]),
                fmt::format("src={} "
                            "act=[{:.3f},{:.3f},{:.3f},{:.3f},{"
                            ":.3f},{:.3f},{:.3f},{:.3f}]",
                            vn.interpolatedCache.source == 0
                                ? std::string_view("<none>")
                                : activeMotion->compiled->source(
                                      static_cast<std::uint32_t>(
                                          vn.interpolatedCache.source)),
                            vn.vertices[0], vn.vertices[1],
                            vn.vertices[2], vn.vertices[3],
                            vn.vertices[4], vn.vertices[5],
                            vn.vertices[6], vn.vertices[7]),
                ok,
                "vertex output diverged from expected corners");
        }

        // Publish node properties to the TJS layer object when forceVisible is set.
        void publishVertexPropertiesToLayer(const detail::MotionNode &vn,
                                            const QuadVertexParams &quad,
                                            double totalOX, double totalOY) {
            if(!vn.forceVisible || !vn.tjsLayerObject) {
                return;
            }
            auto *tjsObj =
                static_cast<iTJSDispatch2 *>(vn.tjsLayerObject);
            try {
                tTJSVariant posXv(vn.vertexPosX);
                tTJSVariant posYv(vn.vertexPosY);
                tTJSVariant m11v(quad.m11), m12v(quad.m12), m21v(quad.m21),
                    m22v(quad.m22);
                tTJSVariant wv(quad.cw);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("width"),
                                nullptr, &wv, tjsObj);
                tTJSVariant hv(quad.ch);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("height"),
                                nullptr, &hv, tjsObj);
                tTJSVariant oxv(totalOX);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("originX"),
                                nullptr, &oxv, tjsObj);
                tTJSVariant oyv(totalOY);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("originY"),
                                nullptr, &oyv, tjsObj);
                tTJSVariant fxv(
                    static_cast<tjs_int>(vn.accumulated.flipX));
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("flipX"),
                                nullptr, &fxv, tjsObj);
                tTJSVariant fyv(
                    static_cast<tjs_int>(vn.accumulated.flipY));
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("flipY"),
                                nullptr, &fyv, tjsObj);
                tTJSVariant zxv(vn.accumulated.scaleX);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("zoomX"),
                                nullptr, &zxv, tjsObj);
                tTJSVariant zyv(vn.accumulated.scaleY);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("zoomY"),
                                nullptr, &zyv, tjsObj);
                tTJSVariant sxv(vn.accumulated.slantX);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("slantX"),
                                nullptr, &sxv, tjsObj);
                tTJSVariant av(vn.accumulated.angle);
                tjsObj->PropSet(TJS_MEMBERENSURE, TJS_W("angle"),
                                nullptr, &av, tjsObj);
            } catch(...) {
            }
        }

        void computeSourceNodeVertices(detail::MotionNode &vn, size_t nodeIndex,
                                       const VertexComputationContext &ctx) {
            const double m11 = vn.accumulated.m11,
                         m12 = vn.accumulated.m12;
            const double m21 = vn.accumulated.m21,
                         m22 = vn.accumulated.m22;
            const double posX = vn.accumulated.posX;
            const double posY =
                vn.accumulated.posY + vn.accumulated.posZ * ctx.zFactor;

            // Compute transformed top-left origin from source and clip origins.
            const double totalOX = vn.originX + vn.clipOriginX;
            const double totalOY = vn.originY + vn.clipOriginY;
            const double orgX = posX - (m12 * totalOY + totalOX * m11);
            const double orgY = posY - (totalOY * m22 + totalOX * m21);
            vn.vertexPosX = orgX;
            vn.vertexPosY = orgY;
            vn.vertexPosZ = vn.accumulated.posZ;

            const double cw = vn.clipW;
            const double ch = vn.clipH;

            // Keep authored unit patch, dense render grid, and world-space
            // control patch in separate buffers so a node's own patch is
            // not applied twice.
            const bool ownMesh = vn.meshType == 1 &&
                vn.meshControlPoints.size() == 32 && cw > 0.0 &&
                ch > 0.0;
            const double mw11 = m11 * cw, mw12 = m12 * ch;
            const double mw21 = m21 * cw, mw22 = m22 * ch;
            buildOwnMeshWorldPoints(vn, orgX, orgY, mw11, mw12, mw21, mw22,
                                    ownMesh);

            if((vn.meshAncestorIndex >= 0 ||
                !ctx.externalMeshParents.empty()) &&
               cw > 0.0 && ch > 0.0) {
                prepareMeshGrid(vn, nodeIndex, ctx,
                                { orgX, orgY, mw11, mw12, mw21, mw22, cw, ch,
                                  ownMesh });
            } else {
                vn.meshRenderPoints.clear();
                vn.meshDivX = 0;
                vn.meshDivY = 0;
            }

            // Write 4-corner quad vertices.
            const QuadVertexParams quad{ vn.vertexPosX, vn.vertexPosY,
                                         m11, m12, m21, m22, cw, ch };
            writeQuadVertices(vn, quad);
            traceQuadVertices(vn, ctx.activeMotion, ctx.clampedEvalTime, quad);
            publishVertexPropertiesToLayer(vn, quad, totalOX, totalOY);
        }

        void resolveVisibleAncestor(const MotionNodeDeque &nodes,
                                    detail::MotionNode &node) {
            // Find nearest visible ancestor.
            const int pIdx = node.parentIndex;
            if(pIdx < 0 || pIdx >= static_cast<int>(nodes.size())) {
                return;
            }
            node.visibleAncestorIndex =
                nodes[pIdx].drawFlag ? pIdx : nodes[pIdx].visibleAncestorIndex;
        }

        // Resolve drawFlag from slot state, stencilType, activity, and source.
        bool resolveDrawFlag(const detail::MotionNode &node,
                             bool hasVariableLabels, int visBitmask) {
            if(!node.activeSlot().frame->visible) {
                return false;
            }
            if(node.stencilType == 0) {
                const bool emoteDrawableStencilZero =
                    hasVariableLabels && node.hasSource;
                if(!emoteDrawableStencilZero) {
                    return false;
                }
                if(!node.accumulated.active) {
                    return false;
                }
            } else if(!node.accumulated.active) {
                return false;
            }
            if(node.forceVisible ||
               (visBitmask & (1 << node.nodeType)) != 0) {
                return node.hasSource;
            }
            // Active node, not in renderable bitmask, not forceVisible:
            // v9 stays as active (non-zero) -> drawFlag = true
            return true;
        }

        void inheritParentClipIndex(detail::MotionNode &sn,
                                    const MotionNodeDeque &nodes) {
            if(sn.parentIndex >= 0 &&
               sn.parentIndex < static_cast<int>(nodes.size())) {
                sn.parentClipIndex = nodes[sn.parentIndex].parentClipIndex;
            }
        }

        void computeShapeAABB(detail::MotionNode &sn,
                              const MotionNodeDeque &nodes, double zFactor,
                              int nodeIndex) {
            const double m11 = sn.accumulated.m11, m12 = sn.accumulated.m12;
            const double m21 = sn.accumulated.m21, m22 = sn.accumulated.m22;
            const double px = sn.accumulated.posX, py = sn.accumulated.posY;
            const double pzs = sn.accumulated.posZ * zFactor + py;
            const double ox = sn.clipOriginX, oy = sn.clipOriginY;
            const double oox = ox * m11 + oy * m12;
            const double ooy = ox * m21 + oy * m22;
            // Extent = matrix × 16
            const double ex1 = m11 * 16.0, ex2 = m12 * 16.0;
            const double ey1 = m21 * 16.0, ey2 = m22 * 16.0;
            double xMin = px - ex1 - ex2 - oox;
            double xMax = px + ex1 + ex2 - oox;
            double yMin = pzs - ey1 - ey2 - ooy;
            double yMax = pzs + ey1 + ey2 - ooy;
            if(xMin > xMax)
                std::swap(xMin, xMax);
            if(yMin > yMax)
                std::swap(yMin, yMax);
            sn.shapeAABB[0] = static_cast<float>(xMin);
            sn.shapeAABB[1] = static_cast<float>(yMin);
            sn.shapeAABB[2] = static_cast<float>(xMax);
            sn.shapeAABB[3] = static_cast<float>(yMax);
            // Clamp to parent clip rectangle.
            if(sn.parentClipIndex >= 0 &&
               sn.parentClipIndex < static_cast<int>(nodes.size())) {
                const auto &pc = nodes[sn.parentClipIndex];
                if(pc.shapeAABB[0] > sn.shapeAABB[0])
                    sn.shapeAABB[0] = pc.shapeAABB[0];
                if(pc.shapeAABB[1] > sn.shapeAABB[1])
                    sn.shapeAABB[1] = pc.shapeAABB[1];
                if(pc.shapeAABB[2] < sn.shapeAABB[2])
                    sn.shapeAABB[2] = pc.shapeAABB[2];
                if(pc.shapeAABB[3] < sn.shapeAABB[3])
                    sn.shapeAABB[3] = pc.shapeAABB[3];
            }
            sn.parentClipIndex = nodeIndex;
        }

        void traceShapeAABB(const detail::MotionNode &sn,
                            const std::string &motionPath,
                            double clampedEvalTime) {
            if(!(detail::logoSnapshotMarkEnabledForPath(motionPath) &&
                 motionPath.find("m2logo.mtn") != std::string::npos &&
                 clampedEvalTime >= 43.0 && clampedEvalTime <= 50.0 &&
                 sn.index == 18)) {
                return;
            }
            std::fprintf(
                stderr,
                "SNAPSHAPE frame=%.3f nodeIndex=%d label=%.*s "
                "slotOxOy=(%.3f,%.3f) interpOxOy=(%.3f,%.3f) "
                "clipOrigin=(%.3f,%.3f) accumPos=(%.3f,%.3f,%.3f) "
                "m=(%.6f,%.6f,%.6f,%.6f) shapeAABB=[%.3f,%.3f,%.3f,%.3f] "
                "parentClipIndex=%d\n",
                clampedEvalTime, sn.index,
                sn.layerName.empty() ? 6 : static_cast<int>(sn.layerName.size()),
                sn.layerName.empty() ? "<none>" : sn.layerName.data(),
                sn.activeSlot().frame->ox, sn.activeSlot().frame->oy,
                sn.interpolatedCache.ox, sn.interpolatedCache.oy,
                sn.clipOriginX, sn.clipOriginY, sn.accumulated.posX,
                sn.accumulated.posY, sn.accumulated.posZ,
                sn.accumulated.m11, sn.accumulated.m12, sn.accumulated.m21,
                sn.accumulated.m22, sn.shapeAABB[0], sn.shapeAABB[1],
                sn.shapeAABB[2], sn.shapeAABB[3], sn.parentClipIndex);
        }
    } // namespace

    void Player::updateLayersPhase3_CameraConstraint() {
        auto &nodes = _runtime->nodes;
        // Evaluate camera constraint nodes (nodeType 9) when not in E-mote mode.
        if(_runtime->isEmoteMode || nodes.size() < 2) {
            return;
        }
        CameraAxisConstraint axes[3];
        for(size_t ci = 1; ci < nodes.size(); ++ci) {
            auto &cn = nodes[ci];
            if(cn.nodeType != 9 || !cn.activeSlot().frame->visible ||
               !cn.accumulated.active)
                continue;
            const auto &target = nodes[0];
            const int ctype = correctedCameraConstraintType(cn);
            applyCameraConstraint(axes, ctype, target, cn);
        }
        // Resolve final offset per axis (0x6BC398..0x6BC410)
        const double offsetX = resolveCameraAxisOffset(axes[0]);
        const double offsetY = resolveCameraAxisOffset(axes[1]);
        const double offsetZ = resolveCameraAxisOffset(axes[2]);

        // Apply offset to all nodes (0x6BC450..0x6BC4BC)
        if(offsetX != 0 || offsetY != 0 || offsetZ != 0) {
            for(size_t ci = 1; ci < nodes.size(); ++ci) {
                nodes[ci].accumulated.posX += offsetX;
                nodes[ci].accumulated.posY += offsetY;
                nodes[ci].accumulated.posZ += offsetZ;
            }
        }
    }

    void Player::updateLayersPhase3_VertexComputation() {
        auto &nodes = _runtime->nodes;
        std::vector<MeshGridJob> gridJobs;
        MeshChainList gridChains;
        size_t gridWork = 0;
        const VertexComputationContext ctx{ nodes, _externalMeshParents,
                                            _runtime->activeMotion, _zFactor,
                                            _emoteMeshDivisionRatio,
                                            _clampedEvalTime,
                                            _processedMeshVerticesNum, gridJobs,
                                            gridChains, gridWork };
        // Compute per-node vertices, mesh control points, and dense mesh grids.
        for(size_t vi = 1; vi < nodes.size(); ++vi) {
            auto &vn = nodes[vi];
            const int parentIdx = vn.parentIndex >= 0 ? vn.parentIndex : 0;
            auto &parentNode = nodes[parentIdx];

            if(vn.hasSource) {
                refreshSourceGeometry(vn, _runtime->activeMotion,
                                      vn.activeSlot().frame->source);
            }
            vn.priorDraw = vn.forceVisible ? vn.forcedPriorDraw : 0;
            updateMeshChainState(vn, parentNode, parentIdx, nodes.size());

            // Check visible (0x6BC700..0x6BC74C)
            if(!vn.accumulated.visible) {
                continue;
            }

            // Propagate clip origin
            vn.clipOriginX = vn.interpolatedCache.ox;
            vn.clipOriginY = vn.interpolatedCache.oy;
            applyInheritedMeshChainToVertexPos(nodes, vn);

            // Compute vertices when the active clip slot is not done.
            if(vn.activeSlot().frame->visible) {
                // Non-emote mask: 0x1C41; E-mote mask: 0x1C49.
                const int vbm = _runtime->isEmoteMode ? 7241 : 7233;
                const bool vertexEligible =
                    vn.forceVisible || ((vbm & (1 << vn.nodeType)) != 0);
                if(vertexEligible && vn.hasSource) {
                    computeSourceNodeVertices(vn, vi, ctx);
                }
            }
        }
        runMeshGridJobs(gridJobs, gridChains, gridWork);

        // Compute per-node position deltas (zeroed while any timeline is playing).
        {
            bool anyPlaying = std::any_of(
                _runtime->timelines.begin(), _runtime->timelines.end(),
                [](const auto &e) { return e.second.playing; });
            for(size_t di = 1; di < nodes.size(); ++di) {
                auto &dn = nodes[di];
                if(anyPlaying) {
                    dn.deltaPosX = 0;
                    dn.deltaPosY = 0;
                    dn.deltaPosZ = 0;
                } else {
                    dn.deltaPosX = dn.accumulated.posX - dn.prevPosX;
                    dn.deltaPosY = dn.accumulated.posY - dn.prevPosY;
                    dn.deltaPosZ = dn.accumulated.posZ - dn.prevPosZ;
                }
            }
        }
    }

    void Player::updateLayersPhase3_Visibility() {
        auto &nodes = _runtime->nodes;
        // Compute per-node draw visibility flags and nearest visible ancestor.
        if(!nodes.empty()) {
            nodes[0].drawFlag =
                nodes[0].accumulated.visible && nodes[0].hasSource;
        }
        // Visibility bitmask: which nodeTypes can render
        // Non-emote: 6145 = 0x1801 → nodeTypes 0, 11, 12
        // Emote:     6153 = 0x1809 → nodeTypes 0, 3, 11, 12
        // e-mote3 PSB type=0 仍走 motion 位掩码；有 variableLabels 时按 emote
        // 处理。
        const bool emoteLikeMotion = detail::isEmoteLikeMotion(*_runtime);
        const int visBitmask = emoteLikeMotion ? 6153 : 6145;
        const bool hasVariableLabels = _runtime->activeMotion &&
            !_runtime->activeMotion->compiled->listedLabels().empty();
        for(size_t i = 1; i < nodes.size(); ++i) {
            auto &node = nodes[i];
            resolveVisibleAncestor(nodes, node);
            node.drawFlag =
                resolveDrawFlag(node, hasVariableLabels, visBitmask);
        }
    }

    void Player::updateLayersPhase3_CameraNode() {
        auto &nodes = _runtime->nodes;
        // Find the first active camera node (nodeType 5) and compute cameraOffset.
        _hasCamera = false;
        for(size_t i = 1; i < nodes.size(); ++i) {
            const auto &camNode = nodes[i];
            if(camNode.nodeType != 5 || !camNode.accumulated.active)
                continue;
            _hasCamera = true;

            // Compute delta from root node position
            const auto &rootAcc = nodes[0].accumulated;
            const double dx = -(camNode.accumulated.posX - rootAcc.posX);
            const double dy = -(camNode.accumulated.posY * _zFactor +
                                camNode.accumulated.posZ -
                                (rootAcc.posY * _zFactor + rootAcc.posZ));

            // Transform by drawAffineMatrix.
            const auto &dam = _runtime->drawAffineMatrix;
            _cameraOffsetX = static_cast<float>(
                static_cast<int>(dam[0] * dx + dam[2] * dy + 0.5));
            _cameraOffsetY = static_cast<float>(
                static_cast<int>(dam[1] * dx + dam[3] * dy + 0.5));

            // Compute camera-to-target angle when stereovision is active.
            if(_stereovisionActive) {
                // Store camera/target positions (a1+72..112)
                _cameraPosX = camNode.accumulated.posX;
                _cameraPosY = camNode.accumulated.posY;
                _cameraPosZ = camNode.accumulated.posZ;
                // Resolve the target position from the clip-slot action path, defaulting
                // to the previous position.
                double angleRad =
                    std::atan2(camNode.accumulated.posZ - _cameraTargetZ,
                               camNode.accumulated.posX - _cameraTargetX);
                double angleDeg = angleRad * -57.2957795 + 90.0;
                while(angleDeg < 0.0)
                    angleDeg += 360.0;
                while(angleDeg >= 360.0)
                    angleDeg -= 360.0;
                _cameraAngle = angleDeg; // a1+472
                _cameraTargetX = _cameraPosX;
                _cameraTargetY = _cameraPosY;
                _cameraTargetZ = _cameraPosZ;
            }
            break; // only first camera node
        }
    }

    void Player::updateLayersPhase3_ShapeAABB() {
        auto &nodes = _runtime->nodes;
        // Compute shape AABB for active clip nodes (nodeType 7) and clamp to parent clip.
        for(size_t si = 1; si < nodes.size(); ++si) {
            auto &sn = nodes[si];
            inheritParentClipIndex(sn, nodes);
            if(sn.nodeType != 7 || !sn.accumulated.active)
                continue;
            computeShapeAABB(sn, nodes, _zFactor, static_cast<int>(si));
            traceShapeAABB(sn, _runtime->activeMotion->path, _clampedEvalTime);
        }
    }

    void Player::updateLayersPhase3_ShapeGeometry() {
        auto &nodes = _runtime->nodes;
        // Compute shape hit-test geometry for active shape nodes (nodeType 1).
        for(size_t si = 1; si < nodes.size(); ++si) {
            auto &sn = nodes[si];
            if(sn.nodeType != 1 || !sn.activeSlot().frame->visible)
                continue;
            sn.shapeGeomType = sn.shapeType;
            switch(sn.shapeType) {
                case 0: // Point.
                    sn.shapeVertices[0] = sn.vertexPosX;
                    sn.shapeVertices[1] = sn.vertexPosY;
                    break;
                case 1: { // Circle.
                    sn.shapeVertices[0] = sn.vertexPosX;
                    sn.shapeVertices[1] = sn.vertexPosY;
                    sn.shapeVertices[2] = sn.accumulated.scaleX * 16.0 * 0.5;
                    break;
                }
                case 2: { // Axis-aligned rectangle.
                    const double hw = sn.accumulated.scaleX * 16.0 * 0.5;
                    const double hh = sn.accumulated.scaleY * 16.0 * 0.5;
                    sn.shapeVertices[3] = sn.vertexPosX - hw;
                    sn.shapeVertices[4] = sn.vertexPosY - hh;
                    sn.shapeVertices[5] = sn.vertexPosX + hw;
                    sn.shapeVertices[6] = sn.vertexPosY + hh;
                    break;
                }
                case 3: { // Oriented quad.
                    const double m11 = sn.accumulated.m11,
                                 m12 = sn.accumulated.m12;
                    const double m21 = sn.accumulated.m21,
                                 m22 = sn.accumulated.m22;
                    const double ox = sn.clipOriginX, oy = sn.clipOriginY;
                    const double oox = ox * m11 + oy * m12;
                    const double ooy = ox * m21 + oy * m22;
                    const double px = sn.vertexPosX, py = sn.vertexPosY;
                    const double ax = m11 * -8.0, bx = m12 * -8.0;
                    const double cx = m11 * 8.0, dx = m12 * 8.0;
                    const double ay = m21 * -8.0, by = m22 * -8.0;
                    const double cy = m21 * 8.0, dy = m22 * 8.0;
                    sn.shapeVertices[7] = px + ax + bx - oox;
                    sn.shapeVertices[8] = py + ay + by - ooy;
                    sn.shapeVertices[9] = px + cx + bx - oox;
                    sn.shapeVertices[10] = py + cy + by - ooy;
                    sn.shapeVertices[11] = px + cx + dx - oox;
                    sn.shapeVertices[12] = py + cy + dy - ooy;
                    sn.shapeVertices[13] = px + ax + dx - oox;
                    sn.shapeVertices[14] = py + ay + dy - ooy;
                    break;
                }
                default:
                    break;
            }
        }
    }


} // namespace motion
