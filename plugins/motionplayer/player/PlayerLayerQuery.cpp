// PlayerLayerQuery.cpp — viewport, layer query, hit-test, selector, misc
#include "PlayerInternal.h"
#include "../emote/HitTestInternal.h"
#include "../psb/SourceCache.h"
#include "ncbind.hpp"

#include <algorithm>

using namespace motion::internal;

namespace {
    tTJSVariant
    buildLayerGetterVariant(motion::Player &player,
                            const motion::detail::MotionNode &node) {
        using LayerGetterAdaptor = ncbInstanceAdaptor<motion::LayerGetter>;

        auto *getter = new motion::LayerGetter();
        getter->setType(node.nodeType);
        getter->setLabel(motion::detail::widen(node.layerName));
        getter->setVisible(node.accumulated.visible);
        getter->setBranchVisible(node.accumulated.active);
        getter->setLayerVisible(node.drawFlag);
        getter->setX(node.accumulated.posX);
        getter->setY(node.accumulated.posY);
        getter->setFlipX(node.accumulated.flipX);
        getter->setFlipY(node.accumulated.flipY);
        getter->setZoomX(node.accumulated.scaleX);
        getter->setZoomY(node.accumulated.scaleY);
        getter->setAngleRad(node.accumulated.angle);
        getter->setAngleDeg(node.accumulated.angle * 180.0 /
                            3.14159265358979323846);
        getter->setSlantX(node.accumulated.slantX);
        getter->setSlantY(node.accumulated.slantY);
        getter->setOriginX(node.originX);
        getter->setOriginY(node.originY);
        getter->setOpacity(node.accumulated.opacity);
        getter->setMtx(motion::detail::makeArray({
            tTJSVariant(node.accumulated.m11),
            tTJSVariant(node.accumulated.m12),
            tTJSVariant(node.accumulated.m21),
            tTJSVariant(node.accumulated.m22),
            tTJSVariant(node.accumulated.posX),
            tTJSVariant(node.accumulated.posY),
        }));
        getter->setVtx(motion::detail::makeArray({
            tTJSVariant(node.vertices[0]),
            tTJSVariant(node.vertices[1]),
            tTJSVariant(node.vertices[2]),
            tTJSVariant(node.vertices[3]),
            tTJSVariant(node.vertices[4]),
            tTJSVariant(node.vertices[5]),
            tTJSVariant(node.vertices[6]),
            tTJSVariant(node.vertices[7]),
        }));
        getter->setColor(motion::detail::makeArray({
            tTJSVariant(static_cast<tjs_int>(node.colorBytes[0])),
            tTJSVariant(static_cast<tjs_int>(node.colorBytes[1])),
            tTJSVariant(static_cast<tjs_int>(node.colorBytes[2])),
            tTJSVariant(static_cast<tjs_int>(node.colorBytes[3])),
        }));
        if(node.nodeType == 3) {
            getter->setMotion(node.getChildPlayerVariant());
        } else if(node.nodeType == 4) {
            getter->setParticle(node.getParticleArrayVariant());
        }

        if(auto *dispatch = LayerGetterAdaptor::CreateAdaptor(getter)) {
            tTJSVariant result(dispatch, dispatch);
            dispatch->Release();
            return result;
        }
        delete getter;
        return {};
    }

} // anonymous namespace

namespace motion {
    // --- Viewport/display ---
    void Player::setFlip(bool v) { _runtime->flip = v; }

    void Player::setOpacity(double v) { _runtime->opacity = v; }

    void Player::setVisible(bool v) { _runtime->visible = v; }

    void Player::setSlant(double v) { _runtime->slant = v; }

    void Player::setZoom(double v) { _runtime->zoom = v; }

    tTJSVariant Player::getLayerNames() {
        // Emit unique keys from the sorted label index (last-wins during build).
        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion || !_runtime->nodeMotion ||
           !_runtime->nodeClip) {
            return detail::makeArray({});
        }
        const auto &motion = *_runtime->nodeMotion;
        const auto entries = motion.clipNodeIndex(*_runtime->nodeClip);
        std::vector<tTJSVariant> items;
        items.reserve(entries.size());
        for(const auto &entry : entries) {
            items.emplace_back(detail::widen(motion.string(entry.label)));
        }
        return detail::makeArray(items);
    }

    void Player::releaseSyncWait() {
        _syncWaiting = false;
        _syncActive = false;
    }

    void Player::calcViewParam() {
        _runtime->lastViewParam = detail::makeDictionary({
            { "flip", _runtime->flip },
            { "opacity", _runtime->opacity },
            { "visible", _runtime->visible },
            { "slant", _runtime->slant },
            { "zoom", _runtime->zoom },
            { "zFactor", _zFactor },
            { "colorWeight", getColorWeight() },
        });
    }

    tTJSVariant Player::getLayerMotion(ttstr name) {
        ensureMotionLoaded();
        if(!_runtime || !_runtime->nodeMotion || !_runtime->nodeClip) {
            return {};
        }
        const auto *node = _runtime->findNode(detail::narrow(name));
        if(!node) {
            return {};
        }
        const auto index = static_cast<std::size_t>(node->index);
        const std::string clipLabel(
            _runtime->nodeMotion->string(_runtime->nodeClip->label));

        if(_runtime->scriptLayers) {
            const auto &layers = _runtime->scriptLayers->clips;
            if(const auto clip = layers.find(clipLabel); clip != layers.end()) {
                return index < clip->second.size()
                    ? clip->second[index].toTJSVal()
                    : tTJSVariant{};
            }
        }

        const auto document =
            _runtime->activeMotion ? _runtime->activeMotion->document : nullptr;
        if(!document) {
            return {};
        }

        if(_runtime->lazyScriptDocument != document) {
            _runtime->lazyScriptLayers.clear();
            _runtime->lazyScriptDocument = document;
        }
        auto [it, inserted] =
            _runtime->lazyScriptLayers.try_emplace(clipLabel);
        if(inserted) {
            it->second =
                detail::collectClipScriptLayers(document->root(), clipLabel);
        }
        if(index >= it->second.size()) {
            return {};
        }
        return it->second[index].toTJSVal();
    }

    tTJSVariant Player::getLayerGetter(ttstr name) {
        ensureMotionLoaded();
        if(!_runtime) {
            return {};
        }
        const auto *node = _runtime->findNode(detail::narrow(name));
        return node ? buildLayerGetterVariant(*this, *node) : tTJSVariant{};
    }

    tTJSVariant Player::getLayerGetterList() {
        // Walk the node deque in nodeIndex order and emit one getter per non-root
        // node without collapsing duplicate labels.
        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            return detail::makeArray({});
        }

        std::vector<tTJSVariant> items;
        items.reserve(_runtime->nodes.size());
        for(size_t i = 1; i < _runtime->nodes.size(); ++i) {
            const auto &node = _runtime->nodes[i];
            auto getter = buildLayerGetterVariant(*this, node);
            if(getter.Type() != tvtVoid) {
                items.push_back(std::move(getter));
            }
        }
        return detail::makeArray(items);
    }


    void Player::setStereovisionCameraPosition(double x, double y, double z) {
        iTJSDispatch2 *array = TJSCreateArrayObject();
        tTJSVariant vx = x;
        tTJSVariant vy = y;
        tTJSVariant vz = z;
        static tjs_uint addHint = 0;
        tTJSVariant *argsX[] = { &vx };
        tTJSVariant *argsY[] = { &vy };
        tTJSVariant *argsZ[] = { &vz };
        array->FuncCall(0, TJS_W("add"), &addHint, nullptr, 1, argsX, array);
        array->FuncCall(0, TJS_W("add"), &addHint, nullptr, 1, argsY, array);
        array->FuncCall(0, TJS_W("add"), &addHint, nullptr, 1, argsZ, array);
        _cameraPosition = tTJSVariant(array, array);
        array->Release();
    }


    bool Player::screenPointToLocal(double x, double y, double &localX,
                                    double &localY) const {
        if(!_runtime) {
            return false;
        }
        // RenderGraphBuilder adds cameraOffset after drawAffineMatrix, so
        // subtract it before inverting the affine transform.
        return detail::inverseAffinePoint(_runtime->drawAffineMatrix,
                                          x - _cameraOffsetX,
                                          y - _cameraOffsetY, localX, localY);
    }

    bool Player::hitTestLayer(ttstr name, double x, double y) {
        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            return false;
        }

        const auto key = detail::narrow(name);
        if(key.empty()) {
            return false;
        }

        auto findNodeRecursive =
            [&](auto &&self, Player *player) -> const detail::MotionNode * {
            if(!player || !player->_runtime) {
                return nullptr;
            }

            if(const auto *node = player->_runtime->findNode(key)) {
                return node;
            }

            for(auto &node : player->_runtime->nodes) {
                if(node.nodeType == 3) {
                    if(auto *child = node.getChildPlayer()) {
                        if(const auto *found = self(self, child)) {
                            return found;
                        }
                    }
                } else if(node.nodeType == 4) {
                    const int particleCount = node.getParticleCount();
                    for(int i = 0; i < particleCount; ++i) {
                        if(auto *child = node.getParticleChild(i)) {
                            if(const auto *found = self(self, child)) {
                                return found;
                            }
                        }
                    }
                }
            }

            return nullptr;
        };

        if(const auto *node = findNodeRecursive(findNodeRecursive, this)) {
            // node.bounds/vertices stay local; calcBounds never applies
            // drawAffineMatrix, but the incoming point is in draw space.
            double localX = 0.0;
            double localY = 0.0;
            if(!screenPointToLocal(x, y, localX, localY)) {
                return false;
            }
            motion::detail::HitData hit{};
            hit.type = node->shapeGeomType;
            for(size_t i = 0;
                i < std::size(node->shapeVertices) && i < hit.values.size();
                ++i) {
                hit.values[i] = node->shapeVertices[i];
            }
            if(!motion::detail::hitDataIsDegenerate(hit) &&
               motion::detail::hitTestHitData(hit, localX, localY)) {
                return true;
            }
            if(motion::detail::pointInAabb(
                   localX, localY, static_cast<double>(node->bounds[0]),
                   static_cast<double>(node->bounds[1]),
                   static_cast<double>(node->bounds[2]),
                   static_cast<double>(node->bounds[3]))) {
                return true;
            }
            double minX = node->vertices[0];
            double minY = node->vertices[1];
            double maxX = minX;
            double maxY = minY;
            for(int vi = 1; vi < 4; ++vi) {
                minX = std::min(minX,
                                static_cast<double>(node->vertices[vi * 2]));
                minY = std::min(
                    minY, static_cast<double>(node->vertices[vi * 2 + 1]));
                maxX = std::max(maxX,
                                static_cast<double>(node->vertices[vi * 2]));
                maxY = std::max(
                    maxY, static_cast<double>(node->vertices[vi * 2 + 1]));
            }
            return motion::detail::pointInAabb(localX, localY, minX, minY,
                                               maxX, maxY);
        }
        return false;
    }

    bool Player::getValidBounds(double &minX, double &minY, double &maxX,
                                double &maxY) const {
        if(detail::boundsAreUsable(_boundsMinX, _boundsMinY, _boundsMaxX,
                                   _boundsMaxY)) {
            minX = _boundsMinX;
            minY = _boundsMinY;
            maxX = _boundsMaxX;
            maxY = _boundsMaxY;
            return true;
        }
        if(_hasLastGoodBounds &&
           detail::boundsAreUsable(_lastGoodBoundsMinX, _lastGoodBoundsMinY,
                                   _lastGoodBoundsMaxX, _lastGoodBoundsMaxY)) {
            minX = _lastGoodBoundsMinX;
            minY = _lastGoodBoundsMinY;
            maxX = _lastGoodBoundsMaxX;
            maxY = _lastGoodBoundsMaxY;
            return true;
        }
        return false;
    }

    bool Player::hitTestBounds(double x, double y) {
        ensureMotionLoaded();
        if(!_runtime || !_runtime->activeMotion) {
            return false;
        }
        if(_runtime->hasLastPreparedDrawBounds) {
            const auto &bounds = _runtime->lastPreparedDrawBounds;
            return detail::pointInAabb(x, y, bounds[0], bounds[1], bounds[2],
                                       bounds[3]);
        }
        if(!_runtime->nodes.empty()) {
            updateLayers();
            calcBounds();
        }
        double minX = 0.0;
        double minY = 0.0;
        double maxX = 0.0;
        double maxY = 0.0;
        if(!getValidBounds(minX, minY, maxX, maxY)) {
            return false;
        }
        // getValidBounds reports calcBounds output, which is local space.
        double localX = 0.0;
        double localY = 0.0;
        if(!screenPointToLocal(x, y, localX, localY)) {
            return false;
        }
        return detail::pointInAabb(localX, localY, minX, minY, maxX, maxY);
    }


    // --- Selector ---
    bool Player::isSelectorTarget(ttstr name) {
        // Selector-target membership comes from the `selectorControl` registry
        // populated from the PSB `selectorControl` array. It is independent of
        // layer-tree membership.
        if(!_runtime->activeMotion) {
            return false;
        }
        const auto key = detail::narrow(name);
        const auto *variable =
            _runtime->activeMotion->compiled->findVariable(key);
        return variable && variable->selectorIndex != detail::kInvalidIndex &&
            _runtime->disabledSelectorTargets.find(key) ==
            _runtime->disabledSelectorTargets.end();
    }

    void Player::deactivateSelectorTarget(ttstr name) {
        _runtime->disabledSelectorTargets[detail::narrow(name)] = true;
    }

    // --- Misc ---
    tTJSVariant Player::getCommandList() {
        if(!_runtime->activeMotion) {
            return detail::makeArray({});
        }
        return detail::makeArray(
            detail::stringsToVariants(activeSourceCandidates()));
    }

    bool Player::getD3DAvailable() { return true; }

    void Player::doAlphaMaskOperation() {}

    tTJSVariant Player::motionList() {
        std::vector<std::string> paths;
        std::unordered_set<std::string> seen;
        for(const auto &[_, snapshot] : _runtime->motionsByKey) {
            if(snapshot && seen.insert(snapshot->path).second) {
                paths.push_back(snapshot->path);
            }
        }
        return detail::makeArray(detail::stringsToVariants(paths));
    }

    void Player::emoteEdit(tTJSVariant args) {
        _directEdit = true;
        _tags = args;
    }

} // namespace motion
