#include "IndividualConfigManager.h"
#include "platform/CCFileUtils.h"

#define FILENAME "Kirikiroid2Preference.xml"

IndividualConfigManager *IndividualConfigManager::GetInstance() {
    static IndividualConfigManager instance;
    return &instance;
}

std::string IndividualConfigManager::GetFilePath() { return CurrentPath; }

void IndividualConfigManager::Clear() {
    AllConfig.clear();
    CustomArguments.clear();
    KeyMap.clear();
    CurrentPath.clear();
}

bool IndividualConfigManager::UsePreferenceAt(const std::string &folder) {
    std::string fullpath = folder + "/" FILENAME;
    if(CurrentPath == fullpath)
        return true;
    Clear();
    if(!cocos2d::FileUtils::getInstance()->isFileExist(fullpath))
        return false;
    CurrentPath = fullpath;
    Initialize();
    return true;
}

template <>
bool IndividualConfigManager::GetValue<bool>(const std::string &name,
                                             const bool &defVal /*= false*/) {
    return inherit::GetValue<bool>(
        name, GlobalConfigManager::GetInstance()->GetValue<bool>(name, defVal));
}
template <>
int IndividualConfigManager::GetValue<int>(const std::string &name,
                                           const int &defVal /*= 0*/) {
    return inherit::GetValue<int>(
        name, GlobalConfigManager::GetInstance()->GetValue<int>(name, defVal));
}
template <>
float IndividualConfigManager::GetValue<float>(const std::string &name,
                                               const float &defVal /*= 0*/) {
    return inherit::GetValue<float>(
        name,
        GlobalConfigManager::GetInstance()->GetValue<float>(name, defVal));
}
template <>
std::string IndividualConfigManager::GetValue<std::string>(
    const std::string &name, const std::string &defVal /*= ""*/) {
    return inherit::GetValue<std::string>(
        name,
        GlobalConfigManager::GetInstance()->GetValue<std::string>(name,
                                                                  defVal));
}

std::vector<std::string> IndividualConfigManager::GetCustomArgumentsForPush() {
    if(CustomArguments.empty()) {
        return GlobalConfigManager::GetInstance()->GetCustomArgumentsForPush();
    }
    return inherit::GetCustomArgumentsForPush();
}
