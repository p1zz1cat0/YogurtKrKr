//
// Compiler stages of CompiledMotion. Only CompiledMotion.cpp calls them.
//
#pragma once

#include <cstdint>

#include "../CompiledMotion.h"
#include "Builder.h"

namespace motion::detail {

    // Returns true when metadata.timelineControl is authored as a list.
    bool compileVariablesToBuilder(PSB::PSBView root, ImageBuilder &builder);

    // Populates clips, nodes, frames, payloads, sources, and events.
    void compileClipsToBuilder(PSB::PSBView root, ImageBuilder &builder,
                               ScriptLayers *scriptLayers,
                               std::int32_t &skippedItems);

} // namespace motion::detail
