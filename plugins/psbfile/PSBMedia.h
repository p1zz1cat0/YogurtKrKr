//
// Created by LiDon on 2025/9/11.
//
#pragma once

#include "PSBFile.h"
#include "PSBMediaRegistry.h"
#include "PSBValue.h"
#include "StorageIntf.h"

#include <deque>
#include <memory>
#include <unordered_set>

namespace PSB {
    class PSBMedia : public iTVPStorageMedia {
    public:
        PSBMedia() { _ref = 1; }

        ~PSBMedia() override = default;

        void AddRef() override { _ref++; }

        void Release() override {
            if(_ref == 1)
                delete this;
            else
                _ref--;
        }

        void GetName(ttstr &name) override { name = TJS_W("psb"); }

        void NormalizeDomainName(ttstr &name) override;

        void NormalizePathName(ttstr &name) override;

        bool CheckExistentStorage(const ttstr &name) override;

        tTJSBinaryStream *Open(const ttstr &name, tjs_uint32 flags) override;

        void GetListAt(const ttstr &name, iTVPStorageLister *lister) override;

        void GetLocallyAccessibleName(ttstr &name) override;

        void add(const std::string &name, const PSBBytes &bytes, bool replace);
        void remove(const std::string &name, const PSBBytes &bytes);
        void setOnDemandDecrypt(OnDemandDecrypt configure);

    private:
        void loadContainerOnce(const ttstr &name);

        int _ref = 0;
        struct ResourceEntry {
            PSBBytes bytes;
            bool registered;
        };
        // Entries share the bytes of the parsed file.
        std::unordered_map<std::string, ResourceEntry> _resources;
        std::unordered_map<std::string, size_t> _registeredDomains;
        std::unordered_set<std::string> _triedContainers;
        OnDemandDecrypt _configureDecrypt = nullptr;
        // Containers that loadContainerOnce registered. Open copies the
        // bytes, so keep only the newest few and unregister the others.
        struct OnDemandContainer {
            ttstr domain;
            std::shared_ptr<PSBFile> file;
        };
        std::deque<OnDemandContainer> _onDemandContainers;
    };
} // namespace PSB
