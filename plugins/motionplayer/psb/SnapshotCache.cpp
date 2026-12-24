//
// Process-level PSB snapshot registry, ownership ref-counts, and LRU cache.
//

#include "SnapshotCache.h"
#include "tjsDictionary.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <spdlog/spdlog.h>

#include "../emote/LogoChainTrace.h"
#include "../motion/CompiledMotion.h"
#include "PsbSnapshotScanner.h"
#include "PsbValueHelpers.h"
#include "ResourceManager.h"
#include "SnapshotCache/DiskStore.h"
#include "SnapshotCache/Fingerprint.h"
#include "StorageIntf.h"
#include "psbfile/PSBMediaRegistry.h"

#define LOGGER spdlog::get("plugin")

namespace motion::detail {

    namespace {

        using Document = std::shared_ptr<const PSB::PSBDocument>;

        tTJSVariant createDeferredDictionary(const Document &document,
                                             PSB::PSBView source);

        // Scripts read few keys of large dictionaries. Thus each dictionary
        // level converts a member only when a script reads it.
        class MotionModuleField final : public TJS::tTJSDeferredMember {
        public:
            MotionModuleField(Document document, PSB::PSBView value) :
                document_(std::move(document)), value_(value) {}

            tTJSVariant Evaluate() const override {
                return value_.isDictionary()
                    ? createDeferredDictionary(document_, value_)
                    : value_.toTJSVal();
            }

        private:
            Document document_;
            PSB::PSBView value_;
        };

        tTJSVariant createDeferredDictionary(const Document &document,
                                             PSB::PSBView source) {
            auto *dictionary = static_cast<TJS::tTJSCustomObject *>(
                TJSCreateDictionaryObject());
            tTJSVariant result(dictionary, dictionary);
            dictionary->Release();
            for(const auto [name, value] : source.members()) {
                if(!value) {
                    continue;
                }
                const ttstr key{ std::string(name) };
                auto *field = new MotionModuleField(document, value);
                dictionary->SetDeferredMember(key.c_str(), field);
                field->Release();
            }
            return result;
        }

        std::mutex &snapshotRegistryMutex() {
            static std::mutex mutex;
            return mutex;
        }

        std::unordered_map<const iTJSDispatch2 *,
                           std::shared_ptr<MotionSnapshot>> &
        snapshotRegistry() {
            static std::unordered_map<const iTJSDispatch2 *,
                                      std::shared_ptr<MotionSnapshot>>
                registry;
            return registry;
        }

        // Process-global index from (placed storage path, decrypt
        // configuration) back to the parsed snapshot. The registry and this
        // index remain reachable while any ResourceManager State owns the
        // module; the last owner release drops both. ResourceManager instances
        // are recreated during KAG layer transfers, so a per-manager cache
        // would parse the same PSB repeatedly.
        std::unordered_map<std::string, std::shared_ptr<MotionSnapshot>> &
        snapshotPathIndex() {
            static std::unordered_map<std::string,
                                      std::shared_ptr<MotionSnapshot>>
                index;
            return index;
        }

        std::unordered_map<const iTJSDispatch2 *, std::size_t> &
        snapshotOwnerCounts() {
            static std::unordered_map<const iTJSDispatch2 *, std::size_t>
                owners;
            return owners;
        }

        void eraseSnapshotPathEntries(
            const std::shared_ptr<MotionSnapshot> &snapshot) {
            if(!snapshot) {
                return;
            }
            for(auto it = snapshotPathIndex().begin();
                it != snapshotPathIndex().end();) {
                if(it->second == snapshot) {
                    it = snapshotPathIndex().erase(it);
                } else {
                    ++it;
                }
            }
        }

        // Session-scoped retention. The game constructs a fresh ResourceManager
        // per KAG layer transfer and drops the old one, so an index that only
        // lives as long as its owners made every re-appearance re-parse the
        // same PSB (NEKOPARA Vol.1 re-parsed one path nine times in a single
        // scene: ~60 ms of PSB parse plus a full clip/node init on the render
        // thread, per appearance). Retained entries are bounded by
        // kRetainedSnapshotLimit, least recently used first, and every entry
        // whose decrypt configuration is no longer current is dropped because
        // its bytes were decoded under a different seed/callback.
        constexpr std::size_t kRetainedSnapshotLimit = 8;

        std::vector<std::string> &snapshotRetentionOrder() {
            static std::vector<std::string> order;
            return order;
        }

        void touchRetainedSnapshotLocked(const std::string &cacheKey) {
            auto &order = snapshotRetentionOrder();
            order.erase(std::remove(order.begin(), order.end(), cacheKey),
                        order.end());
            order.insert(order.begin(), cacheKey);
        }

        std::size_t snapshotOwnerCount(const iTJSDispatch2 *object) {
            const auto it = snapshotOwnerCounts().find(object);
            return it == snapshotOwnerCounts().end() ? 0u : it->second;
        }

        // seed + decrypt-configuration generation, i.e. the cache key without
        // the path. Entries sharing it can reuse bytes across paths.
        std::string snapshotConfigurationPrefix(const std::string &cacheKey) {
            const auto seedEnd = cacheKey.find('\n');
            if(seedEnd == std::string::npos) {
                return cacheKey;
            }
            const auto generationEnd = cacheKey.find('\n', seedEnd + 1);
            return generationEnd == std::string::npos
                ? cacheKey
                : cacheKey.substr(0, generationEnd + 1);
        }

        bool snapshotIsRetainable(const std::string &cacheKey) {
            const auto it = snapshotPathIndex().find(cacheKey);
            if(it == snapshotPathIndex().end() || !it->second ||
               it->second->moduleValue.Type() != tvtObject) {
                return false;
            }
            auto *object = it->second->moduleValue.AsObjectNoAddRef();
            return object != nullptr && snapshotOwnerCount(object) == 0;
        }

        void dropRetainedSnapshotLocked(const std::string &cacheKey) {
            auto &order = snapshotRetentionOrder();
            order.erase(std::remove(order.begin(), order.end(), cacheKey),
                        order.end());
            auto &index = snapshotPathIndex();
            const auto it = index.find(cacheKey);
            if(it == index.end()) {
                return;
            }
            const auto snapshot = it->second;
            index.erase(it);
            if(snapshot && snapshot->moduleValue.Type() == tvtObject) {
                if(auto *object = snapshot->moduleValue.AsObjectNoAddRef()) {
                    if(snapshotOwnerCount(object) == 0) {
                        snapshotRegistry().erase(object);
                        snapshotOwnerCounts().erase(object);
                    }
                }
            }
        }

        void
        evictRetainedSnapshotsLocked(const std::string &configurationPrefix) {
            std::vector<std::string> doomed;
            std::size_t kept = 0;
            for(const auto &cacheKey : snapshotRetentionOrder()) {
                const auto it = snapshotPathIndex().find(cacheKey);
                if(it == snapshotPathIndex().end() || !it->second) {
                    doomed.push_back(cacheKey); // unregistered elsewhere
                    continue;
                }
                if(!snapshotIsRetainable(cacheKey)) {
                    continue; // still owned by a live manager
                }
                const bool currentConfiguration =
                    cacheKey.compare(0, configurationPrefix.size(),
                                     configurationPrefix) == 0;
                if(!currentConfiguration || kept >= kRetainedSnapshotLimit) {
                    doomed.push_back(cacheKey);
                } else {
                    ++kept;
                }
            }
            for(const auto &cacheKey : doomed) {
                dropRetainedSnapshotLocked(cacheKey);
            }
        }

        void touchSnapshotPathEntries(
            const std::shared_ptr<MotionSnapshot> &snapshot) {
            if(!snapshot) {
                return;
            }
            for(const auto &[cacheKey, indexed] : snapshotPathIndex()) {
                if(indexed == snapshot) {
                    touchRetainedSnapshotLocked(cacheKey);
                }
            }
        }

        // Key for snapshotPathIndex(). Resolves the request through the
        // storage layer first so the same PSB reaches the same key whether a
        // caller passed a raw request or an already placed path. The decrypt
        // configuration generation changes whenever the seed or callback
        // changes, so cached bytes cannot cross decrypt configurations.
        std::string snapshotCacheKey(const ttstr &path, tjs_int decryptSeed,
                                     std::uint64_t decryptGeneration) {
            std::string placed = path.AsStdString();
            if(const ttstr resolved = TVPGetPlacedPath(path);
               !resolved.IsEmpty()) {
                placed = resolved.AsStdString();
            }
            return std::to_string(decryptSeed) + "\n" +
                std::to_string(decryptGeneration) + "\n" + lowercase(placed);
        }

        std::shared_ptr<MotionSnapshot> publishSnapshot(
            const std::string &cacheKey,
            const std::shared_ptr<MotionSnapshot> &snapshot) {
            if(!snapshot || snapshot->moduleValue.Type() != tvtObject ||
               snapshot->moduleValue.AsObjectNoAddRef() == nullptr) {
                return snapshot;
            }

            std::lock_guard lock(snapshotRegistryMutex());
            if(const auto it = snapshotPathIndex().find(cacheKey);
               it != snapshotPathIndex().end()) {
                touchRetainedSnapshotLocked(cacheKey);
                return it->second;
            }

            auto *object = snapshot->moduleValue.AsObjectNoAddRef();
            snapshotRegistry()[object] = snapshot;
            snapshotOwnerCounts().try_emplace(object, 0);
            snapshotPathIndex()[cacheKey] = snapshot;
            touchRetainedSnapshotLocked(cacheKey);
            evictRetainedSnapshotsLocked(snapshotConfigurationPrefix(cacheKey));
            return snapshot;
        }

        void appendResourceAlias(MotionSnapshot &snapshot, const ttstr &alias) {
            const auto raw = alias.AsStdString();
            if(raw.empty()) {
                return;
            }
            appendUnique(snapshot.resourceAliases, raw);
        }

        std::vector<ttstr> uniqueContainers(const ttstr &path) {
            std::vector<ttstr> containers{ path };
            const ttstr name = TVPExtractStorageName(path);
            if(name != path) {
                containers.push_back(name);
            }
            return containers;
        }

        struct AtomicCacheStats {
            std::atomic<std::uint64_t> inProcessHits{ 0 };
            std::atomic<std::uint64_t> diskHits{ 0 };
            std::atomic<std::uint64_t> diskMisses{ 0 };
            std::atomic<std::uint64_t> diskCorruptRejects{ 0 };
            std::atomic<std::uint64_t> diskWriteSuccess{ 0 };
            std::atomic<std::uint64_t> diskWriteFailures{ 0 };
            std::atomic<std::uint64_t> memoryOnlyCount{ 0 };
            std::atomic<std::uint64_t> compileCalls{ 0 };
            std::atomic<std::uint64_t> mmapValidations{ 0 };
            std::atomic<std::uint64_t> mmapValidationFailures{ 0 };
            std::atomic<bool> loggedUnwritableWarning{ false };
        };

        AtomicCacheStats &atomicCacheStats() noexcept {
            static AtomicCacheStats stats;
            return stats;
        }

        bool shouldLogStatsEvents() noexcept {
            const char *value = std::getenv("YOGHOURT_MOTION_IMAGE_LOG_STATS");
            return value != nullptr && value[0] != '\0' &&
                std::string_view(value) != "0";
        }

        void logStatsEvent(const char *mode, std::size_t imageBytes,
                           double validateUs, const std::string &path) {
            if(!shouldLogStatsEvents()) {
                return;
            }
            const auto compileCalls = atomicCacheStats().compileCalls.load(
                std::memory_order_relaxed);
            std::fprintf(
                stderr,
                "MOTION_IMAGE_EVENT mode=%s compile_calls=%llu bytes=%zu validate_us=%.1f path=%s\n",
                mode, static_cast<unsigned long long>(compileCalls), imageBytes,
                validateUs, path.c_str());
            std::fflush(stderr);
        }

        std::shared_ptr<const CompiledMotion> compileAndOptionallyStore(
            const PSB::PSBDocument &document,
            const ImageFingerprint &fingerprint, std::uint32_t formatVersion,
            std::string_view hexKey, bool diskCacheEnabled,
            const std::string &sourcePath,
            const std::shared_ptr<ScriptLayers> &scriptLayers) {
            auto &stats = atomicCacheStats();
            stats.compileCalls.fetch_add(1u, std::memory_order_relaxed);
            auto compiled =
                compileMotion(document.root(), scriptLayers.get(), &fingerprint);
            if(!compiled) {
                return nullptr;
            }
            if(!diskCacheEnabled) {
                stats.memoryOnlyCount.fetch_add(1u, std::memory_order_relaxed);
                return compiled;
            }

            const auto storeResult = storeMotionImageAtomic(
                formatVersion, hexKey, compiled->bytes());
            if(storeResult.ok) {
                stats.diskWriteSuccess.fetch_add(1u, std::memory_order_relaxed);
            } else {
                stats.diskWriteFailures.fetch_add(1u,
                                                  std::memory_order_relaxed);
                stats.memoryOnlyCount.fetch_add(1u, std::memory_order_relaxed);
                bool expected = false;
                if(stats.loggedUnwritableWarning.compare_exchange_strong(
                       expected, true, std::memory_order_relaxed)) {
                    LOGGER->warn(
                        "motion image cache write failed; falling back to memory path={} cache={} reason={}",
                        sourcePath, storeResult.path.string(),
                        storeResult.error);
                }
            }
            return compiled;
        }

        Document loadDocument(const ttstr &path, tjs_int decryptSeed) {
            PSB::PSBFile file;
            file.setSeed(decryptSeed);
            // Install the saved decrypt closure on every PSB load.
            file.setDecryptCallback(
                ::motion::ResourceManager::getEmotePSBDecryptFunc());
            auto document = file.loadDocument(path);
            if(!document) {
                LOGGER->error("motion load file: {} failed",
                              path.AsStdString());
            }
            return document;
        }

    } // namespace

    MotionImageCacheStats motionImageCacheStats() {
        const auto &stats = atomicCacheStats();
        MotionImageCacheStats out;
        out.inProcessHits =
            stats.inProcessHits.load(std::memory_order_relaxed);
        out.diskHits = stats.diskHits.load(std::memory_order_relaxed);
        out.diskMisses = stats.diskMisses.load(std::memory_order_relaxed);
        out.diskCorruptRejects =
            stats.diskCorruptRejects.load(std::memory_order_relaxed);
        out.diskWriteSuccess =
            stats.diskWriteSuccess.load(std::memory_order_relaxed);
        out.diskWriteFailures =
            stats.diskWriteFailures.load(std::memory_order_relaxed);
        out.memoryOnlyCount =
            stats.memoryOnlyCount.load(std::memory_order_relaxed);
        out.compileCalls = stats.compileCalls.load(std::memory_order_relaxed);
        out.mmapValidations =
            stats.mmapValidations.load(std::memory_order_relaxed);
        out.mmapValidationFailures =
            stats.mmapValidationFailures.load(std::memory_order_relaxed);
        return out;
    }

    void resetMotionImageCacheStats() {
        auto &stats = atomicCacheStats();
        stats.inProcessHits.store(0u, std::memory_order_relaxed);
        stats.diskHits.store(0u, std::memory_order_relaxed);
        stats.diskMisses.store(0u, std::memory_order_relaxed);
        stats.diskCorruptRejects.store(0u, std::memory_order_relaxed);
        stats.diskWriteSuccess.store(0u, std::memory_order_relaxed);
        stats.diskWriteFailures.store(0u, std::memory_order_relaxed);
        stats.memoryOnlyCount.store(0u, std::memory_order_relaxed);
        stats.compileCalls.store(0u, std::memory_order_relaxed);
        stats.mmapValidations.store(0u, std::memory_order_relaxed);
        stats.mmapValidationFailures.store(0u, std::memory_order_relaxed);
        stats.loggedUnwritableWarning.store(false, std::memory_order_relaxed);
    }

    void mergeAttachedSnapshotResources(MotionSnapshot &primary,
                                        const MotionSnapshot &attached) {
        for(const auto &alias : attached.resourceAliases) {
            appendUnique(primary.resourceAliases, alias);
        }
        for(const auto &source : attached.sourceCandidates) {
            appendUnique(primary.sourceCandidates, source);
        }
        for(const auto &[path, resource] : attached.resourcesByPath) {
            primary.resourcesByPath.emplace(path, resource);
        }
        if(attached.document) {
            PSB::registerRootResources(
                uniqueContainers(ttstr{ attached.path }), *attached.document);
        }
    }

    std::shared_ptr<MotionSnapshot>
    loadMotionSnapshot(const ttstr &path, const tjs_int decryptSeed,
                       Document *otherDocument) {
        // Read-through: a snapshot for this (placed path, decrypt config) may
        // already exist from a previous ResourceManager that the game has since
        // replaced. Re-register the module if an external reset dropped the
        // registry entry while this index still owns the snapshot.
        const auto cacheKey = snapshotCacheKey(
            path, decryptSeed,
            ::motion::ResourceManager::getEmotePSBDecryptGeneration());
        std::shared_ptr<MotionSnapshot> indexedSnapshot;
        {
            std::lock_guard lock(snapshotRegistryMutex());
            if(const auto it = snapshotPathIndex().find(cacheKey);
               it != snapshotPathIndex().end()) {
                indexedSnapshot = it->second;
                touchRetainedSnapshotLocked(cacheKey);
            }
        }
        if(indexedSnapshot) {
            atomicCacheStats().inProcessHits.fetch_add(
                1u, std::memory_order_relaxed);
            registerModuleSnapshot(indexedSnapshot->moduleValue,
                                   indexedSnapshot);
            const std::size_t imageBytes = indexedSnapshot->compiled
                ? indexedSnapshot->compiled->bytes().size()
                : 0u;
            logStatsEvent("in_process_hit", imageBytes, 0.0,
                          indexedSnapshot->path);
            return indexedSnapshot;
        }

        const auto document = loadDocument(path, decryptSeed);
        if(!document) {
            return nullptr;
        }

        // Some production MTN files are valid motion PSBs without the
        // optional root `id = "motion"` marker used by MotionType inference.
        // The MTN extension is itself an explicit motion-format contract.
        const auto root = document->root();
        if(!root.isDictionary() ||
           (root["id"].string() != "motion" &&
            !hasSuffix(lowercase(path.AsStdString()), ".mtn"))) {
            if(otherDocument) {
                *otherDocument = document;
            } else {
                LOGGER->error("this psb file is not a motion/MTN file: {}",
                              path.AsStdString());
            }
            return nullptr;
        }

        auto snapshot = std::make_shared<MotionSnapshot>();
        snapshot->path = path.AsStdString();
        snapshot->document = document;
        snapshot->moduleValue = createDeferredDictionary(document, root);
        if(logoChainTraceEnabled(snapshot)) {
            resetLogoChainTraceSession(snapshot->path);
            logoChainTraceLogf(snapshot->path, "snapshot.load", "PSB parse",
                               -1.0, "path={} phase=begin", snapshot->path);
        }
        appendResourceAlias(*snapshot, path);
        appendResourceAlias(*snapshot, TVPExtractStorageName(path));
        const auto containers = uniqueContainers(path);
        PSB::registerRootResources(containers, *document);
        // The deleter runs when the last snapshot copy goes away. Without it
        // the registry keeps every PSB that was ever loaded.
        snapshot->psbRegistration = std::shared_ptr<void>(
            nullptr, [containers, document](void *) {
                PSB::unregisterRootResources(containers, *document);
            });

        const auto fingerprint = computeMotionImageFingerprint(
            CompiledMotion::kFormatVersion,
            CompiledMotion::kCompilerSemanticVersion, document->header(),
            document->rawBytes());
        const auto hexKey = fingerprintToHex(fingerprint);
        const auto cachePath = resolveMotionImageCachePath(
            CompiledMotion::kFormatVersion, hexKey);

        auto &stats = atomicCacheStats();
        std::shared_ptr<const CompiledMotion> compiled;
        std::shared_ptr<ScriptLayers> scriptLayers;
        const char *eventMode = "memory_only";
        double validateUs = 0.0;

        if(cachePath) {
            const auto validateStart = std::chrono::steady_clock::now();
            std::string error;
            bool notFound = false;
            auto storage = ImageStorage::fromReadOnlyFile(*cachePath, &error,
                                                          &notFound);
            if(storage) {
                compiled = CompiledMotion::fromStorage(
                    std::move(storage), &fingerprint, &error);
            }
            const auto validateEnd = std::chrono::steady_clock::now();
            validateUs =
                std::chrono::duration<double, std::micro>(validateEnd -
                                                          validateStart)
                    .count();

            if(compiled) {
                stats.diskHits.fetch_add(1u, std::memory_order_relaxed);
                stats.mmapValidations.fetch_add(1u, std::memory_order_relaxed);
                eventMode = "disk_hit";
            } else if(notFound) {
                validateUs = 0.0;
                stats.diskMisses.fetch_add(1u, std::memory_order_relaxed);
                scriptLayers = std::make_shared<ScriptLayers>();
                scriptLayers->document = document;
                compiled = compileAndOptionallyStore(
                    *document, fingerprint, CompiledMotion::kFormatVersion,
                    hexKey, true, snapshot->path, scriptLayers);
                eventMode = "disk_miss";
            } else {
                stats.diskCorruptRejects.fetch_add(1u,
                                                   std::memory_order_relaxed);
                stats.mmapValidationFailures.fetch_add(
                    1u, std::memory_order_relaxed);
                LOGGER->warn(
                    "motion image cache rejected path={} cache={} reason={}",
                    snapshot->path, cachePath->string(), error);
                scriptLayers = std::make_shared<ScriptLayers>();
                scriptLayers->document = document;
                compiled = compileAndOptionallyStore(
                    *document, fingerprint, CompiledMotion::kFormatVersion,
                    hexKey, true, snapshot->path, scriptLayers);
                eventMode = "disk_corrupt_fallback";
            }
        } else {
            scriptLayers = std::make_shared<ScriptLayers>();
            scriptLayers->document = document;
            compiled = compileAndOptionallyStore(
                *document, fingerprint, CompiledMotion::kFormatVersion, hexKey,
                false, snapshot->path, scriptLayers);
            eventMode = "memory_only";
        }

        if(!compiled) {
            LOGGER->error("motion image compile failed: {}", snapshot->path);
            return nullptr;
        }
        scanMotionSnapshot(*snapshot, compiled, std::move(scriptLayers));
        const std::size_t imageBytes =
            snapshot->compiled ? snapshot->compiled->bytes().size() : 0u;
        logStatsEvent(eventMode, imageBytes, validateUs, snapshot->path);
        if(snapshot->compiled) {
            const auto screen = snapshot->compiled->screenSize();
            if(screen.width > 0.0 && screen.height > 0.0) {
                LOGGER->info(
                    "emote.screenSize path={} origin=({:.1f},{:.1f}) size=({:.1f}x{:.1f})",
                    snapshot->path, screen.originX, screen.originY,
                    screen.width, screen.height);
            }
        }
        logSnapshotParseTrace(*snapshot);
        return publishSnapshot(cacheKey, snapshot);
    }

    tTJSVariant loadPSBVariant(const ttstr &path, const tjs_int decryptSeed) {
        Document document;
        if(const auto snapshot =
               loadMotionSnapshot(path, decryptSeed, &document)) {
            return snapshot->moduleValue;
        }
        return document ? document->root().toTJSVal() : tTJSVariant{};
    }

    void
    registerModuleSnapshot(const tTJSVariant &module,
                           const std::shared_ptr<MotionSnapshot> &snapshot) {
        if(module.Type() != tvtObject || module.AsObjectNoAddRef() == nullptr ||
           !snapshot) {
            return;
        }

        std::lock_guard lock(snapshotRegistryMutex());
        auto *object = module.AsObjectNoAddRef();
        snapshotRegistry()[object] = snapshot;
        snapshotOwnerCounts().try_emplace(object, 0);
    }

    void retainModuleSnapshot(const tTJSVariant &module) {
        if(module.Type() != tvtObject || module.AsObjectNoAddRef() == nullptr) {
            return;
        }

        std::lock_guard lock(snapshotRegistryMutex());
        const auto it = snapshotRegistry().find(module.AsObjectNoAddRef());
        if(it != snapshotRegistry().end()) {
            ++snapshotOwnerCounts()[module.AsObjectNoAddRef()];
        }
    }

    void releaseModuleSnapshot(const tTJSVariant &module) {
        if(module.Type() != tvtObject || module.AsObjectNoAddRef() == nullptr) {
            return;
        }

        std::lock_guard lock(snapshotRegistryMutex());
        const auto object = module.AsObjectNoAddRef();
        const auto registryIt = snapshotRegistry().find(object);
        if(registryIt == snapshotRegistry().end()) {
            return;
        }

        auto ownerIt = snapshotOwnerCounts().find(object);
        if(ownerIt != snapshotOwnerCounts().end() && ownerIt->second > 1) {
            --ownerIt->second;
            return;
        }
        if(ownerIt == snapshotOwnerCounts().end() || ownerIt->second == 0) {
            // Already released: the parse is retained for the next layer
            // transfer, so there is nothing left to drop here.
            return;
        }

        // Retain the parsed snapshot across KAG layer transfers. The registry
        // entry remains available to callers holding the module object.
        // Retention is bounded by kRetainedSnapshotLimit (LRU eviction on
        // publish) and by decrypt configuration changes.
        ownerIt->second = 0;
        touchSnapshotPathEntries(registryIt->second);
    }

    std::shared_ptr<MotionSnapshot>
    lookupModuleSnapshot(const tTJSVariant &module) {
        if(module.Type() != tvtObject || module.AsObjectNoAddRef() == nullptr) {
            return nullptr;
        }

        std::lock_guard lock(snapshotRegistryMutex());
        const auto it = snapshotRegistry().find(module.AsObjectNoAddRef());
        return it != snapshotRegistry().end() ? it->second : nullptr;
    }

    void unregisterModuleSnapshot(const tTJSVariant &module) {
        if(module.Type() != tvtObject || module.AsObjectNoAddRef() == nullptr) {
            return;
        }

        std::lock_guard lock(snapshotRegistryMutex());
        const auto registryIt =
            snapshotRegistry().find(module.AsObjectNoAddRef());
        const auto snapshot = registryIt != snapshotRegistry().end()
            ? registryIt->second
            : nullptr;
        snapshotRegistry().erase(module.AsObjectNoAddRef());
        snapshotOwnerCounts().erase(module.AsObjectNoAddRef());
        eraseSnapshotPathEntries(snapshot);
    }

    void clearModuleSnapshots() {
        std::lock_guard lock(snapshotRegistryMutex());
        snapshotRegistry().clear();
        snapshotOwnerCounts().clear();
        snapshotPathIndex().clear();
        snapshotRetentionOrder().clear();
    }

} // namespace motion::detail
