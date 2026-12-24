// PlayerResource.cpp — Resource management: unload, findMotion, layerId
#include "PlayerInternal.h"
#include "../psb/SourceCache.h"

using namespace motion::internal;

namespace motion {

    // --- Resource management ---
    void Player::unload(ttstr name) {
        const auto key = detail::narrow(name);
        if(key.empty()) {
            return;
        }

        for(auto it = _runtime->motionsByKey.begin();
            it != _runtime->motionsByKey.end();) {
            if(it->first == key || it->second->path == key) {
                if(sameMotionSnapshot(_runtime->activeMotion, it->second)) {
                    ++_runtime->motionGeneration;
                    _runtime->activeMotion.reset();
                    _runtime->variables.unbindMotion();
                    _runtime->activeMotionHasPrivateComposition = false;
                    _runtime->hasLastPreparedDrawBounds = false;
                    _controllerState.reset();
                    _progressTransactionOpen = false;
                    _progressTransactionDt = 0.0;
                    _runtime->timelines.clear();
                    _runtime->playingTimelineLabels.clear();
                }
                it = _runtime->motionsByKey.erase(it);
            } else {
                ++it;
            }
        }

        if(_runtime->sourceCacheNative) {
            _runtime->sourceCacheNative->eraseSource(name);
        }
    }

    void Player::unloadAll() {
        _runtime->motionsByKey.clear();
        if(_runtime->sourceCacheNative) {
            _runtime->sourceCacheNative->clearCache();
        }
        ++_runtime->motionGeneration;
        _runtime->activeMotion.reset();
        _runtime->activeMotionHasPrivateComposition = false;
        _runtime->hasLastPreparedDrawBounds = false;
        _controllerState.reset();
        _progressTransactionOpen = false;
        _progressTransactionDt = 0.0;
        _runtime->timelines.clear();
        _runtime->playingTimelineLabels.clear();
        _runtime->layerIdsByName.clear();
        _runtime->layerNamesById.clear();
        _resourceManagerNative.clearCache();
        _runtime->lastCanvas.Clear();
        _runtime->lastViewParam.Clear();
        _runtime->drawAffineMatrix = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
        _hasLastGoodBounds = false;
        _boundsMinX = 0.0;
        _boundsMinY = 0.0;
        _boundsMaxX = 0.0;
        _boundsMaxY = 0.0;
        _variableKeys.Clear();
        _runtime->variables.clear();
        _motionKey.Clear();
    }

    bool Player::isExistMotion(ttstr name) {
        return static_cast<bool>(
            resolveMotion(*_runtime, name, &_resourceManagerNative));
    }

    tTJSVariant Player::findMotion(ttstr name) {
        const auto snapshot =
            resolveMotion(*_runtime, name, &_resourceManagerNative);
        if(!snapshot) {
            return {};
        }

        activateMotion(*_runtime, snapshot);
        _motionKey = name;
        syncVariableKeysFromActiveMotion();
        return snapshot->moduleValue;
    }

    tjs_int Player::requireLayerId(ttstr name) {
        const auto key = detail::narrow(name);
        if(_runtime) {
            if(const auto *node = _runtime->findNode(key);
               node && node->layerId1 != 0) {
                return node->layerId1;
            }
        }
        return _resourceManagerNative.requireLayerIdForName(name);
    }

    void Player::releaseLayerId(tjs_int id) {
        _resourceManagerNative.releaseLayerId(id);
    }


} // namespace motion
