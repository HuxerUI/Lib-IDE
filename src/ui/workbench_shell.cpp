#include <huxerui/ide/workbench.h>
#include <huxerui/ide/app.h>
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"
#include "ui/internal_ui.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace huxerui::ide {
namespace {

std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (const char ch : input) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

std::string WithShortcutSuffix(std::string_view label, std::string_view shortcut) {
  if (shortcut.empty()) {
    return std::string(label);
  }
  return std::string(label) + " (" + std::string(shortcut) + ")";
}

struct BreadcrumbSegment {
  std::string label;
  /// Workspace-relative directory prefix (for interactive sibling jump), or empty for root/non-workspace.
  std::string rel_dir_prefix;
  bool is_file = false;
};

std::vector<BreadcrumbSegment> BuildBreadcrumbSegments(const std::shared_ptr<IdeRuntime>& runtime,
    const std::shared_ptr<DocumentModel>& doc) {
  std::vector<BreadcrumbSegment> out;
  if (!doc) {
    return out;
  }
  const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
  if (!ws.active_folder_uri.empty() && doc->uri.starts_with(ws.active_folder_uri)) {
    std::string_view rel(doc->uri.data() + ws.active_folder_uri.size(), doc->uri.size() - ws.active_folder_uri.size());
    while (!rel.empty() && rel.front() == '/') {
      rel.remove_prefix(1);
    }
    if (!ws.folders.empty()) {
      out.push_back(BreadcrumbSegment{.label = ws.folders.front().name, .rel_dir_prefix = "", .is_file = false});
    }
    std::size_t pos = 0;
    std::string accum;
    while (pos < rel.size()) {
      const std::size_t slash = rel.find('/', pos);
      const bool last = (slash == std::string_view::npos);
      const std::string_view seg = last ? rel.substr(pos) : rel.substr(pos, slash - pos);
      if (!seg.empty()) {
        if (!accum.empty()) {
          accum.push_back('/');
        }
        accum.append(seg);
        out.push_back(BreadcrumbSegment{
            .label = std::string(seg),
            .rel_dir_prefix = last ? std::string{} : accum,
            .is_file = last,
        });
      }
      if (last) break;
      pos = slash + 1;
    }
  } else if (const auto local = UriToLocalPath(doc->uri)) {
    std::size_t pos = 0;
    while (pos < local->size()) {
      const std::size_t slash = local->find('/', pos);
      const bool last = (slash == std::string::npos);
      const std::string_view seg = last ? std::string_view(*local).substr(pos)
                                        : std::string_view(*local).substr(pos, slash - pos);
      if (!seg.empty()) {
        out.push_back(BreadcrumbSegment{.label = std::string(seg), .rel_dir_prefix = {}, .is_file = last});
      }
      if (last) break;
      pos = slash + 1;
    }
  } else {
    out.push_back(BreadcrumbSegment{.label = doc->display_name, .rel_dir_prefix = {}, .is_file = true});
  }

  if (out.size() > 5) {
    std::vector<BreadcrumbSegment> compact;
    compact.push_back(BreadcrumbSegment{.label = "…", .rel_dir_prefix = {}, .is_file = false});
    for (std::size_t i = out.size() - 4; i < out.size(); ++i) {
      compact.push_back(std::move(out[i]));
    }
    return compact;
  }
  return out;
}

[[huxerui::composable]]
View ShortcutKeycap(std::string text) {
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  return Text(std::move(text))
      .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
      .LineLimit(1)
      .With(
          Padding(EdgeInsets::Symmetric(6.0F, 1.5F)),
          Background{is_m3 ? theme.colors.surface_container_highest : pal.hover_bg},
          Border(is_m3 ? Color::Transparent() : pal.strong_border, is_m3 ? 0.0F : 1.0F),
          CornerRadius(is_m3 ? 6.0F : (is_flat ? 3.0F : 4.0F))
      );
}

[[huxerui::composable]]
View StatusActionItem(std::string label, std::optional<VectorAsset> icon, Color foreground, std::string tooltip,
    std::function<void()> on_click, bool monospace = false, std::optional<ViewHandle> anchor = std::nullopt,
    std::optional<View> leading_override = std::nullopt) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const Color text_color = static_cast<bool>(hovered) ? theme.colors.on_surface : foreground;
  const bool interactive = static_cast<bool>(on_click);

  View leading = leading_override
                     ? std::move(*leading_override)
                     : (icon ? View(Image(*icon).Tint(text_color).With(Frame{.width = 12.0F, .height = 12.0F}))
                             : View{});

  View content = Row {
    std::move(leading),
    Text(std::move(label))
        .Style(TextStyle{.font = monospace ? Font::Monospace(11.0F) : Font::System(11.0F), .foreground = text_color})
        .LineLimit(1),
  }.With(
      Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{interactive && static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(interactive ? PointerCursorKind::Hand : PointerCursorKind::Default)
  );
  if (anchor) {
    content = std::move(content).With(*anchor);
  }
  if (!tooltip.empty()) {
    content = std::move(content).With(Tooltip(std::move(tooltip)));
  }

  if (!interactive) {
    return content;
  }
  return std::move(content)
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

// Interactive 24dp Status Bar (Workspace, Branch Switcher, Cursor, Indent, Wrap, EOL)

[[huxerui::composable]]
View StatusWorkspaceBadge(std::shared_ptr<IdeRuntime> runtime, State<WorkspaceSnapshot> ws_state) {
  const WorkspaceSnapshot ws = ws_state;
  const ThemeSpec& theme = UseTheme();
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  auto tasks = UseTaskScope();
  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (...) {
  }

  namespace s = ::huxerui_ide::strings;
  std::string label = ui::UseIdeString(s::common_single_file, "Single File");
  if (ws.mode != WorkspaceMode::SingleFile) {
    label = ws.folders.empty() ? ui::UseIdeString(s::common_workspace, "Workspace") : ws.folders.front().name;
  }
  const bool has_folder = !ws.active_folder_uri.empty();
  const std::string tip_ws_opts = ui::UseIdeString(s::status_workspace_options, "Workspace Options");
  const std::string lbl_focus_exp = ui::UseIdeString(s::cmd_focus_explorer, "Focus Explorer");
  const std::string lbl_open_folder = ui::UseIdeString(s::common_open_folder_ellipsis, "Open Folder...");
  const std::string lbl_open_file = ui::UseIdeString(s::common_open_file_ellipsis, "Open File...");
  const std::string lbl_close_ws = ui::UseIdeString(s::status_close_workspace, "Close Workspace Folder");

  return StatusActionItem(
      std::move(label),
      ui::ResolveIdeIcon("folder", 12.0F),
      theme.colors.on_surface,
      tip_ws_opts,
      [runtime, menu, anchor, tasks, picker, has_folder, lbl_focus_exp, lbl_open_folder, lbl_open_file, lbl_close_ws] {
        std::vector<MenuEntry> entries;
        entries.push_back(ui::MakeIdeMenuItem("explorer", lbl_focus_exp,
                                              [runtime] { runtime->Workbench()->ShowPanel("ide.explorer", false); }));
        if (picker) {
          entries.push_back(ui::MakeIdeMenuItem("folder_plus", lbl_open_folder, [runtime, tasks, picker] {
            tasks.Launch([runtime, picker]() -> Task<void> {
              auto picked = co_await picker->OpenDirectoryAsync(false);
              if (picked.has_value()) {
                auto ref_holder = std::make_shared<FileReference>(std::move(*picked));
                detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, ref_holder] {
                  if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
                    scope->Launch([runtime, ref_holder]() -> Task<void> {
                      co_await runtime->OpenFileReferencesAsync({*ref_holder});
                    });
                  }
                });
              }
            });
          }));
          entries.push_back(ui::MakeIdeMenuItem("folder_open", lbl_open_file, [runtime, tasks, picker] {
            tasks.Launch([runtime, picker]() -> Task<void> {
              auto picked = co_await picker->OpenFilesAsync();
              if (!picked.empty()) {
                co_await runtime->OpenFileReferencesAsync(std::move(picked));
              }
            });
          }));
        }
        if (has_folder) {
          entries.push_back(MenuSection{});
          entries.push_back(ui::MakeIdeMenuItem("close", lbl_close_ws, [runtime] {
            detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime] {
              runtime->Workspace()->ResetToSingleFileMode();
              detail::ProjectInternal::ResetForWorkspaceChange(*runtime->Projects());
              detail::LanguageInternal::ResetForWorkspaceChange(*runtime->Languages());
              runtime->Paths()->Clear();
              runtime->Commands()->SetContext("hasWorkspace", false);
              runtime->Git()->CloseRepository();
              detail::RuntimeInternal::BumpEditorConfigRevision(*runtime);
              if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
                scope->Launch([runtime]() -> Task<void> {
                  co_await detail::SettingsInternal::BindWorkspaceFolderAsync(
                      *runtime->Settings(), runtime->Vfs(), nullptr, {});
                });
              }
            });
          }));
        }
        menu.Show(anchor, std::move(entries),
                  MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::Start}});
      },
      false,
      anchor
  );
}

[[huxerui::composable]]
View StatusGitBranchBadge(std::shared_ptr<IdeRuntime> runtime, State<std::string> branch_state,
    State<bool> busy_state, State<detail::GitTransferStatus> transfer_state) {
  const std::string branch = branch_state;
  const bool busy = busy_state;
  const detail::GitTransferStatus transfer = transfer_state;
  if (branch.empty() && !busy) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto popup = UsePopup();
  const auto anchor = UseViewHandle();
  auto tasks = UseTaskScope();

  std::optional<View> spinner;
  if (busy && !transfer.active) {
    ThemeDefinition spinner_theme;
    spinner_theme.Set(ProgressCircleStyle{
        .size = 11.0F,
        .stroke_width = 1.6F,
        .track_color = Color::Transparent(),
        .indeterminate_track_color = Color::Transparent(),
        .indicator_color = theme.colors.primary,
        .animation_duration = 0.85,
    });
    spinner = View(Theme(std::move(spinner_theme), ProgressCircle()));
  }

  namespace s = ::huxerui_ide::strings;
  if (branch.empty()) {
    return StatusActionItem(
               ui::UseIdeString(s::status_scanning_git, "Scanning Git..."),
               std::nullopt,
               theme.colors.on_surface_variant,
               ui::UseIdeString(s::status_scanning_git_tooltip, "Scanning Git status..."),
               {},
               false,
               std::nullopt,
               std::move(spinner)
           )
        .Key("status-git-scanning");
  }

  const std::string open_sc_label = ui::UseIdeString(s::status_open_source_control, "Open Source Control");
  return StatusActionItem(
      branch,
      ui::ResolveIdeIcon("git_branch", 12.0F),
      theme.colors.on_surface_variant,
      busy ? ui::UseIdeString(s::status_scanning_git_tooltip, "Scanning Git status...")
           : ui::UseIdeString(s::status_switch_git_branch, "Switch Git Branch"),
      [runtime, popup, anchor, tasks, open_sc_label] {
        tasks.Launch([runtime, popup, anchor, open_sc_label]() -> Task<void> {
          auto res = co_await runtime->Git()->ListBranchesAsync();
          std::vector<GitBranchInfo> branches;
          if (res.Succeeded()) {
            branches = std::move(res.Value());
          }
          ui::ShowGitBranchPickerPopup(
              popup,
              anchor,
              runtime,
              std::move(branches),
              AnchorPlacement{AnchorSide::Above, AnchorAlignment::Start},
              ui::PickerFooterAction{
                  .icon_id = "git",
                  .label = open_sc_label,
                  .on_click = [runtime] { runtime->Workbench()->ShowPanel("ide.git", false); },
              }
          );
        });
      },
      false,
      anchor,
      std::move(spinner)
  );
}

[[huxerui::composable]]
View StatusGitSyncBadge(std::shared_ptr<IdeRuntime> runtime, State<GitRepositorySummary> git_state,
    State<detail::GitTransferStatus> transfer_state) {
  const GitRepositorySummary summary = git_state;
  const detail::GitTransferStatus transfer = transfer_state;
  if (!summary.is_repository) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  namespace s = ::huxerui_ide::strings;

  View conflict_badge;
  if (summary.conflict_count > 0) {
    conflict_badge = StatusActionItem(
                         std::to_string(summary.conflict_count),
                         ui::ResolveIdeIcon("warning", 11.5F),
                         theme.colors.error,
                         ui::UseIdeFormat(
                             StringVariant::Format(s::git_op_conflicts_remaining_fmt, summary.conflict_count),
                             std::to_string(summary.conflict_count) + " unresolved conflict(s)"),
                         [runtime] { runtime->Workbench()->ShowPanel("ide.git", false); },
                         true
                     )
                         .Key("status-git-conflicts");
  }

  View sync_badge;
  if (summary.has_remote) {
    const std::string lbl_fetch = ui::UseIdeString(s::git_fetch, "Fetch");
    const std::string lbl_pull = ui::UseIdeString(s::git_pull, "Pull");
    const std::string lbl_pull_rebase = ui::UseIdeString(s::git_pull_rebase, "Pull (Rebase)");
    const std::string lbl_push = ui::UseIdeString(s::git_push, "Push");
    const std::string lbl_publish = ui::UseIdeString(s::git_publish_branch, "Publish Branch");
    const std::string lbl_cancel = ui::UseIdeString(s::git_cancel_transfer, "Cancel Transfer");
    const std::string tip_sync = ui::UseIdeString(s::git_sync_actions_tooltip, "Git Remote Sync Actions");

    if (transfer.active) {
      std::string active_label;
      if (transfer.authenticating) {
        active_label = ui::UseIdeString(s::git_auth_title, "Git Authentication");
      } else {
        switch (transfer.kind) {
          case detail::GitTransferKind::Fetch:
            active_label = ui::UseIdeString(s::msg_git_fetching, "Fetching...");
            break;
          case detail::GitTransferKind::Pull:
            active_label = ui::UseIdeString(s::msg_git_pulling, "Pulling...");
            break;
          case detail::GitTransferKind::Push:
            active_label = ui::UseIdeString(s::msg_git_pushing, "Pushing...");
            break;
          default:
            active_label = lbl_fetch;
            break;
        }
        if (transfer.total > 0) {
          active_label += " (" + std::to_string(transfer.completed) + "/" + std::to_string(transfer.total) + ")";
        }
      }
      ThemeDefinition spinner_theme;
      spinner_theme.Set(ProgressCircleStyle{
          .size = 11.0F,
          .stroke_width = 1.6F,
          .track_color = Color::Transparent(),
          .indeterminate_track_color = Color::Transparent(),
          .indicator_color = theme.colors.primary,
          .animation_duration = 0.85,
      });
      std::optional<View> spinner = View(Theme(std::move(spinner_theme), ProgressCircle()));
      sync_badge = StatusActionItem(
                       std::move(active_label),
                       std::nullopt,
                       theme.colors.primary,
                       lbl_cancel,
                       [runtime, menu, anchor, lbl_cancel] {
                         std::vector<MenuEntry> entries;
                         entries.push_back(ui::MakeIdeMenuItem("close", lbl_cancel, [runtime] {
                           if (runtime->Git()->CancelActiveTransfer()) {
                             runtime->Workbench()->SetStatusMessage(s::msg_git_transfer_cancelled, false);
                           }
                         }));
                         menu.Show(anchor, std::move(entries),
                                   MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::Start}});
                       },
                       false,
                       anchor,
                       std::move(spinner)
                   )
                       .Key("status-git-sync");
    } else {
      const bool has_upstream = !summary.upstream_name.empty();
      const bool has_delta = has_upstream && (summary.ahead > 0 || summary.behind > 0);
      std::string label;
      std::optional<VectorAsset> icon;
      if (!has_upstream && !summary.detached) {
        label = ui::UseIdeString(s::git_publish_short, "Publish");
        icon = ui::ResolveIdeIcon("cloud_upload", 12.0F);
      } else {
        label = "↓" + std::to_string(summary.behind) + " ↑" + std::to_string(summary.ahead);
        icon = ui::ResolveIdeIcon("refresh", 11.5F);
      }
      const Color tint = has_delta ? theme.colors.primary : theme.colors.on_surface_variant;
      sync_badge = StatusActionItem(
                       std::move(label),
                       std::move(icon),
                       tint,
                       tip_sync,
                       [runtime, menu, anchor, has_upstream, detached = summary.detached, lbl_fetch, lbl_pull,
                        lbl_pull_rebase, lbl_push, lbl_publish] {
                         std::vector<MenuEntry> entries;
                         entries.push_back(ui::MakeIdeMenuItem("download", lbl_fetch, [runtime] {
                           (void)runtime->Commands()->Execute("ide.git.fetch");
                         }));
                         if (has_upstream) {
                           entries.push_back(MenuSection{});
                           entries.push_back(ui::MakeIdeMenuItem("arrow_down", lbl_pull, [runtime] {
                             (void)runtime->Commands()->Execute("ide.git.pull");
                           }));
                           entries.push_back(ui::MakeIdeMenuItem("git_merge", lbl_pull_rebase, [runtime] {
                             (void)runtime->Commands()->Execute("ide.git.pullRebase");
                           }));
                           entries.push_back(ui::MakeIdeMenuItem("arrow_up", lbl_push, [runtime] {
                             (void)runtime->Commands()->Execute("ide.git.push");
                           }));
                         } else if (!detached) {
                           entries.push_back(MenuSection{});
                           entries.push_back(ui::MakeIdeMenuItem("cloud_upload", lbl_publish, [runtime] {
                             (void)runtime->Commands()->Execute("ide.git.publishBranch");
                           }));
                         }
                         menu.Show(anchor, std::move(entries),
                                   MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::Start}});
                       },
                       true,
                       anchor
                   )
                       .Key("status-git-sync");
    }
  }

  if (summary.conflict_count == 0 && !summary.has_remote) {
    return View{};
  }
  return Row {
    std::move(sync_badge),
    std::move(conflict_badge),
  }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View StatusCursorIndicator(std::shared_ptr<IdeRuntime> runtime, State<TextPosition> cursor_state) {
  namespace s = ::huxerui_ide::strings;
  const TextPosition pos = cursor_state;
  const ThemeSpec& theme = UseTheme();
  const std::string label = ui::UseIdeFormat(StringVariant::Format(s::status_ln_col_fmt, pos.line + 1, pos.column + 1),
      "Ln " + std::to_string(pos.line + 1) + ", Col " + std::to_string(pos.column + 1));
  return StatusActionItem(
      label,
      std::nullopt,
      theme.colors.on_surface_variant,
      ui::UseIdeString(s::status_goto_line_tooltip, "Go to Line (Ctrl+G)"),
      [runtime] {
        if (!runtime->Documents()->ActiveUri().empty()) {
          runtime->Workbench()->SetGotoLineVisible(true);
        }
      },
      true
  );
}

[[huxerui::composable]]
View StatusDocumentMeta(std::shared_ptr<IdeRuntime> runtime) {
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const auto tabs = static_cast<std::vector<DocumentTabSummary>>(runtime->Documents()->ObservableTabs());
  const auto reg = runtime->Settings();
  const std::uint64_t settings_rev = reg->ObservableRevision();
  const std::uint64_t ec_rev = detail::RuntimeInternal::ObservableEditorConfigRevision(*runtime);
  (void)settings_rev;
  (void)ec_rev;
  const bool word_wrap = reg->GetBool("editor.wordWrap", false);
  const detail::EffectiveEditorFormatPolicy fmt_policy =
      detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, active_uri);
  const std::uint32_t tab_size =
      static_cast<std::uint32_t>(std::clamp<std::int64_t>(fmt_policy.tab_size, 1, 16));
  const bool insert_spaces = fmt_policy.insert_spaces;

  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto indent_anchor = UseViewHandle();
  const auto eol_anchor = UseViewHandle();

  namespace s = ::huxerui_ide::strings;
  const std::string indent_label =
      insert_spaces ? ui::UseIdeFormat(StringVariant::Format(s::status_spaces_fmt, tab_size),
                                       "Spaces: " + std::to_string(tab_size))
                    : ui::UseIdeFormat(StringVariant::Format(s::status_tabs_fmt, tab_size),
                                       "Tabs: " + std::to_string(tab_size));
  const std::string indent_tooltip =
      fmt_policy.from_editorconfig
          ? ui::UseIdeFormat(StringVariant::Format(s::status_indent_editorconfig_fmt, indent_label),
                             "Indentation (" + indent_label + ", from .editorconfig)")
          : ui::UseIdeString(s::status_select_indentation, "Select Indentation");
  const std::string sp2 = ui::UseIdeFormat(StringVariant::Format(s::status_spaces_fmt, 2), "Spaces: 2");
  const std::string sp4 = ui::UseIdeFormat(StringVariant::Format(s::status_spaces_fmt, 4), "Spaces: 4");
  const std::string tb2 = ui::UseIdeFormat(StringVariant::Format(s::status_tab_size_fmt, 2), "Tab Size: 2");
  const std::string tb4 = ui::UseIdeFormat(StringVariant::Format(s::status_tab_size_fmt, 4), "Tab Size: 4");
  const std::string eol_lf = ui::UseIdeString(s::status_eol_lf, "LF (Unix / macOS)");
  const std::string eol_crlf = ui::UseIdeString(s::status_eol_crlf, "CRLF (Windows)");

  for (const auto& tab : tabs) {
    if (tab.uri == active_uri) {
      if (tab.is_synthetic) {
        return View{};
      }
      const LineEnding eol = tab.line_ending;
      return Row {
        tab.is_large_file
            ? View(Text(ui::UseIdeString(s::status_large_file, "Large"))
                       .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                        .foreground = pal.git_warning})
                       .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                             Background{ui::WithAlpha(pal.git_warning, 0.14F)},
                             CornerRadius(3.0F)))
            : View{},
        StatusActionItem(
            indent_label,
            std::nullopt,
            theme.colors.on_surface_variant,
            indent_tooltip,
            [reg, menu, indent_anchor, tab_size, insert_spaces, sp2, sp4, tb2, tb4] {
              std::vector<MenuEntry> entries;
              entries.push_back(MenuItem(sp2, [reg] {
                                  (void)reg->Set("editor.insertSpaces", true);
                                  (void)reg->Set("editor.tabSize", std::int64_t{2});
                                }).Checked(insert_spaces && tab_size == 2));
              entries.push_back(MenuItem(sp4, [reg] {
                                  (void)reg->Set("editor.insertSpaces", true);
                                  (void)reg->Set("editor.tabSize", std::int64_t{4});
                                }).Checked(insert_spaces && tab_size == 4));
              entries.push_back(MenuSection{});
              entries.push_back(MenuItem(tb2, [reg] {
                                  (void)reg->Set("editor.insertSpaces", false);
                                  (void)reg->Set("editor.tabSize", std::int64_t{2});
                                }).Checked(!insert_spaces && tab_size == 2));
              entries.push_back(MenuItem(tb4, [reg] {
                                  (void)reg->Set("editor.insertSpaces", false);
                                  (void)reg->Set("editor.tabSize", std::int64_t{4});
                                }).Checked(!insert_spaces && tab_size == 4));
              menu.Show(indent_anchor, std::move(entries),
                        MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::End}});
            },
            false,
            indent_anchor
        ),
        StatusActionItem(
            word_wrap ? ui::UseIdeString(s::status_wrap, "Wrap") : ui::UseIdeString(s::status_no_wrap, "No Wrap"),
            std::nullopt,
            word_wrap ? theme.colors.primary : theme.colors.on_surface_variant,
            ui::UseIdeString(s::status_toggle_wrap_tooltip, "Toggle Word Wrap (Alt+Z)"),
            [runtime] { (void)runtime->Commands()->Execute("ide.view.toggleWordWrap"); }
        ),
        Text("UTF-8").Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant}),
        StatusActionItem(
            std::string(DocumentManager::LineEndingLabel(eol)),
            std::nullopt,
            theme.colors.on_surface_variant,
            ui::UseIdeString(s::status_select_eol, "Select End of Line Sequence"),
            [runtime, active_uri, menu, eol_anchor, eol, eol_lf, eol_crlf] {
              std::vector<MenuEntry> entries;
              entries.push_back(MenuItem(eol_lf, [runtime, active_uri] {
                                  runtime->Documents()->SetLineEnding(active_uri, LineEnding::Lf);
                                }).Checked(eol == LineEnding::Lf));
              entries.push_back(MenuItem(eol_crlf, [runtime, active_uri] {
                                  runtime->Documents()->SetLineEnding(active_uri, LineEnding::Crlf);
                                }).Checked(eol == LineEnding::Crlf));
              menu.Show(eol_anchor, std::move(entries),
                        MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::End}});
            },
            false,
            eol_anchor
        ),
        Text(ui::FormatLanguageLabel(tab.language_id))
            .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F))),
      }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
    }
  }
  return Text("UTF-8").Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant});
}

[[huxerui::composable]]
View StatusMessageLeaf(std::shared_ptr<WorkbenchController> wb, State<StringVariant> message_state,
    State<bool> is_error_state, State<StringVariant> action_label_state) {
  const StringVariant raw_msg = message_state;
  const std::string msg = ui::UseIdeText(raw_msg);
  const auto menu = UseMenu();
  const auto clipboard = ui::TryUseClipboard();
  std::shared_ptr<IdeRuntime> runtime_service;
  try {
    runtime_service = UseService<IdeRuntime>();
  } catch (...) {
  }
  if (msg.empty()) {
    return Spacer().With(Grow());
  }
  const StringVariant raw_action = action_label_state;
  const std::string action_lbl = ui::UseIdeText(raw_action);
  const bool is_err = is_error_state;
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;

  auto open_status_menu = [runtime_service, wb, menu, clipboard, msg](Point pt) {
    namespace s = ::huxerui_ide::strings;
    std::vector<MenuEntry> entries;
    entries.push_back(ui::MakeIdeMenuItem(
        "copy", ui::GetIdeString(runtime_service.get(), s::status_copy_message, "Copy Message"),
        [runtime_service, clipboard, msg] { ui::CopyTextWithFeedback(runtime_service, clipboard, msg, "message"); }));
    entries.push_back(ui::MakeIdeMenuItem(
        "output", ui::GetIdeString(runtime_service.get(), s::status_open_output, "Show in Output Panel"),
        [wb] { wb->ShowPanel("ide.output", false); }));
    menu.ShowAt(pt, std::move(entries));
  };

  if (action_lbl.empty()) {
    return Text(msg)
        .Style(TextStyle{.font = Font::System(11.0F),
                         .foreground = is_err ? theme.colors.error : theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow(), Tooltip(msg))
        .On<ViewEvents::ContextMenuRequested>(std::move(open_status_menu));
  }

  return Row {
    Text(msg)
        .Style(TextStyle{.font = Font::System(11.0F),
                         .foreground = is_err ? theme.colors.error : theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Tooltip(msg))
        .On<ViewEvents::ContextMenuRequested>(std::move(open_status_menu)),
    Text(action_lbl)
        .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.primary})
        .LineLimit(1)
        .With(
            Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
            Background{ui::WithAlpha(theme.colors.primary, dark ? 0.20F : 0.12F)},
            CornerRadius(4.0F),
            PointerCursor(PointerCursorKind::Hand)
        )
        .OnClick([wb] { detail::WorkbenchInternal::TriggerStatusAction(*wb); }),
    Spacer().With(Grow()),
  }.With(Grow(), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center));
}

[[huxerui::composable]]
View StatusProjectBadge(std::shared_ptr<IdeRuntime> runtime) {
  const ProjectServiceSnapshot snap = runtime->Projects()->ObservableSnapshot();
  if (snap.projects.empty()) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const bool busy = (snap.activity == ProjectActivity::Probing || snap.activity == ProjectActivity::Syncing ||
                     snap.activity == ProjectActivity::Building || snap.activity == ProjectActivity::Running);
  const bool stale = !snap.stale_project_keys.empty();

  std::string label = "Project";
  for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
    if (snap.project_keys[i] == snap.active_project_key) {
      label = snap.projects[i].name;
      if (!snap.active_variant_id.empty()) {
        for (const auto& v : snap.projects[i].variants) {
          if (v.id == snap.active_variant_id) {
            label += " · " + v.name;
            break;
          }
        }
      }
      break;
    }
  }
  namespace s = ::huxerui_ide::strings;
  if (busy) {
    label += " · " + (snap.activity == ProjectActivity::Running
                          ? ui::UseIdeString(s::status_project_running, "Running")
                          : (snap.activity == ProjectActivity::Building
                                 ? ui::UseIdeString(s::status_project_building, "Building")
                                 : ui::UseIdeString(s::status_project_syncing, "Syncing")));
  } else if (stale) {
    label += " · " + ui::UseIdeString(s::common_sync, "Sync");
  }

  const auto icon = ui::ResolveIdeIcon(busy ? "refresh" : "layers", 12.0F);
  const Color fg = (busy || stale) ? theme.colors.primary : theme.colors.on_surface_variant;
  return StatusActionItem(
      std::move(label),
      icon,
      fg,
      stale ? ui::UseIdeString(s::status_project_stale_tooltip, "Build files changed — Click to Sync Projects")
            : ui::UseIdeString(s::status_project_show_output, "Show Build & Run Output"),
      [runtime, stale] {
        if (stale) {
          (void)runtime->Commands()->Execute("ide.project.sync");
        } else {
          runtime->Workbench()->ShowPanel("ide.build", false);
        }
      },
      busy || stale
  ).Key("status-project-badge");
}

[[huxerui::composable]]
View StatusProblemsBadge(std::shared_ptr<IdeRuntime> runtime) {
  const LanguageServiceSnapshot snap = runtime->Languages()->ObservableSnapshot();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto err_icon = ui::ResolveIdeIcon("circle_x", 11.5F);
  const auto warn_icon = ui::ResolveIdeIcon("warning", 11.5F);
  const Color err_fg = snap.error_count > 0 ? pal.git_deleted : theme.colors.on_surface_variant;
  const Color warn_fg = snap.warning_count > 0 ? pal.git_warning : theme.colors.on_surface_variant;

  return Row {
    err_icon ? View(Image(*err_icon).Tint(err_fg).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
    Text(std::to_string(snap.error_count))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(snap.error_count > 0 ? FontWeight::SemiBold
                                                                                        : FontWeight::Regular),
                         .foreground = err_fg}),
    warn_icon ? View(Image(*warn_icon).Tint(warn_fg).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
    Text(std::to_string(snap.warning_count))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(snap.warning_count > 0 ? FontWeight::SemiBold
                                                                                          : FontWeight::Regular),
                         .foreground = warn_fg}),
  }.With(
      Frame{.height = 20.0F},
      Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(ui::UseIdeString(::huxerui_ide::strings::status_problems_tooltip, "Toggle Problems Panel"))
  )
      .Key("status-problems-badge")
      .OnClick([runtime] { runtime->Workbench()->ShowPanel("ide.problems", true); });
}

[[huxerui::composable]]
View StatusLanguageServerBadge(std::shared_ptr<IdeRuntime> runtime) {
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const LanguageServiceSnapshot snap = runtime->Languages()->ObservableSnapshot();
  if (!runtime->Languages()->IsSemanticDocument(active_uri)) {
    return View{};
  }
  const auto doc = runtime->Documents()->Find(active_uri);
  if (!doc || doc->language_id.empty()) {
    return View{};
  }
  const std::string lang_id = doc->language_id;
  const auto active_primary = runtime->Languages()->ActivePrimaryForLanguage(lang_id);
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto tasks = UseApplicationTaskScope();

  bool has_matching_primary = false;
  const LanguageServerStatus* active_status = nullptr;
  for (const auto& s : snap.servers) {
    const bool handles = std::find(s.language_ids.begin(), s.language_ids.end(), lang_id) != s.language_ids.end();
    if (!handles) {
      continue;
    }
    if (s.role == sdk::ProviderRole::Primary) {
      has_matching_primary = true;
    }
    if (active_primary && s.provider_id == active_primary->provider_id) {
      active_status = &s;
    }
  }
  if (!has_matching_primary) {
    return View{};
  }

  namespace s = ::huxerui_ide::strings;
  std::string label = active_status ? active_status->display_name
                                    : ui::UseIdeString(s::status_lsp_disabled, "Disabled");
  const bool indexing = active_status && active_status->indexing;
  const bool has_err = active_status && !active_status->last_error.empty();
  if (indexing) {
    label += " · " + ui::UseIdeString(s::status_lsp_indexing, "Indexing");
  }
  const Color fg = has_err ? pal.git_deleted
                           : (indexing ? theme.colors.primary : theme.colors.on_surface_variant);
  const auto icon = ui::ResolveIdeIcon(indexing ? "refresh" : "sparkles", 11.5F);
  std::string tip = active_status ? (ui::UseIdeString(s::status_lsp_tooltip, "Language Server Status") + ": " +
                                     active_status->display_name)
                                  : ui::UseIdeString(s::status_lsp_disabled, "Disabled");
  if (active_status && !active_status->progress_message.empty()) {
    tip += " (" + active_status->progress_message + ")";
  } else if (has_err) {
    tip += " — " + active_status->last_error;
  }

  return StatusActionItem(
      std::move(label),
      icon,
      fg,
      std::move(tip),
      [runtime, tasks, menu, anchor, lang_id] {
        namespace s = ::huxerui_ide::strings;
        runtime->Languages()->RefreshAvailability();
        const LanguageServiceSnapshot fresh_snap = runtime->Languages()->Snapshot();
        const std::string current_override = runtime->Languages()->PrimaryOverrideForLanguage(lang_id);
        std::vector<MenuEntry> entries;
        entries.push_back(ui::MakeIdeMenuItem(
            "refresh", ui::GetIdeString(runtime.get(), s::status_lsp_restart, "Restart Language Server"),
            [runtime, tasks, lang_id] {
              tasks.Launch([runtime, lang_id]() -> Task<void> {
                co_await runtime->Languages()->RestartLanguageAsync(lang_id);
              });
            }));
        entries.push_back(MenuSection{});
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::status_lsp_auto, "Auto"), [runtime, lang_id] {
                            runtime->Languages()->SetPrimaryOverride(lang_id, "auto");
                          }).Checked(current_override == "auto" || current_override.empty()));
        for (const auto& sv : fresh_snap.servers) {
          if (sv.role != sdk::ProviderRole::Primary) {
            continue;
          }
          const bool handles =
              std::find(sv.language_ids.begin(), sv.language_ids.end(), lang_id) != sv.language_ids.end();
          if (!handles) {
            continue;
          }
          const std::string pid = sv.provider_id;
          const std::string item_label = sv.available ? sv.display_name : (sv.display_name + " (not installed)");
          entries.push_back(MenuItem(item_label, [runtime, lang_id, pid] {
                              runtime->Languages()->SetPrimaryOverride(lang_id, pid);
                            })
                                .Checked(current_override == pid)
                                .Enabled(sv.available));
        }
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::status_lsp_disabled, "Disabled") + " (" +
                                       ui::FormatLanguageLabel(lang_id) + ")",
                                   [runtime, lang_id] {
                                     runtime->Languages()->SetPrimaryOverride(lang_id, "disabled");
                                   })
                              .Checked(current_override == "disabled"));
        entries.push_back(MenuSection{});
        entries.push_back(ui::MakeIdeMenuItem(
            "settings", ui::GetIdeString(runtime.get(), s::status_lsp_settings, "Language Settings..."), [runtime] {
              runtime->OpenSettingsTab("Language");
            }));
        menu.Show(anchor, std::move(entries),
                  MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::End}});
      },
      indexing || has_err,
      anchor
  ).Key("status-language-badge");
}

[[huxerui::composable]]
View StatusDebugBadge(std::shared_ptr<IdeRuntime> runtime) {
  const DebugServiceSnapshot snap = runtime->Debug()->ObservableSnapshot();
  const auto bp_count = runtime->Debug()->AllBreakpoints().size();
  const bool active = (snap.status != DebugSessionStatus::Idle);
  if (!active && bp_count == 0) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto bug_icon = ui::ResolveIdeIcon("bug", 11.5F);
  std::string label;
  Color fg = theme.colors.on_surface_variant;
  if (active) {
    switch (snap.status) {
      case DebugSessionStatus::Building:
        label = "Debug · Building";
        fg = theme.colors.primary;
        break;
      case DebugSessionStatus::Starting:
        label = "Debug · Starting";
        fg = theme.colors.primary;
        break;
      case DebugSessionStatus::Running:
        label = "Debugging";
        fg = pal.git_added;
        break;
      case DebugSessionStatus::Paused:
        label = snap.stop_reason.empty() ? "Paused" : ("Paused · " + snap.stop_reason);
        fg = pal.git_warning;
        break;
      case DebugSessionStatus::Terminating:
        label = "Stopping Debug";
        fg = pal.git_deleted;
        break;
      case DebugSessionStatus::Idle:
        break;
    }
  } else {
    label = std::to_string(bp_count) + (bp_count == 1 ? " bp" : " bps");
  }

  return StatusActionItem(
      std::move(label),
      bug_icon,
      fg,
      active ? "Show Debug Panel" : "View Breakpoints in Debug Panel",
      [runtime] { runtime->Workbench()->ShowPanel("ide.debug", true); },
      active
  ).Key("status-debug-badge");
}

[[huxerui::composable]]
View StatusPendingChordBadge(State<std::string> pending_label) {
  const std::string chord = static_cast<std::string>(pending_label);
  if (chord.empty()) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const std::string prompt = ui::UseIdeFormat(
      StringVariant::Format(::huxerui_ide::strings::status_pending_chord_fmt, chord),
      "(" + chord + ") waiting for second key...");
  return Row {
    Text(prompt)
        .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.primary})
        .LineLimit(1),
  }.With(
      Frame{.height = 18.0F},
      Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{ui::WithAlpha(theme.colors.primary, dark ? 0.22F : 0.12F)},
      CornerRadius(4.0F)
  ).Key("status-pending-chord");
}

[[huxerui::composable]]
View StatusBar(std::shared_ptr<IdeRuntime> runtime) {
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)cmd_rev;
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto wb = runtime->Workbench();
  const auto reg = runtime->Settings();
  const std::uint64_t settings_rev = reg->ObservableRevision();
  (void)settings_rev;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const float font_size = static_cast<float>(std::clamp(reg->GetFloat("editor.fontSize", 13.5), 9.0, 28.0));
  const bool custom_zoom = std::abs(font_size - 13.5F) >= 0.25F;

  View bar = Row {
    StatusWorkspaceBadge(runtime, runtime->Workspace()->ObservableSnapshot()),
    StatusGitBranchBadge(runtime, runtime->Git()->ObservableBranch(), runtime->Git()->ObservableBusy(),
                         detail::GitInternal::ObservableTransferStatus(*runtime->Git())),
    StatusGitSyncBadge(runtime, runtime->Git()->ObservableStatus(),
                       detail::GitInternal::ObservableTransferStatus(*runtime->Git())),
    compact ? View{} : StatusProjectBadge(runtime),
    StatusProblemsBadge(runtime),
    compact ? View{} : StatusDebugBadge(runtime),
    StatusPendingChordBadge(runtime->Commands()->ObservablePendingChordLabel()),
    StatusMessageLeaf(wb, detail::WorkbenchInternal::ObservableStatusMessage(*wb), detail::WorkbenchInternal::ObservableStatusIsError(*wb),
                      detail::WorkbenchInternal::ObservableStatusActionLabel(*wb)),
    StatusCursorIndicator(runtime, detail::WorkbenchInternal::ObservableActiveCursor(*wb)),
    !compact && custom_zoom
        ? StatusActionItem(
              std::to_string(static_cast<int>(font_size + 0.5F)) + "px",
              std::nullopt,
              theme.colors.primary,
              WithShortcutSuffix("Reset Font Size", runtime->Commands()->ShortcutLabel("ide.view.zoomReset")),
              [runtime] { (void)runtime->Commands()->Execute("ide.view.zoomReset"); },
              true
          )
        : View{},
    compact ? View{} : StatusLanguageServerBadge(runtime),
    compact ? View{} : StatusDocumentMeta(runtime),
  }.With(
      Frame{.height = std::max(22.0F, wb_style.status_bar_height)},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.rail_bg},
      SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true}
  );
  if (wb_style.show_chrome_dividers) {
    return Column {
      Divider(),
      std::move(bar),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return bar;
}

// Modern Studio Welcome Surface with Quick-Action Cards & Recent Workspace Card

[[huxerui::composable]]
View WelcomeQuickCard(std::string title, std::string subtitle, std::string icon_id, std::string shortcut,
    std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto icon = ui::ResolveIdeIcon(icon_id, 17.0F);
  const bool lit = static_cast<bool>(hovered);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color card_bg = lit ? pal.elevated_bg : pal.sidebar_bg;
  const Color card_border = is_m3
                                ? (lit ? theme.colors.primary : Color::Transparent())
                                : (lit ? ui::WithAlpha(theme.colors.primary, dark ? 0.42F : 0.30F) : pal.hairline);
  const Color icon_badge_bg = is_m3
                                  ? (lit ? theme.colors.primary_container : theme.colors.secondary_container)
                                  : (lit ? ui::WithAlpha(theme.colors.primary, dark ? 0.22F : 0.12F) : pal.hover_bg);
  const Color icon_tint = is_m3
                              ? (lit ? theme.colors.on_primary_container : theme.colors.on_secondary_container)
                              : (lit ? theme.colors.primary : theme.colors.on_surface_variant);

  View card = Column {
    Row {
      Row {
        icon ? View(Image(*icon).Tint(icon_tint).With(Frame{.width = 16.0F, .height = 16.0F})) : View{},
      }.With(
          Frame{.width = 30.0F, .height = 30.0F},
          MainAlign(MainAxisAlignment::Center),
          CrossAlign(CrossAxisAlignment::Center),
          Background{icon_badge_bg},
          CornerRadius(is_m3 ? 15.0F : (is_flat ? 5.0F : 8.0F))
      ),
      Spacer().With(Grow()),
      shortcut.empty() ? View{} : ShortcutKeycap(std::move(shortcut)),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Column {
      Text(std::move(title))
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1),
      Text(std::move(subtitle))
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
          .LineLimit(1),
    }.With(Spacing(2.0F)),
  }.With(
      Grow(),
      Padding(EdgeInsets::All(12.0F)),
      Spacing(12.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{card_bg},
      Border(card_border, (is_m3 && !lit) ? 0.0F : 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 6.0F : 10.0F)),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (lit && wb_style.control_chrome == IdeControlChrome::ElevatedSoft) {
    card = std::move(card).With(Shadow{
        .color = dark ? Color::Rgb(0, 0, 0, 0.32F) : Color::Rgb(15, 23, 42, 0.08F),
        .offset = {0.0F, 3.0F},
        .blur_radius = 10.0F,
    });
  }

  return std::move(card)
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View WelcomeSecondaryLink(std::string label, std::string icon_id, std::string shortcut, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto icon = ui::ResolveIdeIcon(icon_id, 13.5F);
  const Color fg = static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant;

  return Row {
    icon ? View(Image(*icon).Tint(static_cast<bool>(hovered) ? theme.colors.primary : pal.muted_text)
                    .With(Frame{.width = 13.5F, .height = 13.5F}))
         : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
    shortcut.empty() ? View{} : ShortcutKeycap(std::move(shortcut)),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(7.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View WelcomeRecentRow(RecentEntry entry, std::function<void()> on_open) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto icon = ui::ResolveFileIcon(entry.display_name, entry.is_directory, false, 14.0F);
  const Color tint = ui::ResolveFileIconTint(entry.display_name, entry.is_directory, pal, theme.colors);
  const std::string full_path = ui::DisplayPathForUri(entry.uri);
  std::string parent_hint;
  if (const std::size_t slash = full_path.rfind('/'); slash != std::string::npos && slash > 0) {
    parent_hint = full_path.substr(0, slash);
  }

  return Row {
    icon ? View(Image(*icon).Tint(tint).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
    Text(entry.display_name)
        .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                         .foreground = static_cast<bool>(hovered) ? theme.colors.primary : theme.colors.on_surface})
        .LineLimit(1),
    parent_hint.empty()
        ? Spacer().With(Grow())
        : View(Text(parent_hint)
                   .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
  }.With(
      Frame{.height = 30.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(7.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(full_path)
  )
      .OnClick(std::move(on_open))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

std::optional<ImageVariant> ResolveHostAppIcon(const std::shared_ptr<IdeRuntime>& runtime, float size_dp) {
  if (runtime && runtime->Options().app_icon) {
    const auto& icon = *runtime->Options().app_icon;
    if (!std::holds_alternative<ImageResource>(icon)) {
      return icon;
    }
    try {
      if (UseService<Resources>()) {
        return icon;
      }
    } catch (...) {
    }
  }
  if (runtime && runtime->Options().app_icon_factory) {
    return ImageVariant{runtime->Options().app_icon_factory(size_dp)};
  }
  if (auto def = ui::ResolveIdeIcon("ide_default", size_dp)) {
    return ImageVariant{std::move(*def)};
  }
  return std::nullopt;
}

[[huxerui::composable]]
View WelcomeSurface(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3_welcome = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat_welcome = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  auto tasks = UseTaskScope();
  auto recents = UseState<std::vector<RecentEntry>>({});

  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (...) {
  }

  Lifecycle([runtime, tasks, recents] {
    if (auto store = runtime->StateStore()) {
      tasks.Launch([store, recents]() -> Task<void> {
        auto loaded = co_await store->LoadRecentsAsync(6);
        if (loaded.Succeeded()) {
          recents = std::move(loaded).Value();
        }
      });
    }
  });

  const auto app_icon = ResolveHostAppIcon(runtime, 46.0F);
  const auto grammar_count = runtime->Syntaxes()->RegisteredLanguages().size();
  const auto recent_list = static_cast<std::vector<RecentEntry>>(recents);

  auto open_folder = [runtime, tasks, picker] {
    if (!picker) return;
    tasks.Launch([runtime, picker]() -> Task<void> {
      auto picked = co_await picker->OpenDirectoryAsync(false);
      if (picked.has_value()) {
        auto ref_holder = std::make_shared<FileReference>(std::move(*picked));
        detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, ref_holder] {
          if (auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
            scope->Launch([runtime, ref_holder]() -> Task<void> {
              co_await runtime->OpenFileReferencesAsync({*ref_holder});
            });
          }
        });
      }
    });
  };

  auto open_file = [runtime, tasks, picker] {
    if (!picker) return;
    tasks.Launch([runtime, picker]() -> Task<void> {
      auto picked = co_await picker->OpenFilesAsync();
      if (!picked.empty()) {
        co_await runtime->OpenFileReferencesAsync(std::move(picked));
      }
    });
  };

  std::vector<View> recent_rows;
  for (const auto& entry : recent_list) {
    recent_rows.push_back(WelcomeRecentRow(entry, [runtime, tasks, entry] {
                            if (entry.is_directory) {
                              detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, tasks, entry] {
                                tasks.Launch([runtime, entry]() -> Task<void> {
                                  auto resolved = co_await runtime->Vfs()->ResolveAsync(entry.uri);
                                  if (resolved.Succeeded()) {
                                    (void)co_await runtime->OpenWorkspaceFolderAsync(
                                        resolved.Value(), entry.remember_key);
                                  }
                                });
                              });
                            } else {
                              tasks.Launch([runtime, entry]() -> Task<void> {
                                (void)co_await runtime->Documents()->OpenUriAsync(entry.uri);
                              });
                            }
                          }).Key("recent-" + entry.uri));
  }

  namespace s = ::huxerui_ide::strings;
  const std::uint64_t welcome_cmd_rev = runtime->Commands()->ObservableRevision();
  (void)welcome_cmd_rev;
  const auto tmpl_snap = runtime->ProjectTemplates()->ObservableSnapshot().Get();
  const bool has_templates = tmpl_snap.has_providers;
  const std::string new_file_sc = runtime->Commands()->ShortcutLabel("ide.file.newDraft");
  const std::string quick_open_sc = runtime->Commands()->ShortcutLabel("ide.quickOpen");
  const std::string cmd_palette_sc = runtime->Commands()->ShortcutLabel("ide.commandPalette");
  View quick_cards;
  if (compact) {
    quick_cards = Column {
      has_templates
          ? WelcomeSecondaryLink(ui::UseIdeString(s::cmd_new_project_ellipsis, "New Project..."), "folder_plus", {},
                                 [runtime] { (void)runtime->Commands()->Execute("ide.file.newProject"); })
          : View{},
      WelcomeSecondaryLink(ui::UseIdeString(s::common_open_folder_ellipsis, "Open Folder..."), "folder_open", {}, open_folder),
      WelcomeSecondaryLink(ui::UseIdeString(s::common_new_file, "New File"), "file_plus", new_file_sc,
                           [runtime] { (void)runtime->Commands()->Execute("ide.file.newDraft"); }),
      WelcomeSecondaryLink(ui::UseIdeString(s::cmd_quick_open, "Quick Open..."), "search", quick_open_sc,
                           [runtime] { (void)runtime->Commands()->Execute("ide.quickOpen"); }),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else if (has_templates) {
    quick_cards = Row {
      WelcomeQuickCard(ui::UseIdeString(s::cmd_new_project, "New Project"),
                       ui::UseIdeString(s::welcome_new_project_desc, "Create from template"), "folder_plus", {},
                       [runtime] { (void)runtime->Commands()->Execute("ide.file.newProject"); })
          .Key("welcome-new-project-card"),
      WelcomeQuickCard(ui::UseIdeString(s::common_open_folder, "Open Folder"),
                       ui::UseIdeString(s::welcome_open_folder_desc, "Browse workspace"), "folder_open", {}, open_folder),
      WelcomeQuickCard(ui::UseIdeString(s::cmd_quick_open, "Quick Open"),
                       ui::UseIdeString(s::welcome_quick_open_desc, "Jump to any file"), "search",
                       quick_open_sc,
                       [runtime] { (void)runtime->Commands()->Execute("ide.quickOpen"); }),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    quick_cards = Row {
      WelcomeQuickCard(ui::UseIdeString(s::common_open_folder, "Open Folder"),
                       ui::UseIdeString(s::welcome_open_folder_desc, "Browse workspace"), "folder_plus", {}, open_folder),
      WelcomeQuickCard(ui::UseIdeString(s::common_new_file, "New File"),
                       ui::UseIdeString(s::welcome_new_file_desc, "Start clean draft"), "file_plus",
                       new_file_sc,
                       [runtime] { (void)runtime->Commands()->Execute("ide.file.newDraft"); }),
      WelcomeQuickCard(ui::UseIdeString(s::cmd_quick_open, "Quick Open"),
                       ui::UseIdeString(s::welcome_quick_open_desc, "Jump to any file"), "search",
                       quick_open_sc,
                       [runtime] { (void)runtime->Commands()->Execute("ide.quickOpen"); }),
    }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  View secondary_row = Row {
    has_templates
        ? WelcomeSecondaryLink(ui::UseIdeString(s::common_new_file, "New File"), "file_plus", new_file_sc,
                               [runtime] { (void)runtime->Commands()->Execute("ide.file.newDraft"); })
        : View{},
    WelcomeSecondaryLink(ui::UseIdeString(s::common_open_file_ellipsis, "Open File..."), "folder_open", {}, open_file),
    WelcomeSecondaryLink(ui::UseIdeString(s::cmd_command_palette, "Command Palette..."), "command",
                         cmd_palette_sc,
                         [runtime] { (void)runtime->Commands()->Execute("ide.commandPalette"); }),
    Spacer().With(Grow()),
  }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));

  View recents_block;
  if (!recent_rows.empty()) {
    recents_block = Column {
      Text(ui::UseIdeString(s::welcome_recent, "Recent"))
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface_variant})
          .With(Padding(EdgeInsets{.top = 0.0F, .right = 4.0F, .bottom = 4.0F, .left = 4.0F})),
      Column(std::move(recent_rows)).With(
          Padding(EdgeInsets::All(6.0F)),
          Spacing(2.0F),
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.sidebar_bg},
          Border(is_m3_welcome ? Color::Transparent() : pal.hairline, is_m3_welcome ? 0.0F : 1.0F),
          CornerRadius(is_m3_welcome ? 12.0F : (is_flat_welcome ? 6.0F : 10.0F))
      ),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  const std::string footer_text =
      grammar_count > 0
          ? ui::UseIdeFormat(StringVariant::Format(s::welcome_footer_grammars_fmt,
                                                   runtime->Capabilities().platform_name, grammar_count),
                             "Drop any file or folder here · " + runtime->Capabilities().platform_name + " · " +
                                 std::to_string(grammar_count) + " grammars")
          : ui::UseIdeFormat(StringVariant::Format(s::welcome_footer_fmt, runtime->Capabilities().platform_name),
                             "Drop any file or folder here · " + runtime->Capabilities().platform_name);

  return Column {
    Spacer(),
    Column {
      Row {
        app_icon
            ? View(Row {
                Image(*app_icon).Fit(ImageFit::Contain).With(Frame{.width = 46.0F, .height = 46.0F}),
              }.With(
                  CornerRadius(11.0F),
                  Shadow{
                      .color = dark ? Color::Rgb(0, 0, 0, 0.36F) : Color::Rgb(15, 23, 42, 0.11F),
                      .offset = {0.0F, 4.0F},
                      .blur_radius = 14.0F,
                  }
              ))
            : View{},
        Column {
          Text(runtime->Options().app_name)
              .Style(TextStyle{.font = Font::System(24.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface}),
          Text(ui::UseIdeString(s::welcome_subtitle, "Fast, native cross-platform code editor"))
              .Style(TextStyle{.font = Font::System(13.0F), .foreground = theme.colors.on_surface_variant}),
        }.With(Spacing(2.0F)),
      }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Center)),
      std::move(quick_cards),
      std::move(secondary_row),
      std::move(recents_block),
      Text(footer_text)
          .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
          .With(Padding(EdgeInsets{.top = 2.0F, .right = 4.0F, .bottom = 0.0F, .left = 4.0F})),
    }.With(
        Frame{.width = compact ? std::optional<float>{} : std::optional<float>{540.0F}, .max_width = 560.0F},
        Padding(EdgeInsets::Symmetric(24.0F, 18.0F)),
        Spacing(14.0F),
        CrossAlign(CrossAxisAlignment::Stretch)
    ),
    Spacer(),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.editor_bg}
  );
}

// Floating Rounded Pill Tab Strip (36dp) with Full Context Menu & Pin Support

[[huxerui::composable]]
View EditorTabItem(std::shared_ptr<IdeRuntime> runtime, DocumentTabSummary tab, std::string tab_id,
    bool is_selected_in_group, bool is_active_group, bool has_multiple_groups) {
  const auto hovered = UseState(false);
  const auto close_hovered = UseState(false);
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const auto clipboard = ui::TryUseClipboard();
  const auto application = ui::TryUseApplication();
  auto tasks = UseTaskScope();
  const bool is_hover = static_cast<bool>(hovered);
  const bool is_focused_tab = is_selected_in_group && is_active_group;
  const bool is_muted_selected = is_selected_in_group && !is_active_group;

  const Color label_color =
      wb_style.tab_chrome == IdeTabChrome::MaterialIndicator
          ? (is_focused_tab
                 ? theme.colors.primary
                 : ((is_hover || is_muted_selected) ? theme.colors.on_surface : theme.colors.on_surface_variant))
          : ((is_focused_tab || is_hover) ? theme.colors.on_surface : theme.colors.on_surface_variant);
  if (tab.is_synthetic) {
    (void)static_cast<std::uint64_t>(runtime->DocumentViews()->ObservableRevision());
  }
  const auto custom_view =
      tab.is_synthetic ? runtime->DocumentViews()->MatchDocument(tab.uri, ExtractExtension(tab.uri))
                       : std::nullopt;
  const bool has_custom_asset = custom_view && custom_view->descriptor.icon.has_value();
  const bool use_custom_icon = !has_custom_asset && custom_view && !custom_view->descriptor.icon_id.empty();
  const auto file_icon = has_custom_asset
                             ? std::nullopt
                             : (use_custom_icon
                                    ? runtime->ResolveIcon(custom_view->descriptor.icon_id, 13.0F)
                                    : ui::ResolveFileIcon(tab.display_name, false, false, 13.0F));
  const Color file_tint =
      (wb_style.tab_chrome == IdeTabChrome::MaterialIndicator && is_focused_tab)
          ? theme.colors.primary
          : (use_custom_icon ? theme.colors.primary
                             : ui::ResolveFileIconTint(tab.display_name, false, pal, theme.colors));
  const auto close_icon = ui::ResolveIdeIcon("close", 11.5F);
  const auto pin_icon = ui::ResolveIdeIcon("pin", 11.0F);
  const std::string uri = tab.uri;
  const bool show_close = is_selected_in_group || is_hover;

  View trailing;
  if (tab.is_pinned && !is_hover) {
    trailing = Row {
      pin_icon ? View(Image(*pin_icon)
                          .Tint(is_active_group ? theme.colors.primary : theme.colors.on_surface_variant)
                          .With(Frame{.width = 11.0F, .height = 11.0F}))
               : View{},
    }.With(
        Frame{.width = 16.0F, .height = 16.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    );
  } else if (tab.is_dirty && !is_hover) {
    trailing = Row {
      Column {}.With(
          Frame{.width = 6.5F, .height = 6.5F},
          Background{is_active_group ? theme.colors.primary : theme.colors.on_surface_variant},
          CornerRadius(3.5F)
      ),
    }.With(
        Frame{.width = 16.0F, .height = 16.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    );
  } else if (show_close) {
    trailing = Row {
      close_icon
          ? View(Image(*close_icon)
                     .Tint(static_cast<bool>(close_hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant)
                     .With(Frame{.width = 11.5F, .height = 11.5F}))
          : View(Text("×").Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})),
    }.With(
        Frame{.width = 16.0F, .height = 16.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{static_cast<bool>(close_hovered) ? pal.hover_bg : Color::Transparent()},
        CornerRadius(wb_style.tab_chrome == IdeTabChrome::MaterialIndicator ? 8.0F : 4.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(tab.is_pinned ? ui::UseIdeString(::huxerui_ide::strings::tab_unpin, "Unpin Tab")
                              : ui::UseIdeString(::huxerui_ide::strings::tab_close_tab, "Close Tab"))
    )
        .OnClick([runtime, uri, tab_id, pinned = tab.is_pinned] {
          if (pinned) {
            (void)runtime->Documents()->SetPinned(uri, false);
          } else if (!tab_id.empty()) {
            detail::RuntimeInternal::RequestCloseTab(*runtime, tab_id);
          } else {
            detail::RuntimeInternal::RequestCloseGuard(*runtime, {uri}, [runtime, uri] {
              (void)runtime->Documents()->Close(uri);
            });
          }
        })
        .On<ViewEvents::Hover>([close_hovered](const HoverEvent& ev) {
          if (ev.type == HoverEventType::Enter) {
            close_hovered = true;
          } else if (ev.type == HoverEventType::Leave) {
            close_hovered = false;
          }
        });
  } else {
    trailing = Column {}.With(Frame{.width = 16.0F, .height = 16.0F});
  }

  const std::string tab_display_title =
      (tab.is_synthetic && tab.display_name.empty() && custom_view.has_value())
          ? ui::UseIdeText(custom_view->descriptor.title, tab.uri)
          : tab.display_name;
  std::string tab_tooltip = tab.is_synthetic ? tab_display_title : ui::DisplayPathForUri(tab.uri);

  View tab_icon_view;
  if (has_custom_asset) {
    tab_icon_view = Image(*custom_view->descriptor.icon)
                        .Fit(ImageFit::Contain)
                        .With(Frame{.width = 13.5F, .height = 13.5F});
  } else if (file_icon) {
    tab_icon_view = Image(*file_icon).Tint(file_tint).With(Frame{.width = 13.0F, .height = 13.0F});
  }

  View content_row = Row {
    std::move(tab_icon_view),
    Text(tab_display_title)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_focused_tab ? FontWeight::Medium
                                                                               : FontWeight::Regular),
                         .foreground = label_color})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Frame{.max_width = 210.0F}),
    std::move(trailing),
  }.With(
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center)
  );

  const Color muted_indicator = ui::WithAlpha(theme.colors.on_surface_variant, dark ? 0.36F : 0.28F);

  View tab_root;
  if (wb_style.tab_chrome == IdeTabChrome::MaterialIndicator) {
    // Authentic Material 3 Tab: flat surface, primary active text/icon, 3dp rounded bottom indicator bar, zero border/shadow.
    const Color hover_wash = is_hover ? ui::WithAlpha(theme.colors.primary, dark ? 0.10F : 0.065F) : Color::Transparent();
    const Color bar_color =
        is_focused_tab ? theme.colors.primary : (is_muted_selected ? muted_indicator : Color::Transparent());
    tab_root = Column {
      Row {
        std::move(content_row),
      }.With(
          Grow(),
          Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 12.0F}),
          CrossAlign(CrossAxisAlignment::Center)
      ),
      Stack {
        Column {}.With(
            Frame{.height = 2.5F},
            Background{bar_color},
            CornerRadius(1.25F)
        ),
      }.With(
          Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 0.0F, .left = 12.0F}),
          Align(HorizontalAlignment::Stretch, VerticalAlignment::Center)
      ),
    }.With(
        Frame{.height = 38.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{hover_wash},
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(std::move(tab_tooltip))
    );
  } else if (wb_style.tab_chrome == IdeTabChrome::AttachedTopAccent) {
    // Classic flush attached IDE tab (VS Code / Xcode style): merges into editor_bg with 2dp top accent bar.
    const Color tab_bg = is_selected_in_group ? pal.editor_bg : (is_hover ? pal.hover_bg : pal.chrome_bg);
    const Color accent_bar =
        is_focused_tab ? theme.colors.primary : (is_muted_selected ? muted_indicator : Color::Transparent());
    tab_root = Row {
      Column {
        Column {}.With(
            Frame{.height = 2.0F},
            Background{accent_bar}
        ),
        Row {
          std::move(content_row),
        }.With(
            Grow(),
            Padding(EdgeInsets{.top = 0.0F, .right = 8.0F, .bottom = 0.0F, .left = 11.0F}),
            CrossAlign(CrossAxisAlignment::Center)
        ),
      }.With(CrossAlign(CrossAxisAlignment::Stretch)),
      Column {}.With(Frame{.width = 1.0F, .height = 35.0F}, Background{pal.hairline}),
    }.With(
        Frame{.height = 35.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{tab_bg},
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(std::move(tab_tooltip))
    );
  } else {
    // Studio / Floating Islands elevated rounded pill tab.
    const Color pill_bg =
        is_focused_tab ? pal.elevated_bg : ((is_muted_selected || is_hover) ? pal.hover_bg : Color::Transparent());
    const Color pill_border = is_focused_tab ? pal.hairline : Color::Transparent();
    View pill = Row { std::move(content_row) }.With(
        Frame{.height = 26.0F},
        Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 9.0F}),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        Border(pill_border, is_focused_tab ? 1.0F : 0.0F),
        CornerRadius(7.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(std::move(tab_tooltip))
    );
    if (is_focused_tab) {
      pill = std::move(pill).With(Shadow{
          .color = dark ? Color::Rgb(0, 0, 0, 0.30F) : Color::Rgb(15, 23, 42, 0.075F),
          .offset = {0.0F, 1.0F},
          .blur_radius = dark ? 4.0F : 3.0F,
      });
    }
    tab_root = std::move(pill);
  }

  return std::move(tab_root)
      .OnClick([runtime, uri, tab_id] {
        if (!tab_id.empty()) {
          (void)runtime->Workbench()->ActivateEditorTab(tab_id);
        } else {
          (void)runtime->Documents()->SetActive(uri);
        }
      })
      .On<ViewEvents::Pointer>([runtime, uri, tab_id, is_pinned = tab.is_pinned](const PointerEvent& ev) {
        if (ev.type == PointerEventType::Up && ev.changed_button == PointerButton::Middle) {
          if (is_pinned) {
            return;
          }
          if (!tab_id.empty()) {
            detail::RuntimeInternal::RequestCloseTab(*runtime, tab_id);
          } else {
            detail::RuntimeInternal::RequestCloseGuard(*runtime, {uri}, [runtime, uri] {
              (void)runtime->Documents()->Close(uri);
            });
          }
        }
      })
      .On<ViewEvents::ContextMenuRequested>(
          [runtime, menu, clipboard, application, tasks, tab, tab_id, has_multiple_groups](Point pt) {
        namespace s = ::huxerui_ide::strings;
        const std::string u = tab.uri;
        const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
        std::vector<MenuEntry> entries;
        entries.push_back(ui::MakeIdeMenuItem("close", ui::GetIdeString(runtime.get(), s::common_close, "Close"),
                                              [runtime, u, tab_id] {
                                                if (!tab_id.empty()) {
                                                  detail::RuntimeInternal::RequestCloseTab(*runtime, tab_id);
                                                } else {
                                                  detail::RuntimeInternal::RequestCloseGuard(*runtime, {u}, [runtime, u] {
                                                    (void)runtime->Documents()->Close(u);
                                                  });
                                                }
                                              }));
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_others, "Close Other Tabs"),
                                   [runtime, u, tab_id] {
                                     if (!tab_id.empty()) {
                                       detail::RuntimeInternal::RequestCloseOtherTabs(*runtime, tab_id);
                                     } else {
                                       std::vector<std::string> closing;
                                       for (const auto& d : runtime->Documents()->OpenDocuments()) {
                                         if (d && d->uri != u && !d->is_pinned) closing.push_back(d->uri);
                                       }
                                       detail::RuntimeInternal::RequestCloseGuard(*runtime, std::move(closing), [runtime, u] {
                                         (void)runtime->Documents()->CloseOthers(u);
                                       });
                                     }
                                   }));
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_to_right, "Close Tabs to the Right"),
                                   [runtime, u, tab_id] {
                                     if (!tab_id.empty()) {
                                       detail::RuntimeInternal::RequestCloseTabsToRight(*runtime, tab_id);
                                     } else {
                                       std::vector<std::string> closing;
                                       bool past = false;
                                       for (const auto& d : runtime->Documents()->OpenDocuments()) {
                                         if (!d) continue;
                                         if (past && !d->is_pinned) closing.push_back(d->uri);
                                         else if (d->uri == u) past = true;
                                       }
                                       detail::RuntimeInternal::RequestCloseGuard(*runtime, std::move(closing), [runtime, u] {
                                         (void)runtime->Documents()->CloseToRight(u);
                                       });
                                     }
                                   }));
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_saved, "Close Saved Tabs"),
                                   [runtime, tab_id] {
                                     if (!tab_id.empty()) {
                                       const auto groups = runtime->Workbench()->EditorGroups();
                                       for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                                         for (const auto& t : groups[gi].tabs) {
                                           if (t.id == tab_id) {
                                             (void)detail::WorkbenchInternal::CloseSavedTabsInGroup(
                                                 *runtime->Workbench(), gi);
                                             return;
                                           }
                                         }
                                       }
                                     } else {
                                       (void)runtime->Documents()->CloseSaved();
                                     }
                                   }));
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_all, "Close All Tabs"),
                                   [runtime] { detail::RuntimeInternal::RequestCloseAllTabs(*runtime); }));
        if (!tab_id.empty()) {
          entries.push_back(MenuSection{});
          entries.push_back(ui::MakeIdeMenuItem(
              "columns", ui::GetIdeString(runtime.get(), s::tab_split_right, "Split Right"),
              [runtime, tab_id] { (void)runtime->Workbench()->SplitEditor(EditorSplitDirection::Right, tab_id); }));
          entries.push_back(ui::MakeIdeMenuItem(
              "rows", ui::GetIdeString(runtime.get(), s::tab_split_down, "Split Down"),
              [runtime, tab_id] { (void)runtime->Workbench()->SplitEditor(EditorSplitDirection::Down, tab_id); }));
          if (has_multiple_groups) {
            entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::tab_move_next_group, "Move to Next Group"),
                                       [runtime, tab_id] {
                                         (void)detail::WorkbenchInternal::MoveEditorTabToAdjacentGroup(
                                             *runtime->Workbench(), tab_id, detail::EditorCycleDirection::Next);
                                       }));
          }
        }
        entries.push_back(MenuSection{});
        entries.push_back(ui::MakeIdeMenuItem(
            "save",
            ui::GetIdeString(runtime.get(), s::common_save, "Save"),
            [runtime, tasks, u, tab_id] {
              tasks.Launch([runtime, u, tab_id]() -> Task<void> {
                if (!tab_id.empty()) {
                  (void)runtime->Workbench()->ActivateEditorTab(tab_id);
                } else {
                  (void)runtime->Documents()->SetActive(u);
                }
                (void)runtime->Commands()->Execute("ide.file.save");
                co_return;
              });
            },
            tab.is_dirty && !tab.is_read_only
        ));
        entries.push_back(ui::MakeIdeMenuItem(
            tab.is_pinned ? "pin_off" : "pin",
            tab.is_pinned ? ui::GetIdeString(runtime.get(), s::tab_unpin, "Unpin Tab")
                          : ui::GetIdeString(runtime.get(), s::tab_pin, "Pin Tab"),
            [runtime, u, next = !tab.is_pinned] { (void)runtime->Documents()->SetPinned(u, next); }
        ));
        entries.push_back(MenuSection{});
        entries.push_back(ui::MakeIdeMenuItem(
            "copy",
            ui::GetIdeString(runtime.get(), s::tab_copy_path, "Copy Path"),
            [runtime, clipboard, u] {
              ui::CopyTextWithFeedback(runtime, clipboard, ui::DisplayPathForUri(u), "file path");
            },
            !tab.is_synthetic
        ));
        entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::explorer_ctx_copy_rel_path, "Copy Relative Path"),
                                   [runtime, clipboard, u] {
                                     ui::CopyTextWithFeedback(runtime, clipboard, ui::RelativePathForUri(runtime, u),
                                                              "relative path");
                                   })
                              .Enabled(!tab.is_synthetic));
        entries.push_back(ui::MakeIdeMenuItem(
            "folder_tree",
            ui::GetIdeString(runtime.get(), s::tab_reveal_explorer, "Reveal in Explorer View"),
            [runtime, u] { runtime->Workbench()->RevealInExplorer(u); },
            has_ws && !tab.is_synthetic
        ));
        if (ui::CanRevealInFileManager(application)) {
          entries.push_back(ui::MakeIdeMenuItem(
              "external_link",
              ui::RevealInFileManagerLabel(runtime.get()),
              [runtime, application, u] { ui::RevealUriInFileManagerWithFeedback(runtime, application, u); },
              !tab.is_synthetic && ui::CanRevealUriInFileManager(application, u)
          ));
        }

        const std::string ext = ExtractExtension(u);
        if (const auto custom = runtime->DocumentViews()->MatchDocument(u, ext);
            custom && custom->descriptor.supports_split) {
          auto wb = runtime->Workbench();
          const auto cur = wb->DocumentViewModeFor(u, DocumentViewMode::Split);
          entries.push_back(MenuSection{});
          entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::tab_view_source, "Source"),
                                     [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Source); })
                                .Checked(cur == DocumentViewMode::Source));
          entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::tab_view_split, "Split Preview"),
                                     [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Split); })
                                .Checked(cur == DocumentViewMode::Split));
          entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::tab_view_preview, "Preview"),
                                     [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Preview); })
                                .Checked(cur == DocumentViewMode::Preview));
        }

        menu.ShowAt(pt, std::move(entries));
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View EditorGroupTabBar(std::shared_ptr<IdeRuntime> runtime, std::string group_selected_tab_id, std::string active_uri,
    bool is_active_group, bool has_multiple_groups, std::vector<View> items,
    std::optional<std::size_t> selected_index = std::nullopt) {
  const std::uint64_t vm_rev = detail::WorkbenchInternal::ObservableViewModeRevision(*runtime->Workbench());
  (void)vm_rev;
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto menu = UseMenu();
  const auto more_anchor = UseViewHandle();
  const auto tab_scroll = UseScrollController();
  const auto tasks = UseTaskScope();
  const auto active_bounds = UseState(std::make_shared<ui::HorizontalTabBounds>()).Get();
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  if (items.empty()) {
    return View{};
  }

  std::vector<View> strip_items = items;
  const std::size_t tab_count = strip_items.size();
  if (selected_index.has_value() && *selected_index < strip_items.size() && !group_selected_tab_id.empty()) {
    strip_items[*selected_index] = std::move(strip_items[*selected_index])
                                       .With(ui::HorizontalTabBoundsTracker{
                                           .target = active_bounds,
                                           .token = group_selected_tab_id,
                                       });
  }
  Lifecycle(
      [tasks, tab_scroll, active_bounds, group_selected_tab_id] {
        if (group_selected_tab_id.empty()) {
          return;
        }
        tasks.Post([tab_scroll, active_bounds, group_selected_tab_id] {
          ui::RevealHorizontalBoundsInScroll(tab_scroll, active_bounds, group_selected_tab_id);
        });
      },
      group_selected_tab_id,
      tab_count
  );

  namespace s = ::huxerui_ide::strings;
  const std::string src_label = ui::UseIdeString(s::tab_view_source, "Source");
  const std::string split_label = ui::UseIdeString(s::tab_view_split, "Split Preview");
  const std::string prev_label = ui::UseIdeString(s::tab_view_preview, "Preview");

  // Show sleek icon-only view mode switcher (Source / Split / Preview) when active document matches a custom viewer.
  View mode_controls;
  if (!active_uri.empty()) {
    const std::string ext = ExtractExtension(active_uri);
    if (const auto custom = runtime->DocumentViews()->MatchDocument(active_uri, ext)) {
      const DocumentViewMode default_mode =
          custom->descriptor.supports_split ? DocumentViewMode::Split : DocumentViewMode::Preview;
      const DocumentViewMode current = runtime->Workbench()->DocumentViewModeFor(active_uri, default_mode);
      auto wb = runtime->Workbench();
      if (custom->descriptor.supports_split) {
        const std::size_t idx =
            current == DocumentViewMode::Source ? 0U : (current == DocumentViewMode::Split ? 1U : 2U);
        mode_controls = ui::IdeIconSegmentGroup(
            {
                {.icon_id = "view_source", .tooltip = src_label, .key = "view-mode-source"},
                {.icon_id = "view_split", .tooltip = split_label, .key = "view-mode-split"},
                {.icon_id = "view_preview", .tooltip = prev_label, .key = "view-mode-preview"},
            },
            idx,
            [wb, active_uri](std::size_t next) {
              wb->SetDocumentViewMode(
                  active_uri,
                  next == 0U ? DocumentViewMode::Source
                             : (next == 1U ? DocumentViewMode::Split : DocumentViewMode::Preview)
              );
            },
            13.5F
        );
      } else if (const auto active_doc = runtime->Documents()->Find(active_uri);
                 !active_doc || !active_doc->is_synthetic) {
        const std::size_t idx = current == DocumentViewMode::Source ? 0U : 1U;
        mode_controls = ui::IdeIconSegmentGroup(
            {
                {.icon_id = "view_source", .tooltip = src_label, .key = "view-mode-source"},
                {.icon_id = "view_preview", .tooltip = prev_label, .key = "view-mode-preview"},
            },
            idx,
            [wb, active_uri](std::size_t next) {
              wb->SetDocumentViewMode(active_uri, next == 0U ? DocumentViewMode::Source : DocumentViewMode::Preview);
            },
            13.5F
        );
      }
    }
  }

  const auto split_icon = ui::ResolveIdeIcon("columns", 14.0F);
  const auto plus_icon = ui::ResolveIdeIcon("plus", 14.0F);
  const auto more_icon = ui::ResolveIdeIcon("ellipsis", 14.0F);
  const std::uint64_t tab_cmd_rev = runtime->Commands()->ObservableRevision();
  (void)tab_cmd_rev;
  const std::string split_right_label = ui::UseIdeString(s::cmd_split_right, "Split Editor Right");
  const std::string new_untitled_label = ui::UseIdeString(s::tab_new_untitled, "New Untitled File");
  const std::string more_actions_label = ui::UseIdeString(s::tab_more_actions, "More Editor Actions");

  View split_btn;
  if (!compact && split_icon && !group_selected_tab_id.empty()) {
    split_btn = IconButton(*split_icon, split_right_label)
                    .With(Tooltip(WithShortcutSuffix(split_right_label,
                                                     runtime->Commands()->ShortcutLabel("ide.editor.splitRight"))))
                    .OnClick([runtime, group_selected_tab_id] {
                      (void)runtime->Workbench()->SplitEditor(EditorSplitDirection::Right, group_selected_tab_id);
                    });
  }

  auto create_draft_in_group = [runtime, group_selected_tab_id] {
    if (!group_selected_tab_id.empty()) {
      (void)runtime->Workbench()->ActivateEditorTab(group_selected_tab_id);
    }
    (void)runtime->Commands()->Execute("ide.file.newDraft");
  };
  View new_btn = plus_icon ? View(IconButton(*plus_icon, new_untitled_label)
                                      .With(Tooltip(WithShortcutSuffix(
                                          new_untitled_label,
                                          runtime->Commands()->ShortcutLabel("ide.file.newDraft"))))
                                      .OnClick(create_draft_in_group))
                           : View(Button("+").OnClick(create_draft_in_group));
  View more_btn;
  if (more_icon) {
    more_btn = IconButton(*more_icon, more_actions_label)
                   .With(more_anchor, Tooltip(more_actions_label))
                   .OnClick([runtime, menu, more_anchor, group_selected_tab_id, active_uri, has_multiple_groups] {
                     namespace s = ::huxerui_ide::strings;
                     std::vector<MenuEntry> entries;
                     if (!group_selected_tab_id.empty()) {
                       entries.push_back(ui::MakeIdeMenuItem(
                           "columns", ui::GetIdeString(runtime.get(), s::cmd_split_right, "Split Editor Right"),
                           [runtime, group_selected_tab_id] {
                             (void)runtime->Workbench()->SplitEditor(EditorSplitDirection::Right,
                                 group_selected_tab_id);
                           }));
                       entries.push_back(ui::MakeIdeMenuItem(
                           "rows", ui::GetIdeString(runtime.get(), s::cmd_split_down, "Split Editor Down"),
                           [runtime, group_selected_tab_id] {
                             (void)runtime->Workbench()->SplitEditor(EditorSplitDirection::Down, group_selected_tab_id);
                           }));
                       if (has_multiple_groups) {
                         entries.push_back(MenuItem(
                             ui::GetIdeString(runtime.get(), s::cmd_join_all_groups, "Join All Editor Groups"),
                             [runtime] { (void)runtime->Workbench()->JoinAllEditorGroups(); }));
                         entries.push_back(MenuItem(
                             ui::GetIdeString(runtime.get(), s::cmd_close_group, "Close Editor Group"),
                             [runtime, group_selected_tab_id] {
                               const auto groups = runtime->Workbench()->EditorGroups();
                               for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                                 if (groups[gi].active_tab.id == group_selected_tab_id) {
                                   detail::RuntimeInternal::RequestCloseEditorGroup(*runtime, gi);
                                   return;
                                 }
                               }
                             }));
                       }
                       entries.push_back(MenuSection{});
                     }
                     entries.push_back(ui::MakeIdeMenuItem("save", ui::GetIdeString(runtime.get(), s::cmd_save_all, "Save All"), [runtime] {
                       (void)runtime->Commands()->Execute("ide.file.saveAll");
                     }));
                     entries.push_back(ui::MakeIdeMenuItem("undo", ui::GetIdeString(runtime.get(), s::cmd_reopen_closed, "Reopen Closed Tab"),
                                                           [runtime, group_selected_tab_id] {
                                                             if (!group_selected_tab_id.empty()) {
                                                               (void)runtime->Workbench()->ActivateEditorTab(
                                                                   group_selected_tab_id);
                                                             }
                                                             (void)runtime->Commands()->Execute("ide.file.reopenClosed");
                                                           },
                                                           runtime->Documents()->CanReopenClosedTab()));
                     entries.push_back(ui::MakeIdeMenuItem("search", ui::GetIdeString(runtime.get(), s::cmd_find_in_file_ellipsis, "Find in File..."), [runtime, group_selected_tab_id] {
                       if (!group_selected_tab_id.empty()) {
                         (void)runtime->Workbench()->ActivateEditorTab(group_selected_tab_id);
                       }
                       (void)runtime->Commands()->Execute("ide.edit.find");
                     }));
                     entries.push_back(ui::MakeIdeMenuItem("wrap", ui::GetIdeString(runtime.get(), s::cmd_toggle_word_wrap, "Toggle Word Wrap"), [runtime] {
                       (void)runtime->Commands()->Execute("ide.view.toggleWordWrap");
                     }));
                     entries.push_back(MenuSection{});
                     entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_others, "Close Other Tabs"), [runtime, group_selected_tab_id, active_uri] {
                       if (!group_selected_tab_id.empty()) {
                         detail::RuntimeInternal::RequestCloseOtherTabs(*runtime, group_selected_tab_id);
                       } else if (!active_uri.empty()) {
                         std::vector<std::string> closing;
                         for (const auto& d : runtime->Documents()->OpenDocuments()) {
                           if (d && d->uri != active_uri && !d->is_pinned) closing.push_back(d->uri);
                         }
                         detail::RuntimeInternal::RequestCloseGuard(*runtime, std::move(closing), [runtime, active_uri] {
                           (void)runtime->Documents()->CloseOthers(active_uri);
                         });
                       }
                     }));
                     entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::cmd_close_saved, "Close Saved Tabs"), [runtime, group_selected_tab_id] {
                       if (!group_selected_tab_id.empty()) {
                         const auto groups = runtime->Workbench()->EditorGroups();
                         for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                           if (groups[gi].active_tab.id == group_selected_tab_id) {
                             (void)detail::WorkbenchInternal::CloseSavedTabsInGroup(*runtime->Workbench(), gi);
                             return;
                           }
                         }
                       } else {
                         (void)runtime->Documents()->CloseSaved();
                       }
                     }));
                     entries.push_back(ui::MakeIdeMenuItem("close", ui::GetIdeString(runtime.get(), s::cmd_close_all, "Close All Tabs"), [runtime] {
                       detail::RuntimeInternal::RequestCloseAllTabs(*runtime);
                     }));
                     menu.Show(more_anchor, std::move(entries));
                   });
  }

  const bool is_attached = wb_style.tab_chrome == IdeTabChrome::AttachedTopAccent;
  const bool is_m3_tabs = wb_style.tab_chrome == IdeTabChrome::MaterialIndicator;
  const float bar_h = is_attached ? 35.0F : 38.0F;
  const Color strip_bg = is_m3_tabs ? pal.editor_bg : pal.chrome_bg;
  (void)is_active_group;

  strip_items.push_back(
      Row {}
          .With(Grow(), Frame{.height = bar_h, .min_width = 24.0F}, MultiTapGesture{.count = 2})
          .On<MultiTapEvents::Recognized>([create_draft_in_group](const MultiTapEvent&) { create_draft_in_group(); })
          .Key("tab-bar-empty-space")
  );

  return Column {
    Row {
      Row {
        ScrollView(
            Row(std::move(strip_items)).With(
                Frame{.height = bar_h},
                Padding(EdgeInsets{
                    .top = 0.0F,
                    .right = is_attached ? 0.0F : 4.0F,
                    .bottom = 0.0F,
                    .left = is_attached ? 0.0F : (is_m3_tabs ? 4.0F : 8.0F),
                }),
                Spacing(is_attached ? 0.0F : (is_m3_tabs ? 2.0F : 4.0F)),
                CrossAlign(CrossAxisAlignment::Center)
            )
        )
            .ScrollAxis(Axis::Horizontal)
            .FillViewport()
            .Controller(tab_scroll)
            .With(Grow(), Frame{.height = bar_h}),
      }.With(Grow(), Frame{.height = bar_h}, CrossAlign(CrossAxisAlignment::Center))
          .On<ViewEvents::ScrollInput>([tab_scroll](const ScrollInputEvent& ev) {
            return ui::HandleHorizontalTabWheel(tab_scroll, ev);
          })
          .OnClick([runtime, group_selected_tab_id] {
            if (!group_selected_tab_id.empty()) {
              (void)runtime->Workbench()->ActivateEditorTab(group_selected_tab_id);
            }
          })
          .On<ViewEvents::ContextMenuRequested>([runtime, menu, group_selected_tab_id](Point pt) {
            namespace s = ::huxerui_ide::strings;
            std::vector<MenuEntry> entries;
            entries.push_back(ui::MakeIdeMenuItem(
                "file_plus", ui::GetIdeString(runtime.get(), s::common_new_file, "New File"),
                [runtime, group_selected_tab_id] {
                  if (!group_selected_tab_id.empty()) {
                    (void)runtime->Workbench()->ActivateEditorTab(group_selected_tab_id);
                  }
                  (void)runtime->Commands()->Execute("ide.file.newDraft");
                }));
            entries.push_back(ui::MakeIdeMenuItem(
                "undo", ui::GetIdeString(runtime.get(), s::cmd_reopen_closed, "Reopen Closed Tab"),
                [runtime, group_selected_tab_id] {
                  if (!group_selected_tab_id.empty()) {
                    (void)runtime->Workbench()->ActivateEditorTab(group_selected_tab_id);
                  }
                  (void)runtime->Commands()->Execute("ide.file.reopenClosed");
                },
                runtime->Documents()->CanReopenClosedTab()));
            entries.push_back(MenuSection{});
            entries.push_back(MenuItem(
                ui::GetIdeString(runtime.get(), s::cmd_close_saved, "Close Saved Tabs"),
                [runtime, group_selected_tab_id] {
                  if (!group_selected_tab_id.empty()) {
                    const auto groups = runtime->Workbench()->EditorGroups();
                    for (std::size_t gi = 0; gi < groups.size(); ++gi) {
                      if (groups[gi].active_tab.id == group_selected_tab_id) {
                        (void)detail::WorkbenchInternal::CloseSavedTabsInGroup(*runtime->Workbench(), gi);
                        return;
                      }
                    }
                  } else {
                    (void)runtime->Documents()->CloseSaved();
                  }
                }));
            entries.push_back(ui::MakeIdeMenuItem(
                "close", ui::GetIdeString(runtime.get(), s::cmd_close_all, "Close All Tabs"),
                [runtime] { detail::RuntimeInternal::RequestCloseAllTabs(*runtime); }));
            menu.ShowAt(pt, std::move(entries));
          }),
      Row {
        std::move(mode_controls),
        std::move(split_btn),
        std::move(new_btn),
        std::move(more_btn),
      }.With(
          Frame{.height = bar_h},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center)
      ),
    }.With(
        Frame{.height = bar_h},
        CrossAlign(CrossAxisAlignment::Center),
        Background{strip_bg}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

// Interactive Breadcrumb Bar (Click Folder -> Sibling Files Menu)

[[huxerui::composable]]
View BreadcrumbSegmentButton(std::shared_ptr<IdeRuntime> runtime, std::string active_uri, BreadcrumbSegment seg,
    std::optional<VectorAsset> file_icon, Color file_tint) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto clipboard = ui::TryUseClipboard();
  const auto application = ui::TryUseApplication();
  auto tasks = UseTaskScope();

  const bool clickable = seg.label != "…";

  View item = Row {
    seg.is_file && file_icon
        ? View(Image(*file_icon).Tint(file_tint).With(Frame{.width = 12.5F, .height = 12.5F}))
        : View{},
    Text(seg.label)
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(seg.is_file ? FontWeight::Medium : FontWeight::Regular),
                         .foreground = (seg.is_file || static_cast<bool>(hovered))
                                           ? theme.colors.on_surface
                                           : theme.colors.on_surface_variant})
        .LineLimit(1),
  }.With(
      anchor,
      Padding(EdgeInsets::Symmetric(5.0F, 1.5F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{clickable && static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(clickable ? PointerCursorKind::Hand : PointerCursorKind::Default)
  );

  if (!clickable) {
    return item;
  }

  return std::move(item)
      .OnClick([runtime, active_uri, seg, menu, anchor, clipboard, application, tasks] {
        if (seg.is_file) {
          namespace s = ::huxerui_ide::strings;
          const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
          std::vector<MenuEntry> entries;
          entries.push_back(ui::MakeIdeMenuItem(
              "copy", ui::GetIdeString(runtime.get(), s::tab_copy_path, "Copy Path"),
              [runtime, clipboard, active_uri] {
                ui::CopyTextWithFeedback(runtime, clipboard, ui::DisplayPathForUri(active_uri), "file path");
              }));
          entries.push_back(MenuItem(ui::GetIdeString(runtime.get(), s::explorer_ctx_copy_rel_path, "Copy Relative Path"),
                                     [runtime, clipboard, active_uri] {
                                       ui::CopyTextWithFeedback(
                                           runtime, clipboard, ui::RelativePathForUri(runtime, active_uri),
                                           "relative path");
                                     }));
          entries.push_back(ui::MakeIdeMenuItem(
              "folder_tree", ui::GetIdeString(runtime.get(), s::tab_reveal_explorer, "Reveal in Explorer View"),
              [runtime, active_uri] { runtime->Workbench()->RevealInExplorer(active_uri); }, has_ws));
          if (ui::CanRevealInFileManager(application)) {
            entries.push_back(ui::MakeIdeMenuItem(
                "external_link",
                ui::RevealInFileManagerLabel(runtime.get()),
                [runtime, application, active_uri] {
                  ui::RevealUriInFileManagerWithFeedback(runtime, application, active_uri);
                },
                ui::CanRevealUriInFileManager(application, active_uri)
            ));
          }
          menu.Show(anchor, std::move(entries));
          return;
        }
        // Populate direct files inside this workspace folder segment from PathIndex.
        const auto all = runtime->Paths()->AllFiles();
        std::vector<MenuEntry> entries;
        const std::string prefix = seg.rel_dir_prefix.empty() ? std::string{} : (seg.rel_dir_prefix + "/");
        std::size_t shown = 0;
        for (const auto& f : all) {
          if (!prefix.empty() && !f.relative_path.starts_with(prefix)) {
            continue;
          }
          const std::string_view tail(f.relative_path.data() + prefix.size(), f.relative_path.size() - prefix.size());
          if (tail.find('/') != std::string_view::npos) {
            continue;
          }
          const std::string target_uri = f.uri;
          entries.push_back(MenuItem(f.file_name, [runtime, tasks, target_uri] {
                              tasks.Launch([runtime, target_uri]() -> Task<void> {
                                (void)co_await runtime->Documents()->OpenUriAsync(target_uri);
                              });
                            }).Checked(target_uri == active_uri));
          if (++shown >= 30) break;
        }
        if (entries.empty()) {
          entries.push_back(MenuItem("No sibling files indexed", [] {}).Enabled(false));
        }
        menu.Show(anchor, std::move(entries));
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

struct BreadcrumbSymbolBadge final {
  const char* glyph;
  Color tint;
};

BreadcrumbSymbolBadge SymbolBadgeForKind(std::uint32_t kind, const ui::IdePalette& pal, const ThemeSpec& theme) {
  switch (kind) {
    case 2: // Module
    case 3: // Namespace
    case 4: // Package
      return {"N", pal.muted_text};
    case 5: // Class
      return {"C", theme.colors.primary};
    case 6: // Method
    case 9: // Constructor
      return {"m", pal.git_added};
    case 7: // Property
    case 8: // Field
      return {"f", pal.git_warning};
    case 10: // Enum
    case 22: // EnumMember
      return {"E", pal.git_warning};
    case 11: // Interface
      return {"I", theme.colors.primary};
    case 12: // Function
      return {"\xC6\x92", pal.git_added};
    case 13: // Variable
    case 14: // Constant
      return {"v", theme.colors.on_surface_variant};
    case 23: // Struct
      return {"S", theme.colors.primary};
    default:
      return {"\xE2\x80\xA2", pal.muted_text};
  }
}

bool RangeContainsPosition(const TextRange& r, const TextPosition& p) noexcept {
  if (p.line < r.start.line || p.line > r.end.line) {
    return false;
  }
  if (p.line == r.start.line && p.column < r.start.column) {
    return false;
  }
  if (p.line == r.end.line && p.column > r.end.column) {
    return false;
  }
  return true;
}

std::vector<std::size_t> BuildActiveSymbolChain(
    const std::vector<sdk::DocumentSymbolEntry>& symbols,
    TextPosition cursor
) {
  std::optional<std::size_t> best_idx;
  std::uint64_t best_span = std::numeric_limits<std::uint64_t>::max();
  for (std::size_t i = 0; i < symbols.size(); ++i) {
    const auto& s = symbols[i];
    if (!RangeContainsPosition(s.range, cursor)) {
      continue;
    }
    const std::uint64_t line_span =
        s.range.end.line >= s.range.start.line ? (s.range.end.line - s.range.start.line) : 0ULL;
    const std::uint64_t col_span =
        (line_span == 0 && s.range.end.column >= s.range.start.column)
            ? (s.range.end.column - s.range.start.column)
            : 0ULL;
    const std::uint64_t span = (line_span << 20U) + col_span;
    if (!best_idx || span <= best_span) {
      best_idx = i;
      best_span = span;
    }
  }
  std::vector<std::size_t> chain;
  if (!best_idx) {
    return chain;
  }
  std::size_t cur = *best_idx;
  for (std::size_t guard = 0; guard < 16U && cur < symbols.size(); ++guard) {
    chain.push_back(cur);
    const std::int32_t parent = symbols[cur].parent_index;
    if (parent < 0 || static_cast<std::size_t>(parent) >= symbols.size() ||
        static_cast<std::size_t>(parent) == cur) {
      break;
    }
    cur = static_cast<std::size_t>(parent);
  }
  std::reverse(chain.begin(), chain.end());
  return chain;
}

[[huxerui::composable]]
View BreadcrumbNavButton(std::shared_ptr<IdeRuntime> runtime, std::string icon_id, std::string command_id,
    std::string tooltip, bool enabled) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto icon = ui::ResolveIdeIcon(icon_id, 12.5F);
  const Color fg = !enabled
                       ? ui::WithAlpha(theme.colors.on_surface_variant, 0.30F)
                       : (static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant);

  View btn = Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
  }.With(
      Frame{.width = 20.0F, .height = 20.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{enabled && static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(enabled ? PointerCursorKind::Hand : PointerCursorKind::Default),
      Tooltip(std::move(tooltip))
  );

  if (!enabled) {
    return btn;
  }
  return std::move(btn)
      .OnClick([runtime, command_id] { (void)runtime->Commands()->Execute(command_id); })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View BreadcrumbSymbolButton(std::shared_ptr<IdeRuntime> runtime, std::string active_uri,
    std::shared_ptr<const std::vector<sdk::DocumentSymbolEntry>> all_symbols, std::size_t sym_index) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  auto tasks = UseTaskScope();

  if (!all_symbols || sym_index >= all_symbols->size()) {
    return View{};
  }
  const auto& sym = (*all_symbols)[sym_index];
  const auto badge = SymbolBadgeForKind(sym.kind, pal, theme);

  return Row {
    Text(badge.glyph)
        .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Bold), .foreground = badge.tint})
        .LineLimit(1),
    Text(sym.name)
        .Style(TextStyle{.font = Font::System(11.5F),
                         .foreground = static_cast<bool>(hovered) ? theme.colors.on_surface
                                                                  : theme.colors.on_surface_variant})
        .LineLimit(1),
  }.With(
      anchor,
      Padding(EdgeInsets::Symmetric(5.0F, 1.5F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick([runtime, active_uri, all_symbols, sym_index, menu, anchor, tasks] {
        const std::int32_t target_parent = (*all_symbols)[sym_index].parent_index;
        std::vector<MenuEntry> entries;
        std::size_t shown = 0;
        for (std::size_t i = 0; i < all_symbols->size(); ++i) {
          const auto& candidate = (*all_symbols)[i];
          if (candidate.parent_index != target_parent) {
            continue;
          }
          const TextPosition target_pos = candidate.selection_range.start;
          entries.push_back(MenuItem(candidate.name, [runtime, tasks, active_uri, target_pos] {
                              tasks.Launch([runtime, active_uri, target_pos]() -> Task<void> {
                                (void)co_await runtime->OpenFileAtPositionAsync(active_uri, target_pos);
                              });
                            }).Checked(i == sym_index));
          if (++shown >= 40U) {
            break;
          }
        }
        if (!entries.empty()) {
          menu.Show(anchor, std::move(entries));
        }
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View EditorBreadcrumbBar(std::shared_ptr<IdeRuntime> runtime, std::string active_uri) {
  const std::uint64_t settings_rev = runtime->Settings()->ObservableRevision();
  (void)settings_rev;
  const auto wb = runtime->Workbench();
  const auto doc = runtime->Documents()->Find(active_uri);
  const bool show_breadcrumbs = runtime->Settings()->GetBool("workbench.showBreadcrumbs", true);
  if (!doc || !show_breadcrumbs || doc->is_synthetic) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto tasks = UseTaskScope();

  const std::uint64_t nav_rev = detail::WorkbenchInternal::ObservableNavigationRevision(*wb);
  (void)nav_rev;
  const bool can_back = wb->CanNavigateBack();
  const bool can_forward = wb->CanNavigateForward();

  const std::uint64_t git_diff_rev = detail::WorkbenchInternal::ObservableGitDiffRevision(*wb);
  (void)git_diff_rev;
  const auto git_stats = detail::WorkbenchInternal::GetEditorGitDiffStats(*wb, active_uri);

  auto cached_symbols = UseState<std::shared_ptr<const std::vector<sdk::DocumentSymbolEntry>>>(nullptr);
  const std::uint64_t doc_ver = doc->version;
  const std::string sym_key = active_uri + "#" + std::to_string(doc_ver);
  Lifecycle([runtime, tasks, active_uri, cached_symbols]() -> std::function<void()> {
    if (active_uri.empty()) {
      cached_symbols = nullptr;
      return [] {};
    }
    auto req = tasks.Launch([runtime, active_uri, cached_symbols]() -> Task<void> {
      auto syms = co_await runtime->Languages()->DocumentSymbolsAsync(active_uri);
      if (syms.empty()) {
        cached_symbols = nullptr;
      } else {
        cached_symbols = std::make_shared<const std::vector<sdk::DocumentSymbolEntry>>(std::move(syms));
      }
    });
    return [req] { req.Cancel(); };
  }, sym_key);

  const TextPosition active_cursor = detail::WorkbenchInternal::ObservableActiveCursor(*wb);
  const auto sym_ptr = cached_symbols.Get();
  const std::vector<std::size_t> sym_chain =
      (sym_ptr && runtime->Documents()->ActiveUri() == active_uri)
          ? BuildActiveSymbolChain(*sym_ptr, active_cursor)
          : std::vector<std::size_t>{};

  const auto segments = BuildBreadcrumbSegments(runtime, doc);
  const auto chev = ui::ResolveIdeIcon("chevron_right", 11.0F);
  const auto file_icon = ui::ResolveFileIcon(doc->display_name, false, false, 12.5F);
  const Color file_tint = ui::ResolveFileIconTint(doc->display_name, false, pal, theme.colors);

  std::vector<View> crumbs;
  crumbs.push_back(BreadcrumbNavButton(runtime, "arrow_left", "ide.nav.back",
      ui::UseIdeString(::huxerui_ide::strings::breadcrumb_nav_back_tooltip, "Navigate Back"), can_back));
  crumbs.push_back(BreadcrumbNavButton(runtime, "arrow_right", "ide.nav.forward",
      ui::UseIdeString(::huxerui_ide::strings::breadcrumb_nav_forward_tooltip, "Navigate Forward"), can_forward));
  crumbs.push_back(Column {}.With(Frame{.width = 1.0F, .height = 12.0F}, Background{pal.hairline}));

  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i > 0) {
      crumbs.push_back(chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                            : View(Text("/").Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})));
    }
    crumbs.push_back(BreadcrumbSegmentButton(runtime, active_uri, segments[i], file_icon, file_tint)
                         .Key("crumb-" + std::to_string(i) + "-" + segments[i].label));
  }

  for (std::size_t ci = 0; ci < sym_chain.size(); ++ci) {
    crumbs.push_back(chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                          : View(Text(">").Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})));
    crumbs.push_back(BreadcrumbSymbolButton(runtime, active_uri, sym_ptr, sym_chain[ci])
                         .Key("symcrumb-" + std::to_string(ci) + "-" + std::to_string(sym_chain[ci])));
  }

  View git_diff_pill;
  if (git_stats.hunk_count > 0U || git_stats.inline_diff_active) {
    const auto diff_icon = ui::ResolveIdeIcon("diff", 11.5F);
    const Color pill_bg = git_stats.inline_diff_active
                              ? ui::WithAlpha(theme.colors.primary, dark ? 0.22F : 0.13F)
                              : pal.hover_bg;
    const Color icon_tint = git_stats.inline_diff_active ? theme.colors.primary : pal.muted_text;
    git_diff_pill = Row {
      diff_icon ? View(Image(*diff_icon).Tint(icon_tint).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
      git_stats.added_lines > 0U
          ? View(Text("+" + std::to_string(git_stats.added_lines))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Medium),
                                      .foreground = pal.git_added})
                     .LineLimit(1))
          : View{},
      git_stats.deleted_lines > 0U
          ? View(Text("-" + std::to_string(git_stats.deleted_lines))
                     .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Medium),
                                      .foreground = pal.git_deleted})
                     .LineLimit(1))
          : View{},
      git_stats.inline_diff_active && git_stats.added_lines == 0U && git_stats.deleted_lines == 0U
          ? View(Text(ui::UseIdeString(::huxerui_ide::strings::breadcrumb_inline_diff_active, "Inline Diff"))
                     .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                      .foreground = theme.colors.primary})
                     .LineLimit(1))
          : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(6.0F, 1.5F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pill_bg},
        Border(git_stats.inline_diff_active ? ui::WithAlpha(theme.colors.primary, 0.35F) : Color::Transparent(), 1.0F),
        CornerRadius(4.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(ui::UseIdeString(::huxerui_ide::strings::breadcrumb_inline_diff_tooltip, "Toggle Inline Git Diff"))
    ).OnClick([runtime] { (void)runtime->Commands()->Execute("ide.git.toggleInlineDiff"); })
     .Key("breadcrumb-git-diff-pill");
  }

  return Column {
    Row {
      Row(std::move(crumbs)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center), Grow()),
      std::move(git_diff_pill),
      doc->is_read_only
          ? View(Text("Read-Only")
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = theme.colors.on_surface_variant})
                     .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                           Background{pal.hover_bg},
                           CornerRadius(3.0F)))
          : View{},
    }.With(
        Frame{.height = 24.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.editor_bg}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View ActiveDebugSessionBar(std::shared_ptr<IdeRuntime> runtime) {
  const DebugServiceSnapshot snap = runtime->Debug()->ObservableSnapshot();
  if (snap.status == DebugSessionStatus::Idle) {
    return View{};
  }

  // Avoid duplicating stepping controls when the docked Debug panel is already visible on screen.
  const auto wb = runtime->Workbench();
  (void)static_cast<std::uint64_t>(detail::WorkbenchInternal::ObservableLayoutRevision(*wb));
  const PanelZone debug_zone = wb->EffectiveZone("ide.debug");
  const auto vp = UseViewportClass();
  bool debug_panel_visible = false;
  if (vp == ViewportClass::Compact) {
    if (debug_zone == PanelZone::Bottom) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableCompactBottomSheetOpen(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveBottomPanel(*wb)) == "ide.debug");
    } else if (debug_zone == PanelZone::Left) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableCompactDrawerOpen(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveLeftPanel(*wb)) == "ide.debug");
    } else if (debug_zone == PanelZone::Right) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableCompactDrawerOpen(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveRightPanel(*wb)) == "ide.debug");
    }
  } else {
    if (debug_zone == PanelZone::Bottom) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableBottomVisible(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveBottomPanel(*wb)) == "ide.debug");
    } else if (debug_zone == PanelZone::Left) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableLeftVisible(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveLeftPanel(*wb)) == "ide.debug");
    } else if (debug_zone == PanelZone::Right) {
      debug_panel_visible = static_cast<bool>(detail::WorkbenchInternal::ObservableRightVisible(*wb)) &&
                            (static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveRightPanel(*wb)) == "ide.debug");
    }
  }
  if (debug_panel_visible) {
    return View{};
  }

  const std::uint64_t dbg_cmd_rev = runtime->Commands()->ObservableRevision();
  (void)dbg_cmd_rev;
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::UseIdePalette(theme);

  const bool running = (snap.status == DebugSessionStatus::Running);
  const bool paused = (snap.status == DebugSessionStatus::Paused);
  const auto play_icon = ui::ResolveIdeIcon("play", 12.5F);
  const auto pause_icon = ui::ResolveIdeIcon("pause", 12.5F);
  const auto over_icon = ui::ResolveIdeIcon("debug_step_over", 13.5F);
  const auto into_icon = ui::ResolveIdeIcon("debug_step_into", 13.5F);
  const auto out_icon = ui::ResolveIdeIcon("debug_step_out", 13.5F);
  const auto restart_icon = ui::ResolveIdeIcon("refresh", 12.5F);
  const auto stop_icon = ui::ResolveIdeIcon("stop", 11.5F);
  const auto bug_icon = ui::ResolveIdeIcon("bug", 12.5F);

  Color accent = theme.colors.primary;
  std::string label = "Starting...";
  if (snap.status == DebugSessionStatus::Building) {
    label = "Building...";
  } else if (running) {
    accent = pal.git_added;
    label = "Running";
  } else if (paused) {
    accent = pal.git_warning;
    label = snap.stop_reason.empty() ? "Paused" : ("Paused · " + snap.stop_reason);
  } else if (snap.status == DebugSessionStatus::Terminating) {
    accent = pal.git_deleted;
    label = "Stopping...";
  }

  return Column {
    Row {
      Row {
        Column {}.With(Frame{.width = 6.0F, .height = 6.0F}, Background{accent}, CornerRadius(3.0F)),
        Text(snap.session_title.empty() ? label : (snap.session_title + " · " + label))
            .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      Spacer().With(Grow()),
      !running
          ? (play_icon
                 ? View(IconButton(*play_icon, "Continue")
                            .With(Enabled(paused),
                                  Foreground(paused ? pal.git_added : pal.muted_text),
                                  Tooltip(WithShortcutSuffix("Continue",
                                                             runtime->Commands()->ShortcutLabel("ide.debug.start"))))
                            .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.start"); })
                            .Key("debug-bar-continue"))
                 : View{})
          : (pause_icon
                 ? View(IconButton(*pause_icon, "Pause")
                            .With(Foreground(pal.git_warning),
                                  Tooltip(WithShortcutSuffix("Pause",
                                                             runtime->Commands()->ShortcutLabel("ide.debug.pause"))))
                            .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.pause"); })
                            .Key("debug-bar-pause"))
                 : View{}),
      over_icon
          ? View(IconButton(*over_icon, "Step Over")
                     .With(Enabled(paused),
                           Foreground(paused ? theme.colors.primary : pal.muted_text),
                           Tooltip(WithShortcutSuffix("Step Over",
                                                      runtime->Commands()->ShortcutLabel("ide.debug.stepOver"))))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOver"); })
                     .Key("debug-bar-step-over"))
          : View{},
      into_icon
          ? View(IconButton(*into_icon, "Step Into")
                     .With(Enabled(paused),
                           Foreground(paused ? theme.colors.primary : pal.muted_text),
                           Tooltip(WithShortcutSuffix("Step Into",
                                                      runtime->Commands()->ShortcutLabel("ide.debug.stepInto"))))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepInto"); })
                     .Key("debug-bar-step-into"))
          : View{},
      out_icon
          ? View(IconButton(*out_icon, "Step Out")
                     .With(Enabled(paused),
                           Foreground(paused ? theme.colors.primary : pal.muted_text),
                           Tooltip(WithShortcutSuffix("Step Out",
                                                      runtime->Commands()->ShortcutLabel("ide.debug.stepOut"))))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stepOut"); })
                     .Key("debug-bar-step-out"))
          : View{},
      restart_icon
          ? View(IconButton(*restart_icon, "Restart")
                     .With(Foreground(pal.git_added),
                           Tooltip(WithShortcutSuffix("Restart Debugging",
                                                      runtime->Commands()->ShortcutLabel("ide.debug.restart"))))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.restart"); })
                     .Key("debug-bar-restart"))
          : View{},
      stop_icon
          ? View(IconButton(*stop_icon, "Stop")
                     .With(Foreground(pal.git_deleted),
                           Tooltip(WithShortcutSuffix("Stop Debugging",
                                                      runtime->Commands()->ShortcutLabel("ide.debug.stop"))))
                     .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.debug.stop"); })
                     .Key("debug-bar-stop"))
          : View{},
      bug_icon
          ? View(IconButton(*bug_icon, "Show Debug Panel")
                     .With(Tooltip("Show Debug Panel"))
                     .OnClick([runtime] { runtime->Workbench()->ShowPanel("ide.debug", false); })
                     .Key("debug-bar-panel"))
          : View{},
    }.With(
        Frame{.height = 30.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(3.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{ui::WithAlpha(accent, dark ? 0.12F : 0.08F)}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("editor-debug-session-bar");
}

/// Dedicated split container isolating resize-ratio state from the breadcrumb bar
/// while wrapping each pane cleanly so inner view keys are preserved.
[[huxerui::composable]]
View SplitDocumentViewBody(std::shared_ptr<IdeRuntime> runtime, std::string tab_id, std::string uri,
    bool is_active_group, DocumentViewFactory custom_factory) {
  auto split_ratio = UseState(0.5F);
  const float ratio = std::clamp(static_cast<float>(split_ratio), 0.15F, 0.85F);

  return SplitLayout {
    Column {
      ui::IdeCodeEditorSurface(runtime, uri, tab_id, is_active_group).Key("src-" + tab_id + "-" + uri),
    }
        .With(Frame{.min_width = 160.0F}, Grow(ratio), CrossAlign(CrossAxisAlignment::Stretch))
        .Key("split-doc-src-" + tab_id),
    Column {
      custom_factory(runtime, uri).Key("preview-" + tab_id + "-" + uri),
    }
        .With(Frame{.min_width = 160.0F}, Grow(1.0F - ratio), CrossAlign(CrossAxisAlignment::Stretch))
        .Key("split-doc-preview-" + tab_id),
  }
      .Orientation(Axis::Horizontal)
      .ShowSeparators(true)
      .OnChanged([split_ratio](const std::vector<SplitChange>& changes) {
        float w0 = -1.0F;
        float w1 = -1.0F;
        for (const auto& ch : changes) {
          const float proposed =
              ch.grow.factor > 0.0F ? ch.grow.factor
                                    : (ch.frame.width.has_value() && *ch.frame.width > 0.0F ? *ch.frame.width : -1.0F);
          if (ch.index == 0U && proposed > 0.0F) {
            w0 = proposed;
          } else if (ch.index == 1U && proposed > 0.0F) {
            w1 = proposed;
          }
        }
        if (w0 > 0.0F && w1 > 0.0F) {
          const float next = std::clamp(w0 / (w0 + w1), 0.15F, 0.85F);
          if (std::abs(next - static_cast<float>(split_ratio)) >= 0.0005F) {
            split_ratio = next;
          }
        }
      })
      .With(Grow())
      .Key("split-doc-layout-" + tab_id);
}

[[huxerui::composable]]
View EditorGroupPaneBody(std::shared_ptr<IdeRuntime> runtime, std::string tab_id, std::string uri,
    bool is_active_group) {
  const std::uint64_t vm_rev = detail::WorkbenchInternal::ObservableViewModeRevision(*runtime->Workbench());
  (void)vm_rev;
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);

  View body;
  if (uri.empty()) {
    body = WelcomeSurface(runtime);
  } else {
    const std::string ext = ExtractExtension(uri);
    const auto custom = runtime->DocumentViews()->MatchDocument(uri, ext);
    if (custom && custom->factory) {
      const DocumentViewMode default_mode =
          custom->descriptor.supports_split ? DocumentViewMode::Split : DocumentViewMode::Preview;
      const DocumentViewMode mode = runtime->Workbench()->DocumentViewModeFor(uri, default_mode);
      if (mode == DocumentViewMode::Preview) {
        body = custom->factory(runtime, uri).Key("preview-" + tab_id + "-" + uri);
      } else if (mode == DocumentViewMode::Split && custom->descriptor.supports_split) {
        body = SplitDocumentViewBody(runtime, tab_id, uri, is_active_group, custom->factory);
      } else {
        body = ui::IdeCodeEditorSurface(runtime, uri, tab_id, is_active_group).Key("src-" + tab_id + "-" + uri);
      }
    } else {
      body = ui::IdeCodeEditorSurface(runtime, uri, tab_id, is_active_group).Key("src-" + tab_id + "-" + uri);
    }
  }

  return Column {
    uri.empty() ? View{} : EditorBreadcrumbBar(runtime, uri),
    std::move(body),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg})
      .On<ViewEvents::PointerIntercept>([runtime, tab_id](const PointerEvent& ev) {
        if (ev.type == PointerEventType::Down && !tab_id.empty() &&
            runtime->Workbench()->ActiveEditorTabId() != tab_id) {
          (void)runtime->Workbench()->ActivateEditorTab(tab_id);
        }
        return false;
      });
}

[[huxerui::composable]]
View CenterEditorRegion(std::shared_ptr<IdeRuntime> runtime, bool floating_island = false) {
  const auto tabs = static_cast<std::vector<DocumentTabSummary>>(runtime->Documents()->ObservableTabs());
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const auto wb = runtime->Workbench();
  const std::uint64_t editor_layout_rev = detail::WorkbenchInternal::ObservableEditorLayoutRevision(*wb);
  const std::uint64_t vm_rev = detail::WorkbenchInternal::ObservableViewModeRevision(*wb);
  (void)editor_layout_rev;
  (void)vm_rev;
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  auto tasks = UseTaskScope();
  auto explorer_drop_hover = UseState(false);

  std::map<std::string, DocumentTabSummary, std::less<>> tab_by_uri;
  for (const auto& t : tabs) {
    tab_by_uri.emplace(t.uri, t);
  }

  const DockTree tree = detail::WorkbenchInternal::EditorLayoutTree(*wb);
  const std::string active_tab_id = wb->ActiveEditorTabId();
  const auto groups = wb->EditorGroups();

  View center_content;
  if (tree.Empty() || groups.empty()) {
    center_content = Column {
      ActiveDebugSessionBar(runtime),
      WelcomeSurface(runtime),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else if (compact) {
    // On Compact mobile viewports, keep a single uncluttered tab strip for the focused group.
    const std::size_t active_g = std::min(wb->ActiveEditorGroupIndex().value_or(0U), groups.size() - 1);
    const auto& grp = groups[active_g];
    std::vector<View> compact_tabs;
    compact_tabs.reserve(grp.tabs.size());
    std::optional<std::size_t> compact_selected_idx;
    for (std::size_t ti = 0; ti < grp.tabs.size(); ++ti) {
      const auto& t = grp.tabs[ti];
      if (t.id == grp.active_tab.id) {
        compact_selected_idx = ti;
      }
      DocumentTabSummary summary;
      if (const auto it = tab_by_uri.find(t.uri); it != tab_by_uri.end()) {
        summary = it->second;
      } else {
        summary.uri = t.uri;
        summary.display_name = ui::DisplayPathForUri(t.uri);
      }
      compact_tabs.push_back(
          EditorTabItem(runtime, std::move(summary), t.id, t.id == grp.active_tab.id, true, false)
              .Key("editor-tab-" + t.id)
      );
    }
    const std::string shown_uri = !grp.active_tab.uri.empty() ? grp.active_tab.uri : active_uri;
    center_content = Column {
      EditorGroupTabBar(runtime, grp.active_tab.id, shown_uri, true, false, std::move(compact_tabs),
                        compact_selected_idx),
      ActiveDebugSessionBar(runtime),
      EditorGroupPaneBody(runtime, grp.active_tab.id, shown_uri, true).Key("dock-pane-" + grp.active_tab.id),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    const bool has_multiple_groups = groups.size() > 1U;
    std::vector<DockItem> dock_items;
    for (const auto& grp : groups) {
      for (const auto& t : grp.tabs) {
        const auto it = tab_by_uri.find(t.uri);
        const bool is_pinned = (it != tab_by_uri.end() && it->second.is_pinned);
        std::string safe_title = (it != tab_by_uri.end() && !it->second.display_name.empty())
                                     ? it->second.display_name
                                     : std::string{};
        if (safe_title.empty() && it != tab_by_uri.end() && it->second.is_synthetic) {
          if (const auto custom_view = runtime->DocumentViews()->MatchDocument(
                  it->second.uri, ExtractExtension(it->second.uri))) {
            safe_title = ui::UseIdeText(custom_view->descriptor.title);
          }
        }
        if (safe_title.empty()) {
          safe_title = "Untitled";
        }
        const bool is_selected_in_group = (t.id == grp.active_tab.id);
        View item_view = is_selected_in_group
                             ? EditorGroupPaneBody(runtime, t.id, t.uri, grp.is_active).Key("dock-pane-" + t.id)
                             : View(Column {}.With(Grow()));
        dock_items.push_back(DockItem(t.id, std::move(safe_title), std::move(item_view)).Closable(!is_pinned));
      }
    }

    View dock_view =
        DockLayout(std::move(dock_items), tree)
            .ShowSeparators(true)
            .TabBar([runtime, wb, tab_by_uri = std::move(tab_by_uri), active_tab_id,
                     has_multiple_groups](const DockTabBarContext& ctx) -> View {
              const auto items = ctx.Items();
              if (items.empty()) {
                return View{};
              }
              const std::string selected_id(ctx.Selected());
              bool group_is_active = false;
              for (const auto& item : items) {
                if (item.id == active_tab_id) {
                  group_is_active = true;
                  break;
                }
              }
              const std::string selected_uri = wb->EditorTabUri(selected_id);
              std::vector<View> bound_tabs;
              bound_tabs.reserve(items.size());
              std::optional<std::size_t> selected_idx;
              for (std::size_t i = 0; i < items.size(); ++i) {
                const auto& item = items[i];
                const std::string tid(item.id);
                if (tid == selected_id) {
                  selected_idx = i;
                }
                const std::string uri = wb->EditorTabUri(tid);
                DocumentTabSummary summary;
                if (const auto it = tab_by_uri.find(uri); it != tab_by_uri.end()) {
                  summary = it->second;
                } else {
                  summary.uri = uri;
                  summary.display_name = std::string(item.title);
                }
                View tab_view = EditorTabItem(runtime, std::move(summary), tid, tid == selected_id, group_is_active,
                                    has_multiple_groups);
                bound_tabs.push_back(
                    ctx.BindTabDrop(item.id, ctx.BindTabDrag(item.id, std::move(tab_view))).Key("editor-tab-" + tid)
                );
              }
              return EditorGroupTabBar(runtime, selected_id, selected_uri, group_is_active, has_multiple_groups,
                  std::move(bound_tabs), selected_idx);
            })
            .OnChanged([wb](DockTree proposed) {
              (void)detail::WorkbenchInternal::ApplyEditorDockTree(*wb, std::move(proposed));
            })
            .With(Grow());

    center_content = Column {
      ActiveDebugSessionBar(runtime),
      std::move(dock_view),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  }

  View region = Column {
    std::move(center_content),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.editor_bg},
      FileDropTarget::Accepts({.entry_type = std::nullopt}),
      DropTarget::Accepts<ui::ExplorerDragPayload>([](const ui::ExplorerDragPayload& p) {
        return !p.uri.empty() && !p.is_directory;
      })
  ).On<FileDropEvents::Dropped>([runtime, tasks](const std::vector<FileReference>& files, const ExternalDropEvent&) {
    tasks.Launch([runtime, dropped = files]() mutable -> Task<void> {
      co_await runtime->OpenFileReferencesAsync(std::move(dropped));
    });
  }).On<DropEvents<ui::ExplorerDragPayload>::Entered>(
      [explorer_drop_hover](const ui::ExplorerDragPayload&, const DropEvent&) { explorer_drop_hover = true; })
   .On<DropEvents<ui::ExplorerDragPayload>::Exited>(
      [explorer_drop_hover](const ui::ExplorerDragPayload&, const DropEvent&) { explorer_drop_hover = false; })
   .On<DropEvents<ui::ExplorerDragPayload>::Dropped>(
      [runtime, tasks, explorer_drop_hover](const ui::ExplorerDragPayload& payload, const DropEvent&) {
        explorer_drop_hover = false;
        if (payload.uri.empty() || payload.is_directory) {
          return;
        }
        tasks.Launch([runtime, uri = payload.uri]() -> Task<void> {
          (void)co_await runtime->Documents()->OpenUriAsync(uri);
        });
      });

  if (static_cast<bool>(explorer_drop_hover)) {
    region = std::move(region).With(ui::IdeCardOutline{
        .color = theme.colors.primary,
        .width = 1.5F,
        .radius = floating_island ? wb_style.panel_corner_radius : 0.0F,
    });
  }

  if (floating_island && wb_style.panel_corner_radius > 0.0F) {
    region = std::move(region).With(
        CornerRadius(wb_style.panel_corner_radius),
        ClipChildren()
    );
    if (wb_style.control_chrome != IdeControlChrome::MaterialTonal) {
      region = std::move(region).With(ui::IdeCardOutline{
          .color = pal.hairline,
          .width = 1.0F,
          .radius = wb_style.panel_corner_radius,
      });
    }
    if (wb_style.panel_shadow.has_value()) {
      region = std::move(region).With(*wb_style.panel_shadow);
    }
  }
  return region;
}

// Keyboard-Driven Spotlight Overlays: Quick Open, Command Palette, Go to Line

ThemeDefinition BuildChromelessOverlayFieldTheme(const ThemeSpec& theme, TextFieldStyle field) {
  field.variant = TextFieldVariant::Outlined;
  field.label_placement = TextFieldLabelPlacement::Hidden;
  field.outlined.background = Color::Transparent();
  field.outlined.border = Color::Transparent();
  field.outlined.hovered_border = Color::Transparent();
  field.outlined.focused_border = Color::Transparent();
  field.outlined.disabled_border = Color::Transparent();
  field.outlined.focused_shadow = std::nullopt;
  field.outlined.corner_radii = CornerRadii{0.0F};
  field.outlined.minimum_height = 28.0F;
  field.border_width = 0.0F;
  field.focused_border_width = 0.0F;
  field.padding = EdgeInsets::Symmetric(2.0F, 4.0F);
  field.text_style = TextStyle{.font = Font::System(13.5F), .foreground = theme.colors.on_surface};
  field.placeholder_style = TextStyle{.font = Font::System(13.5F),
                                      .foreground = ui::WithAlpha(theme.colors.on_surface_variant, 0.72F)};
  ThemeDefinition def;
  def.Set(std::move(field));
  return def;
}

[[huxerui::composable]]
View PaletteRowItem(std::string primary, std::string secondary, std::optional<VectorAsset> icon, Color icon_tint,
    std::string shortcut, bool selected, std::function<void()> on_click, std::function<void()> on_hover) {
  const auto hovered = UseState(false);
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool lit = selected || static_cast<bool>(hovered);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color sel_bg = is_m3 ? theme.colors.secondary_container : pal.active_bg;
  const Color fg = (selected && is_m3) ? theme.colors.on_secondary_container : theme.colors.on_surface;

  return Row {
    is_m3
        ? View{}
        : View(Column {}.With(
              Frame{.width = 2.0F, .height = 18.0F},
              Background{selected ? theme.colors.primary : Color::Transparent()},
              CornerRadius(1.0F)
          )),
    icon ? View(Image(*icon).Tint((selected && is_m3) ? fg : icon_tint).With(Frame{.width = 14.0F, .height = 14.0F}))
         : View{},
    Text(std::move(primary))
        .Style(TextStyle{.font = Font::System(12.5F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = fg})
        .LineLimit(1),
    secondary.empty()
        ? Spacer().With(Grow())
        : View(Text(std::move(secondary))
                   .Style(TextStyle{.font = Font::System(11.5F), .foreground = (selected && is_m3) ? fg : pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    shortcut.empty() ? View{} : ShortcutKeycap(std::move(shortcut)),
  }.With(
      Frame{.height = is_m3 ? 32.0F : 30.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 0.0F, .left = is_m3 ? 12.0F : 6.0F}),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{selected ? sel_bg : (lit ? pal.hover_bg : Color::Transparent())},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 4.0F : 5.0F)),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered, on_hover = std::move(on_hover)](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
          if (on_hover) on_hover();
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

std::optional<int> ScoreFuzzyMatch(std::string_view needle_lower, std::string_view haystack) {
  if (needle_lower.empty()) {
    return 0;
  }
  if (haystack.empty() || needle_lower.size() > haystack.size()) {
    return std::nullopt;
  }
  auto is_sep = [](char c) noexcept {
    return c == ' ' || c == ':' || c == '.' || c == '/' || c == '\\' || c == '_' || c == '-' || c == '(';
  };
  const std::string h_lower = LowerAscii(haystack);
  if (h_lower == needle_lower) {
    return 10000;
  }
  if (h_lower.starts_with(needle_lower)) {
    return 6000 - static_cast<int>(haystack.size() - needle_lower.size());
  }
  if (const std::size_t sub = h_lower.find(needle_lower); sub != std::string::npos) {
    const bool boundary = (sub == 0U) || is_sep(haystack[sub - 1U]) ||
                          (haystack[sub] >= 'A' && haystack[sub] <= 'Z');
    return (boundary ? 4200 : 2800) - static_cast<int>(sub * 4U) -
           static_cast<int>(haystack.size() - needle_lower.size());
  }

  std::size_t qi = 0;
  int score = 1200;
  int consecutive = 0;
  std::size_t last_match = std::string::npos;
  for (std::size_t hi = 0; hi < haystack.size() && qi < needle_lower.size(); ++hi) {
    if (h_lower[hi] == needle_lower[qi]) {
      const bool boundary = (hi == 0U) || is_sep(haystack[hi - 1U]) ||
                            (haystack[hi] >= 'A' && haystack[hi] <= 'Z' &&
                             (hi == 0U || !(haystack[hi - 1U] >= 'A' && haystack[hi - 1U] <= 'Z')));
      if (boundary) {
        score += 40;
      }
      if (last_match != std::string::npos && hi == last_match + 1U) {
        ++consecutive;
        score += 20 + consecutive * 8;
      } else {
        consecutive = 0;
        if (last_match != std::string::npos) {
          score -= static_cast<int>(std::min<std::size_t>(hi - last_match - 1U, 20U) * 3U);
        }
      }
      last_match = hi;
      ++qi;
    }
  }
  if (qi != needle_lower.size()) {
    return std::nullopt;
  }
  score -= static_cast<int>(haystack.size() - needle_lower.size());
  return score;
}

void EnsurePaletteRowVisible(const ScrollController& ctrl, std::size_t index, float row_height,
    float vertical_padding = 6.0F, float spacing = 1.0F) {
  const ScrollMetrics m = ctrl.Metrics();
  if (m.viewport_extent <= 0.0F) {
    return;
  }
  const float stride = row_height + spacing;
  const float item_top = vertical_padding + static_cast<float>(index) * stride;
  const float item_bottom = item_top + row_height;
  if (item_top < m.offset) {
    (void)ctrl.ScrollTo(std::max(0.0F, item_top - vertical_padding));
  } else if (item_bottom > m.offset + m.viewport_extent) {
    (void)ctrl.ScrollTo(std::max(0.0F, item_bottom - m.viewport_extent + vertical_padding));
  }
}

[[huxerui::composable]]
View QuickOpenOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const bool visible = detail::WorkbenchInternal::ObservableQuickOpenVisible(*wb);
  if (!visible) {
    return View{};
  }
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float row_h = is_m3 ? 32.0F : 30.0F;
  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto list_scroll = UseScrollController();
  auto focus = UseViewHandle();
  auto tasks = UseTaskScope();
  Lifecycle([focus] { focus.RequestFocus(); });

  const std::string raw_query = query->text;
  std::string query_text = raw_query;
  std::optional<std::uint32_t> target_line_zero_based;
  if (const std::size_t colon = raw_query.rfind(':'); colon != std::string::npos && colon > 0 &&
      colon + 1 < raw_query.size()) {
    bool all_digits = true;
    for (std::size_t k = colon + 1; k < raw_query.size(); ++k) {
      if (raw_query[k] < '0' || raw_query[k] > '9') {
        all_digits = false;
        break;
      }
    }
    if (all_digits) {
      const long parsed = std::strtol(raw_query.c_str() + colon + 1, nullptr, 10);
      if (parsed > 0) {
        target_line_zero_based = static_cast<std::uint32_t>(parsed - 1);
      }
      query_text = raw_query.substr(0, colon);
    }
  }
  const auto matches = runtime->Paths()->Search(query_text, 50);
  const std::size_t count = matches.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  Lifecycle(
      [list_scroll, active_idx, count, row_h] {
        if (count > 0U) {
          EnsurePaletteRowVisible(list_scroll, active_idx, row_h);
        }
      },
      active_idx,
      count
  );

  auto open_selected = [runtime, wb, tasks, matches, active_idx, target_line_zero_based] {
    if (matches.empty() || active_idx >= matches.size()) {
      return;
    }
    const std::string uri = matches[active_idx].entry.uri;
    wb->SetQuickOpenVisible(false);
    tasks.Launch([runtime, uri, target_line_zero_based]() -> Task<void> {
      if (target_line_zero_based) {
        (void)co_await runtime->OpenFileAtPositionAsync(uri, TextPosition{*target_line_zero_based, 0U});
      } else {
        (void)co_await runtime->Documents()->OpenUriAsync(uri);
      }
    });
  };

  std::vector<View> rows;
  rows.reserve(matches.size());
  for (std::size_t i = 0; i < matches.size(); ++i) {
    const auto& match = matches[i];
    const std::string uri = match.entry.uri;
    const std::string name = match.entry.file_name;
    std::string dir_hint;
    if (const std::size_t slash = match.entry.relative_path.rfind('/'); slash != std::string::npos) {
      dir_hint = match.entry.relative_path.substr(0, slash);
    }
    const auto icon = ui::ResolveFileIcon(name, false, false, 14.0F);
    const Color tint = ui::ResolveFileIconTint(name, false, pal, theme.colors);
    rows.push_back(PaletteRowItem(
                       name,
                       dir_hint,
                       icon,
                       tint,
                       {},
                       i == active_idx,
                       [runtime, wb, tasks, uri, target_line_zero_based] {
                         wb->SetQuickOpenVisible(false);
                         tasks.Launch([runtime, uri, target_line_zero_based]() -> Task<void> {
                           if (target_line_zero_based) {
                             (void)co_await runtime->OpenFileAtPositionAsync(
                                 uri, TextPosition{*target_line_zero_based, 0U});
                           } else {
                             (void)co_await runtime->Documents()->OpenUriAsync(uri);
                           }
                         });
                       },
                       [selected_idx, i] { selected_idx = i; }
                   ).Key("qo-" + uri));
  }

  const auto search_icon = ui::ResolveIdeIcon("search", 15.0F);

  return Stack {
    Column {}
        .With(Background{Color::Rgb(0, 0, 0, dark ? 0.50F : 0.24F)})
        .OnClick([wb] { wb->SetQuickOpenVisible(false); }),
    Stack {
      Column {
        Theme(
            BuildChromelessOverlayFieldTheme(theme, UseEnvironment<TextFieldStyle>()),
            Row {
              search_icon
                  ? View(Image(*search_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
                  : View{},
              TextField(query)
                  .Placeholder(ui::UseIdeString(::huxerui_ide::strings::quick_open_placeholder, "Go to file by name..."))
                  .OnChanged([wb, query, selected_idx, list_scroll](const TextEditingValue& next) {
                    if (next.text == "@") {
                      query = TextEditingValue{};
                      selected_idx = 0U;
                      wb->SetSymbolPickerMode(SymbolPickerMode::Document);
                      return;
                    }
                    if (next.text == "#") {
                      query = TextEditingValue{};
                      selected_idx = 0U;
                      wb->SetSymbolPickerMode(SymbolPickerMode::Workspace);
                      return;
                    }
                    if (next.text == ":") {
                      query = TextEditingValue{};
                      selected_idx = 0U;
                      wb->SetGotoLineVisible(true);
                      return;
                    }
                    query = next;
                    selected_idx = 0U;
                    (void)list_scroll.ScrollTo(0.0F);
                  })
                  .OnSubmitted(open_selected)
                  .With(focus, Grow()),
              ShortcutKeycap("Esc"),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        ),
        Divider(),
        rows.empty()
            ? View(Text(ui::UseIdeString(::huxerui_ide::strings::quick_open_empty,
                                         "No matching files. Open a folder to index workspace files."))
                       .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                       .With(Padding(EdgeInsets::Symmetric(14.0F, 16.0F))))
            : View(ScrollView(Column(std::move(rows))
                                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                                        Spacing(1.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)))
                       .Controller(list_scroll)
                       .With(Frame{.max_height = 340.0F}, ScrollBar())),
        Divider(),
        Row {
          Text(count == 1
                   ? ui::UseIdeString(::huxerui_ide::strings::quick_open_count_one, "1 file")
                   : ui::UseIdeFormat(StringVariant::Format(::huxerui_ide::strings::quick_open_count_fmt, count),
                                      std::to_string(count) + " files"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text(ui::UseIdeString(::huxerui_ide::strings::quick_open_prefix_hints,
                                "@ symbols · # workspace · :line · ↵ open"))
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 560.0F, .max_width = 600.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          CornerRadius(is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F)),
          ClipChildren(),
          ui::IdeCardOutline{
              .color = is_m3 ? pal.hairline : pal.strong_border,
              .width = 1.0F,
              .radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F),
          },
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
      ).Key("quick-open-card"),
    }.With(
        Padding(EdgeInsets{.top = 48.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::Center, VerticalAlignment::Start)
    ),
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([wb, selected_idx, count, open_selected](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down) {
          return false;
        }
        if (ev.key == Key::Escape) {
          wb->SetQuickOpenVisible(false);
          return true;
        }
        if (ev.key == Key::ArrowDown && count > 0) {
          selected_idx = (static_cast<std::size_t>(selected_idx) + 1) % count;
          return true;
        }
        if (ev.key == Key::ArrowUp && count > 0) {
          const std::size_t cur = selected_idx;
          selected_idx = (cur == 0) ? (count - 1) : (cur - 1);
          return true;
        }
        if (ev.key == Key::PageDown && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = std::min(count - 1U, cur + 8U);
          return true;
        }
        if (ev.key == Key::PageUp && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = cur > 8U ? (cur - 8U) : 0U;
          return true;
        }
        if (ev.key == Key::Enter && count > 0) {
          open_selected();
          return true;
        }
        return false;
      });
}

[[huxerui::composable]]
View CommandPaletteOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const bool visible = detail::WorkbenchInternal::ObservableCommandPaletteVisible(*wb);
  if (!visible) {
    return View{};
  }
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float row_h = is_m3 ? 32.0F : 30.0F;
  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto list_scroll = UseScrollController();
  auto focus = UseViewHandle();
  Lifecycle([focus] { focus.RequestFocus(); });

  const std::string filter = LowerAscii(query->text);
  const auto cmd_icon = ui::ResolveIdeIcon("command", 14.0F);

  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)cmd_rev;

  struct LocalizedCmd {
    CommandDescriptor cmd;
    std::string title;
    std::string category;
    int score = 0;
  };
  std::vector<LocalizedCmd> filtered;
  for (const auto& cmd : runtime->Commands()->AvailableCommands()) {
    const std::string loc_title = ui::UseIdeText(cmd.title, cmd.id);
    const std::string def_title = ui::GetIdeDefaultText(cmd.title);
    const std::string loc_cat = ui::UseIdeText(cmd.category);
    const std::string def_cat = ui::GetIdeDefaultText(cmd.category);
    const std::string full_en = def_cat.empty() ? def_title : (def_cat + ": " + def_title);
    const std::string full_loc = loc_cat.empty() ? loc_title : (loc_cat + ": " + loc_title);
    int best_score = 0;
    if (!filter.empty()) {
      std::optional<int> best;
      auto consider = [&](std::string_view candidate, int bonus) {
        if (auto s = ScoreFuzzyMatch(filter, candidate)) {
          const int total = *s + bonus;
          if (!best || total > *best) {
            best = total;
          }
        }
      };
      consider(loc_title, 200);
      consider(def_title, 180);
      consider(full_loc, 100);
      consider(full_en, 80);
      consider(cmd.id, 0);
      if (!best) {
        continue;
      }
      best_score = *best;
    }
    filtered.push_back(LocalizedCmd{.cmd = cmd, .title = loc_title, .category = loc_cat, .score = best_score});
  }
  if (!filter.empty()) {
    std::stable_sort(filtered.begin(), filtered.end(), [](const LocalizedCmd& a, const LocalizedCmd& b) {
      return a.score > b.score;
    });
  }
  const std::size_t count = filtered.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  Lifecycle(
      [list_scroll, active_idx, count, row_h] {
        if (count > 0U) {
          EnsurePaletteRowVisible(list_scroll, active_idx, row_h);
        }
      },
      active_idx,
      count
  );

  auto run_selected = [runtime, wb, filtered, active_idx] {
    if (filtered.empty() || active_idx >= filtered.size()) {
      return;
    }
    const std::string id = filtered[active_idx].cmd.id;
    wb->SetCommandPaletteVisible(false);
    (void)runtime->Commands()->Execute(id);
  };

  std::vector<View> rows;
  rows.reserve(filtered.size());
  for (std::size_t i = 0; i < filtered.size(); ++i) {
    const auto& entry = filtered[i];
    const std::string id = entry.cmd.id;
    rows.push_back(PaletteRowItem(
                       entry.title,
                       entry.category,
                       cmd_icon,
                       theme.colors.on_surface_variant,
                       entry.cmd.shortcut_label,
                       i == active_idx,
                       [runtime, wb, id] {
                         wb->SetCommandPaletteVisible(false);
                         (void)runtime->Commands()->Execute(id);
                       },
                       [selected_idx, i] { selected_idx = i; }
                   ).Key("cmd-" + id));
  }

  return Stack {
    Column {}
        .With(Background{Color::Rgb(0, 0, 0, dark ? 0.50F : 0.24F)})
        .OnClick([wb] { wb->SetCommandPaletteVisible(false); }),
    Stack {
      Column {
        Theme(
            BuildChromelessOverlayFieldTheme(theme, UseEnvironment<TextFieldStyle>()),
            Row {
              cmd_icon
                  ? View(Image(*cmd_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
                  : View{},
              TextField(query)
                  .Placeholder(ui::UseIdeString(::huxerui_ide::strings::palette_placeholder, "Type a command..."))
                  .OnChanged([query, selected_idx, list_scroll](const TextEditingValue& next) {
                    query = next;
                    selected_idx = 0U;
                    (void)list_scroll.ScrollTo(0.0F);
                  })
                  .OnSubmitted(run_selected)
                  .With(focus, Grow()),
              ShortcutKeycap("Esc"),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        ),
        Divider(),
        rows.empty()
            ? View(Text(ui::UseIdeString(::huxerui_ide::strings::editor_find_no_results, "No results"))
                       .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                       .With(Padding(EdgeInsets::Symmetric(14.0F, 16.0F))))
            : View(ScrollView(Column(std::move(rows))
                                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                                        Spacing(1.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)))
                       .Controller(list_scroll)
                       .With(Frame{.max_height = 360.0F}, ScrollBar())),
        Divider(),
        Row {
          Text(count == 1
                   ? ui::UseIdeString(::huxerui_ide::strings::palette_count_one, "1 command")
                   : ui::UseIdeFormat(StringVariant::Format(::huxerui_ide::strings::palette_count_fmt, count),
                                      std::to_string(count) + " commands"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text(ui::UseIdeString(::huxerui_ide::strings::palette_hints, "↑↓ navigate · ↵ run · esc close"))
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 560.0F, .max_width = 600.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          CornerRadius(is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F)),
          ClipChildren(),
          ui::IdeCardOutline{
              .color = is_m3 ? pal.hairline : pal.strong_border,
              .width = 1.0F,
              .radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F),
          },
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
      ).Key("command-palette-card"),
    }.With(
        Padding(EdgeInsets{.top = 48.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::Center, VerticalAlignment::Start)
    ),
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([wb, selected_idx, count, run_selected](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down) {
          return false;
        }
        if (ev.key == Key::Escape) {
          wb->SetCommandPaletteVisible(false);
          return true;
        }
        if (ev.key == Key::ArrowDown && count > 0) {
          selected_idx = (static_cast<std::size_t>(selected_idx) + 1) % count;
          return true;
        }
        if (ev.key == Key::ArrowUp && count > 0) {
          const std::size_t cur = selected_idx;
          selected_idx = (cur == 0) ? (count - 1) : (cur - 1);
          return true;
        }
        if (ev.key == Key::PageDown && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = std::min(count - 1U, cur + 8U);
          return true;
        }
        if (ev.key == Key::PageUp && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = cur > 8U ? (cur - 8U) : 0U;
          return true;
        }
        if (ev.key == Key::Enter && count > 0) {
          run_selected();
          return true;
        }
        return false;
      });
}

[[huxerui::composable]]
View GotoLineOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const bool visible = detail::WorkbenchInternal::ObservableGotoLineVisible(*wb);
  if (!visible) {
    return View{};
  }
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  auto input = UseState(TextEditingValue{});
  auto focus = UseViewHandle();
  auto tasks = UseTaskScope();
  Lifecycle([focus] { focus.RequestFocus(); });

  auto commit_goto = [runtime, wb, tasks, input] {
    const std::string raw = input->text;
    wb->SetGotoLineVisible(false);
    const std::string active = runtime->Documents()->ActiveUri();
    if (raw.empty() || active.empty()) {
      return;
    }
    std::uint32_t line = 1;
    std::uint32_t col = 1;
    const std::size_t colon = raw.find(':');
    const long parsed_line = std::strtol(raw.c_str(), nullptr, 10);
    if (parsed_line > 0) {
      line = static_cast<std::uint32_t>(parsed_line);
    }
    if (colon != std::string::npos && colon + 1 < raw.size()) {
      const long parsed_col = std::strtol(raw.c_str() + colon + 1, nullptr, 10);
      if (parsed_col > 0) {
        col = static_cast<std::uint32_t>(parsed_col);
      }
    }
    tasks.Launch([runtime, active, line, col]() -> Task<void> {
      (void)co_await runtime->OpenFileAtPositionAsync(active, TextPosition{line - 1, col - 1});
    });
  };

  return Stack {
    Column {}
        .With(Background{Color::Rgb(0, 0, 0, dark ? 0.42F : 0.18F)})
        .OnClick([wb] { wb->SetGotoLineVisible(false); }),
    Stack {
      Column {
        Theme(
            BuildChromelessOverlayFieldTheme(theme, UseEnvironment<TextFieldStyle>()),
            Row {
              Text(":")
                  .Style(TextStyle{.font = Font::Monospace(14.0F).WithWeight(FontWeight::Bold),
                                   .foreground = theme.colors.primary}),
              TextField(input)
                  .Placeholder(ui::UseIdeString(::huxerui_ide::strings::goto_line_placeholder,
                                                "Go to line (e.g. 42 or 42:10)..."))
                  .OnChanged([input](const TextEditingValue& v) { input = v; })
                  .OnSubmitted(commit_goto)
                  .With(focus, Grow()),
              ShortcutKeycap("↵"),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        ),
      }.With(
          Frame{.width = 380.0F, .max_width = 420.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          CornerRadius(is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F)),
          ClipChildren(),
          ui::IdeCardOutline{
              .color = is_m3 ? pal.hairline : pal.strong_border,
              .width = 1.0F,
              .radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F),
          },
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.52F : 0.18F), .offset = {0.0F, 8.0F}, .blur_radius = 24.0F}
      ).Key("goto-line-card"),
    }.With(
        Padding(EdgeInsets{.top = 48.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::Center, VerticalAlignment::Start)
    ),
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([wb](const KeyEvent& ev) {
        if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
          wb->SetGotoLineVisible(false);
          return true;
        }
        return false;
      });
}

[[huxerui::composable]]
View SymbolPickerRow(std::string name, std::string secondary, std::string location_hint, std::uint32_t kind,
    bool selected, std::function<void()> on_click, std::function<void()> on_hover) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto badge = SymbolBadgeForKind(kind, pal, theme);

  return Row {
    Row {
      Text(badge.glyph)
          .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Bold), .foreground = badge.tint})
          .LineLimit(1),
    }.With(
        Frame{.width = 18.0F, .height = 18.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{ui::WithAlpha(badge.tint, dark ? 0.20F : 0.13F)},
        CornerRadius(4.0F)
    ),
    Text(std::move(name))
        .Style(TextStyle{.font = Font::Monospace(12.5F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    secondary.empty()
        ? View{}
        : View(Text(std::move(secondary))
                   .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::Ellipsis)
                   .With(Grow())),
    secondary.empty() ? View(Spacer()) : View{},
    location_hint.empty()
        ? View{}
        : View(Text(std::move(location_hint))
                   .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
                   .LineLimit(1)),
  }.With(
      Frame{.height = 30.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{selected ? pal.active_bg : Color::Transparent()},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([on_hover = std::move(on_hover)](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter && on_hover) {
          on_hover();
        }
      });
}

[[huxerui::composable]]
View SymbolPickerOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const SymbolPickerMode mode = detail::WorkbenchInternal::ObservableSymbolPickerMode(*wb);
  if (mode == SymbolPickerMode::Hidden) {
    return View{};
  }
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto list_scroll = UseScrollController();
  auto doc_symbols = UseState<std::vector<sdk::DocumentSymbolEntry>>({});
  auto ws_symbols = UseState<std::vector<sdk::WorkspaceSymbolEntry>>({});
  auto focus = UseViewHandle();
  auto tasks = UseTaskScope();
  const std::string active_uri = runtime->Documents()->ActiveUri();
  const std::string query_text = query->text;

  Lifecycle([focus] { focus.RequestFocus(); }, mode);

  Lifecycle([runtime, tasks, mode, active_uri, doc_symbols]() -> std::function<void()> {
    if (mode != SymbolPickerMode::Document || active_uri.empty()) {
      doc_symbols = {};
      return [] {};
    }
    auto req = tasks.Launch([runtime, active_uri, doc_symbols]() -> Task<void> {
      auto syms = co_await runtime->Languages()->DocumentSymbolsAsync(active_uri);
      doc_symbols = std::move(syms);
    });
    return [req] { req.Cancel(); };
  }, mode, active_uri);

  Lifecycle([runtime, tasks, mode, query_text, ws_symbols]() -> std::function<void()> {
    if (mode != SymbolPickerMode::Workspace) {
      ws_symbols = {};
      return [] {};
    }
    auto req = tasks.Launch([runtime, query_text, ws_symbols]() -> Task<void> {
      auto syms = co_await runtime->Languages()->WorkspaceSymbolsAsync(query_text);
      ws_symbols = std::move(syms);
    });
    return [req] { req.Cancel(); };
  }, mode, query_text);

  struct SymbolMatchItem final {
    std::string name;
    std::string secondary;
    std::string loc_hint;
    std::uint32_t kind = 0;
    std::string uri;
    TextPosition pos{};
    int score = 0;
  };

  std::vector<SymbolMatchItem> items;
  const std::string needle = LowerAscii(query_text);
  if (mode == SymbolPickerMode::Document) {
    const auto syms = doc_symbols.Get();
    for (std::size_t i = 0; i < syms.size(); ++i) {
      const auto& s = syms[i];
      int sc = 0;
      if (!needle.empty()) {
        const auto m = ScoreFuzzyMatch(needle, s.name);
        if (!m) {
          continue;
        }
        sc = *m;
      }
      std::string container;
      if (s.parent_index >= 0 && static_cast<std::size_t>(s.parent_index) < syms.size()) {
        container = syms[static_cast<std::size_t>(s.parent_index)].name;
      }
      if (!s.detail.empty()) {
        container = container.empty() ? s.detail : (container + " · " + s.detail);
      }
      items.push_back(SymbolMatchItem{
          .name = s.name,
          .secondary = std::move(container),
          .loc_hint = ":" + std::to_string(s.selection_range.start.line + 1U),
          .kind = s.kind,
          .uri = active_uri,
          .pos = s.selection_range.start,
          .score = sc,
      });
    }
  } else {
    const auto syms = ws_symbols.Get();
    for (const auto& s : syms) {
      int sc = 0;
      if (!needle.empty()) {
        std::optional<int> best;
        if (auto m = ScoreFuzzyMatch(needle, s.name)) best = *m + 150;
        if (auto m = ScoreFuzzyMatch(needle, s.container_name)) {
          if (!best || *m > *best) best = *m;
        }
        if (!best) {
          continue;
        }
        sc = *best;
      }
      const std::string rel = ui::RelativePathForUri(runtime, s.location.uri);
      std::string secondary = s.container_name;
      std::string loc_hint = rel + ":" + std::to_string(s.location.range.start.line + 1U);
      items.push_back(SymbolMatchItem{
          .name = s.name,
          .secondary = std::move(secondary),
          .loc_hint = std::move(loc_hint),
          .kind = s.kind,
          .uri = s.location.uri,
          .pos = s.location.range.start,
          .score = sc,
      });
    }
  }
  if (!needle.empty()) {
    std::stable_sort(items.begin(), items.end(), [](const SymbolMatchItem& a, const SymbolMatchItem& b) {
      return a.score > b.score;
    });
  }
  if (items.size() > 80U) {
    items.resize(80U);
  }

  const std::size_t count = items.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  Lifecycle(
      [list_scroll, active_idx, count] {
        if (count > 0U) {
          EnsurePaletteRowVisible(list_scroll, active_idx, 30.0F);
        }
      },
      active_idx,
      count
  );

  auto jump_selected = [runtime, wb, tasks, items, active_idx] {
    if (items.empty() || active_idx >= items.size()) {
      return;
    }
    const std::string target_uri = items[active_idx].uri;
    const TextPosition target_pos = items[active_idx].pos;
    wb->SetSymbolPickerMode(SymbolPickerMode::Hidden);
    tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
      (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
    });
  };

  std::vector<View> rows;
  rows.reserve(items.size());
  for (std::size_t i = 0; i < items.size(); ++i) {
    const auto& it = items[i];
    const std::string target_uri = it.uri;
    const TextPosition target_pos = it.pos;
    rows.push_back(SymbolPickerRow(
                       it.name,
                       it.secondary,
                       it.loc_hint,
                       it.kind,
                       i == active_idx,
                       [runtime, wb, tasks, target_uri, target_pos] {
                         wb->SetSymbolPickerMode(SymbolPickerMode::Hidden);
                         tasks.Launch([runtime, target_uri, target_pos]() -> Task<void> {
                           (void)co_await runtime->OpenFileAtPositionAsync(target_uri, target_pos);
                         });
                       },
                       [selected_idx, i] { selected_idx = i; }
                   ).Key("symrow-" + std::to_string(i) + "-" + it.name));
  }

  const bool is_doc_mode = mode == SymbolPickerMode::Document;
  const std::string placeholder =
      is_doc_mode
          ? ui::UseIdeString(::huxerui_ide::strings::symbol_doc_placeholder, "Go to symbol in editor...")
          : ui::UseIdeString(::huxerui_ide::strings::symbol_ws_placeholder, "Search symbols across workspace...");
  const std::string empty_text =
      is_doc_mode
          ? ui::UseIdeString(::huxerui_ide::strings::symbol_doc_empty, "No symbols found in active editor")
          : (query_text.empty()
                 ? ui::UseIdeString(::huxerui_ide::strings::symbol_ws_empty, "Type to search workspace symbols")
                 : ui::UseIdeString(::huxerui_ide::strings::symbol_ws_no_matches, "No matching symbols found"));

  auto mode_chip = [&](std::string label, SymbolPickerMode target_mode) -> View {
    const bool active = mode == target_mode;
    return Text(std::move(label))
        .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = active ? theme.colors.primary : pal.muted_text})
        .With(
            Padding(EdgeInsets::Symmetric(6.0F, 2.0F)),
            Background{active ? ui::WithAlpha(theme.colors.primary, dark ? 0.18F : 0.11F) : Color::Transparent()},
            CornerRadius(4.0F),
            PointerCursor(PointerCursorKind::Hand)
        )
        .OnClick([wb, query, selected_idx, target_mode] {
          query = TextEditingValue{};
          selected_idx = 0U;
          wb->SetSymbolPickerMode(target_mode);
        });
  };

  return Stack {
    Column {}
        .With(Background{Color::Rgb(0, 0, 0, dark ? 0.50F : 0.24F)})
        .OnClick([wb] { wb->SetSymbolPickerMode(SymbolPickerMode::Hidden); }),
    Stack {
      Column {
        Theme(
            BuildChromelessOverlayFieldTheme(theme, UseEnvironment<TextFieldStyle>()),
            Row {
              mode_chip("@", SymbolPickerMode::Document),
              mode_chip("#", SymbolPickerMode::Workspace),
              TextField(query)
                  .Placeholder(placeholder)
                  .OnChanged([query, selected_idx, list_scroll](const TextEditingValue& next) {
                    query = next;
                    selected_idx = 0U;
                    (void)list_scroll.ScrollTo(0.0F);
                  })
                  .OnSubmitted(jump_selected)
                  .With(focus, Grow()),
              ShortcutKeycap("Esc"),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        ),
        Divider(),
        rows.empty()
            ? View(Text(empty_text)
                       .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                       .With(Padding(EdgeInsets::Symmetric(14.0F, 16.0F))))
            : View(ScrollView(Column(std::move(rows))
                                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                                        Spacing(1.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)))
                       .Controller(list_scroll)
                       .With(Frame{.max_height = 340.0F}, ScrollBar())),
        Divider(),
        Row {
          Text(count == 1
                   ? ui::UseIdeString(::huxerui_ide::strings::symbol_count_one, "1 symbol")
                   : ui::UseIdeFormat(StringVariant::Format(::huxerui_ide::strings::symbol_count_fmt, count),
                                      std::to_string(count) + " symbols"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text(ui::UseIdeString(::huxerui_ide::strings::symbol_hints, "↑↓ navigate · ↵ jump · esc close"))
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 580.0F, .max_width = 620.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          CornerRadius(is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F)),
          ClipChildren(),
          ui::IdeCardOutline{
              .color = is_m3 ? pal.hairline : pal.strong_border,
              .width = 1.0F,
              .radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F),
          },
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
      ).Key("symbol-picker-card"),
    }.With(
        Padding(EdgeInsets{.top = 48.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::Center, VerticalAlignment::Start)
    ),
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([wb, selected_idx, count, jump_selected](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down) {
          return false;
        }
        if (ev.key == Key::Escape) {
          wb->SetSymbolPickerMode(SymbolPickerMode::Hidden);
          return true;
        }
        if (ev.key == Key::ArrowDown && count > 0) {
          selected_idx = (static_cast<std::size_t>(selected_idx) + 1) % count;
          return true;
        }
        if (ev.key == Key::ArrowUp && count > 0) {
          const std::size_t cur = selected_idx;
          selected_idx = (cur == 0) ? (count - 1) : (cur - 1);
          return true;
        }
        if (ev.key == Key::PageDown && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = std::min(count - 1U, cur + 8U);
          return true;
        }
        if (ev.key == Key::PageUp && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = cur > 8U ? (cur - 8U) : 0U;
          return true;
        }
        if (ev.key == Key::Enter && count > 0) {
          jump_selected();
          return true;
        }
        return false;
      });
}

[[huxerui::composable]]
View OpenRecentOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const bool visible = detail::WorkbenchInternal::ObservableRecentPickerVisible(*wb);
  if (!visible) {
    return View{};
  }
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const float row_h = is_m3 ? 32.0F : 30.0F;
  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto list_scroll = UseScrollController();
  auto recents = UseState<std::vector<RecentEntry>>({});
  auto focus = UseViewHandle();
  auto tasks = UseTaskScope();

  Lifecycle([runtime, tasks, recents, focus]() -> std::function<void()> {
    focus.RequestFocus();
    if (auto store = runtime->StateStore()) {
      auto req = tasks.Launch([store, recents]() -> Task<void> {
        auto loaded = co_await store->LoadRecentsAsync(25);
        if (loaded.Succeeded()) {
          recents = std::move(loaded).Value();
        }
      });
      return [req] { req.Cancel(); };
    }
    return [] {};
  });

  const std::string needle = LowerAscii(query->text);
  const auto all_recents = recents.Get();
  std::vector<std::pair<RecentEntry, int>> scored;
  for (const auto& entry : all_recents) {
    const std::string disp_path = ui::DisplayPathForUri(entry.uri);
    int sc = 0;
    if (!needle.empty()) {
      std::optional<int> best;
      if (auto m = ScoreFuzzyMatch(needle, entry.display_name)) best = *m + 150;
      if (auto m = ScoreFuzzyMatch(needle, disp_path)) {
        if (!best || *m > *best) best = *m;
      }
      if (!best) {
        continue;
      }
      sc = *best;
    }
    scored.emplace_back(entry, sc);
  }
  if (!needle.empty()) {
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  }
  std::vector<RecentEntry> filtered;
  filtered.reserve(scored.size());
  for (auto& p : scored) {
    filtered.push_back(std::move(p.first));
  }

  const std::size_t count = filtered.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  Lifecycle(
      [list_scroll, active_idx, count, row_h] {
        if (count > 0U) {
          EnsurePaletteRowVisible(list_scroll, active_idx, row_h);
        }
      },
      active_idx,
      count
  );

  auto open_entry = [runtime, wb, tasks](RecentEntry entry) {
    wb->SetRecentPickerVisible(false);
    if (entry.is_directory) {
      detail::RuntimeInternal::RequestWorkspaceSwitchGuard(*runtime, [runtime, tasks, entry = std::move(entry)]() mutable {
        tasks.Launch([runtime, entry = std::move(entry)]() -> Task<void> {
          if (auto local = UriToLocalPath(entry.uri)) {
            (void)co_await runtime->OpenLocalDirectoryAsync(*local);
            co_return;
          }
          auto resolved = co_await runtime->Vfs()->ResolveAsync(entry.uri);
          if (resolved.Succeeded()) {
            (void)co_await runtime->OpenWorkspaceFolderAsync(std::move(resolved).Value(), entry.remember_key);
          }
        });
      });
    } else {
      tasks.Launch([runtime, entry = std::move(entry)]() -> Task<void> {
        (void)co_await runtime->Documents()->OpenUriAsync(entry.uri);
      });
    }
  };

  auto open_selected = [filtered, active_idx, open_entry] {
    if (!filtered.empty() && active_idx < filtered.size()) {
      open_entry(filtered[active_idx]);
    }
  };

  const std::string folder_badge = ui::UseIdeString(::huxerui_ide::strings::recent_badge_folder, "Folder");
  const std::string file_badge = ui::UseIdeString(::huxerui_ide::strings::recent_badge_file, "File");
  const auto folder_icon = ui::ResolveIdeIcon("folder", 14.0F);
  const auto clock_icon = ui::ResolveIdeIcon("clock", 15.0F);

  std::vector<View> rows;
  rows.reserve(filtered.size());
  for (std::size_t i = 0; i < filtered.size(); ++i) {
    const auto& entry = filtered[i];
    const auto icon = entry.is_directory ? folder_icon : ui::ResolveFileIcon(entry.display_name, false, false, 14.0F);
    const Color tint = entry.is_directory
                           ? theme.colors.primary
                           : ui::ResolveFileIconTint(entry.display_name, false, pal, theme.colors);
    rows.push_back(PaletteRowItem(
                       entry.display_name,
                       ui::DisplayPathForUri(entry.uri),
                       icon,
                       tint,
                       entry.is_directory ? folder_badge : file_badge,
                       i == active_idx,
                       [open_entry, entry] { open_entry(entry); },
                       [selected_idx, i] { selected_idx = i; }
                   ).Key("recent-pick-" + entry.uri));
  }

  return Stack {
    Column {}
        .With(Background{Color::Rgb(0, 0, 0, dark ? 0.50F : 0.24F)})
        .OnClick([wb] { wb->SetRecentPickerVisible(false); }),
    Stack {
      Column {
        Theme(
            BuildChromelessOverlayFieldTheme(theme, UseEnvironment<TextFieldStyle>()),
            Row {
              clock_icon
                  ? View(Image(*clock_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
                  : View{},
              TextField(query)
                  .Placeholder(ui::UseIdeString(::huxerui_ide::strings::recent_placeholder,
                                                "Filter recent workspaces and files..."))
                  .OnChanged([query, selected_idx, list_scroll](const TextEditingValue& next) {
                    query = next;
                    selected_idx = 0U;
                    (void)list_scroll.ScrollTo(0.0F);
                  })
                  .OnSubmitted(open_selected)
                  .With(focus, Grow()),
              ShortcutKeycap("Esc"),
            }.With(
                Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        ),
        Divider(),
        rows.empty()
            ? View(Text(ui::UseIdeString(::huxerui_ide::strings::recent_empty,
                                         "No recent workspaces or files yet"))
                       .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                       .With(Padding(EdgeInsets::Symmetric(14.0F, 16.0F))))
            : View(ScrollView(Column(std::move(rows))
                                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                                        Spacing(1.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)))
                       .Controller(list_scroll)
                       .With(Frame{.max_height = 340.0F}, ScrollBar())),
        Divider(),
        Row {
          Text(count == 1
                   ? ui::UseIdeString(::huxerui_ide::strings::recent_count_one, "1 item")
                   : ui::UseIdeFormat(StringVariant::Format(::huxerui_ide::strings::recent_count_fmt, count),
                                      std::to_string(count) + " items"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text(ui::UseIdeString(::huxerui_ide::strings::quick_open_hints, "↑↓ navigate · ↵ open · esc close"))
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 560.0F, .max_width = 600.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          CornerRadius(is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F)),
          ClipChildren(),
          ui::IdeCardOutline{
              .color = is_m3 ? pal.hairline : pal.strong_border,
              .width = 1.0F,
              .radius = is_m3 ? 16.0F : (is_flat ? 6.0F : 10.0F),
          },
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), .offset = {0.0F, 10.0F}, .blur_radius = 28.0F}
      ).Key("open-recent-card"),
    }.With(
        Padding(EdgeInsets{.top = 48.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::Center, VerticalAlignment::Start)
    ),
  }.With(Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([wb, selected_idx, count, open_selected](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down) {
          return false;
        }
        if (ev.key == Key::Escape) {
          wb->SetRecentPickerVisible(false);
          return true;
        }
        if (ev.key == Key::ArrowDown && count > 0) {
          selected_idx = (static_cast<std::size_t>(selected_idx) + 1) % count;
          return true;
        }
        if (ev.key == Key::ArrowUp && count > 0) {
          const std::size_t cur = selected_idx;
          selected_idx = (cur == 0) ? (count - 1) : (cur - 1);
          return true;
        }
        if (ev.key == Key::PageDown && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = std::min(count - 1U, cur + 8U);
          return true;
        }
        if (ev.key == Key::PageUp && count > 0 && ev.modifiers == KeyModifiers{}) {
          const std::size_t cur = selected_idx;
          selected_idx = cur > 8U ? (cur - 8U) : 0U;
          return true;
        }
        if (ev.key == Key::Enter && count > 0) {
          open_selected();
          return true;
        }
        return false;
      });
}

// Integrated Native Desktop Title Bar (36dp WindowTitleBar + Command Center)

[[huxerui::composable]]
View CommandCenterPill(std::shared_ptr<IdeRuntime> runtime) {
  const auto hovered = UseState(false);
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();
  const auto search_icon = ui::ResolveIdeIcon("search", 13.0F);
  const bool is_hover = static_cast<bool>(hovered);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  std::string caption = runtime->Options().app_name;
  if (!ws.folders.empty()) {
    caption = ws.folders.front().name;
  }

  const Color pill_bg = is_m3
                            ? (is_hover ? theme.colors.surface_container_highest : theme.colors.surface_container_high)
                            : (is_flat ? (is_hover ? pal.hover_bg : pal.input_bg)
                                       : (is_hover ? pal.elevated_bg : pal.chrome_bg));
  const float pill_h = is_m3 ? 28.0F : (is_flat ? 24.0F : 26.0F);
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 8.0F);

  const std::uint64_t pill_cmd_rev = runtime->Commands()->ObservableRevision();
  (void)pill_cmd_rev;
  const std::string quick_open_sc = runtime->Commands()->ShortcutLabel("ide.quickOpen");
  const bool has_projects = (ws.mode == WorkspaceMode::Projects);
  const float desired_w = has_projects ? 320.0F : 380.0F;
  View pill = Row {
    search_icon
        ? View(Image(*search_icon).Tint(pal.muted_text).With(Frame{.width = 13.0F, .height = 13.0F}))
        : View{},
    Text(ui::UseIdeFormat(StringVariant::Format(::huxerui_ide::strings::titlebar_quick_open_fmt, caption),
                          caption + " — Quick Open"))
        .Style(TextStyle{.font = Font::System(12.0F),
                         .foreground = is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !quick_open_sc.empty()
        ? View(Text(quick_open_sc)
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 1.0F)),
                         Background{pal.hover_bg},
                         CornerRadius(is_m3 ? 8.0F : 4.0F)))
        : View{},
  }.With(
      Frame{.width = desired_w, .height = pill_h, .max_width = 440.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = is_m3 ? 10.0F : 6.0F, .bottom = 0.0F, .left = is_m3 ? 12.0F : 10.0F}),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pill_bg},
      Border(is_m3 ? Color::Transparent() : (is_hover ? pal.strong_border : pal.hairline),
             is_m3 ? 0.0F : 1.0F),
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(WithShortcutSuffix("Quick Open File", quick_open_sc))
  );
  if (wb_style.control_chrome == IdeControlChrome::ElevatedSoft) {
    pill = std::move(pill).With(Shadow{
        .color = dark ? Color::Rgb(0, 0, 0, 0.22F) : Color::Rgb(15, 23, 42, 0.05F),
        .offset = {0.0F, 1.0F},
        .blur_radius = 3.0F,
    });
  }
  return std::move(pill)
      .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.quickOpen"); })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View ThemeSwitcherButton(std::shared_ptr<IdeRuntime> runtime, float icon_size = 14.0F) {
  const auto themes_reg = runtime->Themes();
  const std::string active_id = themes_reg->ObservableActiveThemeId();
  const std::uint64_t rev = themes_reg->ObservableRevision();
  (void)rev;

  const auto all = themes_reg->AllThemes();
  if (all.size() < 2) {
    return View{};
  }

  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();

  namespace s = ::huxerui_ide::strings;
  if (all.size() == 2) {
    const auto icon = ui::ResolveIdeIcon(dark ? "sun" : "moon", icon_size);
    if (!icon) {
      return View{};
    }
    const std::string switch_tip = ui::UseIdeString(s::titlebar_switch_theme, "Switch Theme");
    return IconButton(*icon, switch_tip)
        .With(Tooltip(switch_tip))
        .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.view.toggleTheme"); })
        .Key("titlebar-theme-picker");
  }

  std::string active_label = active_id;
  for (const auto& t : all) {
    if (t.id == active_id) {
      active_label = t.label;
      break;
    }
  }
  const auto palette_icon = ui::ResolveIdeIcon("palette", icon_size);
  const auto fallback_icon = palette_icon ? palette_icon : ui::ResolveIdeIcon(dark ? "sun" : "moon", icon_size);
  if (!fallback_icon) {
    return View{};
  }
  const std::string select_theme_label = ui::UseIdeString(s::titlebar_select_theme, "Select Theme");

  return IconButton(*fallback_icon, select_theme_label)
      .With(anchor, Tooltip(select_theme_label + ": " + active_label))
      .OnClick([runtime, themes_reg, menu, anchor, all, active_id] {
        std::vector<MenuEntry> entries;
        std::string prev_family;
        bool first = true;
        for (const auto& t : all) {
          if (!first && !t.family.empty() && !prev_family.empty() && t.family != prev_family) {
            entries.push_back(MenuSection{});
          }
          first = false;
          prev_family = t.family;
          const std::string tid = t.id;
          const char* icon_id = (t.brightness == ThemeBrightness::Dark) ? "moon" : "sun";
          entries.push_back(
              ui::MakeIdeMenuItem(icon_id, t.label, [runtime, themes_reg, tid] {
                if (themes_reg->SetActiveTheme(tid)) {
                  (void)runtime->Settings()->Set("appearance.theme", tid);
                }
              }).Checked(t.id == active_id)
          );
        }
        menu.Show(anchor, std::move(entries),
                  MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
      })
      .Key("titlebar-theme-picker");
}

[[huxerui::composable]]
View ProjectRunControlCluster(std::shared_ptr<IdeRuntime> runtime, bool show_trailing_divider = false) {
  const ProjectServiceSnapshot snap = runtime->Projects()->ObservableSnapshot();
  const DebugServiceSnapshot dbg_snap = runtime->Debug()->ObservableSnapshot();
  if (snap.projects.empty() && snap.run_configs.empty()) {
    return View{};
  }
  const auto hovered = UseState(false);
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto popup = UsePopup();
  const auto config_anchor = UseViewHandle();

  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const bool is_busy = (snap.activity == ProjectActivity::Probing || snap.activity == ProjectActivity::Syncing ||
                        snap.activity == ProjectActivity::Building || snap.activity == ProjectActivity::Running);
  const bool dbg_active = (dbg_snap.status != DebugSessionStatus::Idle);
  const bool is_stale = !snap.stale_project_keys.empty();
  const bool can_spawn = runtime->Capabilities().local_process;
  const bool has_projects = !snap.projects.empty();

  const ProjectSnapshot* active_proj = nullptr;
  for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
    if (snap.project_keys[i] == snap.active_project_key) {
      active_proj = &snap.projects[i];
      break;
    }
  }
  if (!active_proj && !snap.projects.empty()) {
    active_proj = &snap.projects.front();
  }

  const RunConfiguration* active_rc = nullptr;
  for (const auto& rc : snap.run_configs) {
    if (rc.id == snap.active_run_config_id) {
      active_rc = &rc;
      break;
    }
  }
  if (!active_rc && !snap.run_configs.empty()) {
    active_rc = &snap.run_configs.front();
  }

  std::string active_label =
      active_rc ? active_rc->name : (active_proj ? active_proj->name : std::string("Project"));
  const bool active_supports_run = active_rc ? active_rc->SupportsRun() : has_projects;
  const bool active_supports_debug = active_rc ? active_rc->supports_debug : false;
  const bool active_has_build = has_projects;

  std::string device_icon_id = "layers";
  std::string active_device_name;
  if (active_rc && active_rc->IsAttach()) {
    device_icon_id = "bug";
  } else if (active_rc && active_rc->IsExecutable()) {
    device_icon_id = "terminal";
  } else {
    for (const auto& dev : snap.devices) {
      if (dev.id == snap.active_device_id) {
        active_device_name = dev.name;
        if (dev.platform == "android" || dev.platform == "ios") {
          device_icon_id = "smartphone";
        } else if (dev.platform == "web") {
          device_icon_id = "globe";
        } else {
          device_icon_id = "laptop";
        }
        break;
      }
    }
  }

  const auto lead_icon = runtime->ResolveIcon(device_icon_id, 13.0F);
  const auto chev_icon = ui::ResolveIdeIcon("chevron_down", 11.5F);
  const auto build_icon = ui::ResolveIdeIcon("build", 13.5F);
  const auto play_icon = ui::ResolveIdeIcon("play", 13.5F);
  const auto debug_icon = ui::ResolveIdeIcon("bug", 13.5F);
  const auto stop_icon = ui::ResolveIdeIcon("stop", 12.5F);
  const auto sync_icon = ui::ResolveIdeIcon("refresh", 13.0F);

  const bool lit = static_cast<bool>(hovered);
  const Color pill_bg = is_m3
                            ? (lit ? theme.colors.surface_container_highest : theme.colors.surface_container_high)
                            : (lit ? pal.elevated_bg : pal.chrome_bg);
  const float pill_h = is_m3 ? 28.0F : (is_flat ? 24.0F : 26.0F);
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 8.0F);

  std::string active_variant_name;
  if (active_proj && !snap.active_variant_id.empty()) {
    for (const auto& v : active_proj->variants) {
      if (v.id == snap.active_variant_id) {
        active_variant_name = v.name;
        break;
      }
    }
  }

  std::string tip = "Run Configuration: " + active_label;
  if (!active_variant_name.empty()) {
    tip += " · " + active_variant_name;
  }
  if (!active_device_name.empty()) {
    tip += " · " + active_device_name;
  }

  View selector_pill = Row {
    lead_icon
        ? View(Image(*lead_icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F}))
        : View{},
    Text(active_label)
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
    chev_icon
        ? View(Image(*chev_icon).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
        : View{},
  }.With(
      config_anchor,
      Frame{.height = pill_h, .max_width = 210.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pill_bg},
      Border(is_m3 ? Color::Transparent() : (lit ? pal.strong_border : pal.hairline),
             is_m3 ? 0.0F : 1.0F),
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tip))
  )
      .Key("titlebar-project-config")
      .OnClick([runtime, popup, config_anchor] {
        ui::ShowRunConfigPickerPopup(
            popup,
            config_anchor,
            runtime,
            AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}
        );
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });

  namespace s = ::huxerui_ide::strings;
  const std::string build_label = ui::UseIdeString(s::common_build, "Build");
  const std::string build_tip = ui::UseIdeString(s::titlebar_build_active, "Build Active Target");
  const std::string run_label = ui::UseIdeString(s::common_run, "Run");
  const std::string run_tip = ui::UseIdeString(s::titlebar_run_active, "Run Active Configuration");
  const std::string stop_label = ui::UseIdeString(s::common_stop, "Stop");
  const std::string stop_tip = ui::UseIdeString(s::titlebar_stop_task, "Stop Running Task");
  const std::string debug_label = ui::UseIdeString(s::panel_debug, "Debug");
  const std::string debug_stop_label = ui::UseIdeString(s::cmd_debug_stop, "Stop Debugging");
  const std::string debug_tip = ui::UseIdeString(s::titlebar_debug_active, "Debug Active Configuration");
  const std::string debug_unsupported_tip =
      ui::UseIdeString(s::titlebar_debug_not_supported, "Debugging not supported for this run configuration");
  const std::string sync_tip = ui::UseIdeString(s::titlebar_sync_projects, "Sync Projects");
  const std::string sync_stale_tip = ui::UseIdeString(s::titlebar_sync_stale, "Build files changed — Sync Projects");
  const std::string build_unavail_tip =
      ui::UseIdeString(s::msg_local_build_unavailable, "Local build is unavailable on this platform");
  const std::string run_unavail_tip =
      ui::UseIdeString(s::msg_local_run_unavailable, "Local run is unavailable on this platform");
  const std::string run_unsupported_tip =
      ui::UseIdeString(s::titlebar_run_not_supported, "Run is not applicable to Attach configurations (use Debug)");

  const std::uint64_t run_cmd_rev = runtime->Commands()->ObservableRevision();
  (void)run_cmd_rev;
  const std::string build_sc = runtime->Commands()->ShortcutLabel("ide.project.build");
  const std::string stop_sc = runtime->Commands()->ShortcutLabel("ide.project.stop");
  const std::string run_sc = runtime->Commands()->ShortcutLabel("ide.project.run");
  const std::string debug_sc = runtime->Commands()->ShortcutLabel("ide.debug.start");

  return Row {
    std::move(selector_pill),
    active_has_build && build_icon
        ? View(IconButton(*build_icon, build_label)
                   .With(Enabled(can_spawn && !is_busy),
                         Tooltip(can_spawn ? WithShortcutSuffix(build_tip, build_sc) : build_unavail_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.build"); })
                   .Key("titlebar-project-build"))
        : View{},
    is_busy
        ? (stop_icon
               ? View(IconButton(*stop_icon, stop_label)
                          .With(Foreground(pal.git_deleted),
                                Tooltip(WithShortcutSuffix(stop_tip, stop_sc)))
                          .OnClick([runtime] { runtime->Projects()->StopActive(); })
                          .Key("titlebar-project-stop"))
               : View{})
        : (play_icon
               ? View(IconButton(*play_icon, run_label)
                          .With(Enabled(can_spawn && !dbg_active && active_supports_run),
                                Foreground((can_spawn && !dbg_active && active_supports_run) ? pal.git_added
                                                                                              : pal.muted_text),
                                Tooltip(!can_spawn
                                            ? run_unavail_tip
                                            : (active_supports_run ? WithShortcutSuffix(run_tip, run_sc)
                                                                   : run_unsupported_tip)))
                          .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.run"); })
                          .Key("titlebar-project-run"))
               : View{}),
    (dbg_active && stop_icon ? stop_icon : debug_icon)
        ? View(IconButton(*(dbg_active && stop_icon ? stop_icon : debug_icon),
                          dbg_active ? debug_stop_label : debug_label)
                   .With(Enabled(dbg_active || (can_spawn && active_supports_debug && !is_busy)),
                         Foreground(dbg_active ? pal.git_deleted
                                               : ((can_spawn && active_supports_debug && !is_busy) ? pal.git_added
                                                                                                   : pal.muted_text)),
                         Tooltip(dbg_active
                                     ? debug_stop_label
                                     : (!can_spawn
                                            ? run_unavail_tip
                                            : (active_supports_debug ? WithShortcutSuffix(debug_tip, debug_sc)
                                                                     : debug_unsupported_tip))))
                   .OnClick([runtime, dbg_active] {
                     if (dbg_active) {
                       (void)runtime->Commands()->Execute("ide.debug.stop");
                     } else {
                       (void)runtime->Commands()->Execute("ide.debug.start");
                     }
                   })
                   .Key("titlebar-project-debug"))
        : View{},
    has_projects && sync_icon
        ? View(IconButton(*sync_icon, sync_tip)
                   .With(Enabled(!is_busy),
                         Foreground(is_stale ? theme.colors.primary : theme.colors.on_surface_variant),
                         Tooltip(is_stale ? sync_stale_tip : sync_tip))
                   .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.project.sync"); })
                   .Key("titlebar-project-sync"))
        : View{},
    show_trailing_divider
        ? View(Row {
              Column {}.With(Frame{.width = 1.0F, .height = 14.0F}, Background{pal.hairline}),
          }.With(Padding(EdgeInsets{.top = 0.0F, .right = 1.0F, .bottom = 0.0F, .left = 4.0F}),
                 CrossAlign(CrossAxisAlignment::Center)))
        : View{},
  }.With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Center)).Key("titlebar-project-cluster");
}

[[huxerui::composable]]
View IdeTitleBar(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto wb = runtime->Workbench();
  const auto& caps = runtime->Capabilities();
  const bool left_open = detail::WorkbenchInternal::ObservableLeftVisible(*wb);
  const bool bottom_open = detail::WorkbenchInternal::ObservableBottomVisible(*wb);
  const bool right_open = detail::WorkbenchInternal::ObservableRightVisible(*wb);
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  const std::uint64_t theme_rev = runtime->Themes()->ObservableRevision();
  (void)panel_rev;
  (void)layout_rev;
  (void)theme_rev;

  const bool show_menu_bar = !caps.is_mobile && !caps.is_web;
  const bool inline_menu_bar = show_menu_bar && caps.platform_name != "macos";
  const bool is_windows = caps.platform_name == "windows";

  const bool has_left = !ui::PanelsForEffectiveZone(runtime, PanelZone::Left).empty();
  const bool has_bottom = !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();
  const bool has_right = !ui::PanelsForEffectiveZone(runtime, PanelZone::Right).empty();
  const bool has_layout_toggles = has_left || has_bottom || has_right;
  const bool has_theme_switcher = runtime->Themes()->AllThemes().size() >= 2;
  const bool has_right_chrome = has_layout_toggles || has_theme_switcher;

  const auto app_icon = ResolveHostAppIcon(runtime, inline_menu_bar ? 20.0F : 21.0F);
  const auto left_icon = ui::ResolveIdeIcon(left_open ? "panel_left_active" : "panel_left", 15.0F);
  const auto bottom_icon = ui::ResolveIdeIcon(bottom_open ? "panel_bottom_active" : "panel_bottom", 15.0F);
  const auto right_icon = ui::ResolveIdeIcon(right_open ? "panel_right_active" : "panel_right", 15.0F);

  namespace s = ::huxerui_ide::strings;
  auto zone_toggle = [&](const std::optional<VectorAsset>& icon, std::string label, bool active, PanelZone zone) -> View {
    if (!icon) {
      return View{};
    }
    // Persistent layout toggles rely on filled vs outlined glyphs + ink contrast (no noisy colored pill backgrounds).
    return IconButton(*icon, label)
        .With(
            Foreground(active ? theme.colors.on_surface : theme.colors.on_surface_variant),
            Tooltip(label)
        )
        .OnClick([wb, zone] { wb->ToggleZone(zone); });
  };

  View layout_cluster;
  if (has_layout_toggles) {
    layout_cluster = Row {
      has_left ? zone_toggle(left_icon, ui::UseIdeString(s::titlebar_toggle_left, "Toggle Left Sidebar"), left_open, PanelZone::Left) : View{},
      has_bottom ? zone_toggle(bottom_icon, ui::UseIdeString(s::titlebar_toggle_bottom, "Toggle Bottom Panel"), bottom_open, PanelZone::Bottom) : View{},
      has_right ? zone_toggle(right_icon, ui::UseIdeString(s::titlebar_toggle_right, "Toggle Right Sidebar"), right_open, PanelZone::Right) : View{},
    }.With(
        Spacing(2.0F),
        CrossAlign(CrossAxisAlignment::Center)
    );
  }

  // Integrate MenuBar directly into WindowTitleBar so Windows/Linux render a single unified
  // chrome row aligned with native caption buttons, while macOS publishes to the system menu bar
  // (returning an empty View) and retains its compact brand header beside the traffic lights.
  // When a left activity rail is present on Windows/Linux, center the brand icon within the
  // exact `activity_rail_width` column so it shares the same vertical axis as the rail icons.
  const bool align_icon_with_left_rail = inline_menu_bar && app_icon.has_value() && has_left;
  const float rail_w = std::max(36.0F, wb_style.activity_rail_width);
  View leading_cluster;
  if (inline_menu_bar) {
    if (align_icon_with_left_rail) {
      leading_cluster = Row {
        Row {
          Image(*app_icon)
              .Fit(ImageFit::Contain)
              .With(Frame{.width = 20.0F, .height = 20.0F}, Tooltip(runtime->Options().app_name)),
        }.With(
            Frame{.width = rail_w},
            MainAlign(MainAxisAlignment::Center),
            CrossAlign(CrossAxisAlignment::Center)
        ),
        ui::DesktopMenuBar(runtime),
      }.With(Spacing(0.0F), CrossAlign(CrossAxisAlignment::Center));
    } else {
      leading_cluster = Row {
        app_icon
            ? View(Image(*app_icon)
                       .Fit(ImageFit::Contain)
                       .With(Frame{.width = 20.0F, .height = 20.0F}, Tooltip(runtime->Options().app_name)))
            : View{},
        ui::DesktopMenuBar(runtime),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center));
    }
  } else {
    leading_cluster = Row {
      show_menu_bar ? ui::DesktopMenuBar(runtime) : View{},
      app_icon
          ? View(Image(*app_icon).Fit(ImageFit::Contain).With(Frame{.width = 21.0F, .height = 21.0F}))
          : View{},
      Text(runtime->Options().app_name)
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
    }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  View bar = WindowTitleBar {
    std::move(leading_cluster),
    Row {
      CommandCenterPill(runtime),
    }.With(
        Grow(),
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    ),
    Row {
      ProjectRunControlCluster(runtime, has_right_chrome),
      std::move(layout_cluster),
      ThemeSwitcherButton(runtime, 14.0F),
      is_windows && has_right_chrome
          ? View(Row {
                Column {}.With(Frame{.width = 1.0F, .height = 14.0F}, Background{pal.hairline}),
            }.With(Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = 0.0F, .left = 4.0F}),
                   CrossAlign(CrossAxisAlignment::Center)))
          : View{},
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.min_height = std::max(36.0F, wb_style.title_bar_height)},
      Padding(EdgeInsets{
          .top = 0.0F,
          .right = 10.0F,
          .bottom = 0.0F,
          .left = align_icon_with_left_rail ? 0.0F : 10.0F,
      }),
      Spacing(8.0F),
      Background{pal.rail_bg},
      SafeAreaPadding{.top = true, .right = false, .bottom = false, .left = false}
  );
  if (wb_style.show_chrome_dividers) {
    return Column {
      std::move(bar),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }
  return bar;
}

// Adaptive Shells: Expanded / Medium / Compact (driven by ambient IdeWorkbenchStyle)

[[huxerui::composable]]
View ExpandedShell(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)panel_rev;
  (void)layout_rev;

  const bool has_left_rail = !ui::PanelsForEffectiveZone(runtime, PanelZone::Left).empty();
  const bool has_right_rail = !ui::PanelsForEffectiveZone(runtime, PanelZone::Right).empty();
  const bool left_open = detail::WorkbenchInternal::ObservableLeftVisible(*wb) && has_left_rail;
  const bool right_open = detail::WorkbenchInternal::ObservableRightVisible(*wb) && has_right_rail;
  const bool bottom_open =
      detail::WorkbenchInternal::ObservableBottomVisible(*wb) && !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();

  const float left_w = detail::WorkbenchInternal::ObservableLeftWidthDp(*wb);
  const float right_w = detail::WorkbenchInternal::ObservableRightWidthDp(*wb);
  const float bottom_h = detail::WorkbenchInternal::ObservableBottomHeightDp(*wb);
  const float gap = std::max(0.0F, wb_style.panel_gap);
  const float half_gap = gap * 0.5F;

  View center_vertical = SplitLayout {
    Column {
      CenterEditorRegion(runtime, true),
    }.With(
        Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = bottom_open ? half_gap : 0.0F, .left = 0.0F}),
        Grow(),
        CrossAlign(CrossAxisAlignment::Stretch)
    ).Key("split-center-editor"),
    bottom_open
        ? Column {
            ui::DockedPanelContainer(runtime, PanelZone::Bottom),
          }.With(
              Padding(EdgeInsets{.top = half_gap, .right = 0.0F, .bottom = 0.0F, .left = 0.0F}),
              Frame{.height = bottom_h, .min_height = 116.0F, .max_height = 540.0F},
              CrossAlign(CrossAxisAlignment::Stretch)
          ).Key("split-bottom-panel")
        : View{},
  }
      .Orientation(Axis::Vertical)
      .ShowSeparators(wb_style.show_split_separators)
      .OnChanged([wb, bottom_open](const std::vector<SplitChange>& changes) {
        if (!bottom_open) {
          return;
        }
        for (const auto& ch : changes) {
          if (ch.index == 1 && ch.frame.height.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Bottom, std::clamp(*ch.frame.height, 116.0F, 540.0F));
          }
        }
      })
      .With(
          Padding(EdgeInsets{
              .top = 0.0F,
              .right = right_open ? half_gap : 0.0F,
              .bottom = 0.0F,
              .left = left_open ? half_gap : 0.0F,
          }),
          Grow()
      );

  View horizontal_workspace = SplitLayout {
    left_open
        ? Column {
            ui::DockedPanelContainer(runtime, PanelZone::Left),
          }.With(
              Padding(EdgeInsets{.top = 0.0F, .right = half_gap, .bottom = 0.0F, .left = 0.0F}),
              Frame{.width = left_w, .min_width = 186.0F, .max_width = 520.0F},
              CrossAlign(CrossAxisAlignment::Stretch)
          ).Key("split-left-panel")
        : View{},
    std::move(center_vertical).Key("split-center-col"),
    right_open
        ? Column {
            ui::DockedPanelContainer(runtime, PanelZone::Right),
          }.With(
              Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = 0.0F, .left = half_gap}),
              Frame{.width = right_w, .min_width = 186.0F, .max_width = 520.0F},
              CrossAlign(CrossAxisAlignment::Stretch)
          ).Key("split-right-panel")
        : View{},
  }
      .Orientation(Axis::Horizontal)
      .ShowSeparators(wb_style.show_split_separators)
      .OnChanged([wb, left_open, right_open](const std::vector<SplitChange>& changes) {
        const std::size_t right_idx = left_open ? 2U : 1U;
        for (const auto& ch : changes) {
          if (left_open && ch.index == 0U && ch.frame.width.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Left, std::clamp(*ch.frame.width, 186.0F, 520.0F));
          } else if (right_open && ch.index == right_idx && ch.frame.width.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Right, std::clamp(*ch.frame.width, 186.0F, 520.0F));
          }
        }
      })
      .With(
          Padding(EdgeInsets{
              .top = 0.0F,
              .right = has_right_rail ? 0.0F : gap,
              .bottom = 0.0F,
              .left = has_left_rail ? 0.0F : gap,
          }),
          Grow()
      );

  return Column {
    IdeTitleBar(runtime),
    Row {
      ui::ZoneActivityRail(runtime, PanelZone::Left).Key("rail-left"),
      std::move(horizontal_workspace).Key("split-workspace"),
      ui::ZoneActivityRail(runtime, PanelZone::Right).Key("rail-right"),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
    StatusBar(runtime),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.rail_bg}
  );
}

[[huxerui::composable]]
View MediumShell(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb_style = ui::UseIdeWorkbenchStyle();
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)panel_rev;
  (void)layout_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::ResolveIdePalette(wb_style, theme);
  const bool drawer_open = detail::WorkbenchInternal::ObservableCompactDrawerOpen(*wb);
  const bool bottom_open =
      detail::WorkbenchInternal::ObservableBottomVisible(*wb) && !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();
  const float bottom_h = detail::WorkbenchInternal::ObservableBottomHeightDp(*wb);
  const float gap = std::max(0.0F, wb_style.panel_gap);
  const float half_gap = gap * 0.5F;
  const auto menu_icon = ui::ResolveIdeIcon("menu", 16.0F);
  const auto search_icon = ui::ResolveIdeIcon("search", 15.0F);
  const auto bottom_icon = ui::ResolveIdeIcon("panel_bottom", 15.0F);

  View header = Column {
    Row {
      menu_icon ? View(IconButton(*menu_icon, "Toggle Panels").OnClick([wb] {
                    wb->SetCompactDrawerOpen(!wb->IsCompactDrawerOpen());
                  }))
                : View(Button("Panels").OnClick([wb] { wb->SetCompactDrawerOpen(!wb->IsCompactDrawerOpen()); })),
      Text(runtime->Options().app_name)
          .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Spacer().With(Grow()),
      search_icon ? View(IconButton(*search_icon, "Quick Open").OnClick([runtime] {
                      (void)runtime->Commands()->Execute("ide.quickOpen");
                    }))
                  : View{},
      !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty() && bottom_icon
          ? View(IconButton(*bottom_icon, "Toggle Bottom Panel")
                     .With(Background{bottom_open ? pal.active_bg : Color::Transparent()}, CornerRadius(5.0F))
                     .OnClick([wb] { wb->ToggleZone(PanelZone::Bottom); }))
          : View{},
      ThemeSwitcherButton(runtime, 15.0F),
    }.With(
        Frame{.height = 40.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.rail_bg},
        SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true}
    ),
    wb_style.show_chrome_dividers ? View(Divider()) : View{},
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  View content = Column {
    std::move(header),
    SplitLayout {
      Column {
        CenterEditorRegion(runtime, true),
      }.With(
          Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = bottom_open ? half_gap : 0.0F, .left = 0.0F}),
          Grow(),
          CrossAlign(CrossAxisAlignment::Stretch)
      ).Key("med-center"),
      bottom_open
          ? Column {
              ui::DockedPanelContainer(runtime, PanelZone::Bottom),
            }.With(
                Padding(EdgeInsets{.top = half_gap, .right = 0.0F, .bottom = 0.0F, .left = 0.0F}),
                Frame{.height = bottom_h, .min_height = 120.0F, .max_height = 440.0F},
                CrossAlign(CrossAxisAlignment::Stretch)
            ).Key("med-bottom")
          : View{},
    }
        .Orientation(Axis::Vertical)
        .ShowSeparators(wb_style.show_split_separators)
        .OnChanged([wb, bottom_open](const std::vector<SplitChange>& changes) {
          if (!bottom_open) {
            return;
          }
          for (const auto& ch : changes) {
            if (ch.index == 1U && ch.frame.height.has_value()) {
              wb->SetZoneExtentDp(PanelZone::Bottom, std::clamp(*ch.frame.height, 120.0F, 440.0F));
            }
          }
        })
        .With(Padding(EdgeInsets::Symmetric(gap, 0.0F)), Grow()),
    StatusBar(runtime),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.rail_bg}
  );

  return DrawerLayout(
      std::move(content),
      StartDrawer(ui::MobileDrawerContent(runtime))
          .Open(drawer_open)
          .OnOpenChanged([wb](bool next) { wb->SetCompactDrawerOpen(next); })
  );
}

[[huxerui::composable]]
View CompactShell(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = detail::WorkbenchInternal::ObservableLayoutRevision(*wb);
  (void)panel_rev;
  (void)layout_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::UseIdePalette(theme);
  const bool drawer_open = detail::WorkbenchInternal::ObservableCompactDrawerOpen(*wb);
  const bool sheet_open = detail::WorkbenchInternal::ObservableCompactBottomSheetOpen(*wb);
  const auto menu_icon = ui::ResolveIdeIcon("menu", 17.0F);
  const auto search_icon = ui::ResolveIdeIcon("search", 16.0F);
  const auto term_icon = ui::ResolveIdeIcon("terminal", 16.0F);

  View top_bar = Column {
    Row {
      menu_icon ? View(IconButton(*menu_icon, "Open Drawer").OnClick([wb] {
                    wb->SetCompactDrawerOpen(!wb->IsCompactDrawerOpen());
                  }))
                : View(Button("Menu").OnClick([wb] { wb->SetCompactDrawerOpen(!wb->IsCompactDrawerOpen()); })),
      Text(runtime->Options().app_name)
          .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      search_icon ? View(IconButton(*search_icon, "Quick Open").OnClick([runtime] {
                      (void)runtime->Commands()->Execute("ide.quickOpen");
                    }))
                  : View{},
      !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty() && term_icon
          ? View(IconButton(*term_icon, "Toggle Terminal")
                     .With(Background{sheet_open ? pal.active_bg : Color::Transparent()}, CornerRadius(5.0F))
                     .OnClick([wb] { wb->SetCompactBottomSheetOpen(!wb->IsCompactBottomSheetOpen()); }))
          : View{},
    }.With(
        Frame{.height = 44.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.rail_bg},
        SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  View sheet_body;
  if (sheet_open) {
    const auto bottom_panels = ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom);
    const std::string cur_bottom = static_cast<std::string>(detail::WorkbenchInternal::ObservableActiveBottomPanel(*wb));
    const std::string active_bottom =
        !cur_bottom.empty() ? cur_bottom : (bottom_panels.empty() ? std::string{} : bottom_panels.front().descriptor.id);
    const auto close_icon = ui::ResolveIdeIcon("close", 14.0F);
    if (!active_bottom.empty()) {
      std::string sheet_title = "Panel";
      for (const auto& reg : bottom_panels) {
        if (reg.descriptor.id == active_bottom) {
          sheet_title = ui::UseIdePanelTitle(reg);
          break;
        }
      }
      const std::string hide_panel_label = ui::UseIdeString(::huxerui_ide::strings::dock_hide_panel, "Hide Panel");
      sheet_body = Column {
        Divider(),
        Row {
          Text(std::move(sheet_title))
              .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface})
              .With(Grow()),
          close_icon ? View(IconButton(*close_icon, hide_panel_label).OnClick([wb] { wb->SetCompactBottomSheetOpen(false); }))
                     : View(Button(hide_panel_label).OnClick([wb] { wb->SetCompactBottomSheetOpen(false); })),
        }.With(Frame{.height = 30.0F},
               Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
               CrossAlign(CrossAxisAlignment::Center),
               Background{pal.chrome_bg}),
        Divider(),
        ui::LazyPanelSlot(runtime, active_bottom, true).Key("compact-sheet-" + active_bottom),
      }.With(
          Frame{.height = 240.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.sidebar_bg}
      );
    }
  }

  View content = Column {
    std::move(top_bar),
    CenterEditorRegion(runtime),
    ui::MobileSymbolAccessoryBar(runtime),
    std::move(sheet_body),
    StatusBar(runtime),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.editor_bg}
  );

  return DrawerLayout(
      std::move(content),
      StartDrawer(ui::MobileDrawerContent(runtime))
          .Open(drawer_open)
          .OnOpenChanged([wb](bool next) { wb->SetCompactDrawerOpen(next); })
  );
}

[[huxerui::composable]]
View WindowShortcutSlot(KeyChord chord, std::shared_ptr<IdeRuntime> runtime) {
  const auto window = UseWindow();
  window.OnShortcut(chord.key, chord.modifiers, [runtime, chord] {
    return runtime->Commands()->DispatchShortcut(chord.key, chord.modifiers);
  }, runtime);
  return View{};
}

[[huxerui::composable]]
View WindowShortcutHost(std::shared_ptr<IdeRuntime> runtime, bool desktop_menu_active) {
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  const std::uint64_t menu_rev = runtime->Menus()->ObservableRevision();
  (void)cmd_rev;
  (void)menu_rev;

  std::vector<KeyChord> menu_chords;
  if (desktop_menu_active) {
    menu_chords = detail::CommandInternal::CollectMenuBarBoundChords(*runtime->Commands(), *runtime->Menus());
  }

  std::vector<KeyChord> active_non_menu_chords;
  for (const auto& resolved : runtime->Commands()->AllResolvedShortcuts()) {
    for (const auto& binding : resolved.bindings) {
      if (!binding.IsSingleChord()) {
        continue;
      }
      const KeyChord chord = binding.first;
      if (std::find(menu_chords.begin(), menu_chords.end(), chord) != menu_chords.end()) {
        continue;
      }
      if (std::find(active_non_menu_chords.begin(), active_non_menu_chords.end(), chord) ==
          active_non_menu_chords.end()) {
        active_non_menu_chords.push_back(chord);
      }
    }
  }

  std::vector<View> slots;
  slots.reserve(active_non_menu_chords.size());
  for (const auto& chord : active_non_menu_chords) {
    const std::string key = "wk-" + CommandRegistry::SerializeBinding(KeyBinding::Chord(chord.key, chord.modifiers));
    slots.push_back(WindowShortcutSlot(chord, runtime).Key(key));
  }
  return Stack(std::move(slots)).With(Frame{.width = 0.0F, .height = 0.0F});
}

[[huxerui::composable]]
View AdaptiveWorkbenchRoot(std::shared_ptr<IdeRuntime> runtime) {
  const auto& caps = runtime->Capabilities();
  const ViewportClass vp = UseViewportClass();
  const bool desktop_menu_active = (vp == ViewportClass::Expanded) && !caps.is_mobile && !caps.is_web;
  View shell = vp == ViewportClass::Expanded
                   ? ExpandedShell(runtime)
                   : (vp == ViewportClass::Medium ? MediumShell(runtime) : CompactShell(runtime));
  return Stack {
    WindowShortcutHost(runtime, desktop_menu_active),
    ui::WorkbenchLifecycleHost(runtime),
    std::move(shell),
    QuickOpenOverlay(runtime),
    CommandPaletteOverlay(runtime),
    GotoLineOverlay(runtime),
    SymbolPickerOverlay(runtime),
    OpenRecentOverlay(runtime),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([runtime](const KeyEvent& ev) {
        if (runtime->Commands()->HandleKeyEvent(ev)) {
          return true;
        }
        if (ev.type == KeyEventType::Down && !ev.repeat && ev.key == Key::Escape) {
          if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*runtime);
              hooks && hooks->dismiss_overlays && hooks->dismiss_overlays()) {
            return true;
          }
        }
        return false;
      });
}

} // namespace

[[huxerui::composable]]
View IdeWorkbench(std::shared_ptr<IdeRuntime> runtime) {
  std::shared_ptr<IdeRuntime> resolved = runtime ? std::move(runtime) : UseService<IdeRuntime>();
  const std::uint64_t settings_rev = resolved->Settings()->ObservableRevision();
  (void)settings_rev;
  const auto configured_locale = ui::ResolveConfiguredLocale(resolved.get());
  const auto wb_style = ui::UseIdeWorkbenchStyle();

  View root = AdaptiveWorkbenchRoot(resolved);
  if (wb_style.compact_control_density) {
    const ThemeSpec& theme = UseTheme();
    root = ProvideEnvironment(ui::BuildCompactIdeControlEnvironment(theme, wb_style), std::move(root));
  }
  if (configured_locale) {
    root = ProvideEnvironment(*configured_locale, std::move(root));
  }
  return root;
}

} // namespace huxerui::ide
