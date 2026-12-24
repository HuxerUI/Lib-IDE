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
#include <utility>

namespace huxerui::ide::ui {

namespace detail_helpers {

inline Task<void> AwaitClipboardWriteAsync(std::shared_ptr<IdeRuntime> runtime,
                                           Task<bool> write_task,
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
  if (const auto local = VfsRegistry::UriToLocalPath(uri)) {
    return *local;
  }
  return std::string(uri);
}

/// Computes a workspace-relative path for `uri` when nested under the active workspace folder,
/// falling back to `DisplayPathForUri(uri)` otherwise.
inline std::string RelativePathForUri(const std::shared_ptr<IdeRuntime>& runtime, std::string_view uri) {
  if (runtime) {
    const WorkspaceSnapshot ws = runtime->Workspace()->Snapshot();
    const std::string norm_uri = VfsRegistry::NormalizeUri(uri);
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
                                 const std::shared_ptr<Clipboard>& clipboard,
                                 std::string_view text,
                                 std::string_view feedback_label) {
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
inline MenuItem MakeIdeMenuItem(std::string_view icon_id,
                                std::string label,
                                std::function<void()> on_click,
                                bool enabled = true) {
  if (!icon_id.empty()) {
    if (auto icon = ResolveIdeIcon(icon_id, 14.0F)) {
      return MenuItem(std::move(*icon), std::move(label), std::move(on_click)).Enabled(enabled);
    }
  }
  return MenuItem(std::move(label), std::move(on_click)).Enabled(enabled);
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

} // namespace huxerui::ide::ui
