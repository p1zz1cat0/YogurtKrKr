cmake_minimum_required(VERSION 3.28)

find_program(CCACHE_PROGRAM ccache)

if (CCACHE_PROGRAM)
    set(CMAKE_C_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    set(CMAKE_CXX_COMPILER_LAUNCHER "${CCACHE_PROGRAM}")
    message(STATUS "Ccache found: ${CCACHE_PROGRAM}")
endif ()

add_compile_definitions(
        $<$<CONFIG:Debug>:DEBUG>
        $<$<CONFIG:Debug>:_DEBUG>   # 对于 MSVC 兼容性
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
)

set(CMAKE_TOOLCHAIN_FILE $ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake)

set(APP_NAME krkr2)

project(${APP_NAME})

option(BUILD_TOOLS "build tools execute build(exclude android ios)" ON)

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(KRKR2CORE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/core)
set(KRKR2PLUGIN_PATH ${CMAKE_CURRENT_SOURCE_DIR}/plugins)

if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/EHsc>" "/MP" "/utf-8")
    add_link_options("/ignore:4099" "/INCREMENTAL" "/DEBUG:FASTLINK")
    # set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT MACOS)
    message(FATAL_ERROR "This fork builds for macOS only; configure with -DMACOS=ON")
endif()
if(MACOS)
    enable_language(OBJCXX)
    if(NOT YOGHOURT_SPATIAL_PRESENTER_DIR)
        message(FATAL_ERROR "YOGHOURT_SPATIAL_PRESENTER_DIR is required for the macOS KrKr2 build")
    endif()
    if(NOT YOGHOURT_SURFACE_RELAY_DIR)
        message(FATAL_ERROR "YOGHOURT_SURFACE_RELAY_DIR is required for the macOS KrKr2 build")
    endif()
    include(${YOGHOURT_SPATIAL_PRESENTER_DIR}/Sources.cmake)
    set(YOGHOURT_SPATIAL_PRESENTER_SOURCE
            ${YOGHOURT_SPATIAL_PRESENTER_SOURCES}
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtSpatialPresenter.h
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtDockIcon.mm
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtDockIcon.h
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtWindowPresentation.mm
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtWindowPresentation.h
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/cunny/cunny_metal.h
    )
    set(YOGHOURT_SURFACE_RELAY_SOURCE
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing.h
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing/SharedEvents.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing/SlotSurface.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRingComponentTest.h
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRingComponentTest.mm
    )
    set(APP_UI_RES
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/Icon.icns
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/Info.plist
    )
    add_executable(${PROJECT_NAME}
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/main.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/EngineWindow.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/EngineWindow.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/PresenterSubmitTest.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/PresenterSubmitTest.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/SpatialStage.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/SpatialStage.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FramePacer.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FramePacer.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FrameReport.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FrameReport.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SourceCopy.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SourceCopy.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SpatialOutput.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SpatialOutput.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtCursor.h
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtCursor.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtPresentation.mm
            ${YOGHOURT_SPATIAL_PRESENTER_SOURCE}
            ${YOGHOURT_SURFACE_RELAY_SOURCE}
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/Prefix.pch
            ${APP_UI_RES}
    )
endif()

target_include_directories(${PROJECT_NAME} PUBLIC ${KRKR2CORE_PATH}/environ/cocos2d)
if(MACOS)
    target_include_directories(${PROJECT_NAME} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}
            ${YOGHOURT_SURFACE_RELAY_DIR}
    )
    set_source_files_properties(
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtPresentation.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/EngineWindow.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/PresenterSubmitTest.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/RendererSelfTest/SpatialStage.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FramePacer.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/FrameReport.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SourceCopy.mm
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos/YoghourtSpatialAdapter/SpatialOutput.mm
            ${YOGHOURT_SPATIAL_PRESENTER_SOURCES}
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/YoghourtWindowPresentation.mm
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}/WindowPresentationComponentTest.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing/SharedEvents.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRing/SlotSurface.mm
            ${YOGHOURT_SURFACE_RELAY_DIR}/IOSurfaceRingComponentTest.mm
            PROPERTIES COMPILE_FLAGS "-fobjc-arc"
    )
endif()

# external lib
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/external)

# build library
add_subdirectory(${KRKR2CORE_PATH})
add_subdirectory(${KRKR2PLUGIN_PATH})

if(MACOS)
    target_include_directories(core_environ_module PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/platforms/apple/macos
            ${YOGHOURT_SPATIAL_PRESENTER_DIR}
    )
endif()

target_link_libraries(${PROJECT_NAME} PUBLIC
    krkr2plugin krkr2core
)
if(MACOS)
    find_library(APPKIT_FRAMEWORK AppKit REQUIRED)
    find_library(IMAGEIO_FRAMEWORK ImageIO REQUIRED)
    find_library(IOSURFACE_FRAMEWORK IOSurface REQUIRED)
    find_library(METAL_FRAMEWORK Metal REQUIRED)
    find_library(METALFX_FRAMEWORK MetalFX REQUIRED)
    find_library(QUARTZCORE_FRAMEWORK QuartzCore REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE
            ${APPKIT_FRAMEWORK}
            ${IMAGEIO_FRAMEWORK}
            ${IOSURFACE_FRAMEWORK}
            ${METAL_FRAMEWORK}
            ${METALFX_FRAMEWORK}
            ${QUARTZCORE_FRAMEWORK}
    )
endif()

set_target_properties(${APP_NAME} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${APP_NAME}"
    MACOSX_BUNDLE ON
    RESOURCE "${APP_UI_RES};core/resources/NotoSansCJK-Regular.ttc;core/resources/default.cur")
target_sources(${APP_NAME} PRIVATE
    core/resources/NotoSansCJK-Regular.ttc
    core/resources/default.cur
    core/resources/locale/en_us.xml
    core/resources/locale/zh_cn.xml)
set_source_files_properties(core/resources/locale/en_us.xml core/resources/locale/zh_cn.xml
    PROPERTIES MACOSX_PACKAGE_LOCATION Resources/locale)

if(BUILD_TOOLS AND NOT (IOS OR ANDROID))
    add_subdirectory(tools)
endif()
