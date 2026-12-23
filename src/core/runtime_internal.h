#pragma once

/// @file
/// @brief Internal runtime utilities shared across Lib-IDE core and UI sources:
/// `ReactiveCell<T>`, `ActiveEditorHooks`, per-URI `EditorDocumentCache`, and `RuntimeInternal`.

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <huxerui/ide/app.h>
#include <huxerui/state.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor.h>
#endif

namespace huxerui::ide::detail {

/// Synchronizes a thread-safe backing value with a lazily created HuxerUI `State<T>` cell.
///
/// Safe to read and mutate headlessly (before any HuxerUI Runtime exists) and guarantees that
/// UI observables and non-reactive getters never drift out of sync. Never invokes HuxerUI
/// observers while holding its internal mutex.
template <class T>
class ReactiveCell final {
public:
  explicit ReactiveCell(T initial = {}) : value_(std::move(initial)) {}

  /// Reads a copy of the authoritative backing value safely from any thread.
  T Get() const {
    std::lock_guard lock(mutex_);
    return value_;
  }

  /// Updates the backing value and propagates to any bound `State<T>` cell atomically.
  void Set(T next) {
    State<T> handle;
    {
      std::lock_guard lock(mutex_);
      value_ = next;
      handle = state_;
    }
    if (handle.IsValid()) {
      handle = std::move(next);
    }
  }

  /// Returns (lazily creating on the UI thread) the reactive `State<T>` bound to this cell.
  State<T> Observable() const {
    T snapshot;
    {
      std::lock_guard lock(mutex_);
      if (state_.IsValid()) {
        return state_;
      }
      snapshot = value_;
    }
    State<T> created(std::move(snapshot));
    std::lock_guard lock(mutex_);
    if (!state_.IsValid()) {
      state_ = created;
    }
    return state_;
  }

private:
  mutable std::mutex mutex_;
  T value_{};
  mutable State<T> state_;
};

/// Imperative callbacks registered by the currently mounted active editor surface so menus,
/// shortcuts, and the mobile symbol accessory bar can drive editing actions cleanly.
struct ActiveEditorHooks final {
  /// Canonical URI of the document bound to these hooks.
  std::string uri;
  /// Inserts UTF-8 text at the active caret (or replaces selection).
  std::function<bool(std::string_view)> insert_text;
  /// Triggers editor undo.
  std::function<bool()> undo;
  /// Triggers editor redo.
  std::function<bool()> redo;
  /// Moves caret and scrolls to a 0-based line / UTF-16 column position.
  std::function<bool(TextPosition)> goto_position;
  /// Optional fallback text reader for non-CodeEditor surfaces.
  std::function<std::optional<std::string>()> read_text;
};

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)

/// Per-URI cached CodeEditor document buffer, syntax provider, and language configuration.
///
/// Retained in IdeRuntime until `DocumentEventKind::DidClose` so switching tabs preserves
/// live edits, zero-copy mmap handles, and SweetLine lexical/fold caches without re-reading disk.
struct CachedEditorDocument final {
  huxerui::codeeditor::Document document;
  std::shared_ptr<huxerui::codeeditor::DecorationProvider> syntax_provider;
  std::shared_ptr<const huxerui::codeeditor::LanguageConfiguration> language_config;
  std::string language_id;
  /// False while an asynchronous large-file mmap load is still in flight.
  bool loaded_from_disk = false;
};

#endif // HUXERUI_IDE_HAS_CODEEDITOR

/// Friend bridge exposing internal UI plumbing on IdeRuntime without polluting `<huxerui/ide/app.h>`.
struct RuntimeInternal final {
  static std::optional<DiffSessionRequest> FindDiffSession(const IdeRuntime& runtime, std::string_view uri);
  static std::optional<TextPosition> ConsumePendingNavigation(IdeRuntime& runtime, std::string_view uri);
  static void SetActiveEditorHooks(IdeRuntime& runtime, ActiveEditorHooks hooks);
  static void ClearActiveEditorHooks(IdeRuntime& runtime, std::string_view uri);
  static std::optional<std::string> ReadLiveEditorText(const IdeRuntime& runtime, std::string_view uri);
  static std::optional<TaskScope> AppTaskScope(const IdeRuntime& runtime);

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  static std::shared_ptr<CachedEditorDocument> GetOrCreateEditorEntry(
      IdeRuntime& runtime,
      const std::shared_ptr<DocumentModel>& doc
  );
  static void FinishLargeFileLoad(
      IdeRuntime& runtime,
      std::string_view uri,
      huxerui::codeeditor::Document loaded_doc
  );
  static std::shared_ptr<const huxerui::codeeditor::EditorKeyMap> SharedKeyMap();
#endif
};

} // namespace huxerui::ide::detail
