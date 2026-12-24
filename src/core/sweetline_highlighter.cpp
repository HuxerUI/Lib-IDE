#include "sweetline_highlighter.h"

#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <huxerui/codeeditor/theme.h>
#include <sweetline/sweetline.h>

namespace huxerui::ide::detail {
namespace {

namespace ce = huxerui::codeeditor;
namespace sl = sweetline;

constexpr std::uint32_t kMaxFullFoldLines = 25000;
constexpr std::uint32_t kDefaultReadColumnCap = 24576;

void RegisterEngineStyles(sl::Engine& engine) {
  const auto bind = [&engine](const char* key, ce::EditorStyle style) {
    engine.registerStyle(key, static_cast<std::int32_t>(style));
  };
  bind("keyword", ce::EditorStyle::Keyword);
  bind("type", ce::EditorStyle::Type);
  bind("property", ce::EditorStyle::Type);
  bind("class", ce::EditorStyle::Class);
  bind("selector", ce::EditorStyle::Class);
  bind("method", ce::EditorStyle::Function);
  bind("function", ce::EditorStyle::Function);
  bind("variable", ce::EditorStyle::Variable);
  bind("field", ce::EditorStyle::Variable);
  bind("string", ce::EditorStyle::String);
  bind("number", ce::EditorStyle::Number);
  bind("comment", ce::EditorStyle::Comment);
  bind("preprocessor", ce::EditorStyle::Preprocessor);
  bind("macro", ce::EditorStyle::Preprocessor);
  bind("builtin", ce::EditorStyle::Builtin);
  bind("punctuation", ce::EditorStyle::Punctuation);
  bind("annotation", ce::EditorStyle::Annotation);
  bind("lifetime", ce::EditorStyle::Annotation);
  bind("url", ce::EditorStyle::Url);
}

// SweetLine links statically against libonig whose file-local StaticInitializer in sweetline/src/global.cpp
// can be stripped by static archive linkers. Serializing grammar compilation through a process-wide cache
// guarantees Oniguruma's one-time encoding/callout initialization completes safely on a single thread before
// any concurrent DiffEditor/CodeEditor workers run, while reusing compiled immutable sl::Syntax across panes.
struct SharedSyntaxCache {
  std::mutex mutex;
  std::unique_ptr<sl::Engine> engine;
  std::unordered_map<std::string, sl::SharedPtr<const sl::Syntax>> compiled;
};

sl::SharedPtr<const sl::Syntax> CompileOrReuseSyntax(const std::string& syntax_json) {
  static auto* cache = new SharedSyntaxCache();
  std::lock_guard<std::mutex> lock(cache->mutex);
  if (auto it = cache->compiled.find(syntax_json); it != cache->compiled.end()) {
    return it->second;
  }
  if (!cache->engine) {
    cache->engine = std::make_unique<sl::Engine>();
    RegisterEngineStyles(*cache->engine);
  }
  sl::SharedPtr<const sl::Syntax> compiled;
  try {
    compiled = cache->engine->compileJson(syntax_json);
  } catch (...) {
    compiled.reset();
  }
  cache->compiled.emplace(syntax_json, compiled);
  return compiled;
}

std::uint32_t CountLineBreaks(std::string_view text) {
  std::uint32_t breaks = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      ++breaks;
      if (i + 1 < text.size() && text[i + 1] == '\n') {
        ++i;
      }
    } else if (text[i] == '\n') {
      ++breaks;
    }
  }
  return breaks;
}

std::size_t FindIgnoreCase(std::string_view hay, std::string_view sub) {
  if (sub.empty() || hay.size() < sub.size()) {
    return std::string_view::npos;
  }
  for (std::size_t i = 0; i + sub.size() <= hay.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < sub.size(); ++j) {
      if (std::tolower(static_cast<unsigned char>(hay[i + j])) !=
          std::tolower(static_cast<unsigned char>(sub[j]))) {
        match = false;
        break;
      }
    }
    if (match) {
      return i;
    }
  }
  return std::string_view::npos;
}

std::int32_t HexNibble(char ch) {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return ch - 'a' + 10;
  }
  if (ch >= 'A' && ch <= 'F') {
    return ch - 'A' + 10;
  }
  return -1;
}

bool ParseColorLiteral(std::string_view literal, std::int32_t& out_argb) {
  if (literal.size() >= 2 &&
      ((literal.front() == '"' && literal.back() == '"') || (literal.front() == '\'' && literal.back() == '\''))) {
    literal = literal.substr(1, literal.size() - 2);
  }
  if (literal.size() == 10 && literal[0] == '0' && (literal[1] == 'x' || literal[1] == 'X')) {
    std::uint32_t argb = 0;
    for (std::size_t i = 2; i < 10; ++i) {
      const std::int32_t n = HexNibble(literal[i]);
      if (n < 0) {
        return false;
      }
      argb = (argb << 4) | static_cast<std::uint32_t>(n);
    }
    if ((argb & 0xFF000000U) == 0U) {
      return false;
    }
    out_argb = static_cast<std::int32_t>(argb);
    return true;
  }
  if (literal.size() < 4 || literal.front() != '#') {
    return false;
  }
  const std::string_view digits = literal.substr(1);
  std::uint32_t rgb = 0;
  if (digits.size() == 3) {
    for (const char ch : digits) {
      const std::int32_t n = HexNibble(ch);
      if (n < 0) {
        return false;
      }
      rgb = (rgb << 8) | static_cast<std::uint32_t>((n << 4) | n);
    }
    out_argb = static_cast<std::int32_t>(0xFF000000U | rgb);
    return true;
  }
  if (digits.size() == 6) {
    for (const char ch : digits) {
      const std::int32_t n = HexNibble(ch);
      if (n < 0) {
        return false;
      }
      rgb = (rgb << 4) | static_cast<std::uint32_t>(n);
    }
    out_argb = static_cast<std::int32_t>(0xFF000000U | rgb);
    return true;
  }
  return false;
}

struct Utf16LineCursor {
  std::string text;
  std::size_t byte_pos = 0;
  std::uint32_t u16_pos = 0;
  bool is_ascii = true;

  explicit Utf16LineCursor(std::string line) : text(std::move(line)) {
    for (const unsigned char ch : text) {
      if (ch >= 0x80U) {
        is_ascii = false;
        break;
      }
    }
  }

  std::size_t AdvanceToU16(std::uint32_t target_u16) {
    if (is_ascii) {
      return std::min<std::size_t>(target_u16, text.size());
    }
    if (target_u16 < u16_pos) {
      byte_pos = 0;
      u16_pos = 0;
    }
    while (byte_pos < text.size() && u16_pos < target_u16) {
      const unsigned char b0 = static_cast<unsigned char>(text[byte_pos]);
      if (b0 < 0x80U) {
        byte_pos += 1;
        u16_pos += 1;
      } else if ((b0 & 0xE0U) == 0xC0U) {
        byte_pos = std::min(text.size(), byte_pos + 2);
        u16_pos += 1;
      } else if ((b0 & 0xF0U) == 0xE0U) {
        byte_pos = std::min(text.size(), byte_pos + 3);
        u16_pos += 1;
      } else if ((b0 & 0xF8U) == 0xF0U) {
        byte_pos = std::min(text.size(), byte_pos + 4);
        u16_pos += 2;
      } else {
        byte_pos += 1;
        u16_pos += 1;
      }
    }
    return byte_pos;
  }

  std::string_view Slice(std::uint32_t start_u16, std::uint32_t length_u16) {
    if (length_u16 == 0 || text.empty()) {
      return {};
    }
    const std::size_t begin = AdvanceToU16(start_u16);
    const std::size_t end = AdvanceToU16(start_u16 + length_u16);
    if (begin >= end || end > text.size()) {
      return {};
    }
    return std::string_view(text).substr(begin, end - begin);
  }
};

class SnapshotLineSource final : public sl::LineSource {
public:
  explicit SnapshotLineSource(std::uint32_t max_read_columns) : max_read_columns_(max_read_columns) {}

  void SetSnapshot(ce::DocumentSnapshot snapshot) {
    snapshot_ = std::move(snapshot);
    line_count_ = static_cast<std::uint32_t>(
        std::min<std::size_t>(snapshot_.IsValid() ? snapshot_.GetLineCount() : 0,
                              std::numeric_limits<std::uint32_t>::max())
    );
  }

  std::uint32_t lineCount() const override { return line_count_; }

  bool readLine(std::uint32_t line, std::string_view& out_view, sl::U8String& scratch) const override {
    if (line >= line_count_ || !snapshot_.IsValid()) {
      return false;
    }
    if (max_read_columns_ > 0 && snapshot_.GetLineColumns(line) > max_read_columns_) {
      scratch = snapshot_.GetLineSlice(line, 0, max_read_columns_);
    } else {
      scratch = snapshot_.GetLineText(line);
    }
    out_view = scratch;
    return true;
  }

private:
  ce::DocumentSnapshot snapshot_;
  std::uint32_t line_count_ = 0;
  std::uint32_t max_read_columns_ = kDefaultReadColumnCap;
};

ce::LineDecorations<ce::StyleSpan> ExtractSyntaxSpans(const sl::HighlightResult& highlight) {
  ce::LineDecorations<ce::StyleSpan> out;
  for (std::size_t rel = 0; rel < highlight.lines.size(); ++rel) {
    const auto tokens = highlight.tokensOfLine(rel);
    if (tokens.empty()) {
      continue;
    }
    std::vector<ce::StyleSpan> spans;
    spans.reserve(tokens.size());
    for (const sl::Token& token : tokens) {
      if (token.style_id == 0 || token.length == 0) {
        continue;
      }
      spans.push_back({token.start, token.length, static_cast<std::uint32_t>(token.style_id)});
    }
    if (!spans.empty()) {
      out.emplace(static_cast<std::size_t>(highlight.start_line) + rel, std::move(spans));
    }
  }
  return out;
}

std::vector<ce::IndentGuide> ExtractIndentGuides(const sl::IndentGuideResult& guides) {
  std::vector<ce::IndentGuide> out;
  out.reserve(guides.guide_lines.size());
  for (const sl::IndentGuideLine& guide : guides.guide_lines) {
    if (guide.start_line < 0 || guide.end_line < guide.start_line) {
      continue;
    }
    const auto column = static_cast<std::size_t>(std::max(0, guide.column));
    out.push_back({
        {static_cast<std::size_t>(guide.start_line), column},
        {static_cast<std::size_t>(guide.end_line), column},
    });
  }
  return out;
}

std::vector<ce::FoldRegion> ExtractFoldRegions(const sl::IndentGuideResult& guides) {
  std::vector<ce::FoldRegion> out;
  out.reserve(guides.guide_lines.size());
  for (const sl::IndentGuideLine& guide : guides.guide_lines) {
    if (guide.start_line < 0 || guide.end_line <= guide.start_line) {
      continue;
    }
    out.push_back({static_cast<std::size_t>(guide.start_line), static_cast<std::size_t>(guide.end_line)});
  }
  std::sort(out.begin(), out.end(), [](const ce::FoldRegion& a, const ce::FoldRegion& b) {
    return a.start_line != b.start_line ? a.start_line < b.start_line : a.end_line > b.end_line;
  });
  out.erase(
      std::unique(out.begin(), out.end(), [](const ce::FoldRegion& a, const ce::FoldRegion& b) {
        return a.start_line == b.start_line;
      }),
      out.end()
  );
  return out;
}

} // namespace

struct IdeSweetLineDecorationProvider::Analysis final {
  std::string syntax_json;
  Options options;
  bool syntax_attempted = false;
  sl::SharedPtr<const sl::Syntax> syntax;
  std::shared_ptr<SnapshotLineSource> source;
  sl::UniquePtr<sl::Analyzer> analyzer;
  std::uint64_t document_generation = 0;
  std::optional<std::uint64_t> revision;
  std::optional<std::vector<ce::FoldRegion>> cached_full_folds;

  sl::HighlightResult highlight_buf;
  sl::IndentGuideResult indent_buf;
  sl::IndentGuideResult fold_buf;
  sl::BracketResult bracket_buf;

  void AnalyzeAndPublish(
      const ce::DecorationContext& context,
      const ce::DecorationReceiver& receiver,
      std::stop_token stop = {}
  ) {
    if (stop.stop_requested() || receiver.IsCancelled() || !context.document.IsValid() ||
        context.visible_line_range.isEmpty() || syntax_json.empty()) {
      return;
    }

    std::atomic<bool> cancelled{stop.stop_requested() || receiver.IsCancelled()};
    std::stop_callback stop_cb(stop, [&cancelled] { cancelled.store(true, std::memory_order_relaxed); });
    const auto is_cancelled = [&] {
      if (cancelled.load(std::memory_order_relaxed) || receiver.IsCancelled()) {
        cancelled.store(true, std::memory_order_relaxed);
        return true;
      }
      return false;
    };

    if (!syntax_attempted) {
      syntax_attempted = true;
      syntax = CompileOrReuseSyntax(syntax_json);
    }
    if (!syntax || is_cancelled()) {
      return;
    }

    const std::uint32_t read_cap =
        options.max_line_bytes > 0 ? std::max<std::uint32_t>(options.max_line_bytes + 4096U, kDefaultReadColumnCap) : 0U;
    if (!source) {
      source = std::make_shared<SnapshotLineSource>(read_cap);
    }

    const bool same_doc = analyzer && context.document_generation == document_generation;
    const bool revision_changed = !revision || !same_doc || *revision != context.text_revision;
    source->SetSnapshot(context.document);

    if (revision_changed) {
      const bool incremental = same_doc && revision == context.previous_text_revision && !context.text_changes.empty();
      cached_full_folds.reset();
      if (incremental) {
        std::vector<sl::LineEdit> edits;
        edits.reserve(context.text_changes.size());
        for (const ce::TextChange& change : context.text_changes) {
          const auto start_line = static_cast<std::uint32_t>(change.range.start.line);
          const auto old_end_line = static_cast<std::uint32_t>(change.range.end.line);
          const auto new_end_line = start_line + CountLineBreaks(change.new_text);
          edits.push_back(sl::LineEdit{start_line, old_end_line, new_end_line});
        }
        sl::Budget local_budget{32, 0, 2000, &cancelled};
        analyzer->applyEdits(edits.data(), edits.size(), local_budget);
      } else {
        sl::AnalyzerConfig config;
        config.max_line_bytes = options.max_line_bytes;
        config.approximate_lookback = 64;
        config.enable_indent_guides = true;
        config.enable_bracket_pairs = true;
        analyzer = std::make_unique<sl::Analyzer>(syntax, source, config);
      }
      document_generation = context.document_generation;
      revision = context.text_revision;
    }

    if (!analyzer || is_cancelled()) {
      return;
    }

    const auto total_lines = source->lineCount();
    if (total_lines == 0) {
      return;
    }
    const auto vis_start = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.visible_line_range.start));
    const auto vis_count = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.visible_line_range.length()));
    const auto vis_end = vis_count > 0 ? std::min<std::uint32_t>(total_lines - 1, vis_start + vis_count - 1) : vis_start;

    // Stage 1: Instant viewport syntax + indent guides (< 1 ms even on 1M+ line mmap files).
    sl::HighlightQueryOptions query_opts;
    query_opts.column_unit = sl::ColumnUnit::UTF16_CODE_UNITS;
    query_opts.mode = sl::HighlightMode::APPROXIMATE;
    query_opts.budget = sl::Budget{0, 0, 6000, &cancelled};
    analyzer->queryHighlight(vis_start, vis_count, highlight_buf, query_opts);
    if (is_cancelled()) {
      return;
    }

    sl::Budget guide_budget{0, 0, 4000, &cancelled};
    analyzer->queryIndentGuides(vis_start, vis_count, indent_buf, guide_budget);
    if (is_cancelled()) {
      return;
    }

    {
      ce::DecorationResult fast_stage;
      fast_stage.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
      fast_stage.syntax_spans.values = ExtractSyntaxSpans(highlight_buf);
      fast_stage.indent_guides.mode = ce::ApplyMode::ReplaceAll;
      fast_stage.indent_guides.values = ExtractIndentGuides(indent_buf);
      if (!receiver.Accept(std::move(fast_stage))) {
        return;
      }
    }

    if (!context.viewport_settled || is_cancelled()) {
      return;
    }

    // Stage 2: Settled viewport enrichments (rainbow brackets, folds, occurrences, TODO/FIXME, colors, URLs).
    ce::DecorationResult rich_stage;

    sl::Budget bracket_budget{0, 0, 6000, &cancelled};
    analyzer->queryBracketPairs(vis_start, vis_count, bracket_buf, sl::ColumnUnit::UTF16_CODE_UNITS, bracket_budget);
    if (is_cancelled()) {
      return;
    }

    rich_stage.overlay_spans.mode = ce::ApplyMode::ReplaceRange;
    for (std::size_t rel = 0; rel < bracket_buf.lines.size(); ++rel) {
      const sl::LineBrackets& line_pairs = bracket_buf.lines[rel];
      if (line_pairs.tokens.empty()) {
        continue;
      }
      std::vector<ce::StyleSpan> rainbow;
      rainbow.reserve(line_pairs.tokens.size());
      for (const sl::BracketToken& token : line_pairs.tokens) {
        if (token.range.start.line != token.range.end.line) {
          continue;
        }
        const std::uint32_t col = token.range.start.column;
        const std::uint32_t len = token.range.end.column - token.range.start.column;
        if (len == 0) {
          continue;
        }
        const std::uint32_t depth = static_cast<std::uint32_t>(std::max(0, token.depth)) % 8U;
        rainbow.push_back({col, len, static_cast<std::uint32_t>(ce::EditorStyle::RainbowFirst) + depth});
      }
      if (!rainbow.empty()) {
        rich_stage.overlay_spans.values.emplace(static_cast<std::size_t>(bracket_buf.start_line) + rel,
                                                std::move(rainbow));
      }
    }

    if (total_lines <= kMaxFullFoldLines) {
      if (!cached_full_folds) {
        sl::Budget full_fold_budget{0, 0, 20000, &cancelled};
        analyzer->queryIndentGuides(0, total_lines, fold_buf, full_fold_budget);
        if (is_cancelled()) {
          return;
        }
        cached_full_folds = ExtractFoldRegions(fold_buf);
      }
      rich_stage.fold_regions = {*cached_full_folds, ce::ApplyMode::ReplaceAll};
    } else {
      const auto req_start = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.requested_line_range.start));
      const auto req_count = static_cast<std::uint32_t>(std::max<std::int32_t>(0, context.requested_line_range.length()));
      sl::Budget local_fold_budget{0, 0, 5000, &cancelled};
      analyzer->queryIndentGuides(req_start, req_count, fold_buf, local_fold_budget);
      if (is_cancelled()) {
        return;
      }
      rich_stage.fold_regions = {ExtractFoldRegions(fold_buf), ce::ApplyMode::ReplaceAll};
    }

    if (options.enable_rich_decorations) {
      rich_stage.document_highlights.mode = ce::ApplyMode::ReplaceRange;
      rich_stage.inlay_hints.mode = ce::ApplyMode::ReplaceRange;
      rich_stage.diagnostics.mode = ce::ApplyMode::ReplaceRange;
      rich_stage.links.mode = ce::ApplyMode::ReplaceRange;

      std::vector<Utf16LineCursor> line_cursors;
      line_cursors.reserve(highlight_buf.lines.size());
      for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
        const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
        std::string text = context.document.GetLineColumns(line) > kDefaultReadColumnCap
                               ? context.document.GetLineSlice(line, 0, kDefaultReadColumnCap)
                               : context.document.GetLineText(line);
        line_cursors.emplace_back(std::move(text));
      }

      std::string active_word;
      for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
        const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
        if (line != context.cursor_position.line) {
          continue;
        }
        for (const sl::Token& token : highlight_buf.tokensOfLine(rel)) {
          if (token.start <= context.cursor_position.column &&
              context.cursor_position.column <= token.start + token.length) {
            const std::string_view literal = line_cursors[rel].Slice(token.start, token.length);
            if (!literal.empty() &&
                ((literal.front() >= 'A' && literal.front() <= 'Z') ||
                 (literal.front() >= 'a' && literal.front() <= 'z') || literal.front() == '_')) {
              active_word = std::string(literal);
            }
            break;
          }
        }
        break;
      }

      for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
        const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
        const auto tokens = highlight_buf.tokensOfLine(rel);
        if (tokens.empty()) {
          continue;
        }
        Utf16LineCursor& cursor = line_cursors[rel];
        std::vector<ce::DocumentHighlight> highlights;
        std::vector<ce::InlayHint> inlays;
        std::vector<ce::Diagnostic> diagnostics;
        std::vector<ce::LinkSpan> links;

        for (const sl::Token& token : tokens) {
          if (token.length == 0) {
            continue;
          }
          const std::string_view literal = cursor.Slice(token.start, token.length);
          if (!active_word.empty() && literal == active_word) {
            highlights.push_back({token.start, token.length, ce::DocumentHighlightKind::TEXT});
          }
          const auto style = static_cast<ce::EditorStyle>(token.style_id);
          if (style == ce::EditorStyle::Comment) {
            if (const std::size_t fixme = FindIgnoreCase(literal, "FIXME"); fixme != std::string_view::npos) {
              diagnostics.push_back({token.start + static_cast<std::uint32_t>(fixme), 5,
                                     ce::DiagnosticSeverity::DIAG_ERROR});
            } else if (const std::size_t todo = FindIgnoreCase(literal, "TODO"); todo != std::string_view::npos) {
              diagnostics.push_back({token.start + static_cast<std::uint32_t>(todo), 4,
                                     ce::DiagnosticSeverity::DIAG_WARNING});
            }
          } else if (style == ce::EditorStyle::String || style == ce::EditorStyle::Number) {
            std::int32_t argb = 0;
            if (ParseColorLiteral(literal, argb)) {
              inlays.push_back(ce::InlayHint::Color(token.start, argb));
            }
          } else if (style == ce::EditorStyle::Url && !literal.empty()) {
            links.push_back({token.start, token.length, std::string(literal)});
          }
        }

        if (!highlights.empty()) {
          rich_stage.document_highlights.values.emplace(line, std::move(highlights));
        }
        if (!inlays.empty()) {
          rich_stage.inlay_hints.values.emplace(line, std::move(inlays));
        }
        if (!diagnostics.empty()) {
          rich_stage.diagnostics.values.emplace(line, std::move(diagnostics));
        }
        if (!links.empty()) {
          rich_stage.links.values.emplace(line, std::move(links));
        }
      }
    }

    if (!receiver.Accept(std::move(rich_stage))) {
      return;
    }

    // Stage 3: Cooperative background convergence from approximate lookback to exact lexical state.
    if (highlight_buf.is_approximate && !is_cancelled()) {
      constexpr int kMaxExactChunks = 16;
      for (int chunk = 0; chunk < kMaxExactChunks && !is_cancelled(); ++chunk) {
        sl::Budget chunk_budget{0, 0, 15000, &cancelled};
        const sl::AdvanceResult adv = analyzer->advanceHighlight(vis_end, chunk_budget);
        if (adv.status == sl::AdvanceStatus::CANCELLED || is_cancelled()) {
          return;
        }
        if (adv.exact_frontier_line > vis_end || adv.status == sl::AdvanceStatus::COMPLETE) {
          sl::HighlightQueryOptions exact_opts;
          exact_opts.column_unit = sl::ColumnUnit::UTF16_CODE_UNITS;
          exact_opts.mode = sl::HighlightMode::EXACT;
          exact_opts.budget = sl::Budget{0, 0, 6000, &cancelled};
          analyzer->queryHighlight(vis_start, vis_count, highlight_buf, exact_opts);
          if (!is_cancelled() && !highlight_buf.is_approximate) {
            ce::DecorationResult refined;
            refined.syntax_spans.mode = ce::ApplyMode::ReplaceRange;
            refined.syntax_spans.values = ExtractSyntaxSpans(highlight_buf);
            receiver.Accept(std::move(refined));
          }
          return;
        }
      }
    }
  }
};

IdeSweetLineDecorationProvider::IdeSweetLineDecorationProvider(std::string syntax_json, Options options)
    : analysis_(std::make_shared<Analysis>()) {
  analysis_->syntax_json = std::move(syntax_json);
  analysis_->options = options;
}

IdeSweetLineDecorationProvider::~IdeSweetLineDecorationProvider() = default;

std::set<ce::DecorationType> IdeSweetLineDecorationProvider::GetCapabilities() const {
  using Type = ce::DecorationType;
  if (analysis_->syntax_json.empty()) {
    return {};
  }
  if (!analysis_->options.enable_rich_decorations) {
    return {Type::SyntaxHighlight, Type::IndentGuide, Type::FoldRegion, Type::OverlayHighlight};
  }
  return {
      Type::SyntaxHighlight,
      Type::OverlayHighlight,
      Type::IndentGuide,
      Type::FoldRegion,
      Type::DocumentHighlight,
      Type::Diagnostic,
      Type::InlayHint,
      Type::Link,
  };
}

Task<void> IdeSweetLineDecorationProvider::ProvideDecorations(
    ce::DecorationContext context,
    ce::DecorationReceiver receiver
) {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
  analysis_->AnalyzeAndPublish(context, receiver);
  co_return;
#else
  co_await worker_.Run(
      [](std::stop_token stop, std::shared_ptr<Analysis> analysis, ce::DecorationContext request,
         ce::DecorationReceiver target) {
        analysis->AnalyzeAndPublish(request, target, stop);
      },
      analysis_,
      std::move(context),
      std::move(receiver)
  );
#endif
}

} // namespace huxerui::ide::detail

#endif
