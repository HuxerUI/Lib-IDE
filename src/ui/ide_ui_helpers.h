#pragma once

/// @file
/// @brief Shared UI helpers for clipboard copy, workspace-relative paths, and icon-decorated MenuItems.

#include "core/runtime_internal.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"

#include <huxerui/huxerui.h>
#include <huxerui/ide/app.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace huxerui::ide::ui {

namespace detail_helpers {

inline Task<void> AwaitClipboardWriteAsync(std::shared_ptr<IdeRuntime> runtime, Task<bool> write_task,
    std::string feedback_label) {
  bool ok = false;
  try {
    ok = co_await std::move(write_task);
  } catch (...) {
    ok = false;
  }
  if (runtime) {
    runtime->Workbench()->SetStatusMessage(
        ok ? ("Copied " + feedback_label) : "Clipboard unavailable",
        !ok
    );
  }
}

} // namespace detail_helpers

/// Returns the local path for a `file://` URI, or the raw URI string otherwise.
inline std::string DisplayPathForUri(std::string_view uri) {
  if (const auto local = UriToLocalPath(uri)) {
    return *local;
  }
  return std::string(uri);
}

/// Computes a workspace-relative path for `uri` when nested under the active workspace folder,
/// falling back to `DisplayPathForUri(uri)` otherwise.
inline std::string RelativePathForUri(const std::shared_ptr<IdeRuntime>& runtime, std::string_view uri) {
  if (runtime) {
    const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
    const std::string norm_uri = NormalizeUri(uri);
    if (!ws.active_folder_uri.empty() && norm_uri.starts_with(ws.active_folder_uri)) {
      std::string_view rel(norm_uri.data() + ws.active_folder_uri.size(),
          norm_uri.size() - ws.active_folder_uri.size());
      while (!rel.empty() && rel.front() == '/') {
        rel.remove_prefix(1);
      }
      if (!rel.empty()) {
        return std::string(rel);
      }
    }
  }
  return DisplayPathForUri(uri);
}

/// Copies UTF-8 text to the system clipboard (sync on desktop/mobile, async TransferItem on Web)
/// and posts subtle status feedback.
inline void CopyTextWithFeedback(const std::shared_ptr<IdeRuntime>& runtime,
    const std::shared_ptr<Clipboard>& clipboard, std::string_view text, std::string_view feedback_label) {
  if (clipboard && clipboard->SupportsSynchronousText()) {
    bool ok = false;
    try {
      ok = clipboard->WriteText(text);
    } catch (...) {
      ok = false;
    }
    if (runtime) {
      runtime->Workbench()->SetStatusMessage(
          ok ? ("Copied " + std::string(feedback_label)) : "Clipboard unavailable",
          !ok
      );
    }
    return;
  }

  if (clipboard && runtime) {
    if (const auto scope = detail::RuntimeInternal::AppTaskScope(*runtime)) {
      try {
        // Start WriteItemAsync directly inside the user action so Web preserves transient activation.
        Task<bool> write_task = clipboard->WriteItemAsync(TransferItem{.text = std::string(text)});
        scope->Launch(
            detail_helpers::AwaitClipboardWriteAsync(runtime, std::move(write_task), std::string(feedback_label))
        );
        return;
      } catch (...) {
      }
    }
  }

  if (runtime) {
    runtime->Workbench()->SetStatusMessage("Clipboard unavailable", true);
  }
}

/// Safely acquires the shared system Clipboard handle (returns nullptr in headless test contexts if unavailable).
inline std::shared_ptr<Clipboard> TryUseClipboard() {
  try {
    return UseApplication().Clipboard();
  } catch (...) {
    return nullptr;
  }
}

/// Safely acquires the live ApplicationHandle (returns nullopt in headless contexts without an active runtime).
inline std::optional<ApplicationHandle> TryUseApplication() {
  try {
    return UseApplication();
  } catch (...) {
    return std::nullopt;
  }
}

/// Reports whether the active host supports revealing local files/folders in the OS file manager.
inline bool CanRevealInFileManager(const std::optional<ApplicationHandle>& app) {
  if (!app.has_value()) {
    return false;
  }
  try {
    return app->ExternalOpenSupport().can_reveal_in_file_manager;
  } catch (...) {
    return false;
  }
}

/// Reports whether `uri` can be resolved to a local file/folder for OS file manager reveal.
inline bool CanRevealUriInFileManager(const std::optional<ApplicationHandle>& app, std::string_view uri) {
  if (!CanRevealInFileManager(app) || uri.empty()) {
    return false;
  }
  if (const auto local = UriToLocalPath(uri); local && !local->empty()) {
    return true;
  }
  return ExtractScheme(uri) == "ref";
}

/// Returns the platform-idiomatic localized menu label for revealing a file in the OS file manager.
inline std::string RevealInFileManagerLabel(const IdeRuntime* runtime) {
  namespace s = ::huxerui_ide::strings;
#if defined(_WIN32)
  return GetIdeString(runtime, s::explorer_ctx_reveal_os_win, "Reveal in File Explorer");
#elif defined(__APPLE__)
  return GetIdeString(runtime, s::explorer_ctx_reveal_os_mac, "Reveal in Finder");
#else
  return GetIdeString(runtime, s::explorer_ctx_reveal_os, "Reveal in File Manager");
#endif
}

/// Opens the system file manager highlighting the local file or folder at `uri` and reports failure in status bar.
inline void RevealUriInFileManagerWithFeedback(const std::shared_ptr<IdeRuntime>& runtime,
    std::optional<ApplicationHandle> app, std::string uri) {
  if (!runtime || !CanRevealInFileManager(app) || uri.empty()) {
    return;
  }
  const auto scope = detail::RuntimeInternal::AppTaskScope(*runtime);
  if (!scope) {
    return;
  }
  scope->Launch([runtime, app = std::move(*app), uri = std::move(uri)]() -> Task<void> {
    bool ok = false;
    try {
      std::optional<File> target_file;
      if (const auto local = UriToLocalPath(uri); local && !local->empty()) {
        target_file = File(*local);
      } else if (auto resolved = co_await runtime->Vfs()->ResolveAsync(uri); resolved.Succeeded()) {
        target_file = resolved.Value()->TryLocalFile();
      }
      if (target_file.has_value()) {
        ok = co_await app.RevealInFileManagerAsync(std::move(*target_file));
      }
    } catch (...) {
      ok = false;
    }
    if (!ok) {
      namespace s = ::huxerui_ide::strings;
      runtime->Workbench()->SetStatusMessage(
          GetIdeString(runtime.get(), s::explorer_reveal_os_failed, "Unable to reveal item in file manager"),
          true
      );
    }
  });
}

/// Creates a `MenuItem` optionally decorated with a crisp 14dp Lucide icon when available.
inline MenuItem MakeIdeMenuItem(std::string_view icon_id, std::string label, std::function<void()> on_click,
    bool enabled = true) {
  if (!icon_id.empty()) {
    if (auto icon = ResolveIdeIcon(icon_id, 14.0F)) {
      return MenuItem(std::move(*icon), std::move(label), std::move(on_click)).Enabled(enabled);
    }
  }
  return MenuItem(std::move(label), std::move(on_click)).Enabled(enabled);
}

/// Attaches a `Tooltip` modifier only when `text` is non-empty (HuxerUI rejects empty tooltip messages).
inline View WithOptionalTooltip(View view, std::string text) {
  if (!text.empty()) {
    view = std::move(view).With(Tooltip(std::move(text)));
  }
  return view;
}

/// Paints a rounded card outline in `PaintPhase::Foreground` (after descendants and child clips)
/// so full-bleed header, footer, divider, or editor children never overdraw or break card borders.
struct IdeCardOutline final {
  class Extension;
  Color color = Color::Transparent();
  float width = 1.0F;
  float radius = 0.0F;

  bool operator==(const IdeCardOutline&) const = default;
};

class IdeCardOutline::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const IdeCardOutline& value) {
    Update(node, value);
  }

  void Update(ViewNode&, const IdeCardOutline& value) {
    if (color_ == value.color && width_ == value.width && radius_ == value.radius) {
      return;
    }
    color_ = value.color;
    width_ = value.width;
    radius_ = value.radius;
    InvalidatePaint(PaintInvalidation::Foreground);
  }

  void PaintAboveContent(const ViewNode& node, PaintContext& context) const override {
    if (width_ <= 0.0F || color_.alpha <= 0.0F) {
      return;
    }
    context.DrawBorder(node.Bounds(), color_, StrokeStyle{.width = width_}, CornerRadii{radius_});
  }

private:
  Color color_ = Color::Transparent();
  float width_ = 1.0F;
  float radius_ = 0.0F;
};

/// Records a mounted horizontal tab's layout offset and width inside its ScrollView Row
/// so active tab changes scroll the tab cleanly into view without fighting manual scrolling.
struct HorizontalTabBounds final {
  std::string token;
  float x = 0.0F;
  float width = 0.0F;
};

/// Lightweight NodeExtension reporting a tab's laid-out horizontal bounds to its enclosing tab strip.
struct HorizontalTabBoundsTracker final {
  class Extension;
  std::shared_ptr<HorizontalTabBounds> target;
  std::string token;

  bool operator==(const HorizontalTabBoundsTracker& other) const = default;
};

class HorizontalTabBoundsTracker::Extension final : public NodeExtension {
public:
  Extension(ViewNode& node, const HorizontalTabBoundsTracker& value) {
    Update(node, value);
  }

  void Update(ViewNode&, const HorizontalTabBoundsTracker& value) {
    target_ = value.target;
    token_ = value.token;
  }

  PaintInvalidation PrepareGeometry(ViewNode& node, TextMeasurer&) override {
    if (target_) {
      target_->token = token_;
      target_->x = node.LayoutOffset().x;
      target_->width = node.Bounds().width;
    }
    return PaintInvalidation::None;
  }

private:
  std::shared_ptr<HorizontalTabBounds> target_;
  std::string token_;
};

/// Scrolls a connected horizontal ScrollController just enough to reveal `[x, x + width]` with margin.
inline void RevealHorizontalBoundsInScroll(const ScrollController& scroll,
    const std::shared_ptr<HorizontalTabBounds>& bounds, std::string_view expected_token, float margin = 12.0F) {
  if (!bounds || !scroll.IsConnected() || bounds->token != expected_token || bounds->width <= 0.0F) {
    return;
  }
  const ScrollMetrics m = scroll.Metrics();
  if (m.viewport_extent <= 0.0F || m.maximum_offset <= 0.0F) {
    return;
  }
  const float left = bounds->x;
  const float right = bounds->x + bounds->width;
  const float view_left = m.offset;
  const float view_right = m.offset + m.viewport_extent;
  if (left < view_left) {
    (void)scroll.ScrollTo(std::max(0.0F, left - margin));
  } else if (right > view_right) {
    (void)scroll.ScrollTo(std::min(m.maximum_offset, right - m.viewport_extent + margin));
  }
}

/// Converts vertical mouse-wheel deltas into horizontal scrolling on single-row horizontal tab strips.
inline bool HandleHorizontalTabWheel(const ScrollController& scroll, const ScrollInputEvent& ev) {
  if (ev.kind != ScrollInputKind::Wheel || !scroll.IsConnected()) {
    return false;
  }
  if (std::abs(ev.delta_x) > 0.01F || std::abs(ev.delta_y) <= 0.01F) {
    return false;
  }
  if (scroll.MaxOffset() <= 0.0F) {
    return false;
  }
  return scroll.ScrollBy(ev.delta_y);
}

/// Formats a byte count into a compact human-readable size label (e.g. `512 B`, `14.2 KB`, `2.4 MB`).
inline std::string FormatByteSize(std::size_t bytes) {
  char buf[48];
  if (bytes < 1024U) {
    std::snprintf(buf, sizeof(buf), "%zu B", bytes);
  } else if (bytes < 1024U * 1024U) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  }
  return std::string(buf);
}

/// Computes the UTF-16 code-unit length of a UTF-8 string without splitting surrogate pairs.
inline TextOffset Utf16Length(std::string_view utf8) noexcept {
  TextOffset units = 0;
  const std::size_t n = utf8.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(utf8[i]);
    if (c < 0x80U) {
      units += 1;
      i += 1;
    } else if ((c & 0xE0U) == 0xC0U && i + 1 < n) {
      units += 1;
      i += 2;
    } else if ((c & 0xF0U) == 0xE0U && i + 2 < n) {
      units += 1;
      i += 3;
    } else if ((c & 0xF8U) == 0xF0U && i + 3 < n) {
      units += 2;
      i += 4;
    } else {
      units += 1;
      i += 1;
    }
  }
  return units;
}

/// Creates a controlled `TextEditingValue` with the entire UTF-8 string selected.
inline TextEditingValue TextEditingValueSelectAll(std::string text) {
  text = detail::SanitizeUtf8Lossy(text);
  const TextOffset end = Utf16Length(text);
  return TextEditingValue{
      .text = std::move(text),
      .selection = TextSelection{.anchor = 0, .active = end},
  };
}

/// Creates a controlled `TextEditingValue` selecting the filename stem (preserving parent prefix and file extension).
inline TextEditingValue TextEditingValueSelectStem(std::string name, bool is_directory) {
  name = detail::SanitizeUtf8Lossy(name);
  if (!is_directory) {
    const std::size_t slash = name.find_last_of("/\\");
    const std::size_t base_start = (slash == std::string::npos) ? 0U : (slash + 1U);
    const std::size_t dot = name.rfind('.');
    const std::size_t stem_end = (dot != std::string::npos && dot > base_start) ? dot : name.size();
    const TextOffset start_u16 = Utf16Length(std::string_view(name).substr(0, base_start));
    const TextOffset end_u16 = Utf16Length(std::string_view(name).substr(0, stem_end));
    return TextEditingValue{
        .text = std::move(name),
        .selection = TextSelection{.anchor = start_u16, .active = end_u16},
    };
  }
  return TextEditingValueSelectAll(std::move(name));
}

/// Creates a controlled `TextEditingValue` with the collapsed caret placed at the end of `text`.
inline TextEditingValue TextEditingValueCaretAtEnd(std::string text) {
  text = detail::SanitizeUtf8Lossy(text);
  const TextOffset end = Utf16Length(text);
  return TextEditingValue{
      .text = std::move(text),
      .selection = TextSelection{.anchor = end, .active = end},
  };
}

/// Immutable virtualized `TextSelectionSource` backing drag-selection and multi-line copy across
/// `VirtualList` log/console panels (Build, Output, Test Output, Debug Console).
class LineListSelectionSource final : public TextSelectionSource {
public:
  struct Entry {
    TextBlockId id = 0;
    std::string text;
  };

  explicit LineListSelectionSource(std::vector<Entry> entries) : entries_(std::move(entries)) {
    index_by_id_.reserve(entries_.size());
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      entries_[i].text = detail::SanitizeUtf8Lossy(entries_[i].text);
      index_by_id_[entries_[i].id] = i;
    }
  }

  std::size_t Count() const noexcept override { return entries_.size(); }

  TextBlockId IdAt(std::size_t index) const override { return entries_[index].id; }

  std::optional<std::size_t> IndexOf(TextBlockId id) const override {
    if (const auto it = index_by_id_.find(id); it != index_by_id_.end()) {
      return it->second;
    }
    return std::nullopt;
  }

  TextSelectionBlock BlockAt(std::size_t index) const override {
    return TextSelectionBlock{
        .text = AttributedText(entries_[index].text),
        .separator = "\n",
    };
  }

  const std::string& TextAt(std::size_t index) const { return entries_[index].text; }

  std::string JoinAllText() const {
    std::size_t total = 0;
    for (const auto& e : entries_) {
      total += e.text.size() + 1U;
    }
    std::string out;
    out.reserve(total);
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      if (i > 0U) {
        out.push_back('\n');
      }
      out.append(entries_[i].text);
    }
    return out;
  }

private:
  std::vector<Entry> entries_;
  std::unordered_map<TextBlockId, std::size_t> index_by_id_;
};

} // namespace huxerui::ide::ui
