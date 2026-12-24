//
// Internal string, path, and PSB dictionary/value lookup helpers.
//
#pragma once

#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "psbfile/PSBDocument.h"

namespace motion::detail {

    std::string lowercase(std::string value);
    bool hasExtension(const std::string &value);
    bool hasSuffix(const std::string &value, const char *suffix);
    std::string basename(const std::string &value);
    bool looksLikeStoragePath(const std::string &value);
    std::string joinStrings(const std::vector<std::string> &values,
                            const char *separator = ",");
    void appendUnique(std::vector<std::string> &values,
                      const std::string &value);

    // An absent value or a value of a different type gives std::nullopt.
    std::optional<std::string> psbString(PSB::PSBView value);
    std::optional<std::vector<float>> psbNumberList(PSB::PSBView value);

    // The first key that has a value of the correct type.
    using PsbKeys = std::initializer_list<std::string_view>;
    std::optional<std::string> dictionaryString(PSB::PSBView dictionary,
                                                PsbKeys keys);
    std::optional<double> dictionaryNumber(PSB::PSBView dictionary,
                                           PsbKeys keys);
    std::optional<bool> dictionaryBool(PSB::PSBView dictionary, PsbKeys keys);
    // The dictionary at a slash-separated path, or an empty view.
    PSB::PSBView navigateDictionaryPath(PSB::PSBView root,
                                        std::string_view path);

} // namespace motion::detail
