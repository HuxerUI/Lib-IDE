#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <cmath>
#include <iomanip>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

std::string CategoryIconId(std::string_view cat) noexcept {
  if (cat == "Appearance") return "sun";
  if (cat == "Editor") return "code";
  if (cat == "Diff Viewer") return "diff";
  if (cat == "Source Control") return "git_branch";
  if (cat == "Terminal") return "terminal";
  if (cat == "Workbench") return "panel_left";
  if (cat == "Extensions") return "sparkles";
  return "sliders";
}

std::string FormatNumericValue(const SettingDescriptor& desc, const SettingValue& val) {
  std::ostringstream oss;
  if (const auto* iv = std::get_if<std::int64_t>(&val)) {
    oss << *iv;
  } else if (const auto* dv = std::get_if<double>(&val)) {
    const double rounded = std::round(*dv);
    if (std::abs(*dv - rounded) < 1e-4) {
      oss << static_cast<std::int64_t>(rounded);
    } else {
      oss << std::fixed << std::setprecision(desc.step < 0.1 ? 2 : 1) << *dv;
    }
  }
  if (!desc.unit.empty()) {
    oss << ' ' << desc.unit;
  }
  return oss.str();
}

[[huxerui::composable]]
View SettingsToolbarButton(std::string label,
                           bool active,
                           std::string tooltip,
                           std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);

  const Color bg = active
                       ? WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F)
                       : (static_cast<bool>(hovered)
                              ? pal.hover_bg
                              : (dark ? Color::Rgb(34, 34, 42) : Color::White()));
  const Color border_c = active
                             ? WithAlpha(theme.colors.primary, dark ? 0.45F : 0.35F)
                             : pal.strong_border;
  const Color fg = active ? theme.colors.primary : theme.colors.on_surface;

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border{.color = border_c, .width = 1.0F},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand)
  );
  if (!tooltip.empty()) {
    btn = std::move(btn).With(Tooltip(std::move(tooltip)));
  }
  return std::move(btn)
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
View SettingsToolbarIconButton(VectorAsset icon,
                               std::string tooltip,
                               std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);
  const Color fg = static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  const Color bg = static_cast<bool>(hovered) ? pal.hover_bg : (dark ? Color::Rgb(34, 34, 42) : Color::White());

  return Row {
    Image(std::move(icon)).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F}),
  }.With(
      Frame{.width = 28.0F, .height = 28.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border{.color = pal.strong_border, .width = 1.0F},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand),
      Tooltip(std::move(tooltip))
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
View CategoryNavItem(std::string label,
                     std::string icon_id,
                     std::size_t count,
                     std::size_t modified_count,
                     bool selected,
                     bool expandable,
                     bool expanded,
                     int indent_level,
                     std::function<void()> on_click,
                     std::function<void()> on_toggle_expand = {}) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);
  const auto chev = expandable ? ResolveIdeIcon(expanded ? "chevron_down" : "chevron_right", 11.0F) : std::nullopt;
  const auto icon = !icon_id.empty() ? ResolveIdeIcon(icon_id, 13.5F) : std::nullopt;

  const Color bg = selected
                       ? WithAlpha(theme.colors.primary, dark ? 0.16F : 0.11F)
                       : (static_cast<bool>(hovered)
                              ? (dark ? Color::Rgb(255, 255, 255, 0.055F) : Color::Rgb(15, 23, 42, 0.045F))
                              : Color::Transparent());
  const Color fg = selected ? theme.colors.primary
                            : (static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant);

  View leading_chev;
  if (expandable && chev) {
    leading_chev = Row {
      Image(*chev).Tint(pal.muted_text).With(Frame{.width = 11.0F, .height = 11.0F}),
    }.With(
        Frame{.width = 16.0F, .height = 20.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center)
    ).OnClick(std::move(on_toggle_expand));
  } else if (indent_level == 0) {
    leading_chev = Column {}.With(Frame{.width = 16.0F, .height = 1.0F});
  }

  return Row {
    std::move(leading_chev),
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(indent_level > 0 ? 11.5F : 12.0F)
                                     .WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = selected ? theme.colors.on_surface : fg})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    modified_count > 0
        ? View(Column {}.With(Frame{.width = 6.0F, .height = 6.0F},
                              Background{theme.colors.primary},
                              CornerRadius(3.0F)))
        : View{},
    count > 0
        ? View(Text(std::to_string(count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .LineLimit(1))
        : View{},
  }.With(
      Frame{.height = indent_level > 0 ? 25.0F : 28.0F},
      Padding(EdgeInsets{.top = 0.0F, .right = 10.0F, .bottom = 0.0F,
                         .left = indent_level > 0 ? 30.0F : 6.0F}),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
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
View SettingRowCard(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc) {
  const auto hovered = UseState(false);
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);
  const auto menu = UseMenu();
  const auto enum_anchor = UseViewHandle();

  const std::optional<SettingValue> current_opt = registry->Get(desc.id);
  const SettingValue current = current_opt.value_or(desc.default_value);
  const bool modified = registry->IsModified(desc.id);
  const std::string id = desc.id;

  // Build type-appropriate native control.
  View control;
  switch (desc.kind) {
    case SettingKind::Bool: {
      const bool checked = std::holds_alternative<bool>(current) ? std::get<bool>(current) : false;
      control = Switch(checked).OnChanged([registry, id](bool next) { (void)registry->Set(id, SettingValue{next}); });
      break;
    }
    case SettingKind::Int:
    case SettingKind::Float: {
      const auto minus_icon = ResolveIdeIcon("minus", 12.5F);
      const auto plus_icon = ResolveIdeIcon("plus", 12.5F);
      const double step = desc.step > 0.0 ? desc.step : 1.0;
      const bool is_int = (desc.kind == SettingKind::Int);
      auto bump = [registry, id, current, step, is_int](double dir) {
        if (is_int) {
          const std::int64_t cur = std::holds_alternative<std::int64_t>(current) ? std::get<std::int64_t>(current) : 0;
          const std::int64_t delta = static_cast<std::int64_t>(std::llround(step * dir));
          (void)registry->Set(id, SettingValue{cur + delta});
        } else {
          const double cur = std::holds_alternative<double>(current) ? std::get<double>(current) : 0.0;
          const double next = std::round((cur + step * dir) * 100.0) / 100.0;
          (void)registry->Set(id, SettingValue{next});
        }
      };
      control = Row {
        minus_icon ? View(IconButton(*minus_icon, "Decrease").OnClick([bump] { bump(-1.0); }))
                   : View(Button("-").OnClick([bump] { bump(-1.0); })),
        Text(FormatNumericValue(desc, current))
            .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .Align(TextAlign::Center)
            .With(Frame{.min_width = 56.0F}),
        plus_icon ? View(IconButton(*plus_icon, "Increase").OnClick([bump] { bump(1.0); }))
                  : View(Button("+").OnClick([bump] { bump(1.0); })),
      }.With(
          Padding(EdgeInsets::Symmetric(3.0F, 1.0F)),
          Spacing(2.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{pal.input_bg},
          Border{.color = pal.hairline, .width = 1.0F},
          CornerRadius(6.0F)
      );
      break;
    }
    case SettingKind::Enum: {
      const std::string cur_val = std::holds_alternative<std::string>(current) ? std::get<std::string>(current) : std::string{};
      if (desc.enum_options.size() <= 3 && !desc.enum_options.empty()) {
        std::vector<View> opts;
        for (const auto& opt : desc.enum_options) {
          const bool active = (opt.value == cur_val);
          const std::string v = opt.value;
          opts.push_back(
              Chip(opt.label, active)
                  .OnChanged([registry, id, v](bool) { (void)registry->Set(id, SettingValue{v}); })
                  .Key("enum-" + id + "-" + opt.value)
          );
        }
        control = Row(std::move(opts)).With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
      } else {
        std::string cur_label = cur_val;
        for (const auto& opt : desc.enum_options) {
          if (opt.value == cur_val) {
            cur_label = opt.label;
            break;
          }
        }
        const auto chev = ResolveIdeIcon("chevron_down", 12.0F);
        control = Row {
          Text(cur_label)
              .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface})
              .LineLimit(1),
          chev ? View(Image(*chev).Tint(pal.muted_text).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
        }.With(
            enum_anchor,
            Frame{.width = 180.0F, .height = 26.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
            Spacing(8.0F),
            MainAlign(MainAxisAlignment::SpaceBetween),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.input_bg},
            Border{.color = pal.strong_border, .width = 1.0F},
            CornerRadius(5.0F),
            PointerCursor(PointerCursorKind::Hand)
        ).OnClick([registry, id, options = desc.enum_options, cur_val, menu, enum_anchor] {
          std::vector<MenuEntry> entries;
          for (const auto& opt : options) {
            const std::string v = opt.value;
            entries.push_back(MenuItem(opt.label, [registry, id, v] { (void)registry->Set(id, SettingValue{v}); })
                                  .Checked(opt.value == cur_val));
          }
          menu.Show(enum_anchor, std::move(entries),
                    MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}});
        });
      }
      break;
    }
    case SettingKind::String: {
      const std::string cur_str = std::holds_alternative<std::string>(current) ? std::get<std::string>(current) : std::string{};
      auto val_state = UseState(TextEditingValue{.text = cur_str});
      if (val_state->text != cur_str) {
        val_state = TextEditingValue{.text = cur_str};
      }
      control = TextField(val_state)
                    .OnChanged([val_state, registry, id](const TextEditingValue& next) {
                      val_state = next;
                      (void)registry->Set(id, SettingValue{next.text});
                    })
                    .With(Frame{.width = 210.0F});
      break;
    }
  }

  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 12.5F);
  View reset_btn;
  if (modified && reset_icon) {
    reset_btn = IconButton(*reset_icon, "Reset Setting")
                    .With(Tooltip("Reset to Default"))
                    .OnClick([registry, id] { (void)registry->Reset(id); });
  } else {
    reset_btn = Column {}.With(Frame{.width = 24.0F, .height = 1.0F});
  }

  return Row {
    // Subtle 2dp vertical modified indicator along left edge (VS Code / JetBrains convention).
    Column {}.With(
        Frame{.width = 2.0F, .height = 34.0F},
        Background{modified ? theme.colors.primary : Color::Transparent()},
        CornerRadius(1.0F)
    ),
    Column {
      Row {
        Text(desc.title)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1),
        !desc.plugin_id.empty()
            ? View(Text("Plugin · " + desc.plugin_id)
                       .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::Medium),
                                        .foreground = theme.colors.primary})
                       .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                             Background{WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F)},
                             CornerRadius(4.0F)))
            : View{},
        Text(desc.id)
            .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
            .LineLimit(1),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
      !desc.description.empty()
          ? View(Text(desc.description)
                     .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
                     .LineLimit(2))
          : View{},
    }.With(Spacing(3.0F), Grow()),
    std::move(control),
    std::move(reset_btn),
  }.With(
      Padding(EdgeInsets{.top = 10.0F, .right = 12.0F, .bottom = 10.0F, .left = 8.0F}),
      Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(hovered)
                     ? (dark ? Color::Rgb(255, 255, 255, 0.035F) : Color::Rgb(15, 23, 42, 0.028F))
                     : Color::Transparent()},
      CornerRadius(7.0F)
  ).On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
    if (ev.type == HoverEventType::Enter) {
      hovered = true;
    } else if (ev.type == HoverEventType::Leave) {
      hovered = false;
    }
  });
}

} // namespace

[[huxerui::composable]]
View SettingsDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  (void)uri;
  const auto registry = runtime->Settings();
  const std::uint64_t rev = registry->ObservableRevision();
  (void)rev;

  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = GetIdePalette(dark);
  const auto dialog = UseDialog();
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  auto query = UseState(TextEditingValue{});
  auto modified_only = UseState(false);
  auto selected_cat = UseState<std::string>(std::string{}); // empty = All Settings
  auto selected_sub = UseState<std::string>(std::string{});
  auto collapsed_cats = UseState<std::set<std::string, std::less<>>>({});

  const auto categories = registry->Categories();
  const std::size_t total_modified = registry->ModifiedCount();
  const std::string q_text = query->text;
  const bool mod_filter = modified_only;
  const std::string cur_cat = selected_cat;
  const std::string cur_sub = selected_sub;

  // Compute filtered settings list.
  auto matched = registry->Search(q_text, mod_filter);
  std::vector<SettingDescriptor> visible;
  visible.reserve(matched.size());
  for (auto& d : matched) {
    if (q_text.empty() && !cur_cat.empty()) {
      if (d.category != cur_cat) continue;
      if (!cur_sub.empty() && d.subcategory != cur_sub) continue;
    }
    visible.push_back(std::move(d));
  }

  // Group visible settings by (category, subcategory).
  std::vector<View> setting_sections;
  std::string last_cat;
  std::string last_sub;
  for (const auto& desc : visible) {
    if (desc.category != last_cat || desc.subcategory != last_sub) {
      last_cat = desc.category;
      last_sub = desc.subcategory;
      setting_sections.push_back(
          Row {
            Text(desc.category + "  ›  " + desc.subcategory)
                .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = pal.muted_text})
                .With(Grow()),
          }.With(
              Padding(EdgeInsets{.top = setting_sections.empty() ? 4.0F : 16.0F,
                                 .right = 10.0F,
                                 .bottom = 4.0F,
                                 .left = 10.0F})
          ).Key("sec-" + desc.category + "-" + desc.subcategory)
      );
      setting_sections.push_back(Divider());
    }
    setting_sections.push_back(SettingRowCard(registry, desc).Key("set-" + desc.id));
  }

  if (setting_sections.empty()) {
    setting_sections.push_back(
        Column {
          Text(mod_filter ? "No modified settings match your filter." : "No settings match your search.")
              .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant}),
        }.With(Padding(EdgeInsets::Symmetric(16.0F, 28.0F)), CrossAlign(CrossAxisAlignment::Center))
    );
  }

  // Build hierarchical category tree for left sidebar.
  const auto collapsed_set = static_cast<std::set<std::string, std::less<>>>(collapsed_cats);
  std::vector<View> nav_items;
  nav_items.push_back(
      CategoryNavItem(
          "All Settings",
          "settings",
          registry->AllDescriptors().size(),
          total_modified,
          cur_cat.empty(),
          false,
          false,
          0,
          [selected_cat, selected_sub] {
            selected_cat = std::string{};
            selected_sub = std::string{};
          }
      ).Key("cat-all")
  );
  for (const auto& cat : categories) {
    const std::string cname = cat.name;
    const bool has_subs = cat.subcategories.size() > 1 ||
                          (cat.subcategories.size() == 1 && cat.subcategories.front() != "General");
    const bool is_exp = !collapsed_set.contains(cname);
    nav_items.push_back(
        CategoryNavItem(
            cname,
            CategoryIconId(cname),
            cat.total_count,
            cat.modified_count,
            cur_cat == cname && cur_sub.empty(),
            has_subs,
            is_exp,
            0,
            [selected_cat, selected_sub, cname] {
              selected_cat = cname;
              selected_sub = std::string{};
            },
            [collapsed_cats, cname] {
              auto next = static_cast<std::set<std::string, std::less<>>>(collapsed_cats);
              if (next.contains(cname)) {
                next.erase(cname);
              } else {
                next.insert(cname);
              }
              collapsed_cats = std::move(next);
            }
        ).Key("cat-" + cname)
    );
    if (has_subs && is_exp) {
      for (const auto& sub : cat.subcategories) {
        const std::string sname = sub;
        nav_items.push_back(
            CategoryNavItem(
                sname,
                {},
                0,
                0,
                cur_cat == cname && cur_sub == sname,
                false,
                false,
                1,
                [selected_cat, selected_sub, cname, sname] {
                  selected_cat = cname;
                  selected_sub = sname;
                }
            ).Key("sub-" + cname + "-" + sname)
        );
      }
    }
  }

  const auto search_icon = ResolveIdeIcon("search", 14.0F);
  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 13.5F);
  std::size_t current_cat_modified = 0;
  if (!cur_cat.empty()) {
    for (const auto& cat : categories) {
      if (cat.name == cur_cat) {
        current_cat_modified = cat.modified_count;
        break;
      }
    }
  }

  TextField search_field = TextField(query)
                               .Placeholder("Search settings by name, key, category, or plugin...")
                               .OnChanged([query](const TextEditingValue& v) { query = v; });
  if (search_icon) {
    search_field = std::move(search_field).LeadingIcon(*search_icon);
  }

  const bool show_cat_reset = (!cur_cat.empty() && current_cat_modified > 0 && reset_icon.has_value());

  // Unified 28dp height & 6dp corner radius across the entire settings toolbar row.
  View header_bar = Column {
    Row {
      std::move(search_field)
          .With(Frame{.height = 28.0F}, Grow(), CornerRadius(6.0F))
          .Key("settings-search-input"),
      SettingsToolbarButton(
          total_modified > 0 ? ("Modified (" + std::to_string(total_modified) + ")") : "Modified",
          mod_filter,
          "Show Only Modified Settings",
          [modified_only, mod_filter] { modified_only = !mod_filter; }
      ).Key("settings-filter-modified"),
      total_modified > 0
          ? SettingsToolbarButton(
                "Reset All",
                false,
                "Reset All Settings to Default",
                [registry, dialog, total_modified] {
                  dialog.Show(
                      "Reset All Settings?",
                      "Restore " + std::to_string(total_modified) + " modified setting(s) back to defaults?",
                      "Reset All",
                      "Cancel",
                      [registry] { (void)registry->ResetAll(); },
                      [] {}
                  );
                }
            ).Key("settings-reset-all")
          : View{},
      show_cat_reset ? View(Divider(Axis::Vertical).With(Frame{.height = 16.0F})) : View{},
      show_cat_reset
          ? SettingsToolbarIconButton(
                *reset_icon,
                "Reset \"" + cur_cat + "\" (" + std::to_string(current_cat_modified) + ") to Defaults",
                [registry, cur_cat] { (void)registry->ResetCategory(cur_cat); }
            ).Key("settings-reset-category")
          : View{},
    }.With(
        Frame{.height = 46.0F},
        Padding(EdgeInsets::Symmetric(14.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{pal.chrome_bg}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch));

  View content_scroll = ScrollView(
                            Column {
                              Column(std::move(setting_sections))
                                  .With(Frame{.max_width = 820.0F},
                                        Padding(EdgeInsets::Symmetric(20.0F, 12.0F)),
                                        Spacing(2.0F),
                                        CrossAlign(CrossAxisAlignment::Stretch)),
                            }.With(CrossAlign(CrossAxisAlignment::Start))
                        ).With(Grow(), ScrollBar(), Background{pal.editor_bg});

  if (compact) {
    std::vector<View> chips;
    chips.push_back(Chip("All", cur_cat.empty()).OnChanged([selected_cat, selected_sub](bool) {
      selected_cat = std::string{};
      selected_sub = std::string{};
    }));
    for (const auto& cat : categories) {
      const std::string cname = cat.name;
      chips.push_back(Chip(cname, cur_cat == cname).OnChanged([selected_cat, selected_sub, cname](bool) {
        selected_cat = cname;
        selected_sub = std::string{};
      }));
    }
    return Column {
      std::move(header_bar),
      ScrollView(Row(std::move(chips)).With(Padding(EdgeInsets::Symmetric(10.0F, 6.0F)), Spacing(6.0F)))
          .ScrollAxis(Axis::Horizontal)
          .With(Background{pal.sidebar_bg}),
      Divider(),
      std::move(content_scroll),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("settings-view");
  }

  return Column {
    std::move(header_bar),
    Row {
      ScrollView(Column(std::move(nav_items))
                     .With(Padding(EdgeInsets::All(8.0F)),
                           Spacing(2.0F),
                           CrossAlign(CrossAxisAlignment::Stretch)))
          .With(Frame{.width = 216.0F}, ScrollBar(), Background{pal.sidebar_bg}),
      Divider(Axis::Vertical),
      std::move(content_scroll),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("settings-view");
}

} // namespace huxerui::ide::ui
