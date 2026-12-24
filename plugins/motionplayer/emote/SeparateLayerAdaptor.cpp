#include "SeparateLayerAdaptor.h"

#include "LayerIntf.h"
#include "ncbind.hpp"
#include "../render/RenderOps.h"

#include <utility>

namespace {

    using motion::render::BitmapOps::createLayerObject;
    using motion::render::BitmapOps::resolveLayerDispatch;

    void invalidateObjectVariant(tTJSVariant &value) {
        if(value.Type() == tvtObject && value.AsObjectNoAddRef()) {
            auto closure = value.AsObjectClosureNoAddRef();
            if(closure.Object) {
                closure.Invalidate(0, nullptr, nullptr, nullptr);
            }
        }
        value.Clear();
    }

    tTJSVariant resolveSeparateLayerOwner(const tTJSVariant &targetLayer) {
        tTJSVariant targetCopy(targetLayer);
        tTJSVariant owner;
        if(targetCopy.Type() != tvtObject || !targetCopy.AsObjectNoAddRef()) {
            return owner;
        }

        iTJSDispatch2 *targetObject = targetCopy.AsObjectNoAddRef();
        targetObject->PropGet(0, TJS_W("window"), nullptr, &owner,
                              targetObject);
        return owner;
    }

    iTJSDispatch2 *resolveAssignableLayer(const tTJSVariant &value) {
        if(value.Type() != tvtObject || !value.AsObjectNoAddRef()) {
            return nullptr;
        }

        if(auto *adaptor = ncbInstanceAdaptor<motion::SeparateLayerAdaptor>::
               GetNativeInstance(value.AsObjectNoAddRef(), false)) {
            if(auto *privateTarget = adaptor->getPrivateRenderTargetObject()) {
                return privateTarget;
            }
            if(auto *target = resolveLayerDispatch(adaptor->getTargetLayer())) {
                return target;
            }
            return adaptor->getOwner();
        }

        return resolveLayerDispatch(value);
    }

    bool getIntegerProperty(iTJSDispatch2 *object, const tjs_char *name,
                            tjs_int &out) {
        out = 0;
        if(!object) {
            return false;
        }
        tTJSVariant value;
        const tjs_error hr =
            object->PropGet(TJS_MEMBERMUSTEXIST, name, nullptr, &value, object);
        if(TJS_FAILED(hr)) {
            return false;
        }
        out = static_cast<tjs_int>(value.AsInteger());
        return true;
    }

    void setIntegerProperty(iTJSDispatch2 *object, const tjs_char *name,
                            tjs_int value) {
        if(!object) {
            return;
        }
        tTJSVariant variant(value);
        object->PropSet(TJS_MEMBERENSURE, name, nullptr, &variant, object);
    }

    void callSetSize(iTJSDispatch2 *object, tjs_int width, tjs_int height) {
        if(!object) {
            return;
        }
        tTJSVariant widthVar(width);
        tTJSVariant heightVar(height);
        tTJSVariant *args[] = { &widthVar, &heightVar };
        object->FuncCall(0, TJS_W("setSize"), nullptr, nullptr, 2, args,
                         object);
    }

    void callAssignImages(iTJSDispatch2 *target,
                          const tTJSVariant &sourceVariant) {
        if(!target) {
            return;
        }
        tTJSVariant sourceArg(sourceVariant);
        tTJSVariant *args[] = { &sourceArg };
        target->FuncCall(0, TJS_W("assignImages"), nullptr, nullptr, 1, args,
                         target);
    }

    iTJSDispatch2 *createLayerNodeObject(iTJSDispatch2 *ownerObject,
                                         const tTJSVariant &targetLayer) {
        if(!ownerObject) {
            return nullptr;
        }
        iTJSDispatch2 *parentObject = targetLayer.Type() == tvtObject
            ? targetLayer.AsObjectNoAddRef()
            : nullptr;
        return createLayerObject(ownerObject, parentObject);
    }

} // namespace

namespace motion {

    SlaLayerPayload SlaLayerPayload::fromLayerVariant(const tTJSVariant &layer,
                                                      tjs_uint32 ordinal) {
        SlaLayerPayload payload;
        payload.layerVariant = layer;
        payload.flags = static_cast<tjs_int>(ordinal);
        if(auto *object = resolveAssignableLayer(layer)) {
            tjs_int value = 0;
            if(getIntegerProperty(object, TJS_W("type"), value)) {
                payload.type = value;
            }
            if(getIntegerProperty(object, TJS_W("visible"), value)) {
                payload.visible = value != 0;
            }
            if(getIntegerProperty(object, TJS_W("left"), value)) {
                payload.affine[0] = static_cast<float>(value);
            }
            if(getIntegerProperty(object, TJS_W("top"), value)) {
                payload.affine[1] = static_cast<float>(value);
            }
            if(getIntegerProperty(object, TJS_W("width"), value)) {
                payload.affine[2] = static_cast<float>(value);
            }
            if(getIntegerProperty(object, TJS_W("height"), value)) {
                payload.affine[3] = static_cast<float>(value);
            }
        }
        return payload;
    }

    bool SlaLayerPayload::compatibleWith(const SlaLayerPayload &other) const {
        return type == other.type && visible == other.visible &&
            key == other.key && flags == other.flags &&
            affine == other.affine && vertices == other.vertices &&
            uvs == other.uvs && color == other.color && origin == other.origin;
    }

    SlaOrderedLayerMap::~SlaOrderedLayerMap() { clear(false); }

    SlaLayerNode &SlaOrderedLayerMap::ensure(tjs_uint32 ordinal) {
        auto [it, inserted] = _nodes.try_emplace(ordinal);
        if(inserted) {
            it->second.ordinal = ordinal;
        }
        return it->second;
    }

    void SlaOrderedLayerMap::erase(iterator it) {
        if(it != _nodes.end()) {
            _nodes.erase(it);
        }
    }

    void SlaOrderedLayerMap::clear(bool invalidateObjects) {
        for(auto &entry : _nodes) {
            if(invalidateObjects) {
                invalidateObjectVariant(entry.second.payload.layerVariant);
            } else {
                entry.second.payload.layerVariant.Clear();
            }
        }
        _nodes.clear();
    }

    void SlaOrderedLayerMap::swapWith(SlaOrderedLayerMap &other) {
        if(this == &other) {
            return;
        }
        _nodes.swap(other._nodes);
    }

    SeparateLayerAdaptor::SeparateLayerAdaptor(tTJSVariant targetLayer) :
        _owner(resolveSeparateLayerOwner(targetLayer)),
        _targetLayer(targetLayer) {}

    SeparateLayerAdaptor::~SeparateLayerAdaptor() {
        clearPrivateRenderState();
        clearNativeListsForDtor();
        _privateTarget.Clear();
        _targetLayer.Clear();
        _owner.Clear();
    }

    tTJSVariant SeparateLayerAdaptor::getPrivateRenderTarget() const {
        return _privateTarget;
    }

    iTJSDispatch2 *SeparateLayerAdaptor::getPrivateRenderTargetObject() const {
        return _privateTarget.Type() == tvtObject
            ? _privateTarget.AsObjectNoAddRef()
            : nullptr;
    }

    void SeparateLayerAdaptor::trackManagedTarget(const tTJSVariant &target,
                                                  tjs_uint32 ordinal) {
        if(target.Type() != tvtObject || !target.AsObjectNoAddRef()) {
            return;
        }
        auto &node = _managedTargets.ensure(ordinal);
        node.payload = SlaLayerPayload::fromLayerVariant(target, ordinal);
    }

    void SeparateLayerAdaptor::clearPrivateRenderState() {
        // Invalidate the private host Layer when present, then clear managed targets.
        if(_privateTarget.Type() == tvtObject) {
            invalidateObjectVariant(_privateTarget);
        } else {
            _privateTarget.Clear();
        }
        _managedTargets.clear(true);
    }

    void SeparateLayerAdaptor::clearNativeListsForDtor() {
        _assignTargets.clear(false);
    }

    void SeparateLayerAdaptor::clear() { clearPrivateRenderState(); }

    void SeparateLayerAdaptor::beginRenderPass() {
        _managedTargets.swapWith(_assignTargets);
        _managedTargets.clear(true);
        _assignSequence = 0;
    }

    tTJSVariant SeparateLayerAdaptor::resolveRenderLayerNode(
        tjs_uint32 ordinal, const SlaLayerPayload &sourcePayload,
        iTJSDispatch2 *objthis, bool &createdOrChanged) {
        return resolveLayerNode(ordinal, sourcePayload, objthis,
                                createdOrChanged);
    }

    void SeparateLayerAdaptor::endRenderPass() { _assignTargets.clear(true); }

    tjs_error SeparateLayerAdaptor::getLayerTreeOwnerInterfaceCompat(
        tTJSVariant *result, tjs_int, tTJSVariant **, iTJSDispatch2 *objthis) {
        if(result) {
            result->Clear();
        }

        auto *nativeInstance =
            ncbInstanceAdaptor<SeparateLayerAdaptor>::GetNativeInstance(objthis,
                                                                        true);
        if(!nativeInstance || !result) {
            return nativeInstance ? TJS_S_OK : TJS_E_INVALIDOBJECT;
        }

        const tTJSVariant &owner = nativeInstance->getOwnerVariant();
        if(owner.Type() != tvtObject || !owner.AsObjectNoAddRef()) {
            return TJS_S_OK;
        }

        auto ownerClosure = owner.AsObjectClosureNoAddRef();
        if(!ownerClosure.Object) {
            return TJS_S_OK;
        }

        iTJSDispatch2 *ownerObjThis =
            ownerClosure.ObjThis ? ownerClosure.ObjThis : ownerClosure.Object;
        return ownerClosure.Object->PropGet(0, TJS_W("layerTreeOwnerInterface"),
                                            nullptr, result, ownerObjThis);
    }

    tTJSVariant SeparateLayerAdaptor::resolveLayerNode(
        tjs_uint32 ordinal, const SlaLayerPayload &sourcePayload,
        iTJSDispatch2 *objthis, bool &createdOrChanged) {
        createdOrChanged = true;
        const tjs_int sequence = _assignSequence;
        ++_assignSequence;

        auto &active = _managedTargets.ensure(ordinal);

        auto retired = _assignTargets.find(ordinal);
        if(retired != _assignTargets.end()) {
            // Reuse the previous layer when all raster inputs match.
            createdOrChanged =
                !sourcePayload.compatibleWith(retired->second.payload);
            auto reusedLayer = retired->second.payload.layerVariant;
            active.hasLastAbsolute = retired->second.hasLastAbsolute;
            active.lastAbsolute = retired->second.lastAbsolute;
            _assignTargets.erase(retired);
            active.payload = sourcePayload;
            active.payload.layerVariant = reusedLayer;
        } else {
            active.payload = sourcePayload;
            active.payload.layerVariant.Clear();
        }

        if(active.payload.layerVariant.Type() != tvtObject ||
           !active.payload.layerVariant.AsObjectNoAddRef()) {
            createdOrChanged = true;
            if(iTJSDispatch2 *created =
                   createLayerNodeObject(objthis, _targetLayer)) {
                active.payload.layerVariant = tTJSVariant(created, created);
                created->Release();
            }
        }

        if(iTJSDispatch2 *object =
               resolveAssignableLayer(active.payload.layerVariant)) {
            // Write absolute only when the order slot changes to avoid
            // invalidating the parent exposed region on steady frames.
            const tjs_int targetAbsolute =
                static_cast<tjs_int>(_absolute + sequence);
            if(createdOrChanged || !active.hasLastAbsolute ||
               active.lastAbsolute != targetAbsolute) {
                setIntegerProperty(object, TJS_W("absolute"), targetAbsolute);
                active.hasLastAbsolute = true;
                active.lastAbsolute = targetAbsolute;
            }
            if(createdOrChanged) {
                setIntegerProperty(object, TJS_W("hitThreshold"), 256);
            }
        }

        return active.payload.layerVariant;
    }

    tjs_error SeparateLayerAdaptor::assignFromAdaptor(
        const SeparateLayerAdaptor &source, iTJSDispatch2 *objthis) {
        _managedTargets.swapWith(_assignTargets);
        _managedTargets.clear(true);
        _assignSequence = 0;

        for(const auto &entry : source._managedTargets) {
            const tjs_uint32 ordinal = entry.first;
            const auto &sourcePayload = entry.second.payload;
            const tTJSVariant &sourceVariant = sourcePayload.layerVariant;
            iTJSDispatch2 *sourceLayerObject =
                resolveAssignableLayer(sourceVariant);
            if(!sourceLayerObject) {
                continue;
            }

            bool createdOrChanged = false;
            tTJSVariant targetVariant = resolveLayerNode(
                ordinal, sourcePayload, objthis, createdOrChanged);
            (void)createdOrChanged;
            iTJSDispatch2 *targetLayerObject =
                resolveAssignableLayer(targetVariant);
            if(!targetLayerObject) {
                continue;
            }

            callAssignImages(targetLayerObject, sourceVariant);

            tjs_int width = 0;
            tjs_int height = 0;
            getIntegerProperty(sourceLayerObject, TJS_W("width"), width);
            getIntegerProperty(sourceLayerObject, TJS_W("height"), height);
            callSetSize(targetLayerObject, width, height);

            tjs_int absolute = 0;
            tjs_int visible = 0;
            tjs_int opacity = 0;
            tjs_int type = 0;
            tjs_int left = 0;
            tjs_int top = 0;
            getIntegerProperty(sourceLayerObject, TJS_W("absolute"), absolute);
            getIntegerProperty(sourceLayerObject, TJS_W("visible"), visible);
            getIntegerProperty(sourceLayerObject, TJS_W("opacity"), opacity);
            getIntegerProperty(sourceLayerObject, TJS_W("type"), type);
            getIntegerProperty(sourceLayerObject, TJS_W("left"), left);
            getIntegerProperty(sourceLayerObject, TJS_W("top"), top);

            (void)absolute;
            setIntegerProperty(targetLayerObject, TJS_W("visible"), visible);
            setIntegerProperty(targetLayerObject, TJS_W("opacity"), opacity);
            setIntegerProperty(targetLayerObject, TJS_W("type"), type);
            setIntegerProperty(targetLayerObject, TJS_W("left"), left);
            setIntegerProperty(targetLayerObject, TJS_W("top"), top);
        }

        _assignTargets.clear(true);
        return TJS_S_OK;
    }

    tjs_error SeparateLayerAdaptor::assignCompat(tTJSVariant *result,
                                                 tjs_int numparams,
                                                 tTJSVariant **param,
                                                 iTJSDispatch2 *objthis) {
        if(result) {
            result->Clear();
        }

        auto *nativeInstance =
            ncbInstanceAdaptor<SeparateLayerAdaptor>::GetNativeInstance(objthis,
                                                                        true);
        if(!nativeInstance) {
            return TJS_E_INVALIDOBJECT;
        }

        SeparateLayerAdaptor *sourceAdaptor = nullptr;
        if(numparams > 0 && param && param[0] &&
           param[0]->Type() == tvtObject && param[0]->AsObjectNoAddRef()) {
            sourceAdaptor =
                ncbInstanceAdaptor<SeparateLayerAdaptor>::GetNativeInstance(
                    param[0]->AsObjectNoAddRef(), false);
        }

        if(sourceAdaptor) {
            return nativeInstance->assignFromAdaptor(*sourceAdaptor, objthis);
        }

        return TJS_S_OK;
    }

} // namespace motion
