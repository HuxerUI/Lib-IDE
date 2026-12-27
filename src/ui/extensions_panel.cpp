#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>
#include <nlohmann/json.hpp>

namespace huxerui::ide::ui {
namespace {

std::string ToLowerAscii(std::string_view text) {
  std::string out(text);
  for (char& ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string PointDisplayLabel(std::string_view point_id) {
  if (point_id == "huxerui.ide.project-systems") return "Project System";
  if (point_id == "huxerui.ide.language-providers") return "Language";
  if (point_id == "huxerui.ide.lsp-server-providers") return "Language Server";
  if (point_id == "huxerui.ide.debug-providers") return "Debugger";
  if (point_id == "huxerui.ide.tool-panel-providers") return "Tool Panel";
  if (point_id == "huxerui.ide.document-view-providers") return "Document View";
  return std::string(point_id);
}

std::string FormatExtensionContributionBadge(const IdePluginExtensionSummary& ext) {
  std::string label = PointDisplayLabel(ext.point_id);
  std::string qualifier;
  if (!ext.metadata_json.empty()) {
    const auto parsed = nlohmann::json::parse(ext.metadata_json, nullptr, false);
    if (parsed.is_object()) {
      for (const char* key : {"system_id", "provider_id", "id"}) {
        if (const auto it = parsed.find(key); it != parsed.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) {
          qualifier = it->get<std::string>();
          break;
        }
      }
    }
  }
  if (!qualifier.empty()) {
    label += " · " + qualifier;
  }
  return label;
}

std::string RuntimeStateLabel(const IdeRuntime* runtime,
                              bool enabled,
                              IdePluginRuntimeState state,
                              const std::optional<std::uint32_t>& pid) {
  namespace s = ::huxerui_ide::strings;
  if (!enabled) {
    return GetIdeString(runtime, s::common_disabled, "Disabled");
  }
  switch (state) {
    case IdePluginRuntimeState::Active: {
      const std::string active = GetIdeString(runtime, s::ext_state_active, "Active");
      return pid ? (active + " · PID " + std::to_string(*pid)) : active;
    }
    case IdePluginRuntimeState::Activating:
      return GetIdeString(runtime, s::ext_state_activating, "Activating");
    case IdePluginRuntimeState::Stopping:
      return GetIdeString(runtime, s::ext_state_stopping, "Stopping");
    case IdePluginRuntimeState::Faulted:
      return GetIdeString(runtime, s::ext_state_faulted, "Faulted");
    case IdePluginRuntimeState::Inactive:
      return GetIdeString(runtime, s::ext_state_inactive, "Inactive");
  }
  return GetIdeString(runtime, s::ext_state_inactive, "Inactive");
}

Color RuntimeStateColor(bool enabled,
                        IdePluginRuntimeState state,
                        const ThemeSpec& theme,
                        const IdePalette& pal) {
  if (!enabled) {
    return WithAlpha(theme.colors.on_surface_variant, 0.45F);
  }
  switch (state) {
    case IdePluginRuntimeState::Active:
      return pal.git_added;
    case IdePluginRuntimeState::Activating:
    case IdePluginRuntimeState::Stopping:
      return pal.git_warning;
    case IdePluginRuntimeState::Faulted:
      return pal.git_deleted;
    case IdePluginRuntimeState::Inactive:
      return WithAlpha(theme.colors.on_surface_variant, 0.50F);
  }
  return pal.muted_text;
}

std::string ShortDigest(std::string_view digest, std::size_t prefix_len = 16) {
  if (digest.size() <= prefix_len) {
    return std::string(digest);
  }
  return std::string(digest.substr(0, prefix_len)) + "…";
}

std::string ParseExtensionUriPluginId(std::string_view uri) {
  constexpr std::string_view kPrefix = "extension://";
  if (!uri.starts_with(kPrefix)) {
    return {};
  }
  std::string_view rest = uri.substr(kPrefix.size());
  const std::size_t end = rest.find_first_of("?#/");
  if (end != std::string_view::npos) {
    rest = rest.substr(0, end);
  }
  return std::string(rest);
}

enum class ExtButtonTone {
  Primary,
  Secondary,
  Danger,
};

View BuildPluginIconTile(const std::optional<ImageVariant>& custom_icon,
                         std::string_view icon_id,
                         float tile_size,
                         float icon_size,
                         float corner_radius,
                         bool enabled,
                         IdePluginRuntimeState state,
                         bool show_status_dot,
                         Color dot_ring_color,
                         const ThemeSpec& theme,
                         const IdePalette& pal) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool faulted = enabled && (state == IdePluginRuntimeState::Faulted);

  View tile;
  if (custom_icon) {
    const float art_size = std::max(icon_size + 4.0F, tile_size - 6.0F);
    Color bg = pal.elevated_bg;
    Color border = pal.hairline;
    if (!enabled) {
      bg = pal.hover_bg;
    } else if (faulted) {
      bg = WithAlpha(pal.git_deleted, dark ? 0.14F : 0.08F);
      border = WithAlpha(pal.git_deleted, dark ? 0.34F : 0.24F);
    }

    View artwork = Image(*custom_icon)
                       .Fit(ImageFit::Contain)
                       .With(Frame{.width = art_size, .height = art_size});
    if (!enabled) {
      artwork = Stack {
        std::move(artwork),
        Column {}.With(
            Frame{.width = art_size, .height = art_size},
            Background{WithAlpha(bg, 0.52F)}
        ),
      }.With(Frame{.width = art_size, .height = art_size});
    }

    tile = Row { std::move(artwork) }.With(
        Frame{.width = tile_size, .height = tile_size},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        Border(border, 1.0F),
        CornerRadius(corner_radius),
        ClipChildren()
    );
  } else {
    auto icon = ResolveIdeIcon(icon_id.empty() ? std::string_view("extensions") : icon_id, icon_size);
    if (!icon) {
      icon = ResolveIdeIcon("extensions", icon_size);
    }

    Color bg = WithAlpha(theme.colors.primary, dark ? 0.14F : 0.085F);
    Color border = WithAlpha(theme.colors.primary, dark ? 0.24F : 0.15F);
    Color fg = theme.colors.primary;
    if (!enabled) {
      bg = pal.hover_bg;
      border = pal.hairline;
      fg = WithAlpha(theme.colors.on_surface_variant, 0.55F);
    } else if (faulted) {
      bg = WithAlpha(pal.git_deleted, dark ? 0.16F : 0.09F);
      border = WithAlpha(pal.git_deleted, dark ? 0.34F : 0.22F);
      fg = pal.git_deleted;
    }

    View glyph = icon ? View(Image(*icon).Tint(fg).With(Frame{.width = icon_size, .height = icon_size}))
                      : View{};

    tile = Row { std::move(glyph) }.With(
        Frame{.width = tile_size, .height = tile_size},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background{bg},
        Border(border, 1.0F),
        CornerRadius(corner_radius)
    );
  }

  if (!show_status_dot) {
    return tile;
  }

  View dot;
  if (enabled) {
    const float dot_size = tile_size >= 40.0F ? 10.0F : 8.0F;
    const Color dot_color = RuntimeStateColor(enabled, state, theme, pal);
    dot = Stack {
      Column {}.With(
          Frame{.width = dot_size, .height = dot_size},
          Background{dot_color},
          Border(dot_ring_color, 1.5F),
          CornerRadius(dot_size * 0.5F)
      ),
    }.With(Align(HorizontalAlignment::End, VerticalAlignment::End));
  }

  return Stack {
    Stack { std::move(tile) }.With(Align(HorizontalAlignment::Start, VerticalAlignment::Start)),
    std::move(dot),
  }.With(
      Frame{.width = tile_size + 2.0F, .height = tile_size + 2.0F},
      Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch)
  );
}

View ExtensionTagBadge(std::string label, const ThemeSpec& theme, const IdePalette& pal) {
  return Text(std::move(label))
      .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                       .foreground = theme.colors.on_surface_variant})
      .LineLimit(1)
      .With(
          Padding(EdgeInsets::Symmetric(7.0F, 2.5F)),
          Background{pal.hover_bg},
          Border(pal.hairline, 1.0F),
          CornerRadius(5.0F)
      );
}

[[huxerui::composable]]
View ExtActionButton(std::string label,
                     std::string icon_id,
                     ExtButtonTone tone,
                     bool enabled,
                     std::string tooltip,
                     std::function<void()> on_click) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float radius = is_m3 ? 14.0F : (is_flat ? 4.0F : 6.0F);
  const bool is_hover = static_cast<bool>(hovered);

  Color bg = Color::Transparent();
  Color fg = theme.colors.on_surface;
  Color border = pal.strong_border;
  float border_w = 1.0F;

  if (!enabled) {
    bg = WithAlpha(pal.hover_bg, 0.50F);
    fg = WithAlpha(theme.colors.on_surface_variant, 0.50F);
    border = pal.hairline;
  } else if (tone == ExtButtonTone::Primary) {
    bg = is_hover ? WithAlpha(theme.colors.primary, 0.88F) : theme.colors.primary;
    fg = theme.colors.on_primary;
    border = Color::Transparent();
    border_w = 0.0F;
  } else if (tone == ExtButtonTone::Danger) {
    bg = is_hover ? WithAlpha(pal.git_deleted, dark ? 0.18F : 0.10F)
                  : (is_m3 ? Color::Transparent() : pal.elevated_bg);
    fg = pal.git_deleted;
    border = is_hover ? WithAlpha(pal.git_deleted, dark ? 0.55F : 0.45F) : pal.strong_border;
  } else {
    bg = is_hover ? pal.hover_bg : (is_m3 ? Color::Transparent() : pal.elevated_bg);
    fg = theme.colors.on_surface;
    border = pal.strong_border;
  }

  const auto icon = !icon_id.empty() ? ResolveIdeIcon(icon_id, 13.0F) : std::nullopt;

  View btn = Row {
    icon ? View(Image(*icon).Tint(fg).With(Frame{.width = 13.0F, .height = 13.0F})) : View{},
    Text(std::move(label))
        .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
        .LineLimit(1),
  }.With(
      Frame{.height = 28.0F},
      Padding(EdgeInsets::Symmetric(is_m3 ? 13.0F : 11.0F, 0.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border, border_w),
      CornerRadius(radius)
  );
  if (enabled) {
    btn = std::move(btn).With(PointerCursor(PointerCursorKind::Hand));
  }
  if (!tooltip.empty()) {
    btn = std::move(btn).With(Tooltip(std::move(tooltip)));
  }
  if (!enabled) {
    return btn;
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

void PromptUninstallPlugin(const DialogHandle& dialog,
                           const std::shared_ptr<IdeRuntime>& runtime,
                           const TaskScope& tasks,
                           const IdePluginRecord& plugin) {
  namespace s = ::huxerui_ide::strings;
  const std::string plugin_id = plugin.id;
  const std::string display_name = plugin.display_name;
  dialog.Show(
      GetIdeString(runtime.get(), s::ext_remove_title, "Remove Extension?"),
      GetIdeFormat(runtime.get(), StringVariant::Format(s::ext_remove_body_fmt, display_name),
                   "Uninstall \"" + display_name + "\" and remove its installed package files?"),
      GetIdeString(runtime.get(), s::common_remove, "Remove"),
      GetIdeString(runtime.get(), s::common_cancel, "Cancel"),
      [runtime, tasks, plugin_id, display_name] {
        tasks.Launch([runtime, plugin_id, display_name]() -> Task<void> {
          auto res = co_await runtime->Plugins()->UninstallPackageAsync(plugin_id, false);
          if (!res.Succeeded()) {
            runtime->Workbench()->SetStatusMessage("Uninstall failed: " + res.Error().message, true);
          } else {
            (void)runtime->Documents()->Close("extension://" + plugin_id);
            runtime->Workbench()->SetStatusMessage("Uninstalled " + display_name, false);
          }
        });
      },
      [] {}
  );
}

std::vector<MenuEntry> BuildPluginContextMenu(const std::shared_ptr<IdeRuntime>& runtime,
                                              const TaskScope& tasks,
                                              const DialogHandle& dialog,
                                              const std::shared_ptr<Clipboard>& clipboard,
                                              const IdePluginRecord& plugin,
                                              bool busy) {
  namespace s = ::huxerui_ide::strings;
  const std::string plugin_id = plugin.id;
  const std::string display_name = plugin.display_name;
  const bool next_enabled = !plugin.enabled;

  std::vector<MenuEntry> entries;
  entries.push_back(MakeIdeMenuItem(
      "extensions",
      GetIdeString(runtime.get(), s::ext_open_details, "Open Details"),
      [runtime, plugin_id] { runtime->OpenExtensionTab(plugin_id); }
  ));
  if (plugin.setting_count > 0) {
    entries.push_back(MakeIdeMenuItem(
        "settings",
        GetIdeString(runtime.get(), s::common_settings, "Settings"),
        [runtime, plugin_id] { runtime->OpenExtensionTab(plugin_id); }
    ));
  }
  entries.push_back(MenuSection{});
  entries.push_back(MakeIdeMenuItem(
      plugin.enabled ? "pause" : "play",
      plugin.enabled ? GetIdeString(runtime.get(), s::ext_disable, "Disable")
                     : GetIdeString(runtime.get(), s::ext_enable, "Enable"),
      [runtime, tasks, plugin_id, display_name, next_enabled] {
        tasks.Launch([runtime, plugin_id, display_name, next_enabled]() -> Task<void> {
          auto res = co_await runtime->Plugins()->SetPluginEnabledAsync(plugin_id, next_enabled);
          if (!res.Succeeded()) {
            runtime->Workbench()->SetStatusMessage("Toggle failed: " + res.Error().message, true);
          } else {
            runtime->Workbench()->SetStatusMessage(
                (next_enabled ? "Enabled " : "Disabled ") + display_name,
                false
            );
          }
        });
      },
      !busy
  ));
  entries.push_back(MakeIdeMenuItem(
      "refresh",
      GetIdeString(runtime.get(), s::common_reload, "Reload"),
      [runtime, tasks, plugin_id, display_name] {
        tasks.Launch([runtime, plugin_id, display_name]() -> Task<void> {
          auto res = co_await runtime->Plugins()->ReloadPluginAsync(plugin_id);
          if (!res.Succeeded()) {
            runtime->Workbench()->SetStatusMessage("Reload failed: " + res.Error().message, true);
          } else {
            runtime->Workbench()->SetStatusMessage("Reloaded " + display_name, false);
          }
        });
      },
      !busy && plugin.enabled
  ));
  entries.push_back(MenuSection{});
  entries.push_back(MakeIdeMenuItem(
      "copy",
      GetIdeString(runtime.get(), s::ext_copy_id, "Copy Extension ID"),
      [runtime, clipboard, plugin_id] {
        CopyTextWithFeedback(runtime, clipboard, plugin_id, "extension ID");
      }
  ));
  if (!plugin.bundled) {
    entries.push_back(MenuSection{});
    entries.push_back(MakeIdeMenuItem(
        "trash",
        GetIdeString(runtime.get(), s::common_remove, "Remove"),
        [dialog, runtime, tasks, plugin] {
          PromptUninstallPlugin(dialog, runtime, tasks, plugin);
        },
        !busy
    ));
  }
  return entries;
}

[[huxerui::composable]]
View ModeOptionRow(std::string title,
                   std::string subtitle,
                   bool selected,
                   bool enabled,
                   std::function<void()> on_select) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_hover = static_cast<bool>(hovered);

  const Color bg = !enabled
                       ? WithAlpha(pal.hover_bg, 0.35F)
                       : (selected ? WithAlpha(theme.colors.primary, dark ? 0.14F : 0.08F)
                                   : (is_hover ? pal.hover_bg : Color::Transparent()));
  const Color border = !enabled
                           ? pal.hairline
                           : (selected ? WithAlpha(theme.colors.primary, dark ? 0.55F : 0.45F) : pal.hairline);
  const Color fg = enabled ? theme.colors.on_surface : WithAlpha(theme.colors.on_surface_variant, 0.50F);
  const Color sub_fg = enabled ? theme.colors.on_surface_variant : WithAlpha(theme.colors.on_surface_variant, 0.42F);

  View radio = Stack {
    selected && enabled
        ? View(Column {}.With(Frame{.width = 7.0F, .height = 7.0F},
                              Background{theme.colors.primary},
                              CornerRadius(3.5F)))
        : View{},
  }.With(
      Frame{.width = 15.0F, .height = 15.0F},
      Align(HorizontalAlignment::Center, VerticalAlignment::Center),
      Border(selected && enabled ? theme.colors.primary : pal.strong_border, 1.5F),
      CornerRadius(7.5F)
  );

  View row = Row {
    std::move(radio),
    Column {
      Text(std::move(title))
          .Style(TextStyle{.font = Font::System(12.0F).WithWeight(FontWeight::Medium), .foreground = fg})
          .LineLimit(1),
      Text(std::move(subtitle))
          .Style(TextStyle{.font = Font::System(11.0F), .foreground = sub_fg})
          .LineLimit(2),
    }.With(Spacing(2.0F), Grow()),
  }.With(
      Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
      Spacing(10.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{bg},
      Border(border, 1.0F),
      CornerRadius(7.0F)
  );

  if (!enabled) {
    return row;
  }
  return std::move(row)
      .With(PointerCursor(PointerCursorKind::Hand))
      .OnClick(std::move(on_select))
      .On<ViewEvents::Hover>([hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          hovered = false;
        }
      });
}

[[huxerui::composable]]
View PluginApprovalModalView(std::shared_ptr<IdeRuntime> runtime,
                             IdePluginInspection inspection,
                             DialogContext dialog_ctx) {
  const PluginManagerSnapshot snap = runtime->Plugins()->ObservableSnapshot();
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto clipboard = TryUseClipboard();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;

  const bool supports_worker = std::find(inspection.supported_modes.begin(), inspection.supported_modes.end(),
                                         PluginExecutionMode::WorkerProcess) != inspection.supported_modes.end();
  const bool supports_in_process = std::find(inspection.supported_modes.begin(), inspection.supported_modes.end(),
                                             PluginExecutionMode::InProcess) != inspection.supported_modes.end();
  const bool worker_usable = supports_worker && snap.worker_available;
  const bool is_upgrade = inspection.already_installed && inspection.installed_digest != inspection.digest;

  const auto chosen_mode = UseState<PluginExecutionMode>(
      worker_usable ? PluginExecutionMode::WorkerProcess : PluginExecutionMode::InProcess);
  const auto error_msg = UseState<std::string>(std::string{});

  const PluginExecutionMode selected_mode = chosen_mode;
  const bool mode_valid = is_upgrade ||
                          (selected_mode == PluginExecutionMode::WorkerProcess ? worker_usable : supports_in_process);
  const bool can_submit = !snap.busy && inspection.verified && mode_valid;

  const std::string full_digest = inspection.bundle_digest.value_or(inspection.digest);
  const std::string version_badge = is_upgrade
                                        ? ("v" + inspection.installed_version + " → v" + inspection.version)
                                        : ("v" + inspection.version);

  std::vector<View> contrib_badges;
  std::set<std::string> seen_labels;
  for (const auto& ext : inspection.extensions) {
    const std::string lbl = FormatExtensionContributionBadge(ext);
    if (seen_labels.insert(lbl).second) {
      contrib_badges.push_back(ExtensionTagBadge(lbl, theme, pal));
    }
  }
  if (inspection.setting_count > 0) {
    contrib_badges.push_back(ExtensionTagBadge(
        std::to_string(inspection.setting_count) + (inspection.setting_count == 1 ? " Setting" : " Settings"),
        theme, pal));
  }

  auto make_meta_row = [&theme, &pal](std::string label, View value_view) -> View {
    return Row {
      Text(std::move(label))
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
          .With(Frame{.width = 86.0F}),
      std::move(value_view),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  };

  namespace s = ::huxerui_ide::strings;
  View modal_card = Column {
    // Modal header
    Row {
      BuildPluginIconTile(inspection.icon, inspection.icon_id, 40.0F, 20.0F, 9.0F, true, IdePluginRuntimeState::Active,
                          false, pal.elevated_bg, theme, pal),
      Column {
        Row {
          Text(is_upgrade
                   ? (UseIdeString(s::common_upgrade, "Upgrade") + " " + inspection.display_name)
                   : (UseIdeString(s::common_install, "Install") + " " + inspection.display_name))
              .Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold),
                               .foreground = theme.colors.on_surface})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis),
          Text(version_badge)
              .Style(TextStyle{.font = Font::Monospace(10.5F).WithWeight(FontWeight::Medium),
                               .foreground = theme.colors.primary})
              .With(Padding(EdgeInsets::Symmetric(6.0F, 1.5F)),
                    Background{WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F)},
                    CornerRadius(4.0F)),
        }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
        Text(inspection.plugin_id)
            .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = pal.muted_text})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
      }.With(Spacing(3.0F), Grow()),
      IdeIconToggle("close", false, UseIdeString(s::common_close, "Close"), [dialog_ctx] { (void)dialog_ctx.Dismiss(); }, 14.0F),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),

    !inspection.description.empty()
        ? View(Text(inspection.description)
                   .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface_variant})
                   .LineLimit(3))
        : View{},

    // Package metadata summary surface
    Column {
      make_meta_row(
          "Target",
          Text(inspection.target.empty() ? "unknown" : inspection.target)
              .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.on_surface})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Grow())
      ),
      make_meta_row(
          "SHA-256",
          Row {
            Text(ShortDigest(full_digest, 24))
                .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.on_surface})
                .LineLimit(1)
                .With(Tooltip(full_digest), Grow()),
            IdeIconToggle("copy", false, UseIdeString(s::common_copy, "Copy"),
                          [runtime, clipboard, full_digest] {
                            CopyTextWithFeedback(runtime, clipboard, full_digest, "SHA-256 digest");
                          },
                          12.5F),
          }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center), Grow())
      ),
      !contrib_badges.empty()
          ? make_meta_row(UseIdeString(s::ext_approve_capabilities, "Capabilities"),
                          Flow(std::move(contrib_badges)).With(Spacing(5.0F), Grow()))
          : View{},
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 10.0F)),
        Spacing(7.0F),
        CrossAlign(CrossAxisAlignment::Stretch),
        Background{pal.chrome_bg},
        Border(pal.hairline, 1.0F),
        CornerRadius(8.0F)
    ),

    // Execution isolation mode selector (fresh install only)
    !is_upgrade
        ? View(Column {
            Text(UseIdeString(s::ext_execution_mode, "Execution Mode"))
                .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.on_surface_variant}),
            ModeOptionRow(
                UseIdeString(s::ext_mode_worker, "Worker Process (Isolated)"),
                worker_usable
                    ? "Runs isolated in hpk-worker — crash-safe and supports hot reload."
                    : (supports_worker ? "Unavailable: hpk-worker executable not found beside host."
                                       : "Not supported by this plugin package."),
                selected_mode == PluginExecutionMode::WorkerProcess,
                worker_usable,
                [chosen_mode] { chosen_mode = PluginExecutionMode::WorkerProcess; }
            ).Key("mode-worker"),
            ModeOptionRow(
                UseIdeString(s::ext_mode_inprocess, "In-Process"),
                supports_in_process
                    ? "Loads directly inside the host process (requires matching SDK ABI)."
                    : "Not supported by this plugin package.",
                selected_mode == PluginExecutionMode::InProcess,
                supports_in_process,
                [chosen_mode] { chosen_mode = PluginExecutionMode::InProcess; }
            ).Key("mode-inproc"),
          }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View{},

    // Verification or runtime install error banner
    (!inspection.verified || !static_cast<std::string>(error_msg).empty())
        ? View(Column {
            Text(!static_cast<std::string>(error_msg).empty()
                     ? static_cast<std::string>(error_msg)
                     : (inspection.verification_message.empty() ? "Package verification failed."
                                                                : inspection.verification_message))
                .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.git_deleted}),
          }.With(
              Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
              Background{WithAlpha(pal.git_deleted, dark ? 0.14F : 0.08F)},
              Border(WithAlpha(pal.git_deleted, dark ? 0.35F : 0.25F), 1.0F),
              CornerRadius(6.0F)
          ))
        : View{},

    // Footer buttons
    Row {
      Spacer(),
      ExtActionButton(
          UseIdeString(s::common_cancel, "Cancel"),
          {},
          ExtButtonTone::Secondary,
          !snap.busy,
          {},
          [dialog_ctx] { (void)dialog_ctx.Dismiss(); }
      ).Key("approval-cancel"),
      ExtActionButton(
          snap.busy
              ? (is_upgrade ? UseIdeString(s::ext_upgrading, "Upgrading...")
                            : UseIdeString(s::ext_installing, "Installing..."))
              : (is_upgrade ? UseIdeString(s::common_upgrade, "Upgrade")
                            : UseIdeString(s::common_install, "Install")),
          is_upgrade ? "refresh" : "extensions",
          ExtButtonTone::Primary,
          can_submit,
          {},
          [runtime, tasks, inspection, is_upgrade, selected_mode, dialog_ctx, error_msg] {
            error_msg = std::string{};
            tasks.Launch([runtime, inspection, is_upgrade, selected_mode, dialog_ctx, error_msg]() -> Task<void> {
              if (is_upgrade) {
                auto res = co_await runtime->Plugins()->UpgradePackageAsync(inspection);
                if (res.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage(
                      res.Value() ? ("Upgraded " + inspection.display_name)
                                  : ("Upgrade staged for " + inspection.display_name + " (restart required)"),
                      false
                  );
                  (void)dialog_ctx.Dismiss();
                  runtime->OpenExtensionTab(inspection.plugin_id);
                } else {
                  error_msg = res.Error().message;
                  runtime->Workbench()->SetStatusMessage("Upgrade failed: " + res.Error().message, true);
                }
              } else {
                auto res = co_await runtime->Plugins()->InstallPackageAsync(inspection, selected_mode);
                if (res.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage("Installed " + inspection.display_name, false);
                  (void)dialog_ctx.Dismiss();
                  runtime->OpenExtensionTab(inspection.plugin_id);
                } else {
                  error_msg = res.Error().message;
                  runtime->Workbench()->SetStatusMessage("Install failed: " + res.Error().message, true);
                }
              }
            });
          }
      ).Key("approval-confirm"),
    }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(
      Frame{.width = 456.0F, .max_width = 480.0F},
      Padding(20.0F),
      Spacing(14.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 14.0F : 10.0F),
      Shadow{Color::Rgb(0, 0, 0, dark ? 0.56F : 0.22F), {0.0F, 12.0F}, 32.0F, 0.0F}
  );

  return modal_card;
}

[[huxerui::composable]]
View ExtensionListRow(std::shared_ptr<IdeRuntime> runtime,
                      IdePluginRecord plugin,
                      bool selected,
                      bool busy) {
  const auto hovered = UseState(false);
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto dialog = UseDialog();
  const auto clipboard = TryUseClipboard();
  const auto trailing_anchor = UseViewHandle();

  const bool is_hover = static_cast<bool>(hovered);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const std::string plugin_id = plugin.id;

  const Color row_bg = selected ? pal.active_bg : (is_hover ? pal.hover_bg : Color::Transparent());
  const Color dot_ring = pal.sidebar_bg;
  const Color title_fg = !plugin.enabled
                             ? pal.muted_text
                             : (selected && is_m3 ? theme.colors.on_secondary_container : theme.colors.on_surface);
  const Color desc_fg = !plugin.enabled
                            ? WithAlpha(pal.muted_text, 0.78F)
                            : theme.colors.on_surface_variant;

  namespace s = ::huxerui_ide::strings;
  const std::string mode_label =
      plugin.mode == PluginExecutionMode::WorkerProcess
          ? UseIdeString(s::ext_badge_worker, "Worker")
          : UseIdeString(s::ext_badge_inprocess, "In-Process");
  std::string status_tip = mode_label + " · " + RuntimeStateLabel(runtime.get(), plugin.enabled, plugin.runtime_state, plugin.worker_pid);
  if (!plugin.last_error.empty()) {
    status_tip += "\n" + plugin.last_error;
  }

  // Right-side trailing slot: quiet version/badge at rest, crisp borderless micro-icons on hover.
  // Anchor the menu on the permanently mounted `trailing_slot` wrapper so hover-leave when the
  // menu overlay opens never unmounts the anchor and prematurely dismisses the menu.
  View trailing;
  if (is_hover) {
    View settings_btn = plugin.setting_count > 0
                            ? IdeIconToggle(
                                  "settings",
                                  false,
                                  UseIdeString(s::common_settings, "Settings"),
                                  [runtime, plugin_id] { runtime->OpenExtensionTab(plugin_id); },
                                  13.0F
                              )
                            : View{};
    View more_btn = IdeIconToggle(
        "ellipsis",
        false,
        UseIdeString(s::tab_more_actions, "More Actions"),
        [menu, trailing_anchor, runtime, tasks, dialog, clipboard, plugin, busy] {
          menu.Show(
              trailing_anchor,
              BuildPluginContextMenu(runtime, tasks, dialog, clipboard, plugin, busy),
              MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, AnchorAlignment::End}}
          );
        },
        13.5F
    );
    trailing = Row {
      std::move(settings_btn),
      std::move(more_btn),
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  } else if (!plugin.enabled) {
    trailing = Text(UseIdeString(s::common_disabled, "Disabled"))
                   .Style(TextStyle{.font = Font::System(9.5F).WithWeight(FontWeight::Medium),
                                    .foreground = pal.muted_text})
                   .LineLimit(1)
                   .With(Padding(EdgeInsets::Symmetric(5.0F, 1.5F)),
                         Background{pal.hover_bg},
                         CornerRadius(4.0F));
  } else if (plugin.runtime_state == IdePluginRuntimeState::Faulted) {
    const auto warn_icon = ResolveIdeIcon("warning", 13.0F);
    trailing = warn_icon ? View(Image(*warn_icon)
                                    .Tint(pal.git_deleted)
                                    .With(Frame{.width = 13.0F, .height = 13.0F}, Tooltip(status_tip)))
                         : View{};
  } else {
    trailing = Text(plugin.version)
                   .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
                   .LineLimit(1);
  }

  View trailing_slot = Row {
    std::move(trailing),
  }.With(
      trailing_anchor,
      Frame{.height = is_m3 ? 24.0F : 22.0F},
      CrossAlign(CrossAxisAlignment::Center)
  );

  const std::string subtitle = !plugin.description.empty() ? plugin.description : plugin.id;

  return Row {
    BuildPluginIconTile(plugin.icon, plugin.icon_id, 30.0F, 15.5F, 7.0F, plugin.enabled, plugin.runtime_state, true,
                        dot_ring, theme, pal)
        .With(Tooltip(status_tip)),
    Column {
      Row {
        Text(plugin.display_name)
            .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold), .foreground = title_fg})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis)
            .With(Grow()),
        std::move(trailing_slot),
      }.With(Frame{.height = is_m3 ? 24.0F : 22.0F}, Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
      Text(subtitle)
          .Style(TextStyle{.font = plugin.description.empty() ? Font::Monospace(10.5F) : Font::System(11.0F),
                           .foreground = desc_fg})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis),
    }.With(Spacing(2.0F), Grow(), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 7.0F)),
      Spacing(9.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{row_bg},
      CornerRadius(6.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick([runtime, plugin_id] { runtime->OpenExtensionTab(plugin_id); })
      .On<ViewEvents::ContextMenuRequested>([menu, runtime, tasks, dialog, clipboard, plugin, busy](Point pt) {
        menu.ShowAt(pt, BuildPluginContextMenu(runtime, tasks, dialog, clipboard, plugin, busy));
      })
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
View ExtensionsPanelView(std::shared_ptr<IdeRuntime> runtime) {
  const auto plugins = runtime->Plugins();
  const PluginManagerSnapshot snap = plugins->ObservableSnapshot();
  const std::string active_doc_uri = runtime->Documents()->ObservableActiveUri();
  const auto query = UseState(TextEditingValue{});
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto menu = UseMenu();
  const auto dialog = UseDialog();
  const auto add_anchor = UseViewHandle();
  const auto empty_add_anchor = UseViewHandle();

  std::shared_ptr<FilePicker> picker;
  try {
    picker = UseService<FilePicker>();
  } catch (...) {
  }

  namespace s = ::huxerui_ide::strings;
  if (!snap.supported) {
    const auto blocks_icon = ResolveIdeIcon("extensions", 24.0F);
    return Column {
      Spacer(),
      blocks_icon ? View(Image(*blocks_icon).Tint(pal.muted_text).With(Frame{.width = 24.0F, .height = 24.0F})) : View{},
      Text(UseIdeString(s::ext_unavailable_title, "Extensions Unavailable"))
          .Style(TextStyle{.font = Font::System(13.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(UseIdeString(s::ext_unavailable_desc,
                        "Build with HUXERUI_IDE_ENABLE_PLUGINKIT=ON to load external Lib-PluginKit packages."))
          .Align(TextAlign::Center)
          .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant}),
      Spacer(),
    }.With(Grow(), Padding(16.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  const bool can_pick_dir = picker && picker->CanOpenDirectories();
  const bool can_pick_file = picker && picker->CanOpenFiles();
  const bool actions_ready = snap.ready && !snap.busy;

  auto inspect_from_picker = [runtime, picker, tasks, dialog](bool bundle) {
    if (!picker) {
      return;
    }
    tasks.Launch([runtime, picker, dialog, bundle]() -> Task<void> {
      std::optional<FileReference> selected;
      if (bundle) {
        selected = co_await picker->OpenFileAsync(FilePickerFilter{
            .name = "HuxerUI Plugin Bundles",
            .extensions = {"hpk"},
        });
      } else {
        selected = co_await picker->OpenDirectoryAsync(false);
      }
      if (!selected) {
        co_return;
      }
      auto inspected = co_await runtime->Plugins()->InspectFileReferenceAsync(std::move(*selected));
      if (inspected.Succeeded()) {
        IdePluginInspection insp = std::move(inspected).Value();
        dialog.Show(
            [runtime, insp](DialogContext ctx) -> View {
              return PluginApprovalModalView(runtime, insp, ctx);
            },
            DialogOptions{.dismiss_on_outside_press = true, .dismiss_on_cancel = true}
        );
      } else {
        runtime->Workbench()->SetStatusMessage("Plugin inspection failed: " + inspected.Error().message, true);
      }
    });
  };

  auto show_install_menu = [runtime, menu, inspect_from_picker, actions_ready, can_pick_file, can_pick_dir](
                               const ViewHandle& anchor,
                               AnchorAlignment alignment) {
    namespace s = ::huxerui_ide::strings;
    std::vector<MenuEntry> entries;
    entries.push_back(MakeIdeMenuItem(
        "file_plus",
        GetIdeString(runtime.get(), s::ext_install_from_hpk, "Install from .hpk Package..."),
        [inspect_from_picker] { inspect_from_picker(true); },
        actions_ready && can_pick_file
    ));
    entries.push_back(MakeIdeMenuItem(
        "folder_plus",
        GetIdeString(runtime.get(), s::ext_install_from_folder, "Install from Folder..."),
        [inspect_from_picker] { inspect_from_picker(false); },
        actions_ready && can_pick_dir
    ));
    menu.Show(anchor, std::move(entries),
              MenuOptions{.placement = AnchorPlacement{AnchorSide::Below, alignment}});
  };

  const std::string filter_lower = ToLowerAscii(query->text);
  std::vector<View> installed_rows;
  std::vector<View> builtin_rows;
  for (const auto& rec : snap.plugins) {
    if (!filter_lower.empty()) {
      const bool match = ToLowerAscii(rec.id).find(filter_lower) != std::string::npos ||
                         ToLowerAscii(rec.display_name).find(filter_lower) != std::string::npos ||
                         ToLowerAscii(rec.description).find(filter_lower) != std::string::npos;
      if (!match) {
        continue;
      }
    }
    const bool selected = (active_doc_uri == ("extension://" + rec.id));
    View row = ExtensionListRow(runtime, rec, selected, snap.busy).Key("ext-row-" + rec.id);
    if (rec.bundled) {
      builtin_rows.push_back(std::move(row));
    } else {
      installed_rows.push_back(std::move(row));
    }
  }

  const auto search_icon = ResolveIdeIcon("search", 13.0F);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  TextField filter_field = TextField(query)
                               .Placeholder(UseIdeString(s::ext_filter_placeholder, "Filter extensions..."))
                               .OnChanged([query](const TextEditingValue& v) { query = v; });
  if (search_icon) {
    filter_field = std::move(filter_field).LeadingIcon(*search_icon);
  }

  View filter_input = std::move(filter_field)
                          .With(Frame{.height = 26.0F}, Grow())
                          .Key("extensions-filter-input");
  if (is_m3) {
    TextFieldStyle m3_filter = UseEnvironment<TextFieldStyle>();
    m3_filter.variant = TextFieldVariant::Outlined;
    m3_filter.outlined.background = pal.input_bg;
    m3_filter.outlined.border = Color::Transparent();
    m3_filter.outlined.hovered_border = WithAlpha(theme.colors.outline, 0.36F);
    m3_filter.outlined.focused_border = theme.colors.primary;
    m3_filter.outlined.corner_radii = CornerRadii{13.0F};
    m3_filter.outlined.minimum_height = 26.0F;
    m3_filter.padding = EdgeInsets::Symmetric(10.0F, 3.0F);
    ThemeDefinition tdef;
    tdef.Set(std::move(m3_filter));
    filter_input = Theme(std::move(tdef), std::move(filter_input));
  } else if (is_flat) {
    TextFieldStyle flat_filter = UseEnvironment<TextFieldStyle>();
    flat_filter.outlined.corner_radii = CornerRadii{4.0F};
    flat_filter.standard.corner_radii = CornerRadii{4.0F};
    ThemeDefinition tdef;
    tdef.Set(std::move(flat_filter));
    filter_input = Theme(std::move(tdef), std::move(filter_input));
  }

  const std::string install_tip = UseIdeString(s::ext_install_tooltip, "Install Extension...");
  View top_bar = Row {
    std::move(filter_input),
    IdeIconToggle(
        "plus",
        false,
        install_tip,
        [show_install_menu, add_anchor] { show_install_menu(add_anchor, AnchorAlignment::End); },
        14.0F
    ).With(add_anchor).Key("ext-install-menu"),
    IdeIconToggle(
        "refresh",
        false,
        UseIdeString(s::ext_refresh_tooltip, "Refresh Extensions"),
        [plugins] { plugins->RefreshSnapshot(); },
        13.5F
    ).Key("ext-refresh"),
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center)
  );

  const auto blocks_icon = ResolveIdeIcon("extensions", 24.0F);
  View body;
  if (installed_rows.empty() && builtin_rows.empty()) {
    body = Column {
      Spacer(),
      blocks_icon ? View(Image(*blocks_icon).Tint(pal.muted_text).With(Frame{.width = 24.0F, .height = 24.0F}))
                  : View{},
      Text(snap.plugins.empty() ? UseIdeString(s::ext_empty_title, "No Extensions Installed")
                                : UseIdeString(s::ext_no_matches, "No extensions match your filter."))
          .Style(TextStyle{.font = Font::System(12.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      snap.plugins.empty()
          ? View(Text(UseIdeString(s::ext_empty_desc,
                                   "Install a local plugin folder or .hpk package to extend project systems, languages, or debuggers."))
                     .Align(TextAlign::Center)
                     .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant}))
          : View{},
      snap.plugins.empty() && (can_pick_file || can_pick_dir)
          ? ExtActionButton(
                install_tip,
                "plus",
                ExtButtonTone::Secondary,
                actions_ready,
                install_tip,
                [show_install_menu, empty_add_anchor] {
                  show_install_menu(empty_add_anchor, AnchorAlignment::Center);
                }
            ).With(empty_add_anchor)
          : View{},
      Spacer(),
    }.With(Grow(), Padding(18.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  } else {
    auto make_section = [&pal](std::string title, std::vector<View> section_rows) -> View {
      const std::size_t count = section_rows.size();
      View hdr = Row {
        Text(std::move(title))
            .Style(TextStyle{.font = Font::System(10.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = pal.muted_text})
            .With(Grow()),
        Text(std::to_string(count))
            .Style(TextStyle{.font = Font::Monospace(10.0F), .foreground = pal.muted_text})
            .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)),
                  Background{pal.hover_bg},
                  CornerRadius(7.0F)),
      }.With(
          Padding(EdgeInsets{.top = 6.0F, .right = 12.0F, .bottom = 2.0F, .left = 12.0F}),
          CrossAlign(CrossAxisAlignment::Center)
      );
      return Column {
        std::move(hdr),
        Column(std::move(section_rows))
            .With(Padding(EdgeInsets::Symmetric(6.0F, 4.0F)),
                  Spacing(2.0F),
                  CrossAlign(CrossAxisAlignment::Stretch)),
      }.With(CrossAlign(CrossAxisAlignment::Stretch));
    };

    std::vector<View> sections;
    if (!installed_rows.empty()) {
      sections.push_back(make_section(UseIdeString(s::ext_installed_header, "INSTALLED"), std::move(installed_rows)));
    }
    if (!builtin_rows.empty()) {
      sections.push_back(make_section(UseIdeString(s::ext_builtin_header, "BUILT-IN"), std::move(builtin_rows)));
    }

    body = ScrollView {
      Column(std::move(sections)).With(CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Grow(), ScrollBar());
  }

  View busy_footer;
  if (snap.busy) {
    ThemeDefinition spinner_theme;
    spinner_theme.Set(ProgressCircleStyle{
        .size = 11.0F,
        .stroke_width = 1.6F,
        .track_color = Color::Transparent(),
        .indeterminate_track_color = Color::Transparent(),
        .indicator_color = theme.colors.primary,
        .animation_duration = 0.85,
    });
    busy_footer = Column {
      Divider(),
      Row {
        Theme(std::move(spinner_theme), ProgressCircle()),
        Text(snap.status_message.empty() ? "Updating extensions..." : snap.status_message)
            .Style(TextStyle{.font = Font::System(11.0F), .foreground = pal.muted_text})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis)
            .With(Grow()),
      }.With(
          Padding(EdgeInsets::Symmetric(10.0F, 6.0F)),
          Spacing(7.0F),
          CrossAlign(CrossAxisAlignment::Center)
      ),
    }.With(CrossAlign(CrossAxisAlignment::Stretch));
  }

  return Column {
    std::move(top_bar),
    Divider(),
    std::move(body),
    std::move(busy_footer),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
}

[[huxerui::composable]]
View ExtensionDetailDocumentView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  const auto plugins = runtime->Plugins();
  const auto settings = runtime->Settings();
  const PluginManagerSnapshot snap = plugins->ObservableSnapshot();
  const std::uint64_t settings_rev = settings->ObservableRevision();
  (void)settings_rev;

  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const auto dialog = UseDialog();
  const auto clipboard = TryUseClipboard();

  const std::string plugin_id = ParseExtensionUriPluginId(uri);
  const IdePluginRecord* found = nullptr;
  for (const auto& rec : snap.plugins) {
    if (rec.id == plugin_id) {
      found = &rec;
      break;
    }
  }

  namespace s = ::huxerui_ide::strings;
  if (!found) {
    const auto blocks_icon = ResolveIdeIcon("extensions", 28.0F);
    return Column {
      Spacer(),
      blocks_icon ? View(Image(*blocks_icon).Tint(pal.muted_text).With(Frame{.width = 28.0F, .height = 28.0F}))
                  : View{},
      Text(UseIdeString(s::ext_not_installed_title, "Extension Not Installed"))
          .Style(TextStyle{.font = Font::System(15.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(plugin_id.empty() ? uri : plugin_id)
          .Style(TextStyle{.font = Font::Monospace(12.0F), .foreground = pal.muted_text}),
      ExtActionButton(
          UseIdeString(s::cmd_close_tab, "Close Tab"),
          "close",
          ExtButtonTone::Secondary,
          true,
          {},
          [runtime, uri] { (void)runtime->Documents()->Close(uri); }
      ),
      Spacer(),
    }.With(Grow(), Padding(24.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg});
  }

  const IdePluginRecord plugin = *found;
  const Color status_dot_color = RuntimeStateColor(plugin.enabled, plugin.runtime_state, theme, pal);
  const std::string status_label = RuntimeStateLabel(runtime.get(), plugin.enabled, plugin.runtime_state, plugin.worker_pid);
  const std::string mode_label =
      plugin.mode == PluginExecutionMode::WorkerProcess
          ? UseIdeString(s::ext_mode_worker, "Worker Process (Isolated)")
          : UseIdeString(s::ext_mode_inprocess, "In-Process");

  // Collect inline settings contributed by this plugin.
  std::vector<SettingDescriptor> plugin_settings;
  std::size_t modified_settings_count = 0;
  for (auto& desc : settings->AllDescriptors()) {
    if (desc.plugin_id == plugin.id) {
      if (settings->IsModified(desc.id)) {
        ++modified_settings_count;
      }
      plugin_settings.push_back(std::move(desc));
    }
  }
  std::sort(plugin_settings.begin(), plugin_settings.end(),
            [](const SettingDescriptor& a, const SettingDescriptor& b) {
              if (a.order != b.order) return a.order < b.order;
              return a.title < b.title;
            });

  std::vector<View> contrib_badges;
  for (const auto& ext : plugin.extensions) {
    contrib_badges.push_back(ExtensionTagBadge(FormatExtensionContributionBadge(ext), theme, pal));
  }

  auto make_kv_row = [&theme, &pal](std::string label, View value_view) -> View {
    return Row {
      Text(std::move(label))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
          .With(Frame{.width = 128.0F}),
      std::move(value_view),
    }.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center));
  };

  const auto copy_icon = ResolveIdeIcon("copy", 11.5F);
  const auto warn_icon = ResolveIdeIcon("warning", 14.0F);
  const bool next_enabled = !plugin.enabled;

  // Build Hero Header
  View hero = Row {
    BuildPluginIconTile(plugin.icon, plugin.icon_id, 48.0F, 24.0F, 11.0F, plugin.enabled, plugin.runtime_state, true,
                        pal.editor_bg, theme, pal),
    Column {
      Row {
        Text(plugin.display_name)
            .Style(TextStyle{.font = Font::System(18.0F).WithWeight(FontWeight::SemiBold),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis),
        Text("v" + plugin.version)
            .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface_variant})
            .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)),
                  Background{pal.hover_bg},
                  Border(pal.hairline, 1.0F),
                  CornerRadius(5.0F)),
        plugin.bundled
            ? View(Text(UseIdeString(s::ext_badge_builtin, "Built-in"))
                       .Style(TextStyle{.font = Font::System(10.5F).WithWeight(FontWeight::Medium),
                                        .foreground = theme.colors.primary})
                       .With(Padding(EdgeInsets::Symmetric(7.0F, 2.0F)),
                             Background{WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F)},
                             Border(WithAlpha(theme.colors.primary, dark ? 0.32F : 0.22F), 1.0F),
                             CornerRadius(5.0F)))
            : View{},
        Row {
          Column {}.With(
              Frame{.width = 7.0F, .height = 7.0F},
              Background{status_dot_color},
              CornerRadius(3.5F)
          ),
          Text(status_label)
              .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium),
                               .foreground = theme.colors.on_surface_variant})
              .LineLimit(1),
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 2.5F)),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background{pal.chrome_bg},
            Border(pal.hairline, 1.0F),
            CornerRadius(10.0F)
        ),
      }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),

      // Clickable copyable plugin ID line
      Row {
        Text(plugin.id)
            .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = pal.muted_text})
            .LineLimit(1),
        copy_icon ? View(Image(*copy_icon).Tint(pal.muted_text).With(Frame{.width = 11.5F, .height = 11.5F})) : View{},
      }.With(
          Spacing(5.0F),
          CrossAlign(CrossAxisAlignment::Center),
          PointerCursor(PointerCursorKind::Hand),
          Tooltip(UseIdeString(s::ext_copy_id, "Copy Extension ID"))
      ).OnClick([runtime, clipboard, pid = plugin.id] {
        CopyTextWithFeedback(runtime, clipboard, pid, "extension ID");
      }),

      !plugin.description.empty()
          ? View(Text(plugin.description)
                     .Style(TextStyle{.font = Font::System(12.5F), .foreground = theme.colors.on_surface_variant})
                     .LineLimit(4)
                     .With(Padding(EdgeInsets{.top = 3.0F})))
          : View{},

      // Spacious primary action bar
      Row {
        ExtActionButton(
            plugin.enabled ? UseIdeString(s::ext_disable, "Disable") : UseIdeString(s::ext_enable, "Enable"),
            plugin.enabled ? "pause" : "play",
            plugin.enabled ? ExtButtonTone::Secondary : ExtButtonTone::Primary,
            !snap.busy,
            {},
            [runtime, tasks, pid = plugin.id, dname = plugin.display_name, next_enabled] {
              tasks.Launch([runtime, pid, dname, next_enabled]() -> Task<void> {
                auto res = co_await runtime->Plugins()->SetPluginEnabledAsync(pid, next_enabled);
                if (!res.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage("Toggle failed: " + res.Error().message, true);
                } else {
                  runtime->Workbench()->SetStatusMessage((next_enabled ? "Enabled " : "Disabled ") + dname, false);
                }
              });
            }
        ).Key("ext-detail-toggle"),
        plugin.enabled
            ? ExtActionButton(
                  UseIdeString(s::common_reload, "Reload"),
                  "refresh",
                  ExtButtonTone::Secondary,
                  !snap.busy,
                  {},
                  [runtime, tasks, pid = plugin.id, dname = plugin.display_name] {
                    tasks.Launch([runtime, pid, dname]() -> Task<void> {
                      auto res = co_await runtime->Plugins()->ReloadPluginAsync(pid);
                      if (!res.Succeeded()) {
                        runtime->Workbench()->SetStatusMessage("Reload failed: " + res.Error().message, true);
                      } else {
                        runtime->Workbench()->SetStatusMessage("Reloaded " + dname, false);
                      }
                    });
                  }
              ).Key("ext-detail-reload")
            : View{},
        !plugin.bundled
            ? ExtActionButton(
                  UseIdeString(s::common_remove, "Remove"),
                  "trash",
                  ExtButtonTone::Danger,
                  !snap.busy,
                  {},
                  [dialog, runtime, tasks, plugin] {
                    PromptUninstallPlugin(dialog, runtime, tasks, plugin);
                  }
              ).Key("ext-detail-uninstall")
            : View{},
      }.With(Padding(EdgeInsets{.top = 8.0F}), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(Spacing(4.0F), Grow(), CrossAlign(CrossAxisAlignment::Start)),
  }.With(Spacing(16.0F), CrossAlign(CrossAxisAlignment::Start));

  // Optional status banners (pending restart / runtime fault)
  View restart_banner;
  if (plugin.restart_required || plugin.has_pending_upgrade) {
    restart_banner = Row {
      warn_icon ? View(Image(*warn_icon).Tint(pal.git_warning).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
      Text(UseIdeString(s::ext_pending_restart,
                        "Restart the host application to finish applying the staged update for this extension."))
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.git_warning})
          .With(Grow()),
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(pal.git_warning, dark ? 0.14F : 0.08F)},
        Border(WithAlpha(pal.git_warning, dark ? 0.36F : 0.26F), 1.0F),
        CornerRadius(7.0F)
    );
  }

  View error_banner;
  if (!plugin.last_error.empty()) {
    error_banner = Row {
      warn_icon ? View(Image(*warn_icon).Tint(pal.git_deleted).With(Frame{.width = 14.0F, .height = 14.0F})) : View{},
      Text(plugin.last_error)
          .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.git_deleted})
          .With(Grow()),
      IdeIconToggle("copy", false, "Copy Error Message",
                    [runtime, clipboard, err = plugin.last_error] {
                      CopyTextWithFeedback(runtime, clipboard, err, "error message");
                    },
                    13.0F),
    }.With(
        Padding(EdgeInsets::Symmetric(12.0F, 9.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(pal.git_deleted, dark ? 0.15F : 0.08F)},
        Border(WithAlpha(pal.git_deleted, dark ? 0.38F : 0.26F), 1.0F),
        CornerRadius(7.0F)
    );
  }

  // Runtime & Package Overview Card
  View overview_card = Column {
    make_kv_row(
        UseIdeString(s::ext_execution_mode, "Execution Mode"),
        Text(plugin.worker_pid ? (mode_label + " · PID " + std::to_string(*plugin.worker_pid)) : mode_label)
            .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .With(Grow())
    ),
    make_kv_row(
        "SHA-256",
        Row {
          Text(plugin.digest.empty() ? "—" : plugin.digest)
              .Style(TextStyle{.font = Font::Monospace(11.0F), .foreground = theme.colors.on_surface_variant})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Tooltip(plugin.digest), Grow()),
          !plugin.digest.empty()
              ? IdeIconToggle("copy", false, UseIdeString(s::common_copy, "Copy"),
                              [runtime, clipboard, digest = plugin.digest] {
                                CopyTextWithFeedback(runtime, clipboard, digest, "SHA-256 digest");
                              },
                              12.5F)
              : View{},
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center), Grow())
    ),
    !contrib_badges.empty()
        ? make_kv_row(UseIdeString(s::ext_approve_capabilities, "Capabilities"),
                      Flow(std::move(contrib_badges)).With(Spacing(6.0F), Grow()))
        : View{},
  }.With(
      Padding(EdgeInsets::Symmetric(16.0F, 13.0F)),
      Spacing(9.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.chrome_bg},
      Border(pal.hairline, 1.0F),
      CornerRadius(8.0F)
  );

  // Inline Settings Section (reusing SettingsDocumentView's SettingDescriptorRowView)
  View settings_section;
  if (!plugin_settings.empty()) {
    std::vector<View> setting_rows;
    setting_rows.reserve(plugin_settings.size());
    for (const auto& desc : plugin_settings) {
      setting_rows.push_back(SettingDescriptorRowView(settings, desc, false).Key("ext-set-" + desc.id));
    }

    settings_section = Column {
      Row {
        Column {
          Row {
            Text(UseIdeString(s::common_settings, "Settings"))
                .Style(TextStyle{.font = Font::System(14.0F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.on_surface}),
            Text(std::to_string(plugin_settings.size()))
                .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                .With(Padding(EdgeInsets::Symmetric(6.0F, 1.0F)),
                      Background{pal.hover_bg},
                      CornerRadius(7.0F)),
          }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
          Text(UseIdeString(s::ext_settings_hint,
                            "Changes save automatically. Reload the extension to apply immediately."))
              .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.muted_text})
              .LineLimit(2),
        }.With(Spacing(3.0F), Grow()),
        modified_settings_count > 0
            ? ExtActionButton(
                  UseIdeString(s::settings_reset_all, "Reset All"),
                  "rotate_ccw",
                  ExtButtonTone::Secondary,
                  true,
                  UseIdeString(s::settings_reset_all_tooltip, "Reset All Modified Settings"),
                  [settings, plugin_settings] {
                    for (const auto& d : plugin_settings) {
                      (void)settings->Reset(d.id);
                    }
                  }
              )
            : View{},
      }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      Column(std::move(setting_rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)),
    }.With(Padding(EdgeInsets{.top = 6.0F}), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }

  return ScrollView(
             Column {
               Column {
                 std::move(hero),
                 std::move(restart_banner),
                 std::move(error_banner),
                 Divider(),
                 std::move(overview_card),
                 std::move(settings_section),
               }.With(
                   Frame{.max_width = 780.0F},
                   Padding(EdgeInsets::Symmetric(28.0F, 24.0F)),
                   Spacing(16.0F),
                   CrossAlign(CrossAxisAlignment::Stretch)
               ),
             }.With(CrossAlign(CrossAxisAlignment::Start))
         )
      .With(Grow(), ScrollBar(), Background{pal.editor_bg})
      .Key("ext-detail-" + plugin.id);
}

} // namespace huxerui::ide::ui
