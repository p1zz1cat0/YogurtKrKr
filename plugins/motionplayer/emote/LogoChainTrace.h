//
// Emscripten-gated logo motion diagnostic trace helpers.
//
#pragma once

#include <memory>
#include <string>
#include <utility>

#include <spdlog/fmt/fmt.h>

#include "../motion/MotionTypes.h"

namespace motion::detail {

    bool logoChainTraceEnabled();
    bool logoChainTraceEnabledForPath(const std::string &motionPath);
    bool logoChainTraceEnabled(const std::shared_ptr<MotionSnapshot> &snapshot);
    bool logoSnapshotMarkEnabled();
    bool logoSnapshotMarkEnabledForPath(const std::string &motionPath);
    void resetLogoChainTraceSession(const std::string &motionPath);

    void logoChainTraceLog(const std::string &motionPath, const char *stage,
                           const char *func, double frameTime,
                           const std::string &message);
    void logoChainTraceCheck(const std::string &motionPath, const char *stage,
                             const char *func, double frameTime,
                             const std::string &expected,
                             const std::string &actual, bool ok,
                             const std::string &likelyRootCause = {});
    void logoChainTraceSummary(const std::string &motionPath, const char *func,
                               double frameTime, const std::string &note = {});

    template <typename... Args>
    inline void
    logoChainTraceLogf(const std::string &motionPath, const char *stage,
                       const char *func, double frameTime,
                       fmt::format_string<Args...> format, Args &&...args) {
        if(!logoChainTraceEnabledForPath(motionPath)) {
            return;
        }
        logoChainTraceLog(motionPath, stage, func, frameTime,
                          fmt::format(format, std::forward<Args>(args)...));
    }

    // Emit parsed snapshot and resource trace lines when logo trace is active.
    void logSnapshotParseTrace(const MotionSnapshot &snapshot);

} // namespace motion::detail
