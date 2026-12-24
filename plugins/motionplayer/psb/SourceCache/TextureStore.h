#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "DynamicAtlas.h"

class iTVPRenderManager;
class iTVPTexture2D;
class tTVPBaseBitmap;

namespace motion::detail {

    struct MotionSnapshot;

    struct GpuTextureView {
        iTVPTexture2D *texture = nullptr;
        AtlasRect srcRect{};

        bool valid() const noexcept {
            return texture != nullptr && !srcRect.empty();
        }
    };

    struct TextureStoreStats {
        std::size_t nativeAtlasCount = 0;
        std::size_t dynamicAtlasPages = 0;
        std::size_t standaloneTextureCount = 0;
        std::size_t resolvedEntryCount = 0;
    };

    // Owns shared GPU textures for one MotionSnapshot and releases them when
    // the snapshot dies or the active render manager changes.
    class ModuleTextureStore {
    public:
        ModuleTextureStore() = default;
        ~ModuleTextureStore();

        ModuleTextureStore(const ModuleTextureStore &) = delete;
        ModuleTextureStore &operator=(const ModuleTextureStore &) = delete;
        ModuleTextureStore(ModuleTextureStore &&) = delete;
        ModuleTextureStore &operator=(ModuleTextureStore &&) = delete;

        static std::shared_ptr<ModuleTextureStore>
        forSnapshot(const MotionSnapshot &snapshot);

        GpuTextureView resolve(const MotionSnapshot &snapshot,
                               const std::string &sourceKey, int blendMode,
                               const std::array<std::uint32_t, 4> &packedColors);
        TextureStoreStats stats() const noexcept;
        void clear();

    private:
        struct EntryKey {
            std::string sourceKey;
            int blendMode = 0;
            std::array<std::uint32_t, 4> packedColors{};

            bool operator==(const EntryKey &other) const noexcept {
                return blendMode == other.blendMode &&
                    packedColors == other.packedColors &&
                    sourceKey == other.sourceKey;
            }
        };

        struct EntryKeyHash {
            std::size_t operator()(const EntryKey &key) const noexcept;
        };

        struct NativeAtlasKey {
            const void *owner = nullptr;
            std::string texturePath;

            bool operator==(const NativeAtlasKey &other) const noexcept {
                return owner == other.owner && texturePath == other.texturePath;
            }
        };

        struct NativeAtlasKeyHash {
            std::size_t operator()(const NativeAtlasKey &key) const noexcept;
        };

        void syncRenderManager(iTVPRenderManager *manager);
        bool tryResolveNativeAtlas(const MotionSnapshot &snapshot,
                                   const std::string &sourceKey,
                                   GpuTextureView &outView);
        bool tryResolveNativeAtlasInSnapshot(const MotionSnapshot &owner,
                                             const std::string &sourceKey,
                                             GpuTextureView &outView);
        iTVPTexture2D *ensureNativeAtlas(const MotionSnapshot &owner,
                                         const std::string &texturePath,
                                         const void *textureResourcePtr,
                                         int textureWidth, int textureHeight,
                                         bool isRLCompressed);
        GpuTextureView packOrUploadNeutral(const tTVPBaseBitmap &bitmap);
        GpuTextureView uploadStandaloneBitmap(const tTVPBaseBitmap &bitmap);

        iTVPRenderManager *_renderManager = nullptr;
        DynamicAtlas _dynamicAtlas;
        std::unordered_map<EntryKey, GpuTextureView, EntryKeyHash> _entries;
        std::unordered_map<std::string, GpuTextureView> _neutralEntries;
        std::unordered_map<NativeAtlasKey, iTVPTexture2D *, NativeAtlasKeyHash>
            _nativeAtlases;
        std::unordered_map<NativeAtlasKey, bool, NativeAtlasKeyHash>
            _failedNativeAtlases;
        std::vector<iTVPTexture2D *> _standaloneTextures;
    };

} // namespace motion::detail
