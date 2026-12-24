#include "MaskOps.h"

#include "RenderManager.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace motion::render {

    namespace {

        struct MaskMethodSlot {
            const char *name = nullptr;
            int srcAlphaFactor = GL_ZERO;
            int dstAlphaFactor = GL_ONE;
            std::uint32_t hint = 0;
            iTVPRenderMethod *cachedMethod = nullptr;
            int thresholdParamId = -1;
        };

        struct OverlapRect {
            int dstX = 0;
            int dstY = 0;
            int srcX = 0;
            int srcY = 0;
            int width = 0;
            int height = 0;
            tTVPRect requestedRect;
            tTVPRect overlapRect;
        };

        // Select and configure a GPU alpha-only mask render method.
        // RGB blend factors stay (ZERO, ONE) to keep target RGB unchanged.
        iTVPRenderMethod *selectMaskMethod(iTVPRenderManager *manager,
                                           int operation,
                                           const MaskParams &params) {
            if(!manager || manager->IsSoftware()) {
                return nullptr;
            }

            static const char kContinuousShader[] =
                "void main(){\n"
                "    gl_FragColor = vec4(0.0, 0.0, 0.0,\n"
                "                        texture2D(tex0, v_texCoord0).a);\n"
                "}";
            // Compare against (threshold - 0.5) / 255.0 so GLSL step() matches
            // uint8 (src >= threshold) without CPU pixel readback.
            static const char kBinaryShader[] =
                "uniform float u_threshold;\n"
                "void main(){\n"
                "    float a = texture2D(tex0, v_texCoord0).a;\n"
                "    gl_FragColor = vec4(0.0, 0.0, 0.0,\n"
                "                        step(u_threshold, a));\n"
                "}";

            static MaskMethodSlot kContinuousSlots[] = {
                { "MotionMaskMultiply", GL_ZERO, GL_SRC_ALPHA },
                { "MotionMaskErase", GL_ZERO, GL_ONE_MINUS_SRC_ALPHA },
                { "MotionMaskOver", GL_ONE, GL_ONE_MINUS_SRC_ALPHA },
            };
            static MaskMethodSlot kBinarySlots[] = {
                { "MotionMaskBinaryMultiply", GL_ZERO, GL_SRC_ALPHA },
                { "MotionMaskBinaryErase", GL_ZERO, GL_ONE_MINUS_SRC_ALPHA },
                { "MotionMaskBinaryOver", GL_ONE, GL_ONE_MINUS_SRC_ALPHA },
            };

            const bool binary = params.maskMode == 0;
            MaskMethodSlot *slots = binary ? kBinarySlots : kContinuousSlots;
            MaskMethodSlot *slot = nullptr;
            switch(operation) {
                case 1: slot = &slots[0]; break;
                case 2: slot = &slots[1]; break;
                case 5:
                case 6: slot = &slots[2]; break;
                default: return nullptr;
            }

            const char *shader = binary ? kBinaryShader : kContinuousShader;
            iTVPRenderMethod *method = manager->GetOrCompileRenderMethod(
                slot->name, &slot->hint, shader, 1);
            if(!method) {
                return nullptr;
            }

            method->SetBlendFuncSeparate(GL_FUNC_ADD, GL_ZERO, GL_ONE,
                                         slot->srcAlphaFactor,
                                         slot->dstAlphaFactor);
            if(binary) {
                if(slot->cachedMethod != method) {
                    slot->cachedMethod = method;
                    slot->thresholdParamId =
                        method->EnumParameterID("u_threshold");
                }
                if(slot->thresholdParamId >= 0) {
                    const float edge =
                        static_cast<float>(params.threshold - 0.5) / 255.0f;
                    method->SetParameterFloat(slot->thresholdParamId, edge);
                }
            }
            return method;
        }

        // Clear alpha to zero inside rect while keeping target RGB unchanged.
        bool clearAlphaRect(iTVPRenderManager *manager, iTVPTexture2D *target,
                            const tTVPRect &rect) {
            if(rect.left >= rect.right || rect.top >= rect.bottom) {
                return true;
            }
            static const char kClearAlphaShader[] =
                "void main(){\n"
                "    gl_FragColor = vec4(0.0, 0.0, 0.0, 0.0);\n"
                "}";
            static std::uint32_t hint = 0;
            iTVPRenderMethod *method = manager->GetOrCompileRenderMethod(
                "MotionMaskClearAlpha", &hint, kClearAlphaShader, 0);
            if(!method) {
                return false;
            }
            method->SetBlendFuncSeparate(GL_FUNC_ADD, GL_ZERO, GL_ONE, GL_ZERO,
                                         GL_ZERO);
            manager->OperateRect(method, target, nullptr, rect,
                                 tRenderTexRectArray());
            return true;
        }

        // Clear alpha inside outerRect outside innerRect.
        bool clearAlphaOutsideRect(iTVPRenderManager *manager,
                                   iTVPTexture2D *target,
                                   const tTVPRect &outerRect,
                                   const tTVPRect &innerRect) {
            if(outerRect.left >= outerRect.right ||
               outerRect.top >= outerRect.bottom) {
                return true;
            }
            if(innerRect.left >= innerRect.right ||
               innerRect.top >= innerRect.bottom) {
                return clearAlphaRect(manager, target, outerRect);
            }

            const std::int32_t clampedLeft =
                std::max(outerRect.left, innerRect.left);
            const std::int32_t clampedRight =
                std::min(outerRect.right, innerRect.right);

            return clearAlphaRect(manager, target,
                                  tTVPRect(outerRect.left, outerRect.top,
                                           innerRect.left, outerRect.bottom)) &&
                clearAlphaRect(manager, target,
                               tTVPRect(innerRect.right, outerRect.top,
                                        outerRect.right, outerRect.bottom)) &&
                clearAlphaRect(manager, target,
                               tTVPRect(clampedLeft, outerRect.top,
                                        clampedRight, innerRect.top)) &&
                clearAlphaRect(manager, target,
                               tTVPRect(clampedLeft, innerRect.bottom,
                                        clampedRight, outerRect.bottom));
        }

        // Clear RGBA to transparent black inside rect on a GPU texture.
        bool clearRgbaRect(iTVPRenderManager *manager, iTVPTexture2D *target,
                           const tTVPRect &rect) {
            if(rect.left >= rect.right || rect.top >= rect.bottom) {
                return true;
            }
            static std::uint32_t hint = 0;
            iTVPRenderMethod *method =
                manager->GetRenderMethod("FillARGB", &hint);
            if(!method) {
                return false;
            }
            method->SetParameterColor4B(method->EnumParameterID("color"), 0u);
            manager->OperateRect(method, target, nullptr, rect,
                                 tRenderTexRectArray());
            return true;
        }

        OverlapRect clipMaskOverlap(std::int32_t targetWidth,
                                    std::int32_t targetHeight,
                                    std::int32_t maskWidth,
                                    std::int32_t maskHeight, std::int32_t dstX,
                                    std::int32_t dstY, std::int32_t srcX,
                                    std::int32_t srcY, std::int32_t width,
                                    std::int32_t height) {
            const std::int32_t requestedLeft = dstX;
            const std::int32_t requestedTop = dstY;
            const std::int32_t requestedRight = dstX + width;
            const std::int32_t requestedBottom = dstY + height;

            if(dstX < 0) {
                srcX -= dstX;
                width += dstX;
                dstX = 0;
            }
            if(dstY < 0) {
                srcY -= dstY;
                height += dstY;
                dstY = 0;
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

            if(dstX + width > targetWidth) {
                width = targetWidth - dstX;
            }
            if(dstY + height > targetHeight) {
                height = targetHeight - dstY;
            }
            if(srcX + width > maskWidth) {
                width = maskWidth - srcX;
            }
            if(srcY + height > maskHeight) {
                height = maskHeight - srcY;
            }

            OverlapRect out;
            out.dstX = dstX;
            out.dstY = dstY;
            out.srcX = srcX;
            out.srcY = srcY;
            out.width = width;
            out.height = height;
            out.requestedRect =
                tTVPRect(std::max(requestedLeft, 0), std::max(requestedTop, 0),
                         std::min(requestedRight, targetWidth),
                         std::min(requestedBottom, targetHeight));
            out.overlapRect = tTVPRect(dstX, dstY, dstX + width, dstY + height);
            return out;
        }

        bool computeSurfaceOverlap(std::int32_t targetWorldLeft,
                                   std::int32_t targetWorldTop,
                                   std::int32_t targetWidth,
                                   std::int32_t targetHeight,
                                   std::int32_t surfaceWorldLeft,
                                   std::int32_t surfaceWorldTop,
                                   std::int32_t surfaceWidth,
                                   std::int32_t surfaceHeight,
                                   tTVPRect &outDstRect, tTVPRect &outSrcRect) {
            const std::int32_t left =
                std::max(0, surfaceWorldLeft - targetWorldLeft);
            const std::int32_t top =
                std::max(0, surfaceWorldTop - targetWorldTop);
            const std::int32_t right = std::min(
                targetWidth, surfaceWorldLeft + surfaceWidth - targetWorldLeft);
            const std::int32_t bottom = std::min(
                targetHeight, surfaceWorldTop + surfaceHeight - targetWorldTop);
            if(left >= right || top >= bottom) {
                return false;
            }
            const std::int32_t srcLeft =
                left + targetWorldLeft - surfaceWorldLeft;
            const std::int32_t srcTop = top + targetWorldTop - surfaceWorldTop;
            const std::int32_t width = right - left;
            const std::int32_t height = bottom - top;
            outDstRect = tTVPRect(left, top, right, bottom);
            outSrcRect = tTVPRect(srcLeft, srcTop, srcLeft + width,
                                  srcTop + height);
            return true;
        }

    } // namespace

    MaskOps::~MaskOps() { clear(); }

    void MaskOps::clear() noexcept {
        if(_unionScratch) {
            _unionScratch->Release();
            _unionScratch = nullptr;
        }
        _unionScratchWidth = 0;
        _unionScratchHeight = 0;
    }

    iTVPTexture2D *MaskOps::ensureUnionScratch(std::int32_t width,
                                               std::int32_t height) {
        if(width <= 0 || height <= 0) {
            return nullptr;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager || manager->IsSoftware()) {
            return nullptr;
        }
        if(!_unionScratch || _unionScratchWidth < width ||
           _unionScratchHeight < height) {
            const std::int32_t grownWidth =
                std::max(width, _unionScratchWidth);
            const std::int32_t grownHeight =
                std::max(height, _unionScratchHeight);
            // Align growth to 64px to avoid reallocating on small size jitter.
            const std::int32_t allocWidth = (grownWidth + 63) & ~63;
            const std::int32_t allocHeight = (grownHeight + 63) & ~63;
            clear();
            _unionScratch = manager->CreateTexture2D(
                nullptr, 0, static_cast<unsigned int>(allocWidth),
                static_cast<unsigned int>(allocHeight), TVPTextureFormat::RGBA,
                RENDER_CREATE_TEXTURE_FLAG_NO_COMPRESS);
            if(!_unionScratch) {
                return nullptr;
            }
            _unionScratchWidth = allocWidth;
            _unionScratchHeight = allocHeight;
        }
        return _unionScratch;
    }

    bool MaskOps::applyMask(
        iTVPTexture2D *target, std::int32_t targetValidWidth,
        std::int32_t targetValidHeight, std::int32_t dstX, std::int32_t dstY,
        iTVPTexture2D *maskTexture, std::int32_t maskValidWidth,
        std::int32_t maskValidHeight, std::int32_t srcX, std::int32_t srcY,
        std::int32_t width, std::int32_t height, std::int32_t maskOp,
        const MaskParams &params) {
        if(!target || !maskTexture || target == maskTexture) {
            return false;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager || manager->IsSoftware()) {
            return false;
        }

        const std::int32_t clampedTargetW = std::min(
            targetValidWidth, static_cast<std::int32_t>(target->GetWidth()));
        const std::int32_t clampedTargetH = std::min(
            targetValidHeight, static_cast<std::int32_t>(target->GetHeight()));
        const std::int32_t clampedMaskW = std::min(
            maskValidWidth, static_cast<std::int32_t>(maskTexture->GetWidth()));
        const std::int32_t clampedMaskH =
            std::min(maskValidHeight,
                     static_cast<std::int32_t>(maskTexture->GetHeight()));
        if(clampedTargetW <= 0 || clampedTargetH <= 0 || clampedMaskW <= 0 ||
           clampedMaskH <= 0) {
            return false;
        }

        const OverlapRect rect =
            clipMaskOverlap(clampedTargetW, clampedTargetH, clampedMaskW,
                            clampedMaskH, dstX, dstY, srcX, srcY, width,
                            height);

        if((maskOp & 3) == 1) {
            if(!clearAlphaOutsideRect(manager, target, rect.requestedRect,
                                      rect.overlapRect)) {
                return false;
            }
        }

        if(rect.width <= 0 || rect.height <= 0) {
            return true;
        }

        iTVPRenderMethod *method = selectMaskMethod(manager, maskOp, params);
        if(!method) {
            return false;
        }

        tRenderTexRectArray::Element sourceTextures[] = {
            tRenderTexRectArray::Element(
                maskTexture,
                tTVPRect(rect.srcX, rect.srcY, rect.srcX + rect.width,
                         rect.srcY + rect.height))
        };
        manager->OperateRect(method, target, nullptr, rect.overlapRect,
                             tRenderTexRectArray(sourceTextures));
        return true;
    }

    bool MaskOps::applyUnionMasks(iTVPTexture2D *target,
                                  std::int32_t targetWorldLeft,
                                  std::int32_t targetWorldTop,
                                  std::int32_t targetWidth,
                                  std::int32_t targetHeight,
                                  const std::vector<MaskSurface> &surfaces,
                                  std::int32_t compositeFlags,
                                  const MaskParams &params) {
        const std::int32_t op = compositeFlags & 3;
        if(!target || surfaces.empty() || (op != 1 && op != 2)) {
            return false;
        }
        auto *manager = TVPGetRenderManager();
        if(!manager || manager->IsSoftware()) {
            return false;
        }

        const std::int32_t clampedWidth = std::min(
            targetWidth, static_cast<std::int32_t>(target->GetWidth()));
        const std::int32_t clampedHeight = std::min(
            targetHeight, static_cast<std::int32_t>(target->GetHeight()));
        if(clampedWidth <= 0 || clampedHeight <= 0) {
            return false;
        }

        iTVPTexture2D *unionScratch =
            ensureUnionScratch(clampedWidth, clampedHeight);
        if(!unionScratch || unionScratch == target) {
            return false;
        }

        const tTVPRect targetRect(0, 0, clampedWidth, clampedHeight);
        if(!clearRgbaRect(manager, unionScratch, targetRect)) {
            return false;
        }

        iTVPRenderMethod *overMethod = selectMaskMethod(manager, 5, params);
        if(!overMethod) {
            return false;
        }

        bool anyValidSurface = false;
        for(const auto &surface : surfaces) {
            if(!surface.texture || surface.texture == unionScratch ||
               surface.validWidth <= 0 || surface.validHeight <= 0) {
                continue;
            }
            const std::int32_t surfaceW = std::min(
                surface.validWidth,
                static_cast<std::int32_t>(surface.texture->GetWidth()));
            const std::int32_t surfaceH = std::min(
                surface.validHeight,
                static_cast<std::int32_t>(surface.texture->GetHeight()));
            if(surfaceW <= 0 || surfaceH <= 0) {
                continue;
            }
            anyValidSurface = true;

            tTVPRect dstRect;
            tTVPRect srcRect;
            if(!computeSurfaceOverlap(targetWorldLeft, targetWorldTop,
                                      clampedWidth, clampedHeight,
                                      surface.worldLeft, surface.worldTop,
                                      surfaceW, surfaceH, dstRect, srcRect)) {
                continue;
            }

            tRenderTexRectArray::Element sourceTextures[] = {
                tRenderTexRectArray::Element(surface.texture, srcRect)
            };
            manager->OperateRect(overMethod, unionScratch, nullptr, dstRect,
                                 tRenderTexRectArray(sourceTextures));
        }

        if(!anyValidSurface) {
            return false;
        }

        iTVPRenderMethod *applyMethod = selectMaskMethod(manager, op, params);
        if(!applyMethod) {
            return false;
        }

        tRenderTexRectArray::Element unionTextures[] = {
            tRenderTexRectArray::Element(unionScratch, targetRect)
        };
        manager->OperateRect(applyMethod, target, nullptr, targetRect,
                             tRenderTexRectArray(unionTextures));
        return true;
    }

} // namespace motion::render
