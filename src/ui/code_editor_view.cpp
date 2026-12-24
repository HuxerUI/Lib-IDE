#include "ui/internal_ui.h"
#include "ui/ide_icons.h"
#include "ui/ide_theme.h"
#include "ui/ide_ui_helpers.h"

#include "core/runtime_internal.h"

#include <atomic>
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

/// Holds per-mounted-pane CodeEditor event-bus synchronization state.
struct MountedEditorState final {
  std::string pane_id;
  DocumentEventBus::Subscription bus_subscription;
  bool applying_external_sync = false;
  bool ready = false;
};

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

  auto holder = UseState<std::shared_ptr<MountedEditorState>>(nullptr);
  if (!holder.Get()) {
    auto created = std::make_shared<MountedEditorState>();
    created->pane_id = "pane-" + std::to_string(g_next_pane_id.fetch_add(1, std::memory_order_relaxed));
    holder = created;
  }
  const std::shared_ptr<MountedEditorState> state = holder.Get();
  auto loading_large = UseState(doc->is_large_file && !cached->loaded_from_disk);

  Lifecycle([runtime, uri, doc, cached, controller, state, tasks, loading_large] {
    // Asynchronous zero-copy mmap open for large files (> policy threshold) once per URI lifetime.
    if (doc->is_large_file && !cached->loaded_from_disk) {
      tasks.Launch([runtime, uri, doc, controller, loading_large]() -> Task<void> {
        auto opened = co_await RunWorker([doc]() -> ce::Document { return LoadLargeDocumentOnWorker(doc); });
        detail::RuntimeInternal::FinishLargeFileLoad(*runtime, uri, opened);
        controller.LoadDocument(opened);
        loading_large = false;
      });
    }

    // Bind active editor imperative hooks so menus, mobile symbol bar, and jump-to-line work seamlessly.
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
      state->bus_subscription.Reset();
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
  options.settings.current_line_render_mode = ce::CurrentLineRenderMode::BACKGROUND;
  options.key_map = detail::RuntimeInternal::SharedKeyMap();
  options.language_configuration = cached->language_config;
  if (cached->syntax_provider) {
    options.decoration_providers.push_back(cached->syntax_provider);
  }

  const bool is_read_only = doc->is_read_only;

  View editor = ce::CodeEditor(controller, std::move(options))
                    .With(Grow())
                    .On<ce::EditorEvents::DocumentLoaded>([runtime, uri, doc, controller, state, is_read_only] {
                      state->ready = true;
                      // Install full native IDE right-click context menu on the mounted editor session.
                      (void)controller.SetContextMenuItemProvider(
                          [runtime, controller, is_read_only](const ce::ContextMenuRequest& req) {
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
                                    {.id = "select_all",
                                     .label = "Select All",
                                     .secondary_label = ShortcutText("⌘A", "Ctrl+A")},
                                },
                            });
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.undo",
                                     .label = "Undo",
                                     .secondary_label = ShortcutText("⌘Z", "Ctrl+Z"),
                                     .enabled = !is_read_only && controller.CanUndo()},
                                    {.id = "ide.redo",
                                     .label = "Redo",
                                     .secondary_label = ShortcutText("⇧⌘Z", "Ctrl+Y"),
                                     .enabled = !is_read_only && controller.CanRedo()},
                                },
                            });
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.find",
                                     .label = "Find in File...",
                                     .secondary_label = ShortcutText("⌘F", "Ctrl+F")},
                                    {.id = "ide.replace",
                                     .label = "Find and Replace...",
                                     .secondary_label = ShortcutText("⌥⌘F", "Ctrl+H"),
                                     .enabled = !is_read_only},
                                    {.id = "ide.goto_line",
                                     .label = "Go to Line...",
                                     .secondary_label = ShortcutText("⌃G", "Ctrl+G")},
                                },
                            });
                            if (!is_read_only) {
                              sections.push_back(ce::ContextMenuSection{
                                  .items = {
                                      {.id = "ide.dup_down", .label = "Duplicate Line Down"},
                                      {.id = "ide.move_up", .label = "Move Line Up"},
                                      {.id = "ide.move_down", .label = "Move Line Down"},
                                      {.id = "ide.delete_line", .label = "Delete Line"},
                                  },
                              });
                            }
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.toggle_wrap",
                                     .label = runtime->Workbench()->IsWordWrapEnabled() ? "Disable Word Wrap"
                                                                                        : "Enable Word Wrap",
                                     .secondary_label = ShortcutText("⌥Z", "Alt+Z")},
                                    {.id = "ide.fold_all", .label = "Fold All"},
                                    {.id = "ide.unfold_all", .label = "Unfold All"},
                                },
                            });
                            const bool has_ws = !runtime->Workspace()->Snapshot().active_folder_uri.empty();
                            sections.push_back(ce::ContextMenuSection{
                                .items = {
                                    {.id = "ide.save",
                                     .label = "Save",
                                     .secondary_label = ShortcutText("⌘S", "Ctrl+S"),
                                     .enabled = !is_read_only},
                                    {.id = "ide.copy_path", .label = "Copy Path"},
                                    {.id = "ide.copy_rel_path", .label = "Copy Relative Path"},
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
                    .On<ce::EditorEvents::ContextMenuItemClicked>(
                        [runtime, uri, controller, clipboard](const ce::ContextMenuItemClickEvent& ev) {
                          const std::string& id = ev.item.id;
                          if (id == "ide.undo") {
                            (void)controller.Undo();
                          } else if (id == "ide.redo") {
                            (void)controller.Redo();
                          } else if (id == "ide.find") {
                            runtime->Workbench()->SetFindBarVisible(true, false);
                          } else if (id == "ide.replace") {
                            runtime->Workbench()->SetFindBarVisible(true, true);
                          } else if (id == "ide.goto_line") {
                            runtime->Workbench()->SetGotoLineVisible(true);
                          } else if (id == "ide.dup_down") {
                            (void)controller.CopyLineDown();
                          } else if (id == "ide.move_up") {
                            (void)controller.MoveLineUp();
                          } else if (id == "ide.move_down") {
                            (void)controller.MoveLineDown();
                          } else if (id == "ide.delete_line") {
                            (void)controller.DeleteLine();
                          } else if (id == "ide.toggle_wrap") {
                            (void)runtime->Commands()->Execute("ide.view.toggleWordWrap");
                          } else if (id == "ide.fold_all") {
                            (void)controller.FoldAll();
                          } else if (id == "ide.unfold_all") {
                            (void)controller.UnfoldAll();
                          } else if (id == "ide.save") {
                            (void)runtime->Commands()->Execute("ide.file.save");
                          } else if (id == "ide.copy_path") {
                            CopyTextWithFeedback(runtime, clipboard, DisplayPathForUri(uri), "file path");
                          } else if (id == "ide.copy_rel_path") {
                            CopyTextWithFeedback(runtime, clipboard, RelativePathForUri(runtime, uri), "relative path");
                          } else if (id == "ide.reveal") {
                            runtime->Workbench()->RevealInExplorer(uri);
                          } else if (id == "ide.cmd_palette") {
                            (void)runtime->Commands()->Execute("ide.commandPalette");
                          }
                        }
                    )
                    .On<ce::EditorEvents::CursorChanged>([runtime, uri](const ce::CursorChangedEvent& evt) {
                      const TextPosition pos{
                          static_cast<std::uint32_t>(evt.cursor_position.line),
                          static_cast<std::uint32_t>(evt.cursor_position.column),
                      };
                      runtime->Documents()->UpdateCursorState(uri, pos);
                      runtime->Workbench()->SetActiveCursor(pos);
                    })
                    .On<ce::EditorEvents::TextChanged>(
                        [runtime, uri, state](const ce::TextChangedEvent& evt) {
                          if (state->applying_external_sync) {
                            return;
                          }
                          (void)runtime->Documents()->UpdateDocumentText(
                              uri, std::nullopt, ConvertChanges(evt), state->pane_id
                          );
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

  View editor_with_find = Stack {
    std::move(editor),
    Stack {
      EditorFindBar(runtime, controller, is_read_only),
    }.With(
        Padding(EdgeInsets{.top = 8.0F, .right = 16.0F, .bottom = 0.0F, .left = 16.0F}),
        Align(HorizontalAlignment::End, VerticalAlignment::Start)
    ),
  }.With(Grow(), Align(HorizontalAlignment::Stretch, VerticalAlignment::Stretch));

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
