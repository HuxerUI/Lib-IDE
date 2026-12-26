# Upstream HuxerUI ecosystem and third-party dependency wiring for Lib-IDE.
#
# All HuxerUI/Lib-* targets reuse an already-declared target when present,
# otherwise acquire a pinned 40-character upstream commit via huxerui_use_library().

include_guard(GLOBAL)

# Helper: acquire a HuxerUI ecosystem library via existing TARGET or upstream URL+COMMIT.
function(_huxerui_ide_use_ecosystem_library consumer_target)
    cmake_parse_arguments(DEP
            "PUBLIC"
            "TARGET;URL;COMMIT"
            ""
            ${ARGN}
    )
    set(_scope_arg)
    if (DEP_PUBLIC)
        set(_scope_arg PUBLIC)
    endif ()
    if (TARGET ${DEP_TARGET})
        huxerui_use_library(${consumer_target} ${_scope_arg}
                TARGET ${DEP_TARGET}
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
    if (HUXERUI_IDE_ENABLE_ICONS)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Icons
                URL "https://github.com/HuxerUI/Lib-Icons.git"
                COMMIT "a2fab7fc0cb7c9ada19758a66c3697f508a2e6af"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_CODEEDITOR)
        # Lib-IDE implements its own headless multi-provider LspLanguageAdapter
        # in M2+, so disable CodeEditor's editor-bound LSP helper by default.
        set(HUXERUI_CODEEDITOR_BUILD_LSP OFF CACHE BOOL "" FORCE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::CodeEditor
                URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
                COMMIT "8b8ec83858bc325e42ccff3bfa4a98dd5a66f21c"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_MARKDOWN)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Markdown
                URL "https://github.com/HuxerUI/Lib-Markdown.git"
                COMMIT "77011ea2911ccae0ac0c22f3baba35fd5bd08fa6"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_TERMINAL)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Terminal
                URL "https://github.com/HuxerUI/Lib-Terminal.git"
                COMMIT "62d7b944f7f912f775e0737e901b65f50a33131a"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_GIT)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::Git
                URL "https://github.com/HuxerUI/Lib-Git.git"
                COMMIT "c9552c768817bfd75714fa740230d87c1798a31f"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_SQLITE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::SQLite
                URL "https://github.com/HuxerUI/Lib-SQLite.git"
                COMMIT "71110ba92181cc20f25e273ed8ef0487c28f706a"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_DATATABLE)
        _huxerui_ide_use_ecosystem_library(${target_name}
                TARGET HuxerUI::DataTable
                URL "https://github.com/HuxerUI/Lib-DataTable.git"
                COMMIT "3b3ce8959e82283dc07f4293a68592fc15180f95"
        )
    endif ()

    if (HUXERUI_IDE_ENABLE_PLUGINKIT)
        _huxerui_ide_use_ecosystem_library(${target_name} PUBLIC
                TARGET HuxerUI::PluginKit
                URL "https://github.com/HuxerUI/Lib-PluginKit.git"
                COMMIT "d1d760f806f0d4d8c35a5fe2ed80a6d404bb0729"
        )
        _huxerui_ide_use_ecosystem_library(${target_name} PUBLIC
                TARGET HuxerUI::RemoteRender
                URL "https://github.com/HuxerUI/Lib-RemoteRender.git"
                COMMIT "869a8089d132e19397bc0ea853c4b39603009636"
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
