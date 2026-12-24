#include "GlobalConfigManager.h"
#include "tinyxml2/tinyxml2.h"
#include "Platform.h"

GlobalConfigManager::GlobalConfigManager() { Initialize(); }

GlobalConfigManager *GlobalConfigManager::GetInstance() {
    static GlobalConfigManager instance;
    return &instance;
}

void iSysConfigManager::Initialize() {
    AllConfig.clear();

    tinyxml2::XMLDocument doc;

    FILE *fp = nullptr;
    fp = fopen(GetFilePath().c_str(), "rb");

    if(fp && !doc.LoadFile(fp)) {
        tinyxml2::XMLElement *rootElement = doc.RootElement();
        if(rootElement) {
            for(tinyxml2::XMLElement *item =
                    rootElement->FirstChildElement("Item");
                item; item = item->NextSiblingElement("Item")) {
                const char *key = item->Attribute("key");
                const char *val = item->Attribute("value");
                if(key && val) {
                    AllConfig[key] = val;
                }
            }
            for(tinyxml2::XMLElement *item =
                    rootElement->FirstChildElement("Custom");
                item; item = item->NextSiblingElement("Custom")) {
                const char *key = item->Attribute("key");
                const char *val = item->Attribute("value");
                if(key && val) {
                    CustomArguments.emplace_back(key, val);
                }
            }
            for(tinyxml2::XMLElement *item =
                    rootElement->FirstChildElement("KeyMap");
                item; item = item->NextSiblingElement("KeyMap")) {
                int key, val;
                if(tinyxml2::XML_SUCCESS ==
                       item->QueryIntAttribute("key", &key) &&
                   tinyxml2::XML_SUCCESS ==
                       item->QueryIntAttribute("value", &val) &&
                   key && val) {
                    KeyMap.emplace(key, val);
                }
            }
        }
    }
    if(fp)
        fclose(fp);
}

std::string GlobalConfigManager::GetFilePath() {
    return TVPGetInternalPreferencePath() + "GlobalPreference.xml";
}

template <>
bool iSysConfigManager::GetValue<bool>(const std::string &name,
                                       const bool &defVal) {
    return !!GetValue<int>(name, defVal);
}

template <>
int iSysConfigManager::GetValue<int>(const std::string &name,
                                     const int &defVal) {
    auto it = AllConfig.find(name);
    if(it == AllConfig.end())
        return defVal;
    return atoi(it->second.c_str());
}

template <>
float iSysConfigManager::GetValue<float>(const std::string &name,
                                         const float &defVal) {
    auto it = AllConfig.find(name);
    if(it == AllConfig.end())
        return defVal;
    return atof(it->second.c_str());
}

template <>
std::string
iSysConfigManager::GetValue<std::string>(const std::string &name,
                                         const std::string &defVal) {
    auto it = AllConfig.find(name);
    if(it == AllConfig.end())
        return defVal;
    return it->second;
}

std::vector<std::string> iSysConfigManager::GetCustomArgumentsForPush() {
    std::vector<std::string> ret;
    for(auto arg : CustomArguments) {
        std::string line("-");
        line += arg.first;
        line += "=";
        line += arg.second;
        ret.emplace_back(line);
    }
    return ret;
}
