// D3DAdaptor and shared-D3D render entry points backed by RenderExecutor.
#include "../player/PlayerInternal.h"
#include "../emote/EmoteCompatInternal.h"
#include "RenderGraphBuilder.h"
#include "RenderOps.h"
#include "RenderTarget.h"
#include "telemetry/YoghourtMotionFrame.h"

#include <array>
#include <cstdint>
#include <memory>

namespace motion {

    namespace {

        D3DAdaptor *ensureSharedD3DAdaptor(iTJSDispatch2 *targetLayerObject) {
            (void)targetLayerObject;
            if(!TVPMainWindow) {
                return nullptr;
            }
            iTJSDispatch2 *windowObject = TVPMainWindow->GetOwnerNoAddRef();
            if(!windowObject) {
                return nullptr;
            }

            static std::unique_ptr<D3DAdaptor> s_sharedAdaptor;
            if(!s_sharedAdaptor) {
                s_sharedAdaptor = std::make_unique<D3DAdaptor>();
                // Size the shared adaptor to the main window rather than the
                // destination Layer so its off-screen canvas matches viewport draws.
                const int width = static_cast<int>(TVPMainWindow->GetWidth());
                const int height = static_cast<int>(TVPMainWindow->GetHeight());
                const auto halfExtent = [](int value) {
                    return (value >= 0 ? value : value + 1) >> 1;
                };
                tTJSVariant window(windowObject, windowObject);
                s_sharedAdaptor->initialize(window, width, height,
                                            halfExtent(width),
                                            halfExtent(height));
            }
            s_sharedAdaptor->setVisible(true);
            return s_sharedAdaptor.get();
        }

    } // namespace

    bool Player::renderViaSharedD3DAdaptor(iTJSDispatch2 *targetLayerObject) {
        if(!targetLayerObject) {
            return false;
        }

        iTJSDispatch2 *resolvedTarget = targetLayerObject;
        tTJSVariant wrapper(targetLayerObject, targetLayerObject);
        if(auto *resolved = render::BitmapOps::resolveLayerDispatch(wrapper)) {
            resolvedTarget = resolved;
        }

        auto *targetLayer =
            render::BitmapOps::resolveNativeLayer(resolvedTarget);
        if(!targetLayer) {
            return false;
        }

        auto *sharedAdaptor = ensureSharedD3DAdaptor(resolvedTarget);
        if(!sharedAdaptor) {
            return false;
        }

        if(!renderToD3DAdaptor(sharedAdaptor)) {
            return false;
        }

        if(sharedAdaptor->getWidth() > 0 && sharedAdaptor->getHeight() > 0) {
            targetLayer->SetSize(sharedAdaptor->getWidth(),
                                 sharedAdaptor->getHeight());
        }
        targetLayer->SetVisible(true);

        tTJSVariant targetVar(resolvedTarget, resolvedTarget);
        tTJSVariant *args[] = { &targetVar };
        if(TJS_FAILED(
               sharedAdaptor->captureCanvas(nullptr, 1, args, nullptr))) {
            return false;
        }

        targetLayer->Update(false);
        _runtime->lastCanvas = tTJSVariant(resolvedTarget, resolvedTarget);
        return true;
    }

    bool Player::renderToD3DAdaptor(
        D3DAdaptor *adaptor, const std::array<double, 6> *targetAffine) {
        if(!adaptor || adaptor->getWidth() <= 0 || adaptor->getHeight() <= 0) {
            return false;
        }

        // Guard against recursion because D3D capture can re-enter drawCompat.
        static bool s_inRenderToD3D = false;
        if(s_inRenderToD3D) {
            return false;
        }
        s_inRenderToD3D = true;
        struct RecursionGuard {
            ~RecursionGuard() { s_inRenderToD3D = false; }
        } guard;

        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            return false;
        }
        const auto motionPath = _runtime->activeMotion->path;
        detail::logoChainTraceLogf(
            motionPath, "draw.d3d", "renderToD3DAdaptor", _clampedEvalTime,
            "adaptorSize={}x{}", adaptor->getWidth(), adaptor->getHeight());

        auto target = render::RenderTarget::makeD3D(
            adaptor, &_runtime->internalRenderLayer);
        if(target.shouldSkipRender()) {
            return true;
        }

        // Keep the device transform out of the script-visible hit-test space.
        auto &affine = _runtime->drawAffineMatrix;
        struct RestoreAffine {
            std::array<double, 6> &affine;
            const std::array<double, 6> saved;
            bool &haveDrawBounds;
            bool active;
            ~RestoreAffine() {
                if(active) {
                    affine = saved;
                    haveDrawBounds = false;
                }
            }
        } restore{ affine, affine, _runtime->hasLastPreparedDrawBounds,
                   targetAffine != nullptr };
        if(targetAffine) {
            const auto &[a, b, c, d, x, y] = *targetAffine;
            const auto &[pa, pb, pc, pd, px, py] = restore.saved;
            // The camera offset is in layer space. The builder adds it after
            // this affine, so remove that addition from the translation.
            const double layerX = px + _cameraOffsetX;
            const double layerY = py + _cameraOffsetY;
            affine = {
                a * pa + c * pb, b * pa + d * pb,
                a * pc + c * pd, b * pc + d * pd,
                a * layerX + c * layerY + x - _cameraOffsetX,
                b * layerX + d * layerY + y - _cameraOffsetY
            };
        }

        render::Viewport viewport;
        viewport.canvasWidth = adaptor->getWidth();
        viewport.canvasHeight = adaptor->getHeight();
        viewport.sourceMode = render::isSoftwareRenderActive()
            ? render::SourceMode::Bitmap
            : render::SourceMode::Texture;
        viewport.clearEnabled = _clearEnabled;
        viewport.clearColor = 0x00000000u;

        using yoghourt_telemetry::motion_frame::Scope;
        const auto graph = [&] {
            const Scope scope("draw.build");
            return render::RenderGraphBuilder{}.build(*this, viewport);
        }();
        const Scope scope("draw.execute");
        return _runtime->renderExecutor.render(graph, target);
    }

} // namespace motion
