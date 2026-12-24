#pragma once

#include <memory>
#include <vector>

#include "tjs.h"
#include "PSBFile.h"

namespace PSB {
    using OnDemandDecrypt = bool (*)(PSBFile &);

    void initPSBMedia();
    void deInitPSBMedia();
    void setOnDemandDecrypt(OnDemandDecrypt configure);

    void registerRootResources(const ttstr &container, const PSBFile &file,
                               bool replace = true);
    void registerRootResources(const std::vector<ttstr> &containers,
                               const PSBFile &file);
    void registerRootResources(const std::vector<ttstr> &containers,
                               const PSBDocument &document);
    // Remove the entries that registerRootResources added for this file.
    // An entry that another file replaced stays.
    void unregisterRootResources(const std::vector<ttstr> &containers,
                                 const PSBFile &file);
    void unregisterRootResources(const std::vector<ttstr> &containers,
                                 const PSBDocument &document);
} // namespace PSB
