#include <huxerui/ide/workbench.h>
#include <huxerui/ide/app.h>
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"
#include "ui/internal_ui.h"

#include <huxerui/huxerui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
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

std::string PrimaryShortcutHint(std::string_view key_label) {
#if defined(__APPLE__)
  return "⌘" + std::string(key_label);
#else
  return "Ctrl+" + std::string(key_label);
#endif
}

std::string ShiftPrimaryShortcutHint(std::string_view key_label) {
#if defined(__APPLE__)
  return "⇧⌘" + std::string(key_label);
#else
  return "Ctrl+Shift+" + std::string(key_label);
#endif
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
    std::string_view rel(doc->uri.data() + ws.active_folder_uri.size(),
                         doc->uri.size() - ws.active_folder_uri.size());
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
  } else if (const auto local = VfsRegistry::UriToLocalPath(doc->uri)) {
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
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  return Text(std::move(text))
      .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
      .LineLimit(1)
      .With(
          Padding(EdgeInsets::Symmetric(6.0F, 1.5F)),
          Background{pal.hover_bg},
          Border{.color = pal.strong_border, .width = 1.0F},
          CornerRadius(4.0F)
      );
}

[[huxerui::composable]]
View StatusActionItem(std::string label,
                      std::optional<VectorAsset> icon,
                      Color foreground,
                      std::string tooltip,
                      std::function<void()> on_click,
                      bool monospace = false,
                      std::optional<ViewHandle> anchor = std::nullopt,
                      std::optional<View> leading_override = std::nullopt) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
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

// ---------------------------------------------------------------------------
// Interactive 24dp Status Bar (Workspace, Branch Switcher, Cursor, Indent, Wrap, EOL)
// ---------------------------------------------------------------------------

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

  std::string label = "Single File";
  if (ws.mode != WorkspaceMode::L0_SingleFile) {
    label = ws.folders.empty() ? "Workspace" : ws.folders.front().name;
  }
  const bool has_folder = !ws.active_folder_uri.empty();

  return StatusActionItem(
      std::move(label),
      ui::ResolveIdeIcon("folder", 12.0F),
      theme.colors.on_surface,
      "Workspace Options",
      [runtime, menu, anchor, tasks, picker, has_folder] {
        std::vector<MenuEntry> entries;
        entries.push_back(ui::MakeIdeMenuItem("explorer", "Focus Explorer",
                                              [runtime] { runtime->Workbench()->ShowPanel("ide.explorer", false); }));
        if (picker) {
          entries.push_back(ui::MakeIdeMenuItem("folder_plus", "Open Folder...", [runtime, tasks, picker] {
            tasks.Launch([runtime, picker]() -> Task<void> {
              auto picked = co_await picker->OpenDirectoryAsync(false);
              if (picked.has_value()) {
                co_await runtime->OpenFileReferencesAsync({std::move(*picked)});
              }
            });
          }));
          entries.push_back(ui::MakeIdeMenuItem("folder_open", "Open File...", [runtime, tasks, picker] {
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
          entries.push_back(ui::MakeIdeMenuItem("close", "Close Workspace Folder", [runtime, tasks] {
            runtime->Workspace()->ResetToSingleFileMode();
            runtime->Paths()->Clear();
            runtime->Commands()->SetContext("hasWorkspace", false);
            tasks.Launch([runtime]() -> Task<void> { (void)co_await runtime->Git()->AttachWorkspaceAsync(nullptr); });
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
View StatusGitBranchBadge(std::shared_ptr<IdeRuntime> runtime,
                          State<std::string> branch_state,
                          State<bool> busy_state) {
  const std::string branch = branch_state;
  const bool busy = busy_state;
  if (branch.empty() && !busy) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  auto tasks = UseTaskScope();

  std::optional<View> spinner;
  if (busy) {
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

  if (branch.empty()) {
    return StatusActionItem(
               "Scanning Git...",
               std::nullopt,
               theme.colors.on_surface_variant,
               "Scanning Git repository...",
               {},
               false,
               std::nullopt,
               std::move(spinner)
           )
        .Key("status-git-scanning");
  }

  return StatusActionItem(
      branch,
      ui::ResolveIdeIcon("git_branch", 12.0F),
      theme.colors.on_surface_variant,
      busy ? "Scanning Git status..." : "Switch Git Branch",
      [runtime, menu, anchor, tasks] {
        tasks.Launch([runtime, menu, anchor, tasks]() -> Task<void> {
          auto res = co_await runtime->Git()->ListBranchesAsync();
          std::vector<MenuEntry> entries;
          if (res.Succeeded() && !res->empty()) {
            for (const auto& b : res.Value()) {
              if (b.is_remote) {
                continue;
              }
              const std::string name = b.name;
              entries.push_back(ui::MakeIdeMenuItem("git_branch", name,
                                                    [runtime, tasks, name] {
                                                      tasks.Launch([runtime, name]() -> Task<void> {
                                                        auto sw = co_await runtime->Git()->SwitchBranchAsync(name);
                                                        if (sw.Succeeded()) {
                                                          runtime->Workbench()->SetStatusMessage("Switched to " + name);
                                                        } else {
                                                          runtime->Workbench()->SetStatusMessage(sw.Error().message, true);
                                                        }
                                                      });
                                                    },
                                                    !b.is_current)
                                    .Checked(b.is_current));
            }
            entries.push_back(MenuSection{});
          }
          entries.push_back(ui::MakeIdeMenuItem("git", "Open Source Control",
                                                [runtime] { runtime->Workbench()->ShowPanel("ide.git", false); }));
          menu.Show(anchor, std::move(entries),
                    MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::Start}});
        });
      },
      false,
      anchor,
      std::move(spinner)
  );
}

[[huxerui::composable]]
View StatusCursorIndicator(std::shared_ptr<IdeRuntime> runtime, State<TextPosition> cursor_state) {
  const TextPosition pos = cursor_state;
  const ThemeSpec& theme = UseTheme();
  const std::string label =
      "Ln " + std::to_string(pos.line + 1) + ", Col " + std::to_string(pos.column + 1);
  return StatusActionItem(
      label,
      std::nullopt,
      theme.colors.on_surface_variant,
      "Go to Line (Ctrl+G)",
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
  const auto wb = runtime->Workbench();
  const bool word_wrap = wb->ObservableWordWrap();
  const std::uint32_t tab_size = wb->ObservableTabSize();
  const bool insert_spaces = wb->ObservableInsertSpaces();

  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto menu = UseMenu();
  const auto indent_anchor = UseViewHandle();
  const auto eol_anchor = UseViewHandle();

  const std::string indent_label = (insert_spaces ? "Spaces: " : "Tabs: ") + std::to_string(tab_size);

  for (const auto& tab : tabs) {
    if (tab.uri == active_uri) {
      const LineEnding eol = tab.line_ending;
      return Row {
        tab.is_large_file
            ? View(Text("Large")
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
            "Select Indentation",
            [wb, menu, indent_anchor, tab_size, insert_spaces] {
              std::vector<MenuEntry> entries;
              entries.push_back(MenuItem("Spaces: 2", [wb] {
                                  wb->SetInsertSpaces(true);
                                  wb->SetTabSize(2);
                                }).Checked(insert_spaces && tab_size == 2));
              entries.push_back(MenuItem("Spaces: 4", [wb] {
                                  wb->SetInsertSpaces(true);
                                  wb->SetTabSize(4);
                                }).Checked(insert_spaces && tab_size == 4));
              entries.push_back(MenuSection{});
              entries.push_back(MenuItem("Tab Size: 2", [wb] {
                                  wb->SetInsertSpaces(false);
                                  wb->SetTabSize(2);
                                }).Checked(!insert_spaces && tab_size == 2));
              entries.push_back(MenuItem("Tab Size: 4", [wb] {
                                  wb->SetInsertSpaces(false);
                                  wb->SetTabSize(4);
                                }).Checked(!insert_spaces && tab_size == 4));
              menu.Show(indent_anchor, std::move(entries),
                        MenuOptions{.placement = AnchorPlacement{AnchorSide::Above, AnchorAlignment::End}});
            },
            false,
            indent_anchor
        ),
        StatusActionItem(
            word_wrap ? "Wrap" : "No Wrap",
            std::nullopt,
            word_wrap ? theme.colors.primary : theme.colors.on_surface_variant,
            "Toggle Word Wrap (Alt+Z)",
            [runtime] { (void)runtime->Commands()->Execute("ide.view.toggleWordWrap"); }
        ),
        Text("UTF-8").Style(TextStyle{.font = Font::System(11.0F), .foreground = theme.colors.on_surface_variant}),
        StatusActionItem(
            std::string(DocumentManager::LineEndingLabel(eol)),
            std::nullopt,
            theme.colors.on_surface_variant,
            "Select End of Line Sequence",
            [runtime, active_uri, menu, eol_anchor, eol] {
              std::vector<MenuEntry> entries;
              entries.push_back(MenuItem("LF (Unix / macOS)", [runtime, active_uri] {
                                  runtime->Documents()->SetLineEnding(active_uri, LineEnding::Lf);
                                }).Checked(eol == LineEnding::Lf));
              entries.push_back(MenuItem("CRLF (Windows)", [runtime, active_uri] {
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
View StatusMessageLeaf(State<std::string> message_state, State<bool> is_error_state) {
  const std::string msg = message_state;
  if (msg.empty()) {
    return Spacer().With(Grow());
  }
  const bool is_err = is_error_state;
  const ThemeSpec& theme = UseTheme();
  return Text(msg)
      .Style(TextStyle{.font = Font::System(11.0F),
                       .foreground = is_err ? theme.colors.error : theme.colors.on_surface_variant})
      .LineLimit(1)
      .Overflow(TextOverflow::Ellipsis)
      .With(Grow());
}

[[huxerui::composable]]
View StatusBar(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto wb = runtime->Workbench();
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const float font_size = wb->ObservableEditorFontSize();
  const bool custom_zoom = std::abs(font_size - 13.5F) >= 0.25F;

  return Column {
    Divider(),
    Row {
      StatusWorkspaceBadge(runtime, runtime->Workspace()->ObservableSnapshot()),
      StatusGitBranchBadge(runtime, runtime->Git()->ObservableBranch(), runtime->Git()->ObservableBusy()),
      StatusMessageLeaf(wb->ObservableStatusMessage(), wb->ObservableStatusIsError()),
      StatusCursorIndicator(runtime, wb->ObservableActiveCursor()),
      !compact && custom_zoom
          ? StatusActionItem(
                std::to_string(static_cast<int>(font_size + 0.5F)) + "px",
                std::nullopt,
                theme.colors.primary,
                "Reset Font Size (" + PrimaryShortcutHint("0") + ")",
                [runtime] { (void)runtime->Commands()->Execute("ide.view.zoomReset"); },
                true
            )
          : View{},
      compact ? View{} : StatusDocumentMeta(runtime),
    }.With(
        Frame{.height = 24.0F},
        Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg},
        SafeAreaPadding{.top = false, .right = true, .bottom = true, .left = true}
    ),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

// ---------------------------------------------------------------------------
// Editorial Welcome Surface with Live Recent Workspaces & Files
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View WelcomeActionRow(std::string label, std::string icon_id, std::string shortcut, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto icon = ui::ResolveIdeIcon(icon_id, 15.0F);
  const Color tint = static_cast<bool>(hovered) ? theme.colors.primary : theme.colors.on_surface_variant;

  return Row {
    icon ? View(Image(*icon).Tint(tint).With(Frame{.width = 15.0F, .height = 15.0F})) : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface})
        .With(Grow()),
    shortcut.empty() ? View{} : ShortcutKeycap(std::move(shortcut)),
  }.With(
      Frame{.height = 32.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(6.0F),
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
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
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
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(6.0F),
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

[[huxerui::composable]]
View WelcomeSurface(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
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
        auto loaded = co_await store->LoadRecentsAsync(7);
        if (loaded.Succeeded()) {
          recents = std::move(loaded).Value();
        }
      });
    }
  });

  const auto nib_icon = ui::ResolveIdeIcon("nib", 44.0F);
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto grammar_count = runtime->Syntaxes()->RegisteredLanguages().size();
  const auto recent_list = static_cast<std::vector<RecentEntry>>(recents);

  std::vector<View> recent_rows;
  for (const auto& entry : recent_list) {
    recent_rows.push_back(WelcomeRecentRow(entry, [runtime, tasks, entry] {
                            tasks.Launch([runtime, entry]() -> Task<void> {
                              if (entry.is_directory) {
                                auto resolved = co_await runtime->Vfs()->ResolveAsync(entry.uri);
                                if (resolved.Succeeded()) {
                                  (void)co_await runtime->OpenWorkspaceFolderAsync(resolved.Value(), entry.remember_key);
                                }
                              } else {
                                (void)co_await runtime->Documents()->OpenUriAsync(entry.uri);
                              }
                            });
                          }).Key("recent-" + entry.uri));
  }

  View start_col = Column {
    Text("START")
        .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = pal.muted_text})
        .With(Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 4.0F, .left = 10.0F})),
    WelcomeActionRow("New File", "file_plus", PrimaryShortcutHint("N"), [runtime] {
      (void)runtime->Commands()->Execute("ide.file.newDraft");
    }),
    WelcomeActionRow("Open File...", "folder_open", {}, [runtime, tasks, picker] {
      if (!picker) return;
      tasks.Launch([runtime, picker]() -> Task<void> {
        auto picked = co_await picker->OpenFilesAsync();
        if (!picked.empty()) {
          co_await runtime->OpenFileReferencesAsync(std::move(picked));
        }
      });
    }),
    WelcomeActionRow("Open Folder...", "folder_plus", {}, [runtime, tasks, picker] {
      if (!picker) return;
      tasks.Launch([runtime, picker]() -> Task<void> {
        auto picked = co_await picker->OpenDirectoryAsync(false);
        if (picked.has_value()) {
          co_await runtime->OpenFileReferencesAsync({std::move(*picked)});
        }
      });
    }),
    WelcomeActionRow("Quick Open...", "search", PrimaryShortcutHint("P"), [runtime] {
      (void)runtime->Commands()->Execute("ide.quickOpen");
    }),
    WelcomeActionRow("Command Palette...", "command", ShiftPrimaryShortcutHint("P"), [runtime] {
      (void)runtime->Commands()->Execute("ide.commandPalette");
    }),
  }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch));

  View recents_block;
  if (!recent_rows.empty()) {
    recents_block = Column {
      Divider(),
      Text("RECENT")
          .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = pal.muted_text})
          .With(Padding(EdgeInsets{.top = 6.0F, .right = 10.0F, .bottom = 4.0F, .left = 10.0F})),
      Column(std::move(recent_rows)).With(Spacing(1.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  return Column {
    Spacer(),
    Column {
      Row {
        nib_icon
            ? View(Row {
                Image(*nib_icon).With(Frame{.width = 44.0F, .height = 44.0F}),
              }.With(
                  CornerRadius(11.0F),
                  Shadow{
                      .color = Color::Rgb(37, 74, 210, dark ? 0.36F : 0.24F),
                      .offset = {0.0F, 4.0F},
                      .blur_radius = 12.0F,
                  }
              ))
            : View{},
        Column {
          Text(runtime->Options().app_name)
              .Style(TextStyle{.font = Font::System(22.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface}),
          Text("Fast, native cross-platform code editor")
              .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant}),
        }.With(Spacing(2.0F)),
      }.With(Spacing(14.0F), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      std::move(start_col),
      std::move(recents_block),
      Text("Drop any file or folder here · " + runtime->Capabilities().platform_name +
           (grammar_count > 0 ? (" · " + std::to_string(grammar_count) + " grammars") : std::string{}))
          .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
          .With(Padding(EdgeInsets{.top = 4.0F, .right = 10.0F, .bottom = 0.0F, .left = 10.0F})),
    }.With(
        Frame{.width = 430.0F, .max_width = 460.0F},
        Padding(EdgeInsets::Symmetric(20.0F, 16.0F)),
        Spacing(12.0F),
        CrossAlign(CrossAxisAlignment::Stretch)
    ),
    Spacer(),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.editor_bg}
  );
}

// ---------------------------------------------------------------------------
// Floating Rounded Pill Tab Strip (36dp) with Full Context Menu & Pin Support
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View EditorTabItem(std::shared_ptr<IdeRuntime> runtime, DocumentTabSummary tab, bool is_active) {
  const auto hovered = UseState(false);
  const auto close_hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::GetIdePalette(dark);
  const auto menu = UseMenu();
  const auto clipboard = ui::TryUseClipboard();
  auto tasks = UseTaskScope();

  // Unified Neutral Elevated Silent Card language shared with the Activity Rail.
  const Color pill_bg = is_active
                            ? (dark ? Color::Rgb(40, 40, 48) : Color::White())
                            : (static_cast<bool>(hovered)
                                   ? (dark ? Color::Rgb(255, 255, 255, 0.055F) : Color::Rgb(15, 23, 42, 0.048F))
                                   : Color::Transparent());
  const Color pill_border =
      is_active ? (dark ? Color::Rgb(255, 255, 255, 0.085F) : Color::Rgb(15, 23, 42, 0.085F)) : Color::Transparent();
  const Color label_color =
      (is_active || static_cast<bool>(hovered)) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  const std::string scheme = VfsRegistry::ExtractScheme(tab.uri);
  const auto file_icon = scheme == "settings"
                             ? ui::ResolveIdeIcon("settings", 13.0F)
                             : (scheme == "diff" ? ui::ResolveIdeIcon("diff", 13.0F)
                                                 : ui::ResolveFileIcon(tab.display_name, false, false, 13.0F));
  const Color file_tint = scheme == "settings" || scheme == "diff"
                              ? theme.colors.primary
                              : ui::ResolveFileIconTint(tab.display_name, false, pal, theme.colors);
  const auto close_icon = ui::ResolveIdeIcon("close", 11.5F);
  const auto pin_icon = ui::ResolveIdeIcon("pin", 11.0F);
  const std::string uri = tab.uri;
  const bool show_close = is_active || static_cast<bool>(hovered);

  View trailing;
  if (tab.is_pinned && !static_cast<bool>(hovered)) {
    trailing = Row {
      pin_icon ? View(Image(*pin_icon)
                          .Tint(theme.colors.primary)
                          .With(Frame{.width = 11.0F, .height = 11.0F}))
               : View{},
    }.With(
        Frame{.width = 16.0F, .height = 16.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    );
  } else if (tab.is_dirty && !static_cast<bool>(hovered)) {
    trailing = Row {
      Column {}.With(
          Frame{.width = 6.5F, .height = 6.5F},
          Background{theme.colors.primary},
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
        Background{static_cast<bool>(close_hovered)
                       ? (dark ? Color::Rgb(255, 255, 255, 0.10F) : Color::Rgb(15, 23, 42, 0.08F))
                       : Color::Transparent()},
        CornerRadius(4.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(tab.is_pinned ? "Unpin Tab" : "Close Tab")
    )
        .OnClick([runtime, uri, pinned = tab.is_pinned] {
          if (pinned) {
            (void)runtime->Documents()->SetPinned(uri, false);
          } else {
            (void)runtime->Documents()->Close(uri);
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

  std::string tab_tooltip = ui::DisplayPathForUri(tab.uri);
  if (scheme == "diff") {
    constexpr std::string_view kGitDiffPrefix = "diff://git/";
    if (tab.uri.starts_with(kGitDiffPrefix)) {
      tab_tooltip = tab.uri.substr(kGitDiffPrefix.size()) + " (HEAD ↔ Working Tree)";
    }
  } else if (scheme == "settings") {
    tab_tooltip = "Settings";
  }

  View pill = Row {
    file_icon ? View(Image(*file_icon).Tint(file_tint).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(tab.display_name)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_active ? FontWeight::Medium : FontWeight::Regular),
                         .foreground = label_color})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Frame{.max_width = 210.0F}),
    std::move(trailing),
  }.With(
      Frame{.height = 26.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 9.0F}),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pill_bg},
      Border{.color = pill_border, .width = is_active ? 1.0F : 0.0F},
      CornerRadius(7.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tab_tooltip))
  );
  if (is_active) {
    pill = std::move(pill).With(Shadow{
        .color = dark ? Color::Rgb(0, 0, 0, 0.30F) : Color::Rgb(15, 23, 42, 0.075F),
        .offset = {0.0F, 1.0F},
        .blur_radius = dark ? 4.0F : 3.0F,
    });
  }

  return std::move(pill)
      .OnClick([runtime, uri] { (void)runtime->Documents()->SetActive(uri); })
      .On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, tasks, tab](Point pt) {
        const std::string u = tab.uri;
        const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
        std::vector<MenuEntry> entries;
        entries.push_back(ui::MakeIdeMenuItem("close", "Close", [runtime, u] { (void)runtime->Documents()->Close(u); }));
        entries.push_back(MenuItem("Close Others", [runtime, u] { (void)runtime->Documents()->CloseOthers(u); }));
        entries.push_back(MenuItem("Close to the Right", [runtime, u] { (void)runtime->Documents()->CloseToRight(u); }));
        entries.push_back(MenuItem("Close Saved", [runtime] { (void)runtime->Documents()->CloseSaved(); }));
        entries.push_back(MenuItem("Close All", [runtime] { (void)runtime->Documents()->CloseAll(true); }));
        entries.push_back(MenuSection{});
        entries.push_back(ui::MakeIdeMenuItem(
            "save",
            "Save",
            [runtime, tasks, u] {
              tasks.Launch([runtime, u]() -> Task<void> {
                (void)runtime->Documents()->SetActive(u);
                (void)runtime->Commands()->Execute("ide.file.save");
                co_return;
              });
            },
            tab.is_dirty && !tab.is_read_only
        ));
        entries.push_back(ui::MakeIdeMenuItem(
            tab.is_pinned ? "pin_off" : "pin",
            tab.is_pinned ? "Unpin Tab" : "Pin Tab",
            [runtime, u, next = !tab.is_pinned] { (void)runtime->Documents()->SetPinned(u, next); }
        ));
        entries.push_back(MenuSection{});
        entries.push_back(ui::MakeIdeMenuItem("copy", "Copy Path", [runtime, clipboard, u] {
          ui::CopyTextWithFeedback(runtime, clipboard, ui::DisplayPathForUri(u), "file path");
        }));
        entries.push_back(MenuItem("Copy Relative Path", [runtime, clipboard, u] {
          ui::CopyTextWithFeedback(runtime, clipboard, ui::RelativePathForUri(runtime, u), "relative path");
        }));
        entries.push_back(ui::MakeIdeMenuItem("folder_tree", "Reveal in Explorer",
                                              [runtime, u] { runtime->Workbench()->RevealInExplorer(u); }, has_ws));

        const std::string ext = VfsRegistry::ExtractExtension(u);
        if (const auto custom = runtime->DocumentViews()->MatchDocument(u, ext);
            custom && custom->descriptor.supports_split) {
          auto wb = runtime->Workbench();
          const auto cur = wb->GetDocumentViewMode(u, DocumentViewMode::Split);
          entries.push_back(MenuSection{});
          entries.push_back(MenuItem("View Mode", std::vector<MenuEntry>{
              MenuItem("Source Code", [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Source); })
                  .Checked(cur == DocumentViewMode::Source),
              MenuItem("Split Preview", [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Split); })
                  .Checked(cur == DocumentViewMode::Split),
              MenuItem("Preview Only", [wb, u] { wb->SetDocumentViewMode(u, DocumentViewMode::Preview); })
                  .Checked(cur == DocumentViewMode::Preview),
          }));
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
View EditorTabBar(std::shared_ptr<IdeRuntime> runtime) {
  const auto tabs = static_cast<std::vector<DocumentTabSummary>>(runtime->Documents()->ObservableTabs());
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const std::uint64_t vm_rev = runtime->Workbench()->ObservableViewModeRevision();
  (void)vm_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto menu = UseMenu();
  const auto more_anchor = UseViewHandle();

  if (tabs.empty()) {
    return View{};
  }

  std::vector<View> items;
  items.reserve(tabs.size());
  for (const auto& tab : tabs) {
    items.push_back(EditorTabItem(runtime, tab, tab.uri == active_uri).Key("editor-tab-" + tab.uri));
  }

  // Show sleek icon-only view mode switcher (Source / Split / Preview) when active document matches a custom viewer.
  View mode_controls;
  if (!active_uri.empty()) {
    const std::string ext = VfsRegistry::ExtractExtension(active_uri);
    if (const auto custom = runtime->DocumentViews()->MatchDocument(active_uri, ext)) {
      const DocumentViewMode default_mode =
          custom->descriptor.supports_split ? DocumentViewMode::Split : DocumentViewMode::Preview;
      const DocumentViewMode current = runtime->Workbench()->GetDocumentViewMode(active_uri, default_mode);
      auto wb = runtime->Workbench();
      if (custom->descriptor.supports_split) {
        const std::size_t idx =
            current == DocumentViewMode::Source ? 0U : (current == DocumentViewMode::Split ? 1U : 2U);
        mode_controls = ui::IdeIconSegmentGroup(
            {
                {.icon_id = "view_source", .tooltip = "Source Code", .key = "view-mode-source"},
                {.icon_id = "view_split", .tooltip = "Split Preview", .key = "view-mode-split"},
                {.icon_id = "view_preview", .tooltip = "Preview Only", .key = "view-mode-preview"},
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
      } else if (VfsRegistry::ExtractScheme(active_uri) != "diff" &&
                 VfsRegistry::ExtractScheme(active_uri) != "settings") {
        const std::size_t idx = current == DocumentViewMode::Source ? 0U : 1U;
        mode_controls = ui::IdeIconSegmentGroup(
            {
                {.icon_id = "view_source", .tooltip = "Source Code", .key = "view-mode-source"},
                {.icon_id = "view_preview", .tooltip = "Preview", .key = "view-mode-preview"},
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

  const auto plus_icon = ui::ResolveIdeIcon("plus", 14.0F);
  const auto more_icon = ui::ResolveIdeIcon("ellipsis", 14.0F);
  View new_btn = plus_icon ? View(IconButton(*plus_icon, "New Untitled File")
                                      .With(Tooltip("New File (" + PrimaryShortcutHint("N") + ")"))
                                      .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.file.newDraft"); }))
                           : View(Button("+").OnClick([runtime] {
                               (void)runtime->Commands()->Execute("ide.file.newDraft");
                             }));
  View more_btn;
  if (more_icon) {
    more_btn = IconButton(*more_icon, "More Editor Actions")
                   .With(more_anchor, Tooltip("More Editor Actions"))
                   .OnClick([runtime, menu, more_anchor, active_uri] {
                     std::vector<MenuEntry> entries;
                     entries.push_back(ui::MakeIdeMenuItem("save", "Save All", [runtime] {
                       (void)runtime->Commands()->Execute("ide.file.saveAll");
                     }));
                     entries.push_back(ui::MakeIdeMenuItem("undo", "Reopen Closed Tab",
                                                           [runtime] {
                                                             (void)runtime->Commands()->Execute("ide.file.reopenClosed");
                                                           },
                                                           runtime->Documents()->CanReopenClosedTab()));
                     entries.push_back(ui::MakeIdeMenuItem("search", "Find in File...", [runtime] {
                       (void)runtime->Commands()->Execute("ide.edit.find");
                     }));
                     entries.push_back(ui::MakeIdeMenuItem("wrap", "Toggle Word Wrap", [runtime] {
                       (void)runtime->Commands()->Execute("ide.view.toggleWordWrap");
                     }));
                     entries.push_back(MenuSection{});
                     entries.push_back(MenuItem("Close Others", [runtime, active_uri] {
                       if (!active_uri.empty()) (void)runtime->Documents()->CloseOthers(active_uri);
                     }));
                     entries.push_back(MenuItem("Close Saved", [runtime] { (void)runtime->Documents()->CloseSaved(); }));
                     entries.push_back(ui::MakeIdeMenuItem("close", "Close All Tabs", [runtime] {
                       (void)runtime->Documents()->CloseAll(true);
                     }));
                     menu.Show(more_anchor, std::move(entries));
                   });
  }

  return Column {
    Row {
      Row {
        ScrollView(
            Row(std::move(items)).With(
                Frame{.height = 36.0F},
                Padding(EdgeInsets{.top = 0.0F, .right = 4.0F, .bottom = 0.0F, .left = 6.0F}),
                Spacing(4.0F),
                CrossAlign(CrossAxisAlignment::Center)
            )
        )
            .ScrollAxis(Axis::Horizontal)
            .With(Grow(), Frame{.height = 36.0F}),
      }.With(Grow(), Frame{.height = 36.0F}, CrossAlign(CrossAxisAlignment::Center))
          .On<ViewEvents::ContextMenuRequested>([runtime, menu](Point pt) {
            std::vector<MenuEntry> entries;
            entries.push_back(ui::MakeIdeMenuItem("file_plus", "New File", [runtime] {
              (void)runtime->Commands()->Execute("ide.file.newDraft");
            }));
            entries.push_back(ui::MakeIdeMenuItem(
                "undo", "Reopen Closed Tab",
                [runtime] { (void)runtime->Commands()->Execute("ide.file.reopenClosed"); },
                runtime->Documents()->CanReopenClosedTab()));
            entries.push_back(MenuSection{});
            entries.push_back(MenuItem("Close Saved Tabs", [runtime] { (void)runtime->Documents()->CloseSaved(); }));
            entries.push_back(ui::MakeIdeMenuItem("close", "Close All Tabs", [runtime] {
              (void)runtime->Documents()->CloseAll(true);
            }));
            menu.ShowAt(pt, std::move(entries));
          }),
      Row {
        std::move(mode_controls),
        std::move(new_btn),
        std::move(more_btn),
      }.With(
          Frame{.height = 36.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center)
      ),
    }.With(
        Frame{.height = 36.0F},
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

// ---------------------------------------------------------------------------
// Interactive Breadcrumb Bar (Click Folder -> Sibling Files Menu)
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View BreadcrumbSegmentButton(std::shared_ptr<IdeRuntime> runtime,
                             std::string active_uri,
                             BreadcrumbSegment seg,
                             std::optional<VectorAsset> file_icon,
                             Color file_tint) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto menu = UseMenu();
  const auto anchor = UseViewHandle();
  const auto clipboard = ui::TryUseClipboard();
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
      .OnClick([runtime, active_uri, seg, menu, anchor, clipboard, tasks] {
        if (seg.is_file) {
          const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
          std::vector<MenuEntry> entries;
          entries.push_back(ui::MakeIdeMenuItem("copy", "Copy Path", [runtime, clipboard, active_uri] {
            ui::CopyTextWithFeedback(runtime, clipboard, ui::DisplayPathForUri(active_uri), "file path");
          }));
          entries.push_back(MenuItem("Copy Relative Path", [runtime, clipboard, active_uri] {
            ui::CopyTextWithFeedback(runtime, clipboard, ui::RelativePathForUri(runtime, active_uri), "relative path");
          }));
          entries.push_back(ui::MakeIdeMenuItem("folder_tree", "Reveal in Explorer",
                                                [runtime, active_uri] { runtime->Workbench()->RevealInExplorer(active_uri); },
                                                has_ws));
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

[[huxerui::composable]]
View EditorBreadcrumbBar(std::shared_ptr<IdeRuntime> runtime, std::string active_uri) {
  const std::uint64_t settings_rev = runtime->Settings()->ObservableRevision();
  (void)settings_rev;
  const auto doc = runtime->Documents()->Find(active_uri);
  const std::string scheme = VfsRegistry::ExtractScheme(active_uri);
  const bool show_breadcrumbs = runtime->Settings()->GetBool("workbench.showBreadcrumbs", true);
  if (!doc || !show_breadcrumbs || scheme == "diff" || scheme == "settings") {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto segments = BuildBreadcrumbSegments(runtime, doc);
  const auto chev = ui::ResolveIdeIcon("chevron_right", 11.0F);
  const auto file_icon = ui::ResolveFileIcon(doc->display_name, false, false, 12.5F);
  const Color file_tint = ui::ResolveFileIconTint(doc->display_name, false, pal, theme.colors);

  std::vector<View> crumbs;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i > 0) {
      crumbs.push_back(chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                            : View(Text("/").Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})));
    }
    crumbs.push_back(BreadcrumbSegmentButton(runtime, active_uri, segments[i], file_icon, file_tint)
                         .Key("crumb-" + std::to_string(i) + "-" + segments[i].label));
  }

  return Column {
    Row {
      Row(std::move(crumbs)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center), Grow()),
      doc->is_read_only
          ? View(Text("Read-Only")
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = theme.colors.on_surface_variant})
                     .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                           Background{pal.hover_bg},
                           CornerRadius(3.0F)))
          : View{},
    }.With(
        Frame{.height = 24.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.editor_bg}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View CenterEditorRegion(std::shared_ptr<IdeRuntime> runtime) {
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  const std::uint64_t vm_rev = runtime->Workbench()->ObservableViewModeRevision();
  (void)vm_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  auto tasks = UseTaskScope();
  auto split_ratio = UseState(0.5F);

  View body;
  if (active_uri.empty()) {
    body = WelcomeSurface(runtime);
  } else {
    const std::string ext = VfsRegistry::ExtractExtension(active_uri);
    const auto custom = runtime->DocumentViews()->MatchDocument(active_uri, ext);
    if (custom && custom->factory) {
      const DocumentViewMode default_mode =
          custom->descriptor.supports_split ? DocumentViewMode::Split : DocumentViewMode::Preview;
      const DocumentViewMode mode = runtime->Workbench()->GetDocumentViewMode(active_uri, default_mode);
      if (mode == DocumentViewMode::Preview) {
        body = custom->factory(runtime, active_uri);
      } else if (mode == DocumentViewMode::Split && custom->descriptor.supports_split) {
        const float ratio = std::clamp(static_cast<float>(split_ratio), 0.2F, 0.8F);
        body = SplitLayout {
          ui::IdeCodeEditorSurface(runtime, active_uri).With(Grow(ratio)).Key("src-" + active_uri),
          custom->factory(runtime, active_uri).With(Grow(1.0F - ratio)).Key("preview-" + active_uri),
        }
            .Orientation(Axis::Horizontal)
            .ShowSeparators(true)
            .OnChanged([split_ratio](const std::vector<SplitChange>& changes) {
              float w0 = -1.0F;
              float w1 = -1.0F;
              for (const auto& ch : changes) {
                if (ch.index == 0U && ch.grow.factor > 0.0F) {
                  w0 = ch.grow.factor;
                } else if (ch.index == 1U && ch.grow.factor > 0.0F) {
                  w1 = ch.grow.factor;
                }
              }
              if (w0 > 0.0F && w1 > 0.0F) {
                split_ratio = std::clamp(w0 / (w0 + w1), 0.2F, 0.8F);
              }
            })
            .With(Grow());
      } else {
        body = ui::IdeCodeEditorSurface(runtime, active_uri).Key("src-" + active_uri);
      }
    } else {
      body = ui::IdeCodeEditorSurface(runtime, active_uri).Key("src-" + active_uri);
    }
  }

  return Column {
    EditorTabBar(runtime),
    active_uri.empty() ? View{} : EditorBreadcrumbBar(runtime, active_uri),
    std::move(body),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.editor_bg},
      FileDropTarget::Accepts({.entry_type = std::nullopt})
  ).On<FileDropEvents::Dropped>([runtime, tasks](const std::vector<FileReference>& files, const ExternalDropEvent&) {
    tasks.Launch([runtime, dropped = files]() mutable -> Task<void> {
      co_await runtime->OpenFileReferencesAsync(std::move(dropped));
    });
  });
}

// ---------------------------------------------------------------------------
// Keyboard-Driven Spotlight Overlays: Quick Open, Command Palette, Go to Line
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View PaletteRowItem(std::string primary,
                    std::string secondary,
                    std::optional<VectorAsset> icon,
                    Color icon_tint,
                    std::string shortcut,
                    bool selected,
                    std::function<void()> on_click,
                    std::function<void()> on_hover) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const bool lit = selected || static_cast<bool>(hovered);

  return Row {
    Column {}.With(
        Frame{.width = 2.0F, .height = 18.0F},
        Background{selected ? theme.colors.primary : Color::Transparent()},
        CornerRadius(1.0F)
    ),
    icon ? View(Image(*icon).Tint(icon_tint).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
    Text(std::move(primary))
        .Style(TextStyle{.font = Font::System(12.5F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1),
    secondary.empty()
        ? Spacer().With(Grow())
        : View(Text(std::move(secondary))
                   .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                   .LineLimit(1)
                   .Overflow(TextOverflow::StartEllipsis)
                   .With(Grow())),
    shortcut.empty() ? View{} : ShortcutKeycap(std::move(shortcut)),
  }.With(
      Frame{.height = 30.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 0.0F, .left = 6.0F}),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{selected ? pal.active_bg : (lit ? pal.hover_bg : Color::Transparent())},
      CornerRadius(5.0F),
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

[[huxerui::composable]]
View QuickOpenOverlay(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const bool visible = wb->ObservableQuickOpenVisible();
  if (!visible) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::GetIdePalette(dark);
  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto focus = UseViewHandle();
  auto tasks = UseTaskScope();
  Lifecycle([focus] { focus.RequestFocus(); });

  const std::string query_text = query->text;
  const auto matches = runtime->Paths()->Search(query_text, 25);
  const std::size_t count = matches.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  auto open_selected = [runtime, wb, tasks, matches, active_idx] {
    if (matches.empty() || active_idx >= matches.size()) {
      return;
    }
    const std::string uri = matches[active_idx].entry.uri;
    wb->SetQuickOpenVisible(false);
    tasks.Launch([runtime, uri]() -> Task<void> {
      (void)co_await runtime->Documents()->OpenUriAsync(uri);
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
                       [runtime, wb, tasks, uri] {
                         wb->SetQuickOpenVisible(false);
                         tasks.Launch([runtime, uri]() -> Task<void> {
                           (void)co_await runtime->Documents()->OpenUriAsync(uri);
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
        Row {
          search_icon
              ? View(Image(*search_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
              : View{},
          TextField(query)
              .Placeholder("Go to file by name...")
              .OnChanged([query, selected_idx](const TextEditingValue& next) {
                query = next;
                selected_idx = 0U;
              })
              .OnSubmitted(open_selected)
              .With(focus, Grow()),
          ShortcutKeycap("Esc"),
        }.With(
            Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center)
        ),
        Divider(),
        rows.empty()
            ? View(Text("No indexed workspace files yet. Open a folder to search files.")
                       .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                       .With(Padding(EdgeInsets::Symmetric(14.0F, 16.0F))))
            : View(ScrollView(Column(std::move(rows))
                                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                                        Spacing(1.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)))
                       .With(Frame{.max_height = 340.0F}, ScrollBar())),
        Divider(),
        Row {
          Text(std::to_string(count) + " file" + (count == 1 ? "" : "s"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text("↑↓ navigate · ↵ open · esc close")
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 560.0F, .max_width = 600.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          Border{.color = pal.strong_border, .width = 1.0F},
          CornerRadius(10.0F),
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.62F : 0.22F), .offset = {0.0F, 10.0F}, .blur_radius = 30.0F}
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
  const bool visible = wb->ObservableCommandPaletteVisible();
  if (!visible) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::GetIdePalette(dark);
  auto query = UseState(TextEditingValue{});
  auto selected_idx = UseState<std::size_t>(0);
  auto focus = UseViewHandle();
  Lifecycle([focus] { focus.RequestFocus(); });

  const std::string filter = LowerAscii(query->text);
  const auto cmd_icon = ui::ResolveIdeIcon("command", 14.0F);

  std::vector<CommandDescriptor> filtered;
  for (const auto& cmd : runtime->Commands()->AvailableCommands()) {
    const std::string full = cmd.category.empty() ? cmd.title : (cmd.category + ": " + cmd.title);
    if (!filter.empty() && LowerAscii(full).find(filter) == std::string::npos &&
        LowerAscii(cmd.id).find(filter) == std::string::npos) {
      continue;
    }
    filtered.push_back(cmd);
  }
  const std::size_t count = filtered.size();
  const std::size_t active_idx = count == 0 ? 0U : std::min<std::size_t>(selected_idx, count - 1);

  auto run_selected = [runtime, wb, filtered, active_idx] {
    if (filtered.empty() || active_idx >= filtered.size()) {
      return;
    }
    const std::string id = filtered[active_idx].id;
    wb->SetCommandPaletteVisible(false);
    (void)runtime->Commands()->Execute(id);
  };

  std::vector<View> rows;
  rows.reserve(filtered.size());
  for (std::size_t i = 0; i < filtered.size(); ++i) {
    const auto& cmd = filtered[i];
    const std::string id = cmd.id;
    rows.push_back(PaletteRowItem(
                       cmd.title,
                       cmd.category,
                       cmd_icon,
                       theme.colors.on_surface_variant,
                       cmd.shortcut_label,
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
        Row {
          cmd_icon
              ? View(Image(*cmd_icon).Tint(theme.colors.primary).With(Frame{.width = 15.0F, .height = 15.0F}))
              : View{},
          TextField(query)
              .Placeholder("Type a command...")
              .OnChanged([query, selected_idx](const TextEditingValue& next) {
                query = next;
                selected_idx = 0U;
              })
              .OnSubmitted(run_selected)
              .With(focus, Grow()),
          ShortcutKeycap("Esc"),
        }.With(
            Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center)
        ),
        Divider(),
        ScrollView(Column(std::move(rows))
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)),
                             Spacing(1.0F),
                             CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Frame{.max_height = 360.0F}, ScrollBar()),
        Divider(),
        Row {
          Text(std::to_string(count) + " command" + (count == 1 ? "" : "s"))
              .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
              .With(Grow()),
          Text("↑↓ navigate · ↵ run · esc close")
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text}),
        }.With(Padding(EdgeInsets::Symmetric(12.0F, 5.0F)), Background{pal.chrome_bg}),
      }.With(
          Frame{.width = 560.0F, .max_width = 600.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          Border{.color = pal.strong_border, .width = 1.0F},
          CornerRadius(10.0F),
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.62F : 0.22F), .offset = {0.0F, 10.0F}, .blur_radius = 30.0F}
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
  const bool visible = wb->ObservableGotoLineVisible();
  if (!visible) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ui::GetIdePalette(dark);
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
        Row {
          Text(":")
              .Style(TextStyle{.font = Font::Monospace(14.0F).WithWeight(FontWeight::Bold),
                               .foreground = theme.colors.primary}),
          TextField(input)
              .Placeholder("Go to line (e.g. 42 or 42:10)...")
              .OnChanged([input](const TextEditingValue& v) { input = v; })
              .OnSubmitted(commit_goto)
              .With(focus, Grow()),
          ShortcutKeycap("↵"),
        }.With(
            Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center)
        ),
      }.With(
          Frame{.width = 380.0F, .max_width = 420.0F},
          CrossAlign(CrossAxisAlignment::Stretch),
          Background{pal.elevated_bg},
          Border{.color = pal.strong_border, .width = 1.0F},
          CornerRadius(10.0F),
          Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.56F : 0.20F), .offset = {0.0F, 8.0F}, .blur_radius = 24.0F}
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

// ---------------------------------------------------------------------------
// Integrated Native Desktop Title Bar (36dp WindowTitleBar + Command Center)
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View CommandCenterPill(std::shared_ptr<IdeRuntime> runtime) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const WorkspaceSnapshot ws = runtime->Workspace()->ObservableSnapshot();
  const auto search_icon = ui::ResolveIdeIcon("search", 13.0F);

  std::string caption = runtime->Options().app_name;
  if (!ws.folders.empty()) {
    caption = ws.folders.front().name;
  }

  return Row {
    search_icon
        ? View(Image(*search_icon).Tint(pal.muted_text).With(Frame{.width = 13.0F, .height = 13.0F}))
        : View{},
    Text(caption + " — Quick Open")
        .Style(TextStyle{.font = Font::System(12.0F),
                         .foreground = static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    Text(PrimaryShortcutHint("P"))
        .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}),
  }.With(
      Frame{.width = 340.0F, .height = 24.0F, .max_width = 420.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : pal.input_bg},
      Border{.color = pal.hairline, .width = 1.0F},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip("Quick Open File (" + PrimaryShortcutHint("P") + ")")
  )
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
View IdeTitleBar(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto wb = runtime->Workbench();
  const bool dark = wb->ObservableDarkTheme();
  const bool left_open = wb->ObservableLeftVisible();
  const bool bottom_open = wb->ObservableBottomVisible();
  const bool right_open = wb->ObservableRightVisible();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = wb->ObservableLayoutRevision();
  (void)panel_rev;
  (void)layout_rev;

  const bool has_left = !ui::PanelsForEffectiveZone(runtime, PanelZone::Left).empty();
  const bool has_bottom = !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();
  const bool has_right = !ui::PanelsForEffectiveZone(runtime, PanelZone::Right).empty();

  const auto nib_icon = ui::ResolveIdeIcon("nib", 21.0F);
  const auto left_icon = ui::ResolveIdeIcon(left_open ? "panel_left_active" : "panel_left", 15.0F);
  const auto bottom_icon = ui::ResolveIdeIcon(bottom_open ? "panel_bottom_active" : "panel_bottom", 15.0F);
  const auto right_icon = ui::ResolveIdeIcon(right_open ? "panel_right_active" : "panel_right", 15.0F);
  const auto theme_icon = ui::ResolveIdeIcon(dark ? "sun" : "moon", 14.0F);

  auto zone_toggle = [&](const std::optional<VectorAsset>& icon, const char* label, bool active, PanelZone zone) -> View {
    if (!icon) {
      return View{};
    }
    return IconButton(*icon, label)
        .With(
            Foreground(active ? theme.colors.on_surface : theme.colors.on_surface_variant),
            Tooltip(label)
        )
        .OnClick([wb, zone] { wb->ToggleZone(zone); });
  };

  return Column {
    WindowTitleBar {
      Row {
        nib_icon
            ? View(Image(*nib_icon).With(Frame{.width = 21.0F, .height = 21.0F}))
            : View{},
        Text(runtime->Options().app_name)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface}),
      }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
      Spacer().With(Grow()),
      CommandCenterPill(runtime),
      Spacer().With(Grow()),
      Row {
        has_left ? zone_toggle(left_icon, "Toggle Left Sidebar", left_open, PanelZone::Left) : View{},
        has_bottom ? zone_toggle(bottom_icon, "Toggle Bottom Panel", bottom_open, PanelZone::Bottom) : View{},
        has_right ? zone_toggle(right_icon, "Toggle Right Sidebar", right_open, PanelZone::Right) : View{},
        (has_left || has_bottom || has_right) ? View(Divider(Axis::Vertical).With(Frame{.height = 14.0F})) : View{},
        theme_icon
            ? View(IconButton(*theme_icon, "Toggle Theme")
                       .With(Tooltip(dark ? "Switch to Light Theme" : "Switch to Dark Theme"))
                       .OnClick([runtime] { (void)runtime->Commands()->Execute("ide.view.toggleTheme"); }))
            : View{},
      }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(
        Frame{.height = 36.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(8.0F),
        Background{pal.rail_bg},
        SafeAreaPadding{.top = true, .right = false, .bottom = false, .left = false}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));
}

// ---------------------------------------------------------------------------
// Adaptive Shells: Expanded / Medium / Compact
// ---------------------------------------------------------------------------

[[huxerui::composable]]
View ExpandedShell(std::shared_ptr<IdeRuntime> runtime) {
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const auto wb = runtime->Workbench();
  const bool show_menu_bar = !runtime->Capabilities().is_mobile && !runtime->Capabilities().is_web;
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = wb->ObservableLayoutRevision();
  (void)panel_rev;
  (void)layout_rev;

  const bool left_open = wb->ObservableLeftVisible() && !ui::PanelsForEffectiveZone(runtime, PanelZone::Left).empty();
  const bool right_open = wb->ObservableRightVisible() && !ui::PanelsForEffectiveZone(runtime, PanelZone::Right).empty();
  const bool bottom_open =
      wb->ObservableBottomVisible() && !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();

  const float left_w = wb->ObservableLeftWidthDp();
  const float right_w = wb->ObservableRightWidthDp();
  const float bottom_h = wb->ObservableBottomHeightDp();

  View center_vertical = SplitLayout {
    CenterEditorRegion(runtime).With(Grow()).Key("split-center-editor"),
    bottom_open
        ? ui::DockedPanelContainer(runtime, PanelZone::Bottom)
              .With(Frame{.height = bottom_h, .min_height = 110.0F, .max_height = 540.0F})
              .Key("split-bottom-panel")
        : View{},
  }
      .Orientation(Axis::Vertical)
      .ShowSeparators(true)
      .OnChanged([wb, bottom_open](const std::vector<SplitChange>& changes) {
        if (!bottom_open) {
          return;
        }
        for (const auto& ch : changes) {
          if (ch.index == 1 && ch.frame.height.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Bottom, std::clamp(*ch.frame.height, 110.0F, 540.0F));
          }
        }
      })
      .With(Grow());

  View horizontal_workspace = SplitLayout {
    left_open
        ? ui::DockedPanelContainer(runtime, PanelZone::Left)
              .With(Frame{.width = left_w, .min_width = 180.0F, .max_width = 520.0F})
              .Key("split-left-panel")
        : View{},
    std::move(center_vertical).Key("split-center-col"),
    right_open
        ? ui::DockedPanelContainer(runtime, PanelZone::Right)
              .With(Frame{.width = right_w, .min_width = 180.0F, .max_width = 520.0F})
              .Key("split-right-panel")
        : View{},
  }
      .Orientation(Axis::Horizontal)
      .ShowSeparators(true)
      .OnChanged([wb, left_open, right_open](const std::vector<SplitChange>& changes) {
        const std::size_t right_idx = left_open ? 2U : 1U;
        for (const auto& ch : changes) {
          if (left_open && ch.index == 0U && ch.frame.width.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Left, std::clamp(*ch.frame.width, 180.0F, 520.0F));
          } else if (right_open && ch.index == right_idx && ch.frame.width.has_value()) {
            wb->SetZoneExtentDp(PanelZone::Right, std::clamp(*ch.frame.width, 180.0F, 520.0F));
          }
        }
      })
      .With(Grow());

  return Column {
    show_menu_bar ? ui::DesktopMenuBar(runtime) : View{},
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
      Background{pal.editor_bg}
  );
}

[[huxerui::composable]]
View MediumShell(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = wb->ObservableLayoutRevision();
  (void)panel_rev;
  (void)layout_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const bool drawer_open = wb->ObservableCompactDrawerOpen();
  const bool bottom_open =
      wb->ObservableBottomVisible() && !ui::PanelsForEffectiveZone(runtime, PanelZone::Bottom).empty();
  const float bottom_h = wb->ObservableBottomHeightDp();
  const auto menu_icon = ui::ResolveIdeIcon("menu", 16.0F);
  const auto search_icon = ui::ResolveIdeIcon("search", 15.0F);
  const auto bottom_icon = ui::ResolveIdeIcon("panel_bottom", 15.0F);
  const auto theme_icon = ui::ResolveIdeIcon(wb->ObservableDarkTheme() ? "sun" : "moon", 15.0F);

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
      theme_icon ? View(IconButton(*theme_icon, "Toggle Theme").OnClick([runtime] {
                     (void)runtime->Commands()->Execute("ide.view.toggleTheme");
                   }))
                 : View{},
    }.With(
        Frame{.height = 40.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.rail_bg},
        SafeAreaPadding{.top = true, .right = true, .bottom = false, .left = true}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  View content = Column {
    std::move(header),
    SplitLayout {
      CenterEditorRegion(runtime).With(Grow()).Key("med-center"),
      bottom_open
          ? ui::DockedPanelContainer(runtime, PanelZone::Bottom)
                .With(Frame{.height = bottom_h, .min_height = 120.0F, .max_height = 440.0F})
                .Key("med-bottom")
          : View{},
    }
        .Orientation(Axis::Vertical)
        .ShowSeparators(true)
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
        .With(Grow()),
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
View CompactShell(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const std::uint64_t panel_rev = runtime->Panels()->ObservableRevision();
  const std::uint64_t layout_rev = wb->ObservableLayoutRevision();
  (void)panel_rev;
  (void)layout_rev;
  const ThemeSpec& theme = UseTheme();
  const auto pal = ui::GetIdePalette(theme.brightness == ThemeBrightness::Dark);
  const bool drawer_open = wb->ObservableCompactDrawerOpen();
  const bool sheet_open = wb->ObservableCompactBottomSheetOpen();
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
    const std::string cur_bottom = static_cast<std::string>(wb->ObservableActiveBottomPanel());
    const std::string active_bottom =
        !cur_bottom.empty() ? cur_bottom : (bottom_panels.empty() ? std::string{} : bottom_panels.front().descriptor.id);
    const auto close_icon = ui::ResolveIdeIcon("close", 14.0F);
    if (!active_bottom.empty()) {
      std::string sheet_title = "PANEL";
      for (const auto& reg : bottom_panels) {
        if (reg.descriptor.id == active_bottom) {
          sheet_title.clear();
          for (const char ch : reg.descriptor.title) {
            sheet_title.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
          }
          break;
        }
      }
      sheet_body = Column {
        Divider(),
        Row {
          Text(std::move(sheet_title))
              .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface_variant})
              .With(Grow()),
          close_icon ? View(IconButton(*close_icon, "Hide Panel").OnClick([wb] { wb->SetCompactBottomSheetOpen(false); }))
                     : View(Button("Hide").OnClick([wb] { wb->SetCompactBottomSheetOpen(false); })),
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
View AdaptiveWorkbenchRoot(std::shared_ptr<IdeRuntime> runtime) {
  const ViewportClass vp = UseViewportClass();
  View shell = vp == ViewportClass::Expanded
                   ? ExpandedShell(runtime)
                   : (vp == ViewportClass::Medium ? MediumShell(runtime) : CompactShell(runtime));
  return Stack {
    std::move(shell),
    QuickOpenOverlay(runtime),
    CommandPaletteOverlay(runtime),
    GotoLineOverlay(runtime),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));
}

[[huxerui::composable]]
View ThemedWorkbench(std::shared_ptr<IdeRuntime> runtime) {
  const bool dark = runtime->Workbench()->ObservableDarkTheme();
  return Theme(ui::BuildIdeThemeDefinition(dark), AdaptiveWorkbenchRoot(runtime));
}

} // namespace

[[huxerui::composable]]
View IdeWorkbench(std::shared_ptr<IdeRuntime> runtime) {
  std::shared_ptr<IdeRuntime> resolved = runtime ? std::move(runtime) : UseService<IdeRuntime>();
  return ThemedWorkbench(std::move(resolved));
}

} // namespace huxerui::ide
