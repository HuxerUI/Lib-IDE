cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(nib VERSION 0.1.0 LANGUAGES NONE)

# Enable Lib-PluginKit external plugin host by default on desktop platforms.
set(_nib_pluginkit_default OFF)
if (NOT EMSCRIPTEN AND NOT ANDROID AND NOT IOS)
    set(_nib_pluginkit_default ON)
endif ()
option(HUXERUI_IDE_ENABLE_PLUGINKIT "Enable HuxerUI::PluginKit external plugin host" ${_nib_pluginkit_default})
if (HUXERUI_IDE_ENABLE_PLUGINKIT)
    set(HUXERUI_IDE_PLUGIN_SDK_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/plugin-sdk/$<CONFIG>" CACHE STRING "" FORCE)
endif ()

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (WIN32)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (APPLE AND NOT IOS)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
endif ()

huxerui_add_app(nib
        SOURCES
            ${APP_SOURCE_FILES}
        BUNDLE_NAME
            "Nib"
        BUNDLE_IDENTIFIER
            "org.huxerui.nib"
)
huxerui_add_resources(nib
        ROOT resources
        NAMESPACE app
)

huxerui_use_library(nib
        TARGET HuxerUI::IDE
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY AND TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(nib PRIVATE nlohmann_json::nlohmann_json)
endif ()

if (HUXERUI_IDE_ENABLE_PLUGINKIT)
    hpk_use_worker(nib)
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY AND NOT EMSCRIPTEN AND NOT ANDROID AND NOT IOS)
        set(LIB_IDE_PLUGIN_SDK_TARGET huxerui_ide)
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../plugins/huxerui" "${CMAKE_CURRENT_BINARY_DIR}/nib-plugins/huxerui")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../plugins/mcpp" "${CMAKE_CURRENT_BINARY_DIR}/nib-plugins/mcpp")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../plugins/cpp" "${CMAKE_CURRENT_BINARY_DIR}/nib-plugins/cpp")
        hpk_bundle_plugin(nib TARGET nib_plugin_huxerui)
        hpk_bundle_plugin(nib TARGET nib_plugin_mcpp)
        hpk_bundle_plugin(nib TARGET nib_plugin_cpp)
    endif ()
endif ()

huxerui_configure_project_app(nib)
