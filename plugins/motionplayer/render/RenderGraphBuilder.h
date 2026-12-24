#pragma once

#include "RenderGraph.h"

namespace motion {
    class Player;
}

namespace motion::render {

    // Kind of resolved source handle that the builder stores in the graph.
    enum class SourceMode : std::uint8_t {
        // Resolve CPU bitmaps plus the render-manager mesh image.
        // Use this mode for Layer targets and the continuous-mask path.
        Bitmap = 0,
        // Resolve GPU textures only.
        // Use this mode for the direct GPU binary-stencil path.
        Texture = 1,
    };

    // Target canvas description for one graph build.
    struct Viewport {
        std::int32_t canvasWidth = 0;
        std::int32_t canvasHeight = 0;
        SourceMode sourceMode = SourceMode::Bitmap;
        // Clear the target before drawing. Mirrors Player::setClearEnabled.
        bool clearEnabled = false;
        // Packed ARGB color that the executor uses to clear the target.
        std::uint32_t clearColor = 0x00000000u;
    };

    // Translate the evaluated node tree of a Player (and its nested child
    // Players) into one self-contained RenderGraph.
    //
    // The builder never writes graph state back into MotionNode or Player,
    // except for the draw-space bounds snapshot that hit testing reads.
    //
    // Typical use:
    //   RenderGraphBuilder builder;
    //   auto graph = builder.build(player, viewport);
    //   executor.render(graph, target);
    class RenderGraphBuilder {
    public:
        // Build the frame graph. Return an empty graph when the Player has no
        // active motion or no drawable command.
        RenderGraph build(Player &player, const Viewport &viewport);

    private:
        struct BuildContext;
    };

} // namespace motion::render
