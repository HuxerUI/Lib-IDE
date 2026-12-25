if (NOT TARGET HuxerUI::testing)
    if (HUXERUI_HOME AND EXISTS "${HUXERUI_HOME}/CMakeLists.txt")
        message(FATAL_ERROR "Lib-IDE tests require HUXERUI_BUILD_TESTING_LIBRARY=ON when building against HuxerUI source")
    elseif (HUXERUI_HOME)
        find_package(HuxerUI CONFIG REQUIRED COMPONENTS static testing
                PATHS "${HUXERUI_HOME}"
                NO_DEFAULT_PATH
                NO_CMAKE_FIND_ROOT_PATH
        )
    else ()
        find_package(HuxerUI CONFIG REQUIRED COMPONENTS static testing)
    endif ()
endif ()

function(huxerui_ide_add_test test_name source_file)
    add_executable(${test_name} ${source_file})
    target_compile_features(${test_name} PRIVATE cxx_std_20)
    target_link_libraries(${test_name} PRIVATE
            HuxerUI::IDE
            HuxerUI::Process
            HuxerUI::FileWatch
            HuxerUI::DAP
            HuxerUI::testing
    )
    huxerui_enable_codegen(${test_name})
    if (DEFINED HUXERUI_BUILTIN_RESOURCE_PACKAGE)
        target_compile_definitions(${test_name} PRIVATE
                HUXERUI_IDE_TEST_BUILTIN_RESOURCES="${HUXERUI_BUILTIN_RESOURCE_PACKAGE}"
        )
    endif ()
    add_test(NAME ${test_name} COMMAND ${test_name})
    set_tests_properties(${test_name} PROPERTIES TIMEOUT 30)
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
