#include "core/runtime_internal.h"
#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <cctype>
#include <cmath>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::ide::ui {
namespace {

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
View SettingsToolbarButton(std::string label, bool active, std::string tooltip, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  const Color bg = active
                       ? (is_m3 ? theme.colors.secondary_container
                                : WithAlpha(theme.colors.primary, dark ? 0.20F : 0.11F))
                       : (static_cast<bool>(hovered) ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg));
  const Color border_c = active
                             ? (is_m3 ? Color::Transparent() : WithAlpha(theme.colors.primary, dark ? 0.45F : 0.35F))
                             : pal.strong_border;
  const Color fg = active
                       ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                       : theme.colors.on_surface;

  View btn = Row {
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(is_m3 ? 12.0F : 10.0F, 0.0F)),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border_c, (is_m3 && active) ? 0.0F : 1.0F),
      CornerRadius(radius),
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
View SettingsToolbarIconButton(VectorAsset icon, std::string tooltip, std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const Color fg = static_cast<bool>(hovered) ? theme.colors.on_surface : theme.colors.on_surface_variant;
  const Color bg = static_cast<bool>(hovered) ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg);

  return Row {
    Image(std::move(icon)).Tint(fg).With(Frame{.width = 13.5F, .height = 13.5F}),
  }.With(
      Frame{.width = 28.0F, .height = 28.0F},
      MainAlign(MainAxisAlignment::Center),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F)),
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

struct SettingsNavNode final {
  std::string key;
  std::string label;
  std::string category;
  std::optional<StringVariant> subcategory;
  std::string icon_id;
  std::size_t count = 0;
  std::size_t modified_count = 0;
  bool is_subcategory = false;
  std::vector<std::shared_ptr<SettingsNavNode>> children;
};

[[huxerui::composable]]
View SettingsNavRow(const std::shared_ptr<SettingsNavNode>& node, bool selected) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const auto icon = !node->icon_id.empty() ? ResolveIdeIcon(node->icon_id, 13.5F) : std::nullopt;

  const Color icon_fg = selected
                            ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.primary)
                            : theme.colors.on_surface_variant;
  const Color text_fg = selected
                            ? (is_m3 ? theme.colors.on_secondary_container : theme.colors.on_surface)
                            : theme.colors.on_surface_variant;

  return Row {
    icon ? View(Image(*icon).Tint(icon_fg).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
    Text(node->label)
        .Style(TextStyle{.font = Font::System(node->is_subcategory ? 11.5F : 12.0F)
                                     .WithWeight(selected ? FontWeight::SemiBold : FontWeight::Regular),
                         .foreground = text_fg})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    node->modified_count > 0
        ? View(Column {}.With(Frame{.width = 6.0F, .height = 6.0F},
                              Background{theme.colors.primary},
                              CornerRadius(3.0F)))
        : View{},
    node->count > 0
        ? View(Text(std::to_string(node->count))
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .LineLimit(1))
        : View{},
  }.With(
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center)
  );
}

[[huxerui::composable]]
View SettingRowCardImpl(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc, bool show_plugin_badge) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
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
          Border(is_m3 ? pal.strong_border : pal.hairline, 1.0F),
          CornerRadius(is_m3 ? 13.0F : (is_flat ? 4.0F : 6.0F))
      );
      break;
    }
    case SettingKind::Enum: {
      const std::string cur_val = std::holds_alternative<std::string>(current) ? std::get<std::string>(current) : std::string{};
      struct ResolvedEnumOption {
        std::string value;
        std::string label;
      };
      std::vector<ResolvedEnumOption> localized_opts;
      localized_opts.reserve(desc.enum_options.size());
      for (const auto& opt : desc.enum_options) {
        localized_opts.push_back(ResolvedEnumOption{
            .value = opt.value,
            .label = UseIdeText(opt.label, opt.value),
        });
      }
      if (localized_opts.size() <= 3 && !localized_opts.empty()) {
        std::vector<View> opts;
        for (const auto& opt : localized_opts) {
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
        for (const auto& opt : localized_opts) {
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
            Frame{.width = 204.0F, .height = 26.0F},
            Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
            Spacing(8.0F),
            MainAlign(MainAxisAlignment::SpaceBetween),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.input_bg},
            Border(pal.strong_border, 1.0F),
            CornerRadius(is_m3 ? 13.0F : (is_flat ? 4.0F : 5.0F)),
            PointerCursor(PointerCursorKind::Hand)
        ).OnClick([registry, id, options = std::move(localized_opts), cur_val, menu, enum_anchor] {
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
  const std::string reset_tip = UseIdeString(::huxerui_ide::strings::settings_reset_to_default, "Reset to Default");
  const std::string loc_title = UseIdeText(desc.title, desc.id);
  const std::string loc_desc = UseIdeText(desc.description);
  View reset_btn;
  if (modified && reset_icon) {
    reset_btn = IconButton(*reset_icon, reset_tip)
                    .With(Tooltip(reset_tip))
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
        Text(loc_title)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1),
        show_plugin_badge && !desc.plugin_id.empty()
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
      !loc_desc.empty()
          ? View(Text(loc_desc)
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
View SettingDescriptorRowView(std::shared_ptr<SettingsRegistry> registry, SettingDescriptor desc,
    bool show_plugin_badge) {
  return SettingRowCardImpl(std::move(registry), std::move(desc), show_plugin_badge);
}

[[huxerui::composable]]
View SettingsDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  (void)uri;
  const auto registry = runtime->Settings();
  const std::uint64_t rev = registry->ObservableRevision();
  (void)rev;

  const ThemeSpec& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const auto dialog = UseDialog();
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  const auto cat_req = static_cast<detail::SettingsCategoryRequest>(
      detail::RuntimeInternal::ObservableSettingsCategoryRequest(*runtime));

  auto query = UseState(TextEditingValue{});
  auto modified_only = UseState(false);
  auto selected_cat = UseState<std::string>(std::string(cat_req.category)); // empty = All Settings
  auto selected_sub = UseState<std::optional<StringVariant>>(std::nullopt);
  auto expanded_cats = UseState<std::set<std::string, std::less<>>>([&] {
    std::set<std::string, std::less<>> init;
    if (!cat_req.category.empty()) {
      init.insert(cat_req.category);
    }
    return init;
  }());
  auto applied_cat_seq = UseState<std::uint64_t>(std::uint64_t{cat_req.seq});

  Lifecycle(
      [cat_req, applied_cat_seq, selected_cat, selected_sub, expanded_cats, query] {
        if (cat_req.seq != static_cast<std::uint64_t>(applied_cat_seq)) {
          applied_cat_seq = cat_req.seq;
          if (!cat_req.category.empty()) {
            selected_cat = cat_req.category;
            selected_sub = std::nullopt;
            auto next_exp = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
            next_exp.insert(cat_req.category);
            expanded_cats = std::move(next_exp);
            query = TextEditingValue{};
          }
        }
      },
      cat_req.seq
  );

  namespace s = ::huxerui_ide::strings;
  const auto categories = registry->Categories();
  std::map<std::string, StringVariant, std::less<>> cat_title_by_id;
  for (const auto& cat : categories) {
    cat_title_by_id[cat.id] = cat.title;
  }
  auto resolve_cat_label = [&](const std::string& cat_id) -> std::string {
    if (const auto it = cat_title_by_id.find(cat_id); it != cat_title_by_id.end()) {
      return UseIdeText(it->second, cat_id);
    }
    return cat_id;
  };
  auto resolve_cat_default = [&](const std::string& cat_id) -> std::string {
    if (const auto it = cat_title_by_id.find(cat_id); it != cat_title_by_id.end()) {
      return GetIdeDefaultText(it->second);
    }
    return {};
  };
  auto resolve_sub_label = [&](const StringVariant& sub) -> std::string {
    if (sub == StringVariant{}) {
      return UseIdeString(s::setting_sub_general, "General");
    }
    return UseIdeText(sub);
  };
  auto resolve_sub_default = [&](const StringVariant& sub) -> std::string {
    if (sub == StringVariant{}) {
      return "General";
    }
    return GetIdeDefaultText(sub);
  };

  const std::size_t total_modified = registry->ModifiedCount();
  const std::string q_text = query->text;
  const bool mod_filter = modified_only;
  const std::string cur_cat = selected_cat;
  const std::optional<StringVariant> cur_sub = selected_sub;

  // Compute filtered settings list (matches both canonical English and localized display text).
  auto matched = registry->Search("", mod_filter);
  std::vector<SettingDescriptor> visible;
  visible.reserve(matched.size());
  std::string q_lower;
  q_lower.reserve(q_text.size());
  for (unsigned char ch : q_text) {
    q_lower.push_back(static_cast<char>(std::tolower(ch)));
  }
  auto contains_ci = [&](std::string_view hay) -> bool {
    if (q_lower.empty()) return true;
    std::string h;
    h.reserve(hay.size());
    for (unsigned char ch : hay) h.push_back(static_cast<char>(std::tolower(ch)));
    return h.find(q_lower) != std::string::npos;
  };
  for (auto& d : matched) {
    if (cur_cat == "Keymap" && d.category != "Keymap") {
      continue;
    }
    if (q_text.empty()) {
      if (!cur_cat.empty()) {
        if (d.category != cur_cat) continue;
        if (cur_sub.has_value() && d.subcategory != *cur_sub) continue;
      }
    } else {
      bool hit = contains_ci(d.id) ||
                 contains_ci(UseIdeText(d.title, d.id)) ||
                 contains_ci(GetIdeDefaultText(d.title)) ||
                 contains_ci(UseIdeText(d.description)) ||
                 contains_ci(GetIdeDefaultText(d.description)) ||
                 contains_ci(d.category) || contains_ci(d.plugin_id) ||
                 contains_ci(resolve_cat_label(d.category)) ||
                 contains_ci(resolve_cat_default(d.category)) ||
                 contains_ci(resolve_sub_label(d.subcategory)) ||
                 contains_ci(resolve_sub_default(d.subcategory));
      if (!hit) {
        for (const auto& kw : d.keywords) {
          if (contains_ci(kw)) {
            hit = true;
            break;
          }
        }
      }
      if (!hit) continue;
    }
    visible.push_back(std::move(d));
  }

  // Group visible settings by (category, subcategory).
  std::vector<View> setting_sections;
  bool has_last_section = false;
  std::string last_cat;
  StringVariant last_sub;
  std::size_t section_idx = 0;
  for (const auto& desc : visible) {
    if (!has_last_section || desc.category != last_cat || desc.subcategory != last_sub) {
      has_last_section = true;
      last_cat = desc.category;
      last_sub = desc.subcategory;
      const std::string sub_key = resolve_sub_default(desc.subcategory);
      setting_sections.push_back(
          Row {
            Text(resolve_cat_label(desc.category) + "  ›  " + resolve_sub_label(desc.subcategory))
                .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = pal.muted_text})
                .With(Grow()),
          }.With(
              Padding(EdgeInsets{.top = setting_sections.empty() ? 4.0F : 16.0F,
                                 .right = 10.0F,
                                 .bottom = 4.0F,
                                 .left = 10.0F})
          ).Key("sec-" + desc.category + "-" + (sub_key.empty() ? std::to_string(section_idx) : sub_key))
      );
      ++section_idx;
      setting_sections.push_back(Divider());
    }
    setting_sections.push_back(SettingDescriptorRowView(registry, desc, true).Key("set-" + desc.id));
  }

  if (cur_cat == "Keymap") {
    setting_sections.push_back(KeymapSettingsSectionView(runtime, q_text, mod_filter));
  }

  if (setting_sections.empty()) {
    setting_sections.push_back(
        Column {
          Text(mod_filter
                   ? UseIdeString(s::settings_empty_modified, "No modified settings match your filter.")
                   : UseIdeString(s::settings_empty_search, "No settings match your search."))
              .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant}),
        }.With(Padding(EdgeInsets::Symmetric(16.0F, 28.0F)), CrossAlign(CrossAxisAlignment::Center))
    );
  }

  // Build hierarchical category tree for left sidebar using SDK TreeView.
  const auto expanded_set = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
  std::vector<std::shared_ptr<SettingsNavNode>> nav_roots;
  {
    auto all_node = std::make_shared<SettingsNavNode>();
    all_node->key = "cat-all";
    all_node->label = UseIdeString(s::settings_all, "All Settings");
    all_node->icon_id = "settings";
    all_node->count = registry->AllDescriptors().size();
    all_node->modified_count = total_modified;
    nav_roots.push_back(std::move(all_node));
  }
  for (const auto& cat : categories) {
    auto cat_node = std::make_shared<SettingsNavNode>();
    cat_node->key = "cat-" + cat.id;
    cat_node->label = UseIdeText(cat.title, cat.id);
    cat_node->category = cat.id;
    cat_node->icon_id = cat.icon_id.empty() ? std::string("sliders") : cat.icon_id;
    cat_node->count = cat.total_count;
    cat_node->modified_count = cat.modified_count;

    const bool has_subs = cat.subcategories.size() > 1 ||
                          (cat.subcategories.size() == 1 && cat.subcategories.front() != StringVariant{});
    if (has_subs) {
      for (std::size_t sub_idx = 0; sub_idx < cat.subcategories.size(); ++sub_idx) {
        const auto& sub = cat.subcategories[sub_idx];
        auto sub_node = std::make_shared<SettingsNavNode>();
        sub_node->key = "sub-" + cat.id + "-" + std::to_string(sub_idx);
        sub_node->label = resolve_sub_label(sub);
        sub_node->category = cat.id;
        sub_node->subcategory = sub;
        sub_node->is_subcategory = true;
        cat_node->children.push_back(std::move(sub_node));
      }
    }
    nav_roots.push_back(std::move(cat_node));
  }

  const auto search_icon = ResolveIdeIcon("search", 14.0F);
  const auto reset_icon = ResolveIdeIcon("rotate_ccw", 13.5F);
  std::size_t current_cat_modified = 0;
  if (!cur_cat.empty()) {
    for (const auto& cat : categories) {
      if (cat.id == cur_cat) {
        current_cat_modified = cat.modified_count;
        break;
      }
    }
  }

  const auto wb_style = UseIdeWorkbenchStyle();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float search_radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);

  TextField search_field =
      TextField(query)
          .Placeholder(UseIdeString(s::settings_search_placeholder,
                                    "Search settings by name, key, category, or plugin..."))
          .OnChanged([query](const TextEditingValue& v) { query = v; });
  if (search_icon) {
    search_field = std::move(search_field).LeadingIcon(*search_icon);
  }

  View search_bar_view = std::move(search_field)
                             .With(Frame{.height = 28.0F}, Grow(), CornerRadius(search_radius))
                             .Key("settings-search-input");

  const bool show_cat_reset = (!cur_cat.empty() && current_cat_modified > 0 && reset_icon.has_value());
  const std::string reset_all_title = UseIdeString(s::settings_reset_all_title, "Reset All Settings?");
  const std::string reset_all_body = UseIdeFormat(StringVariant::Format(s::settings_reset_all_body_fmt, total_modified),
      "Restore " + std::to_string(total_modified) + " modified setting(s) back to defaults?");
  const std::string reset_all_label = UseIdeString(s::settings_reset_all, "Reset All");
  const std::string cancel_label = UseIdeString(s::common_cancel, "Cancel");

  // Unified 28dp height & matching curvature across the entire settings toolbar row.
  View toolbar_row = Row {
    std::move(search_bar_view),
    SettingsToolbarButton(
        total_modified > 0
            ? UseIdeFormat(StringVariant::Format(s::settings_modified_count_fmt, total_modified),
                           "Modified (" + std::to_string(total_modified) + ")")
            : UseIdeString(s::settings_modified, "Modified"),
        mod_filter,
        UseIdeString(s::settings_show_modified_tooltip, "Show Only Modified Settings"),
        [modified_only, mod_filter] { modified_only = !mod_filter; }
    ).Key("settings-filter-modified"),
    total_modified > 0
        ? SettingsToolbarButton(
              reset_all_label,
              false,
              UseIdeString(s::settings_reset_all_tooltip, "Reset All Settings to Default"),
              [registry, dialog, reset_all_title, reset_all_body, reset_all_label, cancel_label] {
                dialog.Show(
                    reset_all_title,
                    reset_all_body,
                    reset_all_label,
                    cancel_label,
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
              UseIdeFormat(StringVariant::Format(s::settings_reset_category_tooltip_fmt,
                                                 resolve_cat_label(cur_cat),
                                                 current_cat_modified),
                           "Reset \"" + cur_cat + "\" (" + std::to_string(current_cat_modified) + ") to Defaults"),
              [registry, cur_cat] { (void)registry->ResetCategory(cur_cat); }
          ).Key("settings-reset-category")
        : View{},
  }.With(
      Frame{.height = 46.0F},
      Padding(EdgeInsets::Symmetric(14.0F, 0.0F)),
      Spacing(8.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.chrome_bg}
  );
  if (is_m3) {
    // Authentic Material 3 Search Bar: full pill tonal fill with zero bottom underline.
    TextFieldStyle m3_search = UseEnvironment<TextFieldStyle>();
    m3_search.variant = TextFieldVariant::Outlined;
    m3_search.outlined.background = pal.input_bg;
    m3_search.outlined.border = Color::Transparent();
    m3_search.outlined.hovered_border = WithAlpha(theme.colors.outline, 0.36F);
    m3_search.outlined.focused_border = theme.colors.primary;
    m3_search.outlined.corner_radii = CornerRadii{14.0F};
    m3_search.padding = EdgeInsets::Symmetric(12.0F, 4.0F);
    ThemeDefinition search_theme;
    search_theme.Set(std::move(m3_search));
    toolbar_row = Theme(std::move(search_theme), std::move(toolbar_row));
  }

  View header_bar = Column {
    std::move(toolbar_row),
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
    chips.push_back(Chip(UseIdeString(s::common_all, "All"), cur_cat.empty()).OnChanged([selected_cat, selected_sub](bool) {
      selected_cat = std::string{};
      selected_sub = std::nullopt;
    }));
    for (const auto& cat : categories) {
      const std::string cid = cat.id;
      chips.push_back(Chip(UseIdeText(cat.title, cid), cur_cat == cid).OnChanged([selected_cat, selected_sub, cid](bool) {
        selected_cat = cid;
        selected_sub = std::nullopt;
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
      Column {
        TreeView<std::shared_ptr<SettingsNavNode>>(
            std::move(nav_roots),
            [cur_cat, cur_sub](const std::shared_ptr<SettingsNavNode>& node) {
              const bool sel = (cur_cat == node->category && cur_sub == node->subcategory);
              return SettingsNavRow(node, sel).Key(node->key);
            },
            [expanded_set, cur_cat, cur_sub](const std::shared_ptr<SettingsNavNode>& node) {
              const bool expandable = !node->children.empty();
              return TreeItemInfo{
                  .label = node->label,
                  .expandable = expandable,
                  .expanded = expandable && expanded_set.contains(node->category),
                  .selected = (cur_cat == node->category && cur_sub == node->subcategory),
              };
            }
        )
            .Children([](const std::shared_ptr<SettingsNavNode>& node) { return node->children; })
            .OnExpandedChanged([expanded_cats, selected_cat, selected_sub](
                const std::shared_ptr<SettingsNavNode>& node, bool expanded) {
              if (!node || node->children.empty()) {
                return;
              }
              auto next = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
              if (expanded) {
                next.insert(node->category);
              } else {
                next.erase(node->category);
                if (static_cast<std::string>(selected_cat) == node->category &&
                    static_cast<std::optional<StringVariant>>(selected_sub).has_value()) {
                  selected_sub = std::nullopt;
                }
              }
              expanded_cats = std::move(next);
            })
            .OnSelectionChanged([selected_cat, selected_sub, expanded_cats](
                                    const std::shared_ptr<SettingsNavNode>& node, bool selected) {
              if (!node || !selected) {
                return;
              }
              selected_cat = node->category;
              selected_sub = node->subcategory;
              if (!node->children.empty()) {
                auto next = static_cast<std::set<std::string, std::less<>>>(expanded_cats);
                if (next.insert(node->category).second) {
                  expanded_cats = std::move(next);
                }
              }
            })
            .ShowFocusIndicator(false)
            .ShowIndentGuides(false)
            .ItemExtent(is_m3 ? 30.0F : 27.0F)
            .ItemSpacing(2.0F)
            .ItemInset(8.0F)
            .Label(UseIdeString(s::settings_categories_label, "Settings Categories"))
            .With(Grow()),
      }.With(Frame{.width = 216.0F},
             Padding(EdgeInsets::Symmetric(0.0F, 6.0F)),
             CrossAlign(CrossAxisAlignment::Stretch),
             Background{pal.sidebar_bg}),
      Divider(Axis::Vertical),
      std::move(content_scroll),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), Background{pal.editor_bg}).Key("settings-view");
}

} // namespace huxerui::ide::ui
