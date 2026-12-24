cmake_minimum_required(VERSION 3.19)
project(motionplayer)

add_library(${PROJECT_NAME} STATIC)

target_sources(${PROJECT_NAME}
    PUBLIC
        main.cpp
    PRIVATE
        emote/EmotePlayer.cpp
        motion/CompiledMotion.cpp
        motion/CompiledMotion/Builder.cpp
        motion/CompiledMotion/Clips.cpp
        motion/CompiledMotion/Storage.cpp
        motion/CompiledMotion/Validate.cpp
        motion/CompiledMotion/Variables.cpp
        motion/MotionPhysics.cpp
        motion/QueuedAnimator.cpp
        motion/RoutedTransition.cpp
        player/PlayerCore.cpp
        player/PlayerPlayback.cpp
        player/PlayerControllers.cpp
        player/PlayerTimelineControl.cpp
        player/PlayerPhysics.cpp
        player/PlayerFrameProgress.cpp
        player/PlayerResource.cpp
        player/PlayerMotionLoad.cpp
        player/PlayerVariable.cpp
        player/VariableState.cpp
        player/PlayerTimeline.cpp
        player/PlayerLayerQuery.cpp
        player/PlayerDrawDispatch.cpp
        render/PlayerRender.cpp
        render/PlayerRenderD3D.cpp
        render/PlayerRenderTargets.cpp
        render/RenderGraphBuilder.cpp
        render/RenderOps.cpp
        render/RenderTarget.cpp
        render/RenderExecutor.cpp
        render/RenderExecutor/TexturePool.cpp
        render/RenderExecutor/DrawOps.cpp
        render/RenderExecutor/MaskOps.cpp
        render/RenderExecutor/Plan.cpp
        render/RenderExecutor/SoftwareFallback.cpp
        update/PlayerUpdateLayers.cpp
        update/PlayerUpdateLayerEval.cpp
        update/PlayerFrameVariables.cpp
        update/FrameSampling.cpp
        update/PlayerUpdateGeometry.cpp
        update/PlayerUpdateChildMotion.cpp
        update/PlayerUpdateParticles.cpp
        update/PlayerUpdateAnchor.cpp
        emote/D3DAdaptor.cpp
        psb/ResourceManager.cpp
        psb/SourceCache.cpp
        psb/SourceCache/DynamicAtlas.cpp
        psb/SourceCache/PixelDecode.cpp
        psb/SourceCache/TextureStore.cpp
        motion/RuntimeSupport.cpp
        psb/SnapshotCache.cpp
        psb/SnapshotCache/DiskStore.cpp
        psb/SnapshotCache/Fingerprint.cpp
        psb/PsbSnapshotScanner.cpp
        psb/PsbValueHelpers.cpp
        emote/LogoChainTrace.cpp
        motion/NodeTree.cpp
        motion/MotionNodeBridge.cpp
        emote/MotionTraceWeb.cpp
        render/PrivateMotionGLL.cpp
        emote/SeparateLayerAdaptor.cpp
)

target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

target_link_libraries(${PROJECT_NAME} PRIVATE krkr2plugin)
