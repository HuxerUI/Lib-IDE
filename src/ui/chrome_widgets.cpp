#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {

[[huxerui::composable]]
View IdeIconToggle(std::string icon_id, bool active, std::string tooltip, std::function<void()> on_click,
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
View IconSegmentCell(IconSegmentOption opt, bool active, float icon_size_dp, std::function<void()> on_click) {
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
      Border(rim, (active && wb_style.control_chrome == IdeControlChrome::ElevatedSoft) ? 1.0F : 0.0F),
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
View IdeIconSegmentGroup(std::vector<IconSegmentOption> options, std::size_t active_index,
    std::function<void(std::size_t)> on_select, float icon_size_dp) {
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
      Border(is_m3 ? pal.strong_border : pal.hairline, 1.0F),
      CornerRadius(is_m3 ? 13.0F : (is_flat ? 4.0F : 7.0F))
  );
}

[[huxerui::composable]]
View DesktopMenuBar(std::shared_ptr<IdeRuntime> runtime) {
  const std::uint64_t menu_rev = runtime->Menus()->ObservableRevision();
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)menu_rev;
  (void)cmd_rev;

  std::vector<KeyChord> bound_chords;
  auto build_entry = [runtime, &bound_chords](const MenuItemContribution& contrib) -> MenuEntry {
    const std::string fallback = !contrib.command_id.empty() ? contrib.command_id : contrib.id;
    const std::string label = UseIdeText(contrib.label, fallback);
    if (!contrib.command_id.empty()) {
      const std::string cmd_id = contrib.command_id;
      MenuItem item(label, [runtime, cmd_id] { (void)runtime->Commands()->Execute(cmd_id); });
      const auto resolved = runtime->Commands()->ResolveShortcut(cmd_id);
      for (const auto& binding : resolved.bindings) {
        if (!binding.IsSingleChord()) {
          continue;
        }
        const KeyChord chord = binding.first;
        if (std::find(bound_chords.begin(), bound_chords.end(), chord) == bound_chords.end()) {
          bound_chords.push_back(chord);
          item = std::move(item).Shortcut(chord.key, chord.modifiers);
        }
        break;
      }
      return item;
    }
    return MenuItem(label, contrib.action);
  };

  const auto cmd_ctx = runtime->Commands()->ContextSnapshot();
  std::vector<MenuItem> menus;
  for (const auto& menu_desc : runtime->Menus()->AllMenus()) {
    const auto items = runtime->Menus()->ItemsInMenu(menu_desc.id);
    std::vector<MenuEntry> entries;
    std::string last_group;
    bool has_any = false;
    for (const auto& contrib : items) {
      if (!contrib.when.empty() && !cmd_ctx.EvaluateWhen(contrib.when)) {
        continue;
      }
      if (has_any && contrib.group != last_group) {
        entries.push_back(MenuSection{});
      }
      entries.push_back(build_entry(contrib));
      last_group = contrib.group;
      has_any = true;
    }
    if (!entries.empty()) {
      menus.push_back(MenuItem(UseIdeText(menu_desc.title, menu_desc.id), std::move(entries)));
    }
  }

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
      Button(UseIdeString(::huxerui_ide::strings::cmd_undo, "Undo"))
          .With(
              Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
              Background{theme.colors.surface_container_high},
              Foreground(theme.colors.on_surface),
              CornerRadius(theme.shapes.extra_small)
          )
          .OnClick([runtime] { (void)detail::RuntimeInternal::UndoActiveEditor(*runtime); })
  );
  items.push_back(
      Button(UseIdeString(::huxerui_ide::strings::cmd_redo, "Redo"))
          .With(
              Padding(EdgeInsets::Symmetric(8.0F, 4.0F)),
              Background{theme.colors.surface_container_high},
              Foreground(theme.colors.on_surface),
              CornerRadius(theme.shapes.extra_small)
          )
          .OnClick([runtime] { (void)detail::RuntimeInternal::RedoActiveEditor(*runtime); })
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
            .OnClick([runtime, txt = std::string(sym.text)] { (void)detail::RuntimeInternal::InsertTextIntoActiveEditor(*runtime, txt); })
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
View OutputAutoScrollObserver(ScrollController scroll_ctrl, State<bool> auto_follow,
    std::shared_ptr<OutputFollowTracker> tracker, std::size_t row_count, std::uint64_t last_entry_id) {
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
  namespace s = ::huxerui_ide::strings;
  const auto wb = runtime->Workbench();
  const auto logs = static_cast<std::vector<OutputLogEntry>>(detail::WorkbenchInternal::ObservableOutputLogs(*wb));
  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();
  auto only_errors = UseState(false);
  auto selected_channel = UseState(std::string{});
  auto filter_open = UseState(false);
  auto filter_query = UseState(TextEditingValue{});
  auto filter_focus = UseViewHandle();
  auto filter_focus_rev = UseState<std::uint64_t>(0);
  auto channel_anchor = UseViewHandle();
  auto auto_follow = UseState(true);
  auto soft_wrap = UseState(false);
  auto scroll_ctrl = UseScrollController();
  const auto tracker = UseState(std::make_shared<OutputFollowTracker>()).Get();

  Lifecycle(
      [filter_focus, filter_query, open = static_cast<bool>(filter_open)] {
        if (open) {
          if (!filter_query->text.empty()) {
            filter_query = TextEditingValueSelectAll(filter_query->text);
          }
          filter_focus.RequestFocus();
        }
      },
      static_cast<bool>(filter_open),
      static_cast<std::uint64_t>(filter_focus_rev)
  );

  auto lower_ascii = [](std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char ch : sv) {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
  };

  std::set<std::string, std::less<>> channel_set;
  for (const auto& entry : logs) {
    if (!entry.source.empty()) {
      channel_set.insert(entry.source);
    }
  }
  std::vector<std::string> channels(channel_set.begin(), channel_set.end());
  const std::string active_channel = static_cast<std::string>(selected_channel);
  const std::string filter_lower = lower_ascii(filter_query->text);
  const bool has_active_filter = static_cast<bool>(only_errors) || !active_channel.empty() || !filter_lower.empty();

  const auto clear_icon = ResolveIdeIcon("eraser", 13.5F);
  const auto copy_icon = ResolveIdeIcon("copy", 13.0F);
  const auto chevron_icon = ResolveIdeIcon("chevron_down", 12.0F);
  const auto close_icon = ResolveIdeIcon("close", 12.5F);
  auto visible = std::make_shared<std::vector<OutputLogEntry>>();
  visible->reserve(logs.size());
  std::vector<LineListSelectionSource::Entry> sel_entries;
  sel_entries.reserve(logs.size());
  for (std::size_t i = 0; i < logs.size(); ++i) {
    const auto& entry = logs[i];
    if (static_cast<bool>(only_errors) && !entry.is_error) {
      continue;
    }
    if (!active_channel.empty() && entry.source != active_channel) {
      continue;
    }
    if (!filter_lower.empty() && lower_ascii(entry.message).find(filter_lower) == std::string::npos &&
        lower_ascii(entry.source).find(filter_lower) == std::string::npos) {
      continue;
    }
    visible->push_back(entry);
    std::string plain;
    if (!entry.timestamp.empty()) {
      plain += entry.timestamp + " ";
    }
    plain += "[" + entry.source + "] " + entry.message;
    sel_entries.push_back(LineListSelectionSource::Entry{
        .id = static_cast<TextBlockId>(entry.id ? entry.id : (i + 1U)),
        .text = std::move(plain),
    });
  }
  auto sel_source = std::make_shared<LineListSelectionSource>(std::move(sel_entries));

  const std::size_t row_count = visible->size();
  const std::uint64_t last_entry_id = visible->empty() ? 0 : visible->back().id;
  const bool follow_on = static_cast<bool>(auto_follow);
  const bool wrap_on = static_cast<bool>(soft_wrap);
  const Color primary = theme.colors.primary;
  const Color err_color = theme.colors.error;
  const Color on_surface = theme.colors.on_surface;

  auto build_row = [runtime, visible, sel_source, menu, clipboard, muted = pal.muted_text, primary, err_color,
                    on_surface, wrap_on](std::size_t index) -> View {
    const auto& entry = (*visible)[index];
    const TextBlockId bid = sel_source->IdAt(index);
    const std::string& full_text = sel_source->TextAt(index);
    const std::string ts_part = entry.timestamp.empty() ? std::string{} : (detail::SanitizeUtf8Lossy(entry.timestamp) + " ");
    const std::string src_part = "[" + detail::SanitizeUtf8Lossy(entry.source) + "] ";
    const std::string msg_part = detail::SanitizeUtf8Lossy(entry.message);

    std::vector<TextSpan> spans;
    spans.reserve(3U);
    if (!ts_part.empty()) {
      spans.push_back(TextSpan(ts_part).Style(TextSpanStyle{.font_size = 11.0F, .foreground = muted}));
    }
    spans.push_back(TextSpan(src_part).Style(TextSpanStyle{
        .font_size = 11.0F,
        .font_weight = FontWeight::Medium,
        .foreground = entry.is_error ? err_color : primary,
    }));
    spans.push_back(TextSpan(msg_part).Style(TextSpanStyle{
        .font_size = 11.5F,
        .foreground = entry.is_error ? err_color : on_surface,
    }));

    Text line_text = Text(AttributedText(std::span<const TextSpan>(spans)))
                         .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = on_surface})
                         .SelectionBlock(bid);
    if (!wrap_on) {
      line_text = std::move(line_text).LineLimit(1).Overflow(TextOverflow::Ellipsis);
    }

    View row = Row {
      std::move(line_text).With(Grow()),
    }.With(
        wrap_on ? Frame{.min_height = 20.0F} : Frame{.height = 20.0F},
        Padding(EdgeInsets::Symmetric(10.0F, wrap_on ? 1.5F : 0.0F)),
        CrossAlign(wrap_on ? CrossAxisAlignment::Start : CrossAxisAlignment::Center)
    ).On<ViewEvents::ContextMenuRequested>([runtime, menu, clipboard, full_text, sel_source](Point pt) {
      std::vector<MenuEntry> entries;
      entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::log_copy_line, "Copy Line"),
                                        [runtime, clipboard, full_text] {
                                          CopyTextWithFeedback(runtime, clipboard, full_text, "output line");
                                        }));
      if (sel_source && sel_source->Count() > 0U) {
        entries.push_back(MakeIdeMenuItem("copy", GetIdeString(runtime.get(), s::log_copy_all, "Copy All Output"),
                                          [runtime, clipboard, sel_source] {
                                            CopyTextWithFeedback(runtime, clipboard, sel_source->JoinAllText(),
                                                                 "output log");
                                          }));
      }
      menu.ShowAt(pt, std::move(entries));
    });
    if (!wrap_on && !full_text.empty()) {
      row = std::move(row).With(Tooltip(full_text));
    }
    return row;
  };

  View log_body;
  if (visible->empty()) {
    const bool filtered_empty = !logs.empty() && has_active_filter;
    log_body = Column {
      Spacer(),
      Text(filtered_empty
               ? UseIdeString(s::output_no_matches, "No output events match the current filter.")
               : (static_cast<bool>(only_errors)
                      ? UseIdeString(s::output_empty_errors, "No error events recorded.")
                      : UseIdeString(s::output_empty, "Workbench activity output will appear here.")))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text}),
      filtered_empty
          ? View(Button(UseIdeString(s::output_reset_filters, "Reset Filters"))
                     .With(Frame{.height = 24.0F}, CornerRadius(5.0F))
                     .OnClick([only_errors, selected_channel, filter_open, filter_query] {
                       only_errors = false;
                       selected_channel = std::string{};
                       filter_query = TextEditingValue{};
                       filter_open = false;
                     })
                     .Key("output-reset-filters"))
          : View{},
      Spacer(),
    }.With(Grow(), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg});
  } else if (wrap_on) {
    log_body = SelectionArea(
                   VirtualList(visible->size(), std::move(build_row))
                       .Controller(scroll_ctrl)
                       .EstimatedItemExtent(22.0F)
                       .With(Grow(), ScrollBar(), Background{pal.editor_bg})
                       .Key("output-log-list")
               )
                   .Source(sel_source)
                   .With(Grow());
  } else {
    log_body = SelectionArea(
                   VirtualList(visible->size(), std::move(build_row))
                       .Controller(scroll_ctrl)
                       .ItemExtent(20.0F)
                       .With(Grow(), ScrollBar(), Background{pal.editor_bg})
                       .Key("output-log-list")
               )
                   .Source(sel_source)
                   .With(Grow());
  }

  const std::string all_channels_label = UseIdeString(s::output_all_channels, "All Channels");
  const std::string channel_btn_label = active_channel.empty() ? all_channels_label : active_channel;
  View channel_picker;
  if (channels.size() > 1U || !active_channel.empty()) {
    channel_picker = Row {
      Text(channel_btn_label)
          .Style(TextStyle{.font = Font::System(11.0F).WithWeight(active_channel.empty() ? FontWeight::Regular : FontWeight::Medium),
                           .foreground = active_channel.empty() ? theme.colors.on_surface_variant : theme.colors.primary})
          .LineLimit(1),
      chevron_icon ? View(Image(*chevron_icon).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}))
                   : View{},
    }.With(
        channel_anchor,
        Frame{.height = 22.0F},
        Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
        Spacing(4.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{active_channel.empty() ? pal.hover_bg : pal.active_bg},
        Border(pal.hairline, 1.0F),
        CornerRadius(5.0F),
        PointerCursor(PointerCursorKind::Hand),
        Tooltip(UseIdeString(s::output_channel_tooltip, "Filter by Output Channel"))
    )
        .OnClick([menu, channel_anchor, channels, active_channel, selected_channel, all_channels_label] {
          std::vector<MenuEntry> entries;
          entries.push_back(MenuItem(all_channels_label, [selected_channel] { selected_channel = std::string{}; })
                                .Checked(active_channel.empty()));
          if (!channels.empty()) {
            entries.push_back(MenuSection{});
            for (const auto& ch : channels) {
              entries.push_back(MenuItem(ch, [selected_channel, ch] { selected_channel = ch; })
                                    .Checked(active_channel == ch));
            }
          }
          menu.Show(channel_anchor, std::move(entries));
        })
        .Key("output-channel-btn");
  }

  View filter_bar;
  if (static_cast<bool>(filter_open)) {
    filter_bar = Column {
      Row {
        TextField(filter_query)
            .Placeholder(UseIdeString(s::output_filter_placeholder, "Filter output..."))
            .OnChanged([filter_query](const TextEditingValue& v) { filter_query = v; })
            .With(filter_focus, Frame{.height = 24.0F}, Grow())
            .Key("output-filter-input"),
        close_icon ? View(IconButton(*close_icon, UseIdeString(s::editor_close_find, "Close (Esc)"))
                              .OnClick([filter_open, filter_query] {
                                filter_open = false;
                                filter_query = TextEditingValue{};
                              })
                              .Key("output-filter-close"))
                   : View{},
      }.With(
          Frame{.height = 30.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
    }.On<ViewEvents::KeyIntercept>([filter_open, filter_query](const KeyEvent& ev) {
      if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
        filter_open = false;
        filter_query = TextEditingValue{};
        return true;
      }
      return false;
    }).Key("output-filter-bar");
  }

  const std::string count_text =
      has_active_filter ? (std::to_string(row_count) + " / " + std::to_string(logs.size()))
                        : (std::to_string(row_count) + " event" + (row_count == 1 ? "" : "s"));

  return Column {
    Row {
      std::move(channel_picker),
      Text(count_text)
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
          .LineLimit(1)
          .With(Grow()),
      IdeIconToggle(
          "filter",
          static_cast<bool>(filter_open) || !filter_lower.empty(),
          UseIdeString(s::output_filter_tooltip, "Filter Output"),
          [filter_open, filter_query, filter_focus_rev] {
            const bool next = !static_cast<bool>(filter_open);
            filter_open = next;
            if (next) {
              filter_focus_rev = static_cast<std::uint64_t>(filter_focus_rev) + 1U;
            } else {
              filter_query = TextEditingValue{};
            }
          },
          13.0F
      ).Key("output-filter-toggle"),
      IdeIconToggle(
          "arrow_down",
          follow_on,
          follow_on ? UseIdeString(s::output_auto_follow_on, "Auto-Scroll to End (On)")
                    : UseIdeString(s::output_auto_follow_off, "Auto-Scroll to End (Paused — Click to Resume)"),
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
      IdeIconToggle(
          "wrap",
          wrap_on,
          UseIdeString(s::log_wrap_lines, "Toggle Soft Wrap"),
          [soft_wrap] { soft_wrap = !static_cast<bool>(soft_wrap); },
          13.0F
      ).Key("output-wrap-lines"),
      Chip(UseIdeString(s::output_only_errors, "Errors"), static_cast<bool>(only_errors))
          .OnChanged([only_errors](bool v) { only_errors = v; })
          .With(Tooltip(UseIdeString(s::output_only_errors, "Show Errors Only"))),
      copy_icon && row_count > 0U
          ? View(IconButton(*copy_icon, UseIdeString(s::log_copy_all, "Copy All Output"))
                     .With(Tooltip(UseIdeString(s::log_copy_all, "Copy All Output")))
                     .OnClick([runtime, clipboard, sel_source] {
                       CopyTextWithFeedback(runtime, clipboard, sel_source->JoinAllText(), "output log");
                     })
                     .Key("output-copy-all"))
          : View{},
      clear_icon ? View(IconButton(*clear_icon, UseIdeString(s::output_clear, "Clear Output"))
                            .With(Tooltip(UseIdeString(s::output_clear, "Clear Output")))
                            .OnClick([wb] { wb->ClearOutput(); }))
                 : View(Button(UseIdeString(s::common_clear, "Clear"))
                            .OnClick([wb] { wb->ClearOutput(); })),
    }.With(
        Frame{.height = 28.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
    std::move(filter_bar),
    std::move(log_body),
    OutputAutoScrollObserver(scroll_ctrl, auto_follow, tracker, row_count, last_entry_id),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg})
      .On<ViewEvents::KeyIntercept>([filter_open, filter_focus_rev](const KeyEvent& ev) {
        if (ev.type == KeyEventType::Down && ev.key == Key::F &&
            ev.modifiers == CommandRegistry::PrimaryModifier()) {
          filter_open = true;
          filter_focus_rev = static_cast<std::uint64_t>(filter_focus_rev) + 1U;
          return true;
        }
        return false;
      })
      .Key("ide-output-panel");
}

void RegisterBuiltinM1Modules(IdeRuntime& runtime, const IdeBuiltinFeatures& features) {
  namespace s = ::huxerui_ide::strings;
  std::weak_ptr<IdeRuntime> weak_rt = runtime.weak_from_this();

  // Categorized, searchable Settings editor tab (`settings://` scheme) is always registered.
  runtime.DocumentViews()->RegisterView(
      DocumentViewDescriptor{
          .id = "ide.settings.editor",
          .title = s::common_settings,
          .icon_id = "settings",
          .schemes = {"settings"},
          .supports_split = false,
          .priority = 300,
      },
      [](const std::shared_ptr<IdeRuntime>& rt, const std::string& uri) {
        return SettingsDocumentView(rt, uri);
      }
  );

  // Explorer panel (Left, default hidden -> 0px empty/collapsed footprint until opened).
  if (features.explorer) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.explorer",
            .title = s::panel_explorer,
            .icon_id = "explorer",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 260,
            .order = 10,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return ExplorerPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.explorer.focus",
            .title = s::cmd_focus_explorer,
            .category = s::cat_view,
            .default_shortcut = KeyChord{Key::E, CommandRegistry::PrimaryModifier(true)},
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.explorer", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_explorer, .command_id = "ide.explorer.focus", .group = "2_panels", .order = 10});
  }

  // Global Workspace Search panel.
  if (features.search) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.search",
            .title = s::panel_search,
            .icon_id = "search",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 280,
            .order = 20,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return SearchPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.search.findInFiles",
            .title = s::cmd_find_in_files,
            .category = s::cat_search,
            .default_shortcut = KeyChord{Key::F, CommandRegistry::PrimaryModifier(true)},
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.search", false);
          }
        }
    );
    runtime.Menus()->RegisterItem("edit", {.label = s::cmd_find_in_files, .command_id = "ide.search.findInFiles", .group = "2_find", .order = 30});
    runtime.Menus()->RegisterItem("view", {.label = s::panel_search, .command_id = "ide.search.findInFiles", .group = "2_panels", .order = 20});
  }

#if defined(HUXERUI_IDE_HAS_GIT)
  // Git Source Control panel (native platforms with libgit2).
  if (features.git) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.git",
            .title = s::panel_git,
            .icon_id = "git",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 280,
            .order = 30,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return GitPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.git.focus",
            .title = s::cmd_focus_git,
            .category = s::cat_git,
            .default_shortcut = KeyChord{Key::G, CommandRegistry::PrimaryModifier(true)},
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.git", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_git, .command_id = "ide.git.focus", .group = "2_panels", .order = 30});
  }
#endif

  // Document Outline symbol hierarchy panel (Left/Right sidebar).
  if (features.outline) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.outline",
            .title = s::panel_outline,
            .icon_id = "tree_view",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 260,
            .order = 40,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return OutlinePanelView(rt); }
    );
  }

  // Test Explorer & Test Runner panel (Left/Right sidebar).
  if (features.testing) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.testing",
            .title = s::panel_testing,
            .icon_id = "testing",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 290,
            .order = 45,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return TestingPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.testing.focus",
            .title = s::cmd_toggle_testing,
            .category = s::cat_test,
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.testing", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_testing, .command_id = "ide.testing.focus", .group = "2_panels", .order = 35});
  }

  // External Extensions management panel & detail view (`extension://`).
  if (features.extensions) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.extensions",
            .title = s::panel_extensions,
            .icon_id = "extensions",
            .preferred_zone = PanelZone::Left,
            .allowed_zones = {PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 280,
            .order = 50,
            .rail_section = PanelRailSection::Utility,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return ExtensionsPanelView(rt); }
    );
    runtime.DocumentViews()->RegisterView(
        DocumentViewDescriptor{
            .id = "ide.extension.detail",
            .title = "Extension",
            .icon_id = "extensions",
            .schemes = {"extension"},
            .supports_split = false,
            .priority = 300,
        },
        [](const std::shared_ptr<IdeRuntime>& rt, const std::string& uri) {
          return ExtensionDetailDocumentView(rt, uri);
        }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.panel.extensions",
            .title = s::cmd_toggle_extensions,
            .category = s::cat_view,
            .default_shortcut = KeyChord{Key::X, CommandRegistry::PrimaryModifier(true)},
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.extensions", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_extensions, .command_id = "ide.panel.extensions", .group = "2_panels", .order = 40});
  }

#if defined(HUXERUI_IDE_HAS_TERMINAL)
  // Embedded Terminal panel (Bottom, lazy-mounted only when opened).
  if (features.terminal) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.terminal",
            .title = s::panel_terminal,
            .icon_id = "terminal",
            .preferred_zone = PanelZone::Bottom,
            .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 240,
            .order = 10,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return TerminalPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.terminal.toggle",
            .title = s::cmd_toggle_terminal,
            .category = s::cat_terminal,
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
            .id = "ide.terminal.new",
            .title = s::cmd_terminal_new,
            .category = s::cat_terminal,
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            detail::RuntimeInternal::RequestOpenTerminalInDirectory(*rt, {});
          }
        }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.terminal.sendSelection",
            .title = s::cmd_terminal_send_selection,
            .category = s::cat_terminal,
            .when = "hasActiveDocument",
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            if (auto hooks = detail::RuntimeInternal::GetActiveEditorHooks(*rt); hooks && hooks->selected_text) {
              const std::string text = hooks->selected_text();
              if (!text.empty()) {
                detail::RuntimeInternal::RequestSendTextToTerminal(*rt, text, true);
              }
            }
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_terminal, .command_id = "ide.terminal.toggle", .group = "2_panels", .order = 50});
  }
#endif

  // Workspace Problems diagnostic list panel (Bottom, alongside Terminal and Build).
  if (features.problems) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.problems",
            .title = s::panel_problems,
            .icon_id = "warning",
            .preferred_zone = PanelZone::Bottom,
            .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 240,
            .order = 12,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return ProblemsPanelView(rt); }
    );
  }

  // DAP Debug workbench panel (Bottom by default; zero footprint until debugging starts).
  if (features.debug) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.debug",
            .title = s::panel_debug,
            .icon_id = "bug",
            .preferred_zone = PanelZone::Bottom,
            .allowed_zones = {PanelZone::Bottom, PanelZone::Left, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 270,
            .order = 25,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return DebugPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.panel.debug",
            .title = s::cmd_toggle_debug,
            .category = s::cat_view,
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.debug", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_debug, .command_id = "ide.panel.debug", .group = "2_panels", .order = 60});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_start, .command_id = "ide.debug.start", .group = "2_debug", .order = 10});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_stop, .command_id = "ide.debug.stop", .group = "2_debug", .order = 20});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_pause, .command_id = "ide.debug.pause", .group = "2_debug", .order = 30});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_step_over, .command_id = "ide.debug.stepOver", .group = "2_debug", .order = 40});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_step_into, .command_id = "ide.debug.stepInto", .group = "2_debug", .order = 50});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_step_out, .command_id = "ide.debug.stepOut", .group = "2_debug", .order = 60});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_toggle_bp, .command_id = "ide.debug.toggleBreakpoint", .group = "3_breakpoints", .order = 10});
    runtime.Menus()->RegisterItem("run", {.label = s::cmd_debug_clear_bp, .command_id = "ide.debug.clearBreakpoints", .group = "3_breakpoints", .order = 20});
  }

  // Build & Run project execution console (Bottom, lazy-mounted on Sync/Build/Run).
  if (features.build) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.build",
            .title = s::panel_build,
            .icon_id = "build",
            .preferred_zone = PanelZone::Bottom,
            .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 240,
            .order = 15,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return BuildPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.build.toggle",
            .title = s::cmd_toggle_build,
            .category = s::cat_view,
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.build", false);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::cmd_build_and_run, .command_id = "ide.build.toggle", .group = "2_panels", .order = 70});
    runtime.Menus()->RegisterItem("build", {.id = "ide.menu.build.active", .label = s::cmd_build_active, .command_id = "ide.project.build", .group = "1_build", .order = 10, .when = "hasProjects"});
    runtime.Menus()->RegisterItem("build", {.id = "ide.menu.build.clean", .label = s::cmd_clean_project, .command_id = "ide.project.clean", .group = "1_build", .order = 20, .when = "hasProjectCleanTask"});
    runtime.Menus()->RegisterItem("build", {.id = "ide.menu.build.sync", .label = s::cmd_sync_projects, .command_id = "ide.project.sync", .group = "1_build", .order = 30, .when = "hasProjects"});
    runtime.Menus()->RegisterItem("run", {.id = "ide.menu.run.active", .label = s::cmd_run_active, .command_id = "ide.project.run", .group = "1_run", .order = 10, .when = "hasRunConfigs"});
    runtime.Menus()->RegisterItem("run", {.id = "ide.menu.run.stop", .label = s::cmd_stop_task, .command_id = "ide.project.stop", .group = "1_run", .order = 20, .when = "hasRunConfigs"});
    runtime.Menus()->RegisterItem("run", {.id = "ide.menu.run.devices", .label = s::cmd_refresh_devices, .command_id = "ide.project.refreshDevices", .group = "4_devices", .order = 10, .when = "hasProjects"});
  }

  if (features.build || features.debug) {
    runtime.Menus()->RegisterItem("run", {.id = "ide.menu.run.editConfigs", .label = s::cmd_edit_run_configs, .command_id = "ide.run.editConfigurations", .group = "1_run", .order = 30});
  }

  // Output activity log panel (Bottom, alongside Terminal and Build).
  if (features.output) {
    runtime.Panels()->RegisterPanel(
        PanelDescriptor{
            .id = "ide.output",
            .title = s::panel_output,
            .icon_id = "output",
            .preferred_zone = PanelZone::Bottom,
            .allowed_zones = {PanelZone::Bottom, PanelZone::Right},
            .default_visible = false,
            .preferred_extent_dp = 220,
            .order = 20,
        },
        [](const std::shared_ptr<IdeRuntime>& rt) { return OutputPanelView(rt); }
    );
    runtime.Commands()->RegisterCommand(
        CommandDescriptor{
            .id = "ide.output.toggle",
            .title = s::cmd_toggle_output,
            .category = s::cat_view,
        },
        [weak_rt](std::string_view) {
          if (auto rt = weak_rt.lock()) {
            rt->Workbench()->ShowPanel("ide.output", true);
          }
        }
    );
    runtime.Menus()->RegisterItem("view", {.label = s::panel_output, .command_id = "ide.output.toggle", .group = "2_panels", .order = 80});
  }

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
  // Markdown live split preview document view provider.
  if (features.markdown_preview) {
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
  }
#endif

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  // Side-by-side / Unified Diff document view provider (`diff://` scheme).
  if (features.diff_viewer) {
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
  }
#endif
}

} // namespace huxerui::ide::ui
