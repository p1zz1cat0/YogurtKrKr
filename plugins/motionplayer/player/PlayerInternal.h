// Shared internal helpers for the Player implementation.
#pragma once

#include "Player.h"
#include "PlayerCurves.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include "WindowIntf.h"
#include <cstring>
#include <optional>
#include <random>
#include <stdexcept>
#include <unordered_set>
#include <vector>

#include "LayerIntf.h"
#include "LayerBitmapIntf.h"
#include "GraphicsLoaderIntf.h"
#include "tvpgl.h"
#include "../motion/RuntimeSupport.h"
#include "../psb/PsbValueHelpers.h"
#include "../psb/ResourceManager.h"
#include "../emote/SeparateLayerAdaptor.h"
#include "../emote/D3DAdaptor.h"
#include "StorageIntf.h"
#include "ncbind.hpp"
#include "tjsArray.h"
#include "EventIntf.h"
#include "ScriptMgnIntf.h"
#include "../motion/NodeTree.h"
#include "../motion/MotionNode.h"
#include "../emote/EmoteCompatInternal.h"

#define LOGGER spdlog::get("plugin")
#define STUB_WARN(name) LOGGER->warn("Player::" #name "() stub called")

namespace motion {
    namespace internal {

        // Writer-site tag for the env-gated write audit.


        // Return true if a source path is a motion cross-reference
        // (e.g. "motion/title_bg/char_move"), not an image source.
        inline bool isMotionCrossReference(const std::string &src) {
            return src.rfind("motion/", 0) == 0;
        }

        // PSB RL decompression: each RGBA channel is separately RL-compressed.
        // align=1 (palettized, 8-bit indexed):
        //   RLE run:  count = (marker & 0x7F) + 3, repeat 1 byte
        //   Literal:  count = marker + 1, copy count bytes
        // align=4 (no palette, 32-bit RGBA8):
        //   RLE run:  count = (marker & 0x7F) + 3, repeat 4 bytes
        //   Literal:  count = marker + 1, copy count*4 bytes
        // Bytes: any type with data() and size(), e.g. a vector or PSBBytes.
        template <class Bytes>
        std::vector<std::uint8_t>
        decompressPsbRL(const Bytes &compressed,
                        size_t elementCount, int align = 4) {
            const size_t outputSize = elementCount * static_cast<size_t>(align);
            std::vector<std::uint8_t> output(outputSize, 0);

            const auto *src = compressed.data();
            const auto *srcEnd = src + compressed.size();
            auto *dst = output.data();
            const auto *dstEnd = dst + outputSize;

            while(src < srcEnd && dst < dstEnd) {
                const auto marker = *src++;
                if(marker & 0x80) {
                    // RLE run: repeat `align` bytes (count) times
                    const size_t count = (marker & 0x7F) + 3;
                    if(src + align > srcEnd)
                        break;
                    for(size_t i = 0; i < count && dst + align <= dstEnd; i++) {
                        std::memcpy(dst, src, align);
                        dst += align;
                    }
                    src += align;
                } else {
                    // Literal: copy (marker+1)*align bytes verbatim
                    const size_t count =
                        (marker + 1) * static_cast<size_t>(align);
                    if(src + count > srcEnd)
                        break;
                    const size_t n =
                        std::min(count, static_cast<size_t>(dstEnd - dst));
                    std::memcpy(dst, src, n);
                    src += count;
                    dst += n;
                }
            }
            return output;
        }

        // Decode palettized pixels through the palette stored next to the
        // icon. Returns false when the palette holds no complete entry.
        template <class Bytes>
        bool decodePalettizedPsbPixels(
            const Bytes &paletteData,
            const PSB::PSBResource &pixelResource, bool isRLCompressed,
            size_t pixelCount, std::vector<std::uint8_t> &decodedOut,
            bool *outDecodedIsBgra) {
            std::vector<std::uint8_t> indexBuffer;
            if(isRLCompressed) {
                indexBuffer =
                    decompressPsbRL(pixelResource.data, pixelCount, 1);
            } else {
                indexBuffer.resize(pixelCount, 0);
                const size_t copyCount =
                    std::min(pixelCount, pixelResource.data.size());
                std::memcpy(indexBuffer.data(), pixelResource.data.data(),
                            copyCount);
            }

            const size_t paletteEntryCount =
                paletteData.size() / sizeof(tjs_uint32);
            if(paletteEntryCount == 0) {
                return false;
            }

            std::vector<tjs_uint32> rawPalette(paletteEntryCount, 0);
            std::memcpy(rawPalette.data(), paletteData.data(),
                        paletteEntryCount * sizeof(tjs_uint32));
            std::vector<tjs_uint32> bgraPalette(paletteEntryCount, 0);
            TVPReverseRGB(bgraPalette.data(), rawPalette.data(),
                          static_cast<tjs_int>(paletteEntryCount));

            std::vector<tjs_uint32> expandedPixels(pixelCount, 0);
            TVPBLExpand8BitTo32BitPal(
                expandedPixels.data(), indexBuffer.data(),
                static_cast<tjs_int>(pixelCount), bgraPalette.data());

            decodedOut.resize(pixelCount * sizeof(tjs_uint32));
            std::memcpy(decodedOut.data(), expandedPixels.data(),
                        decodedOut.size());
            if(outDecodedIsBgra) {
                *outDecodedIsBgra = true;
            }
            return true;
        }

        // pixelLimit 0 means no limit. A shared atlas icon needs only the
        // rows up to its bottom. The RL stream is sequential, so the prefix
        // decode gives the same bytes. Keep pixelCount full: the raw and
        // compressed auto-detect below must use the full texture size.
        // For raw RGBA the output stays empty and the caller reads the
        // resource data. A copy of the raw atlas for each icon is slow.
        inline bool decodePsbPixelResource(
            const detail::MotionSnapshot &snapshot, const std::string &iconPath,
            const PSB::PSBResource &pixelResource, int width, int height,
            bool isRLCompressed, std::vector<std::uint8_t> &decodedOut,
            bool *outDecodedIsBgra = nullptr, size_t pixelLimit = 0) {
            decodedOut.clear();
            if(outDecodedIsBgra) {
                *outDecodedIsBgra = false;
            }

            if(width <= 0 || height <= 0 || pixelResource.data.empty()) {
                return false;
            }

            const size_t pixelCount =
                static_cast<size_t>(width) * static_cast<size_t>(height);
            const size_t decodePixelCount =
                pixelLimit == 0 ? pixelCount
                                : std::min(pixelLimit, pixelCount);
            const auto palPath = iconPath + "/pal";
            const auto palIt = snapshot.resourcesByPath.find(palPath);
            const bool hasPalette = palIt != snapshot.resourcesByPath.end() &&
                palIt->second && !palIt->second->data.empty();

            if(hasPalette) {
                return decodePalettizedPsbPixels(
                    palIt->second->data, pixelResource, isRLCompressed,
                    decodePixelCount, decodedOut, outDecodedIsBgra);
            }

            const size_t expectedRgbaBytes = pixelCount * 4u;
            // Prefer explicit RL; also auto-detect when payload is smaller than
            // raw RGBA (common for Yuzusoft/E-mote .mtn textures when the
            // "compress" field is missing or not propagated).
            const bool looksCompressed =
                pixelResource.data.size() < expectedRgbaBytes;
            if(isRLCompressed || looksCompressed) {
                decodedOut =
                    decompressPsbRL(pixelResource.data, decodePixelCount, 4);
                if(!decodedOut.empty()) {
                    return true;
                }
            }

            // Raw RGBA needs no decode. Keep decodedOut empty: all callers
            // then read pixelResource.data directly. A copy here costs a full
            // atlas copy for each icon that is cut from that atlas.
            if(pixelResource.data.size() >= expectedRgbaBytes) {
                return true;
            }

            return false;
        }

        constexpr double kMotionFramesPerMillisecond = 60.0 / 1000.0;

        inline std::string basenameWithoutExtension(const std::string &value) {
            const auto slash = value.find_last_of("/\\");
            const auto fileName =
                slash == std::string::npos ? value : value.substr(slash + 1);
            const auto dot = fileName.find_last_of('.');
            return dot == std::string::npos ? fileName
                                            : fileName.substr(0, dot);
        }

        inline std::shared_ptr<detail::MotionSnapshot>
        cacheMotion(detail::PlayerRuntime &runtime,
                    const std::string &requestKey,
                    const std::string &resolvedKey,
                    const std::shared_ptr<detail::MotionSnapshot> &snapshot) {
            if(!snapshot) {
                return nullptr;
            }
            if(!requestKey.empty()) {
                runtime.motionsByKey.emplace(requestKey, snapshot);
            }
            if(!resolvedKey.empty()) {
                runtime.motionsByKey.emplace(resolvedKey, snapshot);
            }
            if(!snapshot->path.empty()) {
                runtime.motionsByKey.emplace(snapshot->path, snapshot);
            }
            return snapshot;
        }

        inline bool sameMotionSnapshot(
            const std::shared_ptr<detail::MotionSnapshot> &left,
            const std::shared_ptr<detail::MotionSnapshot> &right) {
            if(!left || !right) {
                return false;
            }
            if(left.get() == right.get()) {
                return true;
            }
            if(left->moduleValue.Type() != tvtObject ||
               right->moduleValue.Type() != tvtObject) {
                return false;
            }
            return left->moduleValue.AsObjectNoAddRef() ==
                right->moduleValue.AsObjectNoAddRef();
        }

        inline std::shared_ptr<detail::MotionSnapshot>
        activateMotion(detail::PlayerRuntime &runtime,
                       const std::shared_ptr<detail::MotionSnapshot> &snapshot,
                       ResourceManager *resourceManager = nullptr) {
            ++runtime.motionGeneration;
            runtime.activeMotion = snapshot;
            runtime.inheritedProject.reset();
            runtime.activeMotionHasPrivateComposition = false;
            runtime.logicalScreen = snapshot
                ? snapshot->compiled->screenSize()
                : detail::ScreenSize{};
            // Node indices are reused after every motion rebuild. Retained
            // command layers must not become the next motion's pixels merely
            // because source and geometry happen to match, so the entry is
            // dropped whole.
            runtime.renderExecutor.clearCache();
            runtime.variables.bindMotion(snapshot ? snapshot->compiled
                                                  : nullptr);
            runtime.timelines.clear();
            runtime.playingTimelineLabels.clear();
            runtime.hasLastPreparedDrawBounds = false;
            // Reset the persistent node tree: keep the root node and drop
            // runtime children so buildNodeTree rebuilds them for the new
            // motion.
            if(resourceManager) {
                for(size_t i = 1; i < runtime.nodes.size(); ++i) {
                    resourceManager->releaseLayerId(runtime.nodes[i].layerId1);
                    resourceManager->releaseLayerId(runtime.nodes[i].layerId2);
                }
            }
            detail::resetNodeTreeKeepRoot(runtime);
            runtime.parameterEntries.clear();
            runtime.activeClip = nullptr;
            runtime.nodeMotion = snapshot ? snapshot->compiled : nullptr;
            runtime.scriptLayers = snapshot ? snapshot->scriptLayers : nullptr;
            runtime.lazyScriptDocument.reset();
            runtime.lazyScriptLayers.clear();
            runtime.isEmoteMode = runtime.nodeMotion &&
                runtime.nodeMotion->rootType() == 1;
            if(snapshot) {
                detail::primeTimelineStates(runtime.timelines, *snapshot);
            }
            return snapshot;
        }

        inline std::shared_ptr<detail::MotionSnapshot>
        resolveMotion(detail::PlayerRuntime &runtime, const ttstr &name,
                      const ResourceManager *resourceManager) {
            const auto requestKey = detail::narrow(name);
            if(requestKey.empty()) {
                return nullptr;
            }

            if(const auto it = runtime.motionsByKey.find(requestKey);
               it != runtime.motionsByKey.end()) {
                return it->second;
            }

            const auto candidates = detail::buildMotionLookupCandidates(name);
            ttstr resolved;
            if(detail::resolveExistingPath(candidates, resolved)) {
                const auto resolvedKey = detail::narrow(resolved);
                if(const auto it = runtime.motionsByKey.find(resolvedKey);
                   it != runtime.motionsByKey.end()) {
                    runtime.motionsByKey.emplace(requestKey, it->second);
                    return it->second;
                }

                if(resourceManager != nullptr) {
                    const auto loaded = resourceManager->load(resolved);
                    if(const auto snapshot =
                           detail::lookupModuleSnapshot(loaded)) {
                        return cacheMotion(runtime, requestKey, resolvedKey,
                                           snapshot);
                    }
                } else if(const auto snapshot = detail::loadMotionSnapshot(
                              resolved, ResourceManager::getEmotePSBDecryptSeed())) {
                    return cacheMotion(runtime, requestKey, resolvedKey,
                                       snapshot);
                }
            } else if(static std::unordered_set<std::string> loggedMisses;
                      LOGGER && loggedMisses.insert(requestKey).second) {
                // Forensic: a motion cross-reference that resolved to no
                // storage. Shows what the resolver was asked for and how much
                // was already cached when the storage load was attempted.
                // Log each key one time: a child layer retries the lookup on
                // each frame.
                LOGGER->warn(
                    "emote.motion.miss key='{}' cached={} storageResolved=0",
                    requestKey, runtime.motionsByKey.size());
            }

            // Fallback: use only modules that are already loaded. Do not call
            // load() here. load() opens the storage, and a missing storage
            // throws "Cannot open storage" up to the game script. Game data
            // can refer to a motion in a file that the scene did not load
            // (RIDDLE JOKER sd103.mtn refers to motion/SD102/AAemo). Then
            // return nullptr, so that the child layer draws nothing.
            if(resourceManager != nullptr) {
                for(const auto &candidate : candidates) {
                    const auto loaded = resourceManager->findLoaded(candidate);
                    if(const auto snapshot =
                           detail::lookupModuleSnapshot(loaded)) {
                        return cacheMotion(runtime, requestKey,
                                           detail::narrow(candidate), snapshot);
                    }
                }
            }

            return nullptr;
        }

        inline std::vector<ttstr>
        buildSourceCandidates(const detail::PlayerRuntime &runtime,
                              const ttstr &name) {
            std::vector<ttstr> candidates;
            if(name.IsEmpty()) {
                return candidates;
            }

            candidates.push_back(name);
            const auto requestKey = detail::narrow(name);
            if(!runtime.activeMotion) {
                return candidates;
            }

            const auto baseDir = TVPExtractStoragePath(
                detail::widen(runtime.activeMotion->path));
            for(const auto &candidate :
                runtime.activeMotion->sourceCandidates) {
                if(candidate == requestKey ||
                   basenameWithoutExtension(candidate) == requestKey) {
                    candidates.emplace_back(detail::widen(candidate));
                    detail::appendEmbeddedSourceCandidates(
                        *runtime.activeMotion, candidate, candidates);
                    if(!baseDir.IsEmpty() &&
                       candidate.find('/') == std::string::npos &&
                       candidate.find('\\') == std::string::npos) {
                        candidates.emplace_back(baseDir +
                                                detail::widen(candidate));
                    }
                }
            }

            return candidates;
        }

        inline const detail::TimelineState *
        nthPlayingTimeline(const detail::PlayerRuntime &runtime, tjs_int idx) {
            if(idx < 0) {
                return nullptr;
            }
            if(static_cast<size_t>(idx) >=
               runtime.playingTimelineLabels.size()) {
                return nullptr;
            }
            const auto it =
                runtime.timelines.find(runtime.playingTimelineLabels[idx]);
            return it != runtime.timelines.end() ? &it->second : nullptr;
        }

        inline bool getObjectProperty(const tTJSVariant &object,
                                      const tjs_char *name,
                                      tTJSVariant &result) {
            result.Clear();
            if(object.Type() != tvtObject ||
               object.AsObjectNoAddRef() == nullptr) {
                return false;
            }
            const auto closure = object.AsObjectClosureNoAddRef();
            iTJSDispatch2 *dispatch =
                closure.Object ? closure.Object : object.AsObjectNoAddRef();
            iTJSDispatch2 *objthis =
                closure.ObjThis ? closure.ObjThis : dispatch;
            return TJS_SUCCEEDED(
                dispatch->PropGet(0, name, nullptr, &result, objthis));
        }

        inline tjs_int getObjectCount(const tTJSVariant &object) {
            tTJSVariant count;
            return getObjectProperty(object, TJS_W("count"), count)
                ? count.AsInteger()
                : 0;
        }

        inline bool tryGetLayerObject(const tTJSVariant &value,
                                      tTJSNI_BaseLayer *&layer) {
            layer = nullptr;
            if(value.Type() != tvtObject ||
               value.AsObjectNoAddRef() == nullptr) {
                return false;
            }

            iTJSDispatch2 *obj = value.AsObjectNoAddRef();
            if(TJS_SUCCEEDED(obj->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance **>(&layer))) &&
               layer != nullptr) {
                return true;
            }

            // Fallback: try via closure's Object member (may differ from
            // AsObjectNoAddRef for certain TJS value representations)
            const auto closure = value.AsObjectClosureNoAddRef();
            if(closure.Object && closure.Object != obj) {
                return TJS_SUCCEEDED(closure.Object->NativeInstanceSupport(
                           TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                           reinterpret_cast<iTJSNativeInstance **>(&layer))) &&
                    layer != nullptr;
            }

            return false;
        }

        // Resolve a native Layer dispatch directly from the variant object.
        // Do not chase ObjThis, SeparateLayerAdaptor owner, or TJS properties.
        inline iTJSDispatch2 *
        tryResolveLayerDispatch(const tTJSVariant &value) {
            if(value.Type() != tvtObject ||
               value.AsObjectNoAddRef() == nullptr) {
                return nullptr;
            }

            iTJSDispatch2 *obj = value.AsObjectNoAddRef();
            tTJSNI_BaseLayer *layer = nullptr;
            if(TJS_SUCCEEDED(obj->NativeInstanceSupport(
                   TJS_NIS_GETINSTANCE, tTJSNC_Layer::ClassID,
                   reinterpret_cast<iTJSNativeInstance **>(&layer))) &&
               layer) {
                return obj;
            }

            return nullptr;
        }

        inline iTJSDispatch2 *
        tryResolveSeparateAdaptorOwner(const tTJSVariant &value) {
            return tryResolveLayerDispatch(value);
        }

        inline bool getArrayItem(const tTJSVariant &object, tjs_int index,
                                 tTJSVariant &result) {
            result.Clear();
            if(object.Type() != tvtObject ||
               object.AsObjectNoAddRef() == nullptr) {
                return false;
            }
            return TJS_SUCCEEDED(object.AsObjectNoAddRef()->PropGetByNum(
                TJS_IGNOREPROP, index, &result, object.AsObjectNoAddRef()));
        }

        struct DictionaryEnumerator : public tTJSDispatch {
            std::vector<std::pair<ttstr, tTJSVariant>> entries;

            tjs_error FuncCall(tjs_uint32, const tjs_char *, tjs_uint32 *,
                               tTJSVariant *result, tjs_int numparams,
                               tTJSVariant **param, iTJSDispatch2 *) override {
                if(numparams < 3) {
                    return TJS_E_BADPARAMCOUNT;
                }

                const tjs_uint32 flags =
                    static_cast<tjs_uint32>(param[1]->AsInteger());
                if(flags & TJS_HIDDENMEMBER) {
                    if(result) {
                        *result = static_cast<tjs_int>(1);
                    }
                    return TJS_S_OK;
                }

                entries.emplace_back(ttstr(*param[0]), *param[2]);
                if(result) {
                    *result = static_cast<tjs_int>(1);
                }
                return TJS_S_OK;
            }
        };

        // -----------------------------------------------------------------
        // Layer-API based rendering (no OpenCV dependency, used in web build)
        // -----------------------------------------------------------------

        // Read width/height from a PSB icon-like node. Falls back to
        // truncated_width/truncated_height when the primary size is not
        // positive, matching the original inline fallback order.
        inline void readPsbIconSize(PSB::PSBView node, int &outWidth,
                                    int &outHeight) {
            if(auto w = node["width"].number())
                outWidth = static_cast<int>(*w);
            if(auto h = node["height"].number())
                outHeight = static_cast<int>(*h);
            if(outWidth <= 0) {
                if(auto tw = node["truncated_width"].number())
                    outWidth = static_cast<int>(*tw);
            }
            if(outHeight <= 0) {
                if(auto th = node["truncated_height"].number())
                    outHeight = static_cast<int>(*th);
            }
        }

        // Parse a "blank/w:h:ox:oy" source. This defines a pure layout rect
        // used by E-mote mesh parents (for example eye_pos). No pixel
        // resource exists; only dimensions and origin are populated so mesh
        // coordinates stay in real units. Returns true when the source has
        // the blank/ prefix.
        inline bool readBlankSourceSize(const std::string &source,
                                        int &outWidth, int &outHeight,
                                        double &outOriginX,
                                        double &outOriginY) {
            if(source.rfind("blank/", 0) != 0) {
                return false;
            }
            const auto body = source.substr(6);
            double vals[4] = { 0.0, 0.0, 0.0, 0.0 };
            size_t start = 0;
            int count = 0;
            while(start <= body.size() && count < 4) {
                const size_t colon = body.find(':', start);
                const auto token = colon == std::string::npos
                    ? body.substr(start)
                    : body.substr(start, colon - start);
                if(!token.empty()) {
                    try {
                        vals[count] = std::stod(token);
                    } catch(...) {
                        vals[count] = 0.0;
                    }
                }
                ++count;
                if(colon == std::string::npos) {
                    break;
                }
                start = colon + 1;
            }
            if(count >= 2 && vals[0] > 0.0 && vals[1] > 0.0) {
                outWidth = static_cast<int>(vals[0]);
                outHeight = static_cast<int>(vals[1]);
                if(count >= 3) {
                    outOriginX = vals[2];
                }
                if(count >= 4) {
                    outOriginY = vals[3];
                }
            }
            return true;
        }

        inline bool hasPathSuffix(const std::string &path,
                                  const std::string &suffix) {
            return path.size() >= suffix.size() &&
                path.compare(path.size() - suffix.size(), suffix.size(),
                             suffix) == 0;
        }

        // Check that a texture resource can hold the icon region.
        inline bool textureRegionUsable(const PSB::PSBResource *resource,
                                        int textureWidth, int textureHeight,
                                        int iconLeft, int iconTop,
                                        int outWidth, int outHeight) {
            return resource && !resource->data.empty() &&
                textureWidth > 0 && textureHeight > 0 && iconLeft >= 0 &&
                iconTop >= 0 && iconLeft <= textureWidth - outWidth &&
                iconTop <= textureHeight - outHeight;
        }

        // A raw region borrows rows from the resource. Keep the snapshot
        // alive until the bitmap is complete. Decoded icons own their bytes.
        struct PsbIconPixels {
            std::vector<std::uint8_t> decoded;
            bool bgra = false;
            const std::uint8_t *rawAtlas = nullptr;
            size_t atlasPitch = 0;
        };

        inline const PSB::PSBResource *tryReadTextureIconRegion(
            const detail::MotionSnapshot &snapshot,
            PSB::PSBView textureNode,
            const std::string &texturePath, int iconLeft, int iconTop,
            int outWidth, int outHeight, PsbIconPixels &pixels) {
            if(!textureNode || outWidth <= 0 || outHeight <= 0) {
                return nullptr;
            }
            int textureWidth = 0;
            int textureHeight = 0;
            readPsbIconSize(textureNode, textureWidth, textureHeight);

            const auto texturePixelPath = texturePath + "/pixel";
            auto textureResIt =
                snapshot.resourcesByPath.find(texturePixelPath);
            const PSB::PSBResource *textureResource =
                textureResIt == snapshot.resourcesByPath.end()
                ? nullptr
                : textureResIt->second.get();
            if(!textureRegionUsable(textureResource, textureWidth,
                                    textureHeight, iconLeft, iconTop,
                                    outWidth, outHeight)) {
                return nullptr;
            }

            bool texturePixelsAreBgra = false;
            std::vector<std::uint8_t> texturePixels;
            const auto textureCompress = textureNode["compress"].string();
            // Prefix ends at icon bottom. Raw path still needs full texture.
            const size_t pixelLimit = static_cast<size_t>(iconTop + outHeight) *
                static_cast<size_t>(textureWidth);
            decodePsbPixelResource(snapshot, texturePath, *textureResource,
                                   textureWidth, textureHeight,
                                   textureCompress == "RL", texturePixels,
                                   &texturePixelsAreBgra, pixelLimit);
            const size_t pitch = static_cast<size_t>(textureWidth) * 4u;
            const size_t offset = static_cast<size_t>(iconTop) * pitch +
                static_cast<size_t>(iconLeft) * 4u;
            if(texturePixels.empty()) {
                const auto count = static_cast<std::uint64_t>(textureWidth) *
                    textureHeight;
                if(textureResource->data.size() / 4u < count) {
                    return nullptr;
                }
                pixels.rawAtlas = textureResource->data.data() + offset;
                pixels.atlasPitch = pitch;
                return textureResource;
            }
            if(texturePixels.size() < pixelLimit * 4u) {
                return nullptr;
            }
            const size_t stride = static_cast<size_t>(outWidth) * 4u;
            pixels.decoded.resize(stride * outHeight);
            for(int y = 0; y < outHeight; ++y) {
                std::memcpy(pixels.decoded.data() + y * stride,
                            texturePixels.data() + offset + y * pitch, stride);
            }
            pixels.bgra = texturePixelsAreBgra;
            return textureResource;
        }

        // Fallback for older local assets that carry per-icon pixels.
        // Returns true and sets outResource when a pixel entry was found.
        inline bool tryFindIconPixelResource(
            const detail::MotionSnapshot &snapshot,
            PSB::PSBView iconNode,
            const std::string &iconPath, int outWidth, int outHeight,
            PsbIconPixels &pixels, const PSB::PSBResource *&outResource) {
            const auto pixelPath = iconPath + "/pixel";
            auto resIt = snapshot.resourcesByPath.find(pixelPath);
            if(resIt == snapshot.resourcesByPath.end() ||
               resIt->second->data.empty() || outWidth <= 0 ||
               outHeight <= 0) {
                return false;
            }
            auto compressStr = iconNode["compress"].string();
            decodePsbPixelResource(snapshot, iconPath, *resIt->second, outWidth,
                                   outHeight, compressStr == "RL",
                                   pixels.decoded, &pixels.bgra);
            outResource = resIt->second.get();
            return true;
        }

        // Strategy 1: parse src/<group>/<name> and navigate directly to
        // source/<group>/icon/<name> in the PSB tree. Returns true when the
        // search is handled here (outResource may stay nullptr for a
        // geometry-only query); false means the caller should fall through
        // to the suffix search. Output dimensions and origin are written
        // along the way, exactly as the inline code did.
        inline bool tryFindSrcPSBResource(
            const detail::MotionSnapshot &snapshot,
            const std::string &source, int &outWidth, int &outHeight,
            double &outOriginX, double &outOriginY, PsbIconPixels *pixels,
            const PSB::PSBResource *&outResource) {
            outResource = nullptr;
            if(source.rfind("src/", 0) != 0 || !snapshot.document) {
                return false;
            }
            // Parse "src/<group>/<name>" -> group, name
            const auto afterSrc = source.substr(4); // skip "src/"
            const auto slash = afterSrc.find('/');
            if(slash == std::string::npos) {
                return false;
            }
            const auto group = afterSrc.substr(0, slash);
            const auto name = afterSrc.substr(slash + 1);
            // Navigate: source/<group>/icon/<name>
            const auto iconPath = "source/" + group + "/icon/" + name;
            const auto iconNode =
                detail::navigateDictionaryPath(snapshot.root(), iconPath);
            if(!iconNode) {
                return false;
            }
            readPsbIconSize(iconNode, outWidth, outHeight);
            // Read origin (anchor point) from the icon node.
            if(auto ox = iconNode["originX"].number())
                outOriginX = *ox;
            if(auto oy = iconNode["originY"].number())
                outOriginY = *oy;

            // Geometry evaluation only consumes the immutable dimensions
            // and origin. Returning here avoids decompressing the shared
            // atlas once per node merely to calculate four vertices.
            if(!pixels) {
                return outWidth > 0 && outHeight > 0;
            }

            const auto iconLeft = static_cast<int>(
                iconNode["left"].number().value_or(0.0));
            const auto iconTop = static_cast<int>(
                iconNode["top"].number().value_or(0.0));
            const auto texturePath = "source/" + group + "/texture";
            auto textureNode =
                detail::navigateDictionaryPath(snapshot.root(), texturePath);
            outResource = tryReadTextureIconRegion(
                snapshot, textureNode, texturePath, iconLeft, iconTop,
                outWidth, outHeight, *pixels);
            if(outResource) {
                return true;
            }
            return tryFindIconPixelResource(
                snapshot, iconNode, iconPath, outWidth, outHeight,
                *pixels, outResource);
        }

        // Strategy 2 (fallback): search resourcesByPath for a key ending
        // with /<baseName>/pixel.
        inline const PSB::PSBResource *findFallbackPSBResource(
            const detail::MotionSnapshot &snapshot,
            const std::string &source, int &outWidth, int &outHeight,
            PsbIconPixels *pixels) {
            const auto lastSlash = source.rfind('/');
            const auto baseName = (lastSlash != std::string::npos)
                ? source.substr(lastSlash + 1)
                : source;

            for(const auto &[resPath, resource] :
                snapshot.resourcesByPath) {
                const auto targetSuffix = "/" + baseName + "/pixel";
                if(!hasPathSuffix(resPath, targetSuffix)) {
                    continue;
                }
                // Found the pixel resource: read dims from parent node.
                const auto parentPath =
                    resPath.substr(0, resPath.size() - 6); // strip "/pixel"
                if(snapshot.document) {
                    const auto node = detail::navigateDictionaryPath(
                        snapshot.root(), parentPath);
                    if(node) {
                        readPsbIconSize(node, outWidth, outHeight);
                        auto compressStr = node["compress"].string();
                        if(pixels && outWidth > 0 && outHeight > 0) {
                            decodePsbPixelResource(
                                snapshot, parentPath, *resource, outWidth,
                                outHeight, compressStr == "RL",
                                pixels->decoded, &pixels->bgra);
                        }
                    }
                }
                if(outWidth > 0 && outHeight > 0 &&
                   !resource->data.empty()) {
                    return resource.get();
                }
            }
            return nullptr;
        }

        // Omit pixels for geometry queries. Do not decode the atlas then.
        inline const PSB::PSBResource *findPSBResourceBySourceName(
            const detail::MotionSnapshot &snapshot, const std::string &source,
            int &outWidth, int &outHeight, double &outOriginX,
            double &outOriginY, PsbIconPixels *pixels = nullptr) {
            outWidth = 0;
            outHeight = 0;
            outOriginX = 0.0;
            outOriginY = 0.0;
            if(pixels) {
                *pixels = {};
            }
            if(source.empty() || isMotionCrossReference(source)) {
                return nullptr;
            }
            if(readBlankSourceSize(source, outWidth, outHeight,
                                   outOriginX, outOriginY)) {
                return nullptr;
            }
            const PSB::PSBResource *srcResource = nullptr;
            if(tryFindSrcPSBResource(snapshot, source, outWidth,
                                     outHeight, outOriginX, outOriginY,
                                     pixels, srcResource)) {
                return srcResource;
            }
            return findFallbackPSBResource(snapshot, source, outWidth,
                                           outHeight, pixels);
        }

    } // namespace internal
} // namespace motion
