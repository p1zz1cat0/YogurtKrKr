// Layer and SeparateLayerAdaptor render entry points backed by RenderExecutor.
#include "../player/PlayerInternal.h"
#include "../emote/EmoteCompatInternal.h"
#include "../emote/MotionTraceWeb.h"
#include "RenderGraphBuilder.h"
#include "RenderOps.h"
#include "RenderTarget.h"
#include "ncbind.hpp"

#include <cstdint>
#include <string>

namespace motion {

    namespace {

        render::Viewport makeRenderViewport(int canvasWidth, int canvasHeight,
                                            bool clearEnabled) {
            render::Viewport viewport;
            viewport.canvasWidth = canvasWidth;
            viewport.canvasHeight = canvasHeight;
            viewport.sourceMode = render::isSoftwareRenderActive()
                ? render::SourceMode::Bitmap
                : render::SourceMode::Texture;
            viewport.clearEnabled = clearEnabled;
            viewport.clearColor = 0x00000000u;
            return viewport;
        }

        // Resolve canvas size from the layer, else from the motion size.
        bool resolveLayerCanvasSize(iTJSDispatch2 *layerObject,
                                    const detail::PlayerRuntime &runtime,
                                    int &canvasWidth, int &canvasHeight) {
            if(!render::BitmapOps::queryLayerCanvasSize(layerObject,
                                                        canvasWidth,
                                                        canvasHeight)) {
                canvasWidth = static_cast<int>(
                    runtime.activeMotion->compiled->screenSize().width);
                canvasHeight = static_cast<int>(
                    runtime.activeMotion->compiled->screenSize().height);
            }
            return canvasWidth > 0 && canvasHeight > 0;
        }

        void logRenderToLayer(const std::string &motionPath, double evalTime,
                              int canvasWidth, int canvasHeight,
                              bool skipUpdate, bool needsInternalAssignImages,
                              bool useInternalLayer) {
            detail::logoChainTraceLogf(
                motionPath, "draw.layer", "renderToLayer", evalTime,
                "targetLayerCanvas={}x{} skipUpdate={} "
                "needsInternalAssignImages={} useInternalLayer={}",
                canvasWidth, canvasHeight, skipUpdate ? 1 : 0,
                needsInternalAssignImages ? 1 : 0, useInternalLayer ? 1 : 0);
        }

    } // namespace

    bool Player::renderToLayer(iTJSDispatch2 *layerObject, bool skipUpdate) {
        if(!layerObject) {
            return false;
        }

        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            return false;
        }
        const auto motionPath = _runtime->activeMotion->path;

        tTJSVariant targetVariant(layerObject, layerObject);
        iTJSDispatch2 *resolvedLayerObject =
            render::BitmapOps::resolveLayerDispatch(targetVariant);
        if(!resolvedLayerObject) {
            resolvedLayerObject = layerObject;
        }

        int canvasWidth = 0;
        int canvasHeight = 0;
        if(!resolveLayerCanvasSize(resolvedLayerObject, *_runtime,
                                   canvasWidth, canvasHeight)) {
            return false;
        }

        const bool useInternalLayer = _needsInternalAssignImages && !skipUpdate;
        logRenderToLayer(motionPath, _clampedEvalTime, canvasWidth,
                         canvasHeight, skipUpdate,
                         _needsInternalAssignImages, useInternalLayer);

        const render::Viewport viewport =
            makeRenderViewport(canvasWidth, canvasHeight, _clearEnabled);

        const auto graph = render::RenderGraphBuilder{}.build(*this, viewport);
        if(graph.empty()) {
            return false;
        }

        auto target = render::RenderTarget::makeLayer(
            resolvedLayerObject, targetVariant, &_runtime->internalRenderLayer,
            useInternalLayer, skipUpdate);

#if defined(KRKR2_WASMTIME_HEADLESS)
        detail::MotionTraceRenderExecuteScope renderTrace(
            this, resolvedLayerObject, skipUpdate);
#endif
        const bool ok = _runtime->renderExecutor.render(graph, target);
#if defined(KRKR2_WASMTIME_HEADLESS)
        renderTrace.setResult(ok);
#endif
        if(!ok) {
            return false;
        }

        if(useInternalLayer) {
            _needsInternalAssignImages = false;
        }
        _runtime->lastCanvas =
            tTJSVariant(resolvedLayerObject, resolvedLayerObject);
        detail::logoChainTraceSummary(
            motionPath, "renderToLayer", _clampedEvalTime,
            skipUpdate ? "skipUpdate=1" : "skipUpdate=0");
        return true;
    }

    bool Player::renderToSeparateLayerAdaptor(iTJSDispatch2 *slaObject) {
        if(!slaObject || !_runtime) {
            return false;
        }

        auto *sla =
            ncbInstanceAdaptor<SeparateLayerAdaptor>::GetNativeInstance(
                slaObject, false);
        if(!sla) {
            return false;
        }

        ensureMotionLoaded();
        if(!_runtime->activeMotion) {
            return false;
        }
        const auto motionPath = _runtime->activeMotion->path;

        iTJSDispatch2 *ownerLayer =
            render::BitmapOps::resolveLayerDispatch(sla->getOwnerVariant());
        iTJSDispatch2 *targetLayerObject =
            render::BitmapOps::resolveLayerDispatch(sla->getTargetLayer());
        if(!targetLayerObject) {
            detail::logoChainTraceSummary(
                motionPath, "renderToSeparateLayerAdaptor", _clampedEvalTime,
                "fail=no-target-layer");
            return false;
        }

        int canvasWidth = 0;
        int canvasHeight = 0;
        if(!render::BitmapOps::queryLayerCanvasSize(targetLayerObject,
                                                    canvasWidth,
                                                    canvasHeight)) {
            detail::logoChainTraceSummary(
                motionPath, "renderToSeparateLayerAdaptor", _clampedEvalTime,
                "fail=no-canvas-size");
            return false;
        }

        detail::logoChainTraceLogf(
            motionPath, "draw.sla", "renderToSeparateLayerAdaptor",
            _clampedEvalTime, "ownerLayer={} targetCanvas={}x{} absolute={}",
            static_cast<const void *>(ownerLayer), canvasWidth, canvasHeight,
            sla->getAbsolute());

        const render::Viewport viewport =
            makeRenderViewport(canvasWidth, canvasHeight, _clearEnabled);

        const auto graph = render::RenderGraphBuilder{}.build(*this, viewport);
        if(graph.empty()) {
            return false;
        }

        auto target = render::RenderTarget::makeSla(sla);
#if defined(KRKR2_WASMTIME_HEADLESS)
        detail::MotionTraceRenderExecuteScope renderTrace(
            this, targetLayerObject, false);
#endif
        const bool ok = _runtime->renderExecutor.render(graph, target);
#if defined(KRKR2_WASMTIME_HEADLESS)
        renderTrace.setResult(ok);
#endif
        if(!ok) {
            detail::logoChainTraceSummary(
                motionPath, "renderToSeparateLayerAdaptor", _clampedEvalTime,
                "fail=renderExecutor");
            return false;
        }

        iTJSDispatch2 *lastCanvasObject = ownerLayer
            ? ownerLayer
            : (target.resolvedDrawLayerObject ? target.resolvedDrawLayerObject
                                              : targetLayerObject);
        _runtime->lastCanvas = tTJSVariant(lastCanvasObject, lastCanvasObject);
        detail::logoChainTraceSummary(
            motionPath, "renderToSeparateLayerAdaptor", _clampedEvalTime, "ok");
        return true;
    }

} // namespace motion
