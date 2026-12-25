#pragma once

/// @file
/// @brief Internal 3-stage SweetLine decoration provider for HuxerUI::CodeEditor inside Lib-IDE.

#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/codeeditor/providers.h>
#include <huxerui/task.h>

namespace huxerui::ide::detail {

/// Flat UTF-16 token span produced by synchronous SweetLine snippet tokenization.
struct HighlightedToken {
  std::uint32_t utf16_start = 0;
  std::uint32_t utf16_length = 0;
  std::uint32_t style_id = 0;
};

/// Synchronously tokenizes a bounded UTF-8 code snippet (for Markdown code fences and LSP hover
/// signatures) into strictly monotonic, non-overlapping UTF-16 token spans using the cached grammar.
std::vector<HighlightedToken> HighlightCodeSnippetUtf16(
    const std::string& syntax_json,
    std::string_view code,
    std::size_t max_bytes = 32768
);

struct IdeSweetLineOptions {
  std::uint32_t max_line_bytes = 16384;
  bool enable_rich_decorations = true;
};

/// Production 3-stage SweetLine DecorationProvider:
/// - Stage 1 (< 1 ms): approximate viewport syntax highlighting + indent guides.
/// - Stage 2 (viewport settled): rainbow brackets, folding regions, and clickable URL links.
/// - Stage 3 (cooperative background): exact lexical state convergence for huge files.
class IdeSweetLineDecorationProvider final : public codeeditor::DecorationProvider {
public:
  using Options = IdeSweetLineOptions;

  explicit IdeSweetLineDecorationProvider(std::string syntax_json, Options options = {});
  ~IdeSweetLineDecorationProvider() override;

  std::set<codeeditor::DecorationType> GetCapabilities() const override;

  Task<void> ProvideDecorations(
      codeeditor::DecorationContext context,
      codeeditor::DecorationReceiver receiver
  ) override;

private:
  struct Analysis;
  std::shared_ptr<Analysis> analysis_;
  WorkerSequence worker_;
};

} // namespace huxerui::ide::detail

#endif
