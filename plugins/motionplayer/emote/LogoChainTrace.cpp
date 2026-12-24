//
// Emscripten-gated logo motion diagnostic trace helpers.
//

#include "LogoChainTrace.h"

#include <cmath>
#include <cstdint>
#include <mutex>
#include <unordered_map>

#include <spdlog/spdlog.h>

#ifdef EMSCRIPTEN
#include <emscripten.h>
#endif

#include "../psb/PsbValueHelpers.h"

#define LOGGER spdlog::get("plugin")

namespace motion::detail {

    namespace {

        struct LogoChainTraceSession {
            std::uint64_t sequence = 0;
            std::string motionPath;
            std::string motionName;
            std::string firstBadStage;
            std::string firstBadExpected;
            std::string firstBadActual;
            std::string upstreamLastGoodStage;
            std::string likelyRootCause;
            bool summaryEmitted = false;
        };

        std::mutex &logoTraceMutex() {
            static std::mutex mutex;
            return mutex;
        }

        std::unordered_map<std::string, LogoChainTraceSession> &
        logoTraceSessions() {
            static std::unordered_map<std::string, LogoChainTraceSession>
                sessions;
            return sessions;
        }

        bool isTargetLogoMotionPath(const std::string &motionPath) {
            const auto lowered = lowercase(motionPath);
            return lowered.find("yuzulogo.mtn") != std::string::npos ||
                lowered.find("m2logo.mtn") != std::string::npos ||
                lowered.find("title_bg.mtn") != std::string::npos;
        }

        bool logoTraceQueryEnabled() {
#ifdef EMSCRIPTEN
            return EM_ASM_INT({
                       try {
                           const params =
                               new URLSearchParams(window.location.search);
                           const traceParam = params.get('trace') || "";
                           if(params.has('traceLogoChain')) {
                               return 1;
                           }
                           return traceParam === 'logo' ||
                               traceParam === 'logo-chain' ||
                               traceParam === '1';
                       } catch(e) {
                           return 0;
                       }
                   }) != 0;
#else
            return false;
#endif
        }

        bool logoSnapshotQueryEnabled() {
#ifdef EMSCRIPTEN
            return EM_ASM_INT({
                       try {
                           const params =
                               new URLSearchParams(window.location.search);
                           const snapParam = params.get('snap') || "";
                           const traceParam = params.get('trace') || "";
                           return snapParam === '1' || snapParam === 'logo' ||
                               traceParam === 'snap' ||
                               traceParam === 'logo-snap';
                       } catch(e) {
                           return 0;
                       }
                   }) != 0;
#else
            // Same rationale as logoTraceQueryEnabled above: verified absent
            // from libkrkr2.so, non-EMSCRIPTEN builds stay aligned by never
            // enabling the snapshot feature.
            return false;
#endif
        }

        LogoChainTraceSession &
        ensureLogoTraceSessionLocked(const std::string &motionPath) {
            auto &session = logoTraceSessions()[lowercase(motionPath)];
            if(session.motionPath != motionPath) {
                session = {};
                session.motionPath = motionPath;
                session.motionName = basename(motionPath);
            }
            if(session.motionName.empty()) {
                session.motionName = basename(motionPath);
            }
            return session;
        }

        std::string frameLabel(double frameTime) {
            return std::isfinite(frameTime) ? fmt::format("{:.3f}", frameTime)
                                            : "n/a";
        }

    } // namespace

    bool logoChainTraceEnabled() {
        static const bool enabled = logoTraceQueryEnabled();
        return enabled;
    }

    bool logoSnapshotMarkEnabled() {
        static const bool enabled = logoSnapshotQueryEnabled();
        return enabled;
    }

    bool logoChainTraceEnabledForPath(const std::string &motionPath) {
        return logoChainTraceEnabled() && isTargetLogoMotionPath(motionPath);
    }

    bool logoSnapshotMarkEnabledForPath(const std::string &motionPath) {
        return logoSnapshotMarkEnabled() && isTargetLogoMotionPath(motionPath);
    }

    bool
    logoChainTraceEnabled(const std::shared_ptr<MotionSnapshot> &snapshot) {
        return snapshot && logoChainTraceEnabledForPath(snapshot->path);
    }

    void resetLogoChainTraceSession(const std::string &motionPath) {
        if(!logoChainTraceEnabledForPath(motionPath)) {
            return;
        }
        std::lock_guard lock(logoTraceMutex());
        auto &session = ensureLogoTraceSessionLocked(motionPath);
        session = {};
        session.motionPath = motionPath;
        session.motionName = basename(motionPath);
    }

    void logoChainTraceLog(const std::string &motionPath, const char *stage,
                           const char *func, const double frameTime,
                           const std::string &message) {
        if(!logoChainTraceEnabledForPath(motionPath) || !LOGGER) {
            return;
        }
        std::lock_guard lock(logoTraceMutex());
        auto &session = ensureLogoTraceSessionLocked(motionPath);
        ++session.sequence;
        LOGGER->warn("CHAIN SEQ={} stage={} func={} motion={} frame={} {}",
                     session.sequence, stage, func, session.motionName,
                     frameLabel(frameTime), message);
    }

    void logoChainTraceCheck(const std::string &motionPath, const char *stage,
                             const char *func, const double frameTime,
                             const std::string &expected,
                             const std::string &actual, const bool ok,
                             const std::string &likelyRootCause) {
        if(!logoChainTraceEnabledForPath(motionPath) || !LOGGER) {
            return;
        }

        std::lock_guard lock(logoTraceMutex());
        auto &session = ensureLogoTraceSessionLocked(motionPath);
        ++session.sequence;
        LOGGER->warn("CHAIN SEQ={} stage={} func={} motion={} frame={} exp={} "
                     "act={} ok={}",
                     session.sequence, stage, func, session.motionName,
                     frameLabel(frameTime), expected, actual, ok ? 1 : 0);

        if(ok) {
            if(session.firstBadStage.empty()) {
                session.upstreamLastGoodStage = stage;
            }
            return;
        }

        if(session.firstBadStage.empty()) {
            session.firstBadStage = stage;
            session.firstBadExpected = expected;
            session.firstBadActual = actual;
            session.likelyRootCause = likelyRootCause;
        }
    }

    void logoChainTraceSummary(const std::string &motionPath, const char *func,
                               const double frameTime,
                               const std::string &note) {
        if(!logoChainTraceEnabledForPath(motionPath) || !LOGGER) {
            return;
        }

        std::lock_guard lock(logoTraceMutex());
        auto &session = ensureLogoTraceSessionLocked(motionPath);
        if(session.summaryEmitted) {
            return;
        }
        session.summaryEmitted = true;

        const auto firstBadStage = session.firstBadStage.empty()
            ? std::string("none")
            : session.firstBadStage;
        const auto expected = session.firstBadExpected.empty()
            ? std::string("all_logged_stages_ok")
            : session.firstBadExpected;
        const auto actual = session.firstBadActual.empty()
            ? std::string("all_logged_stages_ok")
            : session.firstBadActual;
        const auto upstream = session.upstreamLastGoodStage.empty()
            ? std::string("none")
            : session.upstreamLastGoodStage;
        const auto rootCause = session.likelyRootCause.empty()
            ? std::string("not_detected_in_logged_fields")
            : session.likelyRootCause;

        LOGGER->warn("CHAIN SUMMARY func={} motion={} frame={} "
                     "first_bad_stage={} expected={} actual={} "
                     "upstream_last_good_stage={} likely_root_cause={}{}{}",
                     func, session.motionName, frameLabel(frameTime),
                     firstBadStage, expected, actual, upstream, rootCause,
                     note.empty() ? "" : " note=", note);
    }

    void logSnapshotParseTrace(const MotionSnapshot &snapshot) {
        if(!logoChainTraceEnabledForPath(snapshot.path)) {
            return;
        }

        const auto rootParameterList = snapshot.root()["parameter"];
        const auto rootParameterizeValue = snapshot.root()["parameterize"];
        const auto contentNode =
            navigateDictionaryPath(snapshot.root(), "content");
        const auto contentParameterList = contentNode["parameter"];
        const auto contentParameterizeValue = contentNode["parameterize"];
        const auto describeValue = [](PSB::PSBView value) -> std::string {
            if(!value)
                return "<none>";
            if(value.isList())
                return "list";
            if(value.isDictionary())
                return "dict";
            if(value.string())
                return "string";
            if(value.type() == PSB::PSBObjType::True ||
               value.type() == PSB::PSBObjType::False)
                return "bool";
            if(value.number())
                return "number";
            return "other";
        };
        const auto &compiled = *snapshot.compiled;
        std::vector<std::string> mainLabels;
        const auto mainRefs = compiled.mainTimelineLabels();
        mainLabels.reserve(mainRefs.size());
        for(const auto ref : mainRefs) {
            mainLabels.emplace_back(compiled.string(ref));
        }
        logoChainTraceLogf(
            snapshot.path, "snapshot.parsed", "PSB parse", -1.0,
            "path={} clipCount={} mainLabels={} sourceCount={} "
            "resourceAliases={} variableCount={} fixedControllerOutputs={} "
            "selectorControls={} timelineControls={} clampControls={} "
            "rootParameterCount={} rootParameterize={} "
            "contentParameterCount={} contentParameterize={}",
            snapshot.path, compiled.clips().size(),
            joinStrings(mainLabels),
            snapshot.sourceCandidates.size(),
            joinStrings(snapshot.resourceAliases),
            compiled.listedLabels().size(), compiled.fixedOutputs().size(),
            compiled.selectors().size(), compiled.timelines().size(),
            compiled.clamps().size(),
            rootParameterList.items().size(),
            describeValue(rootParameterizeValue),
            contentParameterList.items().size(),
            describeValue(contentParameterizeValue));
        for(const auto &[resourcePath, resource] : snapshot.resourcesByPath) {
            if(!hasSuffix(resourcePath, "/pixel") &&
               !hasSuffix(resourcePath, "/pal")) {
                continue;
            }
            const auto iconPath = hasSuffix(resourcePath, "/pixel")
                ? resourcePath.substr(0, resourcePath.size() - 6)
                : resourcePath.substr(0, resourcePath.size() - 4);
            const auto iconNode =
                navigateDictionaryPath(snapshot.root(), iconPath);
            const auto number = [&](PsbKeys keys) {
                return dictionaryNumber(iconNode, keys).value_or(0.0);
            };
            const auto width = number({ "width", "truncated_width" });
            const auto height = number({ "height", "truncated_height" });
            const auto originX = number({ "originX" });
            const auto originY = number({ "originY" });
            const auto compress =
                dictionaryString(iconNode, { "compress" }).value_or("raw");
            const bool hasPal =
                snapshot.resourcesByPath.find(iconPath + "/pal") !=
                snapshot.resourcesByPath.end();
            logoChainTraceLogf(
                snapshot.path, "snapshot.resource", "PSB parse", -1.0,
                "resource={} width={:.0f} height={:.0f} "
                "origin=({:.3f},{:.3f}) hasPal={} isRL={} bytes={}",
                resourcePath, width, height, originX, originY, hasPal ? 1 : 0,
                lowercase(compress) == "rl" ? 1 : 0,
                resource ? resource->data.size() : 0);
        }
    }

} // namespace motion::detail
