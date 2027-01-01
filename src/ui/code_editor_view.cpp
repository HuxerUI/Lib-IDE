#include "ui/internal_ui.h"
#include "ui/debug_gutter_icons.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor.h>
#endif
#if defined(HUXERUI_IDE_HAS_MARKDOWN)
#include <huxerui/markdown.h>
#endif

namespace huxerui::ide::ui {
namespace {

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
namespace ce = huxerui::codeeditor;

std::string ClipboardShortcutText(std::string_view mac_text, std::string_view other_text) {
#if defined(__APPLE__)
  return std::string(mac_text);
#else
  return std::string(other_text);
#endif
}

/// Holds per-mounted-pane CodeEditor event-bus and language-intelligence synchronization state.
struct EditorPaneBinding final {
  std::string pane_id;
  std::string tab_id;
  std::optional<ce::Document> bound_document;
  bool is_primary_buffer = true;
  bool is_active_group = true;
  IdeSubscription bus_subscription;
  IdeSubscription diag_subscription;
  IdeSubscription deco_refresh_subscription;
  IdeSubscription debug_bp_subscription;
  IdeSubscription debug_frame_subscription;
  TaskHandle hover_dwell_task;
  TaskHandle hover_dismiss_task;
  TaskHandle sig_help_task;
  TaskHandle git_diff_task;
  std::uint64_t hover_generation = 0;
  std::uint64_t sig_generation = 0;
  std::uint64_t git_diff_generation = 0;
  std::optional<std::string> git_head_text;
  std::vector<std::string> git_head_lines;
  ce::DiffResult git_diff_result;
  bool inline_git_diff_active = false;
  bool git_gutter_enabled = true;
  Color git_added_color{};
  Color git_modified_color{};
  Color git_deleted_color{};
  Color conflict_incoming_color{};
  Color conflict_base_color{};
  Color conflict_sep_color{};
  std::optional<TextPosition> last_hover_pos;
  bool pointer_over_editor = false;
  bool pointer_over_hover_card = false;
  bool applying_external_sync = false;
  bool dark_theme = false;
  bool ready = false;
  std::function<void()> on_find_summary_sync;
};

std::uint32_t MapSemanticTokenStyleId(sdk::SemanticTokenKind kind, std::uint32_t modifiers) {
  using ES = ce::EditorStyle;
  using K = sdk::SemanticTokenKind;
  ES base = ES::Variable;
  switch (kind) {
    case K::Namespace:
    case K::Class:
    case K::Struct:
    case K::Interface:
    case K::Enum:
      base = ES::Class;
      break;
    case K::Type:
    case K::TypeParameter:
      base = ES::Type;
      break;
    case K::Function:
    case K::Method:
      base = ES::Function;
      break;
    case K::Property:
      base = ES::Type;
      break;
    case K::EnumMember:
      base = ES::Builtin;
      break;
    case K::Parameter:
    case K::Variable:
      base = (modifiers & sdk::SemanticTokenModifiers::kReadonly) != 0u ? ES::Builtin : ES::Variable;
      break;
    case K::Macro:
      base = ES::Preprocessor;
      break;
    case K::Keyword:
      base = ES::Keyword;
      break;
    case K::Comment:
      base = ES::Comment;
      break;
    case K::String:
      base = ES::String;
      break;
    case K::Number:
      base = ES::Number;
      break;
    case K::Operator:
      base = ES::Punctuation;
      break;
    case K::Decorator:
      base = ES::Annotation;
      break;
  }
  if ((modifiers & sdk::SemanticTokenModifiers::kDefaultLibrary) != 0u &&
      (kind == K::Function || kind == K::Method || kind == K::Type || kind == K::Class || kind == K::Variable)) {
    base = ES::Builtin;
  }
  std::uint32_t style_id = static_cast<std::uint32_t>(base);
  if ((modifiers & sdk::SemanticTokenModifiers::kDeprecated) != 0u) {
    style_id += kSemanticDeprecatedStyleOffset;
  }
  return style_id;
}

ce::DocumentHighlightKind ToEditorHighlightKind(sdk::DocumentHighlightKind kind) {
  switch (kind) {
    case sdk::DocumentHighlightKind::Read:
      return ce::DocumentHighlightKind::READ;
    case sdk::DocumentHighlightKind::Write:
      return ce::DocumentHighlightKind::WRITE;
    case sdk::DocumentHighlightKind::Text:
      return ce::DocumentHighlightKind::TEXT;
  }
  return ce::DocumentHighlightKind::TEXT;
}

std::size_t Utf16OffsetToUtf8Byte(std::string_view utf8, std::uint32_t target_utf16) {
  std::size_t byte_pos = 0;
  std::uint32_t utf16 = 0;
  while (byte_pos < utf8.size() && utf16 < target_utf16) {
    const unsigned char lead = static_cast<unsigned char>(utf8[byte_pos]);
    std::size_t step = 1;
    std::uint32_t units = 1;
    if ((lead & 0x80u) == 0u) {
      step = 1;
    } else if ((lead & 0xE0u) == 0xC0u) {
      step = 2;
    } else if ((lead & 0xF0u) == 0xE0u) {
      step = 3;
    } else if ((lead & 0xF8u) == 0xF0u) {
      step = 4;
      units = 2;
    }
    if (byte_pos + step > utf8.size()) {
      break;
    }
    byte_pos += step;
    utf16 += units;
  }
  return byte_pos;
}

std::optional<Point> ComputeAnchoredOverlayOffset(const ce::EditorController& controller,
    std::optional<Rect> anchor_rect, float card_width, float card_est_height, bool prefer_above) {
  if (!anchor_rect) {
    return std::nullopt;
  }
  const auto metrics = controller.GetScrollMetrics();
  const float vp_w = (metrics && metrics->viewport_size.width > 0.0F) ? metrics->viewport_size.width : 800.0F;
  const float vp_h = (metrics && metrics->viewport_size.height > 0.0F) ? metrics->viewport_size.height : 600.0F;
  const float max_x = std::max(8.0F, vp_w - card_width - 12.0F);
  const float x = std::clamp(anchor_rect->x, 8.0F, max_x);
  const float below_y = anchor_rect->y + anchor_rect->height + 4.0F;
  const float above_y = anchor_rect->y - card_est_height - 4.0F;
  float y = below_y;
  if (prefer_above) {
    y = (above_y >= 8.0F) ? above_y : std::min(below_y, std::max(8.0F, vp_h - card_est_height - 8.0F));
  } else if (below_y + card_est_height > vp_h - 8.0F && above_y >= 8.0F) {
    y = above_y;
  }
  y = std::clamp(y, 8.0F, std::max(8.0F, vp_h - 64.0F));
  return Point{x, y};
}

ce::DiagnosticSeverity ToEditorSeverity(sdk::DiagnosticSeverity sev) {
  switch (sev) {
    case sdk::DiagnosticSeverity::Error:
      return ce::DiagnosticSeverity::DIAG_ERROR;
    case sdk::DiagnosticSeverity::Warning:
      return ce::DiagnosticSeverity::DIAG_WARNING;
    case sdk::DiagnosticSeverity::Information:
      return ce::DiagnosticSeverity::DIAG_INFO;
    case sdk::DiagnosticSeverity::Hint:
      return ce::DiagnosticSeverity::DIAG_HINT;
  }
  return ce::DiagnosticSeverity::DIAG_ERROR;
}

ce::CompletionItemKind ToEditorCompletionKind(sdk::CompletionKind kind) {
  switch (kind) {
    case sdk::CompletionKind::Keyword:
      return ce::CompletionItemKind::Keyword;
    case sdk::CompletionKind::Method:
    case sdk::CompletionKind::Function:
    case sdk::CompletionKind::Constructor:
      return ce::CompletionItemKind::Function;
    case sdk::CompletionKind::Field:
    case sdk::CompletionKind::Variable:
    case sdk::CompletionKind::Constant:
      return ce::CompletionItemKind::Variable;
    case sdk::CompletionKind::Class:
    case sdk::CompletionKind::Struct:
    case sdk::CompletionKind::Enum:
      return ce::CompletionItemKind::Class;
    case sdk::CompletionKind::Interface:
      return ce::CompletionItemKind::Interface;
    case sdk::CompletionKind::Module:
    case sdk::CompletionKind::File:
      return ce::CompletionItemKind::Module;
    case sdk::CompletionKind::Property:
      return ce::CompletionItemKind::Property;
    case sdk::CompletionKind::Snippet:
      return ce::CompletionItemKind::Snippet;
    case sdk::CompletionKind::Text:
      return ce::CompletionItemKind::Text;
  }
  return ce::CompletionItemKind::Text;
}

template <class T>
void CopyVisibleLines(ce::DecorationUpdate<ce::LineDecorations<T>>& update, const ce::LineDecorations<T>& cache,
    ce::IntRange visible) {
  update.mode = ce::ApplyMode::ReplaceRange;
  if (visible.isEmpty()) {
    return;
  }
  const std::size_t first = static_cast<std::size_t>(std::max<std::int32_t>(0, visible.start));
  const std::size_t last = static_cast<std::size_t>(std::max<std::int32_t>(visible.start, visible.end));
  update.values.insert(cache.lower_bound(first), cache.upper_bound(last));
}

bool IsAsciiIdentStart(unsigned char ch) noexcept {
  return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_';
}

bool IsAsciiIdentContinue(unsigned char ch) noexcept {
  return IsAsciiIdentStart(ch) || (ch >= '0' && ch <= '9');
}

/// Scans whole-word identifier occurrences in UTF-16 column coordinates for non-LSP documents.
ce::LineDecorations<ce::DocumentHighlight> FindWordOccurrencesInRange(const ce::DocumentSnapshot& doc,
    ce::TextPosition caret, ce::IntRange range) {
  constexpr std::size_t kMaxLineCols = 4096;
  constexpr std::size_t kMaxMatches = 256;
  ce::LineDecorations<ce::DocumentHighlight> out;
  if (!doc.IsValid() || range.isEmpty() || caret.line >= doc.GetLineCount() ||
      doc.GetLineColumns(caret.line) > kMaxLineCols) {
    return out;
  }

  auto scan_line_idents = [](std::string_view line, auto&& on_word) {
    std::size_t i = 0;
    std::uint32_t col = 0;
    while (i < line.size()) {
      const unsigned char c = static_cast<unsigned char>(line[i]);
      if (IsAsciiIdentStart(c)) {
        const std::size_t byte_start = i;
        const std::uint32_t col_start = col;
        while (i < line.size() && IsAsciiIdentContinue(static_cast<unsigned char>(line[i]))) {
          ++i;
          ++col;
        }
        on_word(line.substr(byte_start, i - byte_start), col_start, col - col_start);
        continue;
      }
      if (c < 0x80u) {
        ++i;
        ++col;
      } else if ((c & 0xE0u) == 0xC0u) {
        i = std::min(line.size(), i + 2);
        ++col;
      } else if ((c & 0xF0u) == 0xE0u) {
        i = std::min(line.size(), i + 3);
        ++col;
      } else if ((c & 0xF8u) == 0xF0u) {
        i = std::min(line.size(), i + 4);
        col += 2;
      } else {
        ++i;
        ++col;
      }
    }
  };

  std::string target_word;
  const std::string caret_line = doc.GetLineText(caret.line);
  scan_line_idents(caret_line, [&](std::string_view word, std::uint32_t col_start, std::uint32_t len) {
    if (target_word.empty() && caret.column >= col_start && caret.column <= col_start + len) {
      target_word.assign(word);
    }
  });
  if (target_word.size() < 2U) {
    return out;
  }

  const std::size_t total_lines = doc.GetLineCount();
  const std::size_t first = static_cast<std::size_t>(std::max<std::int32_t>(0, range.start));
  const std::size_t last = std::min<std::size_t>(total_lines - 1,
      static_cast<std::size_t>(std::max<std::int32_t>(range.start, range.end)));
  std::size_t total_matches = 0;
  for (std::size_t ln = first; ln <= last && total_matches < kMaxMatches; ++ln) {
    if (doc.GetLineColumns(ln) > kMaxLineCols) {
      continue;
    }
    const std::string line = doc.GetLineText(ln);
    std::vector<ce::DocumentHighlight> matches;
    scan_line_idents(line, [&](std::string_view word, std::uint32_t col_start, std::uint32_t len) {
      if (total_matches < kMaxMatches && word == target_word) {
        matches.push_back(ce::DocumentHighlight{
            .column = col_start,
            .length = len,
            .kind = ce::DocumentHighlightKind::TEXT,
        });
        ++total_matches;
      }
    });
    if (!matches.empty()) {
      out.emplace(ln, std::move(matches));
    }
  }
  return out;
}

/// Builds a push DecorationResult snapshot of LanguageManager diagnostics for `uri`.
ce::DecorationResult BuildDiagnosticsDecorationResult(const IdeRuntime& runtime, const std::string& uri,
    const ce::EditorController& controller) {
  const auto diags = runtime.Languages()->DiagnosticsForUri(uri);
  const auto doc = controller.GetDocument();
  const std::size_t line_count = doc ? doc->GetLineCount() : controller.GetTotalLineCount();
  ce::LineDecorations<ce::Diagnostic> line_diags;
  for (const auto& d : diags) {
    const std::size_t start_line = d.range.start.line;
    const std::size_t end_line = std::max<std::size_t>(start_line, d.range.end.line);
    const ce::DiagnosticSeverity sev = ToEditorSeverity(d.severity);
    if (start_line == end_line) {
      const std::uint32_t len = (d.range.end.column > d.range.start.column)
                                    ? (d.range.end.column - d.range.start.column)
                                    : 1U;
      line_diags[start_line].push_back(ce::Diagnostic{
          .column = d.range.start.column,
          .length = len,
          .severity = sev,
      });
    } else {
      const std::size_t capped_end = line_count > 0 ? std::min(end_line, line_count - 1) : end_line;
      for (std::size_t ln = start_line; ln <= capped_end && ln <= start_line + 16; ++ln) {
        const std::size_t line_cols =
            (doc && ln < doc->GetLineCount()) ? doc->GetLineColumns(ln) : 1U;
        const std::uint32_t col = (ln == start_line) ? d.range.start.column : 0U;
        const std::uint32_t end_col = (ln == end_line) ? d.range.end.column : static_cast<std::uint32_t>(line_cols);
        const std::uint32_t len = end_col > col ? (end_col - col) : 1U;
        line_diags[ln].push_back(ce::Diagnostic{.column = col, .length = len, .severity = sev});
      }
    }
  }
  ce::DecorationResult res;
  res.diagnostics = {std::move(line_diags), ce::ApplyMode::ReplaceAll};
  return res;
}

/// Builds a push DecorationResult snapshot of DebugManager breakpoints and the active stopped frame for `norm_uri`.
ce::DecorationResult BuildDebugDecorationResult(const IdeRuntime& runtime, const std::string& norm_uri, bool dark) {
  const auto bps = runtime.Debug()->BreakpointsForUri(norm_uri);
  const auto snap = runtime.Debug()->Snapshot();
  const bool session_live =
      (snap.status == DebugSessionStatus::Running || snap.status == DebugSessionStatus::Paused);
  const bool paused_here =
      (snap.status == DebugSessionStatus::Paused && snap.active_frame.has_value() &&
       NormalizeUri(snap.active_frame->source_uri) == norm_uri);

  ce::LineDecorations<ce::GutterIcon> gutter_icons;
  for (const auto& bp : bps) {
    const std::size_t ln =
        (bp.verified && bp.verified_line.has_value()) ? static_cast<std::size_t>(*bp.verified_line)
                                                      : static_cast<std::size_t>(bp.line);
    std::string icon_id = "debug.bp.verified";
    if (!bp.enabled) {
      icon_id = "debug.bp.disabled";
    } else if (session_live && !bp.verified) {
      icon_id = "debug.bp.unverified";
    } else if (!bp.log_message.empty()) {
      icon_id = "debug.bp.logpoint";
    } else if (!bp.condition.empty() || !bp.hit_condition.empty()) {
      icon_id = "debug.bp.conditional";
    }
    gutter_icons[ln] = {ce::GutterIcon{.icon_id = std::move(icon_id)}};
  }

  std::map<std::size_t, ce::LineBackground> line_bgs;
  if (paused_here) {
    const std::size_t pc_line = static_cast<std::size_t>(snap.active_frame->line);
    const bool has_bp = gutter_icons.find(pc_line) != gutter_icons.end();
    gutter_icons[pc_line] = {ce::GutterIcon{.icon_id = has_bp ? "debug.pc.bp" : "debug.pc"}};

    line_bgs[pc_line] = ce::LineBackground{
        .line_color = dark ? Color::Rgb(245, 158, 11, 0.22F) : Color::Rgb(245, 158, 11, 0.19F),
        .gutter_color = dark ? Color::Rgb(245, 158, 11, 0.14F) : Color::Rgb(245, 158, 11, 0.12F),
    };
  }

  ce::DecorationResult res;
  res.gutter_icons = {std::move(gutter_icons), ce::ApplyMode::ReplaceAll};
  res.line_backgrounds = {std::move(line_bgs), ce::ApplyMode::ReplaceAll};
  return res;
}

/// Independent semantic-token provider with revision/window caching, edit debounce, and error preservation.
class IdeSemanticHighlightDecorationProvider final : public ce::DecorationProvider {
public:
  IdeSemanticHighlightDecorationProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri)
      : runtime_(std::move(runtime)), uri_(std::move(uri)) {}

  void Invalidate() noexcept {
    dirty_.store(true, std::memory_order_relaxed);
  }

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::SemanticHighlight};
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    auto rt = runtime_.lock();
    if (!rt || receiver.IsCancelled() || context.visible_line_range.isEmpty()) {
      co_return;
    }

    const bool enabled = rt->Languages()->IsSemanticHighlightingEnabled();
    if (!enabled) {
      if (has_cache_ || !cleared_while_disabled_) {
        ce::DecorationResult clear;
        clear.semantic_spans = {{}, ce::ApplyMode::ReplaceAll};
        (void)receiver.Accept(std::move(clear));
        cached_spans_.clear();
        covered_range_ = {};
        last_applied_visible_ = {};
        has_cache_ = false;
        cleared_while_disabled_ = true;
        dirty_.store(false, std::memory_order_relaxed);
      }
      co_return;
    }
    cleared_while_disabled_ = false;

    const ce::IntRange visible = context.visible_line_range;
    const bool is_dirty = dirty_.load(std::memory_order_relaxed);
    const bool cache_hit = has_cache_ && !is_dirty &&
                           context.document_generation == cached_doc_gen_ &&
                           context.text_revision == cached_text_rev_ &&
                           covered_range_.contains(visible.start) &&
                           covered_range_.contains(visible.end);
    if (cache_hit) {
      if (visible == last_applied_visible_) {
        co_return;
      }
      ce::DecorationResult sliced;
      CopyVisibleLines(sliced.semantic_spans, cached_spans_, visible);
      (void)receiver.Accept(std::move(sliced));
      last_applied_visible_ = visible;
      co_return;
    }

    if (!context.viewport_settled) {
      co_return;
    }

    const bool is_edit_update =
        has_cache_ && context.document_generation == cached_doc_gen_ && context.text_revision != cached_text_rev_;
    if (is_edit_update) {
      co_await Delay(std::chrono::milliseconds{160});
      if (receiver.IsCancelled()) {
        co_return;
      }
    }

    const ce::IntRange requested = context.requested_line_range;
    const std::uint32_t start_ln = static_cast<std::uint32_t>(std::max<std::int32_t>(0, requested.start));
    const std::uint32_t end_ln =
        static_cast<std::uint32_t>(std::max<std::int32_t>(static_cast<std::int32_t>(start_ln), requested.end));
    const TextRange query_range{TextPosition{start_ln, 0}, TextPosition{end_ln, 10000}};

    const auto doc_before = rt->Documents()->Find(uri_);
    const std::uint64_t version_before = doc_before ? doc_before->version : 0U;

    auto maybe_tokens = co_await detail::LanguageInternal::TrySemanticTokensAsync(*rt->Languages(), uri_, query_range);
    if (receiver.IsCancelled() || !maybe_tokens.has_value()) {
      co_return;
    }
    const auto doc_after = rt->Documents()->Find(uri_);
    if (doc_before && (!doc_after || doc_after->version != version_before)) {
      co_return;
    }

    ce::LineDecorations<ce::StyleSpan> spans;
    for (const auto& tok : *maybe_tokens) {
      if (tok.length == 0) {
        continue;
      }
      spans[tok.line].push_back(ce::StyleSpan{
          .column = tok.start_column,
          .length = tok.length,
          .style_id = MapSemanticTokenStyleId(tok.kind, tok.modifiers),
      });
    }

    cached_spans_ = std::move(spans);
    cached_doc_gen_ = context.document_generation;
    cached_text_rev_ = context.text_revision;
    covered_range_ = requested;
    last_applied_visible_ = visible;
    has_cache_ = true;
    dirty_.store(false, std::memory_order_relaxed);

    ce::DecorationResult res;
    CopyVisibleLines(res.semantic_spans, cached_spans_, visible);
    (void)receiver.Accept(std::move(res));
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  std::string uri_;
  std::atomic<bool> dirty_{false};
  bool has_cache_ = false;
  bool cleared_while_disabled_ = false;
  std::uint64_t cached_doc_gen_ = 0;
  std::uint64_t cached_text_rev_ = 0;
  ce::IntRange covered_range_{};
  ce::IntRange last_applied_visible_{};
  ce::LineDecorations<ce::StyleSpan> cached_spans_;
};

/// Independent inlay-hint provider running in parallel with semantic tokens; caches per-revision
/// viewport windows, debounces active edits, and preserves editor-shifted hints across transient RPC errors.
class IdeInlayHintDecorationProvider final : public ce::DecorationProvider {
public:
  IdeInlayHintDecorationProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri)
      : runtime_(std::move(runtime)), uri_(std::move(uri)) {}

  void Invalidate() noexcept {
    dirty_.store(true, std::memory_order_relaxed);
  }

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::InlayHint};
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    auto rt = runtime_.lock();
    if (!rt || receiver.IsCancelled() || context.visible_line_range.isEmpty()) {
      co_return;
    }

    const bool enabled = rt->Languages()->IsInlayHintsEnabled();
    if (!enabled) {
      if (has_cache_ || !cleared_while_disabled_) {
        ce::DecorationResult clear;
        clear.inlay_hints = {{}, ce::ApplyMode::ReplaceAll};
        (void)receiver.Accept(std::move(clear));
        cached_hints_.clear();
        covered_range_ = {};
        last_applied_visible_ = {};
        has_cache_ = false;
        cleared_while_disabled_ = true;
        dirty_.store(false, std::memory_order_relaxed);
      }
      co_return;
    }
    cleared_while_disabled_ = false;

    const ce::IntRange visible = context.visible_line_range;
    const bool is_dirty = dirty_.load(std::memory_order_relaxed);
    const bool cache_hit = has_cache_ && !is_dirty &&
                           context.document_generation == cached_doc_gen_ &&
                           context.text_revision == cached_text_rev_ &&
                           covered_range_.contains(visible.start) &&
                           covered_range_.contains(visible.end);
    if (cache_hit) {
      if (visible == last_applied_visible_) {
        co_return;
      }
      ce::DecorationResult sliced;
      CopyVisibleLines(sliced.inlay_hints, cached_hints_, visible);
      (void)receiver.Accept(std::move(sliced));
      last_applied_visible_ = visible;
      co_return;
    }

    if (!context.viewport_settled) {
      co_return;
    }

    const bool is_edit_update =
        has_cache_ && context.document_generation == cached_doc_gen_ && context.text_revision != cached_text_rev_;
    if (is_edit_update) {
      co_await Delay(std::chrono::milliseconds{160});
      if (receiver.IsCancelled()) {
        co_return;
      }
    }

    const ce::IntRange requested = context.requested_line_range;
    const std::uint32_t start_ln = static_cast<std::uint32_t>(std::max<std::int32_t>(0, requested.start));
    const std::uint32_t end_ln =
        static_cast<std::uint32_t>(std::max<std::int32_t>(static_cast<std::int32_t>(start_ln), requested.end));
    const TextRange query_range{TextPosition{start_ln, 0}, TextPosition{end_ln, 10000}};

    const auto doc_before = rt->Documents()->Find(uri_);
    const std::uint64_t version_before = doc_before ? doc_before->version : 0U;

    auto maybe_hints = co_await detail::LanguageInternal::TryInlayHintsAsync(*rt->Languages(), uri_, query_range);
    if (receiver.IsCancelled() || !maybe_hints.has_value()) {
      co_return;
    }
    const auto doc_after = rt->Documents()->Find(uri_);
    if (doc_before && (!doc_after || doc_after->version != version_before)) {
      co_return;
    }

    ce::LineDecorations<ce::InlayHint> hints;
    for (const auto& h : *maybe_hints) {
      std::string text;
      if (h.padding_left) {
        text.push_back(' ');
      }
      text += h.label;
      if (h.padding_right) {
        text.push_back(' ');
      }
      if (!text.empty()) {
        hints[h.position.line].push_back(ce::InlayHint::Text(h.position.column, std::move(text)));
      }
    }
    for (auto& [_, line_items] : hints) {
      std::stable_sort(line_items.begin(), line_items.end(),
                       [](const ce::InlayHint& a, const ce::InlayHint& b) { return a.column < b.column; });
    }

    cached_hints_ = std::move(hints);
    cached_doc_gen_ = context.document_generation;
    cached_text_rev_ = context.text_revision;
    covered_range_ = requested;
    last_applied_visible_ = visible;
    has_cache_ = true;
    dirty_.store(false, std::memory_order_relaxed);

    ce::DecorationResult res;
    CopyVisibleLines(res.inlay_hints, cached_hints_, visible);
    (void)receiver.Accept(std::move(res));
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  std::string uri_;
  std::atomic<bool> dirty_{false};
  bool has_cache_ = false;
  bool cleared_while_disabled_ = false;
  std::uint64_t cached_doc_gen_ = 0;
  std::uint64_t cached_text_rev_ = 0;
  ce::IntRange covered_range_{};
  ce::IntRange last_applied_visible_{};
  ce::LineDecorations<ce::InlayHint> cached_hints_;
};

/// Single authoritative DocumentHighlight provider using semantic LSP highlights when a primary
/// language server is active and falling back to whole-word occurrence matching otherwise.
class IdeDocumentHighlightDecorationProvider final : public ce::DecorationProvider {
public:
  IdeDocumentHighlightDecorationProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri)
      : runtime_(std::move(runtime)), uri_(std::move(uri)) {}

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::DocumentHighlight};
  }

  ce::DecorationTrigger GetTriggers() const override {
    return ce::DecorationTrigger::TextChange | ce::DecorationTrigger::ViewportChange |
           ce::DecorationTrigger::CursorChange;
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    auto rt = runtime_.lock();
    if (!rt || receiver.IsCancelled() || context.visible_line_range.isEmpty()) {
      co_return;
    }

    const ce::IntRange visible = context.visible_line_range;
    const ce::TextPosition caret = context.cursor_position;
    const bool same_state = has_cache_ && context.document_generation == cached_doc_gen_ &&
                            context.text_revision == cached_text_rev_ && caret == cached_cursor_;
    if (same_state && covered_range_.contains(visible.start) && covered_range_.contains(visible.end)) {
      if (visible == last_applied_visible_) {
        co_return;
      }
      ce::DecorationResult sliced;
      CopyVisibleLines(sliced.document_highlights, cached_highlights_, visible);
      (void)receiver.Accept(std::move(sliced));
      last_applied_visible_ = visible;
      co_return;
    }

    if (has_cache_ && context.document_generation == cached_doc_gen_ && context.text_revision == cached_text_rev_ &&
        !cached_highlights_.empty() && caret != cached_cursor_) {
      bool caret_in_existing = false;
      if (const auto it = cached_highlights_.find(caret.line); it != cached_highlights_.end()) {
        for (const auto& hl : it->second) {
          if (caret.column >= hl.column && caret.column <= hl.column + hl.length) {
            caret_in_existing = true;
            break;
          }
        }
      }
      if (!caret_in_existing) {
        ce::DecorationResult clear;
        clear.document_highlights = {{}, ce::ApplyMode::ReplaceAll};
        (void)receiver.Accept(std::move(clear));
        cached_highlights_.clear();
        last_applied_visible_ = {};
      }
    }

    if (!context.viewport_settled) {
      co_return;
    }

    co_await Delay(std::chrono::milliseconds{150});
    if (receiver.IsCancelled()) {
      co_return;
    }

    ce::LineDecorations<ce::DocumentHighlight> line_hl;
    ce::IntRange covered = context.requested_line_range;
    if (detail::LanguageInternal::HasActivePrimaryForUri(*rt->Languages(), uri_)) {
      const TextPosition pos{
          static_cast<std::uint32_t>(caret.line),
          static_cast<std::uint32_t>(caret.column),
      };
      auto highlights = co_await rt->Languages()->DocumentHighlightsAsync(uri_, pos);
      if (receiver.IsCancelled()) {
        co_return;
      }
      for (const auto& h : highlights) {
        const std::size_t first_ln = h.range.start.line;
        const std::size_t last_ln = std::max<std::size_t>(first_ln, h.range.end.line);
        const ce::DocumentHighlightKind kind = ToEditorHighlightKind(h.kind);
        for (std::size_t ln = first_ln; ln <= last_ln && ln < context.total_line_count; ++ln) {
          const std::size_t width =
              context.document.IsValid() && ln < context.document.GetLineCount() ? context.document.GetLineColumns(ln) : 0U;
          const std::uint32_t start_col = (ln == first_ln) ? h.range.start.column : 0U;
          const std::uint32_t end_col =
              (ln == last_ln) ? std::min<std::uint32_t>(h.range.end.column, static_cast<std::uint32_t>(width))
                              : static_cast<std::uint32_t>(width);
          if (end_col > start_col) {
            line_hl[ln].push_back(ce::DocumentHighlight{
                .column = start_col,
                .length = end_col - start_col,
                .kind = kind,
            });
          }
        }
      }
      covered = ce::IntRange{0, static_cast<std::int32_t>(std::min<std::size_t>(
                                    context.total_line_count > 0 ? context.total_line_count - 1 : 0,
                                    static_cast<std::size_t>(INT32_MAX)))};
    } else {
      line_hl = FindWordOccurrencesInRange(context.document, caret, context.requested_line_range);
    }

    cached_highlights_ = std::move(line_hl);
    cached_doc_gen_ = context.document_generation;
    cached_text_rev_ = context.text_revision;
    cached_cursor_ = caret;
    covered_range_ = covered;
    last_applied_visible_ = visible;
    has_cache_ = true;

    ce::DecorationResult res;
    CopyVisibleLines(res.document_highlights, cached_highlights_, visible);
    (void)receiver.Accept(std::move(res));
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  std::string uri_;
  bool has_cache_ = false;
  std::uint64_t cached_doc_gen_ = 0;
  std::uint64_t cached_text_rev_ = 0;
  ce::TextPosition cached_cursor_{};
  ce::IntRange covered_range_{};
  ce::IntRange last_applied_visible_{};
  ce::LineDecorations<ce::DocumentHighlight> cached_highlights_;
};

/// Extracts an evaluatable identifier or member access chain (for example `foo`, `obj.bar`, `ptr->val`)
/// around `(line, utf16_col)` for paused-state hover evaluation.
std::string ExtractDebugHoverExpression(const ce::EditorController& controller, TextPosition pos) {
  const auto doc = controller.GetDocument();
  if (!doc || pos.line >= doc->GetLineCount()) {
    return {};
  }
  const std::string line = doc->GetLineText(pos.line);
  if (line.empty()) {
    return {};
  }
  std::size_t idx = Utf16OffsetToUtf8Byte(line, pos.column);
  if (idx >= line.size() && !line.empty()) {
    idx = line.size() - 1;
  }
  auto is_ident = [](char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) != 0 || c == '_';
  };
  if (idx < line.size() && !is_ident(line[idx])) {
    if (idx > 0 && is_ident(line[idx - 1])) {
      --idx;
    } else {
      return {};
    }
  }
  std::size_t end = idx;
  while (end < line.size() && is_ident(line[end])) {
    ++end;
  }
  std::size_t start = idx;
  while (start > 0) {
    if (is_ident(line[start - 1])) {
      --start;
    } else if (line[start - 1] == '.') {
      --start;
    } else if (start >= 2 && line[start - 2] == '-' && line[start - 1] == '>') {
      start -= 2;
    } else if (start >= 2 && line[start - 2] == ':' && line[start - 1] == ':') {
      start -= 2;
    } else {
      break;
    }
  }
  while (start < end && !is_ident(line[start])) {
    ++start;
  }
  if (end <= start || end - start > 120) {
    return {};
  }
  return line.substr(start, end - start);
}

bool IsAsciiIdentStart(char c) noexcept {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

bool IsAsciiIdentContinue(char c) noexcept {
  return IsAsciiIdentStart(c) || (c >= '0' && c <= '9');
}

char ToAsciiLower(char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool IsProseLanguage(std::string_view language_id) noexcept {
  return language_id.empty() || language_id == "plaintext" || language_id == "text" ||
         language_id == "markdown" || language_id == "log";
}

bool IsInLineCommentOrNonIncludeString(std::string_view line, std::size_t caret_byte,
    std::string_view language_id) noexcept {
  const std::size_t limit = std::min(caret_byte, line.size());
  std::size_t first_non_ws = 0;
  while (first_non_ws < limit && (line[first_non_ws] == ' ' || line[first_non_ws] == '\t')) {
    ++first_non_ws;
  }
  const std::string_view trimmed = line.substr(first_non_ws, limit - first_non_ws);
  const bool allow_string_completion =
      trimmed.starts_with("#include") || trimmed.starts_with("#import") ||
      trimmed.starts_with("import ") || trimmed.starts_with("from ") ||
      trimmed.find("require(") != std::string_view::npos;

  const bool hash_comment =
      language_id == "python" || language_id == "shell" || language_id == "bash" ||
      language_id == "sh" || language_id == "zsh" || language_id == "cmake" ||
      language_id == "yaml" || language_id == "yml" || language_id == "toml" ||
      language_id == "ruby" || language_id == "perl" || language_id == "dockerfile" ||
      language_id == "makefile";
  const bool dash_comment =
      language_id == "lua" || language_id == "sql" || language_id == "haskell";
  const bool track_single_quote =
      language_id == "javascript" || language_id == "typescript" || language_id == "jsx" ||
      language_id == "tsx" || language_id == "python" || language_id == "ruby" ||
      language_id == "shell" || language_id == "bash" || language_id == "sh" ||
      language_id == "lua" || language_id == "sql";

  bool in_double = false;
  bool in_single = false;
  bool escaped = false;
  for (std::size_t i = 0; i < limit; ++i) {
    const char c = line[i];
    if (in_double || in_single) {
      if (escaped) {
        escaped = false;
        continue;
      }
      if (c == '\\') {
        escaped = true;
        continue;
      }
      if (in_double && c == '"') {
        in_double = false;
      } else if (in_single && c == '\'') {
        in_single = false;
      }
      continue;
    }
    if (c == '"') {
      in_double = true;
      continue;
    }
    if (track_single_quote && c == '\'') {
      in_single = true;
      continue;
    }
    if (hash_comment && c == '#') {
      return true;
    }
    if (dash_comment && c == '-' && i + 1 < limit && line[i + 1] == '-') {
      return true;
    }
    if (!hash_comment && !dash_comment && c == '/' && i + 1 < limit && line[i + 1] == '/') {
      return true;
    }
  }
  return (in_double || in_single) && !allow_string_completion;
}

std::string ExtractIdentifierPrefix(std::string_view line_utf8, std::uint32_t cursor_utf16_col,
    std::uint32_t& out_start_utf16_col, std::size_t& out_caret_byte) {
  out_caret_byte = Utf16OffsetToUtf8Byte(line_utf8, cursor_utf16_col);
  std::size_t start_byte = out_caret_byte;
  while (start_byte > 0 && IsAsciiIdentContinue(line_utf8[start_byte - 1])) {
    --start_byte;
  }
  const std::uint32_t ascii_len = static_cast<std::uint32_t>(out_caret_byte - start_byte);
  out_start_utf16_col = cursor_utf16_col >= ascii_len ? (cursor_utf16_col - ascii_len) : 0U;
  return std::string(line_utf8.substr(start_byte, out_caret_byte - start_byte));
}

std::string CleanCompletionLabel(std::string_view raw) {
  constexpr std::string_view kBulletUtf8 = "\xE2\x80\xA2";
  std::string_view s = raw;
  if (s.starts_with(kBulletUtf8)) {
    s.remove_prefix(kBulletUtf8.size());
  }
  if (s.starts_with(" ")) {
    s.remove_prefix(1);
  }
  if (s.starts_with(kBulletUtf8)) {
    s.remove_prefix(kBulletUtf8.size());
    if (s.starts_with(" ")) {
      s.remove_prefix(1);
    }
  }
  return std::string(s);
}

std::string FormatZeroPaddedIndex(std::size_t index) {
  std::string digits = std::to_string(index);
  if (digits.size() < 6U) {
    digits.insert(digits.begin(), 6U - digits.size(), '0');
  }
  return digits;
}

std::optional<int> ScoreCompletionMatch(std::string_view query, std::string_view candidate) noexcept {
  if (query.empty()) {
    return 0;
  }
  if (candidate.empty() || candidate.size() < query.size()) {
    return std::nullopt;
  }
  if (candidate.starts_with(query)) {
    return candidate.size() == query.size() ? 0 : 1;
  }
  bool ci_prefix = true;
  for (std::size_t i = 0; i < query.size(); ++i) {
    if (ToAsciiLower(candidate[i]) != ToAsciiLower(query[i])) {
      ci_prefix = false;
      break;
    }
  }
  if (ci_prefix) {
    return 2;
  }

  auto is_boundary = [&](std::size_t pos) noexcept -> bool {
    if (pos == 0) {
      return true;
    }
    const char prev = candidate[pos - 1];
    const char cur = candidate[pos];
    if (prev == '_' || prev == '-' || prev == ':' || prev == '.' || prev == '/' || prev == ' ') {
      return true;
    }
    return (prev >= 'a' && prev <= 'z') && (cur >= 'A' && cur <= 'Z');
  };

  std::size_t qi = 0;
  std::size_t last_match = std::string_view::npos;
  bool all_boundary_or_contiguous = true;
  for (std::size_t ci = 0; ci < candidate.size() && qi < query.size(); ++ci) {
    if (ToAsciiLower(candidate[ci]) == ToAsciiLower(query[qi])) {
      const bool contiguous = (last_match != std::string_view::npos && ci == last_match + 1U);
      if (!contiguous && !is_boundary(ci)) {
        all_boundary_or_contiguous = false;
      }
      last_match = ci;
      ++qi;
    }
  }
  if (qi < query.size()) {
    return std::nullopt;
  }
  return all_boundary_or_contiguous ? 3 : 4;
}

std::vector<std::string_view> KeywordsForLanguage(std::string_view language_id) {
  if (language_id == "cpp" || language_id == "c" || language_id == "objc" || language_id == "objcpp") {
    return {"auto", "bool", "break", "case", "catch", "char", "class", "co_await", "co_return",
            "co_yield", "concept", "const", "constexpr", "continue", "default", "delete", "do",
            "double", "else", "enum", "explicit", "false", "final", "float", "for", "friend",
            "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "nullptr",
            "operator", "override", "private", "protected", "public", "requires", "return", "short",
            "signed", "sizeof", "static", "static_assert", "struct", "switch", "template", "this",
            "throw", "true", "try", "typedef", "typename", "union", "unsigned", "using", "virtual",
            "void", "volatile", "while"};
  }
  if (language_id == "python") {
    return {"False", "None", "True", "and", "as", "assert", "async", "await", "break", "class",
            "continue", "def", "del", "elif", "else", "except", "finally", "for", "from", "global",
            "if", "import", "in", "is", "lambda", "match", "nonlocal", "not", "or", "pass", "raise",
            "return", "try", "while", "with", "yield"};
  }
  if (language_id == "javascript" || language_id == "typescript" || language_id == "jsx" || language_id == "tsx") {
    return {"as", "async", "await", "boolean", "break", "case", "catch", "class", "const", "continue",
            "default", "delete", "do", "else", "enum", "export", "extends", "false", "finally", "for",
            "from", "function", "if", "implements", "import", "in", "instanceof", "interface", "let",
            "new", "null", "number", "of", "private", "protected", "public", "readonly", "return",
            "static", "string", "super", "switch", "this", "throw", "true", "try", "type", "typeof",
            "undefined", "var", "void", "while", "yield"};
  }
  if (language_id == "rust") {
    return {"as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", "enum",
            "extern", "false", "fn", "for", "if", "impl", "in", "let", "loop", "match", "mod",
            "move", "mut", "pub", "ref", "return", "self", "Self", "static", "struct", "super",
            "trait", "true", "type", "unsafe", "use", "where", "while"};
  }
  if (language_id == "go") {
    return {"break", "case", "chan", "const", "continue", "default", "defer", "else", "fallthrough",
            "false", "for", "func", "go", "goto", "if", "import", "interface", "map", "nil",
            "package", "range", "return", "select", "struct", "switch", "true", "type", "var"};
  }
  if (language_id == "java" || language_id == "kotlin") {
    return {"abstract", "boolean", "break", "case", "catch", "class", "continue", "default", "do",
            "else", "enum", "extends", "false", "final", "finally", "for", "fun", "if", "implements",
            "import", "interface", "new", "null", "object", "override", "package", "private",
            "protected", "public", "return", "static", "super", "switch", "this", "throw", "true",
            "try", "val", "var", "void", "when", "while"};
  }
  if (language_id == "cmake") {
    return {"add_custom_command", "add_custom_target", "add_executable", "add_library",
            "add_subdirectory", "cmake_minimum_required", "else", "elseif", "endforeach",
            "endfunction", "endif", "endmacro", "endwhile", "FetchContent_Declare",
            "FetchContent_MakeAvailable", "file", "find_package", "foreach", "function", "if",
            "include", "install", "list", "macro", "message", "option", "project", "set",
            "set_target_properties", "string", "target_compile_definitions",
            "target_compile_features", "target_compile_options", "target_include_directories",
            "target_link_libraries", "target_sources", "while"};
  }
  if (language_id == "shell" || language_id == "bash" || language_id == "sh" || language_id == "zsh") {
    return {"case", "do", "done", "elif", "else", "esac", "export", "fi", "for", "function", "if",
            "in", "local", "return", "then", "until", "while"};
  }
  if (language_id == "swift") {
    return {"actor", "async", "await", "break", "case", "catch", "class", "continue", "default",
            "defer", "do", "else", "enum", "extension", "false", "for", "func", "guard", "if",
            "import", "in", "init", "let", "nil", "private", "protocol", "public", "return", "self",
            "static", "struct", "switch", "throw", "throws", "true", "try", "var", "where", "while"};
  }
  if (language_id == "lua") {
    return {"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
            "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while"};
  }
  return {};
}

ce::CompletionResult BuildLocalFallbackCompletions(const ce::EditorController& controller, std::size_t caret_line,
    std::uint32_t prefix_start_col, std::uint32_t caret_col, std::size_t caret_byte, std::string_view prefix,
    std::string_view language_id) {
  ce::CompletionResult out;
  constexpr std::size_t kMaxScanRadius = 300;
  constexpr std::size_t kMaxFallbackItems = 60;

  std::unordered_set<std::string> seen;
  struct Candidate final {
    std::string word;
    ce::CompletionItemKind kind;
    int score;
    bool is_keyword;
    std::size_t line_distance;
  };
  std::vector<Candidate> candidates;

  if (const auto doc = controller.GetDocument()) {
    const std::size_t total_lines = doc->GetLineCount();
    const std::size_t start_line = caret_line > kMaxScanRadius ? (caret_line - kMaxScanRadius) : 0U;
    const std::size_t end_line = std::min(total_lines, caret_line + kMaxScanRadius + 1U);
    const std::size_t prefix_start_byte = caret_byte >= prefix.size() ? (caret_byte - prefix.size()) : 0U;
    for (std::size_t ln = start_line; ln < end_line; ++ln) {
      const std::string line = doc->GetLineText(ln);
      std::size_t i = 0;
      while (i < line.size()) {
        if (!IsAsciiIdentStart(line[i])) {
          ++i;
          continue;
        }
        const std::size_t word_start = i;
        while (i < line.size() && IsAsciiIdentContinue(line[i])) {
          ++i;
        }
        const std::size_t word_len = i - word_start;
        if (word_len < 3U || word_len > 96U) {
          continue;
        }
        if (ln == caret_line && word_start == prefix_start_byte && i == caret_byte) {
          continue;
        }
        const std::string_view word_view(line.data() + word_start, word_len);
        const auto score = ScoreCompletionMatch(prefix, word_view);
        if (!score) {
          continue;
        }
        std::string word(word_view);
        if (!seen.insert(word).second) {
          continue;
        }
        const std::size_t dist = ln > caret_line ? (ln - caret_line) : (caret_line - ln);
        candidates.push_back(Candidate{
            .word = std::move(word),
            .kind = ce::CompletionItemKind::Text,
            .score = *score,
            .is_keyword = false,
            .line_distance = dist,
        });
      }
    }
  }

  for (const std::string_view kw : KeywordsForLanguage(language_id)) {
    const auto score = ScoreCompletionMatch(prefix, kw);
    if (!score) {
      continue;
    }
    std::string word(kw);
    if (!seen.insert(word).second) {
      continue;
    }
    candidates.push_back(Candidate{
        .word = std::move(word),
        .kind = ce::CompletionItemKind::Keyword,
        .score = *score,
        .is_keyword = true,
        .line_distance = 0,
    });
  }

  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) {
      return a.score < b.score;
    }
    if (a.is_keyword != b.is_keyword) {
      return a.is_keyword;
    }
    if (a.line_distance != b.line_distance) {
      return a.line_distance < b.line_distance;
    }
    return a.word < b.word;
  });
  if (candidates.size() > kMaxFallbackItems) {
    candidates.resize(kMaxFallbackItems);
  }

  out.items.reserve(candidates.size());
  for (std::size_t idx = 0; idx < candidates.size(); ++idx) {
    auto& cand = candidates[idx];
    ce::CompletionItem ci;
    ci.label = cand.word;
    ci.detail = cand.is_keyword ? "keyword" : "word";
    ci.kind = cand.kind;
    ci.sort_key = FormatZeroPaddedIndex(idx);
    if (prefix_start_col < caret_col) {
      ci.text_edit = ce::TextEdit{
          ce::TextRange{
              ce::TextPosition{caret_line, prefix_start_col},
              ce::TextPosition{caret_line, caret_col},
          },
          cand.word,
      };
    } else {
      ci.insert_text = cand.word;
    }
    out.items.push_back(std::move(ci));
  }
  return out;
}

[[huxerui::composable]]
View IdeCompletionRowView(ce::CompletionItem item, bool selected) {
  const auto& theme = UseTheme();
  const auto pal = UseIdePalette(theme);
  const bool is_dark = theme.brightness == ThemeBrightness::Dark;

  std::string_view badge_glyph = "T";
  Color badge_accent = pal.muted_text;
  switch (item.kind) {
    case ce::CompletionItemKind::Keyword:
      badge_glyph = "K";
      badge_accent = pal.icon_accent_coral;
      break;
    case ce::CompletionItemKind::Function:
      badge_glyph = "f";
      badge_accent = pal.icon_doc_violet;
      break;
    case ce::CompletionItemKind::Variable:
      badge_glyph = "v";
      badge_accent = pal.icon_code_blue;
      break;
    case ce::CompletionItemKind::Class:
      badge_glyph = "C";
      badge_accent = pal.icon_data_amber;
      break;
    case ce::CompletionItemKind::Interface:
      badge_glyph = "I";
      badge_accent = pal.icon_build_green;
      break;
    case ce::CompletionItemKind::Module:
      badge_glyph = "M";
      badge_accent = pal.icon_build_green;
      break;
    case ce::CompletionItemKind::Property:
      badge_glyph = "p";
      badge_accent = pal.icon_code_blue;
      break;
    case ce::CompletionItemKind::Snippet:
      badge_glyph = "{}";
      badge_accent = pal.icon_data_amber;
      break;
    case ce::CompletionItemKind::Text:
      badge_glyph = "T";
      badge_accent = pal.muted_text;
      break;
  }

  const bool has_auto_import = !item.additional_text_edits.empty();
  const Color detail_color = selected ? WithAlpha(theme.colors.on_surface, 0.72F) : pal.muted_text;

  return Row {
    Row {
      Text(std::string(badge_glyph))
          .Style({Font::Monospace(badge_glyph.size() > 1U ? 9.0F : 10.5F).WithWeight(FontWeight::Bold), badge_accent})
          .LineLimit(1),
    }.With(
        Frame{.width = 18.0F, .height = 18.0F},
        MainAlign(MainAxisAlignment::Center),
        CrossAlign(CrossAxisAlignment::Center),
        Background(WithAlpha(badge_accent, is_dark ? 0.22F : 0.14F)),
        CornerRadius(4.0F)
    ),
    Text(std::move(item.label))
        .Style({Font::Monospace(12.5F).WithWeight(selected ? FontWeight::Medium : FontWeight::Regular),
                theme.colors.on_surface})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis)
        .With(Grow()),
    has_auto_import
        ? Row {
            Text("+")
                .Style({Font::Monospace(10.0F).WithWeight(FontWeight::Bold), pal.icon_build_green})
                .LineLimit(1),
          }.With(
              Padding(EdgeInsets::Symmetric(4.0F, 1.0F)),
              MainAlign(MainAxisAlignment::Center),
              CrossAlign(CrossAxisAlignment::Center),
              Background(WithAlpha(pal.icon_build_green, is_dark ? 0.20F : 0.13F)),
              CornerRadius(3.0F)
          )
        : View{},
    item.detail.empty()
        ? View{}
        : Text(std::move(item.detail))
              .Style({Font::System(11.0F), detail_color})
              .Align(TextAlign::Trailing)
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Frame{.max_width = 140.0F}),
  }.With(
      Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Focusable(false)
  );
}

std::string SummarizeAutoImportEdit(const std::vector<ce::TextEdit>& edits) {
  for (const auto& ed : edits) {
    std::string_view sv(ed.new_text);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
      sv.remove_prefix(1);
    }
    if (sv.empty()) {
      continue;
    }
    if (const std::size_t nl = sv.find_first_of("\r\n"); nl != std::string_view::npos) {
      sv = sv.substr(0, nl);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
      sv.remove_suffix(1);
    }
    if (!sv.empty()) {
      return std::string(sv);
    }
  }
  return {};
}

[[huxerui::composable]]
View IdeCompletionDocView(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::string language_id,
    ce::CompletionItem item) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const auto& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_dark = theme.brightness == ThemeBrightness::Dark;

  std::vector<View> sections;

  if (!item.detail.empty()) {
    sections.push_back(
        Text(item.detail)
            .Style({Font::Monospace(11.5F).WithWeight(FontWeight::Medium), theme.colors.on_surface})
            .With(Focusable(false))
    );
  }

  const std::string auto_import = SummarizeAutoImportEdit(item.additional_text_edits);
  if (!auto_import.empty()) {
    sections.push_back(
        Row {
          Text("Auto-import")
              .Style({Font::System(10.5F).WithWeight(FontWeight::SemiBold), pal.icon_build_green})
              .LineLimit(1),
          Text(auto_import)
              .Style({Font::Monospace(11.0F), theme.colors.on_surface})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Grow()),
        }.With(
            Padding(EdgeInsets::Symmetric(7.0F, 4.0F)),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Center),
            Background(WithAlpha(pal.icon_build_green, is_dark ? 0.14F : 0.09F)),
            CornerRadius(5.0F),
            Focusable(false)
        )
    );
  }

  if (!item.documentation.empty()) {
    if (!sections.empty()) {
      sections.push_back(Column {}.With(Frame{.height = 1.0F}, Background{pal.hairline}));
    }
#if defined(HUXERUI_IDE_HAS_MARKDOWN)
    bool rendered_md = false;
    try {
      auto md_doc = markdown::ParseMarkdown(item.documentation, markdown::ParseOptions::GitHub());
      auto md_opts = BuildIdeMarkdownOptions(
          std::move(runtime), theme, wb_style, pal, /*compact_hover=*/true, std::move(uri), std::move(language_id));
      md_opts.selectable = false;
      sections.push_back(markdown::Markdown(std::move(md_doc), std::move(md_opts)).With(Focusable(false)));
      rendered_md = true;
    } catch (...) {
    }
    if (!rendered_md) {
      sections.push_back(
          Text(item.documentation)
              .Style({Font::System(12.0F), theme.colors.on_surface})
              .With(Focusable(false))
      );
    }
#else
    (void)runtime;
    (void)uri;
    (void)language_id;
    sections.push_back(
        Text(item.documentation)
            .Style({Font::System(12.0F), theme.colors.on_surface})
            .With(Focusable(false))
    );
#endif
  }

  return Column(std::move(sections)).With(
      Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Focusable(false)
  );
}

/// Bridges LanguageManager completion queries and local buffer fallback into CodeEditor's CompletionProvider pipeline.
class IdeLanguageCompletionProvider final : public ce::CompletionProvider {
public:
  IdeLanguageCompletionProvider(std::weak_ptr<IdeRuntime> runtime, ce::EditorController controller, std::string uri,
      std::string language_id)
      : runtime_(std::move(runtime)),
        controller_(std::move(controller)),
        uri_(std::move(uri)),
        language_id_(std::move(language_id)) {}

  bool IsTriggerCharacter(std::string_view character) const override {
    auto rt = runtime_.lock();
    if (!rt || character.empty()) {
      return false;
    }
    if (character.size() == 1U && IsAsciiIdentStart(character[0])) {
      if (detail::LanguageInternal::HasActivePrimaryForUri(*rt->Languages(), uri_)) {
        return true;
      }
      return !IsProseLanguage(language_id_);
    }
    const auto triggers = rt->Languages()->TriggerCharactersForLanguage(language_id_);
    for (const auto& t : triggers) {
      if (t == character) {
        return true;
      }
    }
    return false;
  }

  bool NeedsLineText() const noexcept override { return true; }

  Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext context) override {
    ce::CompletionResult out;
    auto rt = runtime_.lock();
    if (!rt) {
      co_return out;
    }

    const std::size_t caret_line = context.cursor_position.line;
    const std::uint32_t caret_col = static_cast<std::uint32_t>(context.cursor_position.column);
    std::uint32_t prefix_start_col = caret_col;
    std::size_t caret_byte = 0;
    const std::string prefix = ExtractIdentifierPrefix(context.line_text, caret_col, prefix_start_col, caret_byte);

    const bool has_lsp = detail::LanguageInternal::HasActivePrimaryForUri(*rt->Languages(), uri_);
    const auto server_triggers = has_lsp
                                     ? rt->Languages()->TriggerCharactersForLanguage(language_id_)
                                     : std::vector<std::string>{};
    auto is_server_trigger = [&](std::string_view ch) {
      if (ch.empty()) {
        return false;
      }
      for (const auto& t : server_triggers) {
        if (t == ch) {
          return true;
        }
      }
      return false;
    };

    const bool triggered_by_server_char =
        context.trigger_kind == ce::CompletionTriggerKind::Character && is_server_trigger(context.trigger_character);
    const bool prev_char_is_server_trigger =
        caret_byte > 0 && caret_byte <= context.line_text.size() &&
        is_server_trigger(std::string_view(context.line_text).substr(caret_byte - 1U, 1U));

    if (context.trigger_kind == ce::CompletionTriggerKind::Retrigger) {
      if (prefix.empty() && !prev_char_is_server_trigger) {
        co_return out;
      }
      if (!has_lsp && prefix.size() < 2U) {
        co_return out;
      }
    } else if (context.trigger_kind == ce::CompletionTriggerKind::Character && !triggered_by_server_char) {
      if (prefix.empty()) {
        co_return out;
      }
      if (IsInLineCommentOrNonIncludeString(context.line_text, caret_byte, language_id_)) {
        co_return out;
      }
      if (!has_lsp && prefix.size() < 2U) {
        co_return out;
      }
    }

    if (!has_lsp) {
      co_return BuildLocalFallbackCompletions(
          controller_, caret_line, prefix_start_col, caret_col, caret_byte, prefix, language_id_);
    }

    const TextPosition pos{static_cast<std::uint32_t>(caret_line), caret_col};
    int lsp_trigger_kind = 1;
    std::optional<std::string> lsp_trig_char;
    if (triggered_by_server_char) {
      lsp_trigger_kind = 2;
      lsp_trig_char = context.trigger_character;
    } else if (context.trigger_kind == ce::CompletionTriggerKind::Retrigger) {
      lsp_trigger_kind = 3;
    }

    auto detailed = co_await detail::LanguageInternal::CompleteDetailedAsync(
        *rt->Languages(), uri_, pos, lsp_trigger_kind, std::move(lsp_trig_char));
    out.is_incomplete = detailed.is_incomplete;
    out.items.reserve(detailed.items.size());

    for (std::size_t idx = 0; idx < detailed.items.size(); ++idx) {
      auto& entry = detailed.items[idx];
      auto& it = entry.item;
      std::string display_label = CleanCompletionLabel(it.label);
      if (display_label.empty()) {
        continue;
      }
      int match_score = 0;
      if (!prefix.empty()) {
        const std::string_view primary_target =
            !it.filter_text.empty() ? std::string_view(it.filter_text) : std::string_view(display_label);
        auto score = ScoreCompletionMatch(prefix, primary_target);
        if (!score && !it.filter_text.empty()) {
          score = ScoreCompletionMatch(prefix, display_label);
        }
        if (!score) {
          continue;
        }
        match_score = *score;
      }

      ce::CompletionItem ci;
      ci.label = display_label;
      ci.detail = std::move(it.detail);
      ci.documentation = std::move(it.documentation);
      ci.filter_text = std::move(it.filter_text);
      ci.kind = ToEditorCompletionKind(it.kind);
      ci.insert_text_format =
          it.is_snippet ? ce::InsertTextFormat::Snippet : ce::InsertTextFormat::PlainText;

      const std::string base_rank = it.sort_text.empty() ? FormatZeroPaddedIndex(idx) : it.sort_text;
      ci.sort_key = prefix.empty() ? base_rank : (std::to_string(match_score) + ":" + base_rank);

      if (it.text_edit) {
        ci.text_edit = ce::TextEdit{
            ce::TextRange{
                ce::TextPosition{it.text_edit->range.start.line, it.text_edit->range.start.column},
                ce::TextPosition{it.text_edit->range.end.line, it.text_edit->range.end.column},
            },
            std::move(it.text_edit->new_text),
        };
      } else {
        std::string insert_str = !it.insert_text.empty() ? std::move(it.insert_text) : display_label;
        if (prefix_start_col < caret_col) {
          ci.text_edit = ce::TextEdit{
              ce::TextRange{
                  ce::TextPosition{caret_line, prefix_start_col},
                  ce::TextPosition{caret_line, caret_col},
              },
              std::move(insert_str),
          };
        } else {
          ci.insert_text = std::move(insert_str);
        }
      }

      if (!it.additional_text_edits.empty()) {
        ci.additional_text_edits.reserve(it.additional_text_edits.size());
        for (auto& ed : it.additional_text_edits) {
          ci.additional_text_edits.push_back(ce::TextEdit{
              ce::TextRange{
                  ce::TextPosition{ed.range.start.line, ed.range.start.column},
                  ce::TextPosition{ed.range.end.line, ed.range.end.column},
              },
              std::move(ed.new_text),
          });
        }
      }

      if (detailed.supports_resolve && !detailed.provider_id.empty() && !entry.resolve_payload_json.empty()) {
        ci.resolve = [weak_rt = runtime_, provider_id = detailed.provider_id,
                      raw_json = std::move(entry.resolve_payload_json)]() -> Task<ce::CompletionDetails> {
          ce::CompletionDetails resolved_out;
          auto rt_inner = weak_rt.lock();
          if (!rt_inner) {
            co_return resolved_out;
          }
          auto details = co_await detail::LanguageInternal::ResolveCompletionItemAsync(
              *rt_inner->Languages(), provider_id, raw_json);
          if (details) {
            resolved_out.detail = std::move(details->detail);
            resolved_out.documentation = std::move(details->documentation);
            resolved_out.additional_text_edits.reserve(details->additional_text_edits.size());
            for (auto& ed : details->additional_text_edits) {
              resolved_out.additional_text_edits.push_back(ce::TextEdit{
                  ce::TextRange{
                      ce::TextPosition{ed.range.start.line, ed.range.start.column},
                      ce::TextPosition{ed.range.end.line, ed.range.end.column},
                  },
                  std::move(ed.new_text),
              });
            }
          }
          co_return resolved_out;
        };
      }

      out.items.push_back(std::move(ci));
    }

    constexpr std::size_t kMaxLspCompletionItems = 120;
    if (out.items.size() > kMaxLspCompletionItems) {
      std::partial_sort(
          out.items.begin(),
          out.items.begin() + static_cast<std::ptrdiff_t>(kMaxLspCompletionItems),
          out.items.end(),
          [](const ce::CompletionItem& a, const ce::CompletionItem& b) {
            const auto& ka = a.sort_key.empty() ? a.label : a.sort_key;
            const auto& kb = b.sort_key.empty() ? b.label : b.sort_key;
            return ka < kb;
          }
      );
      out.items.resize(kMaxLspCompletionItems);
    }

    co_return out;
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  ce::EditorController controller_;
  std::string uri_;
  std::string language_id_;
};

struct DebugHoverEval final {
  std::string expression;
  std::string value;
  std::string type;

  bool operator==(const DebugHoverEval&) const = default;
};

struct HoverOverlayPayload final {
  std::optional<DebugHoverEval> debug_eval;
  std::vector<sdk::Diagnostic> diagnostics;
  std::string markdown;
  TextPosition position{};
  std::optional<Point> anchor_offset;
  bool from_mouse = false;

  bool operator==(const HoverOverlayPayload&) const = default;
};

struct SignatureOverlayPayload final {
  sdk::SignatureHelp help;
  std::uint32_t active_signature = 0;
  std::uint32_t trigger_line = 0;
  std::optional<Point> anchor_offset;

  bool operator==(const SignatureOverlayPayload&) const = default;
};

struct LocationsOverlayPayload final {
  std::string title;
  std::vector<sdk::Location> locations;

  bool operator==(const LocationsOverlayPayload&) const = default;
};

[[huxerui::composable]]
View EditorHoverCard(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::string language_id,
    std::optional<HoverOverlayPayload> hover_state, std::function<void(std::string)> on_add_watch,
    std::function<void(TextPosition)> on_quick_fix, std::function<void(bool)> on_card_hover,
    std::function<void()> on_close) {
  if (!hover_state) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto plus_icon = ResolveIdeIcon("plus", 12.0F);
  const auto spark_icon = ResolveIdeIcon("sparkles", 11.5F);
  const auto close_icon = ResolveIdeIcon("close", 11.5F);
  const auto menu = UseMenu();
  const auto clipboard = TryUseClipboard();

  std::vector<View> sections;
  std::string hover_copy_text;
  auto append_copy_part = [&hover_copy_text](std::string_view part) {
    if (part.empty()) {
      return;
    }
    if (!hover_copy_text.empty()) {
      hover_copy_text += "\n\n";
    }
    hover_copy_text.append(part);
  };

  namespace s = ::huxerui_ide::strings;
  if (hover_state->debug_eval) {
    const auto& ev = *hover_state->debug_eval;
    append_copy_part(ev.expression + " = " + ev.value + (ev.type.empty() ? "" : (" (" + ev.type + ")")));
    const std::string add_watch_tip = UseIdeFormat(StringVariant::Format(s::editor_add_watch_fmt, ev.expression),
        "Add '" + ev.expression + "' to Watch");
    sections.push_back(
        Column {
          Row {
            Text(ev.expression)
                .Style(TextStyle{.font = Font::Monospace(11.5F).WithWeight(FontWeight::SemiBold),
                                 .foreground = theme.colors.primary})
                .LineLimit(1)
                .Overflow(TextOverflow::Ellipsis)
                .With(Grow()),
            !ev.type.empty()
                ? View(Text(ev.type)
                           .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                           .LineLimit(1)
                           .Overflow(TextOverflow::Ellipsis))
                : View{},
            on_add_watch && plus_icon
                ? View(IconButton(*plus_icon, UseIdeString(s::debug_add_watch, "Add to Watch"))
                           .With(Tooltip(add_watch_tip))
                           .OnClick([on_add_watch, expr = ev.expression] { on_add_watch(expr); }))
                : View{},
          }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
          ScrollView(
              Text(ev.value)
                  .Style(TextStyle{.font = Font::Monospace(12.0F), .foreground = theme.colors.on_surface})
          ).ScrollAxis(Axis::Horizontal),
        }.With(
            Padding(EdgeInsets::Symmetric(9.0F, 7.0F)),
            Spacing(4.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            Background{WithAlpha(theme.colors.primary, dark ? 0.13F : 0.075F)},
            Border(WithAlpha(theme.colors.primary, dark ? 0.28F : 0.22F), 1.0F),
            CornerRadius(6.0F)
        )
    );
  }

  if (!hover_state->diagnostics.empty()) {
    std::vector<View> diag_cards;
    diag_cards.reserve(hover_state->diagnostics.size() + 1U);
    for (const auto& d : hover_state->diagnostics) {
      append_copy_part(d.message);
      const Color accent =
          d.severity == sdk::DiagnosticSeverity::Error
              ? pal.git_deleted
              : (d.severity == sdk::DiagnosticSeverity::Warning ? pal.git_warning : theme.colors.primary);
      std::string meta;
      if (!d.source.empty()) {
        meta = d.source;
      }
      std::string code_str;
      if (const auto* s = std::get_if<std::string>(&d.code); s && !s->empty()) {
        code_str = *s;
      } else if (const auto* n = std::get_if<std::int32_t>(&d.code)) {
        code_str = std::to_string(*n);
      }
      if (!code_str.empty()) {
        if (!meta.empty()) {
          meta += " · ";
        }
        meta += code_str;
      }
      diag_cards.push_back(
          Row {
            Column {}.With(Frame{.width = 2.5F}, Background{accent}),
            Column {
              Text(d.message)
                  .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface}),
              !meta.empty()
                  ? View(Text(std::move(meta))
                             .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                             .LineLimit(1)
                             .Overflow(TextOverflow::Ellipsis))
                  : View{},
            }.With(
                Padding(EdgeInsets::Symmetric(8.0F, 5.0F)),
                Spacing(2.0F),
                CrossAlign(CrossAxisAlignment::Stretch),
                Grow()
            ),
          }.With(
              CrossAlign(CrossAxisAlignment::Stretch),
              Background{WithAlpha(accent, dark ? 0.11F : 0.065F)},
              Border(WithAlpha(accent, dark ? 0.22F : 0.16F), 1.0F),
              CornerRadius(5.0F)
          )
      );
    }
    if (on_quick_fix) {
      const TextPosition fix_pos = hover_state->position;
      diag_cards.push_back(
          Row {
            Row {
              spark_icon
                  ? View(Image(*spark_icon).Tint(theme.colors.primary).With(Frame{.width = 11.5F, .height = 11.5F}))
                  : View{},
              Text(UseIdeString(s::editor_quick_fix_ellipsis, "Quick Fix..."))
                  .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium),
                                   .foreground = theme.colors.primary}),
            }.With(
                Frame{.height = 22.0F},
                Padding(EdgeInsets::Symmetric(7.0F, 0.0F)),
                Spacing(4.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background{WithAlpha(theme.colors.primary, dark ? 0.14F : 0.085F)},
                CornerRadius(4.0F),
                PointerCursor(PointerCursorKind::Hand)
            )
                .OnClick([on_quick_fix, fix_pos] { on_quick_fix(fix_pos); }),
            Spacer(),
          }.With(CrossAlign(CrossAxisAlignment::Center))
      );
    }
    sections.push_back(
        Column(std::move(diag_cards)).With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Stretch))
    );
  }

  if (!hover_state->markdown.empty()) {
    append_copy_part(hover_state->markdown);
    if (!sections.empty()) {
      sections.push_back(Column {}.With(Frame{.height = 1.0F}, Background{pal.hairline}));
    }
#if defined(HUXERUI_IDE_HAS_MARKDOWN)
    bool rendered_md = false;
    try {
      auto md_doc = markdown::ParseMarkdown(hover_state->markdown, markdown::ParseOptions::GitHub());
      auto md_opts = BuildIdeMarkdownOptions(
          runtime, theme, wb_style, pal, /*compact_hover=*/true, std::move(uri), std::move(language_id));
      sections.push_back(markdown::Markdown(std::move(md_doc), std::move(md_opts)));
      rendered_md = true;
    } catch (...) {
    }
    if (!rendered_md) {
      sections.push_back(
          Text(hover_state->markdown)
              .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
      );
    }
#else
    (void)runtime;
    (void)uri;
    (void)language_id;
    sections.push_back(
        Text(hover_state->markdown)
            .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
    );
#endif
  }

  View body = ScrollView(Column(std::move(sections)).With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Stretch)))
                  .With(Frame{.max_height = 280.0F}, ScrollBar());

  View card_content = std::move(body);
  if (!hover_state->from_mouse && close_icon) {
    // Explicit keyboard hover keeps a subtle corner close icon without adding a dedicated title bar.
    card_content = Stack {
      std::move(card_content),
      IconButton(*close_icon, "Close Hover")
          .OnClick(std::move(on_close))
          .With(Align(HorizontalAlignment::End, VerticalAlignment::Start)),
    };
  }

  View card = Column {
    std::move(card_content),
  }.With(
      Frame{.min_width = 180.0F, .max_width = 500.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 8.0F)),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 6.0F : 9.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.50F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 20.0F}
  ).Key("editor-hover-card");

  if (!hover_copy_text.empty()) {
    card = std::move(card).On<ViewEvents::ContextMenuRequested>(
        [runtime, menu, clipboard, text = std::move(hover_copy_text)](Point pt) {
          namespace s = ::huxerui_ide::strings;
          std::vector<MenuEntry> entries;
          entries.push_back(MakeIdeMenuItem(
              "copy", GetIdeString(runtime.get(), s::editor_hover_copy, "Copy Hover Details"),
              [runtime, clipboard, text] { CopyTextWithFeedback(runtime, clipboard, text, "hover details"); }));
          menu.ShowAt(pt, std::move(entries));
        });
  }

  if (on_card_hover) {
    card = std::move(card).On<ViewEvents::Hover>([on_card_hover](const HoverEvent& ev) {
      if (ev.type == HoverEventType::Enter) {
        on_card_hover(true);
      } else if (ev.type == HoverEventType::Leave) {
        on_card_hover(false);
      }
    });
  }
  return card;
}

[[huxerui::composable]]
View EditorSignatureHelpCard(std::optional<SignatureOverlayPayload> sig_state,
    std::function<void(std::uint32_t)> on_select_signature, std::function<void()> on_close) {
  if (!sig_state || sig_state->help.signatures.empty()) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto close_icon = ResolveIdeIcon("close", 12.0F);
  const auto up_icon = ResolveIdeIcon("chevron_up", 11.5F);
  const auto down_icon = ResolveIdeIcon("chevron_down", 11.5F);

  const std::uint32_t sig_count = static_cast<std::uint32_t>(sig_state->help.signatures.size());
  const std::uint32_t active_idx = std::min(sig_state->active_signature, sig_count - 1U);
  const sdk::SignatureInfo& sig = sig_state->help.signatures[active_idx];
  const std::uint32_t active_param = sig.active_parameter.value_or(sig_state->help.active_parameter);

  std::size_t hl_start = std::string::npos;
  std::size_t hl_end = std::string::npos;
  std::string active_param_doc;
  if (active_param < sig.parameters.size()) {
    const auto& p = sig.parameters[active_param];
    active_param_doc = p.documentation;
    if (p.label_end > p.label_start) {
      hl_start = Utf16OffsetToUtf8Byte(sig.label, p.label_start);
      hl_end = Utf16OffsetToUtf8Byte(sig.label, p.label_end);
    } else if (!p.label.empty()) {
      const std::size_t open_paren = sig.label.find('(');
      const std::size_t search_from = (open_paren == std::string::npos) ? 0U : open_paren + 1U;
      const std::size_t found = sig.label.find(p.label, search_from);
      if (found != std::string::npos) {
        hl_start = found;
        hl_end = found + p.label.size();
      }
    }
  }

  View sig_label_view;
  const TextStyle base_mono{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface};
  if (hl_start != std::string::npos && hl_end > hl_start && hl_end <= sig.label.size()) {
    std::vector<TextSpan> spans;
    if (hl_start > 0) {
      spans.emplace_back(sig.label.substr(0, hl_start));
    }
    spans.push_back(TextSpan(sig.label.substr(hl_start, hl_end - hl_start))
                        .Style(TextSpanStyle{
                            .font_weight = FontWeight::Bold,
                            .foreground = theme.colors.primary,
                            .background = TextSpanBackground{
                                .color = WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F),
                                .corner_radius = 3.0F,
                                .outset = EdgeInsets::Symmetric(1.5F, 0.5F),
                            },
                        }));
    if (hl_end < sig.label.size()) {
      spans.emplace_back(sig.label.substr(hl_end));
    }
    sig_label_view = Text(AttributedText(std::span<const TextSpan>(spans))).Style(base_mono).With(Grow());
  } else {
    sig_label_view = Text(sig.label).Style(base_mono).With(Grow());
  }

  View overload_controls;
  if (sig_count > 1U) {
    namespace s = ::huxerui_ide::strings;
    const std::string prev_overload_tip = UseIdeString(s::editor_sig_prev_overload, "Previous Overload (↑)");
    const std::string next_overload_tip = UseIdeString(s::editor_sig_next_overload, "Next Overload (↓)");
    overload_controls = Row {
      up_icon ? View(IconButton(*up_icon, prev_overload_tip)
                         .With(Tooltip(prev_overload_tip))
                         .OnClick([on_select_signature, active_idx, sig_count] {
                           on_select_signature(active_idx == 0U ? (sig_count - 1U) : (active_idx - 1U));
                         }))
              : View{},
      Text(std::to_string(active_idx + 1U) + "/" + std::to_string(sig_count))
          .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}),
      down_icon ? View(IconButton(*down_icon, next_overload_tip)
                           .With(Tooltip(next_overload_tip))
                           .OnClick([on_select_signature, active_idx, sig_count] {
                             on_select_signature((active_idx + 1U) % sig_count);
                           }))
                : View{},
    }.With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  const std::string& doc_text = !active_param_doc.empty() ? active_param_doc : sig.documentation;

  return Column {
    Row {
      std::move(overload_controls),
      std::move(sig_label_view),
      close_icon ? View(IconButton(*close_icon, "Close Parameter Hints").OnClick(std::move(on_close)))
                 : View(Button("×").OnClick(std::move(on_close))),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    !doc_text.empty()
        ? View(Text(doc_text)
                   .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface_variant})
                   .LineLimit(3)
                   .Overflow(TextOverflow::Ellipsis))
        : View{},
  }.With(
      Frame{.min_width = 240.0F, .max_width = 480.0F},
      Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 10.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 4.0F}, .blur_radius = 14.0F}
  ).Key("editor-signature-help-card");
}

void EnsureOverlayRowVisible(const ScrollController& ctrl, std::size_t index, float row_height,
    float spacing = 2.0F) {
  const ScrollMetrics m = ctrl.Metrics();
  if (m.viewport_extent <= 0.0F) {
    return;
  }
  const float stride = row_height + spacing;
  const float top = static_cast<float>(index) * stride;
  const float bottom = top + row_height;
  if (top < m.offset) {
    (void)ctrl.ScrollTo(top);
  } else if (bottom > m.offset + m.viewport_extent) {
    (void)ctrl.ScrollTo(std::max(0.0F, bottom - m.viewport_extent));
  }
}

[[huxerui::composable]]
View EditorLocationsCard(std::shared_ptr<IdeRuntime> runtime, std::optional<LocationsOverlayPayload> state,
    std::function<void()> on_close) {
  if (!state) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto close_icon = ResolveIdeIcon("close", 13.0F);
  auto selected_idx = UseState<std::size_t>(0U);
  auto list_scroll = UseScrollController();
  auto focus = UseViewHandle();

  const std::size_t count = state->locations.size();
  const std::size_t active_idx = count == 0U ? 0U : std::min<std::size_t>(selected_idx, count - 1U);

  Lifecycle(
      [focus, selected_idx, list_scroll] {
        selected_idx = 0U;
        (void)list_scroll.ScrollTo(0.0F);
        focus.RequestFocus();
      },
      state->title,
      count
  );
  Lifecycle(
      [list_scroll, active_idx, count] {
        if (count > 0U) {
          EnsureOverlayRowVisible(list_scroll, active_idx, 26.0F, 2.0F);
        }
      },
      active_idx,
      count
  );

  auto jump_to = [runtime, tasks, on_close](const sdk::Location& loc) {
    on_close();
    tasks.Launch([runtime, loc]() -> Task<void> {
      (void)co_await runtime->OpenFileAtPositionAsync(loc.uri, loc.range.start);
    });
  };

  std::vector<View> rows;
  rows.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const sdk::Location loc = state->locations[i];
    const bool is_sel = (i == active_idx);
    const std::string rel = RelativePathForUri(runtime, loc.uri);
    const std::string pos_str =
        std::to_string(loc.range.start.line + 1U) + ":" + std::to_string(loc.range.start.column + 1U);
    rows.push_back(
        WithOptionalTooltip(
            Row {
              Text(rel)
                  .Style(TextStyle{.font = Font::System(12.0F).WithWeight(is_sel ? FontWeight::Medium : FontWeight::Regular),
                                   .foreground = theme.colors.on_surface})
                  .LineLimit(1)
                  .Overflow(TextOverflow::StartEllipsis)
                  .With(Grow()),
              Text(pos_str)
                  .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                  .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
            }.With(
                Frame{.height = 26.0F},
                Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
                Spacing(8.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background{is_sel ? pal.active_bg : Color::Transparent()},
                CornerRadius(5.0F),
                PointerCursor(PointerCursorKind::Hand)
            )
                .OnClick([jump_to, loc] { jump_to(loc); })
                .On<ViewEvents::Hover>([selected_idx, i](const HoverEvent& ev) {
                  if (ev.type == HoverEventType::Enter) {
                    selected_idx = i;
                  }
                }),
            rel + ":" + pos_str)
            .Key("loc-item-" + std::to_string(i))
    );
  }

  namespace s = ::huxerui_ide::strings;
  const std::string close_label = UseIdeString(s::common_close, "Close");
  return Column {
    Row {
      Text(state->title + " (" + std::to_string(count) + ")")
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, close_label).OnClick(on_close))
                 : View(Button(close_label).OnClick(on_close)),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .Controller(list_scroll)
        .With(Frame{.max_height = 220.0F}, ScrollBar()),
    count > 0U
        ? View(Text(UseIdeString(s::editor_locations_nav_hint, "↑↓ select · ↵ jump · esc close"))
                   .Style(TextStyle{.font = Font::System(10.0F), .foreground = pal.muted_text})
                   .With(Padding(EdgeInsets{.top = 2.0F, .right = 4.0F, .bottom = 0.0F, .left = 4.0F})))
        : View{},
  }.With(
      focus,
      Focusable(),
      Frame{.width = 380.0F, .max_width = 460.0F},
      Padding(EdgeInsets::All(8.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-locations-card")
      .On<ViewEvents::KeyIntercept>(
          [selected_idx, count, locations = state->locations, active_idx, jump_to, on_close](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape) {
              on_close();
              return true;
            }
            if (ev.key == Key::ArrowDown && count > 0U) {
              selected_idx = (static_cast<std::size_t>(selected_idx) + 1U) % count;
              return true;
            }
            if (ev.key == Key::ArrowUp && count > 0U) {
              const std::size_t cur = selected_idx;
              selected_idx = (cur == 0U) ? (count - 1U) : (cur - 1U);
              return true;
            }
            if (ev.key == Key::PageDown && count > 0U && ev.modifiers == KeyModifiers{}) {
              selected_idx = std::min(count - 1U, static_cast<std::size_t>(selected_idx) + 6U);
              return true;
            }
            if (ev.key == Key::PageUp && count > 0U && ev.modifiers == KeyModifiers{}) {
              const std::size_t cur = selected_idx;
              selected_idx = cur > 6U ? (cur - 6U) : 0U;
              return true;
            }
            if (ev.key == Key::Enter && count > 0U && active_idx < locations.size()) {
              jump_to(locations[active_idx]);
              return true;
            }
            return false;
          });
}

[[huxerui::composable]]
View EditorCodeActionsCard(std::shared_ptr<IdeRuntime> runtime, std::optional<std::vector<sdk::CodeAction>> actions,
    std::function<void()> on_close) {
  if (!actions) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto close_icon = ResolveIdeIcon("close", 13.0F);
  const auto spark_icon = ResolveIdeIcon("sparkles", 13.0F);
  auto selected_idx = UseState<std::size_t>(0U);
  auto list_scroll = UseScrollController();
  auto focus = UseViewHandle();

  const std::size_t count = actions->size();
  std::size_t preferred_idx = 0U;
  for (std::size_t i = 0; i < count; ++i) {
    if ((*actions)[i].is_preferred) {
      preferred_idx = i;
      break;
    }
  }
  const std::size_t active_idx = count == 0U ? 0U : std::min<std::size_t>(selected_idx, count - 1U);

  Lifecycle(
      [focus, selected_idx, list_scroll, preferred_idx] {
        selected_idx = preferred_idx;
        (void)list_scroll.ScrollTo(0.0F);
        focus.RequestFocus();
      },
      count
  );
  Lifecycle(
      [list_scroll, active_idx, count] {
        if (count > 0U) {
          EnsureOverlayRowVisible(list_scroll, active_idx, 26.0F, 2.0F);
        }
      },
      active_idx,
      count
  );

  auto apply_action = [runtime, on_close](const sdk::CodeAction& act) {
    on_close();
    namespace s = ::huxerui_ide::strings;
    detail::RuntimeInternal::RequestApplyWorkspaceEditsInteractive(
        *runtime, act.edits, act.title, [runtime, title = act.title](std::size_t) {
          if (runtime->Languages()->CanUndoWorkspaceEdit()) {
            runtime->Workbench()->SetStatusMessageWithAction(
                StringVariant::Format(s::msg_quick_fix_applied_fmt, title), s::status_action_undo,
                [runtime] { detail::RuntimeInternal::RequestUndoWorkspaceEditInteractive(*runtime); }, false);
          } else {
            runtime->Workbench()->SetStatusMessage(
                StringVariant::Format(s::msg_quick_fix_applied_fmt, title), false);
          }
        });
  };

  std::vector<View> rows;
  rows.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    const sdk::CodeAction act = (*actions)[i];
    const bool is_sel = (i == active_idx);
    rows.push_back(
        WithOptionalTooltip(
            Row {
              spark_icon
                  ? View(Image(*spark_icon)
                             .Tint((act.is_preferred || is_sel) ? theme.colors.primary : pal.muted_text)
                             .With(Frame{.width = 13.0F, .height = 13.0F}))
                  : View{},
              Text(act.title)
                  .Style(TextStyle{.font = Font::System(12.0F).WithWeight((act.is_preferred || is_sel)
                                                                              ? FontWeight::Medium
                                                                              : FontWeight::Regular),
                                   .foreground = theme.colors.on_surface})
                  .LineLimit(1)
                  .Overflow(TextOverflow::Ellipsis)
                  .With(Grow()),
            }.With(
                Frame{.height = 26.0F},
                Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
                Spacing(6.0F),
                CrossAlign(CrossAxisAlignment::Center),
                Background{is_sel ? pal.active_bg : Color::Transparent()},
                CornerRadius(5.0F),
                PointerCursor(PointerCursorKind::Hand)
            )
                .OnClick([apply_action, act] { apply_action(act); })
                .On<ViewEvents::Hover>([selected_idx, i](const HoverEvent& ev) {
                  if (ev.type == HoverEventType::Enter) {
                    selected_idx = i;
                  }
                }),
            act.title)
            .Key("code-action-item-" + std::to_string(i))
    );
  }

  namespace s = ::huxerui_ide::strings;
  const std::string close_label = UseIdeString(s::common_close, "Close");
  return Column {
    Row {
      Text(UseIdeString(s::editor_quick_fix, "Quick Fix"))
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, close_label).OnClick(on_close))
                 : View(Button(close_label).OnClick(on_close)),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .Controller(list_scroll)
        .With(Frame{.max_height = 200.0F}, ScrollBar()),
    count > 0U
        ? View(Text(UseIdeString(s::editor_overlay_nav_hint, "↑↓ select · ↵ apply · esc close"))
                   .Style(TextStyle{.font = Font::System(10.0F), .foreground = pal.muted_text})
                   .With(Padding(EdgeInsets{.top = 2.0F, .right = 4.0F, .bottom = 0.0F, .left = 4.0F})))
        : View{},
  }.With(
      focus,
      Focusable(),
      Frame{.width = 340.0F, .max_width = 420.0F},
      Padding(EdgeInsets::All(8.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-code-actions-card")
      .On<ViewEvents::KeyIntercept>(
          [selected_idx, count, action_list = *actions, active_idx, apply_action, on_close](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape) {
              on_close();
              return true;
            }
            if (ev.key == Key::ArrowDown && count > 0U) {
              selected_idx = (static_cast<std::size_t>(selected_idx) + 1U) % count;
              return true;
            }
            if (ev.key == Key::ArrowUp && count > 0U) {
              const std::size_t cur = selected_idx;
              selected_idx = (cur == 0U) ? (count - 1U) : (cur - 1U);
              return true;
            }
            if (ev.key == Key::Enter && count > 0U && active_idx < action_list.size()) {
              apply_action(action_list[active_idx]);
              return true;
            }
            return false;
          });
}

[[huxerui::composable]]
View EditorRenameBar(std::shared_ptr<IdeRuntime> runtime, std::string uri, State<bool> open_state,
    State<TextEditingValue> input_state, State<TextPosition> pos_state, ViewHandle editor_focus) {
  if (!static_cast<bool>(open_state)) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto tasks = UseTaskScope();
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto focus = UseViewHandle();
  const auto close_icon = ResolveIdeIcon("close", 13.0F);

  Lifecycle([focus] { focus.RequestFocus(); });

  auto close_and_refocus = [open_state, editor_focus] {
    open_state = false;
    editor_focus.RequestFocus();
  };

  auto commit = [runtime, tasks, uri, open_state, input_state, pos_state, editor_focus] {
    const std::string next_name = input_state->text;
    const TextPosition pos = pos_state;
    open_state = false;
    editor_focus.RequestFocus();
    if (next_name.empty()) {
      return;
    }
    tasks.Launch([runtime, uri, pos, next_name]() -> Task<void> {
      namespace s = ::huxerui_ide::strings;
      auto edits = co_await runtime->Languages()->RenameAsync(uri, pos, next_name);
      if (edits.empty()) {
        runtime->Workbench()->SetStatusMessage(s::msg_rename_no_edits, true);
        co_return;
      }
      const std::string rename_title = GetIdeFormat(
          runtime.get(), StringVariant::Format(s::workspace_edit_rename_title_fmt, next_name),
          "Rename to " + next_name);
      detail::RuntimeInternal::RequestApplyWorkspaceEditsInteractive(
          *runtime, std::move(edits), rename_title, [runtime](std::size_t count) {
            if (count == 0) {
              runtime->Workbench()->SetStatusMessage(s::msg_rename_no_edits, true);
              return;
            }
            if (runtime->Languages()->CanUndoWorkspaceEdit()) {
              runtime->Workbench()->SetStatusMessageWithAction(
                  StringVariant::Format(s::msg_rename_applied_fmt, count), s::status_action_undo,
                  [runtime] { detail::RuntimeInternal::RequestUndoWorkspaceEditInteractive(*runtime); }, false);
            } else {
              runtime->Workbench()->SetStatusMessage(StringVariant::Format(s::msg_rename_applied_fmt, count), false);
            }
          });
    });
  };

  namespace s = ::huxerui_ide::strings;
  return Row {
    Text(UseIdeString(s::common_rename, "Rename"))
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.primary}),
    TextField(input_state)
        .Placeholder(UseIdeString(s::editor_rename_placeholder, "New symbol name..."))
        .OnChanged([input_state](const TextEditingValue& v) { input_state = v; })
        .OnSubmitted(commit)
        .With(focus, Frame{.width = 200.0F}, Grow()),
    Button(UseIdeString(s::common_apply, "Apply")).OnClick(commit),
    close_icon ? View(IconButton(*close_icon, UseIdeString(s::common_cancel, "Cancel")).OnClick(close_and_refocus))
               : View{},
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.elevated_bg},
      Border(is_m3 ? pal.hairline : pal.strong_border, 1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-rename-bar")
      .On<ViewEvents::KeyIntercept>([close_and_refocus](const KeyEvent& ev) {
        if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
          close_and_refocus();
          return true;
        }
        return false;
      });
}

std::atomic<std::uint64_t> g_next_pane_id{1};

ce::Document LoadLargeDocumentOnWorker(const std::shared_ptr<DocumentModel>& doc) {
  if (!doc) {
    return ce::Document{};
  }
  if (doc->file) {
    if (const auto local = doc->file->TryLocalFile()) {
      try {
        return ce::Document::FromFile(*local);
      } catch (...) {
      }
    } else if (const auto ref = doc->file->TryFileReference()) {
      auto mapped = ce::Document::FromFileReference(*ref);
      if (mapped.Succeeded()) {
        return std::move(mapped).Value();
      }
    }
  }
  return ce::Document(doc->text);
}

std::vector<std::string> SplitLinesNormalized(std::string_view text) {
  std::vector<std::string> lines;
  if (text.empty()) {
    return lines;
  }
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string_view segment =
        (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
    if (!segment.empty() && segment.back() == '\r') {
      segment.remove_suffix(1);
    }
    lines.emplace_back(segment);
    if (nl == std::string_view::npos) {
      break;
    }
    pos = nl + 1;
  }
  return lines;
}

std::optional<std::string> ResolveGitRepoRelativePath(const IdeGitService& git, std::string_view uri) {
  if (!IdeGitService::IsSupported()) {
    return std::nullopt;
  }
  const GitRepositorySummary summary = git.Snapshot();
  if (!summary.is_repository || summary.work_directory_uri.empty()) {
    return std::nullopt;
  }
  std::string root = NormalizeUri(summary.work_directory_uri);
  const std::string target = NormalizeUri(uri);
  if (!root.empty() && root.back() != '/') {
    root.push_back('/');
  }
  if (target.size() > root.size() && target.starts_with(root)) {
    return target.substr(root.size());
  }
  // Handle symlinked local roots (for example macOS /var -> /private/var) via weakly_canonical paths.
  const auto root_local = UriToLocalPath(summary.work_directory_uri);
  const auto target_local = UriToLocalPath(uri);
  if (root_local && target_local) {
    std::error_code ec1;
    std::error_code ec2;
    const auto canon_root = std::filesystem::weakly_canonical(std::filesystem::path(*root_local), ec1);
    const auto canon_target = std::filesystem::weakly_canonical(std::filesystem::path(*target_local), ec2);
    if (!ec1 && !ec2) {
      const auto rel = canon_target.lexically_relative(canon_root);
      const std::string rel_str = rel.generic_string();
      if (!rel_str.empty() && rel_str != "." && !rel_str.starts_with("..")) {
        return rel_str;
      }
    }
  }
  return std::nullopt;
}

ce::DecorationResult BuildGitGutterDecorationResult(const ce::DiffResult& diff, bool dark, Color added, Color modified,
    Color deleted, bool suppress_gutter) {
  ce::DecorationResult result;
  result.line_backgrounds.mode = ce::ApplyMode::ReplaceAll;
  if (suppress_gutter || diff.IsEmpty()) {
    return result;
  }
  const Color add_col = WithAlpha(added, dark ? 0.24F : 0.16F);
  const Color mod_col = WithAlpha(modified, dark ? 0.24F : 0.17F);
  const Color del_col = WithAlpha(deleted, dark ? 0.28F : 0.20F);

  for (const auto& hunk : diff.hunks) {
    if (hunk.type == ce::DiffChangeType::Insert) {
      for (std::size_t ln = hunk.modified_range.start_line; ln < hunk.modified_range.EndLine(); ++ln) {
        result.line_backgrounds.values[ln] = ce::LineBackground{
            .line_color = Color::Transparent(),
            .gutter_color = add_col,
        };
      }
    } else if (hunk.type == ce::DiffChangeType::Modify) {
      for (std::size_t ln = hunk.modified_range.start_line; ln < hunk.modified_range.EndLine(); ++ln) {
        result.line_backgrounds.values[ln] = ce::LineBackground{
            .line_color = Color::Transparent(),
            .gutter_color = mod_col,
        };
      }
    } else if (hunk.type == ce::DiffChangeType::Delete) {
      const std::size_t anchor = hunk.modified_range.start_line > 0 ? (hunk.modified_range.start_line - 1U) : 0U;
      result.line_backgrounds.values.try_emplace(anchor, ce::LineBackground{
          .line_color = Color::Transparent(),
          .gutter_color = del_col,
      });
    }
  }
  return result;
}

ce::DecorationResult BuildConflictDecorationResult(const std::vector<detail::GitConflictBlock>& blocks, bool dark,
    Color current_accent, Color incoming_accent, Color base_accent, Color sep_accent) {
  ce::DecorationResult result;
  result.line_backgrounds.mode = ce::ApplyMode::ReplaceAll;
  if (blocks.empty()) {
    return result;
  }
  const Color cur_hdr = WithAlpha(current_accent, dark ? 0.30F : 0.22F);
  const Color cur_body = WithAlpha(current_accent, dark ? 0.14F : 0.10F);
  const Color cur_gutter = WithAlpha(current_accent, dark ? 0.36F : 0.26F);
  const Color base_bg = WithAlpha(base_accent, dark ? 0.16F : 0.11F);
  const Color base_gutter = WithAlpha(base_accent, dark ? 0.30F : 0.22F);
  const Color sep_bg = WithAlpha(sep_accent, dark ? 0.22F : 0.14F);
  const Color inc_hdr = WithAlpha(incoming_accent, dark ? 0.30F : 0.22F);
  const Color inc_body = WithAlpha(incoming_accent, dark ? 0.14F : 0.10F);
  const Color inc_gutter = WithAlpha(incoming_accent, dark ? 0.36F : 0.26F);

  for (const auto& b : blocks) {
    result.line_backgrounds.values[b.start_line] = ce::LineBackground{
        .line_color = cur_hdr,
        .gutter_color = cur_gutter,
    };
    const std::uint32_t cur_end = b.has_base ? b.base_line : b.separator_line;
    for (std::uint32_t ln = b.start_line + 1; ln < cur_end; ++ln) {
      result.line_backgrounds.values[ln] = ce::LineBackground{
          .line_color = cur_body,
          .gutter_color = cur_gutter,
      };
    }
    if (b.has_base) {
      for (std::uint32_t ln = b.base_line; ln < b.separator_line; ++ln) {
        result.line_backgrounds.values[ln] = ce::LineBackground{
            .line_color = base_bg,
            .gutter_color = base_gutter,
        };
      }
    }
    result.line_backgrounds.values[b.separator_line] = ce::LineBackground{
        .line_color = sep_bg,
        .gutter_color = sep_bg,
    };
    for (std::uint32_t ln = b.separator_line + 1; ln < b.end_line; ++ln) {
      result.line_backgrounds.values[ln] = ce::LineBackground{
          .line_color = inc_body,
          .gutter_color = inc_gutter,
      };
    }
    result.line_backgrounds.values[b.end_line] = ce::LineBackground{
        .line_color = inc_hdr,
        .gutter_color = inc_gutter,
    };
  }
  return result;
}

[[huxerui::composable]]
View EditorMergeConflictBar(std::vector<detail::GitConflictBlock> blocks,
    std::size_t active_index, bool is_git_conflicted, bool is_read_only,
    std::function<void(std::size_t)> on_jump, std::function<void(detail::GitConflictChoice)> on_resolve_block,
    std::function<void()> on_save_mark_resolved) {
  namespace s = ::huxerui_ide::strings;
  if (blocks.empty() && !is_git_conflicted) {
    return View{};
  }
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = UseIdePalette(theme);
  const bool compact = UseViewportClass() == ViewportClass::Compact;

  if (blocks.empty()) {
    const auto ok_icon = ResolveIdeIcon("circle_check", 13.5F);
    const std::string lbl_cleared = UseIdeString(s::git_conflict_all_cleared, "All conflict markers resolved");
    const std::string lbl_mark = UseIdeString(s::git_save_mark_resolved, "Save & Mark Resolved");
    return Column {
      Row {
        ok_icon ? View(Image(*ok_icon).Tint(pal.git_added).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
        Text(lbl_cleared)
            .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                             .foreground = theme.colors.on_surface})
            .LineLimit(1)
            .Overflow(TextOverflow::Ellipsis)
            .With(Grow()),
        Button(lbl_mark)
            .With(
                Frame{.height = 22.0F},
                Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
                Background{pal.git_added},
                Foreground(Color::White()),
                Border(Color::Transparent(), 0.0F),
                CornerRadius(4.0F)
            )
            .OnClick(std::move(on_save_mark_resolved))
            .Key("editor-conflict-mark-resolved"),
      }.With(
          Frame{.height = 32.0F},
          Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
          Spacing(8.0F),
          CrossAlign(CrossAxisAlignment::Center),
          Background{WithAlpha(pal.git_added, dark ? 0.14F : 0.10F)}
      ),
      Divider(),
    }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("editor-conflict-bar");
  }

  const std::size_t idx = std::min(active_index, blocks.size() - 1U);
  const auto& blk = blocks[idx];
  const auto warn_icon = ResolveIdeIcon("warning", 13.5F);
  const auto prev_icon = ResolveIdeIcon("chevron_up", 12.5F);
  const auto next_icon = ResolveIdeIcon("chevron_down", 12.5F);

  const std::string count_lbl =
      UseIdeFormat(StringVariant::Format(s::git_conflict_count_fmt, idx + 1U, blocks.size()),
                   "Conflict " + std::to_string(idx + 1U) + " / " + std::to_string(blocks.size()));
  const std::string tip_prev = UseIdeString(s::git_conflict_prev_tooltip, "Previous Conflict");
  const std::string tip_next = UseIdeString(s::git_conflict_next_tooltip, "Next Conflict");
  const std::string lbl_cur = UseIdeString(s::git_accept_current, "Accept Current");
  const std::string lbl_inc = UseIdeString(s::git_accept_incoming, "Accept Incoming");
  const std::string lbl_both = UseIdeString(s::git_accept_both, "Accept Both");

  std::string side_hint;
  if (!compact && (!blk.current_label.empty() || !blk.incoming_label.empty())) {
    side_hint = (blk.current_label.empty() ? "HEAD" : blk.current_label) + " ↔ " +
                (blk.incoming_label.empty() ? "incoming" : blk.incoming_label);
  }

  auto make_pill = [&](std::string text, Color tint, std::string key, detail::GitConflictChoice choice) -> View {
    return Button(std::move(text))
        .With(
            Frame{.height = 22.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
            Background{WithAlpha(tint, dark ? 0.22F : 0.14F)},
            Foreground(tint),
            Border(WithAlpha(tint, dark ? 0.40F : 0.30F), 1.0F),
            CornerRadius(4.0F),
            Enabled(!is_read_only)
        )
        .OnClick([on_resolve_block, choice] {
          if (on_resolve_block) on_resolve_block(choice);
        })
        .Key(std::move(key));
  };

  return Column {
    Row {
      warn_icon ? View(Image(*warn_icon).Tint(pal.git_warning).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
      Text(count_lbl)
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1),
      blocks.size() > 1U && prev_icon
          ? View(IconButton(*prev_icon, tip_prev)
                     .With(Tooltip(tip_prev))
                     .OnClick([on_jump, idx, count = blocks.size()] {
                       const std::size_t prev = (idx == 0) ? (count - 1U) : (idx - 1U);
                       if (on_jump) on_jump(prev);
                     })
                     .Key("editor-conflict-prev"))
          : View{},
      blocks.size() > 1U && next_icon
          ? View(IconButton(*next_icon, tip_next)
                     .With(Tooltip(tip_next))
                     .OnClick([on_jump, idx, count = blocks.size()] {
                       const std::size_t next = (idx + 1U) % count;
                       if (on_jump) on_jump(next);
                     })
                     .Key("editor-conflict-next"))
          : View{},
      !side_hint.empty()
          ? View(Text(side_hint)
                     .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
                     .LineLimit(1)
                     .Overflow(TextOverflow::Ellipsis)
                     .With(Grow()))
          : Spacer().With(Grow()),
      make_pill(lbl_cur, pal.git_added, "editor-conflict-accept-current", detail::GitConflictChoice::Current),
      make_pill(lbl_inc, theme.colors.primary, "editor-conflict-accept-incoming", detail::GitConflictChoice::Incoming),
      make_pill(lbl_both, theme.colors.on_surface_variant, "editor-conflict-accept-both",
                detail::GitConflictChoice::Both),
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(6.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(pal.git_warning, dark ? 0.14F : 0.09F)}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("editor-conflict-bar");
}

/// Inline banner shown above a dirty or deleted document when the backing file changed externally on disk.
[[huxerui::composable]]
View EditorExternalChangeBar(bool external_deleted, std::function<void()> on_reload,
    std::function<void()> on_compare, std::function<void()> on_keep, std::function<void()> on_save_again,
    std::function<void()> on_close_tab) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  namespace s = ::huxerui_ide::strings;

  const auto warn_icon = ResolveIdeIcon("warning", 13.5F);
  const Color accent = external_deleted ? theme.colors.error : pal.git_warning;
  const std::string msg = external_deleted
                              ? UseIdeString(s::editor_ext_deleted, "File was deleted from disk")
                              : UseIdeString(s::editor_ext_changed,
                                             "File changed on disk while you have unsaved edits");

  auto make_btn = [&](std::string text, Color tint, std::string key, std::function<void()> on_click) -> View {
    return Button(std::move(text))
        .With(
            Frame{.height = 22.0F},
            Padding(EdgeInsets::Symmetric(9.0F, 0.0F)),
            Background{WithAlpha(tint, dark ? 0.22F : 0.14F)},
            Foreground(tint),
            Border(WithAlpha(tint, dark ? 0.42F : 0.30F), 1.0F),
            CornerRadius(4.0F)
        )
        .OnClick(std::move(on_click))
        .Key(std::move(key));
  };

  std::vector<View> actions;
  if (external_deleted) {
    actions.push_back(make_btn(UseIdeString(s::editor_ext_save_again, "Save Again"), theme.colors.primary,
                               "editor-ext-save-again", std::move(on_save_again)));
    actions.push_back(make_btn(UseIdeString(s::editor_ext_close_tab, "Close Tab"), theme.colors.error,
                               "editor-ext-close-tab", std::move(on_close_tab)));
  } else {
    actions.push_back(make_btn(UseIdeString(s::editor_ext_reload, "Reload"), pal.git_warning, "editor-ext-reload",
                               std::move(on_reload)));
    actions.push_back(make_btn(UseIdeString(s::editor_ext_compare, "Compare Diff"), theme.colors.primary,
                               "editor-ext-compare", std::move(on_compare)));
    actions.push_back(make_btn(UseIdeString(s::editor_ext_keep, "Keep Mine"), theme.colors.on_surface_variant,
                               "editor-ext-keep", std::move(on_keep)));
  }

  return Column {
    Row {
      warn_icon ? View(Image(*warn_icon).Tint(accent).With(Frame{.width = 13.5F, .height = 13.5F})) : View{},
      Text(msg)
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::Medium),
                           .foreground = theme.colors.on_surface})
          .LineLimit(1)
          .Overflow(TextOverflow::Ellipsis)
          .With(Grow()),
      Row(std::move(actions)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    }.With(
        Frame{.height = 32.0F},
        Padding(EdgeInsets::Symmetric(10.0F, 0.0F)),
        Spacing(8.0F),
        CrossAlign(CrossAxisAlignment::Center),
        Background{WithAlpha(accent, dark ? 0.15F : 0.10F)}
    ),
    Divider(),
  }.With(CrossAlign(CrossAxisAlignment::Stretch)).Key("editor-external-change-bar");
}

std::optional<ce::TextEdit> BuildRevertHunkEdit(const ce::DiffHunk& hunk, const std::vector<std::string>& head_lines,
    const ce::Document& doc) {
  const std::size_t total_lines = doc.GetLineCount();
  if (total_lines == 0) {
    return std::nullopt;
  }

  std::string orig_block;
  if (hunk.original_range.line_count > 0) {
    const std::size_t orig_end = std::min(head_lines.size(), hunk.original_range.EndLine());
    for (std::size_t ln = hunk.original_range.start_line; ln < orig_end; ++ln) {
      if (ln > hunk.original_range.start_line) {
        orig_block.push_back('\n');
      }
      orig_block.append(head_lines[ln]);
    }
  }

  if (hunk.modified_range.line_count > 0 && hunk.original_range.line_count > 0) {
    const std::size_t start_ln = std::min(hunk.modified_range.start_line, total_lines - 1U);
    const std::size_t end_ln = std::min(hunk.modified_range.EndLine() - 1U, total_lines - 1U);
    return ce::TextEdit{
        ce::TextRange{
            ce::TextPosition{start_ln, 0U},
            ce::TextPosition{end_ln, doc.GetLineColumns(end_ln)},
        },
        std::move(orig_block),
    };
  }
  if (hunk.modified_range.line_count > 0) {
    const std::size_t start_ln = std::min(hunk.modified_range.start_line, total_lines - 1U);
    const std::size_t end_excl = hunk.modified_range.EndLine();
    if (end_excl < total_lines) {
      return ce::TextEdit{
          ce::TextRange{ce::TextPosition{start_ln, 0U}, ce::TextPosition{end_excl, 0U}},
          {},
      };
    }
    if (start_ln > 0) {
      const std::size_t prev_ln = start_ln - 1U;
      const std::size_t last_ln = total_lines - 1U;
      return ce::TextEdit{
          ce::TextRange{
              ce::TextPosition{prev_ln, doc.GetLineColumns(prev_ln)},
              ce::TextPosition{last_ln, doc.GetLineColumns(last_ln)},
          },
          {},
      };
    }
    const std::size_t last_ln = total_lines - 1U;
    return ce::TextEdit{
        ce::TextRange{ce::TextPosition{0U, 0U}, ce::TextPosition{last_ln, doc.GetLineColumns(last_ln)}},
        {},
    };
  }
  if (hunk.original_range.line_count > 0) {
    const std::size_t ins_ln = hunk.modified_range.start_line;
    if (ins_ln < total_lines) {
      orig_block.push_back('\n');
      return ce::TextEdit{
          ce::TextRange{ce::TextPosition{ins_ln, 0U}, ce::TextPosition{ins_ln, 0U}},
          std::move(orig_block),
      };
    }
    const std::size_t last_ln = total_lines - 1U;
    const std::size_t last_col = doc.GetLineColumns(last_ln);
    return ce::TextEdit{
        ce::TextRange{ce::TextPosition{last_ln, last_col}, ce::TextPosition{last_ln, last_col}},
        "\n" + orig_block,
    };
  }
  return std::nullopt;
}

std::vector<DocumentChange> ConvertChanges(const ce::TextChangedEvent& event) {
  std::vector<DocumentChange> out;
  out.reserve(event.changes.size());
  for (const ce::TextChange& change : event.changes) {
    out.push_back(DocumentChange{
        .range =
            TextRange{
                .start = TextPosition{
                    static_cast<std::uint32_t>(change.range.start.line),
                    static_cast<std::uint32_t>(change.range.start.column),
                },
                .end = TextPosition{
                    static_cast<std::uint32_t>(change.range.end.line),
                    static_cast<std::uint32_t>(change.range.end.column),
                },
            },
        .text = change.new_text,
    });
  }
  return out;
}

/// Floating top-right Find & Replace bar inside the active CodeEditor surface.
[[huxerui::composable]]
View EditorFindBar(std::shared_ptr<IdeRuntime> runtime, ce::EditorController controller, bool read_only,
    ViewHandle editor_focus, std::shared_ptr<EditorPaneBinding> pane_state) {
  const auto wb = runtime->Workbench();
  const bool visible = detail::WorkbenchInternal::ObservableFindBarVisible(*wb);
  const bool replace_mode = detail::WorkbenchInternal::ObservableFindBarReplaceMode(*wb);
  const std::uint64_t focus_rev = detail::WorkbenchInternal::ObservableFindBarFocusRevision(*wb);
  if (!visible) {
    return View{};
  }

  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  (void)cmd_rev;

  auto find_val = UseState(TextEditingValue{});
  auto replace_val = UseState(TextEditingValue{});
  auto case_sensitive = UseState(false);
  auto whole_word = UseState(false);
  auto use_regex = UseState(false);
  auto match_label = UseState<std::string>(std::string{});
  auto match_error = UseState(false);
  auto replace_focused = UseState(false);
  auto find_focus = UseViewHandle();
  auto replace_focus = UseViewHandle();

  namespace s = ::huxerui_ide::strings;
  const std::string lbl_no_results = UseIdeString(s::editor_find_no_results, "No results");
  const std::string lbl_invalid_regex = UseIdeString(s::editor_find_invalid_regex, "Invalid regex");

  auto update_match_summary = [controller, match_label, match_error, lbl_no_results,
                               lbl_invalid_regex](const std::string& pattern) {
    if (pattern.empty()) {
      match_label = std::string{};
      match_error = false;
      return;
    }
    const auto st = controller.GetSearchState();
    if (!st) {
      match_label = std::string{};
      match_error = false;
      return;
    }
    if (st->status == ce::SearchStatus::FAILED) {
      match_label = lbl_invalid_regex;
      match_error = true;
    } else if (st->match_count == 0) {
      match_label = lbl_no_results;
      match_error = true;
    } else {
      const std::int32_t idx = st->current_index >= 0 ? (st->current_index + 1) : 0;
      match_label = std::to_string(idx) + " / " + std::to_string(st->match_count);
      match_error = false;
    }
  };

  auto run_search = [controller, update_match_summary](std::string pattern, bool cs, bool ww, bool rx) {
    if (pattern.empty()) {
      (void)controller.ClearSearch();
      update_match_summary(pattern);
      return;
    }
    ce::SearchRequest req;
    req.pattern = pattern;
    req.options.case_sensitive = cs;
    req.options.whole_word = ww;
    req.options.use_regex = rx;
    req.options.wrap_around = true;
    (void)controller.Search(std::move(req));
    update_match_summary(pattern);
  };

  // Register live sync hook so global Find Next / Find Previous shortcuts refresh the match badge.
  Lifecycle([controller, pane_state, find_val, update_match_summary]() -> std::function<void()> {
    if (pane_state) {
      pane_state->on_find_summary_sync = [find_val, update_match_summary] {
        update_match_summary(find_val->text);
      };
    }
    return [controller, pane_state] {
      if (pane_state) {
        pane_state->on_find_summary_sync = nullptr;
      }
      (void)controller.ClearSearch();
    };
  });

  // Seed / re-focus cleanly whenever Find or Replace is invoked (including when already open).
  Lifecycle(
      [controller, find_focus, replace_focus, find_val, replace_val, replace_focused, case_sensitive, whole_word,
       use_regex, run_search, replace_mode, read_only] {
        const std::string selected = controller.GetSelectedText();
        const bool compact_sel = !selected.empty() && selected.size() <= 120 && selected.find('\n') == std::string::npos;
        if (compact_sel && selected != find_val->text) {
          find_val = TextEditingValueSelectAll(selected);
          run_search(selected, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                     static_cast<bool>(use_regex));
          replace_focused = false;
          find_focus.RequestFocus();
        } else if (replace_mode && !read_only && !find_val->text.empty()) {
          replace_val = TextEditingValueSelectAll(replace_val->text);
          replace_focused = true;
          replace_focus.RequestFocus();
        } else {
          if (!find_val->text.empty()) {
            find_val = TextEditingValueSelectAll(find_val->text);
          }
          replace_focused = false;
          find_focus.RequestFocus();
        }
      },
      focus_rev
  );

  auto close_find_bar = [wb, controller, editor_focus] {
    (void)controller.ClearSearch();
    wb->SetFindBarVisible(false);
    editor_focus.RequestFocus();
  };

  const auto chev_icon = ResolveIdeIcon(replace_mode ? "chevron_down" : "chevron_right", 13.0F);
  const auto prev_icon = ResolveIdeIcon("arrow_up", 13.5F);
  const auto next_icon = ResolveIdeIcon("arrow_down", 13.5F);
  const auto close_icon = ResolveIdeIcon("close", 13.5F);
  const auto rep_icon = ResolveIdeIcon("replace", 13.5F);
  const auto rep_all_icon = ResolveIdeIcon("replace_all", 13.5F);
  const std::string badge_text = match_label;
  const bool has_err = match_error;

  const std::string replace_label = UseIdeString(s::common_replace, "Replace");
  const std::string replace_all_label = UseIdeString(s::common_replace_all, "Replace All");
  const std::string toggle_replace_label = UseIdeString(s::search_toggle_replace, "Toggle Replace");
  const std::string prev_sc = runtime->Commands()->ShortcutLabel("ide.edit.findPrevious");
  const std::string next_sc = runtime->Commands()->ShortcutLabel("ide.edit.findNext");
  const std::string prev_base = UseIdeString(s::editor_prev_match_base, "Previous Match");
  const std::string next_base = UseIdeString(s::editor_next_match_base, "Next Match");
  const std::string prev_match_tip =
      prev_sc.empty() ? (prev_base + " (Shift+Enter)") : (prev_base + " (Shift+Enter / " + prev_sc + ")");
  const std::string next_match_tip =
      next_sc.empty() ? (next_base + " (Enter)") : (next_base + " (Enter / " + next_sc + ")");
  const std::string close_find_tip = UseIdeString(s::editor_close_find, "Close (Esc)");

  View replace_row;
  if (replace_mode && !read_only) {
    replace_row = Row {
      Column {}.With(Frame{.width = 24.0F, .height = 1.0F}),
      TextField(replace_val)
          .Placeholder(replace_label)
          .OnChanged([replace_val](const TextEditingValue& v) { replace_val = v; })
          .OnSubmitted([controller, replace_val, find_val, update_match_summary] {
            (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
            update_match_summary(find_val->text);
          })
          .With(replace_focus, Grow())
          .On<ViewEvents::FocusChanged>([replace_focused](bool focused) {
            if (focused) replace_focused = true;
          })
          .Key("editor-replace-input"),
      rep_icon ? View(IconButton(*rep_icon, replace_label)
                          .With(Tooltip(replace_label))
                          .OnClick([controller, replace_val, find_val, update_match_summary] {
                            (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
                            update_match_summary(find_val->text);
                          }))
               : View(Button(replace_label).OnClick([controller, replace_val, find_val, update_match_summary] {
                   (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
                   update_match_summary(find_val->text);
                 })),
      rep_all_icon ? View(IconButton(*rep_all_icon, replace_all_label)
                              .With(Tooltip(replace_all_label))
                              .OnClick([controller, replace_val, find_val, update_match_summary] {
                                (void)controller.ReplaceAllSearchMatches(replace_val->text);
                                update_match_summary(find_val->text);
                              }))
                   : View(Button(UseIdeString(s::common_all, "All")).OnClick([controller, replace_val, find_val, update_match_summary] {
                       (void)controller.ReplaceAllSearchMatches(replace_val->text);
                       update_match_summary(find_val->text);
                     })),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  return Column {
    Row {
      !read_only && chev_icon
          ? View(IconButton(*chev_icon, toggle_replace_label)
                     .With(Tooltip(toggle_replace_label))
                     .OnClick([wb, replace_mode] { wb->SetFindBarVisible(true, !replace_mode); }))
          : View{},
      TextField(find_val)
          .Placeholder(UseIdeString(s::editor_find_placeholder, "Find"))
          .OnChanged([find_val, case_sensitive, whole_word, use_regex, run_search](const TextEditingValue& v) {
            find_val = v;
            run_search(v.text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                       static_cast<bool>(use_regex));
          })
          .OnSubmitted([controller, find_val, update_match_summary] {
            (void)controller.FindNextSearchMatch();
            update_match_summary(find_val->text);
          })
          .With(find_focus, Frame{.width = 190.0F}, Grow())
          .On<ViewEvents::FocusChanged>([replace_focused](bool focused) {
            if (focused) replace_focused = false;
          })
          .Key("editor-find-input"),
      IdeIconToggle(
          "case_sensitive",
          static_cast<bool>(case_sensitive),
          UseIdeString(s::search_match_case, "Match Case"),
          [find_val, case_sensitive, whole_word, use_regex, run_search] {
            const bool v = !static_cast<bool>(case_sensitive);
            case_sensitive = v;
            run_search(find_val->text, v, static_cast<bool>(whole_word), static_cast<bool>(use_regex));
          },
          13.5F
      ),
      IdeIconToggle(
          "whole_word",
          static_cast<bool>(whole_word),
          UseIdeString(s::search_whole_word, "Match Whole Word"),
          [find_val, case_sensitive, whole_word, use_regex, run_search] {
            const bool v = !static_cast<bool>(whole_word);
            whole_word = v;
            run_search(find_val->text, static_cast<bool>(case_sensitive), v, static_cast<bool>(use_regex));
          },
          13.5F
      ),
      IdeIconToggle(
          "regex",
          static_cast<bool>(use_regex),
          UseIdeString(s::search_use_regex, "Use Regular Expression"),
          [find_val, case_sensitive, whole_word, use_regex, run_search] {
            const bool v = !static_cast<bool>(use_regex);
            use_regex = v;
            run_search(find_val->text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word), v);
          },
          13.5F
      ),
      badge_text.empty()
          ? View{}
          : View(Text(badge_text)
                     .Style(TextStyle{.font = Font::Monospace(11.0F),
                                      .foreground = has_err ? theme.colors.error : theme.colors.on_surface_variant})
                     .LineLimit(1)
                     .With(Padding(EdgeInsets::Symmetric(5.0F, 1.5F)),
                           Background{has_err ? WithAlpha(theme.colors.error, dark ? 0.18F : 0.10F)
                                              : Color::Transparent()},
                           CornerRadius(4.0F))),
      prev_icon ? View(IconButton(*prev_icon, prev_match_tip)
                           .With(Tooltip(prev_match_tip))
                           .OnClick([controller, find_val, update_match_summary] {
                             (void)controller.FindPreviousSearchMatch();
                             update_match_summary(find_val->text);
                           }))
                : View{},
      next_icon ? View(IconButton(*next_icon, next_match_tip)
                           .With(Tooltip(next_match_tip))
                           .OnClick([controller, find_val, update_match_summary] {
                             (void)controller.FindNextSearchMatch();
                             update_match_summary(find_val->text);
                           }))
                : View{},
      close_icon ? View(IconButton(*close_icon, close_find_tip)
                            .With(Tooltip(close_find_tip))
                            .OnClick(close_find_bar))
                 : View{},
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    std::move(replace_row),
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border(has_err ? WithAlpha(theme.colors.error, dark ? 0.55F : 0.45F)
                     : (is_m3 ? pal.hairline : pal.strong_border),
             1.0F),
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-find-bar")
      .On<ViewEvents::KeyIntercept>(
          [controller, find_val, replace_val, find_focus, replace_focus, replace_focused, replace_mode, read_only,
           update_match_summary, close_find_bar](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape) {
              close_find_bar();
              return true;
            }
            if (ev.key == Key::Tab && replace_mode && !read_only && !ev.modifiers.control && !ev.modifiers.alt &&
                !ev.modifiers.meta) {
              const bool to_replace = !static_cast<bool>(replace_focused) && !ev.modifiers.shift;
              if (to_replace) {
                replace_focused = true;
                if (!replace_val->text.empty()) {
                  replace_val = TextEditingValueSelectAll(replace_val->text);
                }
                replace_focus.RequestFocus();
              } else {
                replace_focused = false;
                if (!find_val->text.empty()) {
                  find_val = TextEditingValueSelectAll(find_val->text);
                }
                find_focus.RequestFocus();
              }
              return true;
            }
            if (ev.key == Key::Enter && ev.modifiers.shift) {
              (void)controller.FindPreviousSearchMatch();
              update_match_summary(find_val->text);
              return true;
            }
            return false;
          });
}

#endif // HUXERUI_IDE_HAS_CODEEDITOR

} // namespace

[[huxerui::composable]]
View IdeCodeEditorSurface(std::shared_ptr<IdeRuntime> runtime, std::string uri, std::string tab_id,
    bool is_active_group) {
  const auto doc = runtime->Documents()->Find(uri);
  const ThemeSpec& theme = UseTheme();
  namespace s = ::huxerui_ide::strings;
  if (!doc) {
    return Column {
      Spacer(),
      Text(UseIdeString(s::editor_doc_not_loaded, "Document not loaded."))
          .With(Foreground(theme.colors.on_surface_variant)),
      Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
  }
  if (!doc->is_large_file && detail::IsBinaryContent(doc->text)) {
    const auto wb_style = UseIdeWorkbenchStyle();
    const auto pal = ResolveIdePalette(wb_style, theme);
    const auto file_icon = ResolveIdeIcon("file_code", 28.0F);
    return Column {
      Spacer(),
      file_icon
          ? View(Image(*file_icon).Tint(pal.muted_text).With(Frame{.width = 28.0F, .height = 28.0F}))
          : View{},
      Text(UseIdeString(s::editor_binary_file, "Binary file cannot be displayed in the text editor"))
          .Style(TextStyle{.font = Font::System(13.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface}),
      Text(doc->display_name + " · " + FormatByteSize(doc->text.size()))
          .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = pal.muted_text}),
      Spacer(),
    }.With(Grow(), Padding(24.0F), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg})
        .Key("editor-binary-view");
  }

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
  const auto controller = ce::UseCodeEditor();
  const auto tasks = UseTaskScope();
  const auto reg = runtime->Settings();
  const auto clipboard = TryUseClipboard();
  const auto application = TryUseApplication();

  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const std::uint64_t settings_rev = reg->ObservableRevision();
  const std::uint64_t ec_rev = detail::RuntimeInternal::ObservableEditorConfigRevision(*runtime);
  const std::uint64_t cmd_rev = runtime->Commands()->ObservableRevision();
  const auto open_tabs = static_cast<std::vector<DocumentTabSummary>>(runtime->Documents()->ObservableTabs());
  (void)settings_rev;
  (void)ec_rev;
  (void)cmd_rev;
  const std::string norm_uri_early = NormalizeUri(uri);
  const detail::EffectiveEditorFormatPolicy fmt_policy =
      detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, norm_uri_early);
  bool has_external_change = doc->has_external_change;
  bool external_deleted = doc->external_deleted;
  for (const auto& t : open_tabs) {
    if (t.uri == norm_uri_early) {
      has_external_change = t.has_external_change;
      external_deleted = t.external_deleted;
      break;
    }
  }
  const EditorKeymapStyle active_editor_keymap = runtime->Commands()->ActiveEditorKeymapStyle();
  const bool word_wrap = reg->GetBool("editor.wordWrap", false);
  const std::uint32_t tab_size =
      static_cast<std::uint32_t>(std::clamp<std::int64_t>(fmt_policy.tab_size, 1, 16));
  const bool insert_spaces = fmt_policy.insert_spaces;
  const float font_size = static_cast<float>(std::clamp(reg->GetFloat("editor.fontSize", 13.5), 9.0, 28.0));
  const bool show_whitespace = reg->GetBool("editor.renderWhitespace", false);
  const bool show_line_numbers = reg->GetBool("editor.lineNumbers", true);
  const float line_height_mult = static_cast<float>(reg->GetFloat("editor.lineHeight", 1.48));
  const bool sticky_gutter = reg->GetBool("editor.stickyGutter", true);
  const std::string configured_syntax = reg->GetString("editor.syntaxTheme", "auto");
  const bool use_theme_syntax = (configured_syntax.empty() || configured_syntax == "auto");
  const std::string syntax_theme = ResolveEffectiveSyntaxTheme(configured_syntax, wb_style, runtime->Themes());
  const bool rainbow_brackets = reg->GetBool("editor.rainbowBrackets", false);

  // Reuse per-URI cached CodeEditor document, syntax provider, and language config across tab switches.
  const auto cached = detail::RuntimeInternal::GetOrCreateEditorEntry(*runtime, doc);
  const bool inlay_enabled = runtime->Languages()->ObservableInlayHintsEnabled();
  const bool semantic_enabled = runtime->Languages()->ObservableSemanticHighlightingEnabled();

  auto diag_deco_state = UseState<std::shared_ptr<ce::PushDecorationProvider>>(nullptr);
  auto semantic_deco_state = UseState<std::shared_ptr<IdeSemanticHighlightDecorationProvider>>(nullptr);
  auto inlay_deco_state = UseState<std::shared_ptr<IdeInlayHintDecorationProvider>>(nullptr);
  auto highlight_deco_state = UseState<std::shared_ptr<IdeDocumentHighlightDecorationProvider>>(nullptr);
  if (!doc->is_large_file) {
    if (!diag_deco_state.Get()) {
      diag_deco_state = std::make_shared<ce::PushDecorationProvider>(
          std::set<ce::DecorationType>{ce::DecorationType::Diagnostic});
    }
    if (!semantic_deco_state.Get()) {
      semantic_deco_state = std::make_shared<IdeSemanticHighlightDecorationProvider>(runtime, uri);
    }
    if (!inlay_deco_state.Get()) {
      inlay_deco_state = std::make_shared<IdeInlayHintDecorationProvider>(runtime, uri);
    }
    if (!highlight_deco_state.Get()) {
      highlight_deco_state = std::make_shared<IdeDocumentHighlightDecorationProvider>(runtime, uri);
    }
  }
  const bool git_gutter_enabled = runtime->Settings()->GetBool("editor.gitGutter", true);
  const GitRepositorySummary git_summary = runtime->Git()->ObservableStatus();
  const std::string git_refresh_key =
      (git_summary.is_repository ? "1|" : "0|") + git_summary.work_directory_uri + "|" +
      git_summary.branch_name + "|" + std::to_string(git_summary.changes.size()) + "|" +
      std::to_string(git_summary.conflict_count);

  auto git_gutter_deco_state = UseState<std::shared_ptr<ce::PushDecorationProvider>>(nullptr);
  if (!git_gutter_deco_state.Get() && !doc->is_synthetic && !doc->is_large_file) {
    git_gutter_deco_state = std::make_shared<ce::PushDecorationProvider>(
        std::set<ce::DecorationType>{ce::DecorationType::LineBackground});
  }
  auto conflict_deco_state = UseState<std::shared_ptr<ce::PushDecorationProvider>>(nullptr);
  if (!conflict_deco_state.Get() && !doc->is_synthetic && !doc->is_large_file) {
    conflict_deco_state = std::make_shared<ce::PushDecorationProvider>(
        std::set<ce::DecorationType>{ce::DecorationType::LineBackground});
  }
  auto conflict_blocks_state = UseState<std::vector<detail::GitConflictBlock>>(
      (!doc->is_synthetic && !doc->is_large_file) ? detail::GitInternal::ParseConflictBlocks(doc->text)
                                                  : std::vector<detail::GitConflictBlock>{});
  auto active_conflict_idx = UseState<std::size_t>(0);
  auto debug_deco_state = UseState<std::shared_ptr<ce::PushDecorationProvider>>(nullptr);
  if (!debug_deco_state.Get() && !doc->is_synthetic) {
    debug_deco_state = std::make_shared<ce::PushDecorationProvider>(
        std::set<ce::DecorationType>{ce::DecorationType::GutterIcon, ce::DecorationType::LineBackground});
  }
  const bool is_dark_theme = theme.brightness == ThemeBrightness::Dark;
  auto lang_comp_state = UseState<std::shared_ptr<ce::CompletionProvider>>(nullptr);
  if (!lang_comp_state.Get() && !doc->is_large_file && !doc->is_read_only) {
    lang_comp_state = std::make_shared<IdeLanguageCompletionProvider>(runtime, controller, uri, doc->language_id);
  }

  auto hover_overlay = UseState<std::optional<HoverOverlayPayload>>(std::nullopt);
  auto signature_overlay = UseState<std::optional<SignatureOverlayPayload>>(std::nullopt);
  auto locations_overlay = UseState<std::optional<LocationsOverlayPayload>>(std::nullopt);
  auto code_actions_overlay = UseState<std::optional<std::vector<sdk::CodeAction>>>(std::nullopt);
  auto rename_open = UseState(false);
  auto rename_input = UseState(TextEditingValue{});
  auto rename_pos = UseState(TextPosition{});
  auto editor_focus = UseViewHandle();

  auto holder = UseState<std::shared_ptr<EditorPaneBinding>>(nullptr);
  if (!holder.Get()) {
    auto created = std::make_shared<EditorPaneBinding>();
    created->pane_id = "pane-" + std::to_string(g_next_pane_id.fetch_add(1, std::memory_order_relaxed));
    created->tab_id = tab_id;
    created->bound_document = detail::RuntimeInternal::CheckoutEditorDocument(
        *runtime, doc, created->pane_id, created->is_primary_buffer);
    holder = created;
  }
  const std::shared_ptr<EditorPaneBinding> state = holder.Get();
  state->is_active_group = is_active_group;
  if (!tab_id.empty()) {
    state->tab_id = tab_id;
  }
  auto loading_large = UseState(doc->is_large_file && !cached->loaded_from_disk);

  const auto diag_deco = diag_deco_state.Get();
  const auto semantic_deco = semantic_deco_state.Get();
  const auto inlay_deco = inlay_deco_state.Get();
  const auto git_gutter_deco = git_gutter_deco_state.Get();
  const auto conflict_deco = conflict_deco_state.Get();
  const auto debug_deco = debug_deco_state.Get();
  const std::string norm_uri = NormalizeUri(uri);

  state->git_gutter_enabled = git_gutter_enabled;
  state->git_added_color = pal.git_added;
  state->git_modified_color = pal.git_modified;
  state->git_deleted_color = pal.git_deleted;
  state->conflict_incoming_color = theme.colors.primary;
  state->conflict_base_color = pal.git_warning;
  state->conflict_sep_color = pal.muted_text;

  auto refresh_conflicts = [controller, state, conflict_deco, conflict_blocks_state, active_conflict_idx]() {
    std::string live_text;
    if (const auto active_doc = controller.GetDocument()) {
      live_text = active_doc->GetText();
    } else if (state->bound_document) {
      live_text = state->bound_document->GetText();
    }
    auto parsed = detail::GitInternal::ParseConflictBlocks(live_text);
    if (conflict_deco) {
      conflict_deco->Publish(BuildConflictDecorationResult(
          parsed, state->dark_theme, state->git_added_color, state->conflict_incoming_color,
          state->conflict_base_color, state->conflict_sep_color));
    }
    if (conflict_blocks_state.Get() != parsed) {
      if (!parsed.empty() && active_conflict_idx.Get() >= parsed.size()) {
        active_conflict_idx = parsed.size() - 1U;
      } else if (parsed.empty() && active_conflict_idx.Get() != 0U) {
        active_conflict_idx = 0U;
      }
      conflict_blocks_state = std::move(parsed);
    }
  };

  auto publish_git_gutter = [runtime, norm_uri, git_gutter_deco, state]() {
    if (git_gutter_deco) {
      git_gutter_deco->Publish(BuildGitGutterDecorationResult(
          state->git_diff_result, state->dark_theme, state->git_added_color,
          state->git_modified_color, state->git_deleted_color,
          !state->git_gutter_enabled || state->inline_git_diff_active));
    }
    if (state->is_primary_buffer) {
      detail::WorkbenchInternal::SetEditorGitDiffStats(
          *runtime->Workbench(),
          norm_uri,
          detail::EditorGitDiffStats{
              .added_lines = static_cast<std::uint32_t>(state->git_diff_result.stats.added_lines),
              .deleted_lines = static_cast<std::uint32_t>(state->git_diff_result.stats.deleted_lines),
              .hunk_count = static_cast<std::uint32_t>(state->git_diff_result.stats.hunk_count),
              .inline_diff_active = state->inline_git_diff_active,
          }
      );
    }
  };

  auto schedule_git_diff_recompute = [controller, tasks, state, publish_git_gutter](bool immediate) {
    state->git_diff_task.Cancel();
    const std::uint64_t gen = ++state->git_diff_generation;
    if (!state->git_head_text.has_value()) {
      state->git_diff_result = {};
      publish_git_gutter();
      return;
    }
    const std::string head_copy = *state->git_head_text;
    state->git_diff_task = tasks.Launch([controller, state, gen, head_copy, immediate,
                                         publish_git_gutter]() -> Task<void> {
      if (!immediate) {
        co_await Delay(std::chrono::milliseconds{220});
      }
      if (state->git_diff_generation != gen) {
        co_return;
      }
      std::string live_text;
      if (const auto active_doc = controller.GetDocument()) {
        live_text = active_doc->GetText();
      } else if (state->bound_document) {
        live_text = state->bound_document->GetText();
      } else {
        co_return;
      }
      ce::DiffResult computed;
      try {
        computed = co_await RunWorker([head_copy, live_text]() {
          return ce::ComputeDiff(head_copy, live_text);
        });
      } catch (...) {
        computed = ce::ComputeDiff(head_copy, live_text);
      }
      if (state->git_diff_generation != gen) {
        co_return;
      }
      state->git_diff_result = std::move(computed);
      publish_git_gutter();
    });
  };

  auto publish_diagnostics = [runtime, uri, controller, diag_deco]() {
    if (diag_deco) {
      diag_deco->Publish(BuildDiagnosticsDecorationResult(*runtime, uri, controller));
    }
  };
  auto publish_debug = [runtime, norm_uri, debug_deco, state]() {
    if (debug_deco) {
      debug_deco->Publish(BuildDebugDecorationResult(*runtime, norm_uri, state->dark_theme));
    }
  };

  Lifecycle([runtime, norm_uri, doc, controller, tasks, state, publish_git_gutter, schedule_git_diff_recompute] {
    if (doc->is_synthetic || doc->is_large_file) {
      return std::function<void()>([] {});
    }
    const auto rel_path = ResolveGitRepoRelativePath(*runtime->Git(), norm_uri);
    if (!rel_path) {
      state->git_head_text.reset();
      state->git_head_lines.clear();
      state->git_diff_result = {};
      if (state->inline_git_diff_active) {
        state->inline_git_diff_active = false;
        (void)controller.SetDiffOriginal(std::nullopt);
      }
      publish_git_gutter();
      return std::function<void()>([] {});
    }
    const std::uint64_t gen = ++state->git_diff_generation;
    auto req = tasks.Launch([runtime, rel = *rel_path, controller, state, gen,
                             publish_git_gutter, schedule_git_diff_recompute]() -> Task<void> {
      auto head_res = co_await runtime->Git()->ReadHeadFileTextAsync(rel);
      if (state->git_diff_generation != gen) {
        co_return;
      }
      if (!head_res.Succeeded()) {
        state->git_head_text.reset();
        state->git_head_lines.clear();
        state->git_diff_result = {};
        publish_git_gutter();
        co_return;
      }
      state->git_head_text = std::move(head_res).Value();
      state->git_head_lines = SplitLinesNormalized(*state->git_head_text);
      if (state->inline_git_diff_active && state->ready) {
        ce::InlineDiffOptions opts;
        opts.show_dual_line_numbers = false;
        (void)controller.SetDiffOriginal(state->git_head_text, opts);
      }
      schedule_git_diff_recompute(true);
    });
    return std::function<void()>([req] { req.Cancel(); });
  }, norm_uri, git_refresh_key);

  Lifecycle([state, git_gutter_enabled, publish_git_gutter] {
    state->git_gutter_enabled = git_gutter_enabled;
    publish_git_gutter();
  }, git_gutter_enabled);

  Lifecycle([controller, state, inlay_deco] {
    if (inlay_deco) {
      inlay_deco->Invalidate();
      if (state->ready) {
        (void)controller.RequestDecorationRefresh(inlay_deco);
      }
    }
  }, inlay_enabled);

  Lifecycle([controller, state, semantic_deco] {
    if (semantic_deco) {
      semantic_deco->Invalidate();
      if (state->ready) {
        (void)controller.RequestDecorationRefresh(semantic_deco);
      }
    }
  }, semantic_enabled);

  Lifecycle([state, is_dark_theme, publish_debug, publish_git_gutter, refresh_conflicts] {
    state->dark_theme = is_dark_theme;
    publish_debug();
    publish_git_gutter();
    refresh_conflicts();
  }, is_dark_theme);

  auto current_cursor_pos = [controller]() -> TextPosition {
    if (const auto c = controller.GetCursorPosition()) {
      return TextPosition{static_cast<std::uint32_t>(c->line), static_cast<std::uint32_t>(c->column)};
    }
    return TextPosition{};
  };

  auto invoke_show_hover_at = [runtime, uri, controller, tasks, hover_overlay, locations_overlay,
                               code_actions_overlay](TextPosition pos, bool from_mouse) {
    if (!from_mouse) {
      locations_overlay = std::nullopt;
      code_actions_overlay = std::nullopt;
    }
    auto anchor_rect = controller.GetPositionRect(ce::TextPosition{pos.line, pos.column});
    if (!anchor_rect) {
      anchor_rect = controller.GetCursorRect();
    }
    const auto offset = ComputeAnchoredOverlayOffset(controller, anchor_rect, 360.0F, 180.0F, false);
    const bool debug_paused = runtime->Debug()->Snapshot().status == DebugSessionStatus::Paused;
    const bool allow_dbg_hover = debug_paused && runtime->Settings()->GetBool("debug.hoverEvaluate", true);
    const std::string debug_expr = allow_dbg_hover ? ExtractDebugHoverExpression(controller, pos) : std::string{};
    tasks.Launch([runtime, uri, pos, offset, from_mouse, debug_expr, hover_overlay]() -> Task<void> {
      std::optional<DebugHoverEval> debug_eval;
      if (!debug_expr.empty()) {
        auto eval_res = co_await runtime->Debug()->EvaluateAsync(debug_expr, "hover");
        if (eval_res.Succeeded() && !eval_res.Value().value.empty()) {
          debug_eval = DebugHoverEval{
              .expression = debug_expr,
              .value = std::move(eval_res.Value().value),
              .type = std::move(eval_res.Value().type),
          };
        }
      }
      std::vector<sdk::Diagnostic> diags_at_pos;
      std::vector<sdk::Diagnostic> line_diags;
      for (const auto& d : runtime->Languages()->DiagnosticsForUri(uri)) {
        if (pos.line < d.range.start.line || pos.line > d.range.end.line) {
          continue;
        }
        line_diags.push_back(d);
        const bool after_start = (pos.line > d.range.start.line) || (pos.column >= d.range.start.column);
        const std::uint32_t end_col =
            (d.range.start.line == d.range.end.line)
                ? std::max<std::uint32_t>(d.range.end.column, d.range.start.column + 1U)
                : d.range.end.column;
        const bool before_end = (pos.line < d.range.end.line) || (pos.column <= end_col);
        if (after_start && before_end) {
          diags_at_pos.push_back(d);
        }
      }
      if (diags_at_pos.empty() && !from_mouse) {
        diags_at_pos = std::move(line_diags);
      }
      std::string md;
      if (!debug_eval) {
        auto hover = co_await runtime->Languages()->HoverAsync(uri, pos);
        md = hover ? hover->markdown : std::string{};
      }
      if (!debug_eval && diags_at_pos.empty() && md.empty()) {
        if (!from_mouse) {
          hover_overlay = std::nullopt;
          runtime->Workbench()->SetStatusMessage("No hover information available", false);
        }
        co_return;
      }
      hover_overlay = HoverOverlayPayload{
          .debug_eval = std::move(debug_eval),
          .diagnostics = std::move(diags_at_pos),
          .markdown = std::move(md),
          .position = pos,
          .anchor_offset = offset,
          .from_mouse = from_mouse,
      };
    });
  };

  auto invoke_show_hover = [current_cursor_pos, invoke_show_hover_at]() {
    invoke_show_hover_at(current_cursor_pos(), false);
  };

  auto invoke_signature_help = [runtime, uri, controller, tasks, state, current_cursor_pos,
                                signature_overlay](std::optional<std::string> trig, bool explicit_invoke) {
    const TextPosition pos = current_cursor_pos();
    const auto offset = ComputeAnchoredOverlayOffset(controller, controller.GetCursorRect(), 420.0F, 92.0F, true);
    state->sig_help_task.Cancel();
    const std::uint64_t gen = ++state->sig_generation;
    state->sig_help_task =
        tasks.Launch([runtime, uri, pos, trig = std::move(trig), offset, explicit_invoke, state, gen,
                      signature_overlay]() -> Task<void> {
          auto res = co_await runtime->Languages()->SignatureHelpAsync(uri, pos, trig);
          if (state->sig_generation != gen) {
            co_return;
          }
          if (!res || res->signatures.empty()) {
            signature_overlay = std::nullopt;
            if (explicit_invoke) {
              runtime->Workbench()->SetStatusMessage("No parameter hints available", false);
            }
            co_return;
          }
          const std::uint32_t active_sig = res->active_signature;
          signature_overlay = SignatureOverlayPayload{
              .help = std::move(*res),
              .active_signature = active_sig,
              .trigger_line = pos.line,
              .anchor_offset = offset,
          };
        });
  };

  auto invoke_format_document = [runtime, uri, controller, tasks, state]() {
    const auto doc_now = runtime->Documents()->Find(uri);
    if (!doc_now || doc_now->is_read_only) {
      return;
    }
    std::optional<TextRange> range;
    if (const auto sel = controller.GetSelection(); sel && !sel->isCollapsed()) {
      const auto norm = sel->normalized();
      range = TextRange{
          TextPosition{static_cast<std::uint32_t>(norm.start.line), static_cast<std::uint32_t>(norm.start.column)},
          TextPosition{static_cast<std::uint32_t>(norm.end.line), static_cast<std::uint32_t>(norm.end.column)},
      };
    }
    const auto fmt_policy = ide::detail::RuntimeInternal::EffectiveFormatPolicyForUri(*runtime, uri);
    const sdk::FormattingOptions fmt_opts{
        .tab_size = static_cast<std::uint32_t>(std::clamp<std::int64_t>(fmt_policy.tab_size, 1, 16)),
        .insert_spaces = fmt_policy.insert_spaces,
        .trim_trailing_whitespace = fmt_policy.trim_trailing_whitespace,
        .insert_final_newline = fmt_policy.insert_final_newline,
    };
    tasks.Launch([runtime, uri, controller, state, range, fmt_opts]() -> Task<void> {
      auto edits = co_await runtime->Languages()->FormatDocumentAsync(uri, range, fmt_opts);
      if (edits.empty()) {
        runtime->Workbench()->SetStatusMessage("No formatting changes", false);
        co_return;
      }
      std::vector<ce::TextEdit> ce_edits;
      std::vector<DocumentChange> doc_changes;
      ce_edits.reserve(edits.size());
      doc_changes.reserve(edits.size());
      for (const auto& e : edits) {
        ce_edits.push_back(ce::TextEdit{
            ce::TextRange{
                ce::TextPosition{e.range.start.line, e.range.start.column},
                ce::TextPosition{e.range.end.line, e.range.end.column},
            },
            e.new_text,
        });
        doc_changes.push_back(DocumentChange{.range = e.range, .text = e.new_text});
      }
      state->applying_external_sync = true;
      const bool applied = controller.ApplyTextEdits(std::move(ce_edits));
      state->applying_external_sync = false;
      if (applied) {
        std::optional<std::string> full_text;
        if (const auto live_doc = controller.GetDocument()) {
          full_text = live_doc->GetText();
        }
        (void)runtime->Documents()->UpdateDocumentText(uri, std::move(full_text), std::move(doc_changes),
                                                       state->pane_id);
        runtime->Workbench()->SetStatusMessage(range ? "Formatted selection" : "Formatted document", false);
      }
    });
  };

  auto invoke_goto_def = [runtime, uri, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                          code_actions_overlay]() {
    const TextPosition pos = current_cursor_pos();
    hover_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    tasks.Launch([runtime, uri, pos, locations_overlay]() -> Task<void> {
      auto locs = co_await runtime->Languages()->DefinitionAsync(uri, pos);
      if (locs.empty()) {
        runtime->Workbench()->SetStatusMessage("No definition found", false);
        co_return;
      }
      if (locs.size() == 1U) {
        (void)co_await runtime->OpenFileAtPositionAsync(locs.front().uri, locs.front().range.start);
        co_return;
      }
      locations_overlay = LocationsOverlayPayload{.title = "Definitions", .locations = std::move(locs)};
    });
  };

  auto invoke_goto_impl = [runtime, uri, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                           code_actions_overlay]() {
    const TextPosition pos = current_cursor_pos();
    hover_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    tasks.Launch([runtime, uri, pos, locations_overlay]() -> Task<void> {
      namespace s = ::huxerui_ide::strings;
      auto locs = co_await runtime->Languages()->ImplementationAsync(uri, pos);
      if (locs.empty()) {
        runtime->Workbench()->SetStatusMessage(s::msg_no_implementation, false);
        co_return;
      }
      if (locs.size() == 1U) {
        (void)co_await runtime->OpenFileAtPositionAsync(locs.front().uri, locs.front().range.start);
        co_return;
      }
      locations_overlay = LocationsOverlayPayload{.title = "Implementations", .locations = std::move(locs)};
    });
  };

  auto invoke_goto_type_def = [runtime, uri, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                               code_actions_overlay]() {
    const TextPosition pos = current_cursor_pos();
    hover_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    tasks.Launch([runtime, uri, pos, locations_overlay]() -> Task<void> {
      namespace s = ::huxerui_ide::strings;
      auto locs = co_await runtime->Languages()->TypeDefinitionAsync(uri, pos);
      if (locs.empty()) {
        runtime->Workbench()->SetStatusMessage(s::msg_no_type_definition, false);
        co_return;
      }
      if (locs.size() == 1U) {
        (void)co_await runtime->OpenFileAtPositionAsync(locs.front().uri, locs.front().range.start);
        co_return;
      }
      locations_overlay = LocationsOverlayPayload{.title = "Type Definitions", .locations = std::move(locs)};
    });
  };

  auto invoke_call_hierarchy = [runtime, uri, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                                code_actions_overlay]() {
    const TextPosition pos = current_cursor_pos();
    hover_overlay = std::nullopt;
    locations_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    tasks.Launch([runtime, uri, pos]() -> Task<void> {
      namespace s = ::huxerui_ide::strings;
      auto items = co_await runtime->Languages()->PrepareCallHierarchyAsync(uri, pos);
      if (items.empty()) {
        runtime->Workbench()->SetStatusMessage(s::msg_call_hierarchy_unavailable, false);
        co_return;
      }
      detail::RuntimeInternal::ShowCallHierarchy(*runtime, std::move(items), detail::CallHierarchyDirection::Incoming);
    });
  };

  auto invoke_find_refs = [runtime, uri, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                           code_actions_overlay]() {
    const TextPosition pos = current_cursor_pos();
    hover_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    tasks.Launch([runtime, uri, pos, locations_overlay]() -> Task<void> {
      auto locs = co_await runtime->Languages()->ReferencesAsync(uri, pos, true);
      if (locs.empty()) {
        runtime->Workbench()->SetStatusMessage("No references found", false);
        co_return;
      }
      locations_overlay = LocationsOverlayPayload{.title = "References", .locations = std::move(locs)};
    });
  };

  auto invoke_rename = [controller, current_cursor_pos, hover_overlay, locations_overlay, code_actions_overlay,
                        rename_open, rename_input, rename_pos]() {
    hover_overlay = std::nullopt;
    locations_overlay = std::nullopt;
    code_actions_overlay = std::nullopt;
    const std::string word = controller.GetWordAtCursor();
    rename_pos = current_cursor_pos();
    rename_input = TextEditingValueSelectAll(word);
    rename_open = true;
  };

  auto invoke_quick_fix = [runtime, uri, controller, tasks, current_cursor_pos, hover_overlay, locations_overlay,
                           code_actions_overlay]() {
    hover_overlay = std::nullopt;
    locations_overlay = std::nullopt;
    TextRange range;
    if (const auto sel = controller.GetSelection()) {
      range = TextRange{
          TextPosition{static_cast<std::uint32_t>(sel->start.line), static_cast<std::uint32_t>(sel->start.column)},
          TextPosition{static_cast<std::uint32_t>(sel->end.line), static_cast<std::uint32_t>(sel->end.column)},
      };
    } else {
      const TextPosition pos = current_cursor_pos();
      range = TextRange{pos, pos};
    }
    tasks.Launch([runtime, uri, range, code_actions_overlay]() -> Task<void> {
      auto acts = co_await runtime->Languages()->CodeActionsAsync(uri, range);
      if (acts.empty()) {
        runtime->Workbench()->SetStatusMessage("No code actions available", false);
        co_return;
      }
      code_actions_overlay = std::move(acts);
    });
  };

  auto dismiss_editor_overlays = [runtime, controller, editor_focus, hover_overlay, signature_overlay,
                                  locations_overlay, code_actions_overlay, rename_open]() -> bool {
    bool dismissed = false;
    if (hover_overlay.Get().has_value()) {
      hover_overlay = std::nullopt;
      dismissed = true;
    }
    if (signature_overlay.Get().has_value()) {
      signature_overlay = std::nullopt;
      dismissed = true;
    }
    if (locations_overlay.Get().has_value()) {
      locations_overlay = std::nullopt;
      dismissed = true;
    }
    if (code_actions_overlay.Get().has_value()) {
      code_actions_overlay = std::nullopt;
      dismissed = true;
    }
    if (static_cast<bool>(rename_open)) {
      rename_open = false;
      dismissed = true;
    }
    if (!dismissed && runtime->Workbench()->IsFindBarVisible()) {
      (void)controller.ClearSearch();
      runtime->Workbench()->SetFindBarVisible(false);
      dismissed = true;
    }
    if (dismissed) {
      editor_focus.RequestFocus();
    }
    return dismissed;
  };

  Lifecycle([runtime, uri, norm_uri, doc, cached, controller, state, tasks, loading_large, semantic_deco, inlay_deco,
             publish_diagnostics, publish_debug, publish_git_gutter, schedule_git_diff_recompute, refresh_conflicts,
             invoke_show_hover, invoke_goto_def, invoke_goto_impl, invoke_goto_type_def, invoke_call_hierarchy,
             invoke_find_refs, invoke_rename, invoke_quick_fix, invoke_signature_help, invoke_format_document,
             dismiss_editor_overlays] {
    // Asynchronous zero-copy mmap open for large files (> policy threshold) once per URI lifetime.
    if (doc->is_large_file && !cached->loaded_from_disk) {
      tasks.Launch([runtime, uri, doc, controller, loading_large]() -> Task<void> {
        auto opened = co_await RunWorker([doc]() -> ce::Document { return LoadLargeDocumentOnWorker(doc); });
        detail::RuntimeInternal::FinishLargeFileLoad(*runtime, uri, opened);
        controller.LoadDocument(opened);
        loading_large = false;
      });
    }

    // Push updated diagnostics and refresh only semantic/inlay providers when LanguageManager updates this URI.
    state->diag_subscription = runtime->Languages()->SubscribeDiagnosticsChanged(
        [uri, controller, state, semantic_deco, inlay_deco, publish_diagnostics](std::string_view changed_uri) {
          if (changed_uri.empty() || changed_uri == uri) {
            publish_diagnostics();
            if (!state->ready) {
              return;
            }
            if (semantic_deco) {
              semantic_deco->Invalidate();
              (void)controller.RequestDecorationRefresh(semantic_deco);
            }
            if (inlay_deco) {
              inlay_deco->Invalidate();
              (void)controller.RequestDecorationRefresh(inlay_deco);
            }
          }
        }
    );

    state->deco_refresh_subscription = detail::LanguageInternal::SubscribeDecorationsRefresh(
        *runtime->Languages(),
        [controller, state, semantic_deco, inlay_deco](detail::LanguageDecorationRefreshKind kind) {
          if (!state->ready) {
            return;
          }
          if (kind == detail::LanguageDecorationRefreshKind::SemanticTokens && semantic_deco) {
            semantic_deco->Invalidate();
            (void)controller.RequestDecorationRefresh(semantic_deco);
          } else if (kind == detail::LanguageDecorationRefreshKind::InlayHints && inlay_deco) {
            inlay_deco->Invalidate();
            (void)controller.RequestDecorationRefresh(inlay_deco);
          }
        }
    );

    state->debug_bp_subscription = runtime->Debug()->SubscribeBreakpointsChanged(
        [norm_uri, publish_debug](std::string_view changed_uri) {
          if (changed_uri.empty() || changed_uri == norm_uri) {
            publish_debug();
          }
        }
    );
    state->debug_frame_subscription = runtime->Debug()->SubscribeStoppedFrameChanged(
        [publish_debug](const std::optional<DebugStackFrame>&) {
          publish_debug();
        }
    );

    // Bind per-pane imperative hooks so menus, shortcuts, mobile symbol bar, and language actions
    // always route to the focused split editor group.
    detail::RuntimeInternal::SetActiveEditorHooks(
        *runtime,
        detail::ActiveEditorHooks{
            .pane_id = state->pane_id,
            .tab_id = state->tab_id,
            .uri = uri,
            .insert_text = [controller](std::string_view text) { return controller.InsertText(std::string(text)); },
            .undo = [controller]() { return controller.Undo(); },
            .redo = [controller]() { return controller.Redo(); },
            .goto_position =
                [controller](TextPosition pos) {
                  return controller.GotoPosition(ce::TextPosition{pos.line, pos.column});
                },
            .read_text =
                [controller]() -> std::optional<std::string> {
                  if (const auto active_doc = controller.GetDocument()) {
                    return active_doc->GetText();
                  }
                  return std::nullopt;
                },
            .selected_text =
                [controller]() -> std::string {
                  std::string sel = controller.GetSelectedText();
                  if (!sel.empty()) {
                    return sel;
                  }
                  if (const auto active_doc = controller.GetDocument()) {
                    if (const auto pos = controller.GetCursorPosition()) {
                      return active_doc->GetLineText(pos->line);
                    }
                  }
                  return {};
                },
            .trigger_completion = [controller]() { (void)controller.TriggerCompletion(); },
            .show_hover = invoke_show_hover,
            .goto_definition = invoke_goto_def,
            .goto_implementation = invoke_goto_impl,
            .goto_type_definition = invoke_goto_type_def,
            .show_call_hierarchy = invoke_call_hierarchy,
            .find_references = invoke_find_refs,
            .rename_symbol = invoke_rename,
            .quick_fix = invoke_quick_fix,
            .show_signature_help = [invoke_signature_help]() { invoke_signature_help(std::nullopt, true); },
            .format_document = invoke_format_document,
            .toggle_breakpoint =
                [runtime, uri, doc, controller]() {
                  if (doc->is_synthetic) {
                    return;
                  }
                  const std::uint32_t line =
                      controller.GetCursorPosition()
                          ? static_cast<std::uint32_t>(controller.GetCursorPosition()->line)
                          : doc->cursor.line;
                  (void)runtime->Debug()->ToggleBreakpoint(uri, line);
                },
            .next_git_hunk =
                [controller, state]() -> bool {
                  if (state->inline_git_diff_active) {
                    return controller.GoToNextDiffHunk(true);
                  }
                  if (state->git_diff_result.IsEmpty()) {
                    return false;
                  }
                  const std::size_t line = controller.GetCursorPosition() ? controller.GetCursorPosition()->line : 0U;
                  auto next = state->git_diff_result.NextHunkIndex(line, true);
                  if (!next || *next >= state->git_diff_result.hunks.size()) {
                    return false;
                  }
                  const std::size_t target_line = state->git_diff_result.hunks[*next].modified_range.start_line;
                  return controller.GotoPosition(ce::TextPosition{target_line, 0U});
                },
            .prev_git_hunk =
                [controller, state]() -> bool {
                  if (state->inline_git_diff_active) {
                    return controller.GoToPreviousDiffHunk(true);
                  }
                  if (state->git_diff_result.IsEmpty()) {
                    return false;
                  }
                  const std::size_t line = controller.GetCursorPosition() ? controller.GetCursorPosition()->line : 0U;
                  auto prev = state->git_diff_result.PreviousHunkIndex(line, true);
                  if (!prev || *prev >= state->git_diff_result.hunks.size()) {
                    return false;
                  }
                  const std::size_t target_line = state->git_diff_result.hunks[*prev].modified_range.start_line;
                  return controller.GotoPosition(ce::TextPosition{target_line, 0U});
                },
            .revert_git_hunk =
                [controller, doc, state, schedule_git_diff_recompute]() -> bool {
                  if (doc->is_read_only || !state->git_head_text.has_value()) {
                    return false;
                  }
                  const std::size_t line = controller.GetCursorPosition() ? controller.GetCursorPosition()->line : 0U;
                  if (state->inline_git_diff_active) {
                    const auto diff = controller.GetDiffResult();
                    if (!diff) {
                      return false;
                    }
                    auto idx = diff->FindHunkAtModifiedLine(line);
                    if (!idx) {
                      return false;
                    }
                    return controller.RevertDiffHunk(*idx);
                  }
                  auto idx = state->git_diff_result.FindHunkAtModifiedLine(line);
                  if (!idx || *idx >= state->git_diff_result.hunks.size()) {
                    return false;
                  }
                  const auto active_doc = controller.GetDocument();
                  if (!active_doc) {
                    return false;
                  }
                  const auto edit = BuildRevertHunkEdit(
                      state->git_diff_result.hunks[*idx], state->git_head_lines, *active_doc);
                  if (!edit) {
                    return false;
                  }
                  const bool ok = controller.ReplaceText(edit->range, edit->new_text);
                  if (ok) {
                    schedule_git_diff_recompute(true);
                  }
                  return ok;
                },
            .toggle_inline_git_diff =
                [controller, state, publish_git_gutter]() -> bool {
                  if (!state->git_head_text.has_value()) {
                    return false;
                  }
                  state->inline_git_diff_active = !state->inline_git_diff_active;
                  if (state->inline_git_diff_active) {
                    ce::InlineDiffOptions opts;
                    opts.show_dual_line_numbers = false;
                    (void)controller.SetDiffOriginal(state->git_head_text, opts);
                  } else {
                    (void)controller.SetDiffOriginal(std::nullopt);
                  }
                  publish_git_gutter();
                  return true;
                },
            .find_next =
                [runtime, controller, state]() {
                  const auto st = controller.GetSearchState();
                  if (st && !st->pattern.empty()) {
                    (void)controller.FindNextSearchMatch();
                    if (state->on_find_summary_sync) {
                      state->on_find_summary_sync();
                    }
                  } else {
                    runtime->Workbench()->SetFindBarVisible(true, false);
                  }
                },
            .find_previous =
                [runtime, controller, state]() {
                  const auto st = controller.GetSearchState();
                  if (st && !st->pattern.empty()) {
                    (void)controller.FindPreviousSearchMatch();
                    if (state->on_find_summary_sync) {
                      state->on_find_summary_sync();
                    }
                  } else {
                    runtime->Workbench()->SetFindBarVisible(true, false);
                  }
                },
            .dismiss_overlays = dismiss_editor_overlays,
        }
    );

    // Subscribe to DocumentEventBus to reflect external edits from other panes/providers or disk reloads.
    state->bus_subscription = runtime->Documents()->EventBus().Subscribe(
        [runtime, uri, state, controller, refresh_conflicts](const DocumentEvent& evt) {
          if (evt.kind != DocumentEventKind::DidChange || evt.uri != uri || evt.origin_view_id == state->pane_id ||
              evt.changes.empty()) {
            return;
          }
          // Full-document replacement (for example automatic reload from disk): swap this pane's
          // independent buffer cleanly while preserving/clamping the user's cursor position.
          if (evt.changes.size() == 1 && !evt.changes[0].range.has_value()) {
            const auto prev_cursor = controller.GetCursorPosition();
            const std::string& raw = evt.changes[0].text;
            ce::Document reloaded = (!raw.empty() && !detail::IsValidUtf8(raw))
                                        ? ce::Document(detail::SanitizeUtf8Lossy(raw))
                                        : ce::Document(raw);
            state->bound_document = reloaded;
            detail::RuntimeInternal::UpdatePaneEditorDocument(*runtime, uri, state->pane_id, reloaded);
            state->applying_external_sync = true;
            controller.LoadDocument(reloaded);
            if (prev_cursor) {
              const std::size_t lines = reloaded.GetLineCount();
              const std::size_t target_line = lines > 0 ? std::min<std::size_t>(prev_cursor->line, lines - 1) : 0U;
              const std::size_t max_col = lines > 0 ? reloaded.GetLineColumns(target_line) : 0U;
              const std::size_t target_col = std::min<std::size_t>(prev_cursor->column, max_col);
              (void)controller.GotoPosition(ce::TextPosition{target_line, target_col});
            }
            state->applying_external_sync = false;
            refresh_conflicts();
            return;
          }
          std::vector<ce::TextEdit> edits;
          edits.reserve(evt.changes.size());
          for (const auto& ch : evt.changes) {
            if (!ch.range) {
              continue;
            }
            edits.push_back(ce::TextEdit{
                ce::TextRange{
                    ce::TextPosition{ch.range->start.line, ch.range->start.column},
                    ce::TextPosition{ch.range->end.line, ch.range->end.column},
                },
                ch.text,
            });
          }
          if (edits.empty()) {
            return;
          }
          state->applying_external_sync = true;
          (void)controller.ApplyTextEdits(std::move(edits));
          state->applying_external_sync = false;
          refresh_conflicts();
        }
    );

    return [runtime, uri, state] {
      state->hover_dwell_task.Cancel();
      state->hover_dismiss_task.Cancel();
      state->sig_help_task.Cancel();
      state->git_diff_task.Cancel();
      state->bus_subscription.Reset();
      state->diag_subscription.Reset();
      state->deco_refresh_subscription.Reset();
      state->debug_bp_subscription.Reset();
      state->debug_frame_subscription.Reset();
      if (state->is_primary_buffer) {
        detail::WorkbenchInternal::ClearEditorGitDiffStats(*runtime->Workbench(), uri);
      }
      detail::RuntimeInternal::ReleaseEditorDocument(*runtime, uri, state->pane_id);
      detail::RuntimeInternal::ClearActiveEditorHooks(*runtime, state->pane_id);
    };
  });

  ce::EditorOptions options;
  options.document = state->bound_document ? *state->bound_document : cached->document;
  options.theme = BuildIdeEditorTheme(theme, pal, syntax_theme, rainbow_brackets,
      use_theme_syntax ? wb_style.syntax_palette : std::nullopt);
  options.settings.read_only = doc->is_read_only;
  options.settings.editor_text_size = font_size;
  options.settings.line_spacing_mult = line_height_mult;
  options.settings.tab_size = tab_size;
  options.settings.insert_spaces = insert_spaces;
  options.settings.wrap_mode = word_wrap ? ce::WrapMode::WORD_BREAK : ce::WrapMode::NONE;
  options.settings.render_whitespace = show_whitespace ? ce::WhitespaceRenderMode::ALL : ce::WhitespaceRenderMode::NONE;
  options.settings.gutter_visible = show_line_numbers;
  options.settings.gutter_sticky = sticky_gutter;
  options.settings.max_gutter_icons = doc->is_synthetic ? 0U : 1U;
  options.settings.current_line_render_mode = ce::CurrentLineRenderMode::BACKGROUND;
  options.key_map = detail::RuntimeInternal::SharedKeyMap(active_editor_keymap);
  options.language_configuration = cached->language_config;
  if (cached->syntax_provider) {
    options.decoration_providers.push_back(cached->syntax_provider);
  }
  if (diag_deco_state.Get()) {
    options.decoration_providers.push_back(diag_deco_state.Get());
  }
  if (semantic_deco_state.Get()) {
    options.decoration_providers.push_back(semantic_deco_state.Get());
  }
  if (inlay_deco_state.Get()) {
    options.decoration_providers.push_back(inlay_deco_state.Get());
  }
  if (highlight_deco_state.Get()) {
    options.decoration_providers.push_back(highlight_deco_state.Get());
  }
  if (git_gutter_deco_state.Get()) {
    options.decoration_providers.push_back(git_gutter_deco_state.Get());
  }
  if (conflict_deco_state.Get()) {
    options.decoration_providers.push_back(conflict_deco_state.Get());
  }
  if (debug_deco_state.Get()) {
    options.decoration_providers.push_back(debug_deco_state.Get());
  }
  if (lang_comp_state.Get()) {
    options.completion_providers.push_back(lang_comp_state.Get());
  }

  const bool is_read_only = doc->is_read_only;
  const bool is_synthetic = doc->is_synthetic;

  View editor = ce::CodeEditor(controller, std::move(options))
                    .With(editor_focus, Grow())
                    .On<ce::EditorEvents::DocumentLoaded>([runtime, uri, doc, controller, state, application,
                                                           is_read_only, is_synthetic, publish_diagnostics,
                                                           publish_debug, publish_git_gutter, refresh_conflicts] {
                      state->ready = true;
                      refresh_conflicts();
                      (void)controller.SetEditorIconProvider([](std::string_view icon_id) {
                        return ResolveDebugGutterImageAsset(icon_id);
                      });
                      (void)controller.SetCompletionItemRenderer([](const ce::CompletionItem& item, bool selected) {
                        return IdeCompletionRowView(item, selected);
                      });
                      (void)controller.SetCompletionDocumentationRenderer(
                          [runtime, uri, lang_id = doc->language_id](const ce::CompletionItem& item) -> View {
                            if (item.documentation.empty() && item.additional_text_edits.empty()) {
                              return View{};
                            }
                            return IdeCompletionDocView(runtime, uri, lang_id, item);
                          });
                      publish_diagnostics();
                      if (state->inline_git_diff_active && state->git_head_text.has_value()) {
                        ce::InlineDiffOptions opts;
                        opts.show_dual_line_numbers = false;
                        (void)controller.SetDiffOriginal(state->git_head_text, opts);
                      }
                      publish_git_gutter();
                      publish_debug();
                      // Install streamlined high-frequency IDE right-click context menu on the mounted editor session.
                      const std::string ext_lower = ExtractExtension(uri);
                      const bool is_c_family =
                          (ext_lower == "h" || ext_lower == "hpp" || ext_lower == "hh" || ext_lower == "hxx" ||
                           ext_lower == "inl" || ext_lower == "tpp" || ext_lower == "cpp" || ext_lower == "cc" ||
                           ext_lower == "cxx" || ext_lower == "c" || ext_lower == "mm" || ext_lower == "m");
                      (void)controller.SetContextMenuItemProvider(
                          [runtime, uri, state, application, is_read_only, is_synthetic,
                           is_c_family](const ce::ContextMenuRequest& req) {
                            namespace s = ::huxerui_ide::strings;
                            std::vector<ce::ContextMenuSection> sections;
                            if (req.hit_target.type == ce::HitTargetType::DIFF_REMOVED_LINE) {
                              sections.push_back(ce::ContextMenuSection{
                                  .items = {
                                      {.id = "diff_copy_removed_line",
                                       .label = GetIdeString(runtime.get(), s::editor_ctx_diff_copy_removed_line,
                                                             "Copy Removed Line")},
                                      {.id = "diff_copy_removed_block",
                                       .label = GetIdeString(runtime.get(), s::editor_ctx_diff_copy_removed_block,
                                                             "Copy Removed Block")},
                                      {.id = "diff_revert_hunk",
                                       .label = GetIdeString(runtime.get(), s::editor_ctx_diff_revert_hunk,
                                                             "Revert Hunk"),
                                       .enabled = !is_read_only},
                                  },
                              });
                            }
                            if (!req.link_target.empty()) {
                              sections.push_back(ce::ContextMenuSection{
                                  .items = {
                                      {.id = "open_link", .label = "Open Link"},
                                      {.id = "copy_link", .label = "Copy Link"},
                                  },
                              });
                            }
                            const auto sc = [&](std::string_view cmd_id) {
                              return runtime->Commands()->ShortcutLabel(cmd_id);
                            };
                            std::vector<ce::ContextMenuItem> lang_items{
                                {.id = "ide.lang.def",
                                 .label = GetIdeString(runtime.get(), s::cmd_lang_definition, "Go to Definition"),
                                 .secondary_label = sc("ide.language.gotoDefinition")},
                                {.id = "ide.lang.impl",
                                 .label = GetIdeString(runtime.get(), s::cmd_lang_implementation, "Go to Implementation"),
                                 .secondary_label = sc("ide.language.gotoImplementation")},
                                {.id = "ide.lang.typedef",
                                 .label = GetIdeString(runtime.get(), s::cmd_lang_type_definition, "Go to Type Definition"),
                                 .secondary_label = sc("ide.language.gotoTypeDefinition")},
                                {.id = "ide.lang.refs",
                                 .label = GetIdeString(runtime.get(), s::cmd_lang_references, "Find All References"),
                                 .secondary_label = sc("ide.language.findReferences")},
                                {.id = "ide.lang.call_hierarchy",
                                 .label = GetIdeString(runtime.get(), s::cmd_lang_call_hierarchy, "Show Call Hierarchy"),
                                 .secondary_label = sc("ide.language.callHierarchy")},
                            };
                            if (is_c_family) {
                              lang_items.push_back({
                                  .id = "ide.lang.switch_sh",
                                  .label = GetIdeString(runtime.get(), s::cmd_lang_switch_source_header,
                                                        "Switch Header / Source"),
                                  .secondary_label = sc("ide.language.switchSourceHeader"),
                              });
                            }
                            lang_items.push_back({
                                .id = "ide.lang.rename",
                                .label = GetIdeString(runtime.get(), s::cmd_lang_rename, "Rename Symbol"),
                                .secondary_label = sc("ide.language.rename"),
                                .enabled = !is_read_only,
                            });
                            lang_items.push_back({
                                .id = "ide.lang.fix",
                                .label = GetIdeString(runtime.get(), s::editor_quick_fix_ellipsis, "Quick Fix..."),
                                .secondary_label = sc("ide.language.codeActions"),
                                .enabled = !is_read_only,
                            });
                            lang_items.push_back({
                                .id = "ide.lang.format",
                                .label = GetIdeString(runtime.get(), s::cmd_lang_format, "Format Document"),
                                .secondary_label = sc("ide.language.formatDocument"),
                                .enabled = !is_read_only,
                            });
                            sections.push_back(ce::ContextMenuSection{.items = std::move(lang_items)});
                            if (!is_synthetic) {
                              std::vector<ce::ContextMenuItem> dbg_items;
                              dbg_items.push_back({.id = "ide.debug.toggle_bp",
                                                   .label = GetIdeString(runtime.get(), s::cmd_debug_toggle_bp, "Toggle Breakpoint"),
                                                   .secondary_label = sc("ide.debug.toggleBreakpoint")});
                              if (req.has_selection) {
                                dbg_items.push_back({.id = "ide.debug.add_watch",
                                                     .label = GetIdeString(runtime.get(), s::debug_add_watch, "Add to Watch")});
#if defined(HUXERUI_IDE_HAS_TERMINAL)
                                dbg_items.push_back({.id = "ide.terminal.send_selection",
                                                     .label = GetIdeString(runtime.get(), s::cmd_terminal_send_selection,
                                                                           "Send Selection to Terminal")});
#endif
                              }
                              sections.push_back(ce::ContextMenuSection{.items = std::move(dbg_items)});
                            }
                            if (!is_synthetic && state->git_head_text.has_value()) {
                              std::vector<ce::ContextMenuItem> git_items;
                              if (!state->git_diff_result.IsEmpty()) {
                                git_items.push_back({.id = "ide.git.next_change",
                                                     .label = GetIdeString(runtime.get(), s::cmd_git_next_change, "Go to Next Git Change"),
                                                     .secondary_label = sc("ide.git.nextChange")});
                                if (!is_read_only &&
                                    state->git_diff_result.FindHunkAtModifiedLine(req.cursor_position.line).has_value()) {
                                  git_items.push_back({.id = "ide.git.revert_hunk",
                                                       .label = GetIdeString(runtime.get(), s::cmd_git_revert_hunk, "Revert Git Change at Cursor"),
                                                       .secondary_label = sc("ide.git.revertHunk")});
                                }
                              }
                              git_items.push_back({.id = "ide.git.toggle_inline_diff",
                                                   .label = GetIdeString(runtime.get(), s::cmd_git_toggle_inline_diff, "Toggle Inline Git Diff"),
                                                   .secondary_label = sc("ide.git.toggleInlineDiff")});
                              sections.push_back(ce::ContextMenuSection{.items = std::move(git_items)});
                            }
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "cut",
                                     .label = GetIdeString(runtime.get(), s::editor_ctx_cut, "Cut"),
                                     .secondary_label = ClipboardShortcutText("⌘X", "Ctrl+X"),
                                     .enabled = req.has_selection && !is_read_only},
                                    {.id = "copy",
                                     .label = GetIdeString(runtime.get(), s::editor_ctx_copy, "Copy"),
                                     .secondary_label = ClipboardShortcutText("⌘C", "Ctrl+C"),
                                     .enabled = req.has_selection},
                                    {.id = "paste",
                                     .label = GetIdeString(runtime.get(), s::editor_ctx_paste, "Paste"),
                                     .secondary_label = ClipboardShortcutText("⌘V", "Ctrl+V"),
                                     .enabled = !is_read_only},
                                    {.id = "select_all",
                                     .label = GetIdeString(runtime.get(), s::editor_ctx_select_all, "Select All"),
                                     .secondary_label = ClipboardShortcutText("⌘A", "Ctrl+A")},
                                },
                            });
                            const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
                            std::vector<ce::ContextMenuItem> file_items{
                                {.id = "ide.copy_path", .label = GetIdeString(runtime.get(), s::tab_copy_path, "Copy Path")},
                                {.id = "ide.reveal",
                                 .label = GetIdeString(runtime.get(), s::tab_reveal_explorer, "Reveal in Explorer View"),
                                 .enabled = has_ws && !is_synthetic},
                            };
                            if (CanRevealInFileManager(application)) {
                              file_items.push_back({
                                  .id = "ide.reveal_os",
                                  .label = RevealInFileManagerLabel(runtime.get()),
                                  .enabled = !is_synthetic && CanRevealUriInFileManager(application, uri),
                              });
                            }
                            file_items.push_back({
                                .id = "ide.cmd_palette",
                                .label = GetIdeString(runtime.get(), s::cmd_command_palette, "Command Palette..."),
                                .secondary_label = sc("ide.commandPalette"),
                            });
                            sections.push_back(ce::ContextMenuSection{.items = std::move(file_items)});
                            return sections;
                          }
                      );
                      if (const auto pending = detail::RuntimeInternal::ConsumePendingNavigation(*runtime, uri)) {
                        (void)controller.GotoPosition(ce::TextPosition{pending->line, pending->column});
                      } else if (doc->cursor.line > 0 || doc->cursor.column > 0) {
                        (void)controller.GotoPosition(ce::TextPosition{doc->cursor.line, doc->cursor.column});
                      }
                    })
                    .On<ce::EditorEvents::GutterClicked>([runtime, uri, is_synthetic](const ce::GutterClickEvent& ev) {
                      if (!is_synthetic) {
                        (void)runtime->Debug()->ToggleBreakpoint(uri, static_cast<std::uint32_t>(ev.line));
                      }
                    })
                    .On<ce::EditorEvents::ContextMenuItemClicked>(
                        [runtime, uri, controller, clipboard, application](const ce::ContextMenuItemClickEvent& ev) {
                          const std::string& id = ev.item.id;
                          if (id == "ide.lang.def") {
                            (void)runtime->Commands()->Execute("ide.language.gotoDefinition");
                          } else if (id == "ide.lang.impl") {
                            (void)runtime->Commands()->Execute("ide.language.gotoImplementation");
                          } else if (id == "ide.lang.typedef") {
                            (void)runtime->Commands()->Execute("ide.language.gotoTypeDefinition");
                          } else if (id == "ide.lang.refs") {
                            (void)runtime->Commands()->Execute("ide.language.findReferences");
                          } else if (id == "ide.lang.call_hierarchy") {
                            (void)runtime->Commands()->Execute("ide.language.callHierarchy");
                          } else if (id == "ide.lang.switch_sh") {
                            (void)runtime->Commands()->Execute("ide.language.switchSourceHeader");
                          } else if (id == "ide.lang.rename") {
                            (void)runtime->Commands()->Execute("ide.language.rename");
                          } else if (id == "ide.lang.fix") {
                            (void)runtime->Commands()->Execute("ide.language.codeActions");
                          } else if (id == "ide.lang.format") {
                            (void)runtime->Commands()->Execute("ide.language.formatDocument");
                          } else if (id == "ide.debug.toggle_bp") {
                            (void)runtime->Commands()->Execute("ide.debug.toggleBreakpoint");
                          } else if (id == "ide.debug.add_watch") {
                            const std::string sel = controller.GetSelectedText();
                            if (!sel.empty()) {
                              (void)runtime->Debug()->AddWatch(sel);
                              runtime->Workbench()->ShowPanel("ide.debug", false);
                              runtime->Workbench()->SetStatusMessage("Added to Watch", false);
                            }
                          } else if (id == "ide.terminal.send_selection") {
                            (void)runtime->Commands()->Execute("ide.terminal.sendSelection");
                          } else if (id == "ide.git.next_change") {
                            (void)runtime->Commands()->Execute("ide.git.nextChange");
                          } else if (id == "ide.git.revert_hunk") {
                            (void)runtime->Commands()->Execute("ide.git.revertHunk");
                          } else if (id == "ide.git.toggle_inline_diff") {
                            (void)runtime->Commands()->Execute("ide.git.toggleInlineDiff");
                          } else if (id == "ide.copy_path") {
                            CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(uri), "file path");
                          } else if (id == "ide.reveal") {
                            runtime->Workbench()->RevealInExplorer(uri);
                          } else if (id == "ide.reveal_os") {
                            RevealUriInFileManagerWithFeedback(runtime, application, uri);
                          } else if (id == "ide.cmd_palette") {
                            (void)runtime->Commands()->Execute("ide.commandPalette");
                          }
                        }
                    )
                    .On<ce::EditorEvents::CursorChanged>(
                        [runtime, uri, state, signature_overlay, conflict_blocks_state,
                         active_conflict_idx](const ce::CursorChangedEvent& evt) {
                          const TextPosition pos{
                              static_cast<std::uint32_t>(evt.cursor_position.line),
                              static_cast<std::uint32_t>(evt.cursor_position.column),
                          };
                          runtime->Documents()->UpdateCursor(uri, pos);
                          if (state->is_active_group ||
                              (!state->tab_id.empty() && runtime->Workbench()->ActiveEditorTabId() == state->tab_id)) {
                            runtime->Workbench()->SetActiveCursor(pos);
                            runtime->Workbench()->RecordNavigationLocation(
                                NavigationLocation{.uri = uri, .position = pos}, false);
                          }
                          if (const auto sig = signature_overlay.Get(); sig && sig->trigger_line != pos.line) {
                            signature_overlay = std::nullopt;
                          }
                          const auto blocks = conflict_blocks_state.Get();
                          for (std::size_t i = 0; i < blocks.size(); ++i) {
                            if (pos.line >= blocks[i].start_line && pos.line <= blocks[i].end_line) {
                              if (active_conflict_idx.Get() != i) {
                                active_conflict_idx = i;
                              }
                              break;
                            }
                          }
                        }
                    )
                    .On<ce::EditorEvents::TextChanged>(
                        [runtime, uri, lang_id = doc->language_id, state, hover_overlay, signature_overlay,
                         invoke_signature_help, schedule_git_diff_recompute, refresh_conflicts](
                            const ce::TextChangedEvent& evt) {
                          if (state->applying_external_sync) {
                            return;
                          }
                          if (const auto hov = hover_overlay.Get(); hov && hov->from_mouse) {
                            hover_overlay = std::nullopt;
                          }
                          const auto changes = ConvertChanges(evt);
                          (void)runtime->Documents()->UpdateDocumentText(uri, std::nullopt, changes, state->pane_id);
                          schedule_git_diff_recompute(false);
                          refresh_conflicts();

                          if (changes.size() == 1U && changes.front().text.size() == 1U) {
                            const std::string& ch = changes.front().text;
                            if (ch == ")") {
                              signature_overlay = std::nullopt;
                            } else {
                              const auto sig_trigs = runtime->Languages()->SignatureTriggerCharactersForLanguage(lang_id);
                              if (std::find(sig_trigs.begin(), sig_trigs.end(), ch) != sig_trigs.end()) {
                                invoke_signature_help(ch, false);
                              }
                            }
                          }
                        }
                    )
                    .On<ce::EditorEvents::ScrollChanged>([state, hover_overlay](const ce::ScrollChangedEvent&) {
                      state->hover_dwell_task.Cancel();
                      ++state->hover_generation;
                      if (const auto hov = hover_overlay.Get(); hov && hov->from_mouse) {
                        hover_overlay = std::nullopt;
                      }
                    })
                    .On<ViewEvents::Hover>(
                        [runtime, uri, controller, tasks, state, hover_overlay, locations_overlay,
                         code_actions_overlay, rename_open, invoke_show_hover_at](const HoverEvent& ev) {
                          if (ev.type == HoverEventType::Leave) {
                            state->pointer_over_editor = false;
                            state->hover_dwell_task.Cancel();
                            ++state->hover_generation;
                            if (const auto hov = hover_overlay.Get(); hov && hov->from_mouse) {
                              state->hover_dismiss_task.Cancel();
                              state->hover_dismiss_task = tasks.Launch([state, hover_overlay]() -> Task<void> {
                                co_await Delay(std::chrono::milliseconds{280});
                                if (!state->pointer_over_hover_card && !state->pointer_over_editor) {
                                  if (const auto cur = hover_overlay.Get(); cur && cur->from_mouse) {
                                    hover_overlay = std::nullopt;
                                  }
                                }
                              });
                            }
                            return;
                          }
                          state->pointer_over_editor = true;
                          state->hover_dismiss_task.Cancel();
                          if (!state->ready || !runtime->Languages()->IsSemanticDocument(uri) ||
                              locations_overlay.Get().has_value() || code_actions_overlay.Get().has_value() ||
                              static_cast<bool>(rename_open)) {
                            return;
                          }
                          const auto hit = controller.GetTextPositionAt(ev.position);
                          if (!hit) {
                            state->last_hover_pos.reset();
                            state->hover_dwell_task.Cancel();
                            ++state->hover_generation;
                            if (const auto hov = hover_overlay.Get(); hov && hov->from_mouse) {
                              state->hover_dismiss_task.Cancel();
                              state->hover_dismiss_task = tasks.Launch([state, hover_overlay]() -> Task<void> {
                                co_await Delay(std::chrono::milliseconds{240});
                                if (!state->pointer_over_hover_card && !state->last_hover_pos.has_value()) {
                                  if (const auto cur = hover_overlay.Get(); cur && cur->from_mouse) {
                                    hover_overlay = std::nullopt;
                                  }
                                }
                              });
                            }
                            return;
                          }
                          const TextPosition pos{
                              static_cast<std::uint32_t>(hit->line),
                              static_cast<std::uint32_t>(hit->column),
                          };
                          if (state->last_hover_pos && *state->last_hover_pos == pos) {
                            return;
                          }
                          state->last_hover_pos = pos;
                          state->hover_dwell_task.Cancel();
                          const std::uint64_t gen = ++state->hover_generation;
                          state->hover_dwell_task =
                              tasks.Launch([state, gen, pos, invoke_show_hover_at]() -> Task<void> {
                                co_await Delay(std::chrono::milliseconds{450});
                                if (state->hover_generation != gen || !state->pointer_over_editor) {
                                  co_return;
                                }
                                invoke_show_hover_at(pos, true);
                              });
                        }
                    )
                    .On<ce::EditorEvents::LinkClicked>([runtime, tasks](const ce::LinkClickEvent& evt) {
                      if (!runtime->Options().url_scheme.empty() &&
                          evt.target.starts_with(runtime->Options().url_scheme + "://")) {
                        if (const auto parsed = Uri::Parse(evt.target)) {
                          tasks.Launch([runtime, target = *parsed]() -> Task<void> {
                            (void)co_await runtime->HandleDeepLinkAsync(target);
                          });
                        }
                      }
                    });

  const auto current_hover = hover_overlay.Get();
  const auto current_sig = signature_overlay.Get();
  const bool hover_anchored = current_hover.has_value() && current_hover->anchor_offset.has_value();
  const bool sig_anchored = current_sig.has_value() && current_sig->anchor_offset.has_value();

  auto add_watch_from_hover = [runtime, hover_overlay](std::string expr) {
    (void)runtime->Debug()->AddWatch(std::move(expr));
    runtime->Workbench()->ShowPanel("ide.debug", false);
    runtime->Workbench()->SetStatusMessage("Added expression to Watch", false);
    hover_overlay = std::nullopt;
  };

  std::function<void(TextPosition)> quick_fix_from_hover;
  if (!is_read_only) {
    quick_fix_from_hover = [runtime, uri, tasks, hover_overlay, locations_overlay,
                            code_actions_overlay](TextPosition pos) {
      hover_overlay = std::nullopt;
      locations_overlay = std::nullopt;
      const TextRange range{pos, pos};
      tasks.Launch([runtime, uri, range, code_actions_overlay]() -> Task<void> {
        auto acts = co_await runtime->Languages()->CodeActionsAsync(uri, range);
        if (acts.empty()) {
          runtime->Workbench()->SetStatusMessage("No code actions available", false);
          co_return;
        }
        code_actions_overlay = std::move(acts);
      });
    };
  }

  auto on_hover_card_hover = [tasks, state, hover_overlay](bool inside) {
    state->pointer_over_hover_card = inside;
    state->hover_dismiss_task.Cancel();
    if (!inside) {
      state->hover_dismiss_task = tasks.Launch([state, hover_overlay]() -> Task<void> {
        co_await Delay(std::chrono::milliseconds{220});
        if (!state->pointer_over_hover_card && (!state->pointer_over_editor || !state->last_hover_pos.has_value())) {
          if (const auto cur = hover_overlay.Get(); cur && cur->from_mouse) {
            hover_overlay = std::nullopt;
          }
        }
      });
    }
  };

  View anchored_hover_layer;
  if (hover_anchored) {
    const Point pt = *current_hover->anchor_offset;
    anchored_hover_layer = Stack {
      EditorHoverCard(
          runtime,
          uri,
          doc->language_id,
          current_hover,
          add_watch_from_hover,
          quick_fix_from_hover,
          on_hover_card_hover,
          [hover_overlay] { hover_overlay = std::nullopt; }
      ),
    }.With(
        Padding(EdgeInsets{.top = pt.y, .right = 12.0F, .bottom = 0.0F, .left = pt.x}),
        Align(HorizontalAlignment::Start, VerticalAlignment::Start)
    );
  }

  View anchored_sig_layer;
  if (sig_anchored) {
    const Point pt = *current_sig->anchor_offset;
    anchored_sig_layer = Stack {
      EditorSignatureHelpCard(
          current_sig,
          [signature_overlay](std::uint32_t next_idx) {
            if (auto cur = signature_overlay.Get()) {
              cur->active_signature = next_idx;
              signature_overlay = std::move(cur);
            }
          },
          [signature_overlay] { signature_overlay = std::nullopt; }
      ),
    }.With(
        Padding(EdgeInsets{.top = pt.y, .right = 12.0F, .bottom = 0.0F, .left = pt.x}),
        Align(HorizontalAlignment::Start, VerticalAlignment::Start)
    );
  }

  View editor_with_find = Stack {
    std::move(editor),
    std::move(anchored_sig_layer),
    std::move(anchored_hover_layer),
    Stack {
      Column {
        is_active_group ? EditorFindBar(runtime, controller, is_read_only, editor_focus, state) : View{},
        EditorRenameBar(runtime, uri, rename_open, rename_input, rename_pos, editor_focus),
        hover_anchored
            ? View{}
            : EditorHoverCard(
                  runtime,
                  uri,
                  doc->language_id,
                  current_hover,
                  add_watch_from_hover,
                  quick_fix_from_hover,
                  on_hover_card_hover,
                  [hover_overlay, editor_focus] {
                    hover_overlay = std::nullopt;
                    editor_focus.RequestFocus();
                  }
              ),
        sig_anchored
            ? View{}
            : EditorSignatureHelpCard(
                  current_sig,
                  [signature_overlay](std::uint32_t next_idx) {
                    if (auto cur = signature_overlay.Get()) {
                      cur->active_signature = next_idx;
                      signature_overlay = std::move(cur);
                    }
                  },
                  [signature_overlay, editor_focus] {
                    signature_overlay = std::nullopt;
                    editor_focus.RequestFocus();
                  }
              ),
        EditorLocationsCard(runtime, locations_overlay.Get(), [locations_overlay, editor_focus] {
          locations_overlay = std::nullopt;
          editor_focus.RequestFocus();
        }),
        EditorCodeActionsCard(runtime, code_actions_overlay.Get(), [code_actions_overlay, editor_focus] {
          code_actions_overlay = std::nullopt;
          editor_focus.RequestFocus();
        }),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::End)),
    }.With(
        Padding(EdgeInsets{.top = 8.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::End, VerticalAlignment::Start)
    ),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::PointerIntercept>([runtime, state, current_cursor_pos](const PointerEvent& ev) {
        if (ev.type == PointerEventType::Down && !state->tab_id.empty() &&
            runtime->Workbench()->ActiveEditorTabId() != state->tab_id) {
          (void)runtime->Workbench()->ActivateEditorTab(state->tab_id);
          runtime->Workbench()->SetActiveCursor(current_cursor_pos());
        }
        return false;
      })
      .On<ViewEvents::KeyIntercept>(
          [runtime, dismiss_editor_overlays, signature_overlay, locations_overlay, code_actions_overlay,
           rename_open](const KeyEvent& ev) {
            if (ev.type != KeyEventType::Down) {
              return false;
            }
            if (ev.key == Key::Escape) {
              return dismiss_editor_overlays();
            }
            if (ev.modifiers == KeyModifiers{} && (ev.key == Key::ArrowUp || ev.key == Key::ArrowDown) &&
                !locations_overlay.Get().has_value() && !code_actions_overlay.Get().has_value() &&
                !static_cast<bool>(rename_open) && !runtime->Workbench()->IsFindBarVisible()) {
              if (auto cur = signature_overlay.Get(); cur && cur->help.signatures.size() > 1U) {
                const std::uint32_t n = static_cast<std::uint32_t>(cur->help.signatures.size());
                cur->active_signature = (ev.key == Key::ArrowUp)
                                            ? (cur->active_signature == 0U ? (n - 1U) : (cur->active_signature - 1U))
                                            : ((cur->active_signature + 1U) % n);
                signature_overlay = std::move(cur);
                return true;
              }
            }
            return false;
          });

  if (doc->is_large_file) {
    return Column {
      Row {
        Text(static_cast<bool>(loading_large)
                 ? "Opening large file via zero-copy mmap..."
                 : "Large File Mode · Heavy semantic sync bypassed · Instant viewport highlighting active")
            .Style(TextStyle{.font = Font::System(11.5F), .foreground = pal.git_warning}),
      }.With(
          Padding(EdgeInsets::Symmetric(12.0F, 4.0F)),
          Background{WithAlpha(pal.git_warning, 0.10F)}
      ),
      Divider(),
      std::move(editor_with_find),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
  }

  const auto conflict_blocks = conflict_blocks_state.Get();
  const auto repo_rel_path = ResolveGitRepoRelativePath(*runtime->Git(), norm_uri);
  bool is_git_conflicted = false;
  if (repo_rel_path && git_summary.is_repository) {
    for (const auto& ch : git_summary.changes) {
      if (ch.conflicted && ch.path == *repo_rel_path) {
        is_git_conflicted = true;
        break;
      }
    }
  }
  View conflict_bar;
  if (!conflict_blocks.empty() || is_git_conflicted) {
    const std::size_t cur_idx =
        conflict_blocks.empty() ? 0U : std::min<std::size_t>(active_conflict_idx.Get(), conflict_blocks.size() - 1U);
    conflict_bar = EditorMergeConflictBar(
        conflict_blocks,
        cur_idx,
        is_git_conflicted,
        is_read_only,
        [controller, conflict_blocks, active_conflict_idx](std::size_t next_idx) {
          if (next_idx < conflict_blocks.size()) {
            active_conflict_idx = next_idx;
            (void)controller.GotoPosition(ce::TextPosition{conflict_blocks[next_idx].start_line, 0});
          }
        },
        [runtime, uri, controller, state, conflict_blocks, cur_idx, refresh_conflicts,
         schedule_git_diff_recompute](detail::GitConflictChoice choice) {
          if (cur_idx >= conflict_blocks.size()) {
            return;
          }
          std::string live_text;
          if (const auto live_doc = controller.GetDocument()) {
            live_text = live_doc->GetText();
          } else if (state->bound_document) {
            live_text = state->bound_document->GetText();
          }
          auto edit = detail::GitInternal::BuildConflictResolutionEdit(live_text, conflict_blocks[cur_idx], choice);
          if (!edit) {
            return;
          }
          std::vector<ce::TextEdit> ce_edits;
          ce_edits.push_back(ce::TextEdit{
              ce::TextRange{
                  ce::TextPosition{edit->range.start.line, edit->range.start.column},
                  ce::TextPosition{edit->range.end.line, edit->range.end.column},
              },
              edit->new_text,
          });
          std::vector<DocumentChange> doc_changes;
          doc_changes.push_back(DocumentChange{.range = edit->range, .text = edit->new_text});
          state->applying_external_sync = true;
          const bool applied = controller.ApplyTextEdits(std::move(ce_edits));
          state->applying_external_sync = false;
          if (applied) {
            std::optional<std::string> full_text;
            if (const auto live_doc = controller.GetDocument()) {
              full_text = live_doc->GetText();
            }
            (void)runtime->Documents()->UpdateDocumentText(uri, std::move(full_text), std::move(doc_changes),
                                                           state->pane_id);
            refresh_conflicts();
            schedule_git_diff_recompute(true);
          }
        },
        [runtime, uri, tasks, rel = repo_rel_path.value_or(std::string{})] {
          if (rel.empty()) {
            return;
          }
          tasks.Launch([runtime, uri, rel]() -> Task<void> {
            auto saved = co_await runtime->SaveDocumentAsync(uri, SaveDocumentOptions{
                .is_auto_save = false,
                .run_save_actions = false,
                .refresh_git = false,
            });
            if (!saved.Succeeded()) {
              runtime->Workbench()->SetStatusMessage(
                  StringVariant::Format(::huxerui_ide::strings::msg_save_failed_fmt, saved.Error().message), true);
              co_return;
            }
            auto res = co_await runtime->Git()->ResolveConflictAsync(rel, GitConflictResolution::Worktree);
            if (res.Succeeded()) {
              runtime->Workbench()->SetStatusMessage(
                  StringVariant::Format(::huxerui_ide::strings::msg_git_conflict_resolved_fmt, rel), false);
            } else {
              runtime->Workbench()->SetStatusMessage(
                  StringVariant::Format(::huxerui_ide::strings::msg_git_conflict_resolve_failed_fmt,
                                        res.Error().message),
                  true);
            }
          });
        }
    );
  }

  View external_change_bar;
  if (!doc->is_synthetic && !doc->is_untitled && (has_external_change || external_deleted)) {
    external_change_bar = EditorExternalChangeBar(
        external_deleted,
        [runtime, uri, tasks] {
          tasks.Launch([runtime, uri]() -> Task<void> {
            (void)co_await runtime->Documents()->ReloadFromDiskAsync(uri, true);
          });
        },
        [runtime, uri, doc, tasks] {
          if (!doc || !doc->file) {
            return;
          }
          tasks.Launch([runtime, uri, doc]() -> Task<void> {
            auto read = co_await doc->file->ReadTextAsync();
            if (!read.Succeeded()) {
              runtime->Workbench()->SetStatusMessage(read.Error().message, true);
              co_return;
            }
            const auto live = detail::RuntimeInternal::ReadLiveEditorText(*runtime, uri);
            const std::string modified_text = live ? *live : doc->text;
            (void)runtime->OpenDiffView(DiffSessionRequest{
                .uri = "diff://external/" + doc->display_name,
                .title = doc->display_name + " (Disk ↔ Unsaved)",
                .language_id = doc->language_id,
                .original_text = std::move(read).Value(),
                .modified_text = modified_text,
                .modified_target_uri = uri,
            });
          });
        },
        [runtime, uri] {
          detail::DocumentInternal::SetExternalChangeState(*runtime->Documents(), uri, false, false);
        },
        [runtime, uri] {
          detail::RuntimeInternal::RequestSaveDocumentInteractive(*runtime, uri);
        },
        [runtime, uri, tab_id] {
          if (!tab_id.empty()) {
            detail::RuntimeInternal::RequestCloseTab(*runtime, tab_id);
          } else {
            detail::RuntimeInternal::RequestCloseGuard(*runtime, {uri}, [runtime, uri] {
              (void)runtime->Documents()->Close(uri);
            });
          }
        }
    );
  }

  // Keep stable keyed child slots regardless of whether external-change or merge-conflict bars are
  // visible so toggling banners never shifts child indices or re-attaches CodeEditor's controller.
  return Column {
    Column {std::move(external_change_bar), std::move(conflict_bar)}
        .With(CrossAlign(CrossAxisAlignment::Stretch))
        .Key("editor-conflict-bar-slot"),
    std::move(editor_with_find).Key("editor-surface-host"),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch));
#else
  auto editing = UseState(TextEditingValue{.text = detail::SanitizeUtf8Lossy(doc->text)});
  return Column {
    TextField(editing)
        .LineLimits(TextFieldLineLimits::MultiLine(12))
        .ReadOnly(doc->is_read_only)
        .Placeholder(UseIdeString(s::editor_start_typing, "Start typing..."))
        .OnChanged([runtime, uri, editing](const TextEditingValue& next) {
          editing = next;
          (void)runtime->Documents()->UpdateDocumentText(uri, next.text);
        })
        .With(Grow()),
  }.With(Grow(), Padding(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));
#endif
}

} // namespace huxerui::ide::ui
