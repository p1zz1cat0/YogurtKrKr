//
// Reverse-engineered from libkrkr2.so motionplayer.dll
// Stub classes for TJS API compatibility
//
// Aligned to libkrkr2.so Motion_namespace_ncb_register (0x6D9B08):
// Includes Point, Circle, Rect, Quad, LayerGetter stubs +
// SourceCache/ObjSource.
//
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "SourceCache/TextureStore.h"
#include "tjs.h"

class iTVPBaseBitmap;
class iTVPTexture2D;
class tTVPBaseBitmap;
class tTVPBaseTexture;

namespace motion {

    class ResourceManager;

    namespace detail {
        struct MotionSnapshot;
        struct PlayerRuntime;
    }

    // Aligned to libkrkr2.so SourceCache:
    //   0x6A78F4 constructor stores owner/primaryLayer/bufLayer/list state.
    //   0x6A7BA8 loadSource scans a list cache before materializing a Layer.
    //   0x6A8438 clearCache releases cached layer image entries.
    //   0x6A84FC bufLayer returns the cached bufLayer variant.
    class SourceCache {
    public:
        struct Entry {
            std::string key;
            std::string resolvedKey;
            int blendMode = 0;
            std::array<std::uint32_t, 4> packedColors{ 0xFF808080u, 0xFF808080u,
                                                       0xFF808080u,
                                                       0xFF808080u };
            tTJSVariant rawSource;
            tTJSVariant sourceObject;
            // Immutable decoded source, shared across animated tint changes.
            // backingBitmap is the current (possibly tinted) derivative.
            std::shared_ptr<tTVPBaseBitmap> baseBitmap;
            std::shared_ptr<tTVPBaseBitmap> backingBitmap;
            iTVPTexture2D *sourceTexture = nullptr;
            // Render-manager-backed view of sourceTexture. Mesh draws go
            // through the active render manager, and tTVPBaseBitmap always
            // reports the software manager, so handing them backingBitmap
            // makes MeshCopy/OperateMesh read back and re-upload the source
            // on every call. Owned here so it dies with the texture.
            std::shared_ptr<tTVPBaseTexture> meshSourceBitmap;
            // Retain the owning snapshot because nested players can reuse
            // the same source key.
            std::shared_ptr<detail::MotionSnapshot> sourceMotion;
            std::string sourceIdentity;
        };

        SourceCache();
        SourceCache(tTJSVariant owner, tjs_int layerType);
        ~SourceCache();

        void bindRuntime(detail::PlayerRuntime *runtime,
                         ResourceManager *resourceManager);
        void setLayerOwner(tTJSVariant owner, tjs_int layerType);

        tTJSVariant loadSource(tTJSVariant keyOrSource,
                               tTJSVariant currentSource);
        tTJSVariant loadSourceByName(const ttstr &name,
                                     const tTJSVariant &currentSource);
        // The caller owns the request fields until the lookup returns.
        struct RenderRequest {
            const std::string &key;
            const tTJSVariant &currentSource;
            int blendMode;
            const std::array<std::uint32_t, 4> &packedColors;
            const std::shared_ptr<detail::MotionSnapshot> &motion;
        };

        tTJSVariant loadRenderSourceByName(const RenderRequest &request,
                                           iTJSDispatch2 *layerTreeOwnerObject,
                                           iTJSDispatch2 *parentLayerObject);
        // The cache owns the mesh view. Do not use it after invalidation.
        std::shared_ptr<tTVPBaseBitmap> loadRenderSourceBitmapByName(
            const RenderRequest &request, iTVPBaseBitmap **meshImageOut);
        // Resolves through the snapshot-shared ModuleTextureStore on GPU.
        detail::GpuTextureView
        loadRenderSourceTextureView(const RenderRequest &request);
        iTVPTexture2D *loadRenderSourceTextureByName(const RenderRequest &request);
        tTJSVariant findSource(ttstr name);
        void clearCache();
        void eraseSource(ttstr name);
        tTJSVariant getBufLayer() const;
        std::size_t size() const;

        const Entry *
        findEntry(const std::string &key, int blendMode,
                  const std::array<std::uint32_t, 4> &packedColors) const;

    private:
        using EntryList = std::list<Entry>;
        using EntryIter = EntryList::iterator;

        struct RenderKey {
            std::string key;
            int blendMode = 0;
            std::string sourceIdentity;
            std::array<std::uint32_t, 4> packedColors{};

            bool operator==(const RenderKey &other) const noexcept {
                return blendMode == other.blendMode &&
                    packedColors == other.packedColors && key == other.key &&
                    sourceIdentity == other.sourceIdentity;
            }
        };

        struct RenderKeyHash {
            std::size_t operator()(const RenderKey &value) const noexcept;
        };

        EntryIter findRenderEntryIter(
            const std::string &key, int blendMode,
            const std::string &sourceIdentity,
            const std::array<std::uint32_t, 4> &packedColors);
        // Include packedColors in the key so items with different tints keep
        // separate entries and do not overwrite backingBitmap every frame.
        Entry *findRenderEntry(const std::string &key, int blendMode,
                               const std::string &sourceIdentity,
                               const std::array<std::uint32_t, 4> &packedColors);
        Entry *findEntryByKey(const std::string &key);
        Entry *loadRenderEntry(const RenderRequest &request);
        void indexEntry(EntryIter it);
        void unindexEntry(EntryIter it);
        void loadBackingBitmap(Entry &entry);
        iTVPTexture2D *ensureEntryTexture(Entry &entry);
        iTVPBaseBitmap *ensureEntryMeshSource(Entry &entry);
        void releaseEntryTexture(Entry &entry);
        tTJSVariant loadRawSourceVariant(const ttstr &name,
                                         std::string &resolvedKey) const;

        tTJSVariant _owner;
        tTJSVariant _primaryLayer;
        tTJSVariant _bufLayer;
        tjs_int _layerType = 0;
        detail::PlayerRuntime *_runtime = nullptr;
        ResourceManager *_resourceManager = nullptr;
        EntryList _entries;
        std::unordered_map<std::string, std::vector<EntryIter>> _byKey;
        std::unordered_map<RenderKey, EntryIter, RenderKeyHash> _byRenderKey;
    };

    class ObjSource {
    public:
        ObjSource() = default;
        ObjSource(ttstr key, ttstr src, tjs_int blendMode, tTJSVariant color) :
            _key(std::move(key)), _src(std::move(src)), _blendMode(blendMode),
            _color(std::move(color)) {}

        const ttstr &key() const { return _key; }
        const ttstr &src() const { return _src; }
        tjs_int blendMode() const { return _blendMode; }
        tTJSVariant color() const { return _color; }

    private:
        ttstr _key;
        ttstr _src;
        tjs_int _blendMode = 0;
        tTJSVariant _color;
    };

    // Aligned to libkrkr2.so Motion.Point (0x690FBC)
    struct Point {
        int type = 0;
        double x = 0, y = 0;

        int getType() const { return type; }
        double getX() const { return x; }
        double getY() const { return y; }
        bool contains(double, double) { return false; }
    };

    // Aligned to libkrkr2.so Motion.Circle (0x691300)
    struct Circle {
        int type = 1;
        double x = 0, y = 0, r = 0;

        int getType() const { return type; }
        double getX() const { return x; }
        double getY() const { return y; }
        double getR() const { return r; }
        bool contains(double px, double py) {
            double dx = px - x, dy = py - y;
            return dx * dx + dy * dy <= r * r;
        }
    };

    // Aligned to libkrkr2.so Motion.Rect (0x6916A4)
    struct Rect {
        int type = 2;
        double l = 0, t = 0, w = 0, h = 0;

        int getType() const { return type; }
        double getL() const { return l; }
        double getT() const { return t; }
        double getW() const { return w; }
        double getH() const { return h; }
        bool contains(double px, double py) {
            return px >= l && px < l + w && py >= t && py < t + h;
        }
    };

    // Aligned to libkrkr2.so Motion.Quad (0x691AD0)
    struct Quad {
        int type = 3;
        // 4 corners x 2 floats = 8 values
        double verts[8] = {};

        int getType() const { return type; }
        tTJSVariant getP() const { return tTJSVariant(); } // stub
        bool contains(double, double) { return false; } // stub
    };

    // Aligned to libkrkr2.so Motion.LayerGetter (0x69B350)
    // 28 read-only properties from node state
    class LayerGetter {
    public:
        LayerGetter() = default;

        void setType(int v) { _type = v; }
        void setLabel(ttstr v) { _label = v; }
        void setVisible(bool v) { _visible = v; }
        void setBranchVisible(bool v) { _branchVisible = v; }
        void setLayerVisible(bool v) { _layerVisible = v; }
        void setX(double v) { _x = v; }
        void setY(double v) { _y = v; }
        void setFlipX(bool v) { _flipX = v; }
        void setFlipY(bool v) { _flipY = v; }
        void setZoomX(double v) { _zoomX = v; }
        void setZoomY(double v) { _zoomY = v; }
        void setAngleDeg(double v) { _angleDeg = v; }
        void setAngleRad(double v) { _angleRad = v; }
        void setSlantX(double v) { _slantX = v; }
        void setSlantY(double v) { _slantY = v; }
        void setOriginX(double v) { _originX = v; }
        void setOriginY(double v) { _originY = v; }
        void setOpacity(int v) { _opacity = v; }
        void setMtx(tTJSVariant v) { _mtx = v; }
        void setVtx(tTJSVariant v) { _vtx = v; }
        void setColor(tTJSVariant v) { _color = v; }
        void setBezierPatch(tTJSVariant v) { _bezierPatch = v; }
        void setShape(tTJSVariant v) { _shape = v; }
        void setMotion(tTJSVariant v) { _motion = v; }
        void setParticle(tTJSVariant v) { _particle = v; }

        int getType() const { return _type; }
        ttstr getLabel() const { return _label; }
        bool getVisible() const { return _visible; }
        bool getBranchVisible() const { return _branchVisible; }
        bool getLayerVisible() const { return _layerVisible; }
        double getX() const { return _x; }
        double getY() const { return _y; }
        double getLeft() const { return _x; }
        double getTop() const { return _y; }
        bool getFlipX() const { return _flipX; }
        bool getFlipY() const { return _flipY; }
        double getZoomX() const { return _zoomX; }
        double getZoomY() const { return _zoomY; }
        double getAngleDeg() const { return _angleDeg; }
        double getAngleRad() const { return _angleRad; }
        double getSlantX() const { return _slantX; }
        double getSlantY() const { return _slantY; }
        double getOriginX() const { return _originX; }
        double getOriginY() const { return _originY; }
        int getOpacity() const { return _opacity; }
        tTJSVariant getMtx() const { return _mtx; }
        tTJSVariant getVtx() const { return _vtx; }
        tTJSVariant getColor() const { return _color; }
        tTJSVariant getBezierPatch() const { return _bezierPatch; }
        tTJSVariant getShape() const { return _shape; }
        tTJSVariant getMotion() const { return _motion; }
        tTJSVariant getParticle() const { return _particle; }

    private:
        int _type = 0;
        ttstr _label;
        bool _visible = true, _branchVisible = true, _layerVisible = true;
        double _x = 0, _y = 0;
        bool _flipX = false, _flipY = false;
        double _zoomX = 1.0, _zoomY = 1.0;
        double _angleDeg = 0, _angleRad = 0;
        double _slantX = 0, _slantY = 0;
        double _originX = 0, _originY = 0;
        int _opacity = 255;
        tTJSVariant _mtx;
        tTJSVariant _vtx;
        tTJSVariant _color;
        tTJSVariant _bezierPatch;
        tTJSVariant _shape;
        tTJSVariant _motion;
        tTJSVariant _particle;
    };

} // namespace motion
