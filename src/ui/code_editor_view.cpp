#include "ui/internal_ui.h"
#include "ui/debug_gutter_icons.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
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

std::string ShortcutText(std::string_view mac_text, std::string_view other_text) {
#if defined(__APPLE__)
  return std::string(mac_text);
#else
  return std::string(other_text);
#endif
}

/// Holds per-mounted-pane CodeEditor event-bus and language-intelligence synchronization state.
struct EditorPaneBinding final {
  std::string pane_id;
  DocumentEventBus::Subscription bus_subscription;
  std::function<void()> diag_unsubscribe;
  std::function<void()> debug_bp_unsubscribe;
  std::function<void()> debug_frame_unsubscribe;
  TaskHandle doc_highlight_task;
  TaskHandle hover_dwell_task;
  TaskHandle sig_help_task;
  std::uint64_t highlight_generation = 0;
  std::uint64_t hover_generation = 0;
  std::uint64_t sig_generation = 0;
  std::optional<TextPosition> last_hover_pos;
  bool pointer_over_editor = false;
  bool applying_external_sync = false;
  bool ready = false;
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

std::optional<Point> ComputeAnchoredOverlayOffset(
    const ce::EditorController& controller,
    std::optional<Rect> anchor_rect,
    float card_width,
    float card_est_height,
    bool prefer_above
) {
  if (!anchor_rect) {
    return std::nullopt;
  }
  const auto metrics = controller.GetScrollMetrics();
  const float vp_w = (metrics && metrics->viewport_size.width > 0.0F) ? metrics->viewport_size.width : 800.0F;
  const float vp_h = (metrics && metrics->viewport_size.height > 0.0F) ? metrics->viewport_size.height : 600.0F;
  const float max_x = std::max(8.0F, vp_w - card_width - 12.0F);
  const float x = std::clamp(anchor_rect->x, 8.0F, max_x);
  const float below_y = anchor_rect->y + anchor_rect->height + 6.0F;
  const float above_y = anchor_rect->y - card_est_height - 6.0F;
  float y = below_y;
  if (prefer_above) {
    y = (above_y >= 8.0F) ? above_y : std::min(below_y, std::max(8.0F, vp_h - card_est_height - 8.0F));
  } else if (below_y + card_est_height > vp_h - 8.0F && above_y >= 8.0F) {
    y = above_y;
  }
  y = std::clamp(y, 8.0F, std::max(8.0F, vp_h - 64.0F));
  return Point{x, y};
}

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
markdown::MarkdownStyle BuildCompactHoverMarkdownStyle(const ThemeSpec& theme) {
  markdown::MarkdownStyle st = markdown::MarkdownStyle::FromTheme(theme);
  st.body = TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface};
  st.code = TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface};
  st.heading_sizes = {15.0F, 14.0F, 13.0F, 12.5F, 12.0F, 11.5F};
  st.block_spacing = 6.0F;
  st.list_spacing = 2.0F;
  st.indent = 14.0F;
  st.code_padding = 6.0F;
  st.corner_radius = 5.0F;
  st.blank_line_height = 8.0F;
  return st;
}
#endif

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

/// Bridges LanguageManager diagnostics, semantic highlighting, and inlay hints into CodeEditor
/// without conflicting with SweetLine lexical syntax spans.
class IdeLanguageDecorationProvider final : public ce::DecorationProvider {
public:
  IdeLanguageDecorationProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri)
      : runtime_(std::move(runtime)), uri_(std::move(uri)) {}

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {
        ce::DecorationType::Diagnostic,
        ce::DecorationType::SemanticHighlight,
        ce::DecorationType::InlayHint,
    };
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    auto rt = runtime_.lock();
    if (!rt || receiver.IsCancelled()) {
      co_return;
    }

    const auto diags = rt->Languages()->DiagnosticsForUri(uri_);
    ce::LineDecorations<ce::Diagnostic> line_diags;
    const std::size_t line_count = context.total_line_count;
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
              context.document.IsValid() && ln < context.document.GetLineCount()
                  ? context.document.GetLineColumns(ln)
                  : 1U;
          const std::uint32_t col = (ln == start_line) ? d.range.start.column : 0U;
          const std::uint32_t end_col = (ln == end_line) ? d.range.end.column : static_cast<std::uint32_t>(line_cols);
          const std::uint32_t len = end_col > col ? (end_col - col) : 1U;
          line_diags[ln].push_back(ce::Diagnostic{.column = col, .length = len, .severity = sev});
        }
      }
    }

    const bool sem_enabled = rt->Languages()->IsSemanticHighlightingEnabled();
    const bool inlay_enabled = rt->Languages()->IsInlayHintsEnabled();

    ce::DecorationResult immediate;
    immediate.diagnostics = {std::move(line_diags), ce::ApplyMode::ReplaceAll};
    if (!sem_enabled) {
      immediate.semantic_spans = {{}, ce::ApplyMode::ReplaceAll};
    }
    if (!inlay_enabled) {
      immediate.inlay_hints = {{}, ce::ApplyMode::ReplaceAll};
    }
    (void)receiver.Accept(std::move(immediate));

    if (receiver.IsCancelled() || !context.viewport_settled || (!sem_enabled && !inlay_enabled)) {
      co_return;
    }

    const std::uint32_t start_ln =
        static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.requested_line_range.start));
    const std::uint32_t end_ln =
        static_cast<std::uint32_t>(std::max<std::int32_t>(static_cast<std::int32_t>(start_ln),
                                                          context.requested_line_range.end));
    const TextRange visible_range{TextPosition{start_ln, 0}, TextPosition{end_ln, 10000}};

    if (sem_enabled) {
      auto tokens = co_await rt->Languages()->SemanticTokensAsync(uri_, visible_range);
      if (receiver.IsCancelled()) {
        co_return;
      }
      ce::LineDecorations<ce::StyleSpan> line_spans;
      for (const auto& tok : tokens) {
        if (tok.length == 0) {
          continue;
        }
        line_spans[tok.line].push_back(ce::StyleSpan{
            .column = tok.start_column,
            .length = tok.length,
            .style_id = MapSemanticTokenStyleId(tok.kind, tok.modifiers),
        });
      }
      ce::DecorationResult sem_res;
      sem_res.semantic_spans = {std::move(line_spans), ce::ApplyMode::ReplaceRange};
      (void)receiver.Accept(std::move(sem_res));
    }

    if (inlay_enabled && !receiver.IsCancelled()) {
      auto hints = co_await rt->Languages()->InlayHintsAsync(uri_, visible_range);
      if (receiver.IsCancelled()) {
        co_return;
      }
      ce::LineDecorations<ce::InlayHint> line_hints;
      for (const auto& h : hints) {
        std::string text;
        if (h.padding_left) {
          text.push_back(' ');
        }
        text += h.label;
        if (h.padding_right) {
          text.push_back(' ');
        }
        if (!text.empty()) {
          line_hints[h.position.line].push_back(ce::InlayHint::Text(h.position.column, std::move(text)));
        }
      }
      ce::DecorationResult hint_res;
      hint_res.inlay_hints = {std::move(line_hints), ce::ApplyMode::ReplaceRange};
      (void)receiver.Accept(std::move(hint_res));
    }
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  std::string uri_;
};

/// Bridges DebugManager breakpoints and active stopped stack frames into CodeEditor's native
/// gutter icon and full-row LineBackground decoration layers without disturbing syntax foregrounds.
class IdeDebugDecorationProvider final : public ce::DecorationProvider {
public:
  IdeDebugDecorationProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri)
      : runtime_(std::move(runtime)), uri_(VfsRegistry::NormalizeUri(uri)) {}

  void SetDarkTheme(bool dark) noexcept {
    dark_.store(dark, std::memory_order_relaxed);
  }

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {
        ce::DecorationType::GutterIcon,
        ce::DecorationType::LineBackground,
    };
  }

  Task<void> ProvideDecorations(ce::DecorationContext, ce::DecorationReceiver receiver) override {
    auto rt = runtime_.lock();
    if (!rt || receiver.IsCancelled()) {
      co_return;
    }

    const auto bps = rt->Debug()->BreakpointsForUri(uri_);
    const auto snap = rt->Debug()->Snapshot();
    const bool session_live =
        (snap.status == DebugSessionStatus::Running || snap.status == DebugSessionStatus::Paused);
    const bool paused_here =
        (snap.status == DebugSessionStatus::Paused && snap.active_frame.has_value() &&
         VfsRegistry::NormalizeUri(snap.active_frame->source_uri) == uri_);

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

      const bool dark = dark_.load(std::memory_order_relaxed);
      line_bgs[pc_line] = ce::LineBackground{
          .line_color = dark ? Color::Rgb(245, 158, 11, 0.22F) : Color::Rgb(245, 158, 11, 0.19F),
          .gutter_color = dark ? Color::Rgb(245, 158, 11, 0.14F) : Color::Rgb(245, 158, 11, 0.12F),
      };
    }

    ce::DecorationResult res;
    res.gutter_icons = {std::move(gutter_icons), ce::ApplyMode::ReplaceAll};
    res.line_backgrounds = {std::move(line_bgs), ce::ApplyMode::ReplaceAll};
    (void)receiver.Accept(std::move(res));
    co_return;
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
  std::string uri_;
  std::atomic<bool> dark_{false};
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

/// Bridges LanguageManager completion queries into CodeEditor's native CompletionProvider pipeline.
class IdeLanguageCompletionProvider final : public ce::CompletionProvider {
public:
  IdeLanguageCompletionProvider(std::weak_ptr<IdeRuntime> runtime, std::string uri, std::string language_id)
      : runtime_(std::move(runtime)), uri_(std::move(uri)), language_id_(std::move(language_id)) {}

  bool IsTriggerCharacter(std::string_view character) const override {
    auto rt = runtime_.lock();
    if (!rt || character.empty()) {
      return false;
    }
    const auto triggers = rt->Languages()->TriggerCharactersForLanguage(language_id_);
    for (const auto& t : triggers) {
      if (t == character) {
        return true;
      }
    }
    return false;
  }

  bool NeedsLineText() const noexcept override { return false; }

  Task<ce::CompletionResult> ProvideCompletions(ce::CompletionContext context) override {
    ce::CompletionResult out;
    auto rt = runtime_.lock();
    if (!rt) {
      co_return out;
    }
    const TextPosition pos{
        static_cast<std::uint32_t>(context.cursor_position.line),
        static_cast<std::uint32_t>(context.cursor_position.column),
    };
    std::optional<std::string> trig;
    if (context.trigger_kind == ce::CompletionTriggerKind::Character && !context.trigger_character.empty()) {
      trig = context.trigger_character;
    }
    auto items = co_await rt->Languages()->CompleteAsync(uri_, pos, std::move(trig));
    out.items.reserve(items.size());
    for (auto& it : items) {
      ce::CompletionItem ci;
      ci.label = std::move(it.label);
      ci.detail = std::move(it.detail);
      ci.documentation = std::move(it.documentation);
      ci.sort_key = std::move(it.sort_text);
      ci.kind = ToEditorCompletionKind(it.kind);
      if (!it.insert_text.empty()) {
        ci.insert_text = std::move(it.insert_text);
      }
      if (it.text_edit) {
        ci.text_edit = ce::TextEdit{
            ce::TextRange{
                ce::TextPosition{it.text_edit->range.start.line, it.text_edit->range.start.column},
                ce::TextPosition{it.text_edit->range.end.line, it.text_edit->range.end.column},
            },
            std::move(it.text_edit->new_text),
        };
      }
      out.items.push_back(std::move(ci));
    }
    co_return out;
  }

private:
  std::weak_ptr<IdeRuntime> runtime_;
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
View EditorHoverCard(
    std::optional<HoverOverlayPayload> hover_state,
    std::function<void(std::string)> on_add_watch,
    std::function<void()> on_close
) {
  if (!hover_state) {
    return View{};
  }
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto close_icon = ResolveIdeIcon("close", 13.0F);
  const auto plus_icon = ResolveIdeIcon("plus", 12.0F);

  std::vector<View> rows;
  if (hover_state->debug_eval) {
    const auto& ev = *hover_state->debug_eval;
    rows.push_back(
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
                ? View(IconButton(*plus_icon, "Add to Watch")
                           .With(Tooltip("Add '" + ev.expression + "' to Watch"))
                           .OnClick([on_add_watch, expr = ev.expression] { on_add_watch(expr); }))
                : View{},
          }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
          Text(ev.value)
              .Style(TextStyle{.font = Font::Monospace(12.0F), .foreground = theme.colors.on_surface}),
        }.With(
            Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
            Spacing(4.0F),
            CrossAlign(CrossAxisAlignment::Stretch),
            Background{WithAlpha(theme.colors.primary, dark ? 0.14F : 0.08F)},
            Border{.color = WithAlpha(theme.colors.primary, 0.28F), .width = 1.0F},
            CornerRadius(6.0F)
        )
    );
    if (!hover_state->diagnostics.empty() || !hover_state->markdown.empty()) {
      rows.push_back(Divider());
    }
  }
  for (const auto& d : hover_state->diagnostics) {
    const Color dot = d.severity == sdk::DiagnosticSeverity::Error
                          ? pal.git_deleted
                          : (d.severity == sdk::DiagnosticSeverity::Warning ? pal.git_warning : theme.colors.primary);
    rows.push_back(
        Row {
          Column {}.With(Frame{.width = 6.0F, .height = 6.0F}, Background{dot}, CornerRadius(3.0F)),
          Text(d.message)
              .Style(TextStyle{.font = Font::System(11.5F), .foreground = theme.colors.on_surface})
              .With(Grow()),
        }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center))
    );
  }
  if (!hover_state->diagnostics.empty() && !hover_state->markdown.empty()) {
    rows.push_back(Divider());
  }
  if (!hover_state->markdown.empty()) {
#if defined(HUXERUI_IDE_HAS_MARKDOWN)
    bool rendered_md = false;
    try {
      auto md_doc = markdown::ParseMarkdown(hover_state->markdown, markdown::ParseOptions::GitHub());
      markdown::MarkdownOptions md_opts;
      md_opts.style = BuildCompactHoverMarkdownStyle(theme);
      md_opts.selectable = true;
      rows.push_back(markdown::Markdown(std::move(md_doc), std::move(md_opts)));
      rendered_md = true;
    } catch (...) {
    }
    if (!rendered_md) {
      rows.push_back(
          Text(hover_state->markdown)
              .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
      );
    }
#else
    rows.push_back(
        Text(hover_state->markdown)
            .Style(TextStyle{.font = Font::Monospace(11.5F), .foreground = theme.colors.on_surface})
    );
#endif
  }

  return Column {
    Row {
      Text(hover_state->debug_eval ? "Debug Value" : "Symbol Info")
          .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::SemiBold),
                           .foreground = pal.muted_text})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, "Close Hover").OnClick(std::move(on_close)))
                 : View(Button("Close").OnClick(std::move(on_close))),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    ScrollView(Column(std::move(rows)).With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 220.0F}),
  }.With(
      Frame{.width = 400.0F, .max_width = 460.0F},
      Padding(EdgeInsets::All(10.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  ).Key("editor-hover-card");
}

[[huxerui::composable]]
View EditorSignatureHelpCard(
    std::optional<SignatureOverlayPayload> sig_state,
    std::function<void(std::uint32_t)> on_select_signature,
    std::function<void()> on_close
) {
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
                            .background = WithAlpha(theme.colors.primary, dark ? 0.16F : 0.10F),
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
    overload_controls = Row {
      up_icon ? View(IconButton(*up_icon, "Previous Overload").OnClick([on_select_signature, active_idx, sig_count] {
                  on_select_signature(active_idx == 0U ? (sig_count - 1U) : (active_idx - 1U));
                }))
              : View{},
      Text(std::to_string(active_idx + 1U) + "/" + std::to_string(sig_count))
          .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text}),
      down_icon ? View(IconButton(*down_icon, "Next Overload").OnClick([on_select_signature, active_idx, sig_count] {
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
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 10.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 4.0F}, .blur_radius = 14.0F}
  ).Key("editor-signature-help-card");
}

[[huxerui::composable]]
View EditorLocationsCard(
    std::shared_ptr<IdeRuntime> runtime,
    std::optional<LocationsOverlayPayload> state,
    std::function<void()> on_close
) {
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

  std::vector<View> rows;
  rows.reserve(state->locations.size());
  for (std::size_t i = 0; i < state->locations.size(); ++i) {
    const sdk::Location loc = state->locations[i];
    const std::string rel = RelativePathForUri(runtime, loc.uri);
    const std::string pos_str =
        std::to_string(loc.range.start.line + 1U) + ":" + std::to_string(loc.range.start.column + 1U);
    rows.push_back(
        Row {
          Text(rel)
              .Style(TextStyle{.font = Font::System(12.0F), .foreground = theme.colors.on_surface})
              .LineLimit(1)
              .Overflow(TextOverflow::Ellipsis)
              .With(Grow()),
          Text(pos_str)
              .Style(TextStyle{.font = Font::Monospace(10.5F), .foreground = pal.muted_text})
              .With(Padding(EdgeInsets::Symmetric(5.0F, 0.5F)), Background{pal.hover_bg}, CornerRadius(4.0F)),
        }.With(
            Frame{.height = 26.0F},
            Padding(EdgeInsets::Symmetric(8.0F, 0.0F)),
            Spacing(8.0F),
            CrossAlign(CrossAxisAlignment::Center),
            CornerRadius(5.0F),
            PointerCursor(PointerCursorKind::Hand)
        )
            .Key("loc-item-" + std::to_string(i))
            .OnClick([runtime, tasks, loc, on_close] {
              on_close();
              tasks.Launch([runtime, loc]() -> Task<void> {
                (void)co_await runtime->OpenFileAtPositionAsync(loc.uri, loc.range.start);
              });
            })
    );
  }

  return Column {
    Row {
      Text(state->title + " (" + std::to_string(state->locations.size()) + ")")
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, "Close").OnClick(on_close))
                 : View(Button("Close").OnClick(on_close)),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 220.0F}),
  }.With(
      Frame{.width = 380.0F, .max_width = 460.0F},
      Padding(EdgeInsets::All(8.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  ).Key("editor-locations-card");
}

[[huxerui::composable]]
View EditorCodeActionsCard(
    std::shared_ptr<IdeRuntime> runtime,
    std::optional<std::vector<sdk::CodeAction>> actions,
    std::function<void()> on_close
) {
  if (!actions) {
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
  const auto spark_icon = ResolveIdeIcon("sparkles", 13.0F);

  std::vector<View> rows;
  rows.reserve(actions->size());
  for (std::size_t i = 0; i < actions->size(); ++i) {
    const sdk::CodeAction act = (*actions)[i];
    rows.push_back(
        Row {
          spark_icon
              ? View(Image(*spark_icon)
                         .Tint(act.is_preferred ? theme.colors.primary : pal.muted_text)
                         .With(Frame{.width = 13.0F, .height = 13.0F}))
              : View{},
          Text(act.title)
              .Style(TextStyle{.font = Font::System(12.0F).WithWeight(act.is_preferred ? FontWeight::Medium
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
            CornerRadius(5.0F),
            PointerCursor(PointerCursorKind::Hand)
        )
            .Key("code-action-item-" + std::to_string(i))
            .OnClick([runtime, tasks, act, on_close] {
              on_close();
              tasks.Launch([runtime, act]() -> Task<void> {
                auto res = co_await runtime->Languages()->ApplyWorkspaceEditsAsync(act.edits);
                if (res.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage("Applied: " + act.title, false);
                } else {
                  runtime->Workbench()->SetStatusMessage("Quick Fix failed: " + res.Error().message, true);
                }
              });
            })
    );
  }

  return Column {
    Row {
      Text("Quick Fix")
          .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                           .foreground = theme.colors.on_surface})
          .With(Grow()),
      close_icon ? View(IconButton(*close_icon, "Close").OnClick(on_close))
                 : View(Button("Close").OnClick(on_close)),
    }.With(CrossAlign(CrossAxisAlignment::Center)),
    Divider(),
    ScrollView(Column(std::move(rows)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        .With(Frame{.max_height = 200.0F}),
  }.With(
      Frame{.width = 340.0F, .max_width = 420.0F},
      Padding(EdgeInsets::All(8.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  ).Key("editor-code-actions-card");
}

[[huxerui::composable]]
View EditorRenameBar(
    std::shared_ptr<IdeRuntime> runtime,
    std::string uri,
    State<bool> open_state,
    State<TextEditingValue> input_state,
    State<TextPosition> pos_state
) {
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

  auto commit = [runtime, tasks, uri, open_state, input_state, pos_state] {
    const std::string next_name = input_state->text;
    const TextPosition pos = pos_state;
    open_state = false;
    if (next_name.empty()) {
      return;
    }
    tasks.Launch([runtime, uri, pos, next_name]() -> Task<void> {
      auto edits = co_await runtime->Languages()->RenameAsync(uri, pos, next_name);
      if (edits.empty()) {
        runtime->Workbench()->SetStatusMessage("Rename returned no edits", true);
        co_return;
      }
      auto applied = co_await runtime->Languages()->ApplyWorkspaceEditsAsync(std::move(edits));
      if (applied.Succeeded()) {
        runtime->Workbench()->SetStatusMessage(
            "Renamed symbol in " + std::to_string(applied.Value()) + " file(s)", false);
      } else {
        runtime->Workbench()->SetStatusMessage("Rename failed: " + applied.Error().message, true);
      }
    });
  };

  return Row {
    Text("Rename")
        .Style(TextStyle{.font = Font::System(11.5F).WithWeight(FontWeight::SemiBold),
                         .foreground = theme.colors.primary}),
    TextField(input_state)
        .Placeholder("New symbol name...")
        .OnChanged([input_state](const TextEditingValue& v) { input_state = v; })
        .OnSubmitted(commit)
        .With(focus, Frame{.width = 200.0F}, Grow()),
    Button("Apply").OnClick(commit),
    close_icon ? View(IconButton(*close_icon, "Cancel Rename").OnClick([open_state] { open_state = false; }))
               : View{},
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
      Spacing(6.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{pal.elevated_bg},
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-rename-bar")
      .On<ViewEvents::KeyIntercept>([open_state](const KeyEvent& ev) {
        if (ev.type == KeyEventType::Down && ev.key == Key::Escape) {
          open_state = false;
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
View EditorFindBar(std::shared_ptr<IdeRuntime> runtime, ce::EditorController controller, bool read_only) {
  const auto wb = runtime->Workbench();
  const bool visible = wb->ObservableFindBarVisible();
  const bool replace_mode = wb->ObservableFindBarReplaceMode();
  if (!visible) {
    return View{};
  }

  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;

  auto find_val = UseState(TextEditingValue{});
  auto replace_val = UseState(TextEditingValue{});
  auto case_sensitive = UseState(false);
  auto whole_word = UseState(false);
  auto use_regex = UseState(false);
  auto match_label = UseState<std::string>(std::string{});
  auto match_error = UseState(false);
  auto find_focus = UseViewHandle();

  auto update_match_summary = [controller, match_label, match_error](const std::string& pattern) {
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
      match_label = "Invalid regex";
      match_error = true;
    } else if (st->match_count == 0) {
      match_label = "No results";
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

  Lifecycle([controller, find_focus, find_val, case_sensitive, whole_word, use_regex, run_search] {
    // Seed Find box with the current selection (if single-line and compact).
    const std::string selected = controller.GetSelectedText();
    if (!selected.empty() && selected.size() <= 120 && selected.find('\n') == std::string::npos) {
      find_val = TextEditingValue{.text = selected};
      run_search(selected, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                 static_cast<bool>(use_regex));
    }
    find_focus.RequestFocus();
    return [controller] { (void)controller.ClearSearch(); };
  });

  const auto chev_icon = ResolveIdeIcon(replace_mode ? "chevron_down" : "chevron_right", 13.0F);
  const auto prev_icon = ResolveIdeIcon("arrow_up", 13.5F);
  const auto next_icon = ResolveIdeIcon("arrow_down", 13.5F);
  const auto close_icon = ResolveIdeIcon("close", 13.5F);
  const auto rep_icon = ResolveIdeIcon("replace", 13.5F);
  const auto rep_all_icon = ResolveIdeIcon("replace_all", 13.5F);
  const std::string badge_text = match_label;
  const bool has_err = match_error;

  View replace_row;
  if (replace_mode && !read_only) {
    replace_row = Row {
      Column {}.With(Frame{.width = 24.0F, .height = 1.0F}),
      TextField(replace_val)
          .Placeholder("Replace")
          .OnChanged([replace_val](const TextEditingValue& v) { replace_val = v; })
          .OnSubmitted([controller, replace_val, find_val, update_match_summary] {
            (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
            update_match_summary(find_val->text);
          })
          .With(Grow()),
      rep_icon ? View(IconButton(*rep_icon, "Replace")
                          .With(Tooltip("Replace"))
                          .OnClick([controller, replace_val, find_val, update_match_summary] {
                            (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
                            update_match_summary(find_val->text);
                          }))
               : View(Button("Replace").OnClick([controller, replace_val, find_val, update_match_summary] {
                   (void)controller.ReplaceCurrentSearchMatch(replace_val->text);
                   update_match_summary(find_val->text);
                 })),
      rep_all_icon ? View(IconButton(*rep_all_icon, "Replace All")
                              .With(Tooltip("Replace All"))
                              .OnClick([controller, replace_val, find_val, update_match_summary] {
                                (void)controller.ReplaceAllSearchMatches(replace_val->text);
                                update_match_summary(find_val->text);
                              }))
                   : View(Button("All").OnClick([controller, replace_val, find_val, update_match_summary] {
                       (void)controller.ReplaceAllSearchMatches(replace_val->text);
                       update_match_summary(find_val->text);
                     })),
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center));
  }

  return Column {
    Row {
      !read_only && chev_icon
          ? View(IconButton(*chev_icon, "Toggle Replace")
                     .With(Tooltip("Toggle Replace"))
                     .OnClick([wb, replace_mode] { wb->SetFindBarVisible(true, !replace_mode); }))
          : View{},
      TextField(find_val)
          .Placeholder("Find")
          .OnChanged([find_val, case_sensitive, whole_word, use_regex, run_search](const TextEditingValue& v) {
            find_val = v;
            run_search(v.text, static_cast<bool>(case_sensitive), static_cast<bool>(whole_word),
                       static_cast<bool>(use_regex));
          })
          .OnSubmitted([controller, find_val, update_match_summary] {
            (void)controller.FindNextSearchMatch();
            update_match_summary(find_val->text);
          })
          .With(find_focus, Frame{.width = 190.0F}, Grow()),
      IdeIconToggle(
          "case_sensitive",
          static_cast<bool>(case_sensitive),
          "Match Case",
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
          "Match Whole Word",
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
          "Use Regular Expression",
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
                     .With(Padding(EdgeInsets::Symmetric(4.0F, 0.0F)))),
      prev_icon ? View(IconButton(*prev_icon, "Previous Match")
                           .With(Tooltip("Previous Match (Shift+Enter)"))
                           .OnClick([controller, find_val, update_match_summary] {
                             (void)controller.FindPreviousSearchMatch();
                             update_match_summary(find_val->text);
                           }))
                : View{},
      next_icon ? View(IconButton(*next_icon, "Next Match")
                           .With(Tooltip("Next Match (Enter)"))
                           .OnClick([controller, find_val, update_match_summary] {
                             (void)controller.FindNextSearchMatch();
                             update_match_summary(find_val->text);
                           }))
                : View{},
      close_icon ? View(IconButton(*close_icon, "Close Find Bar")
                            .With(Tooltip("Close (Esc)"))
                            .OnClick([wb, controller] {
                              (void)controller.ClearSearch();
                              wb->SetFindBarVisible(false);
                            }))
                 : View{},
    }.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)),
    std::move(replace_row),
  }.With(
      Padding(EdgeInsets::Symmetric(8.0F, 6.0F)),
      Spacing(5.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{pal.elevated_bg},
      Border{.color = is_m3 ? pal.hairline : pal.strong_border, .width = 1.0F},
      CornerRadius(is_m3 ? 12.0F : (is_flat ? 5.0F : 8.0F)),
      Shadow{.color = Color::Rgb(0, 0, 0, dark ? 0.48F : 0.14F), .offset = {0.0F, 6.0F}, .blur_radius = 18.0F}
  )
      .Key("editor-find-bar")
      .On<ViewEvents::KeyIntercept>([wb, controller, find_val, update_match_summary](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down) {
          return false;
        }
        if (ev.key == Key::Escape) {
          (void)controller.ClearSearch();
          wb->SetFindBarVisible(false);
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
View IdeCodeEditorSurface(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  const auto doc = runtime->Documents()->Find(uri);
  const ThemeSpec& theme = UseTheme();
  if (!doc) {
    return Column {
      Spacer(),
      Text("Document not loaded.").With(Foreground(theme.colors.on_surface_variant)),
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
      Text("Binary file cannot be displayed in the text editor")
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
  const auto wb = runtime->Workbench();
  const auto clipboard = TryUseClipboard();

  const auto wb_style = UseIdeWorkbenchStyle();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool word_wrap = wb->ObservableWordWrap();
  const std::uint32_t tab_size = wb->ObservableTabSize();
  const bool insert_spaces = wb->ObservableInsertSpaces();
  const float font_size = wb->ObservableEditorFontSize();
  const bool show_whitespace = wb->ObservableShowWhitespace();
  const bool show_line_numbers = wb->ObservableShowLineNumbers();
  const std::uint64_t settings_rev = runtime->Settings()->ObservableRevision();
  (void)settings_rev;
  const float line_height_mult = static_cast<float>(runtime->Settings()->GetFloat("editor.lineHeight", 1.48));
  const bool sticky_gutter = runtime->Settings()->GetBool("editor.stickyGutter", true);
  const std::string configured_syntax = runtime->Settings()->GetString("editor.syntaxTheme", "auto");
  const bool use_theme_syntax = (configured_syntax.empty() || configured_syntax == "auto");
  const std::string syntax_theme = ResolveEffectiveSyntaxTheme(configured_syntax, wb_style, runtime->Themes());
  const bool rainbow_brackets = runtime->Settings()->GetBool("editor.rainbowBrackets", false);

  // Reuse per-URI cached CodeEditor document, syntax provider, and language config across tab switches.
  const auto cached = detail::RuntimeInternal::GetOrCreateEditorEntry(*runtime, doc);
  const bool inlay_enabled = runtime->Languages()->ObservableInlayHintsEnabled();
  const bool semantic_enabled = runtime->Languages()->ObservableSemanticHighlightingEnabled();

  auto lang_deco_state = UseState<std::shared_ptr<ce::DecorationProvider>>(nullptr);
  if (!lang_deco_state.Get() && !doc->is_large_file) {
    lang_deco_state = std::make_shared<IdeLanguageDecorationProvider>(runtime, uri);
  }
  auto debug_deco_state = UseState<std::shared_ptr<IdeDebugDecorationProvider>>(nullptr);
  if (!debug_deco_state.Get() && !doc->is_synthetic) {
    debug_deco_state = std::make_shared<IdeDebugDecorationProvider>(runtime, uri);
  }
  const bool is_dark_theme = theme.brightness == ThemeBrightness::Dark;
  if (const auto dbg_deco = debug_deco_state.Get()) {
    dbg_deco->SetDarkTheme(is_dark_theme);
  }
  auto lang_comp_state = UseState<std::shared_ptr<ce::CompletionProvider>>(nullptr);
  if (!lang_comp_state.Get() && !doc->is_large_file && !doc->is_read_only) {
    lang_comp_state = std::make_shared<IdeLanguageCompletionProvider>(runtime, uri, doc->language_id);
  }

  auto hover_overlay = UseState<std::optional<HoverOverlayPayload>>(std::nullopt);
  auto signature_overlay = UseState<std::optional<SignatureOverlayPayload>>(std::nullopt);
  auto locations_overlay = UseState<std::optional<LocationsOverlayPayload>>(std::nullopt);
  auto code_actions_overlay = UseState<std::optional<std::vector<sdk::CodeAction>>>(std::nullopt);
  auto rename_open = UseState(false);
  auto rename_input = UseState(TextEditingValue{});
  auto rename_pos = UseState(TextPosition{});

  auto holder = UseState<std::shared_ptr<EditorPaneBinding>>(nullptr);
  if (!holder.Get()) {
    auto created = std::make_shared<EditorPaneBinding>();
    created->pane_id = "pane-" + std::to_string(g_next_pane_id.fetch_add(1, std::memory_order_relaxed));
    holder = created;
  }
  const std::shared_ptr<EditorPaneBinding> state = holder.Get();
  auto loading_large = UseState(doc->is_large_file && !cached->loaded_from_disk);

  Lifecycle([controller, state] {
    if (state->ready) {
      (void)controller.RequestDecorationRefresh();
    }
  }, inlay_enabled, semantic_enabled, is_dark_theme);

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
    const auto offset = ComputeAnchoredOverlayOffset(controller, anchor_rect, 400.0F, 180.0F, false);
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
      for (const auto& d : runtime->Languages()->DiagnosticsForUri(uri)) {
        if (pos.line >= d.range.start.line && pos.line <= d.range.end.line) {
          diags_at_pos.push_back(d);
        }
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

  auto invoke_format_document = [runtime, uri, controller, tasks, wb, state]() {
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
    const sdk::FormattingOptions fmt_opts{
        .tab_size = wb->TabSize(),
        .insert_spaces = wb->InsertSpaces(),
        .trim_trailing_whitespace = true,
        .insert_final_newline = false,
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
    rename_input = TextEditingValue{.text = word};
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

  auto dismiss_editor_overlays = [hover_overlay, signature_overlay, locations_overlay, code_actions_overlay,
                                  rename_open]() -> bool {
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
    return dismissed;
  };

  Lifecycle([runtime, uri, doc, cached, controller, state, tasks, loading_large,
             invoke_show_hover, invoke_goto_def, invoke_find_refs, invoke_rename, invoke_quick_fix,
             invoke_signature_help, invoke_format_document, dismiss_editor_overlays] {
    // Asynchronous zero-copy mmap open for large files (> policy threshold) once per URI lifetime.
    if (doc->is_large_file && !cached->loaded_from_disk) {
      tasks.Launch([runtime, uri, doc, controller, loading_large]() -> Task<void> {
        auto opened = co_await RunWorker([doc]() -> ce::Document { return LoadLargeDocumentOnWorker(doc); });
        detail::RuntimeInternal::FinishLargeFileLoad(*runtime, uri, opened);
        controller.LoadDocument(opened);
        loading_large = false;
      });
    }

    // Refresh CodeEditor diagnostics whenever LanguageManager publishes updated buckets for this URI.
    state->diag_unsubscribe = runtime->Languages()->SubscribeDiagnosticsChanged(
        [uri, controller, state](std::string_view changed_uri) {
          if (!state->ready) {
            return;
          }
          if (changed_uri.empty() || changed_uri == uri) {
            (void)controller.RequestDecorationRefresh();
          }
        }
    );

    const std::string norm_uri = VfsRegistry::NormalizeUri(uri);
    state->debug_bp_unsubscribe = runtime->Debug()->SubscribeBreakpointsChanged(
        [norm_uri, controller, state](std::string_view changed_uri) {
          if (!state->ready) {
            return;
          }
          if (changed_uri.empty() || changed_uri == norm_uri) {
            (void)controller.RequestDecorationRefresh();
          }
        }
    );
    state->debug_frame_unsubscribe = runtime->Debug()->SubscribeStoppedFrameChanged(
        [controller, state](const std::optional<DebugStackFrame>&) {
          if (state->ready) {
            (void)controller.RequestDecorationRefresh();
          }
        }
    );

    // Bind active editor imperative hooks so menus, shortcuts, mobile symbol bar, and language actions work seamlessly.
    detail::RuntimeInternal::SetActiveEditorHooks(
        *runtime,
        detail::ActiveEditorHooks{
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
            .trigger_completion = [controller]() { (void)controller.TriggerCompletion(); },
            .show_hover = invoke_show_hover,
            .goto_definition = invoke_goto_def,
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
            .dismiss_overlays = dismiss_editor_overlays,
        }
    );

    // Subscribe to DocumentEventBus to reflect external edits from other panes/providers.
    state->bus_subscription = runtime->Documents()->EventBus().Subscribe(
        [uri, state, controller](const DocumentEvent& evt) {
          if (evt.kind != DocumentEventKind::DidChange || evt.uri != uri || evt.origin_view_id == state->pane_id ||
              evt.changes.empty()) {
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
          state->applying_external_sync = true;
          (void)controller.ApplyTextEdits(std::move(edits));
          state->applying_external_sync = false;
        }
    );

    return [runtime, uri, state] {
      state->doc_highlight_task.Cancel();
      state->hover_dwell_task.Cancel();
      state->sig_help_task.Cancel();
      state->bus_subscription.Reset();
      if (state->diag_unsubscribe) {
        state->diag_unsubscribe();
        state->diag_unsubscribe = nullptr;
      }
      if (state->debug_bp_unsubscribe) {
        state->debug_bp_unsubscribe();
        state->debug_bp_unsubscribe = nullptr;
      }
      if (state->debug_frame_unsubscribe) {
        state->debug_frame_unsubscribe();
        state->debug_frame_unsubscribe = nullptr;
      }
      detail::RuntimeInternal::ClearActiveEditorHooks(*runtime, uri);
    };
  });

  ce::EditorOptions options;
  options.document = cached->document;
  options.theme = BuildIdeEditorTheme(
      theme, pal, syntax_theme, rainbow_brackets, use_theme_syntax ? wb_style.syntax_palette : std::nullopt);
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
  options.key_map = detail::RuntimeInternal::SharedKeyMap();
  options.language_configuration = cached->language_config;
  if (cached->syntax_provider) {
    options.decoration_providers.push_back(cached->syntax_provider);
  }
  if (lang_deco_state.Get()) {
    options.decoration_providers.push_back(lang_deco_state.Get());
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
                    .With(Grow())
                    .On<ce::EditorEvents::DocumentLoaded>([runtime, uri, doc, controller, state, is_read_only,
                                                           is_synthetic] {
                      state->ready = true;
                      (void)controller.SetEditorIconProvider([](std::string_view icon_id) {
                        return ResolveDebugGutterImageAsset(icon_id);
                      });
                      (void)controller.RequestDecorationRefresh();
                      // Install streamlined high-frequency IDE right-click context menu on the mounted editor session.
                      (void)controller.SetContextMenuItemProvider(
                          [runtime, is_read_only, is_synthetic](const ce::ContextMenuRequest& req) {
                            std::vector<ce::ContextMenuSection> sections;
                            if (!req.link_target.empty()) {
                              sections.push_back(ce::ContextMenuSection{
                                  .items = {
                                      {.id = "open_link", .label = "Open Link"},
                                      {.id = "copy_link", .label = "Copy Link"},
                                  },
                              });
                            }
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.lang.def",
                                     .label = "Go to Definition",
                                     .secondary_label = "F12"},
                                    {.id = "ide.lang.refs",
                                     .label = "Find All References",
                                     .secondary_label = "⇧F12"},
                                    {.id = "ide.lang.rename",
                                     .label = "Rename Symbol",
                                     .secondary_label = "F2",
                                     .enabled = !is_read_only},
                                    {.id = "ide.lang.fix",
                                     .label = "Quick Fix...",
                                     .secondary_label = ShortcutText("⌥↵", "Alt+Enter"),
                                     .enabled = !is_read_only},
                                    {.id = "ide.lang.format",
                                     .label = req.has_selection ? "Format Selection" : "Format Document",
                                     .secondary_label = ShortcutText("⇧⌥F", "Shift+Alt+F"),
                                     .enabled = !is_read_only},
                                },
                            });
                            if (!is_synthetic) {
                              std::vector<ce::ContextMenuItem> dbg_items;
                              dbg_items.push_back({.id = "ide.debug.toggle_bp",
                                                   .label = "Toggle Breakpoint",
                                                   .secondary_label = "F9"});
                              if (req.has_selection) {
                                dbg_items.push_back({.id = "ide.debug.add_watch", .label = "Add Selection to Watch"});
                              }
                              sections.push_back(ce::ContextMenuSection{.items = std::move(dbg_items)});
                            }
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "cut",
                                     .label = "Cut",
                                     .secondary_label = ShortcutText("⌘X", "Ctrl+X"),
                                     .enabled = req.has_selection && !is_read_only},
                                    {.id = "copy",
                                     .label = "Copy",
                                     .secondary_label = ShortcutText("⌘C", "Ctrl+C"),
                                     .enabled = req.has_selection},
                                    {.id = "paste",
                                     .label = "Paste",
                                     .secondary_label = ShortcutText("⌘V", "Ctrl+V"),
                                     .enabled = !is_read_only},
                                },
                            });
                            const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.copy_path", .label = "Copy Path"},
                                    {.id = "ide.reveal", .label = "Reveal in Explorer", .enabled = has_ws},
                                    {.id = "ide.cmd_palette",
                                     .label = "Command Palette...",
                                     .secondary_label = ShortcutText("⇧⌘P", "Ctrl+Shift+P")},
                                },
                            });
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
                        [runtime, uri, controller, clipboard](const ce::ContextMenuItemClickEvent& ev) {
                          const std::string& id = ev.item.id;
                          if (id == "ide.lang.def") {
                            (void)runtime->Commands()->Execute("ide.language.gotoDefinition");
                          } else if (id == "ide.lang.refs") {
                            (void)runtime->Commands()->Execute("ide.language.findReferences");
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
                          } else if (id == "ide.copy_path") {
                            CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(uri), "file path");
                          } else if (id == "ide.reveal") {
                            runtime->Workbench()->RevealInExplorer(uri);
                          } else if (id == "ide.cmd_palette") {
                            (void)runtime->Commands()->Execute("ide.commandPalette");
                          }
                        }
                    )
                    .On<ce::EditorEvents::CursorChanged>(
                        [runtime, uri, controller, tasks, state, signature_overlay](const ce::CursorChangedEvent& evt) {
                          const TextPosition pos{
                              static_cast<std::uint32_t>(evt.cursor_position.line),
                              static_cast<std::uint32_t>(evt.cursor_position.column),
                          };
                          runtime->Documents()->UpdateCursor(uri, pos);
                          runtime->Workbench()->SetActiveCursor(pos);
                          if (const auto sig = signature_overlay.Get(); sig && sig->trigger_line != pos.line) {
                            signature_overlay = std::nullopt;
                          }
                          if (!runtime->Languages()->IsSemanticDocument(uri)) {
                            return;
                          }
                          state->doc_highlight_task.Cancel();
                          const std::uint64_t gen = ++state->highlight_generation;
                          state->doc_highlight_task =
                              tasks.Launch([runtime, uri, pos, controller, state, gen]() -> Task<void> {
                                co_await Delay(std::chrono::milliseconds{160});
                                if (state->highlight_generation != gen || !state->ready) {
                                  co_return;
                                }
                                auto highlights = co_await runtime->Languages()->DocumentHighlightsAsync(uri, pos);
                                if (state->highlight_generation != gen || !state->ready) {
                                  co_return;
                                }
                                if (highlights.empty()) {
                                  (void)controller.ClearDocumentHighlights();
                                  co_return;
                                }
                                ce::LineDecorations<ce::DocumentHighlight> line_hl;
                                for (const auto& h : highlights) {
                                  if (h.range.start.line != h.range.end.line) {
                                    continue;
                                  }
                                  const std::uint32_t len = h.range.end.column > h.range.start.column
                                                                ? (h.range.end.column - h.range.start.column)
                                                                : 1U;
                                  line_hl[h.range.start.line].push_back(ce::DocumentHighlight{
                                      .column = h.range.start.column,
                                      .length = len,
                                      .kind = ToEditorHighlightKind(h.kind),
                                  });
                                }
                                if (line_hl.empty()) {
                                  (void)controller.ClearDocumentHighlights();
                                } else {
                                  (void)controller.SetBatchLineDocumentHighlights(std::move(line_hl));
                                }
                              });
                        }
                    )
                    .On<ce::EditorEvents::TextChanged>(
                        [runtime, uri, lang_id = doc->language_id, state, hover_overlay, signature_overlay,
                         invoke_signature_help](const ce::TextChangedEvent& evt) {
                          if (state->applying_external_sync) {
                            return;
                          }
                          state->doc_highlight_task.Cancel();
                          ++state->highlight_generation;
                          if (const auto hov = hover_overlay.Get(); hov && hov->from_mouse) {
                            hover_overlay = std::nullopt;
                          }
                          const auto changes = ConvertChanges(evt);
                          (void)runtime->Documents()->UpdateDocumentText(uri, std::nullopt, changes, state->pane_id);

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
                            return;
                          }
                          state->pointer_over_editor = true;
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
                              hover_overlay = std::nullopt;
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

  View anchored_hover_layer;
  if (hover_anchored) {
    const Point pt = *current_hover->anchor_offset;
    anchored_hover_layer = Stack {
      EditorHoverCard(current_hover, add_watch_from_hover, [hover_overlay] { hover_overlay = std::nullopt; }),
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
        EditorFindBar(runtime, controller, is_read_only),
        EditorRenameBar(runtime, uri, rename_open, rename_input, rename_pos),
        hover_anchored ? View{}
                       : EditorHoverCard(current_hover, add_watch_from_hover,
                                         [hover_overlay] { hover_overlay = std::nullopt; }),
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
                  [signature_overlay] { signature_overlay = std::nullopt; }
              ),
        EditorLocationsCard(runtime, locations_overlay.Get(), [locations_overlay] { locations_overlay = std::nullopt; }),
        EditorCodeActionsCard(runtime, code_actions_overlay.Get(),
                              [code_actions_overlay] { code_actions_overlay = std::nullopt; }),
      }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::End)),
    }.With(
        Padding(EdgeInsets{.top = 8.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::End, VerticalAlignment::Start)
    ),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch))
      .On<ViewEvents::KeyIntercept>([dismiss_editor_overlays](const KeyEvent& ev) {
        if (ev.type != KeyEventType::Down || ev.key != Key::Escape) {
          return false;
        }
        return dismiss_editor_overlays();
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

  return editor_with_find;
#else
  auto editing = UseState(TextEditingValue{.text = detail::SanitizeUtf8Lossy(doc->text)});
  return Column {
    TextField(editing)
        .LineLimits(TextFieldLineLimits::MultiLine(12))
        .ReadOnly(doc->is_read_only)
        .Placeholder("Start typing...")
        .OnChanged([runtime, uri, editing](const TextEditingValue& next) {
          editing = next;
          (void)runtime->Documents()->UpdateDocumentText(uri, next.text);
        })
        .With(Grow()),
  }.With(Grow(), Padding(theme.spacing.small), CrossAlign(CrossAxisAlignment::Stretch));
#endif
}

} // namespace huxerui::ide::ui
