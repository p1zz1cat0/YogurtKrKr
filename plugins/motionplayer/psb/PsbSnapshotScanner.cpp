//
// Fill a snapshot from its PSB document.
//

#include "PsbSnapshotScanner.h"

#include <string>
#include <utility>

#include <spdlog/spdlog.h>

#include "PsbValueHelpers.h"

namespace motion::detail {

    namespace {

        bool looksLikeEmbeddedSourceKey(const std::string &value) {
            return value.find('/') != std::string::npos ||
                value.find('\\') != std::string::npos ||
                looksLikeStoragePath(value);
        }

    } // namespace

    void scanMotionSnapshot(
        MotionSnapshot &snapshot,
        std::shared_ptr<const CompiledMotion> precompiled,
        std::shared_ptr<ScriptLayers> prebuiltScriptLayers) {
        if(precompiled) {
            snapshot.compiled = std::move(precompiled);
            snapshot.scriptLayers = std::move(prebuiltScriptLayers);
        } else {
            auto layers = std::make_shared<ScriptLayers>();
            layers->document = snapshot.document;
            snapshot.compiled =
                compileMotion(snapshot.document->root(), layers.get());
            snapshot.scriptLayers = std::move(layers);
        }
        const auto &compiled = *snapshot.compiled;
        if(const int skipped = compiled.skippedItems()) {
            spdlog::warn("motion compile: {} items are not dictionaries: {}",
                         skipped, snapshot.path);
        }
        // Attached modules can extend the source list of a private composition.
        const auto sources = compiled.sources();
        snapshot.sourceCandidates.clear();
        if(sources.size() > 1) {
            snapshot.sourceCandidates.reserve(sources.size() - 1);
            for(std::size_t i = 1; i < sources.size(); ++i) {
                snapshot.sourceCandidates.emplace_back(
                    compiled.string(sources[i]));
            }
        }
        if(snapshot.document) {
            snapshot.resourcesByPath.reserve(
                snapshot.document->resources().size());
            for(const auto &[path, resource] : snapshot.document->resources()) {
                snapshot.resourcesByPath.emplace(path, resource);
                if(looksLikeEmbeddedSourceKey(path)) {
                    appendUnique(snapshot.sourceCandidates, path);
                }
            }
        }
    }

} // namespace motion::detail
