//
// Fill a snapshot from its PSB document.
//
#pragma once

#include <memory>

#include "../motion/MotionTypes.h"

namespace motion::detail {

    // Bind a precompiled Motion Image (skipping compilation on disk cache hits)
    // or compile snapshot.document, then collect its resources and source names.
    void scanMotionSnapshot(
        MotionSnapshot &snapshot,
        std::shared_ptr<const CompiledMotion> precompiled = nullptr,
        std::shared_ptr<ScriptLayers> prebuiltScriptLayers = nullptr);

} // namespace motion::detail
