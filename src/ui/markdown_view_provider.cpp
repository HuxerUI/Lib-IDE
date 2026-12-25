#include "ui/internal_ui.h"

#include "core/runtime_internal.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include <huxerui/huxerui.h>

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
#include <huxerui/markdown.h>
#endif

namespace huxerui::ide::ui {

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
namespace {

std::string ResolveRelativeUri(std::string_view base_uri, std::string_view relative) {
  if (relative.find("://") != std::string_view::npos) {
    return std::string(relative);
  }
  const std::size_t slash = base_uri.find_last_of('/');
  if (slash == std::string_view::npos) {
    return std::string(relative);
  }
  std::string target(base_uri.substr(0, slash + 1));
  target.append(relative);
  return VfsRegistry::NormalizeUri(target);
}

struct MarkdownPreviewController final {
  WorkerSequence parser_sequence;
  DocumentEventBus::Subscription bus_subscription;
  TaskHandle pending_parse;
  std::atomic<std::uint64_t> generation{0};
};

} // namespace
#endif

[[huxerui::composable]]
View MarkdownPreviewView(std::shared_ptr<IdeRuntime> runtime, std::string uri) {
  const ThemeSpec& theme = UseTheme();
  const auto doc = runtime->Documents()->Find(uri);
  if (!doc) {
    return Column {
      Spacer(),
      Text("Markdown document not open.").With(Foreground(theme.colors.on_surface_variant)),
      Spacer(),
    }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
  }

#if defined(HUXERUI_IDE_HAS_MARKDOWN)
  const auto tasks = UseTaskScope();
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

  markdown::MarkdownOptions opts;
  opts.selectable = true;

  return Column {
    markdown::VirtualizedMarkdown(parsed.Get(), std::move(opts))
        .With(Grow(), Padding(theme.spacing.medium))
        .On<markdown::MarkdownEvents::LinkActivated>(
            [runtime, uri, tasks](const markdown::MarkdownLinkActivation& link) {
              if (link.destination.empty() || link.destination.front() == '#') {
                return;
              }
              if (link.destination.starts_with("http://") || link.destination.starts_with("https://")) {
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
        ),
  }.With(
      Grow(),
      CrossAlign(CrossAxisAlignment::Stretch),
      Background{theme.colors.surface}
  );
#else
  return Column {
    Spacer(),
    Text("Markdown preview requires HUXERUI_IDE_ENABLE_MARKDOWN=ON.")
        .With(Foreground(theme.colors.on_surface_variant)),
    Spacer(),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center));
#endif
}

} // namespace huxerui::ide::ui
