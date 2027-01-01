#pragma once

/// @file
/// @brief Shared UI helpers for clipboard copy, workspace-relative paths, and icon-decorated MenuItems.

#include "core/runtime_internal.h"
#include "ui/ide_icons.h"

#include <huxerui/huxerui.h>
#include <huxerui/ide/app.h>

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
