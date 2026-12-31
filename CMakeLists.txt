cmake_minimum_required(VERSION 3.24)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(ide VERSION 0.1.0 LANGUAGES NONE)

# Feature options — declare HUXERUI_IDE_ENABLE_PLUGINKIT before HuxerUIProject.cmake so
# standalone builds select the matching shared/static HuxerUI SDK component automatically.
option(HUXERUI_IDE_ENABLE_PLUGINKIT "Enable HuxerUI::PluginKit external plugin host" OFF)
if (EMSCRIPTEN)
    set(HUXERUI_IDE_ENABLE_PLUGINKIT OFF CACHE BOOL "Lib-PluginKit is unsupported on Web" FORCE)
elseif (IOS AND HUXERUI_IDE_ENABLE_PLUGINKIT AND DEFINED CMAKE_OSX_DEPLOYMENT_TARGET
        AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "26.0")
    message(STATUS "Lib-IDE: disabling HUXERUI_IDE_ENABLE_PLUGINKIT because iOS deployment target < 26.0")
    set(HUXERUI_IDE_ENABLE_PLUGINKIT OFF CACHE BOOL "" FORCE)
endif ()

# Top-level unit & windowless UI tests (never pulled into downstream app builds).
# Declare before HuxerUIProject.cmake so local HuxerUI source checkouts enable HUXERUI_BUILD_TESTING_LIBRARY.
set(_huxerui_ide_tests_default OFF)
if (CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND NOT CMAKE_CROSSCOMPILING)
    set(_huxerui_ide_tests_default ON)
endif ()
option(HUXERUI_IDE_BUILD_TESTS "Build Lib-IDE unit and windowless UI tests" ${_huxerui_ide_tests_default})

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/IdeDependencies.cmake")

# Feature options — all six platforms compile cleanly; platform-incompatible
# backends are gated automatically via runtime capabilities and feature flags.
option(HUXERUI_IDE_ENABLE_ICONS "Enable HuxerUI::Icons vector icon integration" ON)
option(HUXERUI_IDE_ENABLE_CODEEDITOR "Enable HuxerUI::CodeEditor integration" ON)
option(HUXERUI_IDE_ENABLE_SWEETLINE "Enable SweetLine syntax highlighting" ON)
option(HUXERUI_IDE_ENABLE_MARKDOWN "Enable HuxerUI::Markdown preview integration" ON)
option(HUXERUI_IDE_ENABLE_TERMINAL "Enable HuxerUI::Terminal integration" ON)
option(HUXERUI_IDE_ENABLE_DATATABLE "Enable HuxerUI::DataTable integration" OFF)

if (EMSCRIPTEN)
    option(HUXERUI_IDE_ENABLE_GIT "Enable HuxerUI::Git integration (OFF by default on Web)" OFF)
    set(HUXERUI_IDE_ENABLE_SQLITE OFF CACHE BOOL "Lib-SQLite is unsupported on Web" FORCE)
else ()
    option(HUXERUI_IDE_ENABLE_GIT "Enable HuxerUI::Git integration" ON)
    option(HUXERUI_IDE_ENABLE_SQLITE "Enable HuxerUI::SQLite persistence" ON)
endif ()

# Upstream SweetLine 2.0.0 ships prebuilt Oniguruma archives for ios/arm64 and ios/simulator-arm64
# (no simulator-x86_64 slice). Disable SweetLine automatically when Xcode requests an x86_64
# or universal arm64;x86_64 iOS Simulator slice so generic simulator builds remain green.
if (IOS AND HUXERUI_IDE_ENABLE_SWEETLINE AND CMAKE_OSX_ARCHITECTURES MATCHES "(;|x86_64)")
    message(STATUS "Lib-IDE: disabling HUXERUI_IDE_ENABLE_SWEETLINE for iOS architectures '${CMAKE_OSX_ARCHITECTURES}' "
                   "(SweetLine 2.0.0 prebuilt Oniguruma provides arm64 only; pass --abi arm64 on Apple Silicon)")
    set(HUXERUI_IDE_ENABLE_SWEETLINE OFF CACHE BOOL "" FORCE)
endif ()

file(GLOB_RECURSE LIBRARY_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (ANDROID)
    file(GLOB_RECURSE LIBRARY_ANDROID_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/android/src/main/cpp/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_ANDROID_SOURCE_FILES})
endif ()
if (WIN32)
    file(GLOB_RECURSE LIBRARY_WINDOWS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WINDOWS_SOURCE_FILES})
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB_RECURSE LIBRARY_LINUX_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_LINUX_SOURCE_FILES})
endif ()
if (APPLE AND NOT IOS)
    file(GLOB_RECURSE LIBRARY_MACOS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cxx"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.mm"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_MACOS_SOURCE_FILES})
elseif (IOS)
    file(GLOB_RECURSE LIBRARY_IOS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cxx"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.mm"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_IOS_SOURCE_FILES})
endif ()
if (EMSCRIPTEN)
    file(GLOB_RECURSE LIBRARY_WEB_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/web/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WEB_SOURCE_FILES})
endif ()

huxerui_add_library(huxerui_ide
        SOURCES
            ${LIBRARY_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::IDE ALIAS huxerui_ide)

huxerui_add_resources(huxerui_ide
        ROOT resources
        NAMESPACE huxerui_ide
)

# Register HuxerUI ecosystem dependencies before the graph-only return.
huxerui_ide_register_ecosystem_libraries(huxerui_ide)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_compile_features(huxerui_ide PUBLIC cxx_std_20)
target_include_directories(huxerui_ide PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if (WIN32)
    target_compile_definitions(huxerui_ide PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()
if (MSVC)
    target_compile_options(huxerui_ide PRIVATE /bigobj)
endif ()

# Propagate feature macros to implementation and consumers where needed.
if (HUXERUI_IDE_ENABLE_ICONS)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_ICONS=1)
endif ()
if (HUXERUI_IDE_ENABLE_CODEEDITOR)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_CODEEDITOR=1)
endif ()
if (HUXERUI_IDE_ENABLE_SWEETLINE)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_SWEETLINE=1)
endif ()
if (HUXERUI_IDE_ENABLE_MARKDOWN)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_MARKDOWN=1)
endif ()
if (HUXERUI_IDE_ENABLE_TERMINAL)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_TERMINAL=1)
endif ()
if (HUXERUI_IDE_ENABLE_GIT)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_GIT=1)
    if (IOS)
        # libgit2 links against system zlib & Security on iOS; expose -lz so HuxerUI's iOS link.rsp includes it.
        target_link_libraries(huxerui_ide INTERFACE z "-framework Security")
    endif ()
endif ()
if (HUXERUI_IDE_ENABLE_SQLITE)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_SQLITE=1)
endif ()
if (HUXERUI_IDE_ENABLE_DATATABLE)
    target_compile_definitions(huxerui_ide PRIVATE HUXERUI_IDE_HAS_DATATABLE=1)
endif ()
if (HUXERUI_IDE_ENABLE_PLUGINKIT)
    target_compile_definitions(huxerui_ide PUBLIC HUXERUI_IDE_HAS_PLUGINKIT=1)
    set(_ide_sdk_clang_options
            "-I${CMAKE_CURRENT_SOURCE_DIR}/include"
            "-DHUXERUI_IDE_HAS_PLUGINKIT=1"
    )
    if (WIN32)
        list(APPEND _ide_sdk_clang_options -DWIN32_LEAN_AND_MEAN -DNOMINMAX)
    endif ()
    set(_ide_sdk_output_args)
    if (DEFINED HUXERUI_IDE_PLUGIN_SDK_OUTPUT_DIR AND NOT "${HUXERUI_IDE_PLUGIN_SDK_OUTPUT_DIR}" STREQUAL "")
        set(_ide_sdk_output_args OUTPUT_DIRECTORY "${HUXERUI_IDE_PLUGIN_SDK_OUTPUT_DIR}")
    endif ()
    hpk_add_sdk(huxerui_ide
            HEADERS
                include/huxerui/ide/detail/contract_macros.h
                include/huxerui/ide/extension_points.h
                include/huxerui/ide/types.h
                include/huxerui/ide/uri.h
                include/huxerui/ide/receivers.h
                include/huxerui/ide/contracts.h
                include/huxerui/ide/ui_contracts.h
            BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include"
            ${_ide_sdk_output_args}
            CLANG_OPTIONS ${_ide_sdk_clang_options}
    )
endif ()

# Zero-business-dependency upstream-candidate static sublibraries.
# Linked PRIVATE so huxerui package automatically bundles them as static slices
# without leaking non-root include paths into prebuilt library consumers.
add_subdirectory(libs/process)
add_subdirectory(libs/fswatch)
add_subdirectory(libs/dap)

target_link_libraries(huxerui_ide PRIVATE
        huxerui_ide_process
        huxerui_ide_fswatch
        huxerui_ide_dap
)

huxerui_ide_register_third_party_libraries(huxerui_ide)

if (HUXERUI_IDE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif ()
