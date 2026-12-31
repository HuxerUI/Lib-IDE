cmake_minimum_required(VERSION 3.24)
project(NibCppPlugin VERSION 0.1.0 LANGUAGES CXX)

set(_sdk_target "${LIB_IDE_PLUGIN_SDK_TARGET}")
if (NOT _sdk_target AND TARGET huxerui_ide)
    set(_sdk_target huxerui_ide)
endif ()
if (NOT _sdk_target)
    message(FATAL_ERROR "NibCppPlugin must be added from a host build providing HuxerUI::IDE and HuxerUI::Process")
endif ()

add_library(nib_plugin_cpp SHARED
        src/cpp_plugin.cpp
)
target_include_directories(nib_plugin_cpp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../nib/include")
target_link_libraries(nib_plugin_cpp PRIVATE HuxerUI::Process nlohmann_json::nlohmann_json)
hpk_add_plugin(nib_plugin_cpp
        SDK_TARGET "${_sdk_target}"
        MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/plugin.json.in"
        RESOURCE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/resources"
        RESOURCE_NAMESPACE nib_cpp_res
)
if (MSVC)
    target_compile_options(nib_plugin_cpp PRIVATE /W4 /permissive- /bigobj)
elseif (NOT WIN32)
    target_compile_options(nib_plugin_cpp PRIVATE -Wall -Wextra -Wpedantic)
endif ()
