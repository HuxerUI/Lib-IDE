#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {

[[huxerui::composable]]
View IdeIconToggle(std::string icon_id,
                   bool active,
                   std::string tooltip,
                   std::function<void()> on_click,
                   float icon_size_dp) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto icon = ResolveIdeIcon(icon_id, icon_size_dp);
  const bool is_hover = static_cast<bool>(hovered);

  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container
                                : WithAlpha(theme.colors.primary, dark ? 0.18F : 0.12F))
                       : (is_hover ? pal.hover_bg : Color::Transparent());
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                       : (is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant);
  const float radius = is_m3 ? 12.0F : (is_flat ? 4.0F : 5.0F);

  View glyph = icon ? View(Image(*icon).Tint(fg).With(Frame{.width = icon_size_dp, .height = icon_size_dp}))
                    : View(Text("•").Style(TextStyle{.font = Font::System(11.0F), .foreground = fg}));

  View pill = Row { std::move(glyph) }.With(
      Frame{.width = is_m3 ? 26.0F : 24.0F, .height = is_m3 ? 24.0F : 22.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (!tooltip.empty()) {
    pill = std::move(pill).With(Tooltip(std::move(tooltip)));
  }
  return std::move(pill)
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

namespace {

[[huxerui::composable]]
View IconSegmentCell(IconSegmentOption opt,
                     bool active,
                     float icon_size_dp,
                     std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto icon = ResolveIdeIcon(opt.icon_id, icon_size_dp);
  const bool is_hover = static_cast<bool>(hovered);

  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container : (is_flat ? pal.active_bg : pal.elevated_bg))
                       : (is_hover ? pal.hover_bg : Color::Transparent());
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container
                                : (is_flat ? theme.colors.primary : theme.colors.on_surface))
                       : (is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant);
  const Color rim = (active && wb_style.control_chrome == IdeControlChrome::ElevatedSoft) ? pal.hairline : Color::Transparent();
  const float radius = is_m3 ? 10.0F : (is_flat ? 3.0F : 5.0F);

  View glyph = icon ? View(Image(*icon).Tint(fg).With(Frame{.width = icon_size_dp, .height = icon_size_dp}))
                    : View{};

  View cell = Row { std::move(glyph) }.With(
      Frame{.width = is_m3 ? 28.0F : 24.0F, .height = is_m3 ? 22.0F : 20.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border{.color = rim, .width = (active && wb_style.control_chrome == IdeControlChrome::ElevatedSoft) ? 1.0F : 0.0F},
      CornerRadius(radius),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (active && wb_style.control_chrome == IdeControlChrome::ElevatedSoft) {
    cell = std::move(cell).With(Shadow{
        .color = dark ? Color::Rgb(0, 0, 0, 0.28F) : Color::Rgb(15, 23, 42, 0.07F),
        .offset = {0.0F, 1.0F},
        .blur_radius = 2.0F,
    });
  }
  if (!opt.tooltip.empty()) {
    cell = std::move(cell).With(Tooltip(std::move(opt.tooltip)));
  }
  return std::move(cell)
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

} // namespace

[[huxerui::composable]]
View IdeIconSegmentGroup(std::vector<IconSegmentOption> options,
                         std::size_t active_index,
                         std::function<void(std::size_t)> on_select,
                         float icon_size_dp) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  std::vector<View> cells;
  cells.reserve(options.size());
  for (std::size_t i = 0; i < options.size(); ++i) {
    const std::string key = options[i].key.empty() ? ("seg-" + std::to_string(i)) : options[i].key;
    cells.push_back(IconSegmentCell(std::move(options[i]), i == active_index, icon_size_dp,
                                    [on_select, i] {
                                      if (on_select) on_select(i);
                                    })
                        .Key(key));
  }

  return Row(std::move(cells)).With(
      Padding(EdgeInsets::All(2.0F)),
      Spacing(2.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{is_m3 ? Color::Transparent() : (dark ? pal.input_bg : pal.chrome_bg)},
      Border{.color = is_m3 ? pal.strong_border : pal.hairline, .width = 1.0F},
      CornerRadius(is_m3 ? 13.0F : (is_flat ? 4.0F : 7.0F))
  );
}

[[huxerui::composable]]
View DesktopMenuBar(std::shared_ptr<IdeRuntime> runtime) {
  std::vector<KeyChord> bound_chords;
  auto cmd_item = [runtime, &bound_chords](std::string label, std::string id) {
    MenuItem item(std::move(label), [runtime, id] { (void)runtime->Commands()->Execute(id); });
    if (const auto desc = runtime->Commands()->Find(id); desc && desc->default_shortcut) {
      const KeyChord chord = *desc->default_shortcut;
      if (std::find(bound_chords.begin(), bound_chords.end(), chord) == bound_chords.end()) {
        bound_chords.push_back(chord);
        item = std::move(item).Shortcut(chord.key, chord.modifiers);
      }
    }
    return item;
  };

  std::vector<MenuItem> menus;
  menus.push_back(MenuItem(
      "File",
      std::vector<MenuEntry>{
          cmd_item("New Untitled File", "ide.file.newDraft"),
          cmd_item("Save", "ide.file.save"),
          cmd_item("Save All", "ide.file.saveAll"),
          MenuSection{},
          cmd_item("Close Tab", "ide.file.close"),
          cmd_item("Reopen Closed Tab", "ide.file.reopenClosed"),
          cmd_item("Close Other Tabs", "ide.file.closeOthers"),
          cmd_item("Close Saved Tabs", "ide.file.closeSaved"),
          cmd_item("Close All Tabs", "ide.file.closeAll"),
          MenuSection{},
          cmd_item("Quick Open...", "ide.quickOpen"),
          cmd_item("Settings...", "ide.view.settings"),
      }
  ));
  menus.push_back(MenuItem(
      "Edit",
      std::vector<MenuEntry>{
          MenuItem("Undo", [runtime] { (void)runtime->UndoActiveEditor(); }),
          MenuItem("Redo", [runtime] { (void)runtime->RedoActiveEditor(); }),
          MenuSection{},
          cmd_item("Find in File...", "ide.edit.find"),
          cmd_item("Find and Replace...", "ide.edit.replace"),
          cmd_item("Find in Files", "ide.search.findInFiles"),
          MenuSection{},
          cmd_item("Go to Line...", "ide.edit.gotoLine"),
      }
  ));
  menus.push_back(MenuItem(
      "View",
      std::vector<MenuEntry>{
          cmd_item("Command Palette...", "ide.commandPalette"),
          MenuSection{},
          cmd_item("Explorer", "ide.explorer.focus"),
          cmd_item("Search", "ide.search.findInFiles"),
          cmd_item("Source Control", "ide.git.focus"),
          cmd_item("Terminal", "ide.terminal.toggle"),
          cmd_item("Debug", "ide.panel.debug"),
          cmd_item("Build & Run", "ide.build.toggle"),
          cmd_item("Output", "ide.output.toggle"),
          MenuSection{},
          cmd_item("Zoom In", "ide.view.zoomIn"),
          cmd_item("Zoom Out", "ide.view.zoomOut"),
          cmd_item("Reset Font Size", "ide.view.zoomReset"),
          MenuSection{},
          cmd_item("Toggle Word Wrap", "ide.view.toggleWordWrap"),
          cmd_item("Toggle Whitespace", "ide.view.toggleWhitespace"),
          cmd_item("Toggle Line Numbers", "ide.view.toggleLineNumbers"),
          MenuSection{},
          cmd_item("Toggle Left Sidebar", "ide.view.toggleLeftZone"),
          cmd_item("Toggle Right Sidebar", "ide.view.toggleRightZone"),
          cmd_item("Toggle Bottom Panel", "ide.view.toggleBottomZone"),
          MenuSection{},
          cmd_item("Toggle Light / Dark Theme", "ide.view.toggleTheme"),
      }
  ));
  menus.push_back(MenuItem(
      "Run",
      std::vector<MenuEntry>{
          cmd_item("Build Active Target", "ide.project.build"),
          cmd_item("Run Active Configuration", "ide.project.run"),
          cmd_item("Stop Running Task", "ide.project.stop"),
          MenuSection{},
          cmd_item("Start / Continue Debugging", "ide.debug.start"),
          cmd_item("Stop Debugging", "ide.debug.stop"),
          cmd_item("Pause Debugging", "ide.debug.pause"),
          cmd_item("Step Over", "ide.debug.stepOver"),
          cmd_item("Step Into", "ide.debug.stepInto"),
          cmd_item("Step Out", "ide.debug.stepOut"),
          MenuSection{},
          cmd_item("Toggle Breakpoint", "ide.debug.toggleBreakpoint"),
          cmd_item("Remove All Breakpoints", "ide.debug.clearBreakpoints"),
          MenuSection{},
          cmd_item("Sync Projects", "ide.project.sync"),
          cmd_item("Refresh Target Devices", "ide.project.refreshDevices"),
      }
  ));

  return MenuBar(std::move(menus));
}

[[huxerui::composable]]
View MobileSymbolAccessoryBar(std::shared_ptr<IdeRuntime> runtime) {
  const std::string active_uri = runtime->Documents()->ObservableActiveUri();
  if (active_uri.empty()) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);

  struct KeyChip {
    const char* label;
    const char* text;
  };
  static constexpr std::array<KeyChip, 14> kSymbols = {{
      {"Tab", "  "},
      {"{", "{"},
      {"}", "}"},
      {"(", "("},
      {")", ")"},
      {"[", "["},
      {"]", "]"},
      {"<", "<"},
      {">", ">"},
      {";", ";"},
      {"::", "::"},
      {"->", "->"},
      {"\"", "\""},
      {"/", "/"},
  }};

  std::vector<View> items;
  items.reserve(kSymbols.size() + 2);
  items.push_back(
      Button("Undo")
          .With(
              Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
              Background{theme.colors.surface_container_high},
              Foreground(theme.colors.on_surface),
              CornerRadius(theme.shapes.extra_small)
          )
          .OnClick([runtime] { (void)runtime->UndoActiveEditor(); })
  );
  items.push_back(
      Button("Redo")
          .With(
              Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
              Background{theme.colors.surface_container_high},
              Foreground(theme.colors.on_surface),
              CornerRadius(theme.shapes.extra_small)
          )
          .OnClick([runtime] { (void)runtime->RedoActiveEditor(); })
  );
  for (const auto& sym : kSymbols) {
    items.push_back(
        Button(sym.label)
            .With(
                Padding(EdgeInsets::Symmetric(10.0F, 4.0F)),
                Background{theme.colors.surface_container_high},
                Foreground(theme.colors.on_surface),
                CornerRadius(theme.shapes.extra_small)
            )
            .OnClick([runtime, txt = std::string(sym.text)] { (void)runtime->InsertTextIntoActiveEditor(txt); })
    );
  }

  return Column {
    Divider(),
    ScrollView(Row(std::move(items)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)))
        .ScrollAxis(Axis::Horizontal)
        .With(
            Frame{.height = 38.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
            Background{pal.chrome_bg}
        ),
  }.With(
      CrossAlign(CrossAxisAlignment::Stretch),
      AvoidKeyboard{.gap = 0.0F},
      PreventFocusChange{}
  );
}

namespace {

struct OutputFollowTracker final {
  std::size_t last_row_count = 0;
  std::uint64_t last_entry_id = 0;
  float last_observed_offset = 0.0F;
  bool paused_by_user_scroll = false;
  bool was_follow_on = true;
};

[[huxerui::composable]]
View OutputAutoScrollObserver(ScrollController scroll_ctrl,
                              State<bool> auto_follow,
                              std::shared_ptr<OutputFollowTracker> tracker,
                              std::size_t row_count,
                              std::uint64_t last_entry_id) {
  const ScrollMetrics m = scroll_ctrl.Metrics();
  const bool follow_on = static_cast<bool>(auto_follow);

  Lifecycle(
      [scroll_ctrl, tracker, auto_follow, row_count, last_entry_id, follow_on, m] {
        if (row_count < tracker->last_row_count) {
          tracker->last_observed_offset = 0.0F;
        }
        const bool content_changed = (row_count != tracker->last_row_count) || (last_entry_id != tracker->last_entry_id);
        const bool turned_on = follow_on && !tracker->was_follow_on;
        tracker->last_row_count = row_count;
        tracker->last_entry_id = last_entry_id;
        tracker->was_follow_on = follow_on;

        if (row_count == 0 || !scroll_ctrl.IsConnected()) {
          return;
        }

        const bool near_bottom = (m.maximum_offset <= 0.0F) || (m.offset >= m.maximum_offset - 4.0F);
        if (!follow_on) {
          tracker->last_observed_offset = m.offset;
          if (tracker->paused_by_user_scroll && m.maximum_offset > 0.0F && near_bottom) {
            tracker->paused_by_user_scroll = false;
            auto_follow = true;
          }
          return;
        }

        if (!turned_on && m.maximum_offset > 0.0F && m.offset + 8.0F < tracker->last_observed_offset &&
            m.offset + 24.0F < m.maximum_offset) {
          tracker->paused_by_user_scroll = true;
          tracker->last_observed_offset = m.offset;
          auto_follow = false;
          return;
        }

        tracker->last_observed_offset = near_bottom ? m.offset : std::max(tracker->last_observed_offset, m.offset);
        if (content_changed || turned_on) {
          (void)scroll_ctrl.ScrollToItem(row_count - 1, ScrollAlignment::End);
        }
      },
      row_count,
      last_entry_id,
      follow_on,
      m.offset,
      m.maximum_offset
  );

  return View{};
}

} // namespace

[[huxerui::composable]]
View OutputPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto wb = runtime->Workbench();
  const auto logs = static_cast<std::vector<OutputLogEntry>>(wb->ObservableOutputLogs());
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  auto only_errors = UseState(false);
  auto auto_follow = UseState(true);
  auto scroll_ctrl = UseScrollController();
  const auto tracker = UseState(std::make_shared<OutputFollowTracker>()).Get();

  const auto clear_icon = ResolveIdeIcon("eraser", 13.5F);
  auto visible = std::make_shared<std::vector<OutputLogEntry>>();
  visible->reserve(logs.size());
  for (const auto& entry : logs) {
    if (static_cast<bool>(only_errors) && !entry.is_error) {
      continue;
    }
    visible->push_back(entry);
  }

  const std::size_t row_count = visible->size();
  const std::uint64_t last_entry_id = visible->empty() ? 0 : visible->back().id;
  const bool follow_on = static_cast<bool>(auto_follow);
  const Color primary = theme.colors.primary;
  const Color err_color = theme.colors.error;
  const Color on_surface = theme.colors.on_surface;

  return Column {
    Row {
      Text(std::to_string(row_count) + " event" + (row_count == 1 ? "" : "s"))
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
          .With(Grow()),
      IdeIconToggle(
          "arrow_down",
          follow_on,
          follow_on ? "Auto-Scroll to End (On)" : "Auto-Scroll to End (Paused — Click to Resume)",
          [auto_follow, tracker, scroll_ctrl, row_count] {
            const bool next = !static_cast<bool>(auto_follow);
            tracker->paused_by_user_scroll = false;
            tracker->last_observed_offset = 0.0F;
            auto_follow = next;
            if (next && row_count > 0 && scroll_ctrl.IsConnected()) {
              (void)scroll_ctrl.ScrollToItem(row_count - 1, ScrollAlignment::End);
            }
          },
          13.0F
      ).Key("output-auto-follow"),
      Chip("Errors", static_cast<bool>(only_errors))
          .OnChanged([only_errors](bool v) { only_errors = v; })
          .With(Tooltip("Show Errors Only")),
      clear_icon ? View(IconButton(*clear_icon, "Clear Output")
                            .With(Tooltip("Clear Output"))
                            .OnClick([wb] { wb->ClearOutput(); }))
                 : View(Button("Clear").OnClick([wb] { wb->ClearOutput(); })),
    }.With(
        Frame{.height = 28.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    visible->empty()
        ? View(Column {
            Spacer(),
            Text(static_cast<bool>(only_errors) ? "No error events recorded." : "Workbench activity output will appear here.")
                .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
            Spacer(),
          }.With(Grow(), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg}))
        : View(VirtualList(visible->size(),
                           [visible, muted = pal.muted_text, primary, err_color, on_surface](std::size_t index) -> View {
                             const auto& entry = (*visible)[index];
                             return Row {
                               Text(entry.timestamp)
                                   .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = muted})
                                   .LineLimit(1),
                               Text("[" + entry.source + "]")
                                   .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::Medium),
                                                    .foreground = entry.is_error ? err_color : primary})
                                   .LineLimit(1),
                               Text(entry.message)
                                   .Style(TextStyle{.font = Font::Monospace(11.5F),
                                                    .foreground = entry.is_error ? err_color : on_surface})
                                   .LineLimit(1)
                                   .Overflow(TextOverflow::Ellipsis)
                                   .With(Grow()),
                             }.With(
                                 Frame{.height = 20.0F},
                                 Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
                                 Spacing(8.0F),
                                 CrossAlign(CrossAxisAlignment::Center)
                             );
                           })
                   .Controller(scroll_ctrl)
                   .ItemExtent(20.0F)
                   .With(Grow(), ScrollBar(), Background{pal.editor_bg})
                   .Key("output-log-list")),
    OutputAutoScrollObserver(scroll_ctrl, auto_follow, tracker, row_count, last_entry_id),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg});
}

void RegisterBuiltinM1Modules(IdeRuntime& runtime) {
  std::weak_ptr<IdeRuntime> weak_rt = runtime.weak_from_this();

  // Explorer panel (Left, default hidden -> 0px empty/collapsed footprint until opened).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.explorer",
          .title = "Explorer",
          .icon_id = "explorer",
          .preferred_zone = PanelZone::Left,
          .allowed_zones = {PanelZone::Left, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 260,
          .order = 10,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return ExplorerPanelView(rt); }
  );

  // Global Workspace Search panel.
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.search",
          .title = "Search",
          .icon_id = "search",
          .preferred_zone = PanelZone::Left,
          .allowed_zones = {PanelZone::Left, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 280,
          .order = 20,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return SearchPanelView(rt); }
  );

#if defined(HUXERUI_IDE_HAS_GIT)
  // Git Source Control panel (native platforms with libgit2).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.git",
          .title = "Source Control",
          .icon_id = "git",
          .preferred_zone = PanelZone::Left,
          .allowed_zones = {PanelZone::Left, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 280,
          .order = 30,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return GitPanelView(rt); }
  );
#endif

  // Document Outline symbol hierarchy panel (Left/Right sidebar).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.outline",
          .title = "Outline",
          .icon_id = "tree_view",
          .preferred_zone = PanelZone::Left,
          .allowed_zones = {PanelZone::Left, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 260,
          .order = 40,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return OutlinePanelView(rt); }
  );

#if defined(HUXERUI_IDE_HAS_TERMINAL)
  // Embedded Terminal panel (Bottom, lazy-mounted only when opened).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.terminal",
          .title = "Terminal",
          .icon_id = "terminal",
          .preferred_zone = PanelZone::Bottom,
          .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 240,
          .order = 10,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return TerminalPanelView(rt); }
  );
#endif

  // Workspace Problems diagnostic list panel (Bottom, alongside Terminal and Build).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.problems",
          .title = "Problems",
          .icon_id = "warning",
          .preferred_zone = PanelZone::Bottom,
          .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 240,
          .order = 12,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return ProblemsPanelView(rt); }
  );

  // DAP Debug workbench panel (Bottom by default; zero footprint until debugging starts).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.debug",
          .title = "Debug",
          .icon_id = "bug",
          .preferred_zone = PanelZone::Bottom,
          .allowed_zones = {PanelZone::Bottom, PanelZone::Left, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 270,
          .order = 25,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return DebugPanelView(rt); }
  );

  // Build & Run project execution console (Bottom, lazy-mounted on Sync/Build/Run).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.build",
          .title = "Build",
          .icon_id = "build",
          .preferred_zone = PanelZone::Bottom,
          .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 240,
          .order = 15,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return BuildPanelView(rt); }
  );

  // Output activity log panel (Bottom, alongside Terminal and Build).
  runtime.Panels()->RegisterPanel(
      PanelDescriptor{
          .id = "ide.output",
          .title = "Output",
          .icon_id = "output",
          .preferred_zone = PanelZone::Bottom,
          .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
          .default_visible = false,
          .preferred_extent_dp = 220,
          .order = 20,
      },
      [](const std::shared_ptr<IdeRuntime>& rt) { return OutputPanelView(rt); }
  );

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
  // Markdown live split preview document view provider.
  runtime.DocumentViews()->RegisterView(
      DocumentViewDescriptor{
          .id = "ide.markdown.preview",
          .title = "Markdown Preview",
          .extensions = {"md", "markdown", "mdown"},
          .supports_split = true,
          .priority = 100,
      },
      [](const std::shared_ptr<IdeRuntime>& rt, const std::string& uri) {
        return MarkdownPreviewView(rt, uri);
      }
  );
#endif

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  // Side-by-side / Unified Diff document view provider (`diff://` scheme).
  runtime.DocumentViews()->RegisterView(
      DocumentViewDescriptor{
          .id = "ide.diff.viewer",
          .title = "Diff Viewer",
          .icon_id = "diff",
          .schemes = {"diff"},
          .supports_split = false,
          .priority = 200,
      },
      [](const std::shared_ptr<IdeRuntime>& rt, const std::string& uri) {
        return DiffDocumentView(rt, uri);
      }
  );
#endif

  // Categorized, searchable Settings editor tab (`settings://` scheme).
  runtime.DocumentViews()->RegisterView(
      DocumentViewDescriptor{
          .id = "ide.settings.editor",
          .title = "Settings",
          .icon_id = "settings",
          .schemes = {"settings"},
          .supports_split = false,
          .priority = 300,
      },
      [](const std::shared_ptr<IdeRuntime>& rt, const std::string& uri) {
        return SettingsDocumentView(rt, uri);
      }
  );

  // Built-in navigation & panel focus commands.
  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.explorer.focus",
          .title = "Focus Explorer",
          .category = "View",
          .default_shortcut = KeyChord{Key::E, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.explorer", true);
        }
      }
  );

  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.search.findInFiles",
          .title = "Find in Files",
          .category = "Search",
          .default_shortcut = KeyChord{Key::F, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.search", false);
        }
      }
  );

  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.git.focus",
          .title = "Focus Source Control",
          .category = "Git",
          .default_shortcut = KeyChord{Key::G, CommandRegistry::PrimaryModifier(true)},
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.git", true);
        }
      }
  );

  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.terminal.toggle",
          .title = "Toggle Terminal",
          .category = "Terminal",
          .default_shortcut = KeyChord{Key::Backquote, KeyModifiers{.control = true}},
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.terminal", true);
        }
      }
  );

  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.build.toggle",
          .title = "Toggle Build & Run Panel",
          .category = "View",
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.build", false);
        }
      }
  );

  runtime.Commands()->RegisterCommand(
      CommandDescriptor{
          .id = "ide.output.toggle",
          .title = "Toggle Output Panel",
          .category = "View",
      },
      [weak_rt](std::string_view) {
        if (auto rt = weak_rt.lock()) {
          rt->Workbench()->ShowPanel("ide.output", true);
        }
      }
  );
}

} // namespace huxerui::ide::ui
