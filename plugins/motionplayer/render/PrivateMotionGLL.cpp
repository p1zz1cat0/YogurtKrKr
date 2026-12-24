#include "PrivateMotionGLL.h"

#include "LayerBitmapIntf.h"
#include "LayerIntf.h"
#include "MsgIntf.h"
#include "../emote/SeparateLayerAdaptor.h"

namespace {

    tjs_uint32 g_privateMotionGLLClassId = static_cast<tjs_uint32>(-1);

    const tjs_char *privateMotionGLLClassName() {
        return TJS_W("__Private_Motion_GLLayer");
    }

    struct ResolvedOwner {
        tTJSVariantClosure closure;
        iTVPLayerTreeOwner *layerTreeOwner = nullptr;
    };

    ResolvedOwner requireOwnerClosure(const tTJSVariant &ownerVariant) {
        if(ownerVariant.Type() != tvtObject ||
           !ownerVariant.AsObjectNoAddRef()) {
            TVPThrowExceptionMessage(
                TJS_W("Please specify layerTreeOwnerInterface object"));
        }

        auto closure = ownerVariant.AsObjectClosureNoAddRef();
        if(!closure.Object) {
            TVPThrowExceptionMessage(
                TJS_W("Please specify layerTreeOwnerInterface object"));
        }

        tTJSVariant ownerInterface;
        iTJSDispatch2 *objthis =
            closure.ObjThis ? closure.ObjThis : closure.Object;
        const tjs_error hr =
            closure.Object->PropGet(0, TJS_W("layerTreeOwnerInterface"),
                                    nullptr, &ownerInterface, objthis);
        if(TJS_FAILED(hr)) {
            TVPThrowExceptionMessage(
                TJS_W("Cannot Retrive Layer Tree Owner Interface."));
        }
        auto *layerTreeOwner = reinterpret_cast<iTVPLayerTreeOwner *>(
            static_cast<tjs_intptr_t>(static_cast<tjs_int64>(ownerInterface)));
        if(!layerTreeOwner) {
            TVPThrowExceptionMessage(
                TJS_W("Cannot Retrive Layer Tree Owner Interface."));
        }
        return { closure, layerTreeOwner };
    }

    tTJSNI_BaseLayer *
    resolveTargetLayerOrNull(const tTJSVariant &targetLayerVariant,
                             iTJSDispatch2 *targetLayerObject) {
        if(targetLayerVariant.Type() != tvtObject ||
           !targetLayerVariant.AsObjectNoAddRef() || !targetLayerObject) {
            return nullptr;
        }

        tTJSNI_BaseLayer *layer = nullptr;
        if(TJS_FAILED(
               targetLayerVariant.AsObjectNoAddRef()->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance **>(&layer)))) {
            TVPThrowExceptionMessage(TVPSpecifyLayer);
        }
        return layer;
    }

    // Queue-less host Layer mounted into the KrKr2 Layer tree for
    // SeparateLayerAdaptor. RenderExecutor paints directly into MainImage and
    // Draw_GPU delegates to the base Layer composite path.
    class tTJSNI_PrivateMotionGLLLayer final : public tTJSNI_Layer {
    public:
        tTJSNI_PrivateMotionGLLLayer() { AllocateImage(); }

        ~tTJSNI_PrivateMotionGLLLayer() override = default;

        tjs_error Construct(tjs_int numparams, tTJSVariant **param,
                            iTJSDispatch2 *tjs_obj) override {
            if(numparams < 2) {
                return TJS_E_BADPARAMCOUNT;
            }

            auto owner = requireOwnerClosure(*param[0]);
            iTJSDispatch2 *targetObject = param[1]->Type() == tvtObject
                ? param[1]->AsObjectNoAddRef()
                : nullptr;
            auto *parentLayer =
                resolveTargetLayerOrNull(*param[1], targetObject);

            if(parentLayer && parentLayer == this) {
                TVPThrowExceptionMessage(TVPCannotSetParentSelf);
            }
            if(parentLayer &&
               parentLayer->GetLayerTreeOwner() != owner.layerTreeOwner) {
                TVPThrowExceptionMessage(TVPCannotMoveToUnderOtherPrimaryLayer);
            }

            const tjs_error hr = ConstructResolvedTreeOwnerLike_0x800438(
                owner.layerTreeOwner, parentLayer, tjs_obj, owner.closure);
            if(TJS_FAILED(hr)) {
                return hr;
            }

            SetVisible(true);
            SetOpacity(255);
            // Keep click-through active: this visible child holds rendered
            // pixels and must not swallow clicks over character portraits.
            SetHitThreshold(256);
            return TJS_S_OK;
        }

        void Draw_GPU(tTVPDrawable *target, int x, int y, const tTVPRect &r,
                      bool visiblecheck = true) override {
            tTJSNI_BaseLayer::Draw_GPU(target, x, y, r, visiblecheck);
        }
    };

    tTJSNI_PrivateMotionGLLLayer *
    resolvePrivateMotionGLLNativeInternal(iTJSDispatch2 *object) {
        if(!object ||
           g_privateMotionGLLClassId == static_cast<tjs_uint32>(-1)) {
            return nullptr;
        }
        tTJSNI_PrivateMotionGLLLayer *layer = nullptr;
        if(TJS_FAILED(object->NativeInstanceSupport(
               TJS_NIS_GETINSTANCE, g_privateMotionGLLClassId,
               reinterpret_cast<iTJSNativeInstance **>(&layer))) ||
           !layer) {
            return nullptr;
        }
        return layer;
    }

    tjs_error privateMotionGLLConstructor(tTJSVariant * /*result*/,
                                          tjs_int numparams,
                                          tTJSVariant **param,
                                          iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        return self->Construct(numparams, param, objthis);
    }

    tjs_error privateMotionGLLSetSize(tTJSVariant * /*result*/,
                                      tjs_int numparams, tTJSVariant **param,
                                      iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        if(numparams < 2) {
            return TJS_E_BADPARAMCOUNT;
        }
        self->SetSize(static_cast<tjs_int>(*param[0]),
                      static_cast<tjs_int>(*param[1]));
        return TJS_S_OK;
    }

    tjs_error privateMotionGLLGetVisible(tTJSVariant *result,
                                         iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        if(result) {
            *result = self->GetVisible();
        }
        return TJS_S_OK;
    }

    tjs_error privateMotionGLLSetVisible(const tTJSVariant *param,
                                         iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        self->SetVisible(*param);
        return TJS_S_OK;
    }

    tjs_error privateMotionGLLGetAbsolute(tTJSVariant *result,
                                          iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        if(result) {
            *result = static_cast<tjs_int>(self->GetAbsoluteOrderIndex());
        }
        return TJS_S_OK;
    }

    tjs_error privateMotionGLLSetAbsolute(const tTJSVariant *param,
                                          iTJSDispatch2 *objthis) {
        auto *self = resolvePrivateMotionGLLNativeInternal(objthis);
        if(!self) {
            return TJS_E_NATIVECLASSCRASH;
        }
        self->SetAbsoluteOrderIndex(static_cast<tjs_int>(*param));
        return TJS_S_OK;
    }

    class tTJSNC_PrivateMotionGLLLayer final : public tTJSNativeClass {
    public:
        tTJSNC_PrivateMotionGLLLayer() :
            tTJSNativeClass(privateMotionGLLClassName()) {
            const tjs_char *className = privateMotionGLLClassName();
            g_privateMotionGLLClassId = TJSRegisterNativeClass(className);
            SetClassID(g_privateMotionGLLClassId);

            TJSNativeClassRegisterNCM(
                this, className,
                TJSCreateNativeClassConstructor(privateMotionGLLConstructor),
                className, nitMethod);
            TJSNativeClassRegisterNCM(
                this, TJS_W("setSize"),
                TJSCreateNativeClassMethod(privateMotionGLLSetSize), className,
                nitMethod);
            TJSNativeClassRegisterNCM(
                this, TJS_W("visible"),
                TJSCreateNativeClassProperty(privateMotionGLLGetVisible,
                                             privateMotionGLLSetVisible),
                className, nitProperty);
            TJSNativeClassRegisterNCM(
                this, TJS_W("absolute"),
                TJSCreateNativeClassProperty(privateMotionGLLGetAbsolute,
                                             privateMotionGLLSetAbsolute),
                className, nitProperty);
        }

    protected:
        tTJSNativeInstance *CreateNativeInstance() override {
            return new tTJSNI_PrivateMotionGLLLayer();
        }
    };

    tTJSNC_PrivateMotionGLLLayer *privateMotionGLLClassDispatch() {
        static auto *klass = new tTJSNC_PrivateMotionGLLLayer();
        return klass;
    }

    iTJSDispatch2 *createPrivateLayerObject(
        const tTJSVariant &ownerVariant,
        const tTJSVariant &targetLayerVariant,
        iTJSDispatch2 *targetLayerObject) {
        requireOwnerClosure(ownerVariant);
        if(!resolveTargetLayerOrNull(targetLayerVariant, targetLayerObject)) {
            TVPThrowExceptionMessage(TVPSpecifyLayer);
        }

        auto *layerClass = privateMotionGLLClassDispatch();
        iTJSDispatch2 *created = nullptr;
        tTJSVariant ownerArg(ownerVariant);
        tTJSVariant targetArg(targetLayerVariant);
        tTJSVariant *args[] = { &ownerArg, &targetArg };
        const tjs_error hr = layerClass->CreateNew(
            0, nullptr, nullptr, &created, 2, args, layerClass);
        if(TJS_FAILED(hr) || !created) {
            TVPThrowExceptionMessage(TJS_W("Cannot create PrivateMotionGLL."));
        }
        return created;
    }

    void invalidateObjectVariant(tTJSVariant &value) {
        if(value.Type() == tvtObject && value.AsObjectNoAddRef()) {
            auto closure = value.AsObjectClosureNoAddRef();
            if(closure.Object) {
                closure.Invalidate(0, nullptr, nullptr, nullptr);
            }
        }
        value.Clear();
    }

} // namespace

namespace motion {

    iTJSDispatch2 *ensurePrivateMotionGLL(SeparateLayerAdaptor &sla,
                                          const tTJSVariant &ownerVariant,
                                          const tTJSVariant &targetLayerVariant,
                                          iTJSDispatch2 *targetLayerObject,
                                          int canvasWidth, int canvasHeight) {
        if(!targetLayerObject || canvasWidth <= 0 || canvasHeight <= 0) {
            return nullptr;
        }

        if(sla._privateTarget.Type() != tvtObject) {
            if(sla._privateTarget.Type() != tvtVoid) {
                sla._privateTarget.Clear();
            }

            iTJSDispatch2 *created = createPrivateLayerObject(
                ownerVariant, targetLayerVariant, targetLayerObject);
            sla._privateTarget = tTJSVariant(created, created);
            created->Release();

            if(auto *layer = resolvePrivateMotionGLLNative(
                   sla._privateTarget.AsObjectNoAddRef())) {
                layer->SetAbsoluteOrderIndex(sla.getAbsolute());
                layer->SetVisible(true);
            }
            sla.trackManagedTarget(sla._privateTarget, 0);
        }

        iTJSDispatch2 *layerObject = sla.getPrivateRenderTargetObject();
        auto *privateLayer = resolvePrivateMotionGLLNative(layerObject);
        if(!layerObject || !privateLayer) {
            invalidateObjectVariant(sla._privateTarget);
            return nullptr;
        }

        privateLayer->SetSize(canvasWidth, canvasHeight);
        return layerObject;
    }

    tTJSNI_BaseLayer *resolvePrivateMotionGLLNative(iTJSDispatch2 *object) {
        return resolvePrivateMotionGLLNativeInternal(object);
    }

} // namespace motion
