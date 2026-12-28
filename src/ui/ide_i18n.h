#pragma once

/// @file
/// @brief Centralized HuxerUI string resource localization helpers for `Lib-IDE`.
///
/// Uses `UseString()` inside composable UI scopes (reacting automatically to `Locale` overrides
/// from `ProvideEnvironment()` or OS locale changes) and `Resources::GetString()` outside
/// composition, with safe fallback to canonical English literals in bare non-packaged unit tests.

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/app.h>
#include <huxerui/ide/app.h>
#include <huxerui/resource.h>
#include <huxerui_ide_resources.h>

namespace huxerui::ide::ui {

/// Returns an explicit `Locale` override when `appearance.language` is not `"auto"`.
inline std::optional<Locale> ResolveConfiguredLocale(const IdeRuntime* runtime) {
  if (!runtime || !runtime->Settings()) {
    return std::nullopt;
  }
  const std::string lang = runtime->Settings()->GetString("appearance.language", "auto");
  if (lang.empty() || lang == "auto") {
    return std::nullopt;
  }
  try {
    return Locale::FromLanguageTag(lang);
  } catch (...) {
    return std::nullopt;
  }
}

/// Resolves a packaged string resource inside a `[[huxerui::composable]]` function.
inline std::string UseIdeString(StringResource resource, std::string_view fallback_en) {
  try {
    return UseString(resource);
  } catch (...) {
    return std::string(fallback_en);
  }
}

/// Resolves a formatted `StringVariant` inside a `[[huxerui::composable]]` function.
inline std::string UseIdeFormat(StringVariant value, std::string_view fallback_en) {
  try {
    return UseString(std::move(value));
  } catch (...) {
    return std::string(fallback_en);
  }
}

/// Resolves a packaged string resource outside composition (status messages, command handlers).
inline std::string GetIdeString(const IdeRuntime* runtime, StringResource resource, std::string_view fallback_en) {
  try {
    if (const auto resources = UseService<Resources>()) {
      if (const auto loc = ResolveConfiguredLocale(runtime)) {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = *loc;
        return resources->GetString(resource, cfg);
      }
      return resources->GetString(resource);
    }
  } catch (...) {
  }
  return std::string(fallback_en);
}

/// Resolves a formatted `StringVariant` outside composition (status messages, command handlers).
inline std::string GetIdeFormat(const IdeRuntime* runtime, StringVariant value, std::string_view fallback_en) {
  try {
    if (const auto resources = UseService<Resources>()) {
      if (const auto loc = ResolveConfiguredLocale(runtime)) {
        ResourceConfiguration cfg = resources->Configuration();
        cfg.locale = *loc;
        return resources->GetString(value, cfg);
      }
      return resources->GetString(value);
    }
  } catch (...) {
  }
  return std::string(fallback_en);
}

// Composable Built-in Registry Translators (Live Locale Switching)

inline std::string UseIdeMenuTitle(std::string_view menu_id, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (menu_id == "file") return UseIdeString(s::menu_file, fallback);
  if (menu_id == "edit") return UseIdeString(s::menu_edit, fallback);
  if (menu_id == "view") return UseIdeString(s::menu_view, fallback);
  if (menu_id == "build") return UseIdeString(s::menu_build, fallback);
  if (menu_id == "run") return UseIdeString(s::menu_run, fallback);
  return std::string(fallback);
}

inline std::string UseIdePanelTitle(std::string_view panel_id, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (panel_id == "ide.explorer") return UseIdeString(s::panel_explorer, fallback);
  if (panel_id == "ide.search") return UseIdeString(s::panel_search, fallback);
  if (panel_id == "ide.git") return UseIdeString(s::panel_git, fallback);
  if (panel_id == "ide.outline") return UseIdeString(s::panel_outline, fallback);
  if (panel_id == "ide.extensions") return UseIdeString(s::panel_extensions, fallback);
  if (panel_id == "ide.terminal") return UseIdeString(s::panel_terminal, fallback);
  if (panel_id == "ide.problems") return UseIdeString(s::panel_problems, fallback);
  if (panel_id == "ide.build") return UseIdeString(s::panel_build, fallback);
  if (panel_id == "ide.output") return UseIdeString(s::panel_output, fallback);
  if (panel_id == "ide.debug") return UseIdeString(s::panel_debug, fallback);
  return std::string(fallback);
}

inline std::string UseIdeCommandCategory(std::string_view category, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (category == "File") return UseIdeString(s::cat_file, fallback);
  if (category == "Edit") return UseIdeString(s::cat_edit, fallback);
  if (category == "View") return UseIdeString(s::cat_view, fallback);
  if (category == "Navigation") return UseIdeString(s::cat_navigation, fallback);
  if (category == "Search") return UseIdeString(s::cat_search, fallback);
  if (category == "Git") return UseIdeString(s::cat_git, fallback);
  if (category == "Build") return UseIdeString(s::cat_build, fallback);
  if (category == "Run") return UseIdeString(s::cat_run, fallback);
  if (category == "Test") return UseIdeString(s::cat_test, fallback);
  if (category == "Package") return UseIdeString(s::cat_package, fallback);
  if (category == "Clean") return UseIdeString(s::cat_clean, fallback);
  if (category == "Task") return UseIdeString(s::cat_task, fallback);
  if (category == "Language") return UseIdeString(s::cat_language, fallback);
  if (category == "Debug") return UseIdeString(s::cat_debug, fallback);
  if (category == "Terminal") return UseIdeString(s::cat_terminal, fallback);
  if (category == "Appearance") return UseIdeString(s::cat_appearance, fallback);
  return std::string(fallback);
}

inline std::string UseIdeCommandTitle(std::string_view cmd_id, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (cmd_id == "ide.file.newDraft") return UseIdeString(s::cmd_new_draft, fallback);
  if (cmd_id == "ide.file.save") return UseIdeString(s::cmd_save, fallback);
  if (cmd_id == "ide.file.saveAll") return UseIdeString(s::cmd_save_all, fallback);
  if (cmd_id == "ide.file.close") return UseIdeString(s::cmd_close_active_tab, fallback);
  if (cmd_id == "ide.file.closeOthers") return UseIdeString(s::cmd_close_others, fallback);
  if (cmd_id == "ide.file.closeSaved") return UseIdeString(s::cmd_close_saved, fallback);
  if (cmd_id == "ide.file.closeAll") return UseIdeString(s::cmd_close_all, fallback);
  if (cmd_id == "ide.file.reopenClosed") return UseIdeString(s::cmd_reopen_closed, fallback);
  if (cmd_id == "ide.editor.splitRight") return UseIdeString(s::cmd_split_right, fallback);
  if (cmd_id == "ide.editor.splitDown") return UseIdeString(s::cmd_split_down, fallback);
  if (cmd_id == "ide.editor.focusGroup1") return UseIdeString(s::cmd_focus_group_1, fallback);
  if (cmd_id == "ide.editor.focusGroup2") return UseIdeString(s::cmd_focus_group_2, fallback);
  if (cmd_id == "ide.editor.focusGroup3") return UseIdeString(s::cmd_focus_group_3, fallback);
  if (cmd_id == "ide.editor.focusNextGroup") return UseIdeString(s::cmd_focus_next_group, fallback);
  if (cmd_id == "ide.editor.focusPreviousGroup") return UseIdeString(s::cmd_focus_prev_group, fallback);
  if (cmd_id == "ide.editor.nextTab") return UseIdeString(s::cmd_next_tab, fallback);
  if (cmd_id == "ide.editor.previousTab") return UseIdeString(s::cmd_prev_tab, fallback);
  if (cmd_id == "ide.editor.moveTabNextGroup") return UseIdeString(s::cmd_move_tab_next_group, fallback);
  if (cmd_id == "ide.editor.closeGroup") return UseIdeString(s::cmd_close_group, fallback);
  if (cmd_id == "ide.editor.joinAllGroups") return UseIdeString(s::cmd_join_all_groups, fallback);
  if (cmd_id == "ide.quickOpen") return UseIdeString(s::cmd_quick_open_file, fallback);
  if (cmd_id == "ide.commandPalette") return UseIdeString(s::cmd_show_command_palette, fallback);
  if (cmd_id == "ide.view.settings") return UseIdeString(s::cmd_open_settings, fallback);
  if (cmd_id == "ide.view.keymaps") return UseIdeString(s::cmd_keymaps, fallback);
  if (cmd_id == "ide.view.zoomIn") return UseIdeString(s::cmd_zoom_in_font, fallback);
  if (cmd_id == "ide.view.zoomOut") return UseIdeString(s::cmd_zoom_out_font, fallback);
  if (cmd_id == "ide.view.zoomReset") return UseIdeString(s::cmd_zoom_reset_font, fallback);
  if (cmd_id == "ide.view.toggleWordWrap") return UseIdeString(s::cmd_toggle_word_wrap, fallback);
  if (cmd_id == "ide.view.toggleWhitespace") return UseIdeString(s::cmd_toggle_whitespace, fallback);
  if (cmd_id == "ide.view.toggleLineNumbers") return UseIdeString(s::cmd_toggle_line_numbers, fallback);
  if (cmd_id == "ide.view.toggleLeftZone") return UseIdeString(s::cmd_toggle_left_zone, fallback);
  if (cmd_id == "ide.view.toggleRightZone") return UseIdeString(s::cmd_toggle_right_zone, fallback);
  if (cmd_id == "ide.view.toggleBottomZone") return UseIdeString(s::cmd_toggle_bottom_zone, fallback);
  if (cmd_id == "ide.view.toggleTheme") return UseIdeString(s::cmd_toggle_theme, fallback);
  if (cmd_id == "ide.edit.find") return UseIdeString(s::cmd_find_in_file, fallback);
  if (cmd_id == "ide.edit.replace") return UseIdeString(s::cmd_replace_in_file, fallback);
  if (cmd_id == "ide.edit.gotoLine") return UseIdeString(s::cmd_goto_line, fallback);
  if (cmd_id == "ide.nav.back") return UseIdeString(s::cmd_nav_back, fallback);
  if (cmd_id == "ide.nav.forward") return UseIdeString(s::cmd_nav_forward, fallback);
  if (cmd_id == "ide.nav.gotoSymbol") return UseIdeString(s::cmd_goto_symbol, fallback);
  if (cmd_id == "ide.nav.workspaceSymbols") return UseIdeString(s::cmd_workspace_symbols, fallback);
  if (cmd_id == "ide.file.openRecent") return UseIdeString(s::cmd_open_recent, fallback);
  if (cmd_id == "ide.git.nextChange") return UseIdeString(s::cmd_git_next_change, fallback);
  if (cmd_id == "ide.git.prevChange") return UseIdeString(s::cmd_git_prev_change, fallback);
  if (cmd_id == "ide.git.revertHunk") return UseIdeString(s::cmd_git_revert_hunk, fallback);
  if (cmd_id == "ide.git.toggleInlineDiff") return UseIdeString(s::cmd_git_toggle_inline_diff, fallback);
  if (cmd_id == "ide.explorer.focus") return UseIdeString(s::cmd_focus_explorer, fallback);
  if (cmd_id == "ide.search.findInFiles") return UseIdeString(s::cmd_find_in_files, fallback);
  if (cmd_id == "ide.git.focus") return UseIdeString(s::cmd_focus_git, fallback);
  if (cmd_id == "ide.panel.extensions") return UseIdeString(s::cmd_toggle_extensions, fallback);
  if (cmd_id == "ide.terminal.toggle") return UseIdeString(s::cmd_toggle_terminal, fallback);
  if (cmd_id == "ide.panel.problems") return UseIdeString(s::cmd_toggle_problems, fallback);
  if (cmd_id == "ide.panel.outline") return UseIdeString(s::cmd_toggle_outline, fallback);
  if (cmd_id == "ide.panel.debug") return UseIdeString(s::cmd_toggle_debug, fallback);
  if (cmd_id == "ide.build.toggle") return UseIdeString(s::cmd_toggle_build, fallback);
  if (cmd_id == "ide.output.toggle") return UseIdeString(s::cmd_toggle_output, fallback);
  if (cmd_id == "ide.project.build") return UseIdeString(s::cmd_build_active, fallback);
  if (cmd_id == "ide.project.clean") return UseIdeString(s::cmd_clean_project, fallback);
  if (cmd_id == "ide.project.sync") return UseIdeString(s::cmd_sync_projects, fallback);
  if (cmd_id == "ide.project.run") return UseIdeString(s::cmd_run_active, fallback);
  if (cmd_id == "ide.project.stop") return UseIdeString(s::cmd_stop_task, fallback);
  if (cmd_id == "ide.project.refreshDevices") return UseIdeString(s::cmd_refresh_devices, fallback);
  if (cmd_id == "ide.language.complete") return UseIdeString(s::cmd_lang_complete, fallback);
  if (cmd_id == "ide.language.hover") return UseIdeString(s::cmd_lang_hover, fallback);
  if (cmd_id == "ide.language.gotoDefinition") return UseIdeString(s::cmd_lang_definition, fallback);
  if (cmd_id == "ide.language.findReferences") return UseIdeString(s::cmd_lang_references, fallback);
  if (cmd_id == "ide.language.rename") return UseIdeString(s::cmd_lang_rename, fallback);
  if (cmd_id == "ide.language.codeActions") return UseIdeString(s::cmd_lang_code_actions, fallback);
  if (cmd_id == "ide.language.signatureHelp") return UseIdeString(s::cmd_lang_signature, fallback);
  if (cmd_id == "ide.language.formatDocument") return UseIdeString(s::cmd_lang_format, fallback);
  if (cmd_id == "ide.language.restart") return UseIdeString(s::cmd_lang_restart, fallback);
  if (cmd_id == "ide.debug.start") return UseIdeString(s::cmd_debug_start, fallback);
  if (cmd_id == "ide.debug.stop") return UseIdeString(s::cmd_debug_stop, fallback);
  if (cmd_id == "ide.debug.restart") return UseIdeString(s::cmd_debug_restart, fallback);
  if (cmd_id == "ide.debug.pause") return UseIdeString(s::cmd_debug_pause, fallback);
  if (cmd_id == "ide.debug.stepOver") return UseIdeString(s::cmd_debug_step_over, fallback);
  if (cmd_id == "ide.debug.stepInto") return UseIdeString(s::cmd_debug_step_into, fallback);
  if (cmd_id == "ide.debug.stepOut") return UseIdeString(s::cmd_debug_step_out, fallback);
  if (cmd_id == "ide.debug.toggleBreakpoint") return UseIdeString(s::cmd_debug_toggle_bp, fallback);
  if (cmd_id == "ide.debug.clearBreakpoints") return UseIdeString(s::cmd_debug_clear_bp, fallback);
  return std::string(fallback);
}

inline std::string UseIdeMenuItemLabel(std::string_view item_id, std::string_view command_id,
    std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (item_id == "ide.edit.undo") return UseIdeString(s::cmd_undo, fallback);
  if (item_id == "ide.edit.redo") return UseIdeString(s::cmd_redo, fallback);
  if (item_id == "ide.menu.build.task.more") return UseIdeString(s::cmd_more_project_tasks, fallback);
  if (command_id == "ide.file.close") return UseIdeString(s::cmd_close_tab, fallback);
  if (command_id == "ide.quickOpen") return UseIdeString(s::cmd_quick_open, fallback);
  if (command_id == "ide.view.settings") return UseIdeString(s::cmd_settings_ellipsis, fallback);
  if (command_id == "ide.view.keymaps") return UseIdeString(s::cmd_keymaps_ellipsis, fallback);
  if (command_id == "ide.edit.find") return UseIdeString(s::cmd_find_in_file_ellipsis, fallback);
  if (command_id == "ide.edit.replace") return UseIdeString(s::cmd_replace_in_file_ellipsis, fallback);
  if (command_id == "ide.edit.gotoLine") return UseIdeString(s::cmd_goto_line_ellipsis, fallback);
  if (command_id == "ide.commandPalette") return UseIdeString(s::cmd_command_palette, fallback);
  if (command_id == "ide.view.zoomIn") return UseIdeString(s::cmd_zoom_in, fallback);
  if (command_id == "ide.view.zoomOut") return UseIdeString(s::cmd_zoom_out, fallback);
  if (command_id == "ide.view.zoomReset") return UseIdeString(s::cmd_zoom_reset, fallback);
  if (command_id == "ide.explorer.focus") return UseIdeString(s::panel_explorer, fallback);
  if (command_id == "ide.search.findInFiles" && fallback == "Search") return UseIdeString(s::panel_search, fallback);
  if (command_id == "ide.git.focus") return UseIdeString(s::panel_git, fallback);
  if (command_id == "ide.panel.extensions") return UseIdeString(s::panel_extensions, fallback);
  if (command_id == "ide.terminal.toggle") return UseIdeString(s::panel_terminal, fallback);
  if (command_id == "ide.panel.debug") return UseIdeString(s::panel_debug, fallback);
  if (command_id == "ide.build.toggle") return UseIdeString(s::cmd_build_and_run, fallback);
  if (command_id == "ide.output.toggle") return UseIdeString(s::panel_output, fallback);
  if (!command_id.empty()) {
    return UseIdeCommandTitle(command_id, fallback);
  }
  return std::string(fallback);
}

inline std::string UseIdeSettingCategory(std::string_view cat) {
  namespace s = ::huxerui_ide::strings;
  if (cat == "Appearance") return UseIdeString(s::setting_cat_appearance, cat);
  if (cat == "Keymap") return UseIdeString(s::setting_cat_keymap, cat);
  if (cat == "Editor") return UseIdeString(s::setting_cat_editor, cat);
  if (cat == "Diff Viewer") return UseIdeString(s::setting_cat_diff_viewer, cat);
  if (cat == "Source Control") return UseIdeString(s::setting_cat_source_control, cat);
  if (cat == "Terminal") return UseIdeString(s::setting_cat_terminal, cat);
  if (cat == "Workbench") return UseIdeString(s::setting_cat_workbench, cat);
  if (cat == "Language") return UseIdeString(s::setting_cat_language, cat);
  if (cat == "Debug") return UseIdeString(s::setting_cat_debug, cat);
  if (cat == "Extensions") return UseIdeString(s::setting_cat_extensions, cat);
  return std::string(cat);
}

inline std::string UseIdeSettingSubcategory(std::string_view sub) {
  namespace s = ::huxerui_ide::strings;
  if (sub == "General") return UseIdeString(s::setting_sub_general, sub);
  if (sub == "Appearance") return UseIdeString(s::setting_cat_appearance, sub);
  if (sub == "Theme") return UseIdeString(s::setting_sub_theme, sub);
  if (sub == "Typography") return UseIdeString(s::setting_sub_typography, sub);
  if (sub == "Indentation") return UseIdeString(s::setting_sub_indentation, sub);
  if (sub == "Display") return UseIdeString(s::setting_sub_display, sub);
  if (sub == "Layout") return UseIdeString(s::setting_sub_layout, sub);
  if (sub == "Comparison") return UseIdeString(s::setting_sub_comparison, sub);
  if (sub == "View") return UseIdeString(s::setting_sub_view, sub);
  if (sub == "Commit") return UseIdeString(s::setting_sub_commit, sub);
  if (sub == "Interface") return UseIdeString(s::setting_sub_interface, sub);
  if (sub == "Editor Intelligence") return UseIdeString(s::setting_sub_editor_intelligence, sub);
  return std::string(sub);
}

inline std::string UseIdeSettingTitle(std::string_view id, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (id == "appearance.language") return UseIdeString(s::setting_appearance_language_title, fallback);
  if (id == "appearance.theme") return UseIdeString(s::setting_appearance_theme_title, fallback);
  if (id == "keymap.preset") return UseIdeString(s::setting_keymap_preset_title, fallback);
  if (id == "editor.syntaxTheme") return UseIdeString(s::setting_appearance_syntax_palette_title, fallback);
  if (id == "editor.fontSize") return UseIdeString(s::setting_editor_font_size_title, fallback);
  if (id == "editor.lineHeight") return UseIdeString(s::setting_editor_line_height_title, fallback);
  if (id == "editor.tabSize") return UseIdeString(s::setting_editor_tab_size_title, fallback);
  if (id == "editor.insertSpaces") return UseIdeString(s::setting_editor_insert_spaces_title, fallback);
  if (id == "editor.wordWrap") return UseIdeString(s::setting_editor_word_wrap_title, fallback);
  if (id == "editor.lineNumbers") return UseIdeString(s::setting_editor_line_numbers_title, fallback);
  if (id == "editor.renderWhitespace") return UseIdeString(s::setting_editor_render_whitespace_title, fallback);
  if (id == "editor.stickyGutter") return UseIdeString(s::setting_editor_sticky_gutter_title, fallback);
  if (id == "editor.rainbowBrackets") return UseIdeString(s::setting_editor_rainbow_brackets_title, fallback);
  if (id == "editor.gitGutter") return UseIdeString(s::setting_editor_git_gutter_title, fallback);
  if (id == "diff.defaultViewMode") return UseIdeString(s::setting_diff_default_view_mode_title, fallback);
  if (id == "diff.alignmentMode") return UseIdeString(s::setting_diff_alignment_mode_title, fallback);
  if (id == "diff.collapseUnchanged") return UseIdeString(s::setting_diff_collapse_unchanged_title, fallback);
  if (id == "diff.whitespace") return UseIdeString(s::setting_diff_whitespace_title, fallback);
  if (id == "diff.inlineWordDiff") return UseIdeString(s::setting_diff_inline_word_diff_title, fallback);
  if (id == "diff.syncScroll") return UseIdeString(s::setting_diff_sync_scroll_title, fallback);
  if (id == "git.defaultTreeView") return UseIdeString(s::setting_git_default_tree_view_title, fallback);
  if (id == "git.autoStageOnCommit") return UseIdeString(s::setting_git_auto_stage_title, fallback);
  if (id == "workbench.showBreadcrumbs") return UseIdeString(s::setting_workbench_breadcrumbs_title, fallback);
  if (id == "workbench.autoRestoreSession") return UseIdeString(s::setting_workbench_restore_session_title, fallback);
  if (id == "language.semanticHighlighting.enabled") return UseIdeString(s::setting_language_semantic_hl_title, fallback);
  if (id == "language.inlayHints.enabled") return UseIdeString(s::setting_language_inlay_hints_title, fallback);
  if (id == "debug.buildBeforeLaunch") return UseIdeString(s::setting_debug_build_before_launch_title, fallback);
  if (id == "debug.openPanelOnStart") return UseIdeString(s::setting_debug_open_panel_title, fallback);
  if (id == "debug.hoverEvaluate") return UseIdeString(s::setting_debug_hover_evaluate_title, fallback);
  return std::string(fallback);
}

inline std::string UseIdeSettingDescription(std::string_view id, std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (id == "appearance.language") return UseIdeString(s::setting_appearance_language_desc, fallback);
  if (id == "appearance.theme") return UseIdeString(s::setting_appearance_theme_desc, fallback);
  if (id == "keymap.preset") return UseIdeString(s::setting_keymap_preset_desc, fallback);
  if (id == "editor.syntaxTheme") return UseIdeString(s::setting_appearance_syntax_palette_desc, fallback);
  if (id == "editor.fontSize") return UseIdeString(s::setting_editor_font_size_desc, fallback);
  if (id == "editor.lineHeight") return UseIdeString(s::setting_editor_line_height_desc, fallback);
  if (id == "editor.tabSize") return UseIdeString(s::setting_editor_tab_size_desc, fallback);
  if (id == "editor.insertSpaces") return UseIdeString(s::setting_editor_insert_spaces_desc, fallback);
  if (id == "editor.wordWrap") return UseIdeString(s::setting_editor_word_wrap_desc, fallback);
  if (id == "editor.lineNumbers") return UseIdeString(s::setting_editor_line_numbers_desc, fallback);
  if (id == "editor.renderWhitespace") return UseIdeString(s::setting_editor_render_whitespace_desc, fallback);
  if (id == "editor.stickyGutter") return UseIdeString(s::setting_editor_sticky_gutter_desc, fallback);
  if (id == "editor.rainbowBrackets") return UseIdeString(s::setting_editor_rainbow_brackets_desc, fallback);
  if (id == "editor.gitGutter") return UseIdeString(s::setting_editor_git_gutter_desc, fallback);
  if (id == "diff.defaultViewMode") return UseIdeString(s::setting_diff_default_view_mode_desc, fallback);
  if (id == "diff.alignmentMode") return UseIdeString(s::setting_diff_alignment_mode_desc, fallback);
  if (id == "diff.collapseUnchanged") return UseIdeString(s::setting_diff_collapse_unchanged_desc, fallback);
  if (id == "diff.whitespace") return UseIdeString(s::setting_diff_whitespace_desc, fallback);
  if (id == "diff.inlineWordDiff") return UseIdeString(s::setting_diff_inline_word_diff_desc, fallback);
  if (id == "diff.syncScroll") return UseIdeString(s::setting_diff_sync_scroll_desc, fallback);
  if (id == "git.defaultTreeView") return UseIdeString(s::setting_git_default_tree_view_desc, fallback);
  if (id == "git.autoStageOnCommit") return UseIdeString(s::setting_git_auto_stage_desc, fallback);
  if (id == "workbench.showBreadcrumbs") return UseIdeString(s::setting_workbench_breadcrumbs_desc, fallback);
  if (id == "workbench.autoRestoreSession") return UseIdeString(s::setting_workbench_restore_session_desc, fallback);
  if (id == "language.semanticHighlighting.enabled") return UseIdeString(s::setting_language_semantic_hl_desc, fallback);
  if (id == "language.inlayHints.enabled") return UseIdeString(s::setting_language_inlay_hints_desc, fallback);
  if (id == "debug.buildBeforeLaunch") return UseIdeString(s::setting_debug_build_before_launch_desc, fallback);
  if (id == "debug.openPanelOnStart") return UseIdeString(s::setting_debug_open_panel_desc, fallback);
  if (id == "debug.hoverEvaluate") return UseIdeString(s::setting_debug_hover_evaluate_desc, fallback);
  return std::string(fallback);
}

inline std::string UseIdeSettingEnumLabel(std::string_view setting_id, std::string_view value,
    std::string_view fallback) {
  namespace s = ::huxerui_ide::strings;
  if (setting_id == "appearance.language") {
    if (value == "auto") return UseIdeString(s::setting_appearance_language_auto, fallback);
    if (value == "en") return UseIdeString(s::setting_appearance_language_en, fallback);
    if (value == "zh-Hans") return UseIdeString(s::setting_appearance_language_zh, fallback);
  } else if (setting_id == "editor.syntaxTheme" && value == "auto") {
    return UseIdeString(s::setting_appearance_syntax_palette_auto, fallback);
  } else if (setting_id == "diff.defaultViewMode") {
    if (value == "side-by-side") return UseIdeString(s::setting_diff_default_view_mode_sbs, fallback);
    if (value == "unified") return UseIdeString(s::setting_diff_default_view_mode_unified, fallback);
  } else if (setting_id == "diff.alignmentMode") {
    if (value == "aligned") return UseIdeString(s::setting_diff_alignment_mode_aligned, fallback);
    if (value == "bezier") return UseIdeString(s::setting_diff_alignment_mode_bezier, fallback);
  } else if (setting_id == "diff.whitespace") {
    if (value == "exact") return UseIdeString(s::setting_diff_whitespace_exact, fallback);
    if (value == "trim") return UseIdeString(s::setting_diff_whitespace_trim, fallback);
    if (value == "ignore-all") return UseIdeString(s::setting_diff_whitespace_ignore_all, fallback);
  }
  return std::string(fallback);
}

} // namespace huxerui::ide::ui
