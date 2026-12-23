# Upstream HuxerUI ecosystem and third-party dependency wiring for Lib-IDE.
#
# All HuxerUI/Lib-* targets are acquired via huxerui_use_library() with pinned
# 40-character upstream commits by default, and may optionally be redirected to
# local checkouts via HUXERUI_IDE_<LIB>_PATH cache variables.

include_guard(GLOBAL)

# Helper: acquire a HuxerUI ecosystem library via PATH override or upstream URL+COMMIT.
function(_huxerui_ide_use_ecosystem_library consumer_target)
    cmake_parse_arguments(DEP
            "PUBLIC"
            "TARGET;PATH_VAR;URL;COMMIT"
            ""
            ${ARGN}
    )
    set(_scope_arg)
    if (DEP_PUBLIC)
        set(_scope_arg PUBLIC)
    endif ()
    set(_local_path "${${DEP_PATH_VAR}}")
    if (_local_path)
        huxerui_use_library(${consumer_target} ${_scope_arg}
                TARGET ${DEP_TARGET}
                PATH "${_local_path}"
        )
    else ()
        huxerui_use_library(${consumer_target} ${_scope_arg}
                TARGET ${DEP_TARGET}
                URL "${DEP_URL}"
                COMMIT "${DEP_COMMIT}"
        )
    endif ()
endfunction()

# Registers enabled HuxerUI/Lib-* libraries on target_name.
# Must be called BEFORE the HUXERUI_LIBRARY_GRAPH_ONLY early return so Android
# Gradle and iOS SwiftPM graph discovery sees every transitive library.
function(huxerui_ide_register_ecosystem_libraries target_name)
    set(HUXERUI_IDE_ICONS_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-Icons")
    set(HUXERUI_IDE_CODEEDITOR_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-CodeEditor")
    set(HUXERUI_IDE_MARKDOWN_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-Markdown")
    set(HUXERUI_IDE_TERMINAL_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-Terminal")
    set(HUXERUI_IDE_GIT_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-Git")
    set(HUXERUI_IDE_SQLITE_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-SQLite")
    set(HUXERUI_IDE_DATATABLE_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-DataTable")
    set(HUXERUI_IDE_PLUGINKIT_PATH "" CACHE PATH "Optional local checkout of HuxerUI/Lib-PluginKit")

    if (HUXERUI_IDE_ENABLE_ICONS)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Icons
                PATH_VAR HUXERUI_IDE_ICONS_PATH
                URL "https://github.com/HuxerUI/Lib-Icons.git"
                COMMIT "ff4b0f2ff9f82b390caa6bd245e9b042dd2755c4"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_CODEEDITOR)
        # Lib-IDE implements its own headless multi-provider LspLanguageAdapter
        # in M2+, so disable CodeEditor's editor-bound LSP helper by default.
        set(HUXERUI_CODEEDITOR_BUILD_LSP OFF CACHE BOOL "" FORCE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::CodeEditor
                PATH_VAR HUXERUI_IDE_CODEEDITOR_PATH
                URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
                COMMIT "ba1b621e4e73b98bd7d72c38494907e40c9d8a6d"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_MARKDOWN)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Markdown
                PATH_VAR HUXERUI_IDE_MARKDOWN_PATH
                URL "https://github.com/HuxerUI/Lib-Markdown.git"
                COMMIT "6c015783c5037db6b812d6bb34e58a6af6ce7c53"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_TERMINAL)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Terminal
                PATH_VAR HUXERUI_IDE_TERMINAL_PATH
                URL "https://github.com/HuxerUI/Lib-Terminal.git"
                COMMIT "b9268de09cc028a4110dfe8b90c1bce96dd5b0b2"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_GIT)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Git
                PATH_VAR HUXERUI_IDE_GIT_PATH
                URL "https://github.com/HuxerUI/Lib-Git.git"
                COMMIT "dd3ca198aed1a92745c9685c36e986510a824f96"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_SQLITE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::SQLite
                PATH_VAR HUXERUI_IDE_SQLITE_PATH
                URL "https://github.com/HuxerUI/Lib-SQLite.git"
                COMMIT "7d422db802b73f0bb5c66ff406ec88456d9ecf85"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_DATATABLE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::DataTable
                PATH_VAR HUXERUI_IDE_DATATABLE_PATH
                URL "https://github.com/HuxerUI/Lib-DataTable.git"
                COMMIT "95a853dc4adc46b7b4befe2e0356e6edf3a0f7c5"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_PLUGINKIT)
        _huxerui_ide_use_ecosystem_library(${target_name} PUBLIC
                TARGET HuxerUI::PluginKit
                PATH_VAR HUXERUI_IDE_PLUGINKIT_PATH
                URL "https://github.com/HuxerUI/Lib-PluginKit.git"
                COMMIT "b1cc638c16303816642daac7d23b5eb187995c42"
        )
    endif ()
endfunction()

# Registers non-HuxerUI third-party dependencies (nlohmann_json, SweetLine).
# Must be called AFTER the HUXERUI_LIBRARY_GRAPH_ONLY early return.
function(huxerui_ide_register_third_party_libraries target_name)
    include(FetchContent)
    if (POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif ()

    # JSON library shared across DAP framing and cross-platform file state store.
    if (NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json 3.12 CONFIG QUIET GLOBAL)
    endif ()
    if (NOT TARGET nlohmann_json::nlohmann_json)
        FetchContent_Declare(nlohmann_json
                URL "https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz"
                URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
        )
        FetchContent_MakeAvailable(nlohmann_json)
    endif ()
    target_link_libraries(${target_name} PRIVATE nlohmann_json::nlohmann_json)

    # SweetLine syntax engine (used by CodeEditor decoration provider).
    if (HUXERUI_IDE_ENABLE_SWEETLINE)
        set(HUXERUI_IDE_SWEETLINE_PATH "" CACHE PATH "Optional local checkout of FinalScave/SweetLine")
        if (NOT TARGET SweetLine::sweetline_static)
            set(SWEETLINE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
            set(SWEETLINE_BUILD_ANDROID_JNI OFF CACHE BOOL "" FORCE)
            set(SWEETLINE_BUILD_WASM_EMBIND OFF CACHE BOOL "" FORCE)
            if (HUXERUI_IDE_SWEETLINE_PATH)
                add_subdirectory("${HUXERUI_IDE_SWEETLINE_PATH}" "${CMAKE_BINARY_DIR}/huxerui-ide-sweetline" EXCLUDE_FROM_ALL)
            else ()
                FetchContent_Declare(sweetline
                        GIT_REPOSITORY "https://github.com/FinalScave/SweetLine.git"
                        GIT_TAG "0d0868064a4571406db9f5d4fd640dd27ce61b6b"
                        EXCLUDE_FROM_ALL
                )
                FetchContent_MakeAvailable(sweetline)
            endif ()
            # SweetLine's bundled Oniguruma target (SweetLine3p::Oniguruma) is directory-scoped
            # IMPORTED, which is invisible to downstream iOS app link-graph walks in HuxerUIApp.cmake.
            # Re-bind sweetline_static onto a GLOBAL IMPORTED target on iOS so libtool merges libonig.a.
            if (IOS AND TARGET sweetline_static AND NOT TARGET huxerui_ide_oniguruma)
                get_target_property(_sl_src_dir sweetline_static SOURCE_DIR)
                if (CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
                    set(_sl_onig_arch "simulator-${CMAKE_OSX_ARCHITECTURES}")
                else ()
                    set(_sl_onig_arch "${CMAKE_OSX_ARCHITECTURES}")
                endif ()
                set(_sl_onig_lib "${_sl_src_dir}/3dparty/oniguruma/lib/ios/${_sl_onig_arch}/release/libonig.a")
                if (EXISTS "${_sl_onig_lib}")
                    add_library(huxerui_ide_oniguruma STATIC IMPORTED GLOBAL)
                    set_target_properties(huxerui_ide_oniguruma PROPERTIES
                            IMPORTED_LOCATION "${_sl_onig_lib}"
                            INTERFACE_INCLUDE_DIRECTORIES "${_sl_src_dir}/3dparty/oniguruma/include"
                            INTERFACE_COMPILE_DEFINITIONS "ONIG_STATIC=ON"
                    )
                    foreach (_sl_prop IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                        get_target_property(_sl_links sweetline_static ${_sl_prop})
                        if (_sl_links AND NOT _sl_links MATCHES "-NOTFOUND$")
                            list(TRANSFORM _sl_links REPLACE "SweetLine3p::Oniguruma" "huxerui_ide_oniguruma")
                            set_target_properties(sweetline_static PROPERTIES ${_sl_prop} "${_sl_links}")
                        endif ()
                    endforeach ()
                endif ()
            endif ()
        endif ()
        target_link_libraries(${target_name} PRIVATE SweetLine::sweetline_static)
    endif ()
endfunction()
