add_library(huxerui_ide_process STATIC
        src/process_common.cpp
)

if (WIN32)
    target_sources(huxerui_ide_process PRIVATE src/process_windows.cpp)
elseif (IOS OR EMSCRIPTEN)
    target_sources(huxerui_ide_process PRIVATE src/process_noop.cpp)
else ()
    target_sources(huxerui_ide_process PRIVATE src/process_posix.cpp)
endif ()

set_target_properties(huxerui_ide_process PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
)
target_compile_features(huxerui_ide_process PUBLIC cxx_std_20)
target_compile_options(huxerui_ide_process PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
if (WIN32 AND MSVC AND HUXERUI_SDK_STATIC_CRT AND NOT CMAKE_MSVC_RUNTIME_LIBRARY)
    set_target_properties(huxerui_ide_process PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif ()
target_include_directories(huxerui_ide_process PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if (TARGET HuxerUI::huxerui_static)
    target_link_libraries(huxerui_ide_process PUBLIC HuxerUI::huxerui_static)
elseif (TARGET HuxerUI::huxerui)
    target_link_libraries(huxerui_ide_process PUBLIC HuxerUI::huxerui)
endif ()

if (WIN32)
    target_compile_definitions(huxerui_ide_process PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

add_library(HuxerUI::Process ALIAS huxerui_ide_process)
