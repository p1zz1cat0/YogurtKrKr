//
// Internal string, path, and PSB dictionary/value lookup helpers.
//

#include "PsbValueHelpers.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <sstream>

namespace motion::detail {

    namespace {

        std::optional<bool> psbBool(PSB::PSBView value) {
            const auto number = value.number();
            return number ? std::optional(*number != 0.0) : std::nullopt;
        }

    } // namespace

    std::string lowercase(std::string value) {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char ch) {
                           return static_cast<char>(std::tolower(ch));
                       });
        return value;
    }

    bool hasExtension(const std::string &value) {
        return value.find('.') != std::string::npos;
    }

    bool hasSuffix(const std::string &value, const char *suffix) {
        const auto suffixLen = std::strlen(suffix);
        return value.size() >= suffixLen &&
            value.compare(value.size() - suffixLen, suffixLen, suffix) == 0;
    }

    std::string basename(const std::string &value) {
        const auto slash = value.find_last_of("/\\");
        return slash == std::string::npos ? value : value.substr(slash + 1);
    }

    bool looksLikeStoragePath(const std::string &value) {
        const auto lowered = lowercase(value);
        static const char *exts[] = { ".psb",  ".pimg", ".png", ".jpg",
                                      ".jpeg", ".bmp",  ".tlg", ".webp" };
        return std::any_of(std::begin(exts), std::end(exts),
                           [&lowered](const char *ext) {
                               return hasSuffix(lowered, ext);
                           });
    }

    std::string joinStrings(const std::vector<std::string> &values,
                            const char *separator) {
        std::ostringstream buffer;
        for(size_t i = 0; i < values.size(); ++i) {
            if(i > 0) {
                buffer << separator;
            }
            buffer << values[i];
        }
        return buffer.str();
    }

    void appendUnique(std::vector<std::string> &values,
                      const std::string &value) {
        if(value.empty()) {
            return;
        }
        if(std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    }

    std::optional<std::string> psbString(PSB::PSBView value) {
        const auto text = value.string();
        return text ? std::optional<std::string>(*text) : std::nullopt;
    }

    // A PSB number list is a packed array (unsigned values only) or a list of
    // numbers (negative values, e.g. eyeControl -10).
    std::optional<std::vector<float>> psbNumberList(PSB::PSBView value) {
        std::vector<float> out;
        if(const auto array = value.array()) {
            for(std::uint32_t i = 0; i < array->count; ++i) {
                out.push_back(static_cast<float>((*array)[i]));
            }
            return out;
        }
        if(!value.isList()) {
            return std::nullopt;
        }
        for(const auto item : value.items()) {
            const auto number = item.number();
            if(!number) {
                return std::nullopt;
            }
            out.push_back(static_cast<float>(*number));
        }
        return out;
    }

    std::optional<std::string> dictionaryString(PSB::PSBView dictionary,
                                                PsbKeys keys) {
        for(const auto key : keys) {
            if(auto result = psbString(dictionary[key])) {
                return result;
            }
        }
        return std::nullopt;
    }

    std::optional<double> dictionaryNumber(PSB::PSBView dictionary,
                                           PsbKeys keys) {
        for(const auto key : keys) {
            if(const auto result = dictionary[key].number()) {
                return result;
            }
        }
        return std::nullopt;
    }

    std::optional<bool> dictionaryBool(PSB::PSBView dictionary, PsbKeys keys) {
        for(const auto key : keys) {
            if(const auto result = psbBool(dictionary[key])) {
                return result;
            }
        }
        return std::nullopt;
    }

    PSB::PSBView navigateDictionaryPath(PSB::PSBView root,
                                        std::string_view path) {
        if(path.empty()) {
            return {};
        }
        auto node = root;
        while(!path.empty()) {
            const auto segment = path.substr(0, path.find('/'));
            path.remove_prefix(std::min(segment.size() + 1, path.size()));
            if(!segment.empty()) {
                node = node[segment];
            }
        }
        return node.isDictionary() ? node : PSB::PSBView{};
    }

} // namespace motion::detail
