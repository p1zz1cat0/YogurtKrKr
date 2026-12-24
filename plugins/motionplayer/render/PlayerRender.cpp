// Player render state, source cache entry points, and no-arg draw pass.
#include "../player/PlayerInternal.h"
#include "../psb/SourceCache.h"
#include "RenderGraphBuilder.h"

#include <cstdint>

namespace motion {

    void Player::setClearColor(tjs_int color) { _runtime->clearColor = color; }

    void Player::setResizable(bool v) { _runtime->resizable = v; }

    void Player::removeAllTextures() {
        if(_runtime && _runtime->sourceCacheNative) {
            _runtime->sourceCacheNative->clearCache();
        }
    }

    void Player::removeAllBg() { _runtime->backgrounds.clear(); }

    void Player::removeAllCaption() { _runtime->captions.clear(); }

    void Player::registerBg(tTJSVariant bg) {
        _runtime->backgrounds.push_back(bg);
    }

    void Player::registerCaption(tTJSVariant caption) {
        _runtime->captions.push_back(caption);
    }

    void Player::unloadUnusedTextures() {}

    tjs_int Player::alphaOpAdd() { return ++_runtime->alphaOpCounter; }

    tTJSVariant Player::captureCanvas() {
        if(_runtime->lastCanvas.Type() == tvtVoid) {
            draw();
        }
        return _runtime->lastCanvas;
    }

    tTJSVariant Player::findSource(ttstr name) {
        if(!_runtime || !_runtime->sourceCacheNative) {
            return {};
        }
        return _runtime->sourceCacheNative->findSource(std::move(name));
    }

    void Player::loadSource(ttstr name) {
        if(_runtime && _runtime->sourceCacheNative) {
            _runtime->sourceCacheNative->loadSourceByName(name, {});
        }
    }

    void Player::clearCache() {
        if(_runtime) {
            if(_runtime->sourceCacheNative) {
                _runtime->sourceCacheNative->clearCache();
            }
            _runtime->renderExecutor.clearCache();
            _runtime->lastCanvas.Clear();
        }
    }

    void Player::setSize(tjs_int w, tjs_int h) {
        _runtime->width = w;
        _runtime->height = h;
    }

    void Player::copyRect(tTJSVariant) {}

    void Player::adjustGamma(tTJSVariant) {}

    void Player::draw() {
        // Run a lightweight prepare pass that refreshes draw-space bounds.
        // Script draw(target) calls route through drawCompat instead.
        if(!_runtime || !_runtime->visible) {
            if(_runtime) {
                _runtime->lastCanvas.Clear();
            }
            return;
        }

        ensureMotionLoaded();
        calcViewParam();
        if(!_runtime->activeMotion) {
            return;
        }

        render::Viewport viewport;
        viewport.canvasWidth = _runtime->width > 0
            ? static_cast<std::int32_t>(_runtime->width)
            : static_cast<std::int32_t>(
                  _runtime->activeMotion->compiled->screenSize().width);
        viewport.canvasHeight = _runtime->height > 0
            ? static_cast<std::int32_t>(_runtime->height)
            : static_cast<std::int32_t>(
                  _runtime->activeMotion->compiled->screenSize().height);
        viewport.sourceMode = render::isSoftwareRenderActive()
            ? render::SourceMode::Bitmap
            : render::SourceMode::Texture;
        viewport.clearEnabled = _clearEnabled;
        viewport.clearColor = 0x00000000u;

        render::RenderGraphBuilder{}.build(*this, viewport);
    }

} // namespace motion
