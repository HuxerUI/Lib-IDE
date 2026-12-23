add_library(huxerui_ide_fswatch STATIC
        src/fswatch_common.cpp
)

if (WIN32)
    target_sources(huxerui_ide_fswatch PRIVATE src/fswatch_windows.cpp)
elseif (APPLE AND NOT IOS)
    target_sources(huxerui_ide_fswatch PRIVATE src/fswatch_macos.cpp)
    target_link_libraries(huxerui_ide_fswatch PRIVATE "-framework CoreServices")
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    target_sources(huxerui_ide_fswatch PRIVATE src/fswatch_linux.cpp)
else ()
    target_sources(huxerui_ide_fswatch PRIVATE src/fswatch_noop.cpp)
endif ()

set_target_properties(huxerui_ide_fswatch PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
)
target_compile_features(huxerui_ide_fswatch PUBLIC cxx_std_20)
target_compile_options(huxerui_ide_fswatch PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
if (WIN32 AND MSVC AND HUXERUI_SDK_STATIC_CRT AND NOT CMAKE_MSVC_RUNTIME_LIBRARY)
    set_target_properties(huxerui_ide_fswatch PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif ()
target_include_directories(huxerui_ide_fswatch PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if (TARGET HuxerUI::huxerui_static)
    target_link_libraries(huxerui_ide_fswatch PUBLIC HuxerUI::huxerui_static)
elseif (TARGET HuxerUI::huxerui)
    target_link_libraries(huxerui_ide_fswatch PUBLIC HuxerUI::huxerui)
endif ()

if (WIN32)
    target_compile_definitions(huxerui_ide_fswatch PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

add_library(HuxerUI::FileWatch ALIAS huxerui_ide_fswatch)
