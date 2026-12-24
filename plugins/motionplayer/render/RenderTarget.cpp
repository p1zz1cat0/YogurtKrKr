#include "RenderTarget.h"

#include "LayerBitmapIntf.h"
#include "LayerIntf.h"
#include "PrivateMotionGLL.h"
#include "RenderManager.h"
#include "RenderOps.h"
#include "../emote/D3DAdaptor.h"
#include "../emote/EmoteCompatInternal.h"
#include "../emote/SeparateLayerAdaptor.h"

#include <cstdlib>
#include <spdlog/spdlog.h>

namespace motion::render {
    // sbec:section BEGIN Resolve Target and Canvas
    namespace {
        bool isStraightD3DTargetForced() {
            static const bool forced = [] {
                const char *value =
                    std::getenv("KRKR_EMOTE_D3D_STRAIGHT_TARGET");
                return value && value[0] != '\0' && value[0] != '0';
            }();
            return forced;
        }

        bool resolveCanvasSize(const RenderGraph &graph,
                               iTJSDispatch2 *layerObject, int &width,
                               int &height) {
            width = graph.frame.canvasWidth;
            height = graph.frame.canvasHeight;
            if(width > 0 && height > 0) {
                return true;
            }
            return BitmapOps::queryLayerCanvasSize(layerObject, width, height);
        }

        void prepareD3DClearState(D3DAdaptor *adaptor, bool &clearDeferred) {
            clearDeferred = adaptor->getClearEnabled() &&
                adaptor->getPremultipliedOutputAllowed();
            if(adaptor->getClearEnabled() && !clearDeferred) {
                adaptor->clearTargetTexture();
            }
        }

        bool resolveD3DPrimaryLayer(D3DAdaptor *adaptor,
                                    iTJSDispatch2 *&windowObject,
                                    iTJSDispatch2 *&primaryLayerObject) {
            windowObject = adaptor->getWindowObject();
            if(!windowObject) {
                windowObject = BitmapOps::resolveMainWindowOwner();
            }
            primaryLayerObject = BitmapOps::resolvePrimaryLayer(windowObject);
            return windowObject && primaryLayerObject;
        }

        bool computeD3DPremultipliedActive(const RenderGraph &graph,
                                           D3DAdaptor *adaptor) {
            // Select a premultiplied ltAddAlpha surface on GPU when the
            // adaptor allows premultiplied output, clears to transparent
            // black, and the frame has no Photoshop blend commands.
            auto *mgr = TVPGetRenderManager();
            return !isStraightD3DTargetForced() && mgr && !mgr->IsSoftware() &&
                adaptor->getPremultipliedOutputAllowed() &&
                adaptor->targetClearedToTransparent() &&
                !graph.hasPhotoshopBlend();
        }

        bool ensureD3DRenderLayer(tTJSVariant *internalRenderLayerSlot,
                                  iTJSDispatch2 *windowObject,
                                  iTJSDispatch2 *primaryLayerObject,
                                  bool premultipliedActive,
                                  D3DAdaptor *adaptor,
                                  iTJSDispatch2 *&renderLayerObject,
                                  tTJSNI_BaseLayer *&renderLayer) {
            renderLayerObject = BitmapOps::ensureReusableLayer(
                *internalRenderLayerSlot, windowObject, primaryLayerObject,
                static_cast<tTVPLayerType>(premultipliedActive ? ltAddAlpha
                                                               : ltAlpha),
                false);
            renderLayer = BitmapOps::resolveNativeLayer(renderLayerObject);
            if(!renderLayerObject || !renderLayer) {
                return false;
            }

            // Size the reusable surface before executor clear. A default
            // 32x32 Layer causes D3DAdaptor::copyTextureFrom to reject it.
            if(!BitmapOps::sizeLayerForRender(renderLayer, adaptor->getWidth(),
                                              adaptor->getHeight())) {
                return false;
            }
            return true;
        }

        bool assignInternalLayerToPublic(RenderTarget &self) {
            try {
                tTJSVariant targetVar = self.targetLayerVariant;
                if(targetVar.Type() != tvtObject &&
                   self.resolvedPublicLayerObject) {
                    targetVar = tTJSVariant(self.resolvedPublicLayerObject,
                                            self.resolvedPublicLayerObject);
                }
                tTJSVariant *args[] = { &targetVar };
                return TJS_SUCCEEDED(self.resolvedDrawLayerObject->FuncCall(
                    0, TJS_W("assignImages"), nullptr, nullptr, 1, args,
                    self.resolvedDrawLayerObject));
            } catch(...) {
                return false;
            }
        }

        bool finishPublicLayerTarget(RenderTarget &self) {
            if(self.skipUpdate) {
                return true;
            }
            if(self.useInternalRenderLayer && self.resolvedDrawLayerObject &&
               self.resolvedDrawLayerObject != self.resolvedPublicLayerObject) {
                return assignInternalLayerToPublic(self);
            }
            if(auto *publicLayer = BitmapOps::resolveNativeLayer(
                   self.resolvedPublicLayerObject)) {
                publicLayer->Update(false);
            }
            return true;
        }

        bool finishSlaLayerTarget(RenderTarget &self) {
            if(!self.resolvedDrawLayer) {
                return false;
            }
            self.resolvedDrawLayer->Update(false);
            return true;
        }

        bool finishD3dLayerTarget(RenderTarget &self) {
            if(!self.d3dAdaptor || !self.resolvedDrawLayer) {
                return false;
            }
            auto *image = self.resolvedDrawLayer->GetMainImage();
            auto *sourceTexture = image ? image->GetTexture() : nullptr;
            if(self.premultipliedActive && sourceTexture) {
                // Hand the premultiplied texture directly to DrawDeviceD3D
                // without clearing or copying into the adaptor texture.
                self.d3dAdaptor->setPremultipliedOutput(sourceTexture);
                return true;
            }
            if(self.d3dClearDeferred) {
                self.d3dAdaptor->clearTargetTexture();
                self.d3dClearDeferred = false;
            }
            return self.d3dAdaptor->copyTextureFrom(sourceTexture);
        }
    } // namespace

    RenderTarget RenderTarget::makeLayer(iTJSDispatch2 *layerObject,
                                         const tTJSVariant &layerVariant,
                                         tTJSVariant *internalLayerSlot,
                                         bool useInternalLayer,
                                         bool skipLayerUpdate) {
        RenderTarget target;
        target.kind = RenderTargetKind::Layer;
        target.targetLayerObject = layerObject;
        target.targetLayerVariant = layerVariant;
        target.internalRenderLayerSlot = internalLayerSlot;
        target.useInternalRenderLayer = useInternalLayer;
        target.skipUpdate = skipLayerUpdate;
        return target;
    }

    RenderTarget RenderTarget::makeSla(SeparateLayerAdaptor *adaptor) {
        RenderTarget target;
        target.kind = RenderTargetKind::Sla;
        target.slaAdaptor = adaptor;
        return target;
    }

    RenderTarget RenderTarget::makeD3D(D3DAdaptor *adaptor,
                                       tTJSVariant *internalLayerSlot) {
        RenderTarget target;
        target.kind = RenderTargetKind::D3D;
        target.d3dAdaptor = adaptor;
        target.internalRenderLayerSlot = internalLayerSlot;
        return target;
    }

    iTJSDispatch2 *RenderTarget::scratchOwner() const {
        if(kind == RenderTargetKind::D3D && d3dAdaptor) {
            if(auto *windowObject = d3dAdaptor->getWindowObject()) {
                return windowObject;
            }
        }
        return BitmapOps::resolveMainWindowOwner();
    }

    bool RenderTarget::shouldSkipRender() const {
        if(kind == RenderTargetKind::D3D && d3dAdaptor &&
           !d3dAdaptor->getCanvasCaptureEnabled()) {
            if(auto logger = spdlog::get("plugin")) {
                logger->warn("D3DTarget: canvasCaptureEnabled=false, skipping "
                             "D3D draw");
            }
            return true;
        }
        return false;
    }

    bool RenderTarget::prefersContinuousMask(const RenderGraph &graph) const {
        if(kind != RenderTargetKind::D3D) {
            return true;
        }
        return graph.frame.continuousMask ||
            detail::shouldUseContinuousEmoteMask(graph.frame.emoteLike,
                                                 graph.frame.maskMode);
    }

    bool RenderTarget::supportsGpuFallback() const {
        return kind == RenderTargetKind::D3D && d3dAdaptor != nullptr;
    }
    // sbec:section END Resolve Target and Canvas

    // sbec:section BEGIN Prepare Layer Surfaces
    bool RenderTarget::prepareLayerTarget(const RenderGraph &graph,
                                          iTJSDispatch2 *&outLayerObject,
                                          tTJSNI_BaseLayer *&outLayer) {
        outLayerObject = nullptr;
        outLayer = nullptr;
        resolvedDrawLayerObject = nullptr;
        resolvedDrawLayer = nullptr;
        resolvedPublicLayerObject = nullptr;
        premultipliedActive = false;
        d3dClearDeferred = false;

        bool ready = false;
        switch(kind) {
            case RenderTargetKind::Layer:
                ready = preparePublicLayer(graph);
                break;
            case RenderTargetKind::Sla:
                ready = prepareSlaLayer(graph);
                break;
            case RenderTargetKind::D3D:
                ready = prepareD3DLayer(graph);
                break;
        }
        if(ready) {
            outLayerObject = resolvedDrawLayerObject;
            outLayer = resolvedDrawLayer;
        }
        return ready;
    }

    bool RenderTarget::preparePublicLayer(const RenderGraph &graph) {
        iTJSDispatch2 *publicLayerObject = targetLayerObject;
        if(!publicLayerObject) {
            publicLayerObject =
                BitmapOps::resolveLayerDispatch(targetLayerVariant);
        }
        if(!publicLayerObject && targetLayerVariant.Type() == tvtObject) {
            publicLayerObject = targetLayerVariant.AsObjectNoAddRef();
        }
        if(!publicLayerObject) {
            return false;
        }

        int canvasWidth = 0;
        int canvasHeight = 0;
        if(!resolveCanvasSize(graph, publicLayerObject, canvasWidth,
                              canvasHeight)) {
            return false;
        }

        iTJSDispatch2 *drawLayerObject = publicLayerObject;
        if(useInternalRenderLayer && internalRenderLayerSlot) {
            drawLayerObject = BitmapOps::ensureReusableLayer(
                *internalRenderLayerSlot, scratchOwner(), publicLayerObject,
                static_cast<tTVPLayerType>(ltAlpha), false);
        }
        if(!drawLayerObject) {
            return false;
        }

        tTJSNI_BaseLayer *drawLayer =
            BitmapOps::resolveNativeLayer(drawLayerObject);
        if(!drawLayer) {
            return false;
        }

        // Size reusable or target surfaces before the executor clears
        // them; new Layers start at 32x32.
        if(drawLayerObject == publicLayerObject) {
            if(drawLayer->GetWidth() != canvasWidth ||
               drawLayer->GetHeight() != canvasHeight) {
                drawLayer->SetSize(canvasWidth, canvasHeight);
            }
        } else if(!BitmapOps::sizeLayerForRender(drawLayer, canvasWidth,
                                                 canvasHeight)) {
            return false;
        }

        resolvedPublicLayerObject = publicLayerObject;
        resolvedDrawLayerObject = drawLayerObject;
        resolvedDrawLayer = drawLayer;
        return true;
    }

    bool RenderTarget::prepareSlaLayer(const RenderGraph &graph) {
        if(!slaAdaptor) {
            return false;
        }
        const auto ownerVariant = slaAdaptor->getOwnerVariant();
        const auto publicTargetVariant = slaAdaptor->getTargetLayer();
        iTJSDispatch2 *publicLayerObject =
            BitmapOps::resolveLayerDispatch(publicTargetVariant);
        if(!publicLayerObject) {
            return false;
        }

        int canvasWidth = 0;
        int canvasHeight = 0;
        if(!resolveCanvasSize(graph, publicLayerObject, canvasWidth,
                              canvasHeight)) {
            return false;
        }

        iTJSDispatch2 *privateLayerObject = ensurePrivateMotionGLL(
            *slaAdaptor, ownerVariant, publicTargetVariant, publicLayerObject,
            canvasWidth, canvasHeight);
        auto *privateLayer = resolvePrivateMotionGLLNative(privateLayerObject);
        if(!privateLayerObject || !privateLayer) {
            return false;
        }

        // Size the private SLA host layer before executor clear.
        if(!BitmapOps::sizeLayerForRender(privateLayer, canvasWidth,
                                          canvasHeight)) {
            return false;
        }

        resolvedPublicLayerObject = publicLayerObject;
        resolvedDrawLayerObject = privateLayerObject;
        resolvedDrawLayer = privateLayer;
        return true;
    }

    bool RenderTarget::prepareD3DLayer(const RenderGraph &graph) {
        if(!d3dAdaptor || !internalRenderLayerSlot ||
           d3dAdaptor->getWidth() <= 0 || d3dAdaptor->getHeight() <= 0) {
            return false;
        }
        if(!d3dAdaptor->ensureTargetTexture()) {
            return false;
        }
        d3dAdaptor->setPremultipliedOutput(nullptr);
        prepareD3DClearState(d3dAdaptor, d3dClearDeferred);

        iTJSDispatch2 *windowObject = nullptr;
        iTJSDispatch2 *primaryLayerObject = nullptr;
        if(!resolveD3DPrimaryLayer(d3dAdaptor, windowObject,
                                   primaryLayerObject)) {
            return false;
        }

        premultipliedActive =
            computeD3DPremultipliedActive(graph, d3dAdaptor);

        iTJSDispatch2 *renderLayerObject = nullptr;
        tTJSNI_BaseLayer *renderLayer = nullptr;
        if(!ensureD3DRenderLayer(internalRenderLayerSlot, windowObject,
                                 primaryLayerObject, premultipliedActive,
                                 d3dAdaptor, renderLayerObject, renderLayer)) {
            return false;
        }

        resolvedDrawLayerObject = renderLayerObject;
        resolvedDrawLayer = renderLayer;
        return true;
    }
    // sbec:section END Prepare Layer Surfaces

    // sbec:section BEGIN Publish Layer Output
    bool RenderTarget::finishLayerTarget(const RenderGraph &graph,
                                         bool succeeded) {
        (void)graph;
        if(!succeeded) {
            return false;
        }

        switch(kind) {
            case RenderTargetKind::Layer:
                return finishPublicLayerTarget(*this);
            case RenderTargetKind::Sla:
                return finishSlaLayerTarget(*this);
            case RenderTargetKind::D3D:
                return finishD3dLayerTarget(*this);
        }
        return false;
    }
    // sbec:section END Publish Layer Output

    // sbec:section BEGIN Prepare and Finish GPU Textures
    bool RenderTarget::prepareGpuTextureTarget(const RenderGraph &graph,
                                               iTVPTexture2D *&outTexture,
                                               std::int32_t &outWidth,
                                               std::int32_t &outHeight,
                                               bool &outAlphaOpAdd,
                                               bool &outNeedsClear,
                                               std::uint32_t &outClearColor) {
        outTexture = nullptr;
        outWidth = 0;
        outHeight = 0;
        outAlphaOpAdd = false;
        outNeedsClear = false;
        outClearColor = 0x00000000u;

        if(kind == RenderTargetKind::D3D) {
            if(!d3dAdaptor || d3dAdaptor->getWidth() <= 0 ||
               d3dAdaptor->getHeight() <= 0) {
                return false;
            }
            if(!d3dAdaptor->ensureTargetTexture()) {
                return false;
            }
            d3dAdaptor->setPremultipliedOutput(nullptr);
            premultipliedActive =
                computeD3DPremultipliedActive(graph, d3dAdaptor);
            if(d3dAdaptor->getClearEnabled()) {
                d3dAdaptor->clearTargetTexture();
            }
            d3dClearDeferred = false;

            outTexture = d3dAdaptor->targetTexture();
            outWidth = d3dAdaptor->getWidth();
            outHeight = d3dAdaptor->getHeight();
            outAlphaOpAdd =
                premultipliedActive || d3dAdaptor->getAlphaOpAdd();
            return outTexture != nullptr;
        }

        iTJSDispatch2 *layerObject = nullptr;
        tTJSNI_BaseLayer *layer = nullptr;
        if(!prepareLayerTarget(graph, layerObject, layer) || !layer) {
            return false;
        }

        const auto width = static_cast<std::int32_t>(layer->GetWidth());
        const auto height = static_cast<std::int32_t>(layer->GetHeight());
        auto *image = layer->GetMainImage();
        if(!image || width <= 0 || height <= 0) {
            return false;
        }

        const tTVPRect rect(0, 0, width, height);
        outTexture = image->GetTextureForRender(false, &rect);
        if(!outTexture) {
            return false;
        }
        outWidth = width;
        outHeight = height;
        outAlphaOpAdd = layer->GetType() == ltAddAlpha;
        outNeedsClear = true;
        outClearColor = graph.frame.clearColor;
        return true;
    }

    bool RenderTarget::finishGpuTextureTarget(const RenderGraph &graph,
                                              bool succeeded) {
        (void)graph;
        if(kind == RenderTargetKind::D3D) {
            if(succeeded && premultipliedActive && d3dAdaptor &&
               d3dAdaptor->targetTexture()) {
                d3dAdaptor->setPremultipliedOutput(
                    d3dAdaptor->targetTexture());
            }
            d3dClearDeferred = false;
            premultipliedActive = false;
            return succeeded;
        }

        if(!succeeded || !resolvedDrawLayer) {
            return false;
        }
        resolvedDrawLayer->SetImageModified(true);
        return finishLayerTarget(graph, true);
    }
    // sbec:section END Prepare and Finish GPU Textures

} // namespace motion::render
