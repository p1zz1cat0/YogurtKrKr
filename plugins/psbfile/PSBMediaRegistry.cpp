#include "PSBMediaRegistry.h"

#include <fmt/ranges.h>
#include <spdlog/spdlog.h>

#include "PSBMedia.h"
#include "PSBValue.h"
#include "StorageIntf.h"

namespace PSB {

#define LOGGER spdlog::get("plugin")

    namespace {
        PSBMedia *psbMedia = nullptr;

        using ResourceList = std::vector<
            std::pair<std::string, std::shared_ptr<const PSBResource>>>;

        void collectResources(const std::shared_ptr<IPSBValue> &value,
                              std::vector<std::string> &path,
                              ResourceList &resources) {
            if(const auto resource =
                   std::dynamic_pointer_cast<PSBResource>(value)) {
                resources.emplace_back(
                    fmt::format("{}", fmt::join(path, "/")), resource);
            } else if(const auto dic =
                          std::dynamic_pointer_cast<PSBDictionary>(value)) {
                for(const auto &[key, child] : *dic) {
                    path.push_back(key);
                    collectResources(child, path, resources);
                    path.pop_back();
                }
            } else if(const auto list =
                          std::dynamic_pointer_cast<PSBList>(value)) {
                for(size_t index = 0; index < list->size(); ++index) {
                    path.push_back(std::to_string(index));
                    collectResources((*list)[static_cast<int>(index)], path,
                                     resources);
                    path.pop_back();
                }
            }
        }

        ResourceList resourcesOf(const PSBFile &file) {
            ResourceList resources;
            std::vector<std::string> path;
            collectResources(
                std::const_pointer_cast<PSBDictionary>(file.getObjects()), path,
                resources);
            return resources;
        }

        // Call visit(entry name, resource) for each resource with a path.
        template <typename Visit>
        void forEachEntry(const std::vector<ttstr> &containers,
                          const ResourceList &resources, Visit &&visit) {
            if(psbMedia == nullptr) {
                return;
            }
            for(auto container : containers) {
                if(container.IsEmpty()) {
                    continue;
                }
                psbMedia->NormalizeDomainName(container);
                for(const auto &[path, resource] : resources) {
                    ttstr key{ path };
                    if(key.IsEmpty()) {
                        continue;
                    }
                    psbMedia->NormalizePathName(key);
                    visit((container + TJS_W("/") + key).AsStdString(),
                          resource);
                }
            }
        }

        void add(const std::vector<ttstr> &containers,
                 const ResourceList &resources, bool replace) {
            initPSBMedia();
            forEachEntry(containers, resources,
                         [replace](const auto &name, const auto &resource) {
                             psbMedia->add(name, resource->data, replace);
                         });
        }

        void remove(const std::vector<ttstr> &containers,
                    const ResourceList &resources) {
            forEachEntry(containers, resources,
                         [](const auto &name, const auto &resource) {
                             psbMedia->remove(name, resource->data);
                         });
        }
    } // namespace

    void initPSBMedia() {
        if(psbMedia != nullptr) {
            return;
        }

        psbMedia = new PSBMedia();
        TVPRegisterStorageMedia(psbMedia);
        psbMedia->Release();
        LOGGER->info("initPsbFile");
    }

    void deInitPSBMedia() {
        if(psbMedia != nullptr) {
            TVPUnregisterStorageMedia(psbMedia);
            psbMedia = nullptr;
        }
        LOGGER->info("deInitPsbFile");
    }

    void setOnDemandDecrypt(OnDemandDecrypt configure) {
        initPSBMedia();
        psbMedia->setOnDemandDecrypt(configure);
    }

    void registerRootResources(const ttstr &container, const PSBFile &file,
                               bool replace) {
        add({ container }, resourcesOf(file), replace);
    }

    void registerRootResources(const std::vector<ttstr> &containers,
                               const PSBFile &file) {
        add(containers, resourcesOf(file), true);
    }

    void registerRootResources(const std::vector<ttstr> &containers,
                               const PSBDocument &document) {
        add(containers, document.resources(), true);
    }

    void unregisterRootResources(const std::vector<ttstr> &containers,
                                 const PSBFile &file) {
        remove(containers, resourcesOf(file));
    }

    void unregisterRootResources(const std::vector<ttstr> &containers,
                                 const PSBDocument &document) {
        remove(containers, document.resources());
    }
} // namespace PSB
