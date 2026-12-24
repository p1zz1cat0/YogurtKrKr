#pragma once
#include <unordered_map>
#include <string>
#include <vector>
#include <map>

class iSysConfigManager {
protected:
    std::unordered_map<std::string, std::string> AllConfig;
    std::vector<std::pair<std::string, std::string>> CustomArguments;
    std::map<int, int> KeyMap;

    virtual std::string GetFilePath() = 0;

    void Initialize();

public:
    template <typename T>
    T GetValue(const std::string &name, const T &defVal);

    const std::map<int, int> &GetKeyMap() { return KeyMap; }
    std::vector<std::string> GetCustomArgumentsForPush();
};

template <>
bool iSysConfigManager::GetValue<bool>(const std::string &name,
                                       const bool &defVal);
template <>
int iSysConfigManager::GetValue<int>(const std::string &name,
                                     const int &defVal);
template <>
float iSysConfigManager::GetValue<float>(const std::string &name,
                                         const float &defVal);
template <>
std::string iSysConfigManager::GetValue<std::string>(const std::string &name,
                                                     const std::string &defVal);

class GlobalConfigManager : public iSysConfigManager {

    std::string GetFilePath() override;

    GlobalConfigManager();

public:
    static GlobalConfigManager *GetInstance();
};