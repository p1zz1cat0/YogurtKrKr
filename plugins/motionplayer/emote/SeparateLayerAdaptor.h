#pragma once

#include <array>
#include <cstddef>
#include <map>
#include <vector>

#include "tjs.h"

namespace motion {

    // Layer state snapshot stored per managed child entry in SeparateLayerAdaptor.
    struct SlaLayerPayload {
        tTJSVariant layerVariant;
        tjs_int type = 0;
        bool visible = true;
        ttstr key;
        tjs_int flags = 0;
        std::array<float, 8> affine{};
        std::vector<float> vertices;
        std::vector<float> uvs;
        std::array<float, 8> color{};
        std::array<float, 2> origin{};

        static SlaLayerPayload fromLayerVariant(const tTJSVariant &layer,
                                                tjs_uint32 ordinal);
        bool compatibleWith(const SlaLayerPayload &other) const;
    };

    // Ordered child layer entry tracked across assign and render passes.
    struct SlaLayerNode {
        tjs_uint32 ordinal = 0;
        SlaLayerPayload payload;
        // Track the last written absolute order index so unchanged layers are
        // not re-inserted into the parent order every frame.
        bool hasLastAbsolute = false;
        tjs_int lastAbsolute = 0;
    };

    // Ordered map of managed child layers keyed by ordinal.
    class SlaOrderedLayerMap {
    public:
        using Map = std::map<tjs_uint32, SlaLayerNode>;
        using iterator = Map::iterator;
        using const_iterator = Map::const_iterator;

        SlaOrderedLayerMap() = default;
        ~SlaOrderedLayerMap();

        SlaOrderedLayerMap(const SlaOrderedLayerMap &) = delete;
        SlaOrderedLayerMap &operator=(const SlaOrderedLayerMap &) = delete;

        iterator begin() { return _nodes.begin(); }
        iterator end() { return _nodes.end(); }
        const_iterator begin() const { return _nodes.begin(); }
        const_iterator end() const { return _nodes.end(); }
        bool empty() const { return _nodes.empty(); }

        SlaLayerNode &ensure(tjs_uint32 ordinal);
        iterator find(tjs_uint32 ordinal) { return _nodes.find(ordinal); }
        const_iterator find(tjs_uint32 ordinal) const {
            return _nodes.find(ordinal);
        }
        void erase(iterator it);
        void clear(bool invalidateObjects);
        void swapWith(SlaOrderedLayerMap &other);

    private:
        Map _nodes;
    };

    // TJS adaptor that mounts a private host Layer onto a target KrKr2 Layer.
    class SeparateLayerAdaptor {
    public:
        explicit SeparateLayerAdaptor(tTJSVariant targetLayer = {});
        ~SeparateLayerAdaptor();

        static tjs_error factory(SeparateLayerAdaptor **result,
                                 tjs_int numparams, tTJSVariant **param,
                                 iTJSDispatch2 *objthis) {
            (void)objthis;
            tTJSVariant targetLayer;
            if(numparams > 0 && param[0]) {
                targetLayer = *param[0];
            }
            if(result) {
                *result = new SeparateLayerAdaptor(targetLayer);
            }
            return TJS_S_OK;
        }

        iTJSDispatch2 *getOwner() const {
            return _owner.Type() == tvtObject ? _owner.AsObjectNoAddRef()
                                              : nullptr;
        }

        const tTJSVariant &getOwnerVariant() const { return _owner; }

        tjs_int getAbsolute() const { return _absolute; }
        void setAbsolute(tjs_int v) { _absolute = v; }
        tTJSVariant getTargetLayer() const { return _targetLayer; }
        void setTargetLayer(tTJSVariant v) { _targetLayer = v; }

        tTJSVariant getPrivateRenderTarget() const;
        iTJSDispatch2 *getPrivateRenderTargetObject() const;
        void clear();
        void beginRenderPass();
        tTJSVariant resolveRenderLayerNode(tjs_uint32 ordinal,
                                           const SlaLayerPayload &sourcePayload,
                                           iTJSDispatch2 *objthis,
                                           bool &createdOrChanged);
        void endRenderPass();
        static tjs_error assignCompat(tTJSVariant *result, tjs_int numparams,
                                      tTJSVariant **param,
                                      iTJSDispatch2 *objthis);
        static tjs_error
        getLayerTreeOwnerInterfaceCompat(tTJSVariant *result, tjs_int numparams,
                                         tTJSVariant **param,
                                         iTJSDispatch2 *objthis);

    private:
        friend iTJSDispatch2 *ensurePrivateMotionGLL(
            SeparateLayerAdaptor &sla, const tTJSVariant &ownerVariant,
            const tTJSVariant &targetLayerVariant,
            iTJSDispatch2 *targetLayerObject, int canvasWidth,
            int canvasHeight);

        void trackManagedTarget(const tTJSVariant &target, tjs_uint32 ordinal);
        void clearPrivateRenderState();
        void clearNativeListsForDtor();
        tjs_error assignFromAdaptor(const SeparateLayerAdaptor &source,
                                    iTJSDispatch2 *objthis);
        tTJSVariant resolveLayerNode(tjs_uint32 ordinal,
                                     const SlaLayerPayload &sourcePayload,
                                     iTJSDispatch2 *objthis,
                                     bool &createdOrChanged);

        tTJSVariant _owner;
        tTJSVariant _targetLayer;
        tTJSVariant _privateTarget;
        SlaOrderedLayerMap _managedTargets;
        SlaOrderedLayerMap _assignTargets;
        tjs_int _absolute = 0;
        tjs_int _assignSequence = 0;
    };

} // namespace motion
