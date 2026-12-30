#include "ui/internal_ui.h"
#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

constexpr std::size_t kSearchAutoThreshold = 8U;
constexpr std::size_t kInlineVariantMaxChars = 12U;

struct PickerRowAction final {
  std::string key;
  std::string icon_id;
  std::string label;
  std::string tooltip;
  bool danger = false;
  std::function<void()> on_click;
};

struct PickerItem final {
  std::string key;
  std::string label;
  std::string secondary;
  std::string icon_id;
  bool is_section_header = false;
  bool selected = false;
  bool enabled = true;
  std::function<void()> on_select;
  std::vector<PickerRowAction> actions;
};

struct PickerScrollInit final {
  bool did_initial_scroll = false;
  int last_epoch = -1;
};

enum class RunPopoverPage : int {
  Targets = 0,
  Tasks = 1,
  Devices = 2,
  Variants = 3,
};

std::string ToLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

const char* DeviceIconForPlatform(std::string_view platform) {
  if (platform == "android" || platform == "ios") {
    return "smartphone";
  }
  if (platform == "web") {
    return "globe";
  }
  return "laptop";
}

/// Returns match score >= 0 (higher is better), or -1 if `query_lower` does not match `candidate`.
int ScorePickerMatch(std::string_view candidate, std::string_view query_lower) {
  if (query_lower.empty()) {
    return 0;
  }
  const std::string lower = ToLowerAscii(candidate);
  const std::size_t pos = lower.find(query_lower);
  if (pos != std::string::npos) {
    if (pos == 0) {
      return 300 - static_cast<int>(std::min<std::size_t>(lower.size(), 100));
    }
    const char prev = lower[pos - 1];
    const bool boundary = (prev == '_' || prev == '-' || prev == '/' || prev == ' ' || prev == '.');
    return (boundary ? 220 : 140) - static_cast<int>(std::min<std::size_t>(pos, 80));
  }
  // Subsequence fallback (e.g. "edl" -> "example_dock_layout").
  std::size_t qi = 0;
  int score = 40;
  for (std::size_t ci = 0; ci < lower.size() && qi < query_lower.size(); ++ci) {
    if (lower[ci] == query_lower[qi]) {
      if (ci == 0 || lower[ci - 1] == '_' || lower[ci - 1] == '-' || lower[ci - 1] == '/' || lower[ci - 1] == ' ') {
        score += 12;
      }
      ++qi;
    }
  }
  return qi == query_lower.size() ? score : -1;
}

ThemeDefinition BuildChromelessPickerSearchTheme(const ThemeSpec& theme, TextFieldStyle field) {
  field.variant = TextFieldVariant::Outlined;
  field.label_placement = TextFieldLabelPlacement::Hidden;
  field.outlined.background = Color::Transparent();
  field.outlined.border = Color::Transparent();
  field.outlined.hovered_border = Color::Transparent();
  field.outlined.focused_border = Color::Transparent();
  field.outlined.disabled_border = Color::Transparent();
  field.outlined.focused_shadow = std::nullopt;
  field.outlined.corner_radii = CornerRadii{0.0F};
  field.outlined.minimum_height = 24.0F;
  field.border_width = 0.0F;
  field.focused_border_width = 0.0F;
  field.padding = EdgeInsets::Symmetric(2.0F, 2.0F);
  field.text_style = TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface};
  field.placeholder_style =
      TextStyle{.font = Font::System(12.5F), .foreground = WithAlpha(theme.colors.on_surface_variant, 0.72F)};
  ThemeDefinition def;
  def.Set(std::move(field));
  return def;
}

std::vector<PickerItem> FilterPickerItems(const std::vector<PickerItem>& source, std::string_view query) {
  const std::string q_lower = ToLowerAscii(query);
  if (q_lower.empty()) {
    return source;
  }

  std::vector<PickerItem> result;
  std::optional<PickerItem> pending_header;
  for (const auto& item : source) {
    if (item.is_section_header) {
      pending_header = item;
      continue;
    }
    const int label_score = ScorePickerMatch(item.label, q_lower);
    const int sec_score = item.secondary.empty() ? -1 : ScorePickerMatch(item.secondary, q_lower);
    if (label_score >= 0 || sec_score >= 0) {
      if (pending_header.has_value()) {
        result.push_back(*pending_header);
        pending_header.reset();
      }
      result.push_back(item);
    }
  }
  return result;
}

std::size_t CountSelectableItems(const std::vector<PickerItem>& items) {
  std::size_t count = 0;
  for (const auto& item : items) {
    if (!item.is_section_header) {
      ++count;
    }
  }
  return count;
}

std::optional<std::size_t> FirstSelectableIndex(const std::vector<PickerItem>& items) {
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (!items[i].is_section_header && items[i].enabled) {
      return i;
    }
  }
  return std::nullopt;
}

std::optional<std::size_t> SelectedSelectableIndex(const std::vector<PickerItem>& items) {
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (!items[i].is_section_header && items[i].selected) {
      return i;
    }
  }
  return FirstSelectableIndex(items);
}

std::optional<std::size_t> StepSelectableIndex(const std::vector<PickerItem>& items, std::optional<std::size_t> current,
    int delta) {
  if (items.empty()) {
    return std::nullopt;
  }
  const std::size_t n = items.size();
  std::size_t start = current.has_value() ? std::min(*current, n - 1) : (delta > 0 ? n - 1 : 0);
  for (std::size_t step = 0; step < n; ++step) {
    if (delta > 0) {
      start = (start + 1) % n;
    } else {
      start = (start == 0) ? (n - 1) : (start - 1);
    }
    if (!items[start].is_section_header && items[start].enabled) {
      return start;
    }
  }
  return std::nullopt;
}

[[huxerui::composable]]
View PickerRowView(PickerItem item, bool highlighted, float row_height, std::function<void()> on_hover,
    std::function<void()> on_activate) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  if (item.is_section_header) {
    return Row {
      Text(item.label)
          .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = pal.muted_text})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      !item.secondary.empty()
          ? View(Text(item.secondary)
                     .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                     .LineLimit(1))
          : View{},
    }.With(
        Frame{.height = row_height},
        Padding(EdgeInsets{.top = 6.0F, .right = 12.0F, .bottom = 2.0F, .left = 12.0F}),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center)
    );
  }

  const bool lit = highlighted || static_cast<bool>(hovered);
  const Color bg = highlighted
                       ? (is_m3 ? theme.colors.secondary_container : pal.active_bg)
                       : (lit ? pal.hover_bg : Color::Transparent());
  const Color fg = !item.enabled
                       ? pal.muted_text
                       : ((highlighted && is_m3) ? theme.colors.on_secondary_container : theme.colors.on_surface);
  const Color icon_tint = !item.enabled
                              ? pal.muted_text
                              : (item.selected ? theme.colors.primary
                                               : ((highlighted && is_m3) ? fg : pal.muted_text));
  const Color check_tint = (highlighted && is_m3) ? fg : theme.colors.primary;

  const auto lead_icon = item.icon_id.empty() ? std::nullopt : ResolveIdeIcon(item.icon_id, 13.5F);
  const auto check_icon = item.selected ? ResolveIdeIcon("check", 13.5F) : std::nullopt;
  const auto menu = UseMenu();
  const auto row_anchor = UseViewHandle();

  View trailing_actions;
  if (!item.actions.empty() && lit) {
    std::vector<View> btns;
    btns.reserve(item.actions.size());
    for (const auto& act : item.actions) {
      auto act_icon = ResolveIdeIcon(act.icon_id, 12.5F);
      const Color act_tint = act.danger ? theme.colors.error : pal.muted_text;
      View btn = Stack {
        act_icon ? View(Image(*act_icon).Tint(act_tint).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
      }.With(
          Frame{.width = 20.0F, .height = 20.0F},
          Align(HorizontalAlignment::Center, VerticalAlignment::Center),
          CornerRadius(4.0F),
          PointerCursor(PointerCursorKind::Hand)
      ).OnClick(act.on_click);
      if (!act.key.empty()) {
        btn = std::move(btn).Key(act.key);
      }
      if (!act.tooltip.empty()) {
        btn = std::move(btn).With(Tooltip(act.tooltip));
      }
      btns.push_back(std::move(btn));
    }
    trailing_actions = Row(std::move(btns)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  View row = Row {
    // Fixed 16dp leading icon slot so every item's text stays cleanly column-aligned.
    Stack {
      lead_icon ? View(Image(*lead_icon).Tint(icon_tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    }.With(Frame{.width = 16.0F, .height = 16.0F}, Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
    Text(item.label)
        .Style(TextStyle{.font = Font::System(12.5F).WithWeight(item.selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = fg})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    !item.secondary.empty()
        ? View(Text(item.secondary)
                   .Style(TextStyle{.font = Font::System(10.5F),
                                    .foreground = (highlighted && is_m3) ? fg : pal.muted_text})
                   .LineLimit(1))
        : View{},
    std::move(trailing_actions),
    // Fixed 14dp trailing check slot so checkmarks never shift leading icons or labels.
    Stack {
      check_icon ? View(Image(*check_icon).Tint(check_tint).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    }.With(Frame{.width = 14.0F, .height = 14.0F}, Align(HorizontalAlignment::Center, VerticalAlignment::Center)),
  }.With(
      Frame{.height = row_height},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      CornerRadius(is_m3 ? 8.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(item.enabled ? PointerCursorKind::Hand : PointerCursorKind::Default),
      row_anchor
  );

  if (!item.key.empty()) {
    row = std::move(row).Key(item.key);
  }
  if (item.enabled) {
    row = std::move(row)
              .OnClick(std::move(on_activate))
              .On<ViewEvents::Hover>([hovered, on_hover = std::move(on_hover)](const HoverEvent& ev) {
                if (ev.type == HoverEventType::Enter) {
                  hovered = true;
                  if (on_hover) on_hover();
                } else if (ev.type == HoverEventType::Leave) {
                  hovered = false;
                }
              });
    if (!item.actions.empty()) {
      auto actions_copy = item.actions;
      row = std::move(row).On<ViewEvents::ContextMenuRequested>(
          [menu, actions_copy = std::move(actions_copy)](Point pt) {
            std::vector<MenuEntry> entries;
            entries.reserve(actions_copy.size());
            for (const auto& act : actions_copy) {
              entries.push_back(MakeIdeMenuItem(act.icon_id, act.label.empty() ? act.tooltip : act.label, act.on_click));
            }
            menu.ShowAt(pt, std::move(entries));
          });
    }
  }
  return Row {std::move(row).With(Grow())}.With(
      Frame{.height = row_height},
      Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center)
  );
}

/// Recessed segmented pill item used inside a unified track (e.g. Targets | Tasks, Debug | Release).
[[huxerui::composable]]
View SegmentedTrackItem(std::string label, std::optional<std::size_t> count, bool active, float item_height,
    std::function<void()> on_click, std::string key) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container : pal.elevated_bg)
                       : (static_cast<bool>(hovered)
                              ? WithAlpha(theme.colors.on_surface, dark ? 0.06F : 0.045F)
                              : Color::Transparent());
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.on_surface)
                       : pal.muted_text;
  const Color badge_bg = active
                             ? WithAlpha(theme.colors.primary, dark ? 0.22F : 0.13F)
                             : WithAlpha(theme.colors.on_surface, dark ? 0.09F : 0.07F);
  const Color badge_fg = active ? theme.colors.primary : pal.muted_text;

  View pill = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = fg})
        .LineLimit(1),
    count.has_value()
        ? View(Text(std::to_string(*count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F).WithWeight(FontWeight::Medium),
                                    .foreground = badge_fg})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{badge_bg}, CornerRadius(7.0F)))
        : View{},
  }.With(
      Frame{.height = item_height},
      Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border((active && !is_m3) ? WithAlpha(theme.colors.on_surface, dark ? 0.10F : 0.08F)
                                : Color::Transparent(),
             (active && !is_m3) ? 1.0F : 0.0F),
      CornerRadius(is_m3 ? 10.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand)
  );

  if (active && !is_m3 && !is_flat) {
    pill = std::move(pill).With(
        Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.28F : 0.07F), .offset = {0.0F, 1.0F}, .blur_radius = 2.0F});
  }

  return std::move(pill)
      .Key(std::move(key))
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

/// Recessed track container housing 2+ `SegmentedTrackItem`s so segmented choices read as one cohesive control.
View SegmentedTrack(std::vector<View> items, const IdeWorkbenchStyle& wb_style, const ThemeSpec& theme) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const Color track_bg = is_m3 ? theme.colors.surface_container_highest
                               : WithAlpha(theme.colors.on_surface, dark ? 0.095F : 0.065F);
  return Row(std::move(items))
      .With(
          Padding(EdgeInsets::All(2.0F)),
          Spacing(2.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{track_bg},
          CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F))
      );
}

[[huxerui::composable]]
View CompactActionPill(std::string label, std::string icon_id, bool accented, std::string tooltip,
    std::function<void()> on_click, std::string key) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const bool lit = static_cast<bool>(hovered);
  const Color bg = accented
                       ? (is_m3 ? theme.colors.secondary_container
                                : WithAlpha(theme.colors.primary, dark ? 0.22F : 0.13F))
                       : (lit ? pal.hover_bg : pal.elevated_bg);
  const Color border = accented
                           ? (is_m3 ? Color::Transparent()
                                    : WithAlpha(theme.colors.primary, dark ? 0.45F : 0.34F))
                           : pal.hairline;
  const Color fg = accented ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                            : theme.colors.on_surface_variant;
  const auto icon = icon_id.empty() ? std::nullopt : ResolveIdeIcon(icon_id, 12.0F);

  return Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(accented ? FontWeight::SemiBold : FontWeight::Medium),
                         .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 22.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border, (accented && is_m3) ? 0.0F : 1.0F),
      CornerRadius(is_m3 ? 11.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .Key(std::move(key))
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

/// Full-width clickable key-value drill-down row (e.g. `Device    💻 This Mac (macOS) ▸`).
[[huxerui::composable]]
View DrilldownFooterRow(std::string title, std::string value_label, std::string value_icon_id, std::string tooltip,
    std::function<void()> on_click, std::string key) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const auto val_icon = value_icon_id.empty() ? std::nullopt : ResolveIdeIcon(value_icon_id, 13.0F);
  const auto chev_icon = ResolveIdeIcon("chevron_right", 12.5F);

  View inner = Row {
    Text(std::move(title))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium), .foreground = pal.muted_text})
        .LineLimit(1),
    Spacer().With(Grow()),
    val_icon ? View(Image(*val_icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(std::move(value_label))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Frame{.max_width = 178.0F}),
    chev_icon ? View(Image(*chev_icon).Tint(pal.muted_text).With(Frame{.width = 12.5F, .height = 12.5F})) : View{},
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(is_m3 ? 8.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
  )
      .Key(std::move(key))
      .OnClick(std::move(on_click))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });

  return Row {std::move(inner).With(Grow())}.With(
      Padding(EdgeInsets::Symmetric(4.0F, 1.0F)),
      CrossAlign(CrossAxisAlignment::Center)
  );
}

[[huxerui::composable]]
View PickerFooterActionRow(PickerFooterAction action, PopupContext ctx, std::string key = {}) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  const auto icon = action.icon_id.empty() ? std::nullopt : ResolveIdeIcon(action.icon_id, 13.0F);
  View btn = Row {
    icon ? View(Image(*icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(action.label)
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium),
                         .foreground = theme.colors.on_surface})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(is_m3 ? 8.0F : (is_flat ? 4.0F : 6.0F)),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick([cb = std::move(action.on_click), ctx] {
        (void)ctx.Dismiss();
        if (cb) {
          cb();
        }
      })
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });

  if (!key.empty()) {
    btn = std::move(btn).Key(std::move(key));
  }
  return Row {std::move(btn).With(Grow())}.With(
      Padding(EdgeInsets::Symmetric(6.0F, 4.0F)),
      Background{pal.chrome_bg},
      CrossAlign(CrossAxisAlignment::Center)
  );
}

/// Shared searchable, height-capped, keyboard-navigable popover card shell.
/// Reserves a clean 1px inset inside the outer bordered frame so inner section backgrounds never paint over the card border.
[[huxerui::composable]]
View IdePickerCard(std::vector<PickerItem> all_items, PopupContext ctx, float width_dp, float max_list_height_dp,
    std::string search_placeholder, std::string empty_message, std::string card_key, int scope_epoch,
    bool dismiss_on_select, std::function<void()> on_escape, View header_view, View footer_view) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  auto query = UseState(TextEditingValue{});
  auto highlighted = UseState<std::optional<std::size_t>>(std::nullopt);
  auto scroll_ctrl = UseScrollController();
  const auto scroll_init = UseState(std::make_shared<PickerScrollInit>()).Get();
  const auto search_focus = UseViewHandle();
  const auto root_focus = UseViewHandle();

  const std::size_t total_selectable = CountSelectableItems(all_items);
  const bool show_search = (total_selectable > kSearchAutoThreshold) || !query->text.empty();

  const std::string query_text = query->text;
  auto filtered = std::make_shared<std::vector<PickerItem>>(FilterPickerItems(all_items, query_text));
  const std::size_t matched_selectable = CountSelectableItems(*filtered);

  // Resolve valid highlighted index within the filtered list.
  std::optional<std::size_t> active_idx = highlighted;
  if (!active_idx.has_value() || *active_idx >= filtered->size() || (*filtered)[*active_idx].is_section_header ||
      !(*filtered)[*active_idx].enabled) {
    active_idx = query_text.empty() ? SelectedSelectableIndex(*filtered) : FirstSelectableIndex(*filtered);
  }

  // Auto-focus search field (when shown) or popover root so keyboard navigation works immediately.
  Lifecycle(
      [show_search, search_focus, root_focus] {
        if (show_search) {
          search_focus.RequestFocus();
        } else {
          root_focus.RequestFocus();
        }
      },
      show_search,
      scope_epoch
  );

  // On open or page/tab switch, reset filter query and center the currently active item in the viewport.
  Lifecycle(
      [scroll_ctrl, scroll_init, query, highlighted, active_idx, scope_epoch, count = filtered->size()] {
        if (scroll_init->last_epoch != scope_epoch) {
          const bool was_initialized = scroll_init->last_epoch != -1;
          scroll_init->last_epoch = scope_epoch;
          scroll_init->did_initial_scroll = false;
          if (was_initialized) {
            query = TextEditingValue{};
            highlighted = std::nullopt;
          }
        }
        if (!scroll_init->did_initial_scroll && active_idx.has_value() && count > 0 && scroll_ctrl.IsConnected()) {
          scroll_init->did_initial_scroll = true;
          (void)scroll_ctrl.ScrollToItem(*active_idx, ScrollAlignment::Center);
        }
      },
      scope_epoch,
      filtered->size()
  );

  auto activate_current = [filtered, active_idx, ctx, dismiss_on_select] {
    if (!active_idx.has_value() || *active_idx >= filtered->size()) {
      return;
    }
    const auto& chosen = (*filtered)[*active_idx];
    if (chosen.is_section_header || !chosen.enabled) {
      return;
    }
    auto cb = chosen.on_select;
    if (dismiss_on_select) {
      (void)ctx.Dismiss();
    }
    if (cb) {
      cb();
    }
  };

  const float row_height = is_m3 ? 30.0F : 28.0F;
  const float natural_h = static_cast<float>(filtered->size()) * row_height + 8.0F;
  const float list_height = std::min(natural_h, max_list_height_dp);
  const float card_radius = is_m3 ? 14.0F : (is_flat ? 6.0F : 10.0F);

  const auto search_icon = ResolveIdeIcon("search", 13.5F);
  const auto close_icon = ResolveIdeIcon("close", 12.0F);

  View search_bar;
  if (show_search) {
    const std::string count_text =
        query_text.empty() ? std::to_string(total_selectable)
                           : (std::to_string(matched_selectable) + "/" + std::to_string(total_selectable));
    search_bar = Column {
      Theme(
          BuildChromelessPickerSearchTheme(theme, UseEnvironment<TextFieldStyle>()),
          Row {
            search_icon
                ? View(Image(*search_icon).Tint(pal.muted_text).With(Frame{.width = 13.5F, .height = 13.5F}))
                : View{},
            TextField(query)
                .Placeholder(std::move(search_placeholder))
                .OnChanged([query, highlighted](const TextEditingValue& next) {
                  query = next;
                  highlighted = std::nullopt;
                })
                .OnSubmitted(activate_current)
                .With(search_focus, Grow())
                .Key("picker-search-field"),
            !query_text.empty() && close_icon
                ? View(IconButton(*close_icon, "Clear Filter")
                           .OnClick([query, highlighted] {
                             query = TextEditingValue{};
                             highlighted = std::nullopt;
                           }))
                : View{},
            Text(count_text)
                .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                .LineLimit(1),
          }.With(
              Frame{.height = 34.0F},
              Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
              Spacing(6.0F),
              CrossAlign(CrossAxisAlignment::Center)
          )
      ),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }

  View list_body;
  if (filtered->empty()) {
    list_body = Column {
      Text(query_text.empty() ? empty_message : ("No matches for \"" + query_text + "\""))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
    }.With(
        Frame{.height = 64.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 12.0F)),
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    );
  } else {
    list_body = VirtualList(filtered->size(),
                            [filtered, active_idx, row_height, highlighted, ctx, dismiss_on_select](
                                std::size_t index) -> View {
                              const PickerItem& item = (*filtered)[index];
                              const bool is_hi = active_idx.has_value() && *active_idx == index;
                              auto cb = item.on_select;
                              return PickerRowView(
                                  item,
                                  is_hi,
                                  row_height,
                                  [highlighted, index] { highlighted = index; },
                                  [cb = std::move(cb), ctx, dismiss_on_select] {
                                    if (dismiss_on_select) {
                                      (void)ctx.Dismiss();
                                    }
                                    if (cb) {
                                      cb();
                                    }
                                  }
                              );
                            })
                    .Controller(scroll_ctrl)
                    .ItemExtent(row_height)
                    .With(
                        Frame{.height = list_height},
                        Padding(EdgeInsets::Symmetric(0.0F, 4.0F)),
                        ScrollBar()
                    )
                    .Key("picker-list");
  }

  return Column {
    std::move(header_view),
    std::move(search_bar),
    std::move(list_body),
    std::move(footer_view),
  }.With(
      root_focus,
      Focusable{},
      Frame{.width = width_dp},
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      CornerRadius(card_radius),
      ClipChildren(),
      IdeCardOutline{
          .color = is_m3 ? pal.hairline : pal.strong_border,
          .width = 1.0F,
          .radius = card_radius,
      },
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.52F : 0.16F), .offset = {0.0F, 8.0F}, .blur_radius = 22.0F}
  )
      .Key(std::move(card_key))
      .On<ViewEvents::KeyIntercept>(
          [ctx, on_escape = std::move(on_escape), filtered, active_idx, highlighted, scroll_ctrl, activate_current](
              const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape) {
              if (on_escape) {
                on_escape();
              } else {
                (void)ctx.Dismiss();
              }
              return true;
            }
            if (ev.key == Key::ArrowDown) {
              if (const auto next = StepSelectableIndex(*filtered, active_idx, +1); next.has_value()) {
                highlighted = next;
                if (scroll_ctrl.IsConnected()) {
                  (void)scroll_ctrl.ScrollToItem(*next, ScrollAlignment::Center);
                }
              }
              return true;
            }
            if (ev.key == Key::ArrowUp) {
              if (const auto next = StepSelectableIndex(*filtered, active_idx, -1); next.has_value()) {
                highlighted = next;
                if (scroll_ctrl.IsConnected()) {
                  (void)scroll_ctrl.ScrollToItem(*next, ScrollAlignment::Center);
                }
              }
              return true;
            }
            if (ev.key == Key::Enter) {
              activate_current();
              return true;
            }
            return false;
          }
      );
}

[[huxerui::composable]]
View RunConfigurationPopoverView(std::shared_ptr<IdeRuntime> runtime, PopupContext ctx) {
  const ProjectServiceSnapshot snap = runtime->Projects()->ObservableSnapshot();
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  // Launch project sync / task coroutines on the application scope so dismissing the popover never cancels them.
  const auto tasks = UseApplicationTaskScope();

  auto page_state = UseState<int>(static_cast<int>(RunPopoverPage::Targets));
  auto main_tab_state = UseState<int>(static_cast<int>(RunPopoverPage::Targets));

  const ProjectSnapshot* sel_proj = nullptr;
  for (std::size_t i = 0; i < snap.projects.size() && i < snap.project_keys.size(); ++i) {
    if (snap.project_keys[i] == snap.active_project_key) {
      sel_proj = &snap.projects[i];
      break;
    }
  }
  if (!sel_proj && !snap.projects.empty()) {
    sel_proj = &snap.projects.front();
  }

  const float popover_w = compact ? 292.0F : 324.0F;
  const float max_list_h = compact ? 184.0F : 292.0F;

  const auto current_page = static_cast<RunPopoverPage>(static_cast<int>(page_state));
  const int saved_main_tab = static_cast<int>(main_tab_state);

  namespace s = ::huxerui_ide::strings;
  const std::string back_label = UseIdeString(s::common_back, "Back");
  const std::string refresh_devices_label = UseIdeString(s::cmd_refresh_devices, "Refresh Target Devices");

  // Sub-view: Target Devices (in-place drill-down, vertical VirtualList + auto search + Refresh)
  if (current_page == RunPopoverPage::Devices) {
    std::vector<PickerItem> device_items;
    device_items.reserve(snap.devices.size());
    for (const auto& d : snap.devices) {
      const std::string did = d.id;
      device_items.push_back(PickerItem{
          .key = "run-config-device-" + did,
          .label = d.name,
          .secondary = d.online ? d.platform : "offline",
          .icon_id = DeviceIconForPlatform(d.platform),
          .selected = (d.id == snap.active_device_id),
          .on_select = [runtime, did, page_state, saved_main_tab] {
            runtime->Projects()->SetActiveDevice(did);
            page_state = saved_main_tab;
          },
      });
    }

    const auto back_icon = ResolveIdeIcon("chevron_left", 14.0F);
    const auto refresh_icon = ResolveIdeIcon("refresh", 13.0F);
    View sub_header = Column {
      Row {
        back_icon ? View(IconButton(*back_icon, back_label)
                             .With(Tooltip(back_label))
                             .OnClick([page_state, saved_main_tab] { page_state = saved_main_tab; })
                             .Key("run-config-back"))
                  : View(Button(back_label)
                             .OnClick([page_state, saved_main_tab] { page_state = saved_main_tab; })
                             .Key("run-config-back")),
        Text(UseIdeString(s::picker_target_device, "Target Device"))
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .With(Grow()),
        refresh_icon ? View(IconButton(*refresh_icon, refresh_devices_label)
                                .With(Tooltip(refresh_devices_label))
                                .OnClick([runtime] {
                                  (void)runtime->Commands()->Execute("ide.project.refreshDevices");
                                })
                                .Key("run-config-refresh-devices"))
                     : View{},
      }.With(
          Frame{.height = 36.0F},
          Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));

    return IdePickerCard(
        std::move(device_items),
        ctx,
        popover_w,
        max_list_h,
        UseIdeString(s::picker_filter_devices, "Filter devices..."),
        UseIdeString(s::picker_no_devices, "No target devices detected."),
        "run-config-popover",
        static_cast<int>(RunPopoverPage::Devices),
        false,
        [page_state, saved_main_tab] { page_state = saved_main_tab; },
        std::move(sub_header),
        View{}
    );
  }

  // Sub-view: Build Variants (in-place drill-down for 3+ variants or long flavor names)
  if (current_page == RunPopoverPage::Variants) {
    std::vector<PickerItem> variant_items;
    if (sel_proj) {
      const std::string pkey = snap.active_project_key;
      variant_items.reserve(sel_proj->variants.size());
      for (const auto& v : sel_proj->variants) {
        const std::string vid = v.id;
        variant_items.push_back(PickerItem{
            .key = "run-config-variant-" + vid,
            .label = v.name,
            .secondary = v.target_platform,
            .icon_id = "layers",
            .selected = (v.id == snap.active_variant_id),
            .on_select = [runtime, tasks, pkey, vid, page_state, saved_main_tab] {
              runtime->Projects()->SetActiveVariant(vid);
              tasks.Launch([runtime, pkey, vid]() -> Task<void> {
                (void)co_await runtime->Projects()->SyncProjectAsync(pkey, vid);
              });
              page_state = saved_main_tab;
            },
        });
      }
    }

    const auto back_icon = ResolveIdeIcon("chevron_left", 14.0F);
    View sub_header = Column {
      Row {
        back_icon ? View(IconButton(*back_icon, back_label)
                             .With(Tooltip(back_label))
                             .OnClick([page_state, saved_main_tab] { page_state = saved_main_tab; })
                             .Key("run-config-back"))
                  : View(Button(back_label)
                             .OnClick([page_state, saved_main_tab] { page_state = saved_main_tab; })
                             .Key("run-config-back")),
        Text(UseIdeString(s::picker_build_variant, "Build Variant"))
            .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .With(Grow()),
      }.With(
          Frame{.height = 36.0F},
          Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
          Spacing(4.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));

    return IdePickerCard(
        std::move(variant_items),
        ctx,
        popover_w,
        max_list_h,
        UseIdeString(s::picker_filter_variants, "Filter variants..."),
        UseIdeString(s::picker_no_variants, "No build variants available."),
        "run-config-popover",
        static_cast<int>(RunPopoverPage::Variants),
        false,
        [page_state, saved_main_tab] { page_state = saved_main_tab; },
        std::move(sub_header),
        View{}
    );
  }

  // Main View: Targets / Tasks (built directly from unified `snap.run_configs`)
  const std::string lbl_badge_custom = UseIdeString(s::run_cfg_badge_custom, "Custom");
  const std::string lbl_badge_modified = UseIdeString(s::run_cfg_badge_modified, "Modified");
  const std::string lbl_badge_attach = UseIdeString(s::run_cfg_badge_attach, "Attach");
  const std::string lbl_edit_configs = UseIdeString(s::cmd_edit_run_configs, "Edit Configurations...");

  auto icon_for_cfg = [](const RunConfiguration& cfg) -> const char* {
    if (cfg.IsAttach()) return "bug";
    if (cfg.IsExecutable()) return "terminal";
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
      const std::string kind_lower = ToLowerAscii(t->target_kind);
      if (kind_lower == "test") return "circle_check";
      if (kind_lower == "service") return "globe";
    }
    return "play";
  };

  auto badge_for_cfg = [&](const RunConfiguration& cfg) -> std::string {
    if (cfg.IsAttach()) return lbl_badge_attach;
    if (cfg.origin == RunConfigOrigin::UserCreated) return lbl_badge_custom;
    if (cfg.origin == RunConfigOrigin::Modified) return lbl_badge_modified;
    if (const auto* t = std::get_if<ProjectTargetLaunch>(&cfg.launch)) {
      const std::string kind_lower = ToLowerAscii(t->target_kind);
      if (!kind_lower.empty() && kind_lower != "app") {
        return kind_lower;
      }
    }
    return {};
  };

  std::vector<PickerItem> target_items;
  std::vector<const RunConfiguration*> user_configs;
  for (const auto& rc : snap.run_configs) {
    if (rc.origin == RunConfigOrigin::UserCreated) {
      user_configs.push_back(&rc);
    }
  }
  if (!user_configs.empty()) {
    if (!snap.projects.empty()) {
      target_items.push_back(PickerItem{
          .label = lbl_badge_custom,
          .is_section_header = true,
      });
    }
    for (const RunConfiguration* rc : user_configs) {
      const std::string rc_id = rc->id;
      target_items.push_back(PickerItem{
          .key = "rc-item-" + rc_id,
          .label = rc->name,
          .secondary = badge_for_cfg(*rc),
          .icon_id = icon_for_cfg(*rc),
          .selected = (rc_id == snap.active_run_config_id),
          .on_select = [runtime, rc_id] { runtime->Projects()->SetActiveRunConfig(rc_id); },
      });
    }
  }

  const bool multi_project = snap.projects.size() > 1 || (!user_configs.empty() && !snap.projects.empty());
  for (std::size_t p_idx = 0; p_idx < snap.projects.size() && p_idx < snap.project_keys.size(); ++p_idx) {
    const auto& proj = snap.projects[p_idx];
    const std::string& p_key = snap.project_keys[p_idx];
    if (multi_project) {
      target_items.push_back(PickerItem{
          .label = proj.name,
          .secondary = proj.system_id,
          .is_section_header = true,
      });
    }
    bool has_proj_configs = false;
    for (const auto& rc : snap.run_configs) {
      if (rc.origin == RunConfigOrigin::UserCreated || rc.ProjectKey() != p_key) {
        continue;
      }
      has_proj_configs = true;
      const std::string rc_id = rc.id;
      target_items.push_back(PickerItem{
          .key = "rc-item-" + rc_id,
          .label = rc.name,
          .secondary = badge_for_cfg(rc),
          .icon_id = icon_for_cfg(rc),
          .selected = (rc_id == snap.active_run_config_id),
          .on_select = [runtime, rc_id] { runtime->Projects()->SetActiveRunConfig(rc_id); },
      });
    }
    if (!has_proj_configs) {
      target_items.push_back(PickerItem{
          .key = "rc-proj-" + p_key,
          .label = proj.name,
          .secondary = proj.system_id,
          .icon_id = "layers",
          .selected = (p_key == snap.active_project_key),
          .on_select = [runtime, p_key] { runtime->Projects()->SetActiveProject(p_key); },
      });
    }
  }

  std::vector<PickerItem> task_items;
  if (sel_proj && !sel_proj->tasks.empty()) {
    const std::string pkey = snap.active_project_key;
    for (const auto& t : sel_proj->tasks) {
      const std::string tid = t.id;
      const char* t_icon = t.category == "test"
                               ? "circle_check"
                               : (t.category == "package" ? "package"
                                                          : (t.category == "clean" ? "eraser" : "build"));
      task_items.push_back(PickerItem{
          .key = "task-item-" + tid,
          .label = t.name,
          .secondary = t.category,
          .icon_id = t_icon,
          .on_select = [runtime, tasks, pkey, tid] {
            runtime->Workbench()->ShowPanel("ide.build", false);
            tasks.Launch([runtime, pkey, tid]() -> Task<void> {
              auto res = co_await runtime->Projects()->RunTaskAsync(pkey, tid);
              if (!res.Succeeded()) {
                runtime->Workbench()->SetStatusMessage("Task failed: " + res.Error().message, true);
              } else if (res.Value() == 0) {
                runtime->Workbench()->SetStatusMessage("Task succeeded", false);
              } else {
                runtime->Workbench()->SetStatusMessage(
                    "Task failed (exit " + std::to_string(res.Value()) + ")", true);
              }
            });
          },
      });
    }
  }

  const bool has_tasks = !task_items.empty();
  const int cur_tab = (has_tasks && current_page == RunPopoverPage::Tasks) ? 1 : 0;
  const std::size_t target_count = CountSelectableItems(target_items);

  // Header: Unified recessed segmented control (`Targets | Tasks`).
  View header_view;
  if (has_tasks) {
    std::vector<View> seg_items;
    seg_items.push_back(SegmentedTrackItem(
        UseIdeString(s::picker_targets, "Targets"),
        target_count,
        cur_tab == 0,
        24.0F,
        [page_state, main_tab_state] {
          page_state = static_cast<int>(RunPopoverPage::Targets);
          main_tab_state = static_cast<int>(RunPopoverPage::Targets);
        },
        "run-config-tab-targets"
    ));
    seg_items.push_back(SegmentedTrackItem(
        UseIdeString(s::common_tasks, "Tasks"),
        task_items.size(),
        cur_tab == 1,
        24.0F,
        [page_state, main_tab_state] {
          page_state = static_cast<int>(RunPopoverPage::Tasks);
          main_tab_state = static_cast<int>(RunPopoverPage::Tasks);
        },
        "run-config-tab-tasks"
    ));
    header_view = Column {
      Row {
        SegmentedTrack(std::move(seg_items), wb_style, theme),
        Spacer().With(Grow()),
      }.With(
          Frame{.height = 38.0F},
          Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.chrome_bg}
      ),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }

  // Pinned footer: Adaptive Variant row + Drill-down Device row + Project summary & Sync.
  std::vector<View> footer_rows;
  footer_rows.push_back(Divider());
  const std::string variant_label = UseIdeString(s::picker_variant, "Variant");
  const std::string device_label = UseIdeString(s::picker_device, "Device");

  if (sel_proj && !sel_proj->variants.empty()) {
    bool use_inline_segments = sel_proj->variants.size() <= 2;
    if (use_inline_segments) {
      for (const auto& v : sel_proj->variants) {
        if (v.name.size() > kInlineVariantMaxChars) {
          use_inline_segments = false;
          break;
        }
      }
    }

    if (use_inline_segments) {
      std::vector<View> var_segs;
      const std::string pkey = snap.active_project_key;
      for (const auto& v : sel_proj->variants) {
        const std::string vid = v.id;
        const bool is_active = (v.id == snap.active_variant_id);
        var_segs.push_back(SegmentedTrackItem(
            v.name,
            std::nullopt,
            is_active,
            20.0F,
            [runtime, tasks, pkey, vid] {
              runtime->Projects()->SetActiveVariant(vid);
              tasks.Launch([runtime, pkey, vid]() -> Task<void> {
                (void)co_await runtime->Projects()->SyncProjectAsync(pkey, vid);
              });
            },
            "run-config-variant-" + vid
        ));
      }
      footer_rows.push_back(
          Row {
            Text(variant_label)
                .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                                 .foreground = pal.muted_text})
                .LineLimit(1),
            Spacer().With(Grow()),
            SegmentedTrack(std::move(var_segs), wb_style, theme),
          }.With(
              Frame{.height = 32.0F},
              Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
              Spacing(8.0F),
              CrossAlign(CrossAxisAlignment::Center),
              Background{pal.chrome_bg}
          )
      );
    } else {
      std::string active_var_label = sel_proj->variants.front().name;
      for (const auto& v : sel_proj->variants) {
        if (v.id == snap.active_variant_id) {
          active_var_label = v.name;
          break;
        }
      }
      footer_rows.push_back(
          Column {
            DrilldownFooterRow(
                variant_label,
                std::move(active_var_label),
                "layers",
                UseIdeString(s::picker_build_variant, "Build Variant"),
                [page_state, main_tab_state, cur_tab] {
                  main_tab_state = cur_tab;
                  page_state = static_cast<int>(RunPopoverPage::Variants);
                },
                "run-config-open-variants"
            ),
          }.With(Background{pal.chrome_bg}, CrossAlign(CrossAxisAlignment::Stretch))
      );
    }
  }

  if (!snap.devices.empty()) {
    const sdk::TargetDevice* active_dev = &snap.devices.front();
    for (const auto& d : snap.devices) {
      if (d.id == snap.active_device_id) {
        active_dev = &d;
        break;
      }
    }
    const std::string dev_label = active_dev->online ? active_dev->name : (active_dev->name + " (offline)");
    footer_rows.push_back(
        Column {
          DrilldownFooterRow(
              device_label,
              dev_label,
              DeviceIconForPlatform(active_dev->platform),
              UseIdeString(s::picker_target_device, "Target Device"),
              [page_state, main_tab_state, cur_tab] {
                main_tab_state = cur_tab;
                page_state = static_cast<int>(RunPopoverPage::Devices);
              },
              "run-config-open-devices"
          ),
        }.With(Background{pal.chrome_bg}, CrossAlign(CrossAxisAlignment::Stretch))
    );
  }

  footer_rows.push_back(Divider());
  footer_rows.push_back(
      PickerFooterActionRow(
          PickerFooterAction{
              .icon_id = "sliders",
              .label = lbl_edit_configs,
              .on_click =
                  [runtime, active_id = snap.active_run_config_id] {
                    detail::RuntimeInternal::RequestOpenRunConfigEditor(*runtime, active_id);
                  },
          },
          ctx,
          "run-config-edit-btn"
      )
  );

  if (sel_proj) {
    const bool is_stale = !snap.stale_project_keys.empty();
    const std::string proj_meta = sel_proj->name + " · " + sel_proj->system_id;
    footer_rows.push_back(Divider());
    footer_rows.push_back(
        Row {
          Text(proj_meta)
              .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Grow()),
          CompactActionPill(
              UseIdeString(s::common_sync, "Sync"),
              "refresh",
              is_stale,
              UseIdeString(s::cmd_sync_projects, "Sync Projects"),
              [runtime, ctx] {
                (void)ctx.Dismiss();
                (void)runtime->Commands()->Execute("ide.project.sync");
              },
              "run-config-sync-btn"
          ),
        }.With(
            Frame{.height = 32.0F},
            Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.chrome_bg}
        )
    );
  }

  View footer_view = Column(std::move(footer_rows)).With(CrossAlign(CrossAxisAlignment::Stretch));

  return IdePickerCard(
      cur_tab == 0 ? std::move(target_items) : std::move(task_items),
      ctx,
      popover_w,
      max_list_h,
      cur_tab == 0 ? UseIdeString(s::picker_filter_targets, "Filter targets...")
                   : UseIdeString(s::picker_filter_tasks, "Filter tasks..."),
      cur_tab == 0 ? "No run configurations available." : "No tasks defined for this project.",
      "run-config-popover",
      cur_tab,
      true,
      {},
      std::move(header_view),
      std::move(footer_view)
  );
}

[[huxerui::composable]]
View GitBranchPopoverView(std::shared_ptr<IdeRuntime> runtime, std::vector<GitBranchInfo> branches,
    PickerFooterAction footer_action, std::function<void(const std::string&)> on_switched, PopupContext ctx) {
  namespace s = ::huxerui_ide::strings;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  // Launch branch coroutines on the application scope so dismissing the popover never cancels them.
  const auto tasks = UseApplicationTaskScope();
  const auto dialog = UseDialog();

  std::vector<GitBranchInfo> local_branches;
  std::vector<GitBranchInfo> remote_branches;
  std::string current_branch = runtime->Git()->Snapshot().branch_name;
  for (const auto& b : branches) {
    if (b.is_remote) {
      if (b.name.ends_with("/HEAD")) {
        continue;
      }
      remote_branches.push_back(b);
    } else {
      if (b.is_current) {
        current_branch = b.name;
      }
      local_branches.push_back(b);
    }
  }

  const std::string lbl_local = UseIdeString(s::git_branches_local, "LOCAL");
  const std::string lbl_remote = UseIdeString(s::git_branches_remote, "REMOTE");
  const std::string tip_merge = UseIdeString(s::git_branch_merge_tooltip, "Merge into Current Branch");
  const std::string tip_delete = UseIdeString(s::git_branch_delete_tooltip, "Delete Local Branch");
  const std::string lbl_merge_into =
      current_branch.empty()
          ? tip_merge
          : UseIdeFormat(StringVariant::Format(s::git_branch_merge_into_fmt, current_branch),
                         "Merge into " + current_branch);
  const std::string del_title = UseIdeString(s::git_branch_delete_title, "Delete Branch?");
  const std::string del_confirm = UseIdeString(s::common_delete, "Delete");
  const std::string cancel_lbl = UseIdeString(s::common_cancel, "Cancel");

  std::vector<PickerItem> items;
  items.reserve(local_branches.size() + remote_branches.size() + 2U);

  const bool show_sections = !remote_branches.empty();
  if (show_sections && !local_branches.empty()) {
    items.push_back(PickerItem{
        .key = "branch-section-local",
        .label = lbl_local,
        .is_section_header = true,
    });
  }

  for (const auto& b : local_branches) {
    const std::string name = b.name;
    const bool is_current = b.is_current;
    std::vector<PickerRowAction> actions;
    if (!is_current) {
      actions.push_back(PickerRowAction{
          .key = "branch-merge-" + name,
          .icon_id = "git_merge",
          .label = lbl_merge_into,
          .tooltip = lbl_merge_into,
          .danger = false,
          .on_click = [runtime, tasks, name, ctx] {
            (void)ctx.Dismiss();
            tasks.Launch([runtime, name]() -> Task<void> {
              auto res = co_await runtime->Git()->MergeBranchAsync(name);
              if (!res.Succeeded()) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_merge_failed_fmt, res.Error().message), true);
                co_return;
              }
              co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
              if (res->has_conflicts) {
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_merge_conflicts_fmt, res->summary.conflict_count), true);
                runtime->Workbench()->ShowPanel("ide.git", false);
              } else {
                runtime->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_git_merged_fmt, name), false);
              }
            });
          },
      });
      actions.push_back(PickerRowAction{
          .key = "branch-delete-" + name,
          .icon_id = "trash",
          .label = tip_delete,
          .tooltip = tip_delete,
          .danger = true,
          .on_click = [runtime, tasks, dialog, name, ctx, del_title, del_confirm, cancel_lbl] {
            (void)ctx.Dismiss();
            const std::string body =
                GetIdeFormat(runtime.get(), StringVariant::Format(s::git_branch_delete_body_fmt, name),
                             "Delete local branch \"" + name + "\"?");
            dialog.Show(del_title, body, del_confirm, cancel_lbl, [runtime, tasks, name] {
              tasks.Launch([runtime, name]() -> Task<void> {
                auto res = co_await runtime->Git()->DeleteBranchAsync(name);
                if (res.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage(
                      StringVariant::Format(s::msg_git_branch_deleted_fmt, name), false);
                } else {
                  runtime->Workbench()->SetStatusMessage(
                      StringVariant::Format(s::msg_git_branch_delete_failed_fmt, res.Error().message), true);
                }
              });
            });
          },
      });
    }

    items.push_back(PickerItem{
        .key = "branch-item-" + name,
        .label = name,
        .secondary = b.upstream,
        .icon_id = "git_branch",
        .selected = is_current,
        .enabled = true,
        .on_select = is_current
                         ? std::function<void()>{}
                         : std::function<void()>([runtime, tasks, name, on_switched] {
                             tasks.Launch([runtime, name, on_switched]() -> Task<void> {
                               auto sw = co_await runtime->Git()->SwitchBranchAsync(name);
                               if (sw.Succeeded()) {
                                 co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
                                 runtime->Workbench()->SetStatusMessage(
                                     StringVariant::Format(s::msg_git_checked_out_fmt, name), false);
                                 if (on_switched) {
                                   on_switched(name);
                                 }
                               } else {
                                 runtime->Workbench()->SetStatusMessage(sw.Error().message, true);
                               }
                             });
                           }),
        .actions = std::move(actions),
    });
  }

  if (!remote_branches.empty()) {
    items.push_back(PickerItem{
        .key = "branch-section-remote",
        .label = lbl_remote,
        .is_section_header = true,
    });
    for (const auto& b : remote_branches) {
      const std::string name = b.name;
      items.push_back(PickerItem{
          .key = "branch-remote-" + name,
          .label = name,
          .icon_id = "globe",
          .selected = false,
          .enabled = true,
          .on_select = [runtime, tasks, name, on_switched] {
            tasks.Launch([runtime, name, on_switched]() -> Task<void> {
              auto res = co_await runtime->Git()->CheckoutRemoteBranchAsync(name);
              if (res.Succeeded()) {
                co_await detail::RuntimeInternal::ReloadCleanOpenDocumentsAsync(*runtime);
                runtime->Workbench()->SetStatusMessage(
                    StringVariant::Format(s::msg_git_checked_out_fmt, res->branch_name), false);
                if (on_switched) {
                  on_switched(res->branch_name);
                }
              } else {
                runtime->Workbench()->SetStatusMessage(res.Error().message, true);
              }
            });
          },
      });
    }
  }

  View footer_view;
  if (!footer_action.label.empty()) {
    footer_view = Column {
      Divider(),
      PickerFooterActionRow(std::move(footer_action), ctx, "git-branch-footer-action"),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }

  return IdePickerCard(
      std::move(items),
      ctx,
      compact ? 270.0F : 304.0F,
      compact ? 210.0F : 320.0F,
      UseIdeString(s::picker_filter_branches, "Filter branches..."),
      UseIdeString(s::picker_no_branches, "No Git branches available."),
      "git-branch-popover",
      0,
      true,
      {},
      View{},
      std::move(footer_view)
  );
}

} // namespace

void ShowRunConfigPickerPopup(const PopupHandle& popup, const ViewHandle& anchor, std::shared_ptr<IdeRuntime> runtime,
    AnchorPlacement placement) {
  (void)popup.Show(
      anchor,
      [runtime = std::move(runtime)](PopupContext ctx) -> View {
        return RunConfigurationPopoverView(runtime, std::move(ctx));
      },
      PopupOptions{
          .placement = placement,
          .gap = 6.0F,
          .viewport_margin = 10.0F,
          .dismiss_on_outside_press = true,
          .dismiss_on_cancel = true,
      }
  );
}

void ShowGitBranchPickerPopup(const PopupHandle& popup, const ViewHandle& anchor, std::shared_ptr<IdeRuntime> runtime,
    std::vector<GitBranchInfo> branches, AnchorPlacement placement, PickerFooterAction footer_action,
    std::function<void(const std::string&)> on_switched) {
  (void)popup.Show(
      anchor,
      [runtime = std::move(runtime),
       branches = std::move(branches),
       footer_action = std::move(footer_action),
       on_switched = std::move(on_switched)](PopupContext ctx) -> View {
        return GitBranchPopoverView(runtime, branches, footer_action, on_switched, std::move(ctx));
      },
      PopupOptions{
          .placement = placement,
          .gap = 6.0F,
          .viewport_margin = 10.0F,
          .dismiss_on_outside_press = true,
          .dismiss_on_cancel = true,
      }
  );
}

} // namespace huxerui::ide::ui
