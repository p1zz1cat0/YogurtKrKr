// Create the persistent nodes of a Player from a compiled clip.
#pragma once

namespace motion {
    class Player;
    class ResourceManager;
} // namespace motion

namespace motion::detail {

    class CompiledMotion;
    struct ClipRecord;
    struct PlayerRuntime;

    // Append the nodes of the clip after the persistent root node. The
    // parameter table of the runtime must already belong to the clip. The
    // motion image must stay alive as long as the nodes.
    void buildNodeTree(PlayerRuntime &runtime, const CompiledMotion &motion,
                       const ClipRecord &clip,
                       motion::ResourceManager *resourceManager = nullptr,
                       motion::Player *ownerPlayer = nullptr,
                       int parentCompletionType = 0);

} // namespace motion::detail
