//
// Created by LiDon on 2025/9/11.
//

#include <spdlog/spdlog.h>
#include <stdexcept>

#include "PSBMedia.h"
#include "PSBMediaRegistry.h"

#include "MsgIntf.h"
#include "UtilStreams.h"

namespace PSB {
#define LOGGER spdlog::get("plugin")

    // Scripts build "psb://" + storageName.toLowerCase() + "/...".
    // Registration and lookup both come through here, so use one case.
    void PSBMedia::NormalizeDomainName(ttstr &name) {
        name = name.AsLowerCase();
    }

    void PSBMedia::NormalizePathName(ttstr &name) {
        // province(_p), mask(_m)
    }

    bool PSBMedia::CheckExistentStorage(const ttstr &name) {
        if(_resources.count(name.AsStdString()))
            return true;
        loadContainerOnce(name);
        return _resources.count(name.AsStdString()) != 0;
    }

    // A save can restore "psb://conf.pimg/N.tlg" before any script loads
    // conf.pimg. Find the container by its domain name and register it.
    // Retry a domain after its registered resource is removed.
    void PSBMedia::loadContainerOnce(const ttstr &name) {
        tjs_int slash = name.IndexOf(TJS_W('/'));
        if(slash <= 0)
            return;
        ttstr domain = name.SubString(0, slash);
        const auto domainName = domain.AsStdString();
        // The registered tree already supplies all resources for this domain.
        if(_registeredDomains.count(domainName) ||
           !_triedContainers.insert(domainName).second)
            return;
        try {
            if(!TVPIsExistentStorage(domain))
                return;
            auto file = std::make_shared<PSBFile>();
            std::shared_ptr<PSBFile> encrypted;
            const auto extension = TVPExtractStorageExt(domain);
            if(_configureDecrypt &&
               (extension == TJS_W(".psb") || extension == TJS_W(".mtn"))) {
                encrypted = std::make_shared<PSBFile>();
                if(!_configureDecrypt(*encrypted))
                    encrypted.reset();
            }

            // Try the plain format first. A motion seed changes the body of
            // an unencrypted PSB v2 file too.
            bool loaded = false;
            try {
                loaded = file->loadPSBTree(domain) && file->getObjects();
            } catch(const std::runtime_error &) {
                if(!encrypted)
                    throw;
            }
            if(!loaded && encrypted) {
                file = std::move(encrypted);
                loaded = file->loadPSBTree(domain) && file->getObjects();
            }
            if(!loaded) {
                LOGGER->error("PSBMedia: cannot load container {}",
                              domain.AsStdString());
                return;
            }
            registerRootResources(domain, *file, false);
            _onDemandContainers.push_back({ domain, file });
            // ponytail: fixed limit of 2; make it a setting if a game
            // alternates between more containers during a restore.
            if(_onDemandContainers.size() > 2) {
                const auto oldest = std::move(_onDemandContainers.front());
                _onDemandContainers.pop_front();
                unregisterRootResources({ oldest.domain }, *oldest.file);
                _triedContainers.erase(oldest.domain.AsStdString());
            }
            LOGGER->info("PSBMedia: loaded container {} on demand",
                         domain.AsStdString());
        } catch(const std::exception &error) {
            LOGGER->error("PSBMedia: container {} failed for {}: {}",
                          domain.AsStdString(), name.AsStdString(),
                          error.what());
        } catch(...) {
            LOGGER->error("PSBMedia: container {} failed",
                          domain.AsStdString());
        }
    }

    void PSBMedia::setOnDemandDecrypt(OnDemandDecrypt configure) {
        _configureDecrypt = configure;
        for(const auto &entry : _onDemandContainers)
            unregisterRootResources({ entry.domain }, *entry.file);
        _onDemandContainers.clear();
        _triedContainers.clear();
    }

    tTJSBinaryStream *PSBMedia::Open(const ttstr &name, tjs_uint32 flags) {
        if(!CheckExistentStorage(name))
            TVPThrowExceptionMessage(TVPCannotOpenStorage, name);
        auto memoryStream = new tTVPMemoryStream();
        const auto &bytes = _resources.at(name.AsStdString()).bytes;
        memoryStream->WriteBuffer(bytes.data(), bytes.size());
        memoryStream->Seek(0, TJS_BS_SEEK_SET);
        return memoryStream;
    }

    void PSBMedia::GetListAt(const ttstr &name, iTVPStorageLister *lister) {
        LOGGER->error("TODO: PSBMedia GetListAt");
    }

    void PSBMedia::GetLocallyAccessibleName(ttstr &name) {
        LOGGER->error("can't get GetLocallyAccessibleName from {}!",
                      name.AsStdString());
    }

    void PSBMedia::add(const std::string &name, const PSBBytes &bytes,
                       bool replace) {
        const auto [entry, inserted] =
            _resources.try_emplace(name, ResourceEntry{ bytes, replace });
        if(!replace)
            return;
        if(inserted || !entry->second.registered)
            ++_registeredDomains[name.substr(0, name.find('/'))];
        entry->second = { bytes, true };
    }

    void PSBMedia::remove(const std::string &name, const PSBBytes &bytes) {
        // Another container with the same name can own this key now.
        // Remove the entry only when it still holds these bytes.
        const auto it = _resources.find(name);
        if(it == _resources.end() || !it->second.bytes.sameBytes(bytes))
            return;
        const auto domain = name.substr(0, name.find('/'));
        if(it->second.registered) {
            const auto registered = _registeredDomains.find(domain);
            if(--registered->second == 0)
                _registeredDomains.erase(registered);
        }
        _resources.erase(it);
        _triedContainers.erase(domain);
    }
} // namespace PSB
