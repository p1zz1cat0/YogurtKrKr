#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "RenderGraph.h"
#include "LayerIntf.h"
#include "tjs.h"

class iTVPBaseBitmap;
class iTVPRenderMethod;
class iTVPTexture2D;
class tTJSNI_BaseLayer;

namespace motion::render {

    namespace BitmapOps {

        // Surface descriptor for a multi-surface union composite mask.
        struct CompositeMaskSurface {
            iTJSDispatch2 *layerObject = nullptr;
            int worldLeft = 0;
            int worldTop = 0;
            int width = 0;
            int height = 0;
            int compositeFlags = 0;
            int nodeIndex = -1;
        };

        // Resolve the native Layer instance from a Layer or PrivateMotionGLL object.
        tTJSNI_BaseLayer *resolveNativeLayer(iTJSDispatch2 *layerObject);

        // Return the underlying Layer dispatch if the variant holds a native Layer.
        iTJSDispatch2 *resolveLayerDispatch(const tTJSVariant &value);

        // Resolve the main window TJS dispatch owner when available.
        iTJSDispatch2 *resolveMainWindowOwner();

        // Resolve the primaryLayer dispatch from a layer tree owner.
        iTJSDispatch2 *resolvePrimaryLayer(iTJSDispatch2 *layerTreeOwner);

        // Resolve the primaryLayer dispatch of the main window.
        iTJSDispatch2 *resolveMainWindowPrimaryLayer();

        // Resolve the window property of a Layer object into ownerStorage.
        iTJSDispatch2 *resolveLayerWindow(iTJSDispatch2 *layerObject,
                                          tTJSVariant &ownerStorage);

        // Create a new TJS Layer object attached to owner and parent.
        iTJSDispatch2 *createLayerObject(iTJSDispatch2 *layerTreeOwner,
                                         iTJSDispatch2 *parentLayer);

        // Configure parent, layer type, visibility, and order mode on a reusable Layer.
        bool configureReusableLayer(iTJSDispatch2 *layerObject,
                                    iTJSDispatch2 *parentLayer,
                                    tTVPLayerType layerType, bool visible,
                                    bool absoluteOrderMode = false);

        // Create or reuse a Layer object stored in slot.
        iTJSDispatch2 *ensureReusableLayer(tTJSVariant &slot,
                                           iTJSDispatch2 *layerTreeOwner,
                                           iTJSDispatch2 *parentLayer,
                                           tTVPLayerType layerType,
                                           bool visible,
                                           bool absoluteOrderMode = false);

        // Create or reuse an invisible parentless alpha scratch Layer stored in slot.
        iTJSDispatch2 *ensurePrivateScratchLayer(tTJSVariant &slot,
                                                 iTJSDispatch2 *ownerObject);

        // Read the positive canvas width and height of a Layer object.
        bool queryLayerCanvasSize(iTJSDispatch2 *layerObject, int &width,
                                  int &height);

        // Size and clip a Layer before rendering without clearing its pixels.
        // SetSize runs before SetHasImage so new Layers allocate once at the target size.
        bool sizeLayerForRender(tTJSNI_BaseLayer *layer, int width, int height);
        bool sizeLayerForRender(iTJSDispatch2 *layerObject, int width,
                                int height);

        // Size, clip, and clear a Layer to clearColor before rendering.
        bool prepareLayerForRender(tTJSNI_BaseLayer *layer, int width,
                                   int height, std::uint32_t clearColor);
        bool prepareLayerForRender(iTJSDispatch2 *layerObject, int width,
                                   int height, std::uint32_t clearColor);

        // Map raw motion blend mode bits to a KrKr2 blend operation mode.
        tTVPBlendOperationMode resolveBlendOperationMode(int rawBlendMode);

        // Draw an affine quad onto a target Layer without triggering Layer updates.
        bool drawAffineQuad(tTJSNI_BaseLayer *target, const Point2f quad[4],
                            float xOffset, float yOffset,
                            iTVPBaseBitmap *source, const RectI &sourceRect,
                            int rawBlendMode, int opacity, bool opaqueFastCopy,
                            bool clearEnabled, bool isLeafCopy);

        // Draw a mesh grid onto a target Layer.
        bool drawMeshGrid(tTJSNI_BaseLayer *target, const Point2f *points,
                          std::size_t count, int divX, int divY, float xOffset,
                          float yOffset, iTVPBaseBitmap *source,
                          const RectI &sourceRect, int rawBlendMode,
                          int opacity, bool opaqueFastCopy, bool clearEnabled,
                          bool isLeafCopy);

        // Copy a rectangular region from one Layer image onto another.
        bool copyLayerRect(tTJSNI_BaseLayer *target, int dstX, int dstY,
                           tTJSNI_BaseLayer *source, const RectI &srcRect);

        // Blend a rectangular region from one Layer image onto another.
        bool operateLayerRect(tTJSNI_BaseLayer *target, int dstX, int dstY,
                              tTJSNI_BaseLayer *source, const RectI &srcRect,
                              int rawBlendMode, int opacity);

        // Copy the composited visual tree of source into destination.
        bool piledCopyLayer(tTJSNI_BaseLayer *destination,
                            tTJSNI_BaseLayer *source, int width, int height);

        // Zero alpha in outerRect outside innerRect.
        bool clearLayerAlphaOutsideRect(tTJSNI_BaseLayer *layer,
                                        const tTVPRect &outerRect,
                                        const tTVPRect &innerRect);

        // Apply a single continuous or thresholded alpha mask surface to dstLayer.
        bool applyAlphaMask(iTJSDispatch2 *dstLayer, int dstX, int dstY,
                            iTJSDispatch2 *srcLayer, int srcX, int srcY,
                            int width, int height, int threshold, int maskMode,
                            int maskOp, const std::string &motionPath,
                            double evalTime, int dstNodeIndex,
                            int srcNodeIndex);

        // Union multiple mask surfaces and apply the combined mask to dstLayer.
        bool applyCompositeMasks(
            iTJSDispatch2 *dstLayer, int dstWorldLeft, int dstWorldTop,
            int width, int height,
            const std::vector<CompositeMaskSurface> &surfaces, int threshold,
            int maskMode, int compositeFlags, const std::string &motionPath,
            double evalTime, int dstNodeIndex);

    } // namespace BitmapOps

    namespace GpuOps {

        // Alpha handling mode for normal GPU texture blends.
        enum class TextureAlpha {
            Preserve = 0,
            Straight = 1,
            Additive = 2,
        };

        // Select and configure the KrKr2 render method for a GPU texture draw.
        // Straight-alpha targets use AlphaBlend_color_d so target alpha is written.
        iTVPRenderMethod *selectTextureMethod(int blend, std::uint32_t color,
                                              int opacity, TextureAlpha alpha,
                                              bool alphaTest);

        // Begin a hardware stencil pass on target when enabled is true.
        void beginStencil(iTVPTexture2D *target, bool enabled);

        // Configure hardware stencil test and write state for one draw call.
        void applyStencil(std::uint32_t maskRef, std::uint32_t writeRef,
                          bool enabled);

        // End a hardware stencil pass when enabled is true.
        void endStencil(bool enabled);

        // Flat parameter bundle for drawing quads or meshes onto a GPU texture.
        struct TextureDraw {
            iTVPRenderMethod *method = nullptr;
            iTVPTexture2D *target = nullptr;
            tTVPRect clip;
            iTVPTexture2D *source = nullptr;
            tTVPRect region;

            void quad(std::array<tTVPPointD, 6> points) const;
            void mesh(int nx, int ny,
                      const std::vector<tTVPPointD> &points) const;
        };

        // Draw a textured quad onto a GPU texture target.
        void drawTextureQuad(iTVPRenderMethod *method, iTVPTexture2D *target,
                             const RectI &clip, iTVPTexture2D *source,
                             const RectI &sourceRect, const Point2f quad[4],
                             double xOffset, double yOffset);

        // Draw a textured mesh grid onto a GPU texture target with floor-rounded cell UV edges.
        void drawTextureMesh(iTVPRenderMethod *method, iTVPTexture2D *target,
                             const RectI &clip, iTVPTexture2D *source,
                             const RectI &sourceRect, int divX, int divY,
                             const Point2f *points, std::size_t count,
                             double xOffset, double yOffset);

        // Assign binary stencil mask and write references over RenderGraph commands.
        int assignBinaryStencilRefs(const RenderGraph &graph,
                                    std::vector<std::uint8_t> &maskRefs,
                                    std::vector<std::uint8_t> &writeRefs);

    } // namespace GpuOps

} // namespace motion::render
