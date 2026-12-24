#include "SourceCache.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <unordered_map>

#include "LayerBitmapIntf.h"
#include "LayerIntf.h"
#include "../player/PlayerInternal.h"
#include "RenderManager.h"
#include "ResourceManager.h"
#include "ScriptMgnIntf.h"
#include "SourceCache/PixelDecode.h"
#include <spdlog/spdlog.h>

namespace {

    void hashCombine(std::size_t &seed, std::size_t value) noexcept {
        seed ^= value + 0x9e3779b9u + (seed << 6) + (seed >> 2);
    }

    bool getObjectProperty(const tTJSVariant &object, const tjs_char *name,
                           tTJSVariant &out) {
        if(object.Type() != tvtObject || !object.AsObjectNoAddRef()) {
            return false;
        }
        return TJS_SUCCEEDED(object.AsObjectNoAddRef()->PropGet(
            0, name, nullptr, &out, object.AsObjectNoAddRef()));
    }

    std::optional<ttstr> sourceNameFromVariant(const tTJSVariant &value) {
        if(value.Type() == tvtVoid) {
            return std::nullopt;
        }
        if(value.Type() == tvtObject && value.AsObjectNoAddRef()) {
            for(const auto *name : { TJS_W("src"), TJS_W("key") }) {
                tTJSVariant prop;
                if(getObjectProperty(value, name, prop) &&
                   prop.Type() != tvtVoid) {
                    return ttstr(prop);
                }
            }
            return std::nullopt;
        }
        return ttstr(value);
    }

    // Decoded CPU pixels shared by players of one parsed module. Values are
    // weak so pixels stay alive only while an entry holds them. Entries retain
    // the snapshot, so a module address is not reused while its pixels live.
    // Main thread only, like the rest of SourceCache.
    using SharedPixelKey = std::pair<const void *, std::string>;
    struct SharedPixelKeyHash {
        std::size_t operator()(const SharedPixelKey &key) const noexcept {
            std::size_t seed = std::hash<const void *>()(key.first);
            hashCombine(seed, std::hash<std::string>()(key.second));
            return seed;
        }
    };
    std::unordered_map<SharedPixelKey, std::weak_ptr<tTVPBaseBitmap>,
                       SharedPixelKeyHash>
        gSharedPixels;

    // Matches internal::sameMotionSnapshot identity.
    const void *moduleIdentity(const motion::detail::MotionSnapshot &snapshot) {
        if(snapshot.moduleValue.Type() == tvtObject) {
            return snapshot.moduleValue.AsObjectNoAddRef();
        }
        return &snapshot;
    }

    std::weak_ptr<tTVPBaseBitmap> &
    sharedPixelsFor(const motion::detail::MotionSnapshot &snapshot,
                    const std::string &key) {
        static std::size_t lookups = 0;
        if(++lookups % 4096 == 0) {
            for(auto it = gSharedPixels.begin(); it != gSharedPixels.end();) {
                it = it->second.expired() ? gSharedPixels.erase(it) : ++it;
            }
        }
        return gSharedPixels[{ moduleIdentity(snapshot), key }];
    }

    tTJSNI_BaseLayer *resolveNativeLayer(iTJSDispatch2 *layerObject) {
        if(!layerObject) {
            return nullptr;
        }
        tTJSNI_BaseLayer *layer = nullptr;
        if(TJS_FAILED(layerObject->NativeInstanceSupport(
               TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
               reinterpret_cast<iTJSNativeInstance **>(&layer))) ||
           !layer) {
            return nullptr;
        }
        return layer;
    }

    bool getLayerClassVariant(tTJSVariant &layerClassVar) {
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

    iTJSDispatch2 *createLayerObject(const tTJSVariant &owner,
                                     iTJSDispatch2 *parentLayerObject) {
        if(owner.Type() != tvtObject || !owner.AsObjectNoAddRef()) {
            return nullptr;
        }

        tTJSVariant layerClassVar;
        if(!getLayerClassVariant(layerClassVar)) {
            return nullptr;
        }

        iTJSDispatch2 *created = nullptr;
        tTJSVariant ownerArg(owner);
        tTJSVariant parentArg = parentLayerObject
            ? tTJSVariant(parentLayerObject, parentLayerObject)
            : tTJSVariant();
        tTJSVariant *args[] = { &ownerArg, &parentArg };
        if(TJS_FAILED(layerClassVar.AsObjectNoAddRef()->CreateNew(
               0, nullptr, nullptr, &created, 2, args,
               layerClassVar.AsObjectNoAddRef()))) {
            return nullptr;
        }
        return created;
    }

    iTJSDispatch2 *ensureLayerObject(tTJSVariant &slot,
                                     const tTJSVariant &owner,
                                     iTJSDispatch2 *parentLayerObject,
                                     bool visible) {
        iTJSDispatch2 *layerObject =
            slot.Type() == tvtObject ? slot.AsObjectNoAddRef() : nullptr;
        if(!layerObject) {
            layerObject = createLayerObject(owner, parentLayerObject);
            if(!layerObject) {
                return nullptr;
            }
            slot = tTJSVariant(layerObject, layerObject);
            layerObject->Release();
            layerObject = slot.AsObjectNoAddRef();
        }

        auto *layer = resolveNativeLayer(layerObject);
        if(!layer) {
            return nullptr;
        }
        if(parentLayerObject) {
            if(auto *parentLayer = resolveNativeLayer(parentLayerObject);
               parentLayer && layer->GetParent() != parentLayer) {
                layer->SetParent(parentLayer);
            }
        }
        layer->SetType(ltAlpha);
        layer->SetVisible(visible);
        layer->SetAbsoluteOrderMode(false);
        return layerObject;
    }

    // tTVPBaseBitmap always owns a software-manager texture. Allocate a
    // native render-target texture on the Layer and upload pixels into it so
    // OpenGL never dispatches through an incompatible software texture vtable.
    bool assignBitmapToLayer(tTJSNI_BaseLayer *sourceLayer,
                             const iTVPBaseBitmap &src) {
        if(!sourceLayer || src.GetWidth() <= 0 || src.GetHeight() <= 0) {
            return false;
        }
        const auto pitch = src.GetPitchBytes();
        const auto *pixels = src.GetScanLine(0);
        if(!pixels || pitch <= 0) {
            return false;
        }
        if(!sourceLayer->GetHasImage()) {
            sourceLayer->SetHasImage(true);
        }
        sourceLayer->SetType(ltAlpha);
        sourceLayer->SetSize(src.GetWidth(), src.GetHeight());
        auto *target = sourceLayer->GetMainImage();
        if(!target) {
            return false;
        }
        target->Update(pixels, static_cast<unsigned int>(pitch), 0, 0,
                       static_cast<int>(src.GetWidth()),
                       static_cast<int>(src.GetHeight()));
        sourceLayer->SetClip(0, 0, src.GetWidth(), src.GetHeight());
        return true;
    }

} // namespace

namespace motion {

    std::size_t
    SourceCache::RenderKeyHash::operator()(const RenderKey &value) const noexcept {
        std::size_t seed = std::hash<std::string>()(value.key);
        hashCombine(seed, std::hash<int>()(value.blendMode));
        hashCombine(seed, std::hash<std::string>()(value.sourceIdentity));
        for(std::uint32_t c : value.packedColors) {
            hashCombine(seed, std::hash<std::uint32_t>()(c));
        }
        return seed;
    }

    SourceCache::SourceCache() = default;

    SourceCache::SourceCache(tTJSVariant owner, tjs_int layerType) {
        setLayerOwner(std::move(owner), layerType);
    }

    SourceCache::~SourceCache() { clearCache(); }

    void SourceCache::bindRuntime(detail::PlayerRuntime *runtime,
                                  ResourceManager *resourceManager) {
        _runtime = runtime;
        _resourceManager = resourceManager;
    }

    void SourceCache::setLayerOwner(tTJSVariant owner, tjs_int layerType) {
        _owner = std::move(owner);
        _layerType = layerType;
        _primaryLayer.Clear();

        if(_owner.Type() == tvtObject && _owner.AsObjectNoAddRef()) {
            tTJSVariant primary;
            if(getObjectProperty(_owner, TJS_W("primaryLayer"), primary) &&
               primary.Type() == tvtObject && primary.AsObjectNoAddRef()) {
                _primaryLayer = primary;
            } else if(resolveNativeLayer(_owner.AsObjectNoAddRef())) {
                _primaryLayer = _owner;
            }
        }

        iTJSDispatch2 *parentLayer = _primaryLayer.Type() == tvtObject
            ? _primaryLayer.AsObjectNoAddRef()
            : nullptr;
        if(_owner.Type() == tvtObject) {
            ensureLayerObject(_bufLayer, _owner, parentLayer, false);
        }
    }

    tTJSVariant SourceCache::loadSource(tTJSVariant keyOrSource,
                                        tTJSVariant currentSource) {
        auto name = sourceNameFromVariant(keyOrSource);
        if(!name || name->IsEmpty()) {
            name = sourceNameFromVariant(currentSource);
        }
        if(!name || name->IsEmpty()) {
            return {};
        }
        return loadSourceByName(*name, currentSource);
    }

    tTJSVariant
    SourceCache::loadSourceByName(const ttstr &name,
                                  const tTJSVariant &currentSource) {
        const auto key = detail::narrow(name);
        if(key.empty()) {
            return {};
        }

        if(auto *entry = findEntryByKey(key)) {
            return entry->sourceObject.Type() != tvtVoid ? entry->sourceObject
                                                         : entry->rawSource;
        }

        std::string resolvedKey;
        auto rawSource = currentSource.Type() != tvtVoid
            ? currentSource
            : loadRawSourceVariant(name, resolvedKey);
        Entry entry;
        entry.key = key;
        entry.resolvedKey = resolvedKey.empty() ? key : resolvedKey;
        entry.rawSource = rawSource;
        _entries.push_front(std::move(entry));
        indexEntry(_entries.begin());
        return rawSource;
    }

    // sbec:section BEGIN Render Sources
    tTJSVariant SourceCache::loadRenderSourceByName(
        const RenderRequest &request, iTJSDispatch2 *layerTreeOwnerObject,
        iTJSDispatch2 *parentLayerObject) {
        if(request.key.empty()) {
            return {};
        }
        if(layerTreeOwnerObject &&
           (_owner.Type() != tvtObject || _primaryLayer.Type() != tvtObject)) {
            setLayerOwner(
                tTJSVariant(layerTreeOwnerObject, layerTreeOwnerObject),
                _layerType);
        }
        if(parentLayerObject && _primaryLayer.Type() != tvtObject) {
            _primaryLayer = tTJSVariant(parentLayerObject, parentLayerObject);
        }

        auto &entry = *loadRenderEntry(request);
        if(entry.sourceObject.Type() == tvtObject &&
           entry.sourceObject.AsObjectNoAddRef()) {
            return entry.sourceObject;
        }
        if(!entry.backingBitmap) {
            return entry.rawSource;
        }

        iTJSDispatch2 *parentLayer = parentLayerObject
            ? parentLayerObject
            : (_primaryLayer.Type() == tvtObject
                   ? _primaryLayer.AsObjectNoAddRef()
                   : nullptr);
        auto *sourceLayerObject =
            ensureLayerObject(entry.sourceObject, _owner, parentLayer, false);
        auto *sourceLayer = resolveNativeLayer(sourceLayerObject);
        if(!sourceLayer ||
           !assignBitmapToLayer(sourceLayer, *entry.backingBitmap)) {
            entry.sourceObject.Clear();
            return entry.rawSource;
        }

        return entry.sourceObject;
    }

    std::shared_ptr<tTVPBaseBitmap>
    SourceCache::loadRenderSourceBitmapByName(const RenderRequest &request,
                                              iTVPBaseBitmap **meshImageOut) {
        auto *entry = loadRenderEntry(request);
        if(meshImageOut) {
            *meshImageOut = entry && entry->backingBitmap
                ? ensureEntryMeshSource(*entry)
                : nullptr;
        }
        return entry ? entry->backingBitmap : nullptr;
    }

    detail::GpuTextureView
    SourceCache::loadRenderSourceTextureView(const RenderRequest &request) {
        if(request.key.empty()) {
            return {};
        }
        const auto motion = request.motion
            ? request.motion
            : (_runtime ? _runtime->activeMotion : nullptr);
        if(!motion) {
            return {};
        }
        auto store = detail::ModuleTextureStore::forSnapshot(*motion);
        if(!store) {
            return {};
        }
        return store->resolve(*motion, request.key, request.blendMode,
                              request.packedColors);
    }

    iTVPTexture2D *
    SourceCache::loadRenderSourceTextureByName(const RenderRequest &request) {
        return loadRenderSourceTextureView(request).texture;
    }

    SourceCache::Entry *
    SourceCache::loadRenderEntry(const RenderRequest &request) {
        if(request.key.empty()) {
            return nullptr;
        }
        const auto motion = request.motion
            ? request.motion
            : (_runtime ? _runtime->activeMotion : nullptr);
        auto identity = detail::renderSourceCacheIdentity(
            motion ? motion->path : std::string{}, request.key);
        auto it = findRenderEntryIter(request.key, request.blendMode, identity,
                                      request.packedColors);
        // A stable snapshot also owns its misses. Do not repeat storage probes.
        if(it != _entries.end() && it->sourceMotion == motion) {
            return &(*it);
        }
        if(it != _entries.end() &&
           internal::sameMotionSnapshot(it->sourceMotion, motion)) {
            // A private composition can supply a missing image.
            it->sourceMotion = motion;
            if(!it->backingBitmap) {
                loadBackingBitmap(*it);
            }
            return &(*it);
        }

        // A new module can use the same path. Replace all derived views.
        Entry fresh;
        fresh.key = request.key;
        fresh.blendMode = request.blendMode;
        fresh.packedColors = request.packedColors;
        fresh.sourceMotion = motion;
        fresh.sourceIdentity = std::move(identity);
        fresh.rawSource = request.currentSource.Type() != tvtVoid
            ? request.currentSource
            : loadRawSourceVariant(detail::widen(request.key),
                                   fresh.resolvedKey);
        if(fresh.resolvedKey.empty()) {
            fresh.resolvedKey = request.key;
        }
        if(it != _entries.end()) {
            unindexEntry(it);
            releaseEntryTexture(*it);
            *it = std::move(fresh);
            indexEntry(it);
        } else {
            _entries.push_front(std::move(fresh));
            it = _entries.begin();
            indexEntry(it);
        }
        loadBackingBitmap(*it);
        return &(*it);
    }
    // sbec:section END Render Sources

    void SourceCache::indexEntry(EntryIter it) {
        if(!it->key.empty()) {
            _byKey[it->key].push_back(it);
            _byRenderKey.insert_or_assign(
                RenderKey{ it->key, it->blendMode, it->sourceIdentity,
                           it->packedColors },
                it);
        }
        if(!it->resolvedKey.empty() && it->resolvedKey != it->key) {
            _byKey[it->resolvedKey].push_back(it);
        }
    }

    void SourceCache::unindexEntry(EntryIter it) {
        const auto removeFromKeyBucket = [&](const std::string &key) {
            if(key.empty()) {
                return;
            }
            auto bucketIt = _byKey.find(key);
            if(bucketIt == _byKey.end()) {
                return;
            }
            auto &vec = bucketIt->second;
            vec.erase(std::remove(vec.begin(), vec.end(), it), vec.end());
            if(vec.empty()) {
                _byKey.erase(bucketIt);
            }
        };

        removeFromKeyBucket(it->key);
        if(it->resolvedKey != it->key) {
            removeFromKeyBucket(it->resolvedKey);
        }
        if(!it->key.empty()) {
            const RenderKey renderKey{ it->key, it->blendMode,
                                       it->sourceIdentity, it->packedColors };
            auto renderIt = _byRenderKey.find(renderKey);
            if(renderIt != _byRenderKey.end() && renderIt->second == it) {
                _byRenderKey.erase(renderIt);
            }
        }
    }

    iTVPTexture2D *SourceCache::ensureEntryTexture(Entry &entry) {
        if(entry.sourceTexture) {
            return entry.sourceTexture;
        }
        if(!entry.backingBitmap) {
            return nullptr;
        }

        const auto width = entry.backingBitmap->GetWidth();
        const auto height = entry.backingBitmap->GetHeight();
        const auto pitch = entry.backingBitmap->GetPitchBytes();
        const auto *pixels = entry.backingBitmap->GetScanLine(0);
        if(!pixels || pitch <= 0 || width <= 0 || height <= 0) {
            return nullptr;
        }

        entry.sourceTexture = TVPGetRenderManager()->CreateTexture2D(
            pixels, pitch, width, height,
            entry.backingBitmap->Is8BPP() ? TVPTextureFormat::Gray
                                          : TVPTextureFormat::RGBA,
            RENDER_CREATE_TEXTURE_FLAG_ANY);
        detail::configureLinearClampTexture(entry.sourceTexture);
        return entry.sourceTexture;
    }

    iTVPBaseBitmap *SourceCache::ensureEntryMeshSource(Entry &entry) {
        if(TVPIsSoftwareRenderManager()) {
            return nullptr;
        }
        auto *texture = ensureEntryTexture(entry);
        if(!texture) {
            return nullptr;
        }
        if(!entry.meshSourceBitmap) {
            entry.meshSourceBitmap = std::make_shared<tTVPBaseTexture>(1, 1);
        }
        entry.meshSourceBitmap->AssignTexture(texture);
        return entry.meshSourceBitmap.get();
    }

    tTJSVariant SourceCache::findSource(ttstr name) {
        return loadSourceByName(name, {});
    }

    void SourceCache::clearCache() {
        for(auto &entry : _entries) {
            if(entry.sourceObject.Type() == tvtObject &&
               entry.sourceObject.AsObjectNoAddRef()) {
                if(auto *layer = resolveNativeLayer(
                       entry.sourceObject.AsObjectNoAddRef())) {
                    layer->SetHasImage(false);
                }
            }
            releaseEntryTexture(entry);
        }
        _byRenderKey.clear();
        _byKey.clear();
        _entries.clear();
        // Do not clear MotionSnapshot::gpuTextureStore here because other
        // SourceCache instances may share the same snapshot.
    }

    void SourceCache::eraseSource(ttstr name) {
        const auto key = detail::narrow(name);
        if(key.empty()) {
            return;
        }

        auto bucketIt = _byKey.find(key);
        if(bucketIt == _byKey.end()) {
            return;
        }
        // Copy matched iterators because unindexEntry mutates _byKey.
        const std::vector<EntryIter> toErase = bucketIt->second;
        for(EntryIter it : toErase) {
            unindexEntry(it);
            releaseEntryTexture(*it);
            _entries.erase(it);
        }
    }

    tTJSVariant SourceCache::getBufLayer() const { return _bufLayer; }

    std::size_t SourceCache::size() const { return _entries.size(); }

    const SourceCache::Entry *SourceCache::findEntry(
        const std::string &key, int blendMode,
        const std::array<std::uint32_t, 4> &packedColors) const {
        auto bucketIt = _byKey.find(key);
        if(bucketIt == _byKey.end()) {
            return nullptr;
        }
        for(EntryIter it : bucketIt->second) {
            if(it->blendMode == blendMode && it->packedColors == packedColors) {
                return &(*it);
            }
        }
        return nullptr;
    }

    SourceCache::EntryIter SourceCache::findRenderEntryIter(
        const std::string &key, int blendMode,
        const std::string &sourceIdentity,
        const std::array<std::uint32_t, 4> &packedColors) {
        const RenderKey renderKey{ key, blendMode, sourceIdentity,
                                   packedColors };
        if(auto found = _byRenderKey.find(renderKey);
           found != _byRenderKey.end()) {
            return found->second;
        }
        // Fallback through _byKey handles lookups by resolvedKey.
        if(auto bucketIt = _byKey.find(key); bucketIt != _byKey.end()) {
            for(EntryIter it : bucketIt->second) {
                if(it->blendMode == blendMode &&
                   it->sourceIdentity == sourceIdentity &&
                   it->packedColors == packedColors) {
                    return it;
                }
            }
        }
        return _entries.end();
    }

    SourceCache::Entry *SourceCache::findRenderEntry(
        const std::string &key, int blendMode,
        const std::string &sourceIdentity,
        const std::array<std::uint32_t, 4> &packedColors) {
        auto it = findRenderEntryIter(key, blendMode, sourceIdentity,
                                      packedColors);
        return it == _entries.end() ? nullptr : &(*it);
    }

    SourceCache::Entry *SourceCache::findEntryByKey(const std::string &key) {
        auto bucketIt = _byKey.find(key);
        if(bucketIt == _byKey.end() || bucketIt->second.empty()) {
            return nullptr;
        }
        return &(*bucketIt->second.front());
    }

    void SourceCache::loadBackingBitmap(Entry &entry) {
        const auto &sourceMotion = entry.sourceMotion;
        if(!sourceMotion) {
            return;
        }
        const auto &key = entry.key;
        auto &shared = sharedPixelsFor(*sourceMotion, key);
        entry.baseBitmap = shared.lock();
        if(!entry.baseBitmap) {
            const auto loadStart = std::chrono::steady_clock::now();
            const auto path =
                detail::resolveMotionSourcePath(*sourceMotion, key);
            entry.baseBitmap = detail::loadGraphicBitmap(path);
            if(!entry.baseBitmap) {
                entry.baseBitmap = detail::loadPsbBitmap(*sourceMotion, key);
            }
            shared = entry.baseBitmap;
            const double loadMs =
                std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - loadStart)
                    .count();
            if(loadMs > 100.0) {
                if(auto logger = spdlog::get("plugin")) {
                    logger->warn("SourceCache decode slow key={} ms={:.1f}",
                                 key, loadMs);
                }
            }
        }
        if(!entry.baseBitmap || entry.baseBitmap->GetWidth() <= 0 ||
           entry.baseBitmap->GetHeight() <= 0) {
            return;
        }

        const auto &colors = entry.packedColors;
        if(detail::packedColorsAreNeutral(colors)) {
            entry.backingBitmap = entry.baseBitmap;
            return;
        }
        entry.backingBitmap = std::make_shared<tTVPBaseBitmap>(
            entry.baseBitmap->GetWidth(), entry.baseBitmap->GetHeight(), 32);
        detail::copyAndApplyPackedCornerTint(
            *entry.baseBitmap, *entry.backingBitmap, colors,
            (entry.blendMode & 0xF0) == 0x10);
    }

    void SourceCache::releaseEntryTexture(Entry &entry) {
        // Release the wrapper before the texture because AssignTexture adds a
        // reference that would otherwise keep the old tint alive.
        entry.meshSourceBitmap.reset();
        if(entry.sourceTexture) {
            entry.sourceTexture->Release();
            entry.sourceTexture = nullptr;
        }
    }

    tTJSVariant
    SourceCache::loadRawSourceVariant(const ttstr &name,
                                      std::string &resolvedKey) const {
        resolvedKey.clear();
        if(!_runtime || !_resourceManager) {
            return {};
        }

        ttstr resolved;
        if(!detail::resolveExistingPath(
               internal::buildSourceCandidates(*_runtime, name), resolved)) {
            return {};
        }

        resolvedKey = detail::narrow(resolved);
        return _resourceManager->load(resolved);
    }

} // namespace motion
