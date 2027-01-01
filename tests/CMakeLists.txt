if (NOT TARGET HuxerUI::testing)
    set(_ide_test_core_component static)
    if (HUXERUI_IDE_ENABLE_PLUGINKIT AND NOT ANDROID AND NOT IOS AND NOT EMSCRIPTEN)
        set(_ide_test_core_component shared)
    endif ()
    if (HUXERUI_HOME AND EXISTS "${HUXERUI_HOME}/CMakeLists.txt")
        message(FATAL_ERROR "Lib-IDE tests require HUXERUI_BUILD_TESTING_LIBRARY=ON when building against HuxerUI source")
    elseif (HUXERUI_HOME)
        find_package(HuxerUI CONFIG REQUIRED COMPONENTS ${_ide_test_core_component} testing
                PATHS "${HUXERUI_HOME}"
                NO_DEFAULT_PATH
                NO_CMAKE_FIND_ROOT_PATH
        )
    else ()
        find_package(HuxerUI CONFIG REQUIRED COMPONENTS ${_ide_test_core_component} testing)
    endif ()
endif ()

if (HUXERUI_IDE_ENABLE_PLUGINKIT AND TARGET hpk-worker AND NOT TARGET ide_tests_stage_runtime)
    set(_ide_stage_cmds
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:hpk-worker>" "${CMAKE_CURRENT_BINARY_DIR}"
    )
    if (WIN32)
        list(APPEND _ide_stage_cmds
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:HuxerUI::huxerui>" "${CMAKE_CURRENT_BINARY_DIR}"
        )
    endif ()
    add_custom_target(ide_tests_stage_runtime
            ${_ide_stage_cmds}
            DEPENDS hpk-worker
            VERBATIM
    )
endif ()

function(huxerui_ide_add_test test_name source_file)
    add_executable(${test_name} ${source_file})
    target_compile_features(${test_name} PRIVATE cxx_std_20)
    if (MSVC)
        target_compile_options(${test_name} PRIVATE /utf-8)
    endif ()
    huxerui_use_library(${test_name} TARGET HuxerUI::IDE)
    target_link_libraries(${test_name} PRIVATE
            HuxerUI::Process
            HuxerUI::FileWatch
            HuxerUI::DAP
            HuxerUI::testing
    )
    huxerui_enable_codegen(${test_name})
    if (DEFINED HUXERUI_BUILTIN_RESOURCE_PACKAGE)
        huxerui_add_resources(${test_name} PACKAGE "${HUXERUI_BUILTIN_RESOURCE_PACKAGE}")
        target_compile_definitions(${test_name} PRIVATE
                HUXERUI_IDE_TEST_BUILTIN_RESOURCES="$<TARGET_PROPERTY:${test_name},HUXERUI_RESOURCE_PACKAGE>"
        )
    endif ()
    if (HUXERUI_IDE_ENABLE_PLUGINKIT AND TARGET ide_tests_stage_runtime)
        add_dependencies(${test_name} ide_tests_stage_runtime)
        target_compile_definitions(${test_name} PRIVATE
                HUXERUI_IDE_TEST_WORKER_PATH="$<TARGET_FILE:hpk-worker>"
        )
    endif ()
    add_test(NAME ${test_name} COMMAND ${test_name})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 180)
endfunction()

huxerui_ide_add_test(ide_test_process test_process.cpp)
huxerui_ide_add_test(ide_test_fswatch test_fswatch.cpp)
huxerui_ide_add_test(ide_test_vfs_and_bus test_vfs_and_bus.cpp)
huxerui_ide_add_test(ide_test_workbench_ui test_workbench_ui.cpp)
huxerui_ide_add_test(ide_test_m1_services test_m1_services.cpp)
huxerui_ide_add_test(ide_test_workbench_m1_ui test_workbench_m1_ui.cpp)
huxerui_ide_add_test(ide_test_project_system test_project_system.cpp)
huxerui_ide_add_test(ide_test_language_service test_language_service.cpp)
huxerui_ide_add_test(ide_test_debug_service test_debug_service.cpp)
huxerui_ide_add_test(ide_test_plugin_host test_plugin_host.cpp)
huxerui_ide_add_test(ide_test_editing_safety test_editing_safety.cpp)
huxerui_ide_add_test(ide_test_run_configs test_run_configs.cpp)
huxerui_ide_add_test(ide_test_git_workflows test_git_workflows.cpp)
huxerui_ide_add_test(ide_test_workspace_settings test_workspace_settings.cpp)
huxerui_ide_add_test(ide_test_explorer_terminal test_explorer_terminal.cpp)
huxerui_ide_add_test(ide_test_testing_service test_testing_service.cpp)
huxerui_ide_add_test(ide_test_project_templates test_project_templates.cpp)

if (HUXERUI_IDE_ENABLE_PLUGINKIT AND NOT EMSCRIPTEN AND NOT ANDROID AND NOT IOS)
    set(_ide_test_bundled_root "${CMAKE_CURRENT_BINARY_DIR}/bundled-plugins/$<CONFIG>")
    set(_mock_plugin_dir "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/bundled_mock")
    add_library(ide_test_bundled_mock SHARED "${_mock_plugin_dir}/bundled_mock_plugin.cpp")
    target_link_libraries(ide_test_bundled_mock PRIVATE HuxerUI::RemoteRender)
    hpk_add_plugin(ide_test_bundled_mock
            SDK_TARGET huxerui_ide
            MANIFEST "${_mock_plugin_dir}/plugin.json.in"
            RESOURCE_ROOT "${_mock_plugin_dir}/resources"
            RESOURCE_NAMESPACE mock_bundled_res
    )
    if (MSVC)
        target_compile_options(ide_test_bundled_mock PRIVATE /W4 /permissive- /bigobj)
    endif ()
    hpk_bundle_plugin(ide_test_plugin_host
            TARGET ide_test_bundled_mock
            OUTPUT_DIRECTORY "${_ide_test_bundled_root}"
    )
    target_compile_definitions(ide_test_plugin_host PRIVATE
            HUXERUI_IDE_TEST_BUNDLED_PLUGINS_DIR="${_ide_test_bundled_root}"
    )
endif ()
