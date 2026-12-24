#pragma once

#include <cstdint>

#include "RenderGraph.h"
#include "tjs.h"

class iTVPTexture2D;
class tTJSNI_BaseLayer;

namespace motion {
    class D3DAdaptor;
    class SeparateLayerAdaptor;
} // namespace motion

namespace motion::render {

    // Concrete target kinds supported by RenderExecutor.
    enum class RenderTargetKind : std::uint8_t {
        Layer = 0,
        Sla = 1,
        D3D = 2,
    };

    // Flat value descriptor for Layer, SeparateLayerAdaptor, and D3DAdaptor targets.
    struct RenderTarget {
        RenderTargetKind kind = RenderTargetKind::Layer;

        // Layer target inputs.
        iTJSDispatch2 *targetLayerObject = nullptr;
        tTJSVariant targetLayerVariant;
        tTJSVariant *internalRenderLayerSlot = nullptr;
        bool useInternalRenderLayer = false;
        bool skipUpdate = false;

        // SeparateLayerAdaptor target input.
        SeparateLayerAdaptor *slaAdaptor = nullptr;

        // D3DAdaptor target input.
        D3DAdaptor *d3dAdaptor = nullptr;

        // Per-frame resolved target state owned by this descriptor.
        iTJSDispatch2 *resolvedDrawLayerObject = nullptr;
        tTJSNI_BaseLayer *resolvedDrawLayer = nullptr;
        iTJSDispatch2 *resolvedPublicLayerObject = nullptr;
        bool premultipliedActive = false;
        bool d3dClearDeferred = false;

        // Create a target descriptor for a standard KrKr2 Layer.
        static RenderTarget makeLayer(iTJSDispatch2 *layerObject,
                                      const tTJSVariant &layerVariant,
                                      tTJSVariant *internalLayerSlot,
                                      bool useInternalLayer,
                                      bool skipLayerUpdate);

        // Create a target descriptor for a SeparateLayerAdaptor.
        static RenderTarget makeSla(SeparateLayerAdaptor *adaptor);

        // Create a target descriptor for a D3DAdaptor.
        static RenderTarget makeD3D(D3DAdaptor *adaptor,
                                    tTJSVariant *internalLayerSlot);

        // Return the window dispatch used to construct detached scratch layers.
        iTJSDispatch2 *scratchOwner() const;

        // Return true when this target intentionally skips drawing (for example,
        // when D3DAdaptor canvas capture is disabled).
        bool shouldSkipRender() const;

        // Return true when this target should execute the continuous-mask Layer path.
        bool prefersContinuousMask(const RenderGraph &graph) const;

        // Return true when this target supports direct GPU texture fallback.
        bool supportsGpuFallback() const;

        // Prepare and size the off-screen or direct Layer surface before executor clear.
        bool prepareLayerTarget(const RenderGraph &graph,
                                iTJSDispatch2 *&outLayerObject,
                                tTJSNI_BaseLayer *&outLayer);

        // Present or publish the rendered Layer surface after command execution.
        bool finishLayerTarget(const RenderGraph &graph, bool succeeded);

        // Prepare the direct GPU texture surface for Layer, Sla, or D3D targets.
        // Returns outNeedsClear when the executor must clear [0, 0, outWidth, outHeight)
        // to outClearColor before drawing.
        bool prepareGpuTextureTarget(const RenderGraph &graph,
                                     iTVPTexture2D *&outTexture,
                                     std::int32_t &outWidth,
                                     std::int32_t &outHeight,
                                     bool &outAlphaOpAdd,
                                     bool &outNeedsClear,
                                     std::uint32_t &outClearColor);

        // Finalize direct GPU texture rendering and publish output.
        bool finishGpuTextureTarget(const RenderGraph &graph, bool succeeded);

    private:
        bool preparePublicLayer(const RenderGraph &graph);
        bool prepareSlaLayer(const RenderGraph &graph);
        bool prepareD3DLayer(const RenderGraph &graph);
    };

} // namespace motion::render
