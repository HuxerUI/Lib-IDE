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

    // Stage 2: Settled viewport enrichments (rainbow brackets, folds, clickable URL links).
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
      rich_stage.links.mode = ce::ApplyMode::ReplaceRange;

      for (std::size_t rel = 0; rel < highlight_buf.lines.size(); ++rel) {
        const std::size_t line = static_cast<std::size_t>(highlight_buf.start_line) + rel;
        const auto tokens = highlight_buf.tokensOfLine(rel);
        if (tokens.empty()) {
          continue;
        }
        bool has_url = false;
        for (const sl::Token& token : tokens) {
          if (token.length > 0 && static_cast<ce::EditorStyle>(token.style_id) == ce::EditorStyle::Url) {
            has_url = true;
            break;
          }
        }
        if (!has_url) {
          continue;
        }
        std::string text = context.document.GetLineColumns(line) > kDefaultReadColumnCap
                               ? context.document.GetLineSlice(line, 0, kDefaultReadColumnCap)
                               : context.document.GetLineText(line);
        Utf16LineCursor cursor(std::move(text));
        std::vector<ce::LinkSpan> links;
        for (const sl::Token& token : tokens) {
          if (token.length == 0 || static_cast<ce::EditorStyle>(token.style_id) != ce::EditorStyle::Url) {
            continue;
          }
          const std::string_view literal = cursor.Slice(token.start, token.length);
          if (!literal.empty()) {
            links.push_back({token.start, token.length, std::string(literal)});
          }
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

std::vector<HighlightedToken> HighlightCodeSnippetUtf16(
    const std::string& syntax_json,
    std::string_view code,
    std::size_t max_bytes
) {
  std::vector<HighlightedToken> out;
  if (syntax_json.empty() || code.empty() || code.size() > max_bytes) {
    return out;
  }
  const auto syntax = CompileOrReuseSyntax(syntax_json);
  if (!syntax) {
    return out;
  }

  std::vector<std::string_view> lines;
  std::vector<std::uint32_t> line_starts_u16;
  std::vector<std::uint32_t> line_lens_u16;
  std::uint32_t total_u16 = 0;
  std::size_t i = 0;
  while (i <= code.size()) {
    const std::size_t byte_start = i;
    const std::uint32_t u16_start = total_u16;
    std::uint32_t u16_len = 0;
    while (i < code.size() && code[i] != '\n' && code[i] != '\r') {
      const unsigned char c = static_cast<unsigned char>(code[i]);
      if (c < 0x80u) {
        i += 1;
        u16_len += 1;
      } else if ((c & 0xE0u) == 0xC0u) {
        i = std::min(code.size(), i + 2);
        u16_len += 1;
      } else if ((c & 0xF0u) == 0xE0u) {
        i = std::min(code.size(), i + 3);
        u16_len += 1;
      } else if ((c & 0xF8u) == 0xF0u) {
        i = std::min(code.size(), i + 4);
        u16_len += 2;
      } else {
        i += 1;
        u16_len += 1;
      }
    }
    lines.push_back(code.substr(byte_start, i - byte_start));
    line_starts_u16.push_back(u16_start);
    line_lens_u16.push_back(u16_len);
    total_u16 += u16_len;

    if (i >= code.size()) {
      break;
    }
    if (code[i] == '\r' && i + 1 < code.size() && code[i + 1] == '\n') {
      i += 2;
      total_u16 += 2;
    } else {
      i += 1;
      total_u16 += 1;
    }
  }
  if (lines.empty()) {
    return out;
  }

  class SnippetLineSource final : public sl::LineSource {
  public:
    explicit SnippetLineSource(const std::vector<std::string_view>& rows) : rows_(rows) {}
    std::uint32_t lineCount() const override { return static_cast<std::uint32_t>(rows_.size()); }
    bool readLine(std::uint32_t line, std::string_view& out_view, sl::U8String&) const override {
      if (line >= rows_.size()) {
        return false;
      }
      out_view = rows_[line];
      return true;
    }

  private:
    const std::vector<std::string_view>& rows_;
  };

  auto source = std::make_shared<SnippetLineSource>(lines);
  sl::AnalyzerConfig config;
  config.max_line_bytes = 16384;
  config.enable_indent_guides = false;
  config.enable_bracket_pairs = false;
  sl::Analyzer analyzer(syntax, source, config);

  sl::HighlightResult hl;
  sl::HighlightQueryOptions opts;
  opts.column_unit = sl::ColumnUnit::UTF16_CODE_UNITS;
  opts.mode = sl::HighlightMode::EXACT;
  opts.budget = sl::Budget{0, 0, 8000, nullptr};
  analyzer.queryHighlight(0, static_cast<std::uint32_t>(lines.size()), hl, opts);

  std::uint32_t prev_end = 0;
  for (std::size_t rel = 0; rel < hl.lines.size(); ++rel) {
    const std::size_t ln = static_cast<std::size_t>(hl.start_line) + rel;
    if (ln >= line_starts_u16.size()) {
      break;
    }
    const std::uint32_t base = line_starts_u16[ln];
    const std::uint32_t max_col = line_lens_u16[ln];
    for (const sl::Token& tok : hl.tokensOfLine(rel)) {
      if (tok.style_id == 0 || tok.length == 0 || tok.start >= max_col) {
        continue;
      }
      const std::uint32_t start = base + tok.start;
      const std::uint32_t len = std::min(tok.length, max_col - tok.start);
      const std::uint32_t end = start + len;
      if (start < prev_end || end <= start || end > total_u16) {
        continue;
      }
      out.push_back(HighlightedToken{
          .utf16_start = start,
          .utf16_length = len,
          .style_id = static_cast<std::uint32_t>(tok.style_id),
      });
      prev_end = end;
    }
  }
  return out;
}

} // namespace huxerui::ide::detail

#endif
