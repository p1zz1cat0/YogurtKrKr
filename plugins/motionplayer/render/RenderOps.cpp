#include "RenderOps.h"

#include "LayerBitmapIntf.h"
#include "PrivateMotionGLL.h"
#include "RenderManager.h"
#include "ScriptMgnIntf.h"
#include "ThreadIntf.h"
#include "WindowIntf.h"
#include "../emote/EmoteCompatInternal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#if defined(__EMSCRIPTEN__)
#include <GLES2/gl2.h>
#elif !defined(KRKR2_WASMTIME_HEADLESS)
#include "ogl/ogl_common.h"
#endif

namespace motion::render {

    namespace {

        bool getLayerClassDispatch(tTJSVariant &layerClassVar) {
            iTJSDispatch2 *global = TVPGetScriptDispatch();
            if(!global) {
                return false;
            }
            const bool ok =
                TJS_SUCCEEDED(global->PropGet(0, TJS_W("Layer"), nullptr,
                                              &layerClassVar, global)) &&
                layerClassVar.Type() == tvtObject &&
                layerClassVar.AsObjectNoAddRef();
            global->Release();
            return ok;
        }

        bool getObjectProperty(const tTJSVariant &object, const tjs_char *name,
                               tTJSVariant &result) {
            result.Clear();
            if(object.Type() != tvtObject || !object.AsObjectNoAddRef()) {
                return false;
            }
            return TJS_SUCCEEDED(object.AsObjectNoAddRef()->PropGet(
                0, name, nullptr, &result, object.AsObjectNoAddRef()));
        }

        tTVPRect toTvpRect(const RectI &rect) {
            return tTVPRect(rect.left, rect.top, rect.right, rect.bottom);
        }

        // Pick the face-dependent blend method for alpha and copy modes.
        bool resolveFaceBltMethod(tTJSNI_BaseLayer *target,
                                  tTVPBlendOperationMode mode,
                                  tTVPBBBltMethod &method) {
            switch(mode) {
                case omAlpha:
                    method = target->GetFace() == dfOpaque
                        ? bmAlpha
                        : (target->GetFace() == dfAddAlpha
                               ? bmAlphaOnAddAlpha
                               : bmAlphaOnAlpha);
                    return true;
                case omAddAlpha:
                    method = target->GetFace() == dfOpaque
                        ? bmAddAlpha
                        : (target->GetFace() == dfAddAlpha
                               ? bmAddAlphaOnAddAlpha
                               : bmAddAlphaOnAlpha);
                    return true;
                case omOpaque:
                    method = target->GetFace() == dfOpaque
                        ? bmCopy
                        : (target->GetFace() == dfAddAlpha
                               ? bmCopyOnAddAlpha
                               : bmCopyOnAlpha);
                    return true;
                default:
                    return false;
            }
        }

        bool resolveBltMethodForLayer(tTJSNI_BaseLayer *target,
                                      tTVPBlendOperationMode mode,
                                      tTVPBBBltMethod &method) {
            struct FixedMode {
                tTVPBlendOperationMode mode;
                tTVPBBBltMethod method;
            };
            static constexpr FixedMode fixedModes[] = {
                { omPsNormal, bmPsNormal },
                { omPsAdditive, bmPsAdditive },
                { omPsSubtractive, bmPsSubtractive },
                { omPsMultiplicative, bmPsMultiplicative },
                { omPsScreen, bmPsScreen },
                { omPsOverlay, bmPsOverlay },
                { omPsHardLight, bmPsHardLight },
                { omPsSoftLight, bmPsSoftLight },
                { omPsColorDodge, bmPsColorDodge },
                { omPsColorDodge5, bmPsColorDodge5 },
                { omPsColorBurn, bmPsColorBurn },
                { omPsLighten, bmPsLighten },
                { omPsDarken, bmPsDarken },
                { omPsDifference, bmPsDifference },
                { omPsDifference5, bmPsDifference5 },
                { omPsExclusion, bmPsExclusion },
                { omAdditive, bmAdd },
                { omSubtractive, bmSub },
                { omMultiplicative, bmMul },
                { omDodge, bmDodge },
                { omDarken, bmDarken },
                { omLighten, bmLighten },
                { omScreen, bmScreen },
            };
            for(const auto &entry : fixedModes) {
                if(entry.mode == mode) {
                    method = entry.method;
                    return true;
                }
            }
            return resolveFaceBltMethod(target, mode, method);
        }

        int maskWorkerThreadCount(int width, int height) {
            const auto pixelCount = static_cast<std::int64_t>(width) * height;
            if(pixelCount < 128 * 1024) {
                return 1;
            }
            return std::max(1, std::min(TVPGetThreadNum(), height));
        }

        // Compile or retrieve the GPU alpha-only mask shader for continuous masks.
        // RGB factors stay (ZERO, ONE) so destination RGB is preserved without
        // copying the target texture.
        iTVPRenderMethod *motionMaskRenderMethod(int operation) {
            if(TVPIsSoftwareRenderManager()) {
                return nullptr;
            }
            static const char kMaskAlphaShader[] =
                "void main(){\n"
                "    gl_FragColor = vec4(0.0, 0.0, 0.0,\n"
                "                        texture2D(tex0, v_texCoord0).a);\n"
                "}";
            struct MaskMethodSlot {
                const char *name;
                int srcAlphaFactor;
                int dstAlphaFactor;
                std::uint32_t hint;
            };
            static MaskMethodSlot slots[] = {
                { "MotionMaskMultiply", GL_ZERO, GL_SRC_ALPHA, 0 },
                { "MotionMaskErase", GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, 0 },
                { "MotionMaskOver", GL_ONE, GL_ONE_MINUS_SRC_ALPHA, 0 },
            };
            MaskMethodSlot *slot = nullptr;
            switch(operation) {
                case 1: slot = &slots[0]; break;
                case 2: slot = &slots[1]; break;
                case 5:
                case 6: slot = &slots[2]; break;
                default: return nullptr;
            }
            auto *method = TVPGetRenderManager()->GetOrCompileRenderMethod(
                slot->name, &slot->hint, kMaskAlphaShader, 1);
            if(!method) {
                return nullptr;
            }
            method->SetBlendFuncSeparate(GL_FUNC_ADD, GL_ZERO, GL_ONE,
                                         slot->srcAlphaFactor,
                                         slot->dstAlphaFactor);
            return method;
        }

        // Apply one mask alpha operation on the GPU. Return false without
        // modifying dstBitmap if GPU execution is unavailable.
        bool blendMaskAlphaOnGpu(iTVPBaseBitmap *dstBitmap,
                                 const tTVPRect &dstRect,
                                 const iTVPBaseBitmap *srcBitmap,
                                 const tTVPRect &srcRect, int operation) {
            if(!dstBitmap || !srcBitmap) {
                return false;
            }
            if(dstRect.get_width() <= 0 || dstRect.get_height() <= 0 ||
               srcRect.get_width() != dstRect.get_width() ||
               srcRect.get_height() != dstRect.get_height()) {
                return false;
            }
            auto *manager = TVPGetRenderManager();
            auto *mutableSrc = const_cast<iTVPBaseBitmap *>(srcBitmap);
            if(!manager || dstBitmap->GetRenderManager() != manager ||
               mutableSrc->GetRenderManager() != manager) {
                return false;
            }
            auto *method = motionMaskRenderMethod(operation);
            if(!method) {
                return false;
            }
            // Acquire the target texture first so copy-on-write splits it
            // before reading the source texture.
            iTVPTexture2D *target = dstBitmap->GetTextureForRender(
                method->IsBlendTarget(), &dstRect);
            iTVPTexture2D *source = mutableSrc->GetTexture();
            if(!target || !source || target == source) {
                return false;
            }
            tRenderTexRectArray::Element sourceTextures[] = {
                tRenderTexRectArray::Element(source, srcRect)
            };
            manager->OperateRect(method, target, nullptr, dstRect,
                                 tRenderTexRectArray(sourceTextures));
            return true;
        }

        // Return a grow-only scratch texture cleared to transparent black for
        // multi-surface GPU mask unions.
        iTVPBaseBitmap *ensureMaskUnionScratch(int width, int height) {
            if(width <= 0 || height <= 0 || TVPIsSoftwareRenderManager()) {
                return nullptr;
            }
            static tTVPBaseTexture *scratch = nullptr;
            if(!scratch || static_cast<int>(scratch->GetWidth()) < width ||
               static_cast<int>(scratch->GetHeight()) < height) {
                const auto newWidth = static_cast<tjs_uint>(std::max(
                    width, scratch ? static_cast<int>(scratch->GetWidth()) : 0));
                const auto newHeight = static_cast<tjs_uint>(std::max(
                    height,
                    scratch ? static_cast<int>(scratch->GetHeight()) : 0));
                delete scratch;
                scratch = new tTVPBaseTexture(newWidth, newHeight, 32);
            }
            scratch->Fill(tTVPRect(0, 0, width, height), 0);
            return scratch;
        }

        struct AlphaMaskRect {
            int dstX = 0;
            int dstY = 0;
            int srcX = 0;
            int srcY = 0;
            int width = 0;
            int height = 0;
            tTVPRect requestedRect;
            tTVPRect overlapRect;
        };

        // Clip a single-mask request to the destination clip and both images.
        AlphaMaskRect clipAlphaMaskRect(tTJSNI_BaseLayer *dstLayer,
                                        tTJSNI_BaseLayer *srcLayer, int dstX,
                                        int dstY, int srcX, int srcY,
                                        int width, int height) {
            const auto &dstClip = dstLayer->GetClip();
            const int dstImageWidth =
                static_cast<int>(dstLayer->GetImageWidth());
            const int dstImageHeight =
                static_cast<int>(dstLayer->GetImageHeight());
            const int srcImageWidth =
                static_cast<int>(srcLayer->GetImageWidth());
            const int srcImageHeight =
                static_cast<int>(srcLayer->GetImageHeight());

            const int requestedLeft = dstX;
            const int requestedTop = dstY;
            const int requestedRight = dstX + width;
            const int requestedBottom = dstY + height;

            if(dstClip.left > dstX) {
                srcX += dstClip.left - dstX;
                width -= dstClip.left - dstX;
                dstX = dstClip.left;
            }
            if(dstClip.top > dstY) {
                srcY += dstClip.top - dstY;
                height -= dstClip.top - dstY;
                dstY = dstClip.top;
            }
            if(srcX < 0) {
                dstX -= srcX;
                width += srcX;
                srcX = 0;
            }
            if(srcY < 0) {
                dstY -= srcY;
                height += srcY;
                srcY = 0;
            }

            const int dstLimitRight = std::min(dstClip.right, dstImageWidth);
            const int dstLimitBottom = std::min(dstClip.bottom, dstImageHeight);
            if(dstX + width > dstLimitRight) {
                width = dstLimitRight - dstX;
            }
            if(dstY + height > dstLimitBottom) {
                height = dstLimitBottom - dstY;
            }
            if(srcX + width > srcImageWidth) {
                width = srcImageWidth - srcX;
            }
            if(srcY + height > srcImageHeight) {
                height = srcImageHeight - srcY;
            }

            const tTVPRect requestedRect(
                std::max(requestedLeft, dstClip.left),
                std::max(requestedTop, dstClip.top),
                std::min(requestedRight, dstLimitRight),
                std::min(requestedBottom, dstLimitBottom));
            const tTVPRect overlapRect(dstX, dstY, dstX + width, dstY + height);
            return { dstX, dstY, srcX, srcY, width, height, requestedRect,
                     overlapRect };
        }

        // Apply a single alpha mask on the CPU. Pixel math stays unchanged.
        void applyAlphaMaskCpu(iTVPBaseBitmap *dstBmp,
                               iTVPBaseBitmap *srcBmp,
                               const AlphaMaskRect &rect, int maskOp,
                               int maskMode, int threshold) {
            const int dstX = rect.dstX;
            const int dstY = rect.dstY;
            const int srcX = rect.srcX;
            const int srcY = rect.srcY;
            const int width = rect.width;
            const int height = rect.height;
            auto *dstBase = static_cast<std::uint8_t *>(
                dstBmp->GetScanLineForWrite(0));
            const auto *srcBase =
                static_cast<const std::uint8_t *>(srcBmp->GetScanLine(0));
            const int dstPitch = dstBmp->GetPitchBytes();
            const int srcPitch = srcBmp->GetPitchBytes();
            const int threadCount = maskWorkerThreadCount(width, height);
            TVPExecThreadTask(threadCount, [&](int taskIndex) {
                const int y0 = height * taskIndex / threadCount;
                const int y1 = height * (taskIndex + 1) / threadCount;
                for(int y = y0; y < y1; ++y) {
                    auto *dstRow =
                        dstBase + (dstY + y) * dstPitch + dstX * 4;
                    const auto *srcRow =
                        srcBase + (srcY + y) * srcPitch + srcX * 4;
                    for(int x = 0; x < width; ++x) {
                        auto *dstPixel = dstRow + x * 4;
                        const auto *srcPixel = srcRow + x * 4;
                        dstPixel[3] = detail::applyMotionMaskAlpha(
                            dstPixel[3], srcPixel[3], maskOp, maskMode,
                            threshold);
                    }
                }
            });
        }

        struct ResolvedCompositeSurface {
            const tTVPBaseTexture *bitmap = nullptr;
            int worldLeft = 0;
            int worldTop = 0;
            int width = 0;
            int height = 0;
        };

        // Resolve usable mask surfaces, dropping invalid or empty ones.
        std::vector<ResolvedCompositeSurface> resolveCompositeSurfaces(
            const std::vector<BitmapOps::CompositeMaskSurface> &surfaces) {
            std::vector<ResolvedCompositeSurface> resolved;
            resolved.reserve(surfaces.size());
            for(const auto &surface : surfaces) {
                auto *layer =
                    BitmapOps::resolveNativeLayer(surface.layerObject);
                auto *bitmap = layer ? layer->GetMainImage() : nullptr;
                if(!layer || !layer->GetHasImage() || !bitmap ||
                   surface.width <= 0 || surface.height <= 0) {
                    continue;
                }
                resolved.push_back(
                    { bitmap, surface.worldLeft, surface.worldTop,
                      std::min(surface.width,
                               static_cast<int>(bitmap->GetWidth())),
                      std::min(surface.height,
                               static_cast<int>(bitmap->GetHeight())) });
            }
            return resolved;
        }

        // Union mask surfaces on the GPU and apply them to dstBitmap.
        bool applyCompositeMasksOnGpu(
            iTVPBaseBitmap *dstBitmap,
            const std::vector<ResolvedCompositeSurface> &resolved,
            int dstWorldLeft, int dstWorldTop, int width, int height,
            int maskMode, int compositeFlags) {
            if(maskMode == 0) {
                return false;
            }
            auto *unionScratch = ensureMaskUnionScratch(width, height);
            if(!unionScratch) {
                return false;
            }
            for(const auto &surface : resolved) {
                detail::MotionMaskSurfaceRect area;
                if(!detail::motionMaskSurfaceRect(
                       dstWorldLeft, dstWorldTop, width, height,
                       surface.worldLeft, surface.worldTop, surface.width,
                       surface.height, area)) {
                    continue;
                }
                if(!blendMaskAlphaOnGpu(
                       unionScratch,
                       tTVPRect(area.dstLeft, area.dstTop,
                                area.dstLeft + area.width,
                                area.dstTop + area.height),
                       surface.bitmap,
                       tTVPRect(area.srcLeft, area.srcTop,
                                area.srcLeft + area.width,
                                area.srcTop + area.height),
                       5)) {
                    return false;
                }
            }
            return blendMaskAlphaOnGpu(
                dstBitmap, tTVPRect(0, 0, width, height), unionScratch,
                tTVPRect(0, 0, width, height), compositeFlags & 3);
        }

        // Apply the unioned composite mask on the CPU. Pixel math is unchanged.
        void applyCompositeMasksCpu(
            iTVPBaseBitmap *dstBitmap,
            const std::vector<ResolvedCompositeSurface> &resolved,
            int dstWorldLeft, int dstWorldTop, int width, int height,
            int threshold, int maskMode, int compositeFlags) {
            auto *dstBase = static_cast<std::uint8_t *>(
                dstBitmap->GetScanLineForWrite(0));
            const int dstPitch = dstBitmap->GetPitchBytes();
            // Do lazy pixel readback before the workers start.
            for(const auto &surface : resolved) {
                (void)surface.bitmap->GetScanLine(0);
            }
            const int threadCount = maskWorkerThreadCount(width, height);
            TVPExecThreadTask(threadCount, [&](int taskIndex) {
                const int y0 = height * taskIndex / threadCount;
                const int y1 = height * (taskIndex + 1) / threadCount;
                std::vector<const std::uint8_t *> sourceRows(resolved.size());
                for(int y = y0; y < y1; ++y) {
                    const int worldY = dstWorldTop + y;
                    for(std::size_t surfaceIndex = 0;
                        surfaceIndex < resolved.size(); ++surfaceIndex) {
                        const auto &surface = resolved[surfaceIndex];
                        const int sourceY = worldY - surface.worldTop;
                        if(sourceY >= 0 && sourceY < surface.height) {
                            sourceRows[surfaceIndex] =
                                static_cast<const std::uint8_t *>(
                                    surface.bitmap->GetScanLine(sourceY));
                        } else {
                            sourceRows[surfaceIndex] = nullptr;
                        }
                    }
                    auto *dstRow = dstBase + y * dstPitch;
                    for(int x = 0; x < width; ++x) {
                        const int worldX = dstWorldLeft + x;
                        std::uint8_t unionAlpha = 0;
                        for(std::size_t surfaceIndex = 0;
                            surfaceIndex < resolved.size(); ++surfaceIndex) {
                            const auto &surface = resolved[surfaceIndex];
                            const int sourceX = worldX - surface.worldLeft;
                            const auto *sourceRow = sourceRows[surfaceIndex];
                            if(!sourceRow || sourceX < 0 ||
                               sourceX >= surface.width) {
                                continue;
                            }
                            unionAlpha = detail::unionMotionMaskAlpha(
                                unionAlpha, sourceRow[sourceX * 4 + 3],
                                maskMode, threshold);
                            if(unionAlpha == 255) {
                                break;
                            }
                        }
                        auto &dstAlpha = dstRow[x * 4 + 3];
                        dstAlpha = detail::applyMotionCompositeMaskAlpha(
                            dstAlpha, unionAlpha, compositeFlags, maskMode,
                            threshold);
                    }
                }
            });
        }

        // Stamp one stencil ref and note whether the command can draw.
        // Return false when the command id does not resolve.
        bool stampBinaryStencilRef(const RenderGraph &graph, CommandId id,
                                   std::uint8_t ref,
                                   std::vector<std::uint8_t> &maskRefs,
                                   bool &hasDrawableMaskTarget) {
            const auto *command = graph.command(id);
            if(!command) {
                return false;
            }
            maskRefs[id.value] = ref;
            if(!command->skipDraw && command->opacity != 0) {
                hasDrawableMaskTarget = true;
            }
            return true;
        }

        // Stamp ref on every ancestor and its children. Return true when
        // any stamped command can draw.
        bool markBinaryStencilAncestors(
            const RenderGraph &graph, CommandId ancestorId, std::uint8_t ref,
            std::vector<std::uint8_t> &maskRefs, std::size_t commandCount) {
            bool hasDrawableMaskTarget = false;
            std::size_t steps = 0;
            while(ancestorId.valid() && steps++ < commandCount) {
                const auto *ancestor = graph.command(ancestorId);
                if(!ancestor) {
                    break;
                }
                stampBinaryStencilRef(graph, ancestorId, ref, maskRefs,
                                      hasDrawableMaskTarget);
                for(CommandId childId : ancestor->children) {
                    if(!childId.valid() || childId == ancestorId) {
                        continue;
                    }
                    stampBinaryStencilRef(graph, childId, ref, maskRefs,
                                          hasDrawableMaskTarget);
                }
                ancestorId = ancestor->parent;
            }
            return hasDrawableMaskTarget;
        }

        void drawTextureCell(const GpuOps::TextureDraw &draw,
                             std::array<tTVPPointD, 6> dst, double l, double t,
                             double r, double b) {
            tTVPPointD uv[] = { { l, t }, { r, t }, { l, b },
                                { r, t }, { l, b }, { r, b } };
            tRenderTexQuadArray::Element src[] = {
                tRenderTexQuadArray::Element(draw.source, uv)
            };
            TVPGetRenderManager()->OperateTriangles(
                draw.method, 2, draw.target, draw.target, draw.clip, dst.data(),
                tRenderTexQuadArray(src));
        }

    } // namespace

    namespace BitmapOps {

        tTJSNI_BaseLayer *resolveNativeLayer(iTJSDispatch2 *layerObject) {
            if(!layerObject) {
                return nullptr;
            }
            tTJSNI_BaseLayer *layer = nullptr;
            if(TJS_SUCCEEDED(layerObject->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance **>(&layer))) &&
               layer) {
                return layer;
            }
            return resolvePrivateMotionGLLNative(layerObject);
        }

        iTJSDispatch2 *resolveLayerDispatch(const tTJSVariant &value) {
            if(value.Type() != tvtObject || !value.AsObjectNoAddRef()) {
                return nullptr;
            }
            iTJSDispatch2 *obj = value.AsObjectNoAddRef();
            tTJSNI_BaseLayer *layer = nullptr;
            if(TJS_SUCCEEDED(obj->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance **>(&layer))) &&
               layer) {
                return obj;
            }
            return nullptr;
        }

        iTJSDispatch2 *resolveMainWindowOwner() {
            if(!TVPMainWindow) {
                return nullptr;
            }
            if(auto *owner = TVPMainWindow->GetOwnerNoAddRef()) {
                return owner;
            }

            iTJSDispatch2 *global = TVPGetScriptDispatch();
            if(!global) {
                return nullptr;
            }

            tTJSVariant windowClassVar;
            tTJSVariant mainWindowVar;
            iTJSDispatch2 *resolved = nullptr;
            if(TJS_SUCCEEDED(global->PropGet(0, TJS_W("Window"), nullptr,
                                             &windowClassVar, global)) &&
               windowClassVar.Type() == tvtObject &&
               windowClassVar.AsObjectNoAddRef() &&
               TJS_SUCCEEDED(windowClassVar.AsObjectNoAddRef()->PropGet(
                   0, TJS_W("mainWindow"), nullptr, &mainWindowVar,
                   windowClassVar.AsObjectNoAddRef())) &&
               mainWindowVar.Type() == tvtObject &&
               mainWindowVar.AsObjectNoAddRef()) {
                resolved = mainWindowVar.AsObjectNoAddRef();
            }

            global->Release();
            return resolved;
        }

        iTJSDispatch2 *resolvePrimaryLayer(iTJSDispatch2 *layerTreeOwner) {
            if(!layerTreeOwner) {
                return nullptr;
            }

            tTJSVariant ownerVar(layerTreeOwner, layerTreeOwner);
            tTJSVariant primaryVar;
            if(!getObjectProperty(ownerVar, TJS_W("primaryLayer"),
                                  primaryVar) ||
               primaryVar.Type() != tvtObject ||
               !primaryVar.AsObjectNoAddRef()) {
                return nullptr;
            }

            if(auto *resolved = resolveLayerDispatch(primaryVar)) {
                return resolved;
            }
            return primaryVar.AsObjectNoAddRef();
        }

        iTJSDispatch2 *resolveMainWindowPrimaryLayer() {
            return resolvePrimaryLayer(resolveMainWindowOwner());
        }

        iTJSDispatch2 *resolveLayerWindow(iTJSDispatch2 *layerObject,
                                          tTJSVariant &ownerStorage) {
            ownerStorage.Clear();
            if(!layerObject) {
                return nullptr;
            }
            if(TJS_FAILED(layerObject->PropGet(0, TJS_W("window"), nullptr,
                                               &ownerStorage, layerObject))) {
                return nullptr;
            }
            return ownerStorage.Type() == tvtObject
                ? ownerStorage.AsObjectNoAddRef()
                : nullptr;
        }

        iTJSDispatch2 *createLayerObject(iTJSDispatch2 *layerTreeOwner,
                                         iTJSDispatch2 *parentLayer) {
            if(!layerTreeOwner) {
                return nullptr;
            }

            tTJSVariant layerClassVar;
            if(!getLayerClassDispatch(layerClassVar)) {
                return nullptr;
            }

            iTJSDispatch2 *created = nullptr;
            tTJSVariant ownerVar(layerTreeOwner, layerTreeOwner);
            tTJSVariant parentVar = parentLayer
                ? tTJSVariant(parentLayer, parentLayer)
                : tTJSVariant();
            tTJSVariant *args[] = { &ownerVar, &parentVar };
            if(TJS_FAILED(layerClassVar.AsObjectNoAddRef()->CreateNew(
                   0, nullptr, nullptr, &created, 2, args,
                   layerClassVar.AsObjectNoAddRef()))) {
                created = nullptr;
            }
            return created;
        }

        bool configureReusableLayer(iTJSDispatch2 *layerObject,
                                    iTJSDispatch2 *parentLayer,
                                    tTVPLayerType layerType, bool visible,
                                    bool absoluteOrderMode) {
            auto *layer = resolveNativeLayer(layerObject);
            if(!layer) {
                return false;
            }

            if(parentLayer) {
                if(auto *parentNative = resolveNativeLayer(parentLayer);
                   parentNative && layer->GetParent() != parentNative) {
                    layer->SetParent(parentNative);
                }
            }

            layer->SetType(layerType);
            layer->SetAbsoluteOrderMode(absoluteOrderMode);
            layer->SetVisible(visible);
            return true;
        }

        iTJSDispatch2 *ensureReusableLayer(tTJSVariant &slot,
                                           iTJSDispatch2 *layerTreeOwner,
                                           iTJSDispatch2 *parentLayer,
                                           tTVPLayerType layerType,
                                           bool visible,
                                           bool absoluteOrderMode) {
            if(!parentLayer && layerTreeOwner) {
                parentLayer = resolvePrimaryLayer(layerTreeOwner);
            }

            iTJSDispatch2 *layerObject =
                slot.Type() == tvtObject ? slot.AsObjectNoAddRef() : nullptr;
            if(!layerObject) {
                if(!layerTreeOwner) {
                    return nullptr;
                }
                layerObject = createLayerObject(layerTreeOwner, parentLayer);
                if(!layerObject) {
                    return nullptr;
                }
                slot = tTJSVariant(layerObject, layerObject);
                layerObject->Release();
                layerObject = slot.AsObjectNoAddRef();
            }

            if(!configureReusableLayer(layerObject, parentLayer, layerType,
                                       visible, absoluteOrderMode)) {
                return nullptr;
            }
            return layerObject;
        }

        iTJSDispatch2 *ensurePrivateScratchLayer(tTJSVariant &slot,
                                                 iTJSDispatch2 *ownerObject) {
            iTJSDispatch2 *layerObject =
                slot.Type() == tvtObject ? slot.AsObjectNoAddRef() : nullptr;
            if(!layerObject) {
                if(!ownerObject) {
                    ownerObject = resolveMainWindowOwner();
                }
                layerObject = ensureReusableLayer(
                    slot, ownerObject, nullptr,
                    static_cast<tTVPLayerType>(ltAlpha), false, false);
            } else if(!configureReusableLayer(
                          layerObject, nullptr,
                          static_cast<tTVPLayerType>(ltAlpha), false, false)) {
                return nullptr;
            }

            if(auto *layer = resolveNativeLayer(layerObject);
               layer && layer->GetParent()) {
                layer->SetParent(nullptr);
            }
            return layerObject;
        }

        bool queryLayerCanvasSize(iTJSDispatch2 *layerObject, int &width,
                                  int &height) {
            width = 0;
            height = 0;
            if(auto *layer = resolveNativeLayer(layerObject)) {
                width = static_cast<int>(layer->GetWidth());
                height = static_cast<int>(layer->GetHeight());
                if(width <= 0 || height <= 0) {
                    width = static_cast<int>(layer->GetImageWidth());
                    height = static_cast<int>(layer->GetImageHeight());
                }
            }
            return width > 0 && height > 0;
        }

        bool sizeLayerForRender(tTJSNI_BaseLayer *layer, int width,
                                int height) {
            if(!layer || width <= 0 || height <= 0) {
                return false;
            }
            // Call SetSize before SetHasImage so a layer without an image
            // allocates directly at the target dimensions instead of growing
            // from the default 32x32 image.
            layer->SetSize(width, height);
            if(!layer->GetHasImage()) {
                layer->SetHasImage(true);
            }
            layer->SetClip(0, 0, width, height);
            return true;
        }

        bool sizeLayerForRender(iTJSDispatch2 *layerObject, int width,
                                int height) {
            return sizeLayerForRender(resolveNativeLayer(layerObject), width,
                                      height);
        }

        bool prepareLayerForRender(tTJSNI_BaseLayer *layer, int width,
                                   int height, std::uint32_t clearColor) {
            if(!sizeLayerForRender(layer, width, height)) {
                return false;
            }
            tTVPRect rect(0, 0, width, height);
            layer->FillRect(rect, clearColor);
            return true;
        }

        bool prepareLayerForRender(iTJSDispatch2 *layerObject, int width,
                                   int height, std::uint32_t clearColor) {
            return prepareLayerForRender(resolveNativeLayer(layerObject), width,
                                         height, clearColor);
        }

        tTVPBlendOperationMode resolveBlendOperationMode(int rawBlendMode) {
            switch(rawBlendMode & 0x0F) {
                case 1: return omPsAdditive;
                case 2:
                case 5: return omPsSubtractive;
                case 3: return omPsMultiplicative;
                case 4: return omPsScreen;
                case 0:
                default: return omAlpha;
            }
        }

        bool drawAffineQuad(tTJSNI_BaseLayer *target, const Point2f quad[4],
                            float xOffset, float yOffset,
                            iTVPBaseBitmap *source, const RectI &sourceRect,
                            int rawBlendMode, int opacity, bool opaqueFastCopy,
                            bool clearEnabled, bool isLeafCopy) {
            if(!target || !quad || !source) {
                return false;
            }
            const std::array<tTVPPointD, 3> pts = { {
                { static_cast<double>(quad[0].x + xOffset),
                  static_cast<double>(quad[0].y + yOffset) },
                { static_cast<double>(quad[1].x + xOffset),
                  static_cast<double>(quad[1].y + yOffset) },
                { static_cast<double>(quad[3].x + xOffset),
                  static_cast<double>(quad[3].y + yOffset) },
            } };
            const tTVPRect srcRect = toTvpRect(sourceRect);

            if(isLeafCopy) {
                target->AffineCopy(pts.data(), source, srcRect, stLinear,
                                   clearEnabled);
                return true;
            }

            if(!target->GetMainImage()) {
                return false;
            }
            tTVPRect updateRect;
            if(opaqueFastCopy) {
                return target->GetMainImage()->AffineBlt(
                    target->GetClip(), source, srcRect, pts.data(), bmCopy, 255,
                    &updateRect, target->GetHoldAlpha(), stLinear);
            }

            if(opacity <= 0) {
                return false;
            }
            tTVPBBBltMethod method = bmAlphaOnAlpha;
            if(!resolveBltMethodForLayer(
                   target, resolveBlendOperationMode(rawBlendMode), method)) {
                return false;
            }
            return target->GetMainImage()->AffineBlt(
                target->GetClip(), source, srcRect, pts.data(), method,
                static_cast<tjs_int>(opacity), &updateRect,
                target->GetHoldAlpha(), stLinear);
        }

        bool drawMeshGrid(tTJSNI_BaseLayer *target, const Point2f *points,
                          std::size_t count, int divX, int divY, float xOffset,
                          float yOffset, iTVPBaseBitmap *source,
                          const RectI &sourceRect, int rawBlendMode,
                          int opacity, bool opaqueFastCopy, bool clearEnabled,
                          bool isLeafCopy) {
            if(!target || !points || !source || divX < 2 || divY < 2) {
                return false;
            }
            const std::size_t required =
                static_cast<std::size_t>(divX) * static_cast<std::size_t>(divY);
            if(count < required) {
                return false;
            }

            std::vector<tTVPPointD> meshPoints;
            meshPoints.reserve(count);
            for(std::size_t i = 0; i < count; ++i) {
                meshPoints.push_back({
                    static_cast<double>(points[i].x + xOffset),
                    static_cast<double>(points[i].y + yOffset),
                });
            }

            const tTVPRect srcRect = toTvpRect(sourceRect);
            if(isLeafCopy || opaqueFastCopy) {
                target->MeshCopy(meshPoints.data(), divX, divY, source, srcRect,
                                 stLinear, clearEnabled);
                return true;
            }

            if(opacity <= 0) {
                return false;
            }
            target->OperateMesh(meshPoints.data(), divX, divY, source, srcRect,
                                resolveBlendOperationMode(rawBlendMode),
                                static_cast<tjs_int>(opacity), stLinear,
                                clearEnabled);
            return true;
        }

        bool copyLayerRect(tTJSNI_BaseLayer *target, int dstX, int dstY,
                           tTJSNI_BaseLayer *source, const RectI &srcRect) {
            if(!target || !source || !source->GetMainImage() ||
               srcRect.empty()) {
                return false;
            }
            target->CopyRect(dstX, dstY, source->GetMainImage(), nullptr,
                             toTvpRect(srcRect));
            return true;
        }

        bool operateLayerRect(tTJSNI_BaseLayer *target, int dstX, int dstY,
                              tTJSNI_BaseLayer *source, const RectI &srcRect,
                              int rawBlendMode, int opacity) {
            if(!target || !source || !source->GetMainImage() ||
               srcRect.empty() || opacity <= 0) {
                return false;
            }
            target->OperateRect(dstX, dstY, source->GetMainImage(),
                                toTvpRect(srcRect),
                                resolveBlendOperationMode(rawBlendMode),
                                static_cast<tjs_int>(std::clamp(opacity, 0, 255)));
            return true;
        }

        bool piledCopyLayer(tTJSNI_BaseLayer *destination,
                            tTJSNI_BaseLayer *source, int width, int height) {
            if(!destination || !source || width <= 0 || height <= 0) {
                return false;
            }
            const tTVPRect sourceRect(0, 0, width, height);
            destination->PiledCopy(0, 0, source, sourceRect);
            return true;
        }

        bool clearLayerAlphaOutsideRect(tTJSNI_BaseLayer *layer,
                                        const tTVPRect &outerRect,
                                        const tTVPRect &innerRect) {
            if(!layer || !layer->GetMainImage()) {
                return false;
            }
            auto *bmp = layer->GetMainImage();
            if(outerRect.left >= outerRect.right ||
               outerRect.top >= outerRect.bottom) {
                return true;
            }

            auto clearMask = [&](const tTVPRect &rect) {
                if(rect.left < rect.right && rect.top < rect.bottom) {
                    bmp->FillMask(rect, 0);
                }
            };

            clearMask(tTVPRect(outerRect.left, outerRect.top, innerRect.left,
                               outerRect.bottom));
            clearMask(tTVPRect(innerRect.right, outerRect.top, outerRect.right,
                               outerRect.bottom));
            clearMask(tTVPRect(std::max(outerRect.left, innerRect.left),
                               outerRect.top,
                               std::min(outerRect.right, innerRect.right),
                               innerRect.top));
            clearMask(tTVPRect(std::max(outerRect.left, innerRect.left),
                               innerRect.bottom,
                               std::min(outerRect.right, innerRect.right),
                               outerRect.bottom));
            return true;
        }

        bool applyAlphaMask(iTJSDispatch2 *dstLayerObject, int dstX, int dstY,
                            iTJSDispatch2 *srcLayerObject, int srcX, int srcY,
                            int width, int height, int threshold, int maskMode,
                            int maskOp, const std::string &motionPath,
                            double evalTime, int dstNodeIndex,
                            int srcNodeIndex) {
            (void)motionPath;
            (void)evalTime;
            (void)dstNodeIndex;
            (void)srcNodeIndex;

            auto *dstLayer = resolveNativeLayer(dstLayerObject);
            auto *srcLayer = resolveNativeLayer(srcLayerObject);
            if(!dstLayer || !srcLayer || !dstLayer->GetHasImage() ||
               !srcLayer->GetHasImage() || !dstLayer->GetMainImage() ||
               !srcLayer->GetMainImage()) {
                return false;
            }

            auto *dstBmp = dstLayer->GetMainImage();
            auto *srcBmp = srcLayer->GetMainImage();
            const AlphaMaskRect rect = clipAlphaMaskRect(
                dstLayer, srcLayer, dstX, dstY, srcX, srcY, width, height);

            if((maskOp & 3) == 1) {
                clearLayerAlphaOutsideRect(dstLayer, rect.requestedRect,
                                           rect.overlapRect);
            }

            if(rect.width <= 0 || rect.height <= 0) {
                return true;
            }

            const bool appliedOnGpu = maskMode != 0 &&
                blendMaskAlphaOnGpu(
                    dstBmp, rect.overlapRect, srcBmp,
                    tTVPRect(rect.srcX, rect.srcY,
                             rect.srcX + rect.width,
                             rect.srcY + rect.height),
                    maskOp);
            if(!appliedOnGpu) {
                applyAlphaMaskCpu(dstBmp, srcBmp, rect, maskOp, maskMode,
                                  threshold);
            }
            return true;
        }

        bool applyCompositeMasks(
            iTJSDispatch2 *dstLayerObject, int dstWorldLeft, int dstWorldTop,
            int width, int height,
            const std::vector<CompositeMaskSurface> &surfaces, int threshold,
            int maskMode, int compositeFlags, const std::string &motionPath,
            double evalTime, int dstNodeIndex) {
            (void)motionPath;
            (void)evalTime;
            (void)dstNodeIndex;

            auto *dstLayer = resolveNativeLayer(dstLayerObject);
            if(!dstLayer || !dstLayer->GetHasImage() ||
               !dstLayer->GetMainImage() || surfaces.empty() ||
               ((compositeFlags & 3) != 1 && (compositeFlags & 3) != 2)) {
                return false;
            }

            const auto resolved = resolveCompositeSurfaces(surfaces);
            if(resolved.empty()) {
                return false;
            }

            auto *dstBitmap = dstLayer->GetMainImage();
            width = std::min(width, static_cast<int>(dstBitmap->GetWidth()));
            height = std::min(height, static_cast<int>(dstBitmap->GetHeight()));
            if(width <= 0 || height <= 0) {
                return false;
            }

            if(applyCompositeMasksOnGpu(dstBitmap, resolved, dstWorldLeft,
                                        dstWorldTop, width, height, maskMode,
                                        compositeFlags)) {
                return true;
            }

            applyCompositeMasksCpu(dstBitmap, resolved, dstWorldLeft,
                                   dstWorldTop, width, height, threshold,
                                   maskMode, compositeFlags);
            return true;
        }

    } // namespace BitmapOps

    namespace GpuOps {

        iTVPRenderMethod *selectTextureMethod(int blend, std::uint32_t color,
                                              int opacity, TextureAlpha alpha,
                                              bool alphaTest) {
            struct Blend {
                tTVPBBBltMethod software;
                const char *normal;
                const char *tested;
            };
            static constexpr Blend normal[] = {
                { bmAlphaOnAlpha, "AlphaBlend_color",
                  "AlphaBlend_color_AlphaTest" },
                { bmAlphaOnAlpha, "AlphaBlend_color_d",
                  "AlphaBlend_color_d_AlphaTest" },
                { bmAlphaOnAlpha, "AlphaBlend_color_a",
                  "AlphaBlend_color_a_AlphaTest" },
            };
            static constexpr Blend effects[] = {
                { bmPsAdditive, "PsAddBlend_color",
                  "PsAddBlend_color_AlphaTest" },
                { bmPsSubtractive, "PsSubBlend_color",
                  "PsSubBlend_color_AlphaTest" },
                { bmPsMultiplicative, "PsMulBlend_color",
                  "PsMulBlend_color_AlphaTest" },
                { bmPsScreen, "PsScreenBlend_color",
                  "PsScreenBlend_color_AlphaTest" },
            };
            if(blend == 5) {
                blend = 2;
            }
            const auto &mode = blend >= 1 && blend <= 4
                ? effects[blend - 1]
                : normal[static_cast<int>(alpha)];
            auto *mgr = TVPGetRenderManager();
            if(!mgr) {
                return nullptr;
            }
            if(mgr->IsSoftware()) {
                return mgr->GetRenderMethod(opacity, false, mode.software);
            }
            auto *method =
                mgr->GetRenderMethod(alphaTest ? mode.tested : mode.normal);
            if(!method) {
                return nullptr;
            }
            const std::uint32_t rgb =
                color == 0xFF808080u ? 0xFFFFFFu : (color & 0xFFFFFFu);
            method->SetParameterColor4B(
                method->EnumParameterID("color"),
                rgb | (static_cast<std::uint32_t>(opacity) << 24));
            if(alphaTest) {
                method->SetParameterOpa(
                    method->EnumParameterID("alpha_threshold"), 64);
            }
            return method;
        }

        void beginStencil(iTVPTexture2D *target, bool enabled) {
            if(!enabled) {
                return;
            }
            auto *mgr = TVPGetRenderManager();
            if(!mgr) {
                return;
            }
            mgr->SetRenderTarget(target);
            mgr->BeginStencil(target);
#if !defined(KRKR2_WASMTIME_HEADLESS)
            if(!mgr->IsSoftware()) {
                glDisable(GL_DEPTH_TEST);
                glStencilMask(255);
                glClearStencil(0);
                glClear(GL_STENCIL_BUFFER_BIT);
                glStencilOp(GL_REPLACE, GL_KEEP, GL_KEEP);
                glDepthMask(GL_FALSE);
                glDisable(GL_STENCIL_TEST);
            }
#endif
        }

        void applyStencil(std::uint32_t maskRef, std::uint32_t writeRef,
                          bool enabled) {
            if(!enabled) {
                return;
            }
#if !defined(KRKR2_WASMTIME_HEADLESS)
            auto *mgr = TVPGetRenderManager();
            if(!mgr || mgr->IsSoftware()) {
                return;
            }
            if(writeRef) {
                glEnable(GL_STENCIL_TEST);
                glStencilFunc(GL_LEQUAL, static_cast<GLint>(writeRef), 255);
                if(maskRef) {
                    glStencilMask(maskRef);
                    glStencilOp(GL_KEEP, GL_REPLACE, GL_REPLACE);
                } else {
                    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
                }
            } else if(maskRef) {
                glEnable(GL_STENCIL_TEST);
                glStencilMask(maskRef);
                glStencilFunc(GL_ALWAYS, static_cast<GLint>(maskRef), 255);
                glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
            } else {
                glDisable(GL_STENCIL_TEST);
            }
#else
            (void)maskRef;
            (void)writeRef;
#endif
        }

        void endStencil(bool enabled) {
            if(!enabled) {
                return;
            }
            auto *mgr = TVPGetRenderManager();
            if(!mgr) {
                return;
            }
#if !defined(KRKR2_WASMTIME_HEADLESS)
            if(!mgr->IsSoftware()) {
                glDepthMask(GL_TRUE);
            }
#endif
            mgr->EndStencil();
        }

        void TextureDraw::quad(std::array<tTVPPointD, 6> points) const {
            drawTextureCell(*this, points, region.left, region.top,
                            region.right, region.bottom);
        }

        void TextureDraw::mesh(int nx, int ny,
                               const std::vector<tTVPPointD> &points) const {
            if(nx < 2 || ny < 2 ||
               points.size() < static_cast<std::size_t>(nx) * ny) {
                return;
            }
            // Floor-round shared cell UV edges to prevent seams between cells.
            auto edge = [](int extent, int index, int count) {
                return std::floor(
                    extent * (static_cast<double>(index) / (count - 1)));
            };
            for(int y = 0; y < ny - 1; ++y) {
                const double top = edge(region.get_height(), y, ny);
                const double bottom =
                    std::max(top + 1.0, edge(region.get_height(), y + 1, ny));
                for(int x = 0; x < nx - 1; ++x) {
                    const double left = edge(region.get_width(), x, nx);
                    const double right =
                        std::max(left + 1.0, edge(region.get_width(), x + 1, nx));
                    const auto *p =
                        points.data() + static_cast<std::size_t>(y) * nx + x;
                    drawTextureCell(
                        *this, { p[0], p[1], p[nx], p[1], p[nx], p[nx + 1] },
                        region.left + left, region.top + top,
                        region.left + right, region.top + bottom);
                }
            }
        }

        void drawTextureQuad(iTVPRenderMethod *method, iTVPTexture2D *target,
                             const RectI &clip, iTVPTexture2D *source,
                             const RectI &sourceRect, const Point2f quad[4],
                             double xOffset, double yOffset) {
            if(!method || !target || !source || !quad) {
                return;
            }
            const std::array<tTVPPointD, 6> dst = { {
                { quad[0].x + xOffset, quad[0].y + yOffset },
                { quad[1].x + xOffset, quad[1].y + yOffset },
                { quad[3].x + xOffset, quad[3].y + yOffset },
                { quad[1].x + xOffset, quad[1].y + yOffset },
                { quad[3].x + xOffset, quad[3].y + yOffset },
                { quad[2].x + xOffset, quad[2].y + yOffset },
            } };
            TextureDraw draw{ method, target, toTvpRect(clip), source,
                              toTvpRect(sourceRect) };
            draw.quad(dst);
        }

        void drawTextureMesh(iTVPRenderMethod *method, iTVPTexture2D *target,
                             const RectI &clip, iTVPTexture2D *source,
                             const RectI &sourceRect, int divX, int divY,
                             const Point2f *points, std::size_t count,
                             double xOffset, double yOffset) {
            if(!method || !target || !source || !points || divX < 2 ||
               divY < 2) {
                return;
            }
            std::vector<tTVPPointD> meshPoints;
            meshPoints.reserve(count);
            for(std::size_t i = 0; i < count; ++i) {
                meshPoints.push_back(
                    { points[i].x + xOffset, points[i].y + yOffset });
            }
            TextureDraw draw{ method, target, toTvpRect(clip), source,
                              toTvpRect(sourceRect) };
            draw.mesh(divX, divY, meshPoints);
        }

        int assignBinaryStencilRefs(const RenderGraph &graph,
                                    std::vector<std::uint8_t> &maskRefs,
                                    std::vector<std::uint8_t> &writeRefs) {
            const std::size_t count = graph.commands.size();
            maskRefs.assign(count, 0);
            writeRefs.assign(count, 0);

            int stencilCount = 0;
            for(std::size_t i = 0; i < count; ++i) {
                const auto &cmd = graph.commands[i];
                if((cmd.blendMode & 0x0F) == 6 || cmd.skipDraw ||
                   cmd.opacity == 0 || !cmd.parent.valid()) {
                    continue;
                }
                if(stencilCount >= 255) {
                    break;
                }
                const auto ref = static_cast<std::uint8_t>(++stencilCount);
                writeRefs[i] = ref;

                const bool hasDrawableMaskTarget = markBinaryStencilAncestors(
                    graph, cmd.parent, ref, maskRefs, count);

                if(!hasDrawableMaskTarget) {
                    writeRefs[i] = 0;
                }
            }
            return stencilCount;
        }

    } // namespace GpuOps

} // namespace motion::render
