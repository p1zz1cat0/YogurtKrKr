#include "TextureStore.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "LayerBitmapIntf.h"
#include "RenderManager.h"
#include "tvpgl.h"

#include "../../motion/MotionTypes.h"
#include "../../player/PlayerInternal.h"
#include "PixelDecode.h"

namespace motion::detail {

    namespace {

        void hashCombine(std::size_t &seed, std::size_t value) noexcept {
            seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
        }

        bool isPsbStoragePath(const ttstr &path) {
            const auto narrowed = narrow(path);
            return narrowed.rfind("psb://", 0) == 0;
        }

        bool isNonRenderableSourceKey(const std::string &sourceKey) {
            return sourceKey.empty() ||
                internal::isMotionCrossReference(sourceKey) ||
                sourceKey.rfind("blank/", 0) == 0;
        }

        std::shared_ptr<tTVPBaseBitmap>
        loadPsbBitmapWithAttached(const MotionSnapshot &snapshot,
                                  const std::string &sourceKey) {
            if(auto bmp = loadPsbBitmap(snapshot, sourceKey)) {
                return bmp;
            }
            for(const auto &attached : snapshot.attachedSnapshots) {
                if(!attached) {
                    continue;
                }
                if(auto bmp = loadPsbBitmap(*attached, sourceKey)) {
                    return bmp;
                }
            }
            return nullptr;
        }

        std::shared_ptr<tTVPBaseBitmap>
        loadBaseBitmap(const MotionSnapshot &snapshot,
                       const std::string &sourceKey,
                       const ttstr &resolvedPath) {
            if(!resolvedPath.IsEmpty()) {
                if(auto bmp = loadGraphicBitmap(resolvedPath)) {
                    return bmp;
                }
            }
            return loadPsbBitmapWithAttached(snapshot, sourceKey);
        }

        void releaseTexture(iTVPTexture2D *texture) {
            if(texture) {
                texture->Release();
            }
        }

    } // namespace

    std::size_t ModuleTextureStore::EntryKeyHash::operator()(
        const EntryKey &key) const noexcept {
        std::size_t seed = std::hash<std::string>{}(key.sourceKey);
        hashCombine(seed, std::hash<int>{}(key.blendMode));
        for(std::uint32_t color : key.packedColors) {
            hashCombine(seed, std::hash<std::uint32_t>{}(color));
        }
        return seed;
    }

    std::size_t ModuleTextureStore::NativeAtlasKeyHash::operator()(
        const NativeAtlasKey &key) const noexcept {
        std::size_t seed = std::hash<const void *>{}(key.owner);
        hashCombine(seed, std::hash<std::string>{}(key.texturePath));
        return seed;
    }

    ModuleTextureStore::~ModuleTextureStore() { clear(); }

    std::shared_ptr<ModuleTextureStore>
    ModuleTextureStore::forSnapshot(const MotionSnapshot &snapshot) {
        auto store =
            std::static_pointer_cast<ModuleTextureStore>(
                snapshot.gpuTextureStore);
        if(!store) {
            store = std::make_shared<ModuleTextureStore>();
            snapshot.gpuTextureStore = store;
        }
        store->syncRenderManager(TVPGetRenderManager());
        return store;
    }

    GpuTextureView ModuleTextureStore::resolve(
        const MotionSnapshot &snapshot, const std::string &sourceKey,
        int blendMode, const std::array<std::uint32_t, 4> &packedColors) {
        iTVPRenderManager *manager = TVPGetRenderManager();
        syncRenderManager(manager);
        if(!manager || TVPIsSoftwareRenderManager()) {
            return {};
        }

        const EntryKey entryKey{ sourceKey, blendMode, packedColors };
        if(auto it = _entries.find(entryKey); it != _entries.end()) {
            return it->second;
        }

        if(isNonRenderableSourceKey(sourceKey)) {
            _entries.emplace(entryKey, GpuTextureView{});
            return {};
        }

        const bool neutral = packedColorsAreNeutral(packedColors);
        if(neutral) {
            if(auto neutralIt = _neutralEntries.find(sourceKey);
               neutralIt != _neutralEntries.end()) {
                _entries.emplace(entryKey, neutralIt->second);
                return neutralIt->second;
            }
        }

        GpuTextureView view;
        const ttstr resolvedPath = resolveMotionSourcePath(snapshot, sourceKey);
        const bool hasExternalOverride =
            !resolvedPath.IsEmpty() && !isPsbStoragePath(resolvedPath);

        if(neutral) {
            bool triedResolvedPath = false;
            // Keep external graphic overrides ahead of embedded PSB atlases.
            if(hasExternalOverride) {
                triedResolvedPath = true;
                if(auto bmp = loadGraphicBitmap(resolvedPath)) {
                    view = packOrUploadNeutral(*bmp);
                }
            }
            if(!view.valid() &&
               tryResolveNativeAtlas(snapshot, sourceKey, view)) {
                _neutralEntries.emplace(sourceKey, view);
                _entries.emplace(entryKey, view);
                return view;
            }
            if(!view.valid()) {
                const ttstr fallbackPath =
                    triedResolvedPath ? ttstr{} : resolvedPath;
                if(auto bmp = loadBaseBitmap(snapshot, sourceKey, fallbackPath)) {
                    view = packOrUploadNeutral(*bmp);
                }
            }
            _neutralEntries.emplace(sourceKey, view);
            _entries.emplace(entryKey, view);
            return view;
        }

        if(auto bmp = loadBaseBitmap(snapshot, sourceKey, resolvedPath)) {
            if(bmp->Is8BPP()) {
                view = uploadStandaloneBitmap(*bmp);
            } else {
                tTVPBaseBitmap tinted(bmp->GetWidth(), bmp->GetHeight(), 32);
                copyAndApplyPackedCornerTint(*bmp, tinted, packedColors,
                                             (blendMode & 0xF0) == 0x10);
                view = uploadStandaloneBitmap(tinted);
            }
        }
        _entries.emplace(entryKey, view);
        return view;
    }

    TextureStoreStats ModuleTextureStore::stats() const noexcept {
        return TextureStoreStats{
            _nativeAtlases.size(),
            _dynamicAtlas.pageCount(),
            _standaloneTextures.size(),
            _entries.size(),
        };
    }

    void ModuleTextureStore::clear() {
        for(auto &[key, texture] : _nativeAtlases) {
            (void)key;
            releaseTexture(texture);
        }
        _nativeAtlases.clear();
        _failedNativeAtlases.clear();

        for(iTVPTexture2D *texture : _standaloneTextures) {
            releaseTexture(texture);
        }
        _standaloneTextures.clear();

        _dynamicAtlas.clear();
        _neutralEntries.clear();
        _entries.clear();
    }

    void ModuleTextureStore::syncRenderManager(iTVPRenderManager *manager) {
        if(_renderManager != manager) {
            clear();
            _renderManager = manager;
        }
    }

    bool ModuleTextureStore::tryResolveNativeAtlas(
        const MotionSnapshot &snapshot, const std::string &sourceKey,
        GpuTextureView &outView) {
        if(tryResolveNativeAtlasInSnapshot(snapshot, sourceKey, outView)) {
            return true;
        }
        for(const auto &attached : snapshot.attachedSnapshots) {
            if(attached &&
               tryResolveNativeAtlasInSnapshot(*attached, sourceKey, outView)) {
                return true;
            }
        }
        return false;
    }

    bool ModuleTextureStore::tryResolveNativeAtlasInSnapshot(
        const MotionSnapshot &owner, const std::string &sourceKey,
        GpuTextureView &outView) {
        if(sourceKey.rfind("src/", 0) != 0 || !owner.document) {
            return false;
        }
        const std::string afterSrc = sourceKey.substr(4);
        const std::size_t slash = afterSrc.find('/');
        if(slash == std::string::npos) {
            return false;
        }
        const std::string group = afterSrc.substr(0, slash);
        const std::string name = afterSrc.substr(slash + 1);
        const std::string iconPath = "source/" + group + "/icon/" + name;
        const PSB::PSBView iconNode =
            navigateDictionaryPath(owner.root(), iconPath);
        if(!iconNode) {
            return false;
        }

        int iconWidth = 0;
        int iconHeight = 0;
        internal::readPsbIconSize(iconNode, iconWidth, iconHeight);
        if(iconWidth <= 0 || iconHeight <= 0) {
            return false;
        }
        const int iconLeft =
            static_cast<int>(iconNode["left"].number().value_or(0.0));
        const int iconTop =
            static_cast<int>(iconNode["top"].number().value_or(0.0));

        const std::string texturePath = "source/" + group + "/texture";
        const PSB::PSBView textureNode =
            navigateDictionaryPath(owner.root(), texturePath);
        if(!textureNode) {
            return false;
        }
        int textureWidth = 0;
        int textureHeight = 0;
        internal::readPsbIconSize(textureNode, textureWidth, textureHeight);

        const auto texIt = owner.resourcesByPath.find(texturePath + "/pixel");
        const PSB::PSBResource *textureResource =
            texIt == owner.resourcesByPath.end() ? nullptr : texIt->second.get();
        if(!internal::textureRegionUsable(textureResource, textureWidth,
                                          textureHeight, iconLeft, iconTop,
                                          iconWidth, iconHeight)) {
            return false;
        }

        const bool isRL = textureNode["compress"].string() == "RL";
        iTVPTexture2D *atlas =
            ensureNativeAtlas(owner, texturePath, textureResource, textureWidth,
                              textureHeight, isRL);
        if(!atlas) {
            return false;
        }
        outView = GpuTextureView{
            atlas,
            AtlasRect{ iconLeft, iconTop, iconLeft + iconWidth,
                       iconTop + iconHeight },
        };
        return true;
    }

    iTVPTexture2D *ModuleTextureStore::ensureNativeAtlas(
        const MotionSnapshot &owner, const std::string &texturePath,
        const void *textureResourcePtr, int textureWidth, int textureHeight,
        bool isRLCompressed) {
        const NativeAtlasKey atlasKey{ &owner, texturePath };
        if(auto it = _nativeAtlases.find(atlasKey); it != _nativeAtlases.end()) {
            return it->second;
        }
        if(_failedNativeAtlases.find(atlasKey) != _failedNativeAtlases.end()) {
            return nullptr;
        }

        const auto *textureResource =
            static_cast<const PSB::PSBResource *>(textureResourcePtr);
        std::vector<std::uint8_t> decoded;
        bool decodedIsBgra = false;
        if(!internal::decodePsbPixelResource(
               owner, texturePath, *textureResource, textureWidth,
               textureHeight, isRLCompressed, decoded, &decodedIsBgra, 0)) {
            _failedNativeAtlases.emplace(atlasKey, true);
            return nullptr;
        }

        const std::size_t pixelCount =
            static_cast<std::size_t>(textureWidth) *
            static_cast<std::size_t>(textureHeight);
        const std::size_t expectedBytes = pixelCount * 4u;
        const bool useRaw = decoded.empty();
        const std::uint8_t *src =
            useRaw ? textureResource->data.data() : decoded.data();
        const std::size_t srcBytes =
            useRaw ? textureResource->data.size() : decoded.size();
        if(!src || srcBytes < expectedBytes) {
            _failedNativeAtlases.emplace(atlasKey, true);
            return nullptr;
        }

        // In PlayerInternal.h, decodedIsBgra == true means palettized pixels
        // already passed through TVPReverseRGB and are in RGBA byte order.
        // Raw or non-palettized PSB pixels are BGRA and must be reversed.
        std::vector<std::uint8_t> rgbaBuffer;
        const std::uint8_t *uploadPixels = src;
        if(!decodedIsBgra) {
            rgbaBuffer.resize(expectedBytes);
            TVPReverseRGB(reinterpret_cast<tjs_uint32 *>(rgbaBuffer.data()),
                          reinterpret_cast<const tjs_uint32 *>(src),
                          static_cast<tjs_int>(pixelCount));
            uploadPixels = rgbaBuffer.data();
        }

        // NO_COMPRESS preserves 1:1 texel coordinates for icon sub-rects.
        const int pitch = textureWidth * 4;
        iTVPTexture2D *texture = _renderManager->CreateTexture2D(
            uploadPixels, pitch, static_cast<unsigned int>(textureWidth),
            static_cast<unsigned int>(textureHeight), TVPTextureFormat::RGBA,
            RENDER_CREATE_TEXTURE_FLAG_NO_COMPRESS);
        if(!texture) {
            _failedNativeAtlases.emplace(atlasKey, true);
            return nullptr;
        }
        configureLinearClampTexture(texture);
        _nativeAtlases.emplace(atlasKey, texture);
        return texture;
    }

    GpuTextureView
    ModuleTextureStore::packOrUploadNeutral(const tTVPBaseBitmap &bitmap) {
        const auto width = static_cast<std::int32_t>(bitmap.GetWidth());
        const auto height = static_cast<std::int32_t>(bitmap.GetHeight());
        const auto pitch = static_cast<std::int32_t>(bitmap.GetPitchBytes());
        const auto *pixels = static_cast<const std::uint8_t *>(
            bitmap.GetScanLine(0));
        if(!pixels || pitch <= 0 || width <= 0 || height <= 0) {
            return {};
        }

        if(!bitmap.Is8BPP() && _dynamicAtlas.canPack(width, height)) {
            const AtlasAllocation alloc =
                _dynamicAtlas.pack(pixels, pitch, width, height, false);
            if(alloc.valid()) {
                return GpuTextureView{ alloc.texture, alloc.rect };
            }
        }
        return uploadStandaloneBitmap(bitmap);
    }

    GpuTextureView
    ModuleTextureStore::uploadStandaloneBitmap(const tTVPBaseBitmap &bitmap) {
        const auto width = static_cast<std::int32_t>(bitmap.GetWidth());
        const auto height = static_cast<std::int32_t>(bitmap.GetHeight());
        const auto pitch = bitmap.GetPitchBytes();
        const auto *pixels = bitmap.GetScanLine(0);
        if(!pixels || pitch <= 0 || width <= 0 || height <= 0) {
            return {};
        }

        iTVPTexture2D *texture = _renderManager->CreateTexture2D(
            pixels, pitch, static_cast<unsigned int>(width),
            static_cast<unsigned int>(height),
            bitmap.Is8BPP() ? TVPTextureFormat::Gray : TVPTextureFormat::RGBA,
            RENDER_CREATE_TEXTURE_FLAG_NO_COMPRESS);
        if(!texture) {
            return {};
        }
        configureLinearClampTexture(texture);
        _standaloneTextures.push_back(texture);
        return GpuTextureView{ texture, AtlasRect{ 0, 0, width, height } };
    }

} // namespace motion::detail
