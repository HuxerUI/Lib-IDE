if (HUXERUI_PROJECT_PLAN_OUTPUT)
    get_filename_component(HUXERUI_PROJECT_PLAN_DIRECTORY
            "${HUXERUI_PROJECT_PLAN_OUTPUT}"
            DIRECTORY
    )
    file(MAKE_DIRECTORY "${HUXERUI_PROJECT_PLAN_DIRECTORY}")
    file(WRITE "${HUXERUI_PROJECT_PLAN_OUTPUT}" [=[
{
  "schema": 1,
  "kind": "library",
  "name": "Lib-IDE",
  "id": "org.huxerui.lib.ide",
  "target": "ide",
  "namespace": "huxerui::ide",
  "publicTarget": "HuxerUI::IDE"
}
]=])
endif ()

if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    enable_language(CXX)
    if ((APPLE AND NOT IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src")
            OR (IOS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src"))
        enable_language(OBJCXX)
    endif ()
endif ()

if (NOT TARGET HuxerUI::huxerui AND NOT TARGET HuxerUI::huxerui_static)
    set(_huxerui_ide_components)
    if (HUXERUI_IDE_ENABLE_PLUGINKIT)
        if (ANDROID OR IOS OR EMSCRIPTEN)
            set(_huxerui_ide_components COMPONENTS static)
        else ()
            set(_huxerui_ide_components COMPONENTS shared)
        endif ()
    endif ()
    set(HUXERUI_HOME "$ENV{HUXERUI_HOME}" CACHE PATH "HuxerUI framework directory")
    if (HUXERUI_HOME AND EXISTS "${HUXERUI_HOME}/CMakeLists.txt"
            AND EXISTS "${HUXERUI_HOME}/include/huxerui/huxerui.h")
        set(HUXERUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(HUXERUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        if (HUXERUI_IDE_ENABLE_PLUGINKIT AND NOT ANDROID AND NOT IOS AND NOT EMSCRIPTEN)
            set(HUXERUI_BUILD_SHARED ON CACHE BOOL "" FORCE)
            set(HUXERUI_BUILD_STATIC OFF CACHE BOOL "" FORCE)
        else ()
            set(HUXERUI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
            set(HUXERUI_BUILD_STATIC ON CACHE BOOL "" FORCE)
        endif ()
        if (HUXERUI_IDE_BUILD_TESTS AND NOT DEFINED HUXERUI_BUILD_TESTING_LIBRARY)
            set(HUXERUI_BUILD_TESTING_LIBRARY ON)
        endif ()
        add_subdirectory("${HUXERUI_HOME}" "${CMAKE_BINARY_DIR}/huxerui-sdk" EXCLUDE_FROM_ALL)
    elseif (HUXERUI_HOME)
        find_package(HuxerUI CONFIG REQUIRED ${_huxerui_ide_components}
                PATHS "${HUXERUI_HOME}"
                NO_DEFAULT_PATH
                NO_CMAKE_FIND_ROOT_PATH
        )
    else ()
        find_package(HuxerUI CONFIG REQUIRED ${_huxerui_ide_components})
    endif ()
endif ()
