// Player draw raw callback dispatch and draw target routing.
#include "../player/PlayerInternal.h"
#include "../emote/MotionTraceWeb.h"
#include "ncbind.hpp"

using namespace motion::internal;

namespace motion {

namespace {

    bool runtimeHasActiveMotion(const detail::PlayerRuntime *runtime) {
        return runtime && runtime->activeMotion;
    }

    std::string motionPathOrEmpty(const detail::PlayerRuntime *runtime) {
        return runtimeHasActiveMotion(runtime)
            ? runtime->activeMotion->path
            : std::string{};
    }

    enum class SixParamMatrixRead { kNotApplicable, kOk, kInvalidParam };

    SixParamMatrixRead readSixParamMatrix(tjs_int numparams,
                                          tTJSVariant **param,
                                          std::array<double, 6> &matrix) {
        if(numparams < 6) {
            return SixParamMatrixRead::kNotApplicable;
        }
        for(size_t index = 0; index < matrix.size(); ++index) {
            if(!param[index] || param[index]->Type() == tvtVoid) {
                return SixParamMatrixRead::kInvalidParam;
            }
            matrix[index] = param[index]->AsReal();
        }
        return SixParamMatrixRead::kOk;
    }

    bool readMatrixObject(tjs_int numparams, tTJSVariant **param,
                          std::array<double, 6> &matrix) {
        if(numparams != 1 || !param[0] || param[0]->Type() != tvtObject ||
           param[0]->AsObjectNoAddRef() == nullptr) {
            return false;
        }
        const auto object = *param[0];
        static const tjs_char *const kPropertyNames[] = {
            TJS_W("m11"), TJS_W("m21"), TJS_W("m12"),
            TJS_W("m22"), TJS_W("m14"), TJS_W("m24"),
        };
        tTJSVariant value;
        for(size_t index = 0; index < matrix.size(); ++index) {
            if(getObjectProperty(object, kPropertyNames[index], value) &&
               value.Type() != tvtVoid) {
                matrix[index] = value.AsReal();
            }
        }
        return true;
    }

    bool isIdentityDrawAffineMatrix(const std::array<double, 6> &matrix) {
        return matrix[0] == 1.0 && matrix[1] == 0.0 && matrix[2] == 0.0 &&
               matrix[3] == 1.0 && matrix[4] == 0.0 && matrix[5] == 0.0;
    }

    const char *drawAffineRouteSource(tjs_int numparams) {
        if(numparams >= 6) {
            return "six-params";
        }
        return numparams == 1 ? "matrix-object" : "invalid";
    }

    iTJSDispatch2 *drawTargetObject(tTJSVariant *arg) {
        return (arg && arg->Type() == tvtObject) ? arg->AsObjectNoAddRef()
                                                 : nullptr;
    }

    const char *drawRouteName(bool ok, const char *successRoute,
                              const char *failureRoute) {
        return ok ? successRoute : failureRoute;
    }

    void traceDrawMatrix(const std::string &motionPath,
                         const detail::PlayerRuntime *runtime,
                         double clampedEvalTime, double cameraOffsetX,
                         double cameraOffsetY, const char *route) {
        if(!runtime) {
            return;
        }
        detail::logoChainTraceLogf(
            motionPath, "drawCompat.matrix", "drawCompat", clampedEvalTime,
            "route={} "
            "drawAffine=[{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}] "
            "cameraOffset=({:.3f},{:.3f})",
            route ? route : "", runtime->drawAffineMatrix[0],
            runtime->drawAffineMatrix[1], runtime->drawAffineMatrix[2],
            runtime->drawAffineMatrix[3], runtime->drawAffineMatrix[4],
            runtime->drawAffineMatrix[5], cameraOffsetX, cameraOffsetY);
    }

} // namespace

    tjs_error Player::setDrawAffineTranslateMatrixCompat(
        tTJSVariant *result, tjs_int numparams, tTJSVariant **param,
        Player *nativeInstance) {
        if(result) {
            result->Clear();
        }
        if(!nativeInstance) {
            return TJS_E_INVALIDOBJECT;
        }

        std::array<double, 6> matrix{ 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        const auto sixRead = readSixParamMatrix(numparams, param, matrix);
        if(sixRead == SixParamMatrixRead::kInvalidParam) {
            return TJS_E_INVALIDPARAM;
        }
        if(sixRead != SixParamMatrixRead::kOk &&
           !readMatrixObject(numparams, param, matrix)) {
            return TJS_E_BADPARAMCOUNT;
        }

        nativeInstance->_runtime->drawAffineMatrix = matrix;
        nativeInstance->_runtime->hasLastPreparedDrawBounds = false;
        const auto motionPath = motionPathOrEmpty(nativeInstance->_runtime.get());
        const bool isIdentity = isIdentityDrawAffineMatrix(matrix);
        detail::logoChainTraceLogf(
            motionPath, "setDrawAffine", "setDrawAffineTranslateMatrix",
            nativeInstance->_clampedEvalTime,
            "numparams={} matrix=[{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}] "
            "nonIdentityFlag={} routeSource={}",
            numparams, matrix[0], matrix[1], matrix[2], matrix[3], matrix[4],
            matrix[5], isIdentity ? 0 : 1, drawAffineRouteSource(numparams));
        return TJS_S_OK;
    }

    tjs_error Player::captureCanvasCompat(tTJSVariant *result,
                                          tjs_int numparams,
                                          tTJSVariant **param,
                                          Player *nativeInstance) {
        if(result) {
            result->Clear();
        }
        if(!nativeInstance) {
            return TJS_E_INVALIDOBJECT;
        }

        if(numparams > 0 && param[0] && param[0]->Type() == tvtObject &&
           param[0]->AsObjectNoAddRef() != nullptr) {
            if(nativeInstance->renderToLayer(param[0]->AsObjectNoAddRef())) {
                if(result) {
                    *result = *param[0];
                }
                return TJS_S_OK;
            }
        }

        if(result) {
            *result = nativeInstance->captureCanvas();
        }
        return TJS_S_OK;
    }

    void Player::draw(tTJSVariant target) {
        // Forward the value copy from the NCB wrapper to drawCompat.
        drawCompat(&target);
    }

    void Player::drawCompat(tTJSVariant *arg) {
        const auto motionPath = motionPathOrEmpty(_runtime.get());
        iTJSDispatch2 *paramObj = drawTargetObject(arg);
#if defined(KRKR2_WASMTIME_HEADLESS)
        detail::MotionTraceRenderDrawScope renderTrace(this, arg, paramObj);
#endif

        if(!paramObj) {
#if defined(KRKR2_WASMTIME_HEADLESS)
            renderTrace.setRoute("no_target");
#endif
            detail::logoChainTraceLogf(motionPath, "drawCompat.dispatch",
                                       "drawCompat", _clampedEvalTime,
                                       "route=no-param");
            return;
        }

        // Route D3DAdaptor targets directly and enable D3D mode for later draws.
        if(auto *d3dAdaptor =
               ncbInstanceAdaptor<D3DAdaptor>::GetNativeInstance(paramObj,
                                                                 false)) {
#if defined(KRKR2_WASMTIME_HEADLESS)
            renderTrace.recordTargetCheckD3D(true);
            renderTrace.setRoute("d3d_adaptor");
#endif
            detail::logoChainTraceCheck(
                motionPath, "drawCompat.dispatch", "drawCompat",
                _clampedEvalTime, "D3DAdaptor -> renderToD3DAdaptor",
                "D3DAdaptor -> renderToD3DAdaptor", true,
                "drawCompat D3D routing mismatch");
            traceDrawMatrix(motionPath, _runtime.get(), _clampedEvalTime,
                            _cameraOffsetX, _cameraOffsetY, "d3d");
            _d3dDrawMode = true;
            renderToD3DAdaptor(d3dAdaptor);
            return;
        }
#if defined(KRKR2_WASMTIME_HEADLESS)
        renderTrace.recordTargetCheckD3D(false);
#endif

        // Route SeparateLayerAdaptor targets to the SLA host surface path.
        if(auto *sla =
               ncbInstanceAdaptor<SeparateLayerAdaptor>::GetNativeInstance(
                   paramObj, false)) {
#if defined(KRKR2_WASMTIME_HEADLESS)
            renderTrace.recordTargetCheckSLA(true);
            renderTrace.setRoute("separate_layer_adaptor");
#endif
            detail::logoChainTraceCheck(
                motionPath, "drawCompat.dispatch", "drawCompat",
                _clampedEvalTime,
                "SeparateLayerAdaptor -> renderToSeparateLayerAdaptor",
                "SeparateLayerAdaptor -> renderToSeparateLayerAdaptor", true,
                "drawCompat SLA routing mismatch");
            traceDrawMatrix(motionPath, _runtime.get(), _clampedEvalTime,
                            _cameraOffsetX, _cameraOffsetY, "sla");
            renderToSeparateLayerAdaptor(paramObj);
            return;
        }
#if defined(KRKR2_WASMTIME_HEADLESS)
        renderTrace.recordTargetCheckSLA(false);
#endif

        // Route ordinary Layer targets through shared D3D mode or direct Layer rendering.
        ensureMotionLoaded();
        if(!runtimeHasActiveMotion(_runtime.get())) {
#if defined(KRKR2_WASMTIME_HEADLESS)
            renderTrace.setRoute("no_motion");
#endif
            detail::logoChainTraceLogf(motionPath, "drawCompat.dispatch",
                                       "drawCompat", _clampedEvalTime,
                                       "route=no-motion");
            return;
        }

        if(_d3dDrawMode) {
            const bool ok = renderViaSharedD3DAdaptor(paramObj);
#if defined(KRKR2_WASMTIME_HEADLESS)
            renderTrace.setRoute(drawRouteName(ok, "shared_d3d", "failed"));
#endif
            detail::logoChainTraceCheck(
                motionPath, "drawCompat.dispatch", "drawCompat",
                _clampedEvalTime, "shared D3D render path",
                drawRouteName(ok, "shared_d3d", "shared_d3d_failed"), ok,
                "drawCompat shared D3D path failed");
            traceDrawMatrix(motionPath, _runtime.get(), _clampedEvalTime,
                            _cameraOffsetX, _cameraOffsetY,
                            drawRouteName(ok, "shared_d3d", "shared_d3d_failed"));
            return;
        }

        const bool ok = renderToLayer(paramObj, false);
#if defined(KRKR2_WASMTIME_HEADLESS)
        renderTrace.recordRenderToCanvas(ok);
        renderTrace.setRoute(drawRouteName(ok, "ordinary_layer", "failed"));
#endif
        detail::logoChainTraceCheck(
            motionPath, "drawCompat.dispatch", "drawCompat", _clampedEvalTime,
            "renderToLayer(target, false)",
            drawRouteName(ok, "render_to_layer", "render_to_layer_failed"), ok,
            "drawCompat ordinary Layer render path failed");
        traceDrawMatrix(motionPath, _runtime.get(), _clampedEvalTime, _cameraOffsetX,
                        _cameraOffsetY,
                        drawRouteName(ok, "render_to_layer",
                                      "render_to_layer_failed"));
    }

} // namespace motion
