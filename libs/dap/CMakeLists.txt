add_library(huxerui_ide_dap STATIC
        src/dap_framing.cpp
)

set_target_properties(huxerui_ide_dap PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
)
target_compile_features(huxerui_ide_dap PUBLIC cxx_std_20)
target_compile_options(huxerui_ide_dap PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
if (WIN32 AND MSVC AND HUXERUI_SDK_STATIC_CRT AND NOT CMAKE_MSVC_RUNTIME_LIBRARY)
    set_target_properties(huxerui_ide_dap PROPERTIES
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
endif ()
target_include_directories(huxerui_ide_dap PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if (TARGET HuxerUI::huxerui_static)
    target_link_libraries(huxerui_ide_dap PUBLIC HuxerUI::huxerui_static)
elseif (TARGET HuxerUI::huxerui)
    target_link_libraries(huxerui_ide_dap PUBLIC HuxerUI::huxerui)
endif ()

add_library(HuxerUI::DAP ALIAS huxerui_ide_dap)
