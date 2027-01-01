#include "ui/internal_ui.h"
#include "ui/ide_i18n.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"
#include "core/sweetline_highlighter.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
#include <huxerui/markdown.h>
#endif

namespace huxerui::ide::ui {

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
namespace {

std::string ResolveRelativeUri(std::string_view base_uri, std::string_view relative) {
  // Strip fragment / query before resolving a local document path.
  if (const std::size_t q = relative.find_first_of("?#"); q != std::string_view::npos) {
    relative = relative.substr(0, q);
  }
  if (relative.empty()) {
    return std::string(base_uri);
  }
  if (relative.find("://") != std::string_view::npos) {
    return std::string(relative);
  }
  if (const auto base_local = UriToLocalPath(base_uri)) {
    std::filesystem::path resolved = (std::filesystem::path(*base_local).parent_path() /
                                      std::filesystem::path(relative))
                                         .lexically_normal();
    return LocalPathToUri(resolved.string());
  }
  const std::size_t slash = base_uri.find_last_of('/');
  if (slash == std::string_view::npos) {
    return std::string(relative);
  }
  std::string target(base_uri.substr(0, slash + 1));
  target.append(relative);
  return NormalizeUri(target);
}

std::string HeadingAnchorSlug(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prev_dash = false;
  for (const unsigned char uc : text) {
    if (std::isalnum(uc) != 0) {
      out.push_back(static_cast<char>(std::tolower(uc)));
      prev_dash = false;
    } else if (uc >= 0x80U) {
      // Preserve UTF-8 non-ASCII bytes (e.g. CJK headings).
      out.push_back(static_cast<char>(uc));
      prev_dash = false;
    } else if (uc == ' ' || uc == '-' || uc == '_') {
      if (!out.empty() && !prev_dash) {
        out.push_back('-');
        prev_dash = true;
      }
    }
  }
  while (!out.empty() && out.back() == '-') {
    out.pop_back();
  }
  return out;
}

std::optional<std::size_t> FindHeadingBlockIndex(const markdown::MarkdownDocument& doc, std::string_view fragment) {
  if (!fragment.empty() && fragment.front() == '#') {
    fragment.remove_prefix(1);
  }
  if (fragment.empty()) {
    return std::nullopt;
  }
  const std::string want = HeadingAnchorSlug(fragment);
  if (want.empty()) {
    return std::nullopt;
  }
  const auto& blocks = doc.Root().children;
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    if (blocks[i].kind != markdown::NodeKind::Heading) {
      continue;
    }
    const std::string slug = HeadingAnchorSlug(markdown::PlainText(blocks[i]));
    if (slug == want) {
      return i;
    }
  }
  return std::nullopt;
}

std::string TrimTrailingSingleNewline(std::string_view text) {
  if (!text.empty() && text.back() == '\n') {
    text.remove_suffix(1);
    if (!text.empty() && text.back() == '\r') {
      text.remove_suffix(1);
    }
  }
  return std::string(text);
}

std::string NormalizeDisplayLang(std::string_view lang) {
  std::string out;
  out.reserve(lang.size());
  for (const char ch : lang) {
    if (ch == ' ' || ch == '\t') {
      break;
    }
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

AttributedText HighlightMarkdownCodeBlock(const std::shared_ptr<IdeRuntime>& runtime, const ThemeSpec& theme,
    const IdeWorkbenchStyle& wb_style, const IdeWorkbenchPalette& pal, const std::string& code,
    std::string_view lang_hint) {
#if defined(HUXERUI_IDE_HAS_CODEEDITOR) && defined(HUXERUI_IDE_HAS_SWEETLINE)
  if (runtime && !code.empty() && !lang_hint.empty()) {
    if (const auto grammar = runtime->Syntaxes()->GrammarJson(lang_hint)) {
      const auto tokens = detail::HighlightCodeSnippetUtf16(*grammar, code);
      if (!tokens.empty()) {
        const std::string configured_syntax = runtime->Settings()->GetString("editor.syntaxTheme", "auto");
        const bool use_theme_syntax = (configured_syntax.empty() || configured_syntax == "auto");
        const std::string syntax_theme =
            ResolveEffectiveSyntaxTheme(configured_syntax, wb_style, runtime->Themes());
        const auto ed_theme = BuildIdeEditorTheme(theme, pal, syntax_theme, false,
            use_theme_syntax ? wb_style.syntax_palette : std::nullopt);

        std::vector<TextStyleRange> ranges;
        ranges.reserve(tokens.size());
        for (const auto& tok : tokens) {
          const auto it = ed_theme.text_styles.find(tok.style_id);
          if (it == ed_theme.text_styles.end()) {
            continue;
          }
          TextSpanStyle span_style;
          span_style.foreground = it->second.foreground;
          if ((it->second.font_style & codeeditor::FONT_STYLE_BOLD) != 0) {
            span_style.font_weight = FontWeight::SemiBold;
          }
          if ((it->second.font_style & codeeditor::FONT_STYLE_ITALIC) != 0) {
            span_style.font_slant = FontSlant::Italic;
          }
          ranges.push_back(TextStyleRange{
              .range = {static_cast<TextOffset>(tok.utf16_start),
                        static_cast<TextOffset>(tok.utf16_start + tok.utf16_length)},
              .style = std::move(span_style),
          });
        }
        if (!ranges.empty()) {
          try {
            return AttributedText::FromRanges(code, std::move(ranges));
          } catch (...) {
          }
        }
      }
    }
  }
#else
  (void)runtime;
  (void)theme;
  (void)wb_style;
  (void)pal;
  (void)lang_hint;
#endif
  return AttributedText(code);
}

/// Interactive fenced code block card for Markdown previews with syntax highlighting, horizontal scroll, and copy.
[[huxerui::composable]]
View MarkdownCodeBlockCard(std::shared_ptr<IdeRuntime> runtime, std::string raw_code, AttributedText highlighted,
    std::string display_lang, TextStyle code_style) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const auto pal = ResolveIdePalette(wb_style, theme);
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const auto clipboard = TryUseClipboard();
  const auto tasks = UseTaskScope();
  auto copied = UseState(false);
  auto copy_hovered = UseState(false);

  const float radius = is_m3 ? 10.0F : (is_flat ? 6.0F : 8.0F);
  const Color code_bg = dark ? Color::Rgb(255, 255, 255, 0.036F) : Color::Rgb(15, 23, 42, 0.026F);
  const Color header_bg = dark ? Color::Rgb(255, 255, 255, 0.030F) : Color::Rgb(15, 23, 42, 0.024F);
  const bool is_copied = copied;
  const auto icon = ResolveIdeIcon(is_copied ? "check" : "copy", 12.0F);
  const Color copy_fg = is_copied ? pal.git_added : (static_cast<bool>(copy_hovered) ? theme.colors.on_surface : pal.muted_text);

  const std::string copy_label = UseIdeString(::huxerui_ide::strings::common_copy, "Copy");
  const std::string copied_label = UseIdeString(::huxerui_ide::strings::markdown_copied, "Copied");
  View copy_btn = Row {
    icon ? View(Image(*icon).Tint(copy_fg).With(Frame{.width = 12.0F, .height = 12.0F})) : View{},
    Text(is_copied ? copied_label : copy_label)
        .Style(TextStyle{.font = Font::System(11.0F).WithWeight(FontWeight::Medium), .foreground = copy_fg}),
  }.With(
      Frame{.height = 20.0F},
      Padding(EdgeInsets::Symmetric(6.0F, 0.0F)),
      Spacing(4.0F),
      CrossAlign(CrossAxisAlignment::Center),
      Background{static_cast<bool>(copy_hovered) ? pal.hover_bg : Color::Transparent()},
      CornerRadius(4.0F),
      PointerCursor(PointerCursorKind::Hand)
  )
      .OnClick([runtime, clipboard, tasks, raw_code, copied] {
        CopyTextWithFeedback(runtime, clipboard, raw_code, "code");
        copied = true;
        tasks.Launch([copied]() -> Task<void> {
          co_await Delay(std::chrono::milliseconds{1500});
          copied = false;
        });
      })
      .On<ViewEvents::Hover>([copy_hovered](const HoverEvent& ev) {
        if (ev.type == HoverEventType::Enter) {
          copy_hovered = true;
        } else if (ev.type == HoverEventType::Leave) {
          copy_hovered = false;
        }
      });

  return Column {
    Row {
      Text(display_lang.empty() ? "text" : display_lang)
          .Style(TextStyle{.font = Font::Monospace(11.0F).WithWeight(FontWeight::Medium),
                           .foreground = pal.muted_text})
          .With(Grow()),
      std::move(copy_btn),
    }.With(
        Frame{.height = 28.0F},
        Padding(EdgeInsets::Symmetric(12.0F, 0.0F)),
        CrossAlign(CrossAxisAlignment::Center),
        Background{header_bg}
    ),
    Column {}.With(Frame{.height = 1.0F}, Background{pal.hairline}),
    SelectionArea(
        ScrollView(
            Text(std::move(highlighted))
                .Style(std::move(code_style))
                .With(Padding(EdgeInsets::Symmetric(14.0F, 11.0F)))
        ).ScrollAxis(Axis::Horizontal)
    ),
  }.With(
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{code_bg},
      Border(pal.hairline, 1.0F),
      CornerRadius(radius)
  );
}

View RenderAdmonitionBlock(const markdown::MarkdownNode& node, const ThemeSpec& theme,
    const IdeWorkbenchStyle& wb_style, const IdeWorkbenchPalette& pal, const markdown::MarkdownStyle& md_style,
    bool compact_hover) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const bool is_m3 = wb_style.control_chrome == IdeControlChrome::MaterialTonal;
  const bool is_flat = wb_style.control_chrome == IdeControlChrome::FlatCompact;
  const float radius = is_m3 ? 10.0F : (is_flat ? 5.0F : 7.0F);

  const char* label = "Note";
  const char* icon_id = "info";
  Color accent = theme.colors.primary;
  switch (node.admonition_kind) {
    case markdown::AdmonitionKind::Tip:
      label = "Tip";
      icon_id = "sparkles";
      accent = pal.git_added;
      break;
    case markdown::AdmonitionKind::Important:
      label = "Important";
      icon_id = "info";
      accent = pal.icon_doc_violet;
      break;
    case markdown::AdmonitionKind::Warning:
      label = "Warning";
      icon_id = "warning";
      accent = pal.git_warning;
      break;
    case markdown::AdmonitionKind::Caution:
      label = "Caution";
      icon_id = "circle_x";
      accent = pal.git_deleted;
      break;
    case markdown::AdmonitionKind::Note:
    default:
      break;
  }

  const auto icon = ResolveIdeIcon(icon_id, compact_hover ? 12.5F : 14.0F);
  std::vector<View> body_views;
  body_views.reserve(node.children.size());
  for (const auto& child : node.children) {
    if (child.kind == markdown::NodeKind::CodeBlock) {
      const std::string code_text = TrimTrailingSingleNewline(child.text);
      body_views.push_back(
          Text(code_text)
              .Style(md_style.code)
              .With(Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
                    Background{md_style.code_background},
                    CornerRadius(5.0F))
      );
      continue;
    }
    const std::string text = markdown::PlainText(child);
    if (!text.empty()) {
      body_views.push_back(Text(text).Style(md_style.body));
    }
  }

  const float left_radius = std::min(radius, 2.0F);
  const float bar_width = compact_hover ? 2.5F : 3.0F;
  const float pad_h = compact_hover ? 9.0F : 13.0F;
  const float pad_v = compact_hover ? 7.0F : 10.0F;

  return Column {
    Row {
      icon ? View(Image(*icon).Tint(accent).With(Frame{.width = compact_hover ? 12.5F : 14.0F,
                                                       .height = compact_hover ? 12.5F : 14.0F}))
           : View{},
      Text(label)
          .Style(TextStyle{.font = md_style.body.font.WithWeight(FontWeight::SemiBold), .foreground = accent}),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Center)),
    body_views.empty() ? View{}
                       : View(Column(std::move(body_views))
                                  .With(Spacing(compact_hover ? 4.0F : 6.0F), CrossAlign(CrossAxisAlignment::Stretch))),
  }.With(
      Padding(EdgeInsets{pad_v, pad_h, pad_v, bar_width + pad_h}),
      Spacing(compact_hover ? 4.0F : 6.0F),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{WithAlpha(accent, dark ? 0.10F : 0.055F)},
      Border::Left(accent, bar_width),
      CornerRadius(left_radius, radius, radius, left_radius)
  );
}

View RenderStandaloneImage(const markdown::MarkdownNode& node, const std::string& base_uri, const ThemeSpec& theme,
    const IdeWorkbenchPalette& pal,
    const std::shared_ptr<std::unordered_map<std::string, ImageAsset>>& image_cache = nullptr) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const std::string alt = markdown::PlainText(node);
  const std::string caption = !node.title.empty() ? node.title : alt;

#if !defined(__EMSCRIPTEN__)
  if (!node.destination.empty() && !node.destination.starts_with("http://") &&
      !node.destination.starts_with("https://")) {
    const std::string resolved_uri = ResolveRelativeUri(base_uri, node.destination);
    if (const auto local_path = UriToLocalPath(resolved_uri)) {
      std::optional<ImageAsset> cached_asset;
      if (image_cache) {
        if (const auto it = image_cache->find(*local_path); it != image_cache->end()) {
          cached_asset = it->second;
        }
      }
      if (!cached_asset) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(*local_path, ec)) {
          try {
            auto loaded = ImageAsset::FromFile(File(*local_path));
            if (image_cache) {
              if (image_cache->size() >= 32U) {
                image_cache->clear();
              }
              image_cache->emplace(*local_path, loaded);
            }
            cached_asset = std::move(loaded);
          } catch (...) {
          }
        }
      }
      if (cached_asset) {
        return Column {
          Image(std::move(*cached_asset))
              .Fit(ImageFit::ScaleDown)
              .With(Frame{.max_width = 760.0F, .max_height = 440.0F},
                    CornerRadius(6.0F)),
          !caption.empty()
              ? View(Text(caption)
                         .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
                         .Align(TextAlign::Center))
              : View{},
        }.With(
            Padding(EdgeInsets::Symmetric(0.0F, 4.0F)),
            Spacing(6.0F),
            CrossAlign(CrossAxisAlignment::Start)
        );
      }
    }
  }
#else
  (void)base_uri;
  (void)image_cache;
#endif

  const Color box_bg = dark ? Color::Rgb(255, 255, 255, 0.035F) : Color::Rgb(15, 23, 42, 0.030F);
  return Row {
    Text(!caption.empty() ? caption : node.destination)
        .Style(TextStyle{.font = Font::System(12.0F), .foreground = pal.muted_text})
        .LineLimit(1)
        .Overflow(TextOverflow::Ellipsis),
  }.With(
      Padding(EdgeInsets::Symmetric(10.0F, 7.0F)),
      Background{box_bg},
      Border(pal.hairline, 1.0F),
      CornerRadius(6.0F)
  );
}

struct MarkdownPreviewController final {
  WorkerSequence parser_sequence;
  IdeSubscription bus_subscription;
  TaskHandle pending_parse;
  std::atomic<std::uint64_t> generation{0};
  std::shared_ptr<std::unordered_map<std::string, AttributedText>> highlight_cache =
      std::make_shared<std::unordered_map<std::string, AttributedText>>();
  std::shared_ptr<std::unordered_map<std::string, ImageAsset>> image_cache =
      std::make_shared<std::unordered_map<std::string, ImageAsset>>();
};

markdown::MarkdownOptions BuildIdeMarkdownOptionsCached(std::shared_ptr<IdeRuntime> runtime, const ThemeSpec& theme,
    const IdeWorkbenchStyle& wb_style, const IdeWorkbenchPalette& pal, bool compact_hover, std::string base_uri,
    std::string default_code_lang,
    std::shared_ptr<std::unordered_map<std::string, AttributedText>> highlight_cache,
    std::shared_ptr<std::unordered_map<std::string, ImageAsset>> image_cache) {
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  const markdown::MarkdownStyle md_style = BuildIdeMarkdownStyle(theme, pal, compact_hover);
  const std::string configured_syntax = runtime ? runtime->Settings()->GetString("editor.syntaxTheme", "auto")
                                                : std::string("auto");

  markdown::MarkdownOptions opts;
  opts.style = md_style;
  opts.selectable = true;

  opts.code_block_renderer = [runtime, theme, wb_style, pal, md_style, compact_hover,
                              default_code_lang = std::move(default_code_lang), dark, configured_syntax,
                              highlight_cache = std::move(highlight_cache)](const markdown::MarkdownNode& node) -> View {
    const std::string code = TrimTrailingSingleNewline(node.text);
    const std::string fence_lang = NormalizeDisplayLang(node.language);
    const std::string highlight_lang = !fence_lang.empty() ? fence_lang : NormalizeDisplayLang(default_code_lang);
    AttributedText highlighted;
    bool hit_cache = false;
    std::string cache_key;
    if (highlight_cache && !highlight_lang.empty()) {
      cache_key.reserve(configured_syntax.size() + highlight_lang.size() + code.size() + 8U);
      cache_key += dark ? "1|" : "0|";
      cache_key += configured_syntax;
      cache_key.push_back('|');
      cache_key += highlight_lang;
      cache_key.push_back('|');
      cache_key += code;
      if (const auto it = highlight_cache->find(cache_key); it != highlight_cache->end()) {
        highlighted = it->second;
        hit_cache = true;
      }
    }
    if (!hit_cache) {
      highlighted = HighlightMarkdownCodeBlock(runtime, theme, wb_style, pal, code, highlight_lang);
      if (highlight_cache && !cache_key.empty()) {
        if (highlight_cache->size() >= 128U) {
          highlight_cache->clear();
        }
        highlight_cache->emplace(std::move(cache_key), highlighted);
      }
    }

    if (compact_hover) {
      const Color code_bg = dark ? Color::Rgb(255, 255, 255, 0.042F) : Color::Rgb(15, 23, 42, 0.032F);
      return ScrollView(
                 Text(std::move(highlighted))
                     .Style(md_style.code)
                     .With(Padding(EdgeInsets::Symmetric(9.0F, 7.0F)))
             )
          .ScrollAxis(Axis::Horizontal)
          .With(
              Background{code_bg},
              Border(pal.hairline, 1.0F),
              CornerRadius(6.0F)
          );
    }

    return MarkdownCodeBlockCard(runtime, code, std::move(highlighted), fence_lang, md_style.code);
  };

  opts.admonition_renderer = [theme, wb_style, pal, md_style, compact_hover](const markdown::MarkdownNode& node) -> View {
    return RenderAdmonitionBlock(node, theme, wb_style, pal, md_style, compact_hover);
  };

  if (!compact_hover) {
    opts.standalone_image_renderer = [base_uri = std::move(base_uri), theme, pal,
                                      image_cache = std::move(image_cache)](const markdown::MarkdownNode& node) -> View {
      return RenderStandaloneImage(node, base_uri, theme, pal, image_cache);
    };
  }

  return opts;
}

} // namespace

markdown::MarkdownStyle BuildIdeMarkdownStyle(const ThemeSpec& theme, const IdeWorkbenchPalette& pal,
    bool compact_hover) {
  markdown::MarkdownStyle st = compact_hover
                                   ? markdown::MarkdownStyle::CompactFromTheme(theme)
                                   : markdown::MarkdownStyle::FromTheme(theme);

  st.link = theme.colors.primary;
  st.muted = pal.muted_text;
  st.quote_foreground = pal.muted_text;
  st.border = pal.hairline;
  st.admonition_foreground = theme.colors.primary;
  st.spoiler_cover = pal.muted_text;

  if (!compact_hover) {
    // Tune full preview scale for IDE split panes while preserving Lib-Markdown's reading
    // line heights, inline code capsules, auto-sized tables, and native H1/H2 dividers.
    st.body.font = Font::FromFamily(theme.typography.family, 14.5F);
    st.code.font = Font::Monospace(12.5F);
    st.heading_sizes = {26.0F, 21.0F, 17.5F, 15.5F, 14.5F, 13.5F};
    st.corner_radius = 8.0F;
    st.blank_line_height = 16.0F;
  }
  return st;
}

markdown::MarkdownOptions BuildIdeMarkdownOptions(std::shared_ptr<IdeRuntime> runtime, const ThemeSpec& theme,
    const IdeWorkbenchStyle& wb_style, const IdeWorkbenchPalette& pal, bool compact_hover, std::string base_uri,
    std::string default_code_lang) {
  return BuildIdeMarkdownOptionsCached(std::move(runtime), theme, wb_style, pal, compact_hover, std::move(base_uri),
                                       std::move(default_code_lang), nullptr, nullptr);
}
#endif

[[huxerui::composable]]
View MarkdownPreviewView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  const auto wb_style = UseIdeWorkbenchStyle();
  const ThemeSpec& theme = UseTheme();
  const auto pal = ResolveIdePalette(wb_style, theme);
  const auto doc = runtime->Documents()->Find(uri);
  if (!doc) {
    return Column {
      Spacer(),
      Text(UseIdeString(::huxerui_ide::strings::markdown_not_open, "Markdown document not open."))
          .With(Foreground(theme.colors.on_surface_variant)),
      Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg});
  }

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
  const auto tasks = UseTaskScope();
  const auto application = TryUseApplication();
  const auto md_scroll = UseScrollController();
  const std::uint64_t settings_rev = runtime->Settings()->ObservableRevision();
  (void)settings_rev;

  auto parsed = UseState<markdown::MarkdownDocument>(markdown::MarkdownDocument{});
  auto initialized_uri = UseState<std::string>(std::string{});
  if (static_cast<std::string>(initialized_uri) != uri) {
    initialized_uri = uri;
    const std::string initial_source =
        detail::RuntimeInternal::ReadLiveEditorText(*runtime, uri).value_or(doc->text);
    try {
      parsed = markdown::ParseMarkdown(initial_source, markdown::ParseOptions::GitHub());
    } catch (...) {
      parsed = markdown::MarkdownDocument{};
    }
  }
  auto preview_state = UseState<std::shared_ptr<MarkdownPreviewController>>(nullptr);
  if (!preview_state.Get()) {
    preview_state = std::make_shared<MarkdownPreviewController>();
  }
  const auto state = preview_state.Get();

  Lifecycle([runtime, uri, state, tasks, parsed] {
    auto schedule_parse = [runtime, uri, state, tasks, parsed](bool debounce) {
      state->pending_parse.Cancel();
      const std::uint64_t gen = state->generation.fetch_add(1, std::memory_order_relaxed) + 1;
      state->pending_parse = tasks.Launch([runtime, uri, state, parsed, gen, debounce]() -> Task<void> {
        if (debounce) {
          co_await Delay(std::chrono::milliseconds{120});
        }
        if (state->generation.load(std::memory_order_relaxed) != gen) {
          co_return;
        }
        const auto current_doc = runtime->Documents()->Find(uri);
        if (!current_doc) {
          co_return;
        }
        std::string source =
            detail::RuntimeInternal::ReadLiveEditorText(*runtime, uri).value_or(current_doc->text);
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
        try {
          parsed = markdown::ParseMarkdown(source, markdown::ParseOptions::GitHub());
        } catch (...) {
        }
#else
        auto next_doc = co_await state->parser_sequence.Run(
            [text = std::move(source)](std::stop_token) -> markdown::MarkdownDocument {
              try {
                return markdown::ParseMarkdown(text, markdown::ParseOptions::GitHub());
              } catch (...) {
                return markdown::MarkdownDocument{};
              }
            }
        );
        if (state->generation.load(std::memory_order_relaxed) == gen) {
          parsed = std::move(next_doc);
        }
#endif
      });
    };

    state->bus_subscription = runtime->Documents()->EventBus().Subscribe(
        [uri, schedule_parse](const DocumentEvent& evt) {
          if (evt.uri == uri &&
              (evt.kind == DocumentEventKind::DidChange || evt.kind == DocumentEventKind::DidSave)) {
            schedule_parse(true);
          }
        }
    );

    return [state] {
      state->pending_parse.Cancel();
      state->bus_subscription.Reset();
    };
  });

  auto opts = BuildIdeMarkdownOptionsCached(runtime, theme, wb_style, pal, /*compact_hover=*/false, uri, {},
                                            state->highlight_cache, state->image_cache);
  markdown::MarkdownVirtualizationOptions virt_opts;
  virt_opts.scroll_controller = md_scroll;
  const markdown::MarkdownDocument current_doc = parsed.Get();

  return Stack {
    markdown::VirtualizedMarkdown(current_doc, std::move(opts), std::move(virt_opts))
        .With(Frame{.max_width = 860.0F},
              Padding(EdgeInsets::Symmetric(28.0F, 22.0F)))
        .On<markdown::MarkdownEvents::LinkActivated>(
            [runtime, uri, tasks, application, md_scroll, current_doc](const markdown::MarkdownLinkActivation& link) {
              if (link.destination.empty()) {
                return;
              }
              if (link.destination.front() == '#') {
                if (const auto idx = FindHeadingBlockIndex(current_doc, link.destination)) {
                  (void)md_scroll.ScrollToItem(*idx, ScrollAlignment::Start);
                }
                return;
              }
              if (link.destination.starts_with("http://") || link.destination.starts_with("https://") ||
                  link.destination.starts_with("mailto:")) {
                if (application.has_value()) {
                  if (auto parsed_uri = Uri::Parse(link.destination)) {
                    tasks.Launch([runtime, app = *application, target = std::move(*parsed_uri),
                                  raw = link.destination]() -> Task<void> {
                      bool ok = false;
                      try {
                        ok = co_await app.OpenUriAsync(target);
                      } catch (...) {
                        ok = false;
                      }
                      if (!ok) {
                        runtime->Workbench()->SetStatusMessage("Link: " + raw, false);
                      }
                    });
                    return;
                  }
                }
                runtime->Workbench()->SetStatusMessage("Link: " + link.destination, false);
                return;
              }
              const std::string target_uri = ResolveRelativeUri(uri, link.destination);
              tasks.Launch([runtime, target_uri]() -> Task<void> {
                auto opened = co_await runtime->Documents()->OpenUriAsync(target_uri);
                if (!opened.Succeeded()) {
                  runtime->Workbench()->SetStatusMessage("Could not open link: " + target_uri, true);
                }
              });
            }
        )
        .Key("markdown-preview-body"),
  }.With(
      Grow(),
      Align(HorizontalAlignment::Center, VerticalAlignment::Stretch),
      Background{pal.editor_bg}
  ).Key("markdown-preview-view");
#else
  return Column {
    Spacer(),
    Text(UseIdeString(::huxerui_ide::strings::markdown_unavailable,
                      "Markdown preview requires HUXERUI_IDE_ENABLE_MARKDOWN=ON."))
        .With(Foreground(theme.colors.on_surface_variant)),
    Spacer(),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center), Background{pal.editor_bg});
#endif
}

} // namespace huxerui::ide::ui
