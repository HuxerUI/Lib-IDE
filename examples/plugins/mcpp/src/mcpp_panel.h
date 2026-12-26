#pragma once

#include <huxerui/huxerui.h>
#include <huxerui/ide/ui_contracts.bindings.h>
#include <huxerui/ide/uri.h>
#include <huxerui/pluginkit/plugin.h>
#include <huxerui/process.h>
#include <nib_mcpp_res_resources.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nib_mcpp {

struct ProjectDepEntry final {
  std::string name;
  std::string spec;
  bool is_dev = false;
  bool is_build = false;

  bool operator==(const ProjectDepEntry&) const = default;
};

struct ActiveProjectContext final {
  std::string root_dir;
  std::string project_name;
  std::vector<ProjectDepEntry> dependencies;

  bool operator==(const ActiveProjectContext&) const = default;
};

std::optional<ActiveProjectContext> LoadActiveProjectContext(const std::string& root_dir);

/// In-plugin shared state connecting `McppProjectSystem` and `McppToolPanelProvider`.
class McppSharedState final {
public:
  static McppSharedState& Instance() {
    static McppSharedState state;
    return state;
  }

  void SetActiveProject(ActiveProjectContext ctx) {
    std::lock_guard lock(mutex_);
    active_project_ = std::move(ctx);
  }

  std::optional<ActiveProjectContext> GetActiveProject() const {
    std::lock_guard lock(mutex_);
    return active_project_;
  }

private:
  mutable std::mutex mutex_;
  std::optional<ActiveProjectContext> active_project_;
};

namespace panel_detail {

namespace pk = huxerui::pluginkit;
namespace sdk = huxerui::ide::sdk;
namespace res = ::nib_mcpp_res::strings;
namespace imgs = ::nib_mcpp_res::images;

using huxerui::Align;
using huxerui::Background;
using huxerui::Border;
using huxerui::Color;
using huxerui::Column;
using huxerui::CornerRadius;
using huxerui::CrossAlign;
using huxerui::CrossAxisAlignment;
using huxerui::EdgeInsets;
using huxerui::Font;
using huxerui::FontWeight;
using huxerui::Frame;
using huxerui::Grow;
using huxerui::HorizontalAlignment;
using huxerui::Image;
using huxerui::ImageResource;
using huxerui::Lifecycle;
using huxerui::Locale;
using huxerui::MainAlign;
using huxerui::MainAxisAlignment;
using huxerui::Padding;
using huxerui::PointerCursor;
using huxerui::PointerCursorKind;
using huxerui::ProgressCircle;
using huxerui::ResourceConfiguration;
using huxerui::Resources;
using huxerui::Row;
using huxerui::Scope;
using huxerui::ScrollBar;
using huxerui::ScrollView;
using huxerui::Spacer;
using huxerui::Spacing;
using huxerui::Stack;
using huxerui::State;
using huxerui::StringResource;
using huxerui::Switch;
using huxerui::Task;
using huxerui::TaskScope;
using huxerui::Text;
using huxerui::TextAlign;
using huxerui::TextEditingValue;
using huxerui::TextField;
using huxerui::TextFieldLineLimits;
using huxerui::TextOverflow;
using huxerui::TextStyle;
using huxerui::ThemeBrightness;
using huxerui::ThemeSpec;
using huxerui::Tooltip;
using huxerui::UseEnvironment;
using huxerui::UseService;
using huxerui::UseState;
using huxerui::UseTaskScope;
using huxerui::UseTheme;
using huxerui::VectorAsset;
using huxerui::VerticalAlignment;
using huxerui::View;

inline Color AlphaColor(Color c, float alpha) noexcept {
  return Color{c.red, c.green, c.blue, alpha};
}

/// Flat sidebar palette matched directly to Nib's native Studio chrome.
struct PanelPalette final {
  bool dark = false;
  Color hover_bg;
  Color subtle_bg;
  Color hairline;
  Color border;
  Color muted_text;
  Color danger;
};

inline PanelPalette ResolvePalette(const ThemeSpec& theme) noexcept {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  if (dark) {
    return PanelPalette{
        .dark = true,
        .hover_bg = Color::Rgb(255, 255, 255, 0.065F),
        .subtle_bg = Color::Rgb(255, 255, 255, 0.045F),
        .hairline = Color::Rgb(255, 255, 255, 0.075F),
        .border = Color::Rgb(255, 255, 255, 0.135F),
        .muted_text = Color::Rgb(124, 130, 145),
        .danger = Color::Rgb(247, 95, 143),
    };
  }
  return PanelPalette{
      .dark = false,
      .hover_bg = Color::Rgb(15, 23, 42, 0.055F),
      .subtle_bg = Color::Rgb(15, 23, 42, 0.038F),
      .hairline = Color::Rgb(15, 23, 42, 0.075F),
      .border = Color::Rgb(15, 23, 42, 0.130F),
      .muted_text = Color::Rgb(126, 135, 150),
      .danger = Color::Rgb(214, 31, 105),
  };
}

inline std::optional<VectorAsset> LoadPluginIcon(const std::optional<Resources>& plugin_res, ImageResource key) {
  if (!plugin_res) return std::nullopt;
  try {
    return plugin_res->GetVectorImage(key);
  } catch (...) {
    return std::nullopt;
  }
}

inline std::string FormatBytes(std::uint64_t bytes) {
  std::ostringstream oss;
  oss << std::fixed << std::setprecision(1);
  if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
    oss << (static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0)) << " GB";
  } else if (bytes >= 1024ULL * 1024ULL) {
    oss << (static_cast<double>(bytes) / (1024.0 * 1024.0)) << " MB";
  } else if (bytes >= 1024ULL) {
    oss << (static_cast<double>(bytes) / 1024.0) << " KB";
  } else {
    oss << bytes << " B";
  }
  return oss.str();
}

inline std::string TrimView(std::string_view sv) {
  std::size_t a = 0;
  while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a])) != 0) ++a;
  std::size_t b = sv.size();
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1])) != 0) --b;
  return std::string(sv.substr(a, b - a));
}

inline std::vector<std::string> SplitArgs(std::string_view input) {
  std::vector<std::string> out;
  std::string cur;
  for (const char ch : input) {
    if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
      if (!cur.empty()) {
        out.push_back(std::move(cur));
        cur.clear();
      }
    } else {
      cur.push_back(ch);
    }
  }
  if (!cur.empty()) out.push_back(std::move(cur));
  return out;
}

inline std::string ExtractLastJsonObject(std::string_view text) {
  const std::size_t start = text.find('{');
  const std::size_t end = text.rfind('}');
  if (start == std::string_view::npos || end == std::string_view::npos || end < start) {
    return {};
  }
  return std::string(text.substr(start, end - start + 1));
}

struct ToolchainItem final {
  std::string family;
  std::string version;
  std::string display_version;
  std::string source;
  bool is_default = false;

  bool operator==(const ToolchainItem&) const = default;

  std::string Spec() const {
    if (source == "system" || version == "system" || version.empty()) {
      return family;
    }
    return family + "@" + version;
  }
};

struct CacheKindSummary final {
  std::string kind;
  std::size_t count = 0;
  std::uint64_t bytes = 0;

  bool operator==(const CacheKindSummary&) const = default;
};

struct SearchPackageItem final {
  std::string identity;
  std::string name;
  std::string latest_version;
  std::string kind;
  std::string index_name;
  std::string description;

  bool operator==(const SearchPackageItem&) const = default;
};

struct McppPanelSnapshot final {
  bool loaded = false;
  bool mcpp_available = true;
  std::string mcpp_version;
  std::string mcpp_home;
  std::string config_path;
  std::string configured_toolchain;
  std::string default_toolchain;
  std::string mirror = "GLOBAL";
  bool update_notice = true;
  int keep_days = 3;
  int cache_unused_days = 30;
  std::vector<std::string> registries;
  std::vector<ToolchainItem> toolchains;
  std::string cache_root;
  std::size_t cache_entry_count = 0;
  std::uint64_t cache_total_bytes = 0;
  std::vector<CacheKindSummary> cache_by_kind;
  std::optional<ActiveProjectContext> active_project;
  std::string error_text;

  bool operator==(const McppPanelSnapshot&) const = default;
};

struct StringsHelper final {
  std::optional<Resources> resources;
  ResourceConfiguration cfg;

  std::string Get(StringResource key, std::string_view fallback) const {
    if (resources) {
      try {
        return resources->GetString(key, cfg);
      } catch (...) {
      }
    }
    return std::string(fallback);
  }
};

inline StringsHelper ResolvePanelStrings(const std::optional<Resources>& plugin_resources) {
  ResourceConfiguration cfg;
  try {
    const Locale& env_loc = UseEnvironment<Locale>();
    if (env_loc != Locale::Default()) {
      cfg.locale = env_loc;
    } else if (const auto host_res = UseService<Resources>()) {
      cfg.locale = host_res->Configuration().locale;
    }
  } catch (...) {
  }
  return StringsHelper{.resources = plugin_resources, .cfg = cfg};
}

/// 22-28dp borderless square icon button matching Nib's `IdeIconToggle`.
inline View IconBtn(std::optional<VectorAsset> icon,
                    std::string tooltip,
                    bool enabled,
                    std::function<void()> on_click,
                    bool danger = false,
                    float box_size = 24.0F,
                    float glyph_size = 13.5F,
                    bool framed = false) {
  return Scope([icon = std::move(icon), tooltip = std::move(tooltip), enabled, on_click = std::move(on_click), danger,
                box_size, glyph_size, framed] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    Color fg = theme.colors.on_surface_variant;
    Color bg = Color::Transparent();
    Color border = framed ? pal.border : Color::Transparent();

    if (!enabled) {
      fg = AlphaColor(theme.colors.on_surface_variant, 0.38F);
      if (framed) border = pal.hairline;
    } else if (danger) {
      fg = is_hover ? pal.danger : pal.muted_text;
      bg = is_hover ? AlphaColor(pal.danger, pal.dark ? 0.16F : 0.085F) : Color::Transparent();
    } else {
      fg = is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant;
      bg = is_hover ? pal.hover_bg : (framed ? (pal.dark ? pal.subtle_bg : Color::Rgb(255, 255, 255)) : Color::Transparent());
    }

    View glyph = icon ? View(Image(*icon).Tint(fg).With(Frame{.width = glyph_size, .height = glyph_size})) : View{};

    View btn = Row { std::move(glyph) }.With(
        Frame{.width = box_size, .height = box_size},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        Border(border, framed ? 1.0F : 0.0F),
        CornerRadius(framed ? 6.0F : 5.0F)
    );
    if (!tooltip.empty()) {
      btn = std::move(btn).With(Tooltip(tooltip));
    }
    if (enabled) {
      btn = std::move(btn)
                .With(PointerCursor(PointerCursorKind::Hand))
                .OnClick(on_click)
                .On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
                  if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
                  else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
                });
    }
    return btn;
  });
}

enum class ActionTone { Subtle, Accent, Danger, Bordered, BorderedDanger };

/// Quiet inline text action (shrink-wrapped; never stretches).
inline View InlineAction(std::string label,
                         ActionTone tone,
                         bool enabled,
                         std::function<void()> on_click,
                         float height = 22.0F) {
  return Scope([label = std::move(label), tone, enabled, on_click = std::move(on_click), height] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    Color bg = Color::Transparent();
    Color fg = theme.colors.on_surface_variant;
    Color border = Color::Transparent();
    float bw = 0.0F;

    const bool is_bordered = (tone == ActionTone::Bordered || tone == ActionTone::BorderedDanger);
    if (!enabled) {
      fg = AlphaColor(theme.colors.on_surface_variant, 0.40F);
      if (is_bordered) {
        border = pal.hairline;
        bw = 1.0F;
      }
    } else if (tone == ActionTone::Accent) {
      fg = theme.colors.primary;
      bg = is_hover ? AlphaColor(theme.colors.primary, pal.dark ? 0.16F : 0.095F) : Color::Transparent();
    } else if (tone == ActionTone::Danger) {
      fg = is_hover ? pal.danger : theme.colors.on_surface_variant;
      bg = is_hover ? AlphaColor(pal.danger, pal.dark ? 0.14F : 0.085F) : Color::Transparent();
    } else if (tone == ActionTone::BorderedDanger) {
      fg = is_hover ? pal.danger : theme.colors.on_surface;
      bg = is_hover ? AlphaColor(pal.danger, pal.dark ? 0.14F : 0.075F)
                    : (pal.dark ? pal.subtle_bg : Color::Rgb(255, 255, 255));
      border = is_hover ? AlphaColor(pal.danger, 0.42F) : pal.border;
      bw = 1.0F;
    } else if (tone == ActionTone::Bordered) {
      fg = theme.colors.on_surface;
      bg = is_hover ? pal.hover_bg : (pal.dark ? pal.subtle_bg : Color::Rgb(255, 255, 255));
      border = pal.border;
      bw = 1.0F;
    } else {
      fg = is_hover ? theme.colors.on_surface : pal.muted_text;
      bg = is_hover ? pal.hover_bg : Color::Transparent();
    }

    View v = Row {
      Text(label)
          .Style(TextStyle{.font = Font::System(11.0F).WithWeight(is_bordered ? FontWeight::Medium : FontWeight::Regular),
                           .foreground = fg})
          .LineLimit(1),
    }.With(
        Frame{.height = height},
        Padding(EdgeInsets::Symmetric(is_bordered ? 9.0F : 5.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        Border(border, bw),
        CornerRadius(5.0F)
    );
    if (enabled) {
      v = std::move(v)
              .With(PointerCursor(PointerCursorKind::Hand))
              .OnClick(on_click)
              .On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
                if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
                else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
              });
    }
    return v;
  });
}

/// Flat underline tab matching Nib's native panel tab strip (`Terminal / Problems / Build`).
inline View UnderlineTab(std::string label, bool active, std::function<void()> on_click) {
  return Scope([label = std::move(label), active, on_click = std::move(on_click)] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const bool is_hover = static_cast<bool>(hovered);

    const Color fg = active ? theme.colors.on_surface
                            : (is_hover ? theme.colors.on_surface : theme.colors.on_surface_variant);

    return Column {
      Row {
        Text(label)
            .Style(TextStyle{
                .font = Font::System(11.5F).WithWeight(active ? FontWeight::SemiBold : FontWeight::Regular),
                .foreground = fg})
            .LineLimit(1),
      }.With(
          Grow(),
          Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
          CrossAlign(CrossAxisAlignment::Center)
      ),
      Stack {
        Column {}.With(
            Frame{.height = 2.0F},
            Background{active ? theme.colors.primary : Color::Transparent()},
            CornerRadius(1.0F)
        ),
      }.With(
          Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
          Align(HorizontalAlignment::Stretch, VerticalAlignment::Center)
      ),
    }.With(
        Frame{.height = 31.0F},
        CrossAlign(CrossAxisAlignment::Stretch),
        PointerCursor(PointerCursorKind::Hand)
    )
        .OnClick(on_click)
        .On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
          if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
          else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
        });
  });
}

/// Inline option item for compact flat selectors (e.g. GLOBAL / CN / auto mirror).
inline View MirrorOption(std::string label, bool selected, bool enabled, std::function<void()> on_click) {
  return Scope([label = std::move(label), selected, enabled, on_click = std::move(on_click)] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    Color bg = Color::Transparent();
    Color fg = selected ? theme.colors.on_surface : pal.muted_text;
    Color border = Color::Transparent();
    float bw = 0.0F;

    if (!enabled) {
      fg = AlphaColor(theme.colors.on_surface_variant, 0.40F);
    } else if (selected) {
      bg = pal.dark ? pal.hover_bg : Color::Rgb(255, 255, 255);
      border = pal.border;
      bw = 1.0F;
    } else if (is_hover) {
      bg = pal.hover_bg;
      fg = theme.colors.on_surface;
    }

    View v = Row {
      Text(label)
          .Style(TextStyle{
              .font = Font::System(10.5F).WithWeight(selected ? FontWeight::SemiBold : FontWeight::Medium),
              .foreground = fg})
          .LineLimit(1),
    }.With(
        Frame{.height = 22.0F},
        Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        Border(border, bw),
        CornerRadius(5.0F)
    );
    if (enabled) {
      v = std::move(v)
              .With(PointerCursor(PointerCursorKind::Hand))
              .OnClick(on_click)
              .On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
                if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
                else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
              });
    }
    return v;
  });
}

/// Flat hover-interactive toolchain row (mirrors Nib Extensions / Git rows).
inline View ToolchainRow(ToolchainItem tc,
                         bool is_default,
                         bool is_system,
                         bool busy,
                         std::string default_label,
                         std::string set_default_label,
                         std::string remove_tip,
                         std::optional<VectorAsset> check_icon,
                         std::optional<VectorAsset> trash_icon,
                         std::function<void()> on_set_default,
                         std::function<void()> on_remove) {
  return Scope([tc = std::move(tc), is_default, is_system, busy, default_label = std::move(default_label),
                set_default_label = std::move(set_default_label), remove_tip = std::move(remove_tip),
                check_icon = std::move(check_icon), trash_icon = std::move(trash_icon),
                on_set_default = std::move(on_set_default), on_remove = std::move(on_remove)] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    View leading = Row {
      is_default && check_icon
          ? View(Image(*check_icon).Tint(theme.colors.primary).With(Frame{.width = 13.0F, .height = 13.0F}))
          : View{},
    }.With(Frame{.width = 16.0F, .height = 16.0F}, MainAlign(MainAxisAlignment::Center),
           CrossAlign(CrossAxisAlignment::Center));

    View trailing;
    if (is_hover && !busy) {
      trailing = Row {
        !is_default ? InlineAction(set_default_label, ActionTone::Accent, true, on_set_default, 22.0F) : View{},
        !is_system ? IconBtn(trash_icon, remove_tip, true, on_remove, true, 22.0F, 13.0F) : View{},
      }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
    } else if (is_default) {
      trailing = Text(default_label)
                     .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                      .foreground = theme.colors.primary})
                     .LineLimit(1);
    } else {
      trailing = Text(tc.source.empty() ? "managed" : tc.source)
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                     .LineLimit(1);
    }

    View row = Row {
      std::move(leading),
      Column {
        Row {
          Text(tc.family)
              .Style(TextStyle{
                  .font = Font::Monospace(12.0F).WithWeight(is_default ? FontWeight::SemiBold : FontWeight::Medium),
                  .foreground = theme.colors.on_surface})
              .LineLimit(1),
          Text(tc.display_version)
              .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Grow()),
        }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
      std::move(trailing),
    }.With(
        Frame{.min_height = 30.0F},
        Padding(EdgeInsets::Symmetric(6.0F, 5.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{is_hover ? pal.hover_bg : Color::Transparent()},
        CornerRadius(6.0F)
    );

    if (!is_default && !busy) {
      row = std::move(row).With(PointerCursor(PointerCursorKind::Hand)).OnClick(on_set_default);
    }
    return std::move(row).On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
      if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
      else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
    });
  });
}

/// Flat hover-interactive dependency row.
inline View DependencyRow(ProjectDepEntry dep,
                          bool busy,
                          std::string remove_tip,
                          std::optional<VectorAsset> trash_icon,
                          std::function<void()> on_remove) {
  return Scope([dep = std::move(dep), busy, remove_tip = std::move(remove_tip), trash_icon = std::move(trash_icon),
                on_remove = std::move(on_remove)] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    std::string scope_suffix;
    if (dep.is_dev) scope_suffix = " · dev";
    else if (dep.is_build) scope_suffix = " · build";

    View trailing = (is_hover && !busy)
                        ? IconBtn(trash_icon, remove_tip, true, on_remove, true, 22.0F, 13.0F)
                        : (!dep.spec.empty()
                               ? View(Text(dep.spec)
                                          .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                                          .LineLimit(1)
                                          .Overflow(TextOverflow::Ellipsis))
                               : View{});

    return Row {
      Text(dep.name + scope_suffix)
          .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      std::move(trailing),
    }.With(
        Frame{.min_height = 28.0F},
        Padding(EdgeInsets::Symmetric(4.0F, 4.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{is_hover ? pal.hover_bg : Color::Transparent()},
        CornerRadius(5.0F)
    ).On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
      if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
      else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
    });
  });
}

/// Flat hover-interactive registry search result row.
inline View SearchResultRow(SearchPackageItem item,
                            bool has_project,
                            bool busy,
                            std::string add_dep_label,
                            std::string add_dev_label,
                            std::function<void()> on_add_dep,
                            std::function<void()> on_add_dev) {
  return Scope([item = std::move(item), has_project, busy, add_dep_label = std::move(add_dep_label),
                add_dev_label = std::move(add_dev_label), on_add_dep = std::move(on_add_dep),
                on_add_dev = std::move(on_add_dev)] {
    const auto hovered = UseState(false);
    const ThemeSpec& theme = UseTheme();
    const auto pal = ResolvePalette(theme);
    const bool is_hover = static_cast<bool>(hovered);

    return Column {
      Row {
        Text(item.identity)
            .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis)
            .With(Grow()),
        !item.latest_version.empty()
            ? View(Text(item.latest_version)
                       .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                       .LineLimit(1))
            : View{},
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      !item.description.empty()
          ? View(Text(item.description)
                     .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                     .LineLimit(2)
                     .Overflow(TextOverflow::Ellipsis))
          : View{},
      has_project
          ? View(Row {
              InlineAction(add_dep_label, ActionTone::Accent, !busy, on_add_dep, 20.0F),
              InlineAction(add_dev_label, ActionTone::Subtle, !busy, on_add_dev, 20.0F),
            }.With(Spacing(4.0F)))
          : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
        Spacing(3.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{is_hover ? pal.hover_bg : Color::Transparent()},
        CornerRadius(5.0F)
    ).On<huxerui::ViewEvents::Hover>([hovered](const huxerui::HoverEvent& ev) {
      if (ev.type == huxerui::HoverEventType::Enter) hovered = true;
      else if (ev.type == huxerui::HoverEventType::Leave) hovered = false;
    });
  });
}

inline View Hairline(const PanelPalette& pal) {
  return Column {}.With(Frame{.height = 1.0F}, Background{pal.hairline});
}

inline View SectionLabel(const PanelPalette& pal, std::string title) {
  return Text(std::move(title))
      .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium), .foreground = pal.muted_text})
      .LineLimit(1);
}

inline Task<huxerui::IoResult<huxerui::process::ProcessOutput>> RunMcppAsync(
    std::string executable,
    std::vector<std::string> args,
    std::optional<std::string> cwd,
    std::chrono::milliseconds timeout = std::chrono::milliseconds{15000}
) {
  huxerui::process::ProcessOptions opts;
  opts.executable = executable.empty() ? std::string("mcpp") : std::move(executable);
  opts.arguments = std::move(args);
  opts.working_directory = std::move(cwd);
  opts.environment["MCPP_CLIENT"] = "nib";
  co_return co_await huxerui::process::Process::RunToCompletionAsync(std::move(opts), timeout);
}

inline Task<McppPanelSnapshot> QueryMcppSnapshotAsync(std::string mcpp_exe) {
  McppPanelSnapshot snap;
  snap.loaded = true;
  if (auto active = McppSharedState::Instance().GetActiveProject()) {
    if (auto refreshed = LoadActiveProjectContext(active->root_dir)) {
      McppSharedState::Instance().SetActiveProject(*refreshed);
      active = std::move(refreshed);
    }
    snap.active_project = std::move(active);
  }

  // 1. mcpp self env --format json
  const auto env_res = co_await RunMcppAsync(mcpp_exe, {"self", "env", "--format", "json"}, std::nullopt,
                                             std::chrono::milliseconds{8000});
  if (!env_res.Succeeded()) {
    snap.mcpp_available = false;
    snap.error_text = env_res.Error().message;
    co_return snap;
  }
  if (const auto env_json = nlohmann::json::parse(ExtractLastJsonObject(env_res->stdout_text), nullptr, false);
      env_json.is_object() && env_json.contains("data") && env_json["data"].is_object()) {
    const auto& d = env_json["data"];
    snap.mcpp_version = d.value("mcppVersion", std::string{});
    snap.mcpp_home = d.value("mcppHome", std::string{});
    snap.config_path = d.value("config", std::string{});
    snap.configured_toolchain = d.value("configuredToolchain", std::string{});
    snap.default_toolchain = d.value("defaultToolchain", std::string{});
  }

  // 2. mcpp self config --format json
  if (const auto cfg_res = co_await RunMcppAsync(mcpp_exe, {"self", "config", "--format", "json"}, std::nullopt,
                                                 std::chrono::milliseconds{8000});
      cfg_res.Succeeded()) {
    if (const auto cfg_json = nlohmann::json::parse(ExtractLastJsonObject(cfg_res->stdout_text), nullptr, false);
        cfg_json.is_object() && cfg_json.contains("data") && cfg_json["data"].is_object()) {
      const auto& d = cfg_json["data"];
      if (d.contains("mirror") && d["mirror"].is_object()) {
        snap.mirror = d["mirror"].value("value", std::string("GLOBAL"));
      }
      if (d.contains("notices") && d["notices"].is_object()) {
        snap.update_notice = d["notices"].value("update", true);
      }
      if (d.contains("retention") && d["retention"].is_object()) {
        snap.keep_days = d["retention"].value("buildKeepDays", 3);
        snap.cache_unused_days = d["retention"].value("cacheUnusedDays", 30);
      }
      if (d.contains("indices") && d["indices"].is_array()) {
        for (const auto& idx : d["indices"]) {
          if (idx.is_object()) {
            const std::string n = idx.value("name", std::string{});
            if (!n.empty()) snap.registries.push_back(n);
          }
        }
      }
    }
  }

  // 3. mcpp toolchain list --format json
  if (const auto tc_res = co_await RunMcppAsync(mcpp_exe, {"toolchain", "list", "--format", "json"}, std::nullopt,
                                                std::chrono::milliseconds{8000});
      tc_res.Succeeded()) {
    if (const auto tc_json = nlohmann::json::parse(ExtractLastJsonObject(tc_res->stdout_text), nullptr, false);
        tc_json.is_object() && tc_json.contains("data") && tc_json["data"].is_object()) {
      const auto& d = tc_json["data"];
      if (d.contains("toolchains") && d["toolchains"].is_array()) {
        for (const auto& item : d["toolchains"]) {
          if (!item.is_object()) continue;
          ToolchainItem ti;
          ti.family = item.value("family", std::string{});
          ti.version = item.value("version", std::string{});
          ti.display_version = item.value("displayVersion", ti.version);
          ti.source = item.value("source", std::string{});
          ti.is_default = item.value("default", false);
          if (!ti.family.empty()) {
            snap.toolchains.push_back(std::move(ti));
          }
        }
      }
    }
  }

  // 4. mcpp cache list --format json
  if (const auto cache_res = co_await RunMcppAsync(mcpp_exe, {"cache", "list", "--format", "json"}, std::nullopt,
                                                   std::chrono::milliseconds{8000});
      cache_res.Succeeded()) {
    if (const auto c_json = nlohmann::json::parse(ExtractLastJsonObject(cache_res->stdout_text), nullptr, false);
        c_json.is_object() && c_json.contains("data") && c_json["data"].is_object()) {
      const auto& d = c_json["data"];
      snap.cache_root = d.value("root", std::string{});
      std::map<std::string, CacheKindSummary> by_kind;
      if (d.contains("entries") && d["entries"].is_array()) {
        for (const auto& entry : d["entries"]) {
          if (!entry.is_object()) continue;
          const std::string kind = entry.value("kind", std::string("other"));
          const std::uint64_t bytes = entry.value("bytes", std::uint64_t{0});
          ++snap.cache_entry_count;
          snap.cache_total_bytes += bytes;
          auto& agg = by_kind[kind];
          agg.kind = kind;
          ++agg.count;
          agg.bytes += bytes;
        }
      }
      for (auto& [_, v] : by_kind) {
        snap.cache_by_kind.push_back(std::move(v));
      }
      std::sort(snap.cache_by_kind.begin(), snap.cache_by_kind.end(),
                [](const CacheKindSummary& a, const CacheKindSummary& b) { return a.bytes > b.bytes; });
    }
  }

  co_return snap;
}

inline Task<std::vector<SearchPackageItem>> SearchPackagesAsync(std::string mcpp_exe, std::string keyword) {
  std::vector<SearchPackageItem> results;
  if (keyword.empty()) {
    co_return results;
  }
  const auto res_out = co_await RunMcppAsync(mcpp_exe, {"search", std::move(keyword), "--format", "json"},
                                             std::nullopt, std::chrono::milliseconds{20000});
  if (!res_out.Succeeded()) {
    co_return results;
  }
  const auto j = nlohmann::json::parse(ExtractLastJsonObject(res_out->stdout_text), nullptr, false);
  if (!j.is_object() || !j.contains("data") || !j["data"].is_object()) {
    co_return results;
  }
  const auto& d = j["data"];
  if (!d.contains("packages") || !d["packages"].is_array()) {
    co_return results;
  }
  constexpr std::size_t kMaxResults = 24;
  for (const auto& p : d["packages"]) {
    if (!p.is_object()) continue;
    SearchPackageItem item;
    item.identity = p.value("identity", p.value("id", std::string{}));
    item.name = p.value("name", item.identity);
    item.kind = p.value("kind", std::string("package"));
    item.index_name = p.value("index", std::string{});
    item.description = p.value("description", std::string{});
    if (p.contains("versions") && p["versions"].is_array() && !p["versions"].empty() &&
        p["versions"].front().is_string()) {
      item.latest_version = p["versions"].front().get<std::string>();
    }
    if (!item.identity.empty()) {
      results.push_back(std::move(item));
      if (results.size() >= kMaxResults) break;
    }
  }
  co_return results;
}

} // namespace panel_detail

/// Native HuxerUI `ToolPanelProvider` styled seamlessly as a flat Nib sidebar panel.
class McppToolPanelProvider final : public huxerui::ide::sdk::ToolPanelProvider {
public:
  explicit McppToolPanelProvider(const huxerui::pluginkit::PluginContext& context)
      : custom_mcpp_path_(ReadMcppSetting(context)) {
    try {
      resources_.emplace(context.Resources());
    } catch (...) {
    }
  }

  huxerui::View BuildPanelView(std::string_view, std::shared_ptr<huxerui::ide::sdk::WorkbenchBridge> bridge) override {
    using namespace panel_detail;
    return Scope([mcpp_exe = custom_mcpp_path_,
                  plugin_res = resources_,
                  bridge = std::move(bridge)] {
      const ThemeSpec& theme = UseTheme();
      const auto pal = ResolvePalette(theme);
      const TaskScope tasks = UseTaskScope();
      const auto tr = ResolvePanelStrings(plugin_res);

      const auto ic_refresh = LoadPluginIcon(plugin_res, imgs::ic_refresh);
      const auto ic_check = LoadPluginIcon(plugin_res, imgs::ic_check);
      const auto ic_plus = LoadPluginIcon(plugin_res, imgs::ic_plus);
      const auto ic_trash = LoadPluginIcon(plugin_res, imgs::ic_trash);
      const auto ic_file = LoadPluginIcon(plugin_res, imgs::ic_file_code);
      const auto ic_search = LoadPluginIcon(plugin_res, imgs::ic_search);

      const auto active_tab = UseState(0); // 0=Toolchains, 1=Packages, 2=Config
      const auto snapshot = UseState(McppPanelSnapshot{});
      const auto busy = UseState(false);

      const auto tc_input = UseState(TextEditingValue{});
      const auto keep_days_input = UseState(TextEditingValue::FromText("3"));
      const auto cache_days_input = UseState(TextEditingValue::FromText("30"));
      const auto search_input = UseState(TextEditingValue{});
      const auto search_results = UseState(std::vector<SearchPackageItem>{});
      const auto searching = UseState(false);

      auto trigger_refresh = [tasks, mcpp_exe, snapshot, busy, keep_days_input, cache_days_input]() {
        busy = true;
        (void)tasks.Launch([mcpp_exe, snapshot, busy, keep_days_input, cache_days_input]() -> Task<void> {
          auto next = co_await QueryMcppSnapshotAsync(mcpp_exe);
          keep_days_input = TextEditingValue::FromText(std::to_string(next.keep_days));
          cache_days_input = TextEditingValue::FromText(std::to_string(next.cache_unused_days));
          snapshot = std::move(next);
          busy = false;
        });
      };

      Lifecycle([trigger_refresh] { trigger_refresh(); });

      auto run_mutation = [tasks, mcpp_exe, bridge, busy, trigger_refresh](
                              std::vector<std::string> args,
                              std::optional<std::string> cwd,
                              std::string label,
                              bool sync_ide_project,
                              std::chrono::milliseconds timeout = std::chrono::milliseconds{60000}) {
        busy = true;
        (void)tasks.Launch([mcpp_exe, args = std::move(args), cwd = std::move(cwd), label = std::move(label),
                            sync_ide_project, timeout, bridge, busy, trigger_refresh]() mutable -> Task<void> {
          if (bridge) {
            try {
              co_await bridge->ShowStatusMessageAsync("mcpp: " + label + "...", false);
            } catch (...) {
            }
          }
          const auto out = co_await RunMcppAsync(mcpp_exe, std::move(args), std::move(cwd), timeout);
          if (!out.Succeeded()) {
            busy = false;
            if (bridge) {
              try {
                co_await bridge->ShowStatusMessageAsync("mcpp: " + out.Error().message, true);
              } catch (...) {
              }
            }
            co_return;
          }
          if (out->exit.exit_code != 0) {
            std::string detail = TrimView(out->stderr_text.empty() ? out->stdout_text : out->stderr_text);
            if (detail.size() > 140) {
              detail.resize(140);
              detail += "...";
            }
            busy = false;
            if (bridge) {
              try {
                const std::string err = detail.empty()
                                            ? (label + " failed (exit " + std::to_string(out->exit.exit_code) + ")")
                                            : detail;
                co_await bridge->ShowStatusMessageAsync("mcpp: " + err, true);
              } catch (...) {
              }
            }
            co_return;
          }
          if (bridge) {
            try {
              co_await bridge->ShowStatusMessageAsync("mcpp: " + label, false);
              if (sync_ide_project) {
                co_await bridge->ExecuteCommandAsync("ide.project.sync", "");
              }
            } catch (...) {
            }
          }
          trigger_refresh();
        });
      };

      const McppPanelSnapshot snap = snapshot.Get();
      const bool is_busy = static_cast<bool>(busy);
      const int tab = static_cast<int>(active_tab);

      // Single-row native underline tab bar + right-aligned icon refresh action
      auto make_tab = [&](int idx, std::string label) -> View {
        return UnderlineTab(
            std::move(label),
            tab == idx,
            [active_tab, idx, snapshot] {
              active_tab = idx;
              if (idx == 1) {
                if (auto latest = McppSharedState::Instance().GetActiveProject()) {
                  auto cur = snapshot.Get();
                  if (cur.active_project != latest) {
                    cur.active_project = std::move(latest);
                    snapshot = std::move(cur);
                  }
                }
              }
            }
        ).Key("mcpp-tab-" + std::to_string(idx));
      };

      const std::string refresh_tip =
          snap.mcpp_version.empty()
              ? tr.Get(res::panel_refresh, "Refresh")
              : (tr.Get(res::panel_refresh, "Refresh") + " · mcpp v" + snap.mcpp_version);

      View tab_bar = Row {
        make_tab(0, tr.Get(res::tab_toolchains, "Toolchains")),
        make_tab(1, tr.Get(res::tab_packages, "Packages")),
        make_tab(2, tr.Get(res::tab_config, "Config")),
        Spacer(),
        (is_busy && snap.loaded) ? View(ProgressCircle().With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
        IconBtn(ic_refresh, refresh_tip, !is_busy, trigger_refresh, false, 24.0F, 13.5F),
      }.With(
          Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 0.0F, .left = 4.0F}),
          Spacing(2.0F),
          CrossAlign(CrossAxisAlignment::Center)
      );

      // Flat body sections
      std::vector<View> body_items;
      if (!snap.loaded) {
        body_items.push_back(
            Row {
              ProgressCircle().With(Frame{.width = 13.0F, .height = 13.0F}),
              Text(tr.Get(res::panel_loading, "Loading mcpp environment..."))
                  .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text}),
            }.With(Padding(EdgeInsets::Symmetric(6.0F, 12.0F)), Spacing(8.0F),
                   CrossAlign(CrossAxisAlignment::Center))
        );
      } else if (!snap.mcpp_available) {
        body_items.push_back(
            Column {
              Text(tr.Get(res::panel_mcpp_missing,
                          "mcpp executable not found on PATH. Set mcpp Executable Path in extension settings."))
                  .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.danger}),
              !snap.error_text.empty()
                  ? View(Text(snap.error_text)
                             .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}))
                  : View{},
            }.With(Padding(EdgeInsets::Symmetric(4.0F, 6.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))
        );
      } else if (tab == 0) {
        // ---- Tab 0: Toolchains (flat list + single-line install bar) ----
        if (snap.toolchains.empty()) {
          body_items.push_back(
              Text(tr.Get(res::tc_empty, "No toolchains detected"))
                  .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                  .With(Padding(EdgeInsets::Symmetric(6.0F, 8.0F)))
          );
        } else {
          std::vector<View> tc_list;
          for (std::size_t i = 0; i < snap.toolchains.size(); ++i) {
            const auto& tc = snap.toolchains[i];
            const std::string spec = tc.Spec();
            const bool is_def = tc.is_default || (!snap.configured_toolchain.empty() &&
                                                  (snap.configured_toolchain == spec ||
                                                   snap.configured_toolchain == tc.family));
            const bool is_system = (tc.source == "system" || tc.version == "system");
            tc_list.push_back(
                ToolchainRow(
                    tc,
                    is_def,
                    is_system,
                    is_busy,
                    tr.Get(res::tc_badge_default, "Default"),
                    tr.Get(res::tc_set_default, "Set default"),
                    tr.Get(res::tc_remove, "Remove"),
                    ic_check,
                    ic_trash,
                    [run_mutation, spec] {
                      run_mutation({"toolchain", "default", spec}, std::nullopt, "Default -> " + spec, false);
                    },
                    [run_mutation, fam = tc.family, ver = tc.version] {
                      std::vector<std::string> a = {"toolchain", "remove", fam};
                      if (!ver.empty()) a.push_back(ver);
                      run_mutation(std::move(a), std::nullopt, "Remove " + fam, false);
                    }
                ).Key("tc-item-" + std::to_string(i))
            );
          }
          body_items.push_back(Column(std::move(tc_list)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
        }

        if (snap.configured_toolchain.empty()) {
          body_items.push_back(
              Text(tr.Get(res::tc_none_configured, "No default set — first build auto-installs LLVM"))
                  .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                  .With(Padding(EdgeInsets{.top = 0.0F, .right = 6.0F, .bottom = 2.0F, .left = 6.0F}))
          );
        }

        body_items.push_back(Hairline(pal));

        auto install_custom = [run_mutation, tc_input] {
          auto parts = SplitArgs(tc_input.Get().text);
          if (parts.empty()) return;
          std::vector<std::string> args = {"toolchain", "install"};
          for (auto& p : parts) args.push_back(std::move(p));
          run_mutation(std::move(args), std::nullopt,
                       "Install " + TrimView(tc_input.Get().text), false,
                       std::chrono::milliseconds{600000});
        };

        body_items.push_back(
            Column {
              SectionLabel(pal, tr.Get(res::tc_install_header, "Install Toolchain")),
              Row {
                TextField(tc_input)
                    .Placeholder(tr.Get(res::tc_install_placeholder, "llvm 23.1.3 or gcc 16.2.0"))
                    .LineLimits(TextFieldLineLimits::SingleLine())
                    .OnChanged([tc_input](const TextEditingValue& v) { tc_input = v; })
                    .OnSubmitted(install_custom)
                    .With(Grow())
                    .Key("mcpp-tc-install-field"),
                IconBtn(ic_plus, tr.Get(res::tc_install_btn, "Install"),
                        !is_busy && !TrimView(tc_input.Get().text).empty(), install_custom, false, 28.0F, 14.0F, true),
              }.With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)),
              Row {
                InlineAction("llvm 23", ActionTone::Subtle, !is_busy,
                             [tc_input] { tc_input = TextEditingValue::FromText("llvm 23"); }, 20.0F),
                InlineAction("gcc 16", ActionTone::Subtle, !is_busy,
                             [tc_input] { tc_input = TextEditingValue::FromText("gcc 16"); }, 20.0F),
              }.With(Spacing(2.0F)),
            }.With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))
        );
      } else if (tab == 1) {
        // ---- Tab 1: Packages (flat project bar + dependencies + registry search) ----
        if (!snap.active_project) {
          body_items.push_back(
              Text(tr.Get(res::pkg_no_project, "Open a folder with mcpp.toml to manage dependencies."))
                  .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
                  .With(Padding(EdgeInsets::Symmetric(6.0F, 6.0F)))
          );
        } else {
          const auto& proj = *snap.active_project;
          body_items.push_back(
              Row {
                Text(proj.project_name)
                    .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::SemiBold),
                                     .foreground = theme.colors.on_surface})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
                bridge ? IconBtn(ic_file, tr.Get(res::pkg_open_manifest, "Open mcpp.toml"), true,
                                 [tasks, bridge, root = proj.root_dir] {
                                   const std::string mf = (std::filesystem::path(root) / "mcpp.toml").string();
                                   (void)tasks.Launch([bridge, uri = huxerui::ide::LocalPathToUri(mf)]() -> Task<void> {
                                     try {
                                       co_await bridge->OpenDocumentAsync(uri, std::nullopt);
                                     } catch (...) {
                                     }
                                   });
                                 },
                                 false, 24.0F, 13.5F)
                       : View{},
                IconBtn(ic_refresh, tr.Get(res::pkg_update_lock, "Update lockfile"), !is_busy,
                        [run_mutation, root = proj.root_dir] {
                          run_mutation({"update"}, root, "mcpp update", true, std::chrono::milliseconds{120000});
                        },
                        false, 24.0F, 13.5F),
              }.With(Padding(EdgeInsets{.top = 0.0F, .right = 0.0F, .bottom = 0.0F, .left = 4.0F}),
                     Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center))
          );

          std::vector<View> dep_section;
          const std::string dep_title = tr.Get(res::pkg_deps_header, "Dependencies") +
                                        " · " + std::to_string(proj.dependencies.size());
          dep_section.push_back(SectionLabel(pal, dep_title).With(Padding(EdgeInsets::Symmetric(4.0F, 2.0F))));
          if (proj.dependencies.empty()) {
            dep_section.push_back(
                Text(tr.Get(res::pkg_deps_empty, "No dependencies declared"))
                    .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
                    .With(Padding(EdgeInsets::Symmetric(4.0F, 4.0F)))
            );
          } else {
            for (std::size_t i = 0; i < proj.dependencies.size(); ++i) {
              const auto& dep = proj.dependencies[i];
              dep_section.push_back(
                  DependencyRow(
                      dep,
                      is_busy,
                      tr.Get(res::pkg_remove, "Remove"),
                      ic_trash,
                      [run_mutation, root = proj.root_dir, dep] {
                        std::vector<std::string> a = {"remove"};
                        if (dep.is_dev) a.push_back("--dev");
                        else if (dep.is_build) a.push_back("--build");
                        a.push_back(dep.name);
                        run_mutation(std::move(a), root, "Remove " + dep.name, true);
                      }
                  ).Key("dep-" + std::to_string(i))
              );
            }
          }
          body_items.push_back(Column(std::move(dep_section)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)));
        }

        body_items.push_back(Hairline(pal));

        // Registry search
        auto do_search = [tasks, mcpp_exe, search_input, search_results, searching]() {
          const std::string kw = TrimView(search_input.Get().text);
          if (kw.empty()) return;
          searching = true;
          (void)tasks.Launch([mcpp_exe, kw, search_results, searching]() -> Task<void> {
            auto found = co_await SearchPackagesAsync(mcpp_exe, kw);
            search_results = std::move(found);
            searching = false;
          });
        };

        const bool is_searching = static_cast<bool>(searching);
        const auto results = search_results.Get();

        std::vector<View> search_section;
        search_section.push_back(SectionLabel(pal, tr.Get(res::pkg_search_header, "Registry"))
                                     .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F))));
        search_section.push_back(
            Row {
              TextField(search_input)
                  .Placeholder(tr.Get(res::pkg_search_placeholder, "Search packages..."))
                  .LineLimits(TextFieldLineLimits::SingleLine())
                  .OnChanged([search_input](const TextEditingValue& v) { search_input = v; })
                  .OnSubmitted(do_search)
                  .With(Grow())
                  .Key("mcpp-pkg-search"),
              is_searching
                  ? View(Row { ProgressCircle().With(Frame{.width = 14.0F, .height = 14.0F}) }
                             .With(Frame{.width = 28.0F, .height = 28.0F}, MainAlign(MainAxisAlignment::Center),
                                   CrossAlign(CrossAxisAlignment::Center)))
                  : IconBtn(ic_search, tr.Get(res::pkg_search_btn, "Search"),
                            !TrimView(search_input.Get().text).empty(), do_search, false, 28.0F, 14.0F, true),
            }.With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)), Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center))
        );

        if (results.empty()) {
          search_section.push_back(
              Text(tr.Get(res::pkg_search_empty, "Search mcpplibs and xim packages"))
                  .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                  .With(Padding(EdgeInsets::Symmetric(4.0F, 2.0F)))
          );
        } else {
          const bool has_proj = snap.active_project.has_value();
          const std::string proj_root = has_proj ? snap.active_project->root_dir : std::string{};
          for (std::size_t i = 0; i < results.size(); ++i) {
            const auto& p = results[i];
            search_section.push_back(
                SearchResultRow(
                    p,
                    has_proj,
                    is_busy,
                    tr.Get(res::pkg_add_dep, "+ Dep"),
                    tr.Get(res::pkg_add_dev, "+ Dev"),
                    [run_mutation, proj_root, id = p.identity] {
                      run_mutation({"add", id}, proj_root, "Add " + id, true);
                    },
                    [run_mutation, proj_root, id = p.identity] {
                      run_mutation({"add", "--dev", id}, proj_root, "Add dev " + id, true);
                    }
                ).Key("search-pkg-" + std::to_string(i))
            );
          }
        }
        body_items.push_back(Column(std::move(search_section)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch)));
      } else {
        // ---- Tab 2: Config, Cache & Environment (flat inspector rows) ----
        body_items.push_back(
            Column {
              Row {
                Text(tr.Get(res::cfg_mirror_header, "Download Mirror"))
                    .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface})
                    .LineLimit(1)
                    .With(Grow()),
                Row {
                  MirrorOption("GLOBAL", snap.mirror == "GLOBAL", !is_busy,
                               [run_mutation] {
                                 run_mutation({"self", "config", "--mirror", "GLOBAL", "--yes"}, std::nullopt,
                                              "Mirror -> GLOBAL", false);
                               }),
                  MirrorOption("CN", snap.mirror == "CN", !is_busy,
                               [run_mutation] {
                                 run_mutation({"self", "config", "--mirror", "CN", "--yes"}, std::nullopt,
                                              "Mirror -> CN", false);
                               }),
                  MirrorOption("auto", snap.mirror == "auto", !is_busy,
                               [run_mutation] {
                                 run_mutation({"self", "config", "--mirror", "auto", "--yes"}, std::nullopt,
                                              "Mirror -> auto", false);
                               }),
                }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center)),
              }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),

              Row {
                Text(tr.Get(res::cfg_update_notice, "Check for mcpp update notices"))
                    .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface})
                    .LineLimit(1)
                    .Overflow(TextOverflow::Ellipsis)
                    .With(Grow()),
                Switch(snap.update_notice).OnChanged([run_mutation, is_busy](bool checked) {
                  if (is_busy) return;
                  run_mutation({"self", "config", "--update-notice", checked ? "true" : "false"}, std::nullopt,
                               std::string("Update notice -> ") + (checked ? "on" : "off"), false);
                }),
              }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),

              Row {
                Column {
                  Text(tr.Get(res::cfg_keep_days, "Build Keep Days"))
                      .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                      .LineLimit(1)
                      .Overflow(TextOverflow::Ellipsis),
                  TextField(keep_days_input)
                      .LineLimits(TextFieldLineLimits::SingleLine())
                      .OnChanged([keep_days_input](const TextEditingValue& v) { keep_days_input = v; })
                      .Key("mcpp-keep-days"),
                }.With(Spacing(4.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
                Column {
                  Text(tr.Get(res::cfg_cache_unused_days, "Cache Unused Days"))
                      .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                      .LineLimit(1)
                      .Overflow(TextOverflow::Ellipsis),
                  TextField(cache_days_input)
                      .LineLimits(TextFieldLineLimits::SingleLine())
                      .OnChanged([cache_days_input](const TextEditingValue& v) { cache_days_input = v; })
                      .Key("mcpp-cache-days"),
                }.With(Spacing(4.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
              }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Start)),

              Row {
                Spacer(),
                InlineAction(tr.Get(res::cfg_apply, "Apply"), ActionTone::Bordered, !is_busy,
                             [run_mutation, keep_days_input, cache_days_input] {
                               std::vector<std::string> args = {"self", "config"};
                               const std::string kd = TrimView(keep_days_input.Get().text);
                               const std::string cd = TrimView(cache_days_input.Get().text);
                               if (!kd.empty()) {
                                 args.push_back("--keep-days");
                                 args.push_back(kd);
                               }
                               if (!cd.empty()) {
                                 args.push_back("--cache-unused-days");
                                 args.push_back(cd);
                               }
                               if (args.size() > 2) {
                                 run_mutation(std::move(args), std::nullopt, "Update retention", false);
                               }
                             },
                             24.0F),
              },
            }.With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch))
        );

        body_items.push_back(Hairline(pal));

        // Compact build cache subsection
        std::vector<View> cache_rows;
        cache_rows.push_back(
            Row {
              SectionLabel(pal, tr.Get(res::cache_summary_header, "Build Cache")),
              Spacer(),
              Text(FormatBytes(snap.cache_total_bytes))
                  .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::Medium),
                                   .foreground = theme.colors.on_surface})
                  .LineLimit(1),
            }.With(CrossAlign(CrossAxisAlignment::Center))
        );
        for (std::size_t i = 0; i < snap.cache_by_kind.size(); ++i) {
          const auto& k = snap.cache_by_kind[i];
          cache_rows.push_back(
              Row {
                Text(k.kind)
                    .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                    .LineLimit(1)
                    .With(Grow()),
                Text(std::to_string(k.count) + " · " + FormatBytes(k.bytes))
                    .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                    .LineLimit(1),
              }.With(Padding(EdgeInsets::Symmetric(0.0F, 1.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
                  .Key("cache-kind-" + std::to_string(i))
          );
        }
        cache_rows.push_back(
            Row {
              snap.active_project
                  ? InlineAction(tr.Get(res::cache_clean_stale, "Clean Stale"), ActionTone::Bordered, !is_busy,
                                 [run_mutation, root = snap.active_project->root_dir] {
                                   run_mutation({"clean", "--stale"}, root, "mcpp clean --stale", false);
                                 },
                                 24.0F)
                  : View{},
              InlineAction(tr.Get(res::cache_prune, "Prune Cache"), ActionTone::BorderedDanger, !is_busy,
                           [run_mutation] {
                             run_mutation({"cache", "prune"}, std::nullopt, "mcpp cache prune", false);
                           },
                           24.0F),
            }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
        );
        body_items.push_back(
            Column(std::move(cache_rows))
                .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))
        );

        body_items.push_back(Hairline(pal));

        // Compact environment info footer
        std::vector<View> env_rows;
        env_rows.push_back(
            Row {
              SectionLabel(pal, tr.Get(res::cfg_env_header, "Environment")),
              Spacer(),
              !snap.mcpp_version.empty()
                  ? View(Text("v" + snap.mcpp_version)
                             .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                             .LineLimit(1))
                  : View{},
              (!snap.config_path.empty() && bridge)
                  ? IconBtn(ic_file, tr.Get(res::cfg_open_config, "Open config.toml"), true,
                            [tasks, bridge, cfg = snap.config_path] {
                              (void)tasks.Launch([bridge, uri = huxerui::ide::LocalPathToUri(cfg)]() -> Task<void> {
                                try {
                                  co_await bridge->OpenDocumentAsync(uri, std::nullopt);
                                } catch (...) {
                                }
                              });
                            },
                            false, 22.0F, 13.0F)
                  : View{},
            }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center))
        );
        if (!snap.mcpp_home.empty()) {
          env_rows.push_back(Column {
            Text(tr.Get(res::cfg_home, "Home"))
                .Style(TextStyle{.font = Font::System(10.0F), .foreground = pal.muted_text}),
            Text(snap.mcpp_home)
                .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
                .LineLimit(1)
                .Overflow(TextOverflow::MiddleEllipsis),
          }.With(Spacing(1.5F), CrossAlign(CrossAxisAlignment::Stretch)));
        }
        if (!snap.config_path.empty()) {
          env_rows.push_back(Column {
            Text(tr.Get(res::cfg_config_file, "Config"))
                .Style(TextStyle{.font = Font::System(10.0F), .foreground = pal.muted_text}),
            Text(snap.config_path)
                .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
                .LineLimit(1)
                .Overflow(TextOverflow::MiddleEllipsis),
          }.With(Spacing(1.5F), CrossAlign(CrossAxisAlignment::Stretch)));
        }
        if (!snap.registries.empty()) {
          std::string joined;
          for (std::size_t i = 0; i < snap.registries.size(); ++i) {
            if (i > 0) joined += ", ";
            joined += snap.registries[i];
          }
          env_rows.push_back(Row {
            Text(tr.Get(res::cfg_registries, "Registries"))
                .Style(TextStyle{.font = Font::System(10.5F), .foreground = pal.muted_text})
                .LineLimit(1),
            Text(std::move(joined))
                .Align(TextAlign::Trailing)
                .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = theme.colors.on_surface_variant})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(Grow()),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)));
        }
        body_items.push_back(
            Column(std::move(env_rows))
                .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)), Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch))
        );
      }

      return Column {
        std::move(tab_bar),
        Hairline(pal),
        ScrollView {
          Column(std::move(body_items))
              .With(Padding(EdgeInsets{.top = 8.0F, .right = 8.0F, .bottom = 14.0F, .left = 8.0F}),
                    Spacing(10.0F),
                    CrossAlign(CrossAxisAlignment::Stretch)),
        }.FillViewport().With(Grow(), ScrollBar()),
      }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
    });
  }

private:
  static std::string ReadMcppSetting(const huxerui::pluginkit::PluginContext& context) {
    if (const auto it = context.Settings().find("mcpp_path"); it != context.Settings().end()) {
      if (const auto* s = std::get_if<std::string>(&it->second)) {
        return *s;
      }
    }
    return {};
  }

  std::string custom_mcpp_path_;
  std::optional<huxerui::Resources> resources_;
};

} // namespace nib_mcpp
