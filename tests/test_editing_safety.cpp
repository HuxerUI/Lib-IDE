#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/runtime_internal.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(expr) Expect(static_cast<bool>(expr), #expr, __LINE__)

class DirectoryPlatformResources final : public PlatformResources {
public:
  explicit DirectoryPlatformResources(std::filesystem::path root) : root_(std::move(root)) {}

  ResourceConfiguration Configuration() const override { return {}; }

  std::optional<InputStream> OpenRead(std::string_view package_path) override {
    const std::filesystem::path full = root_ / std::filesystem::path(package_path);
    if (!std::filesystem::is_regular_file(full)) {
      return std::nullopt;
    }
    auto opened = File(full.string()).OpenRead();
    if (!opened.Succeeded()) {
      return std::nullopt;
    }
    return std::move(opened).Value();
  }

private:
  std::filesystem::path root_;
};

void WriteTextFile(const std::filesystem::path& path, const std::string& content) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << content;
}

std::string ReadTextFile(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_ticks = 200) {
  for (int i = 0; i < max_ticks; ++i) {
    ui.Pump(std::chrono::milliseconds(15));
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ui.Pump(std::chrono::milliseconds(15));
  return pred();
}

class MockFormatProvider final : public sdk::LanguageProvider {
public:
  std::atomic<int> format_calls{0};
  std::function<Task<std::vector<sdk::TextEdit>>(std::string, std::optional<sdk::TextRange>, sdk::FormattingOptions)>
      on_format;

  Task<sdk::Subscription<>> SubscribeEventsAsync(sdk::LanguageWorkspaceEnv,
      std::shared_ptr<sdk::DiagnosticSink>) override {
    co_return sdk::Subscription<>{};
  }
  Task<sdk::DocumentSyncResult> DidOpenAsync(std::string, std::string, std::uint64_t, std::string) override {
    co_return sdk::DocumentSyncResult{};
  }
  Task<sdk::DocumentSyncResult> DidChangeAsync(std::string, std::uint64_t, std::vector<sdk::DocumentChange>) override {
    co_return sdk::DocumentSyncResult{};
  }
  Task<sdk::DocumentSyncResult> DidSaveAsync(std::string, std::uint64_t) override {
    co_return sdk::DocumentSyncResult{};
  }
  Task<void> DidCloseAsync(std::string) override { co_return; }
  Task<sdk::DiagnosticsReport> PullDiagnosticsAsync(sdk::DiagnosticsRequest) override {
    co_return sdk::DiagnosticsReport{};
  }
  Task<std::vector<sdk::CompletionItem>> CompleteAsync(std::string, sdk::TextPosition,
      std::optional<std::string>) override {
    co_return std::vector<sdk::CompletionItem>{};
  }
  Task<std::optional<sdk::HoverInfo>> HoverAsync(std::string, sdk::TextPosition) override { co_return std::nullopt; }
  Task<std::vector<sdk::Location>> DefinitionAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{};
  }
  Task<std::vector<sdk::Location>> ImplementationAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{};
  }
  Task<std::vector<sdk::Location>> TypeDefinitionAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{};
  }
  Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string) override {
    co_return std::nullopt;
  }
  Task<std::vector<sdk::CallHierarchyItem>> PrepareCallHierarchyAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::CallHierarchyItem>{};
  }
  Task<std::vector<sdk::CallHierarchyCall>> IncomingCallsAsync(sdk::CallHierarchyItem) override {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  Task<std::vector<sdk::CallHierarchyCall>> OutgoingCallsAsync(sdk::CallHierarchyItem) override {
    co_return std::vector<sdk::CallHierarchyCall>{};
  }
  Task<std::vector<sdk::Location>> ReferencesAsync(std::string, sdk::TextPosition, bool) override {
    co_return std::vector<sdk::Location>{};
  }
  Task<std::vector<sdk::FileTextEdits>> RenameAsync(std::string, sdk::TextPosition, std::string) override {
    co_return std::vector<sdk::FileTextEdits>{};
  }
  Task<std::vector<sdk::DocumentSymbolEntry>> DocumentSymbolsAsync(std::string) override {
    co_return std::vector<sdk::DocumentSymbolEntry>{};
  }
  Task<std::vector<sdk::CodeAction>> CodeActionsAsync(std::string, sdk::TextRange,
      std::vector<sdk::Diagnostic>) override {
    co_return std::vector<sdk::CodeAction>{};
  }
  Task<std::vector<sdk::InlayHint>> InlayHintsAsync(std::string, sdk::TextRange) override {
    co_return std::vector<sdk::InlayHint>{};
  }
  Task<std::vector<sdk::SemanticToken>> SemanticTokensAsync(std::string, std::optional<sdk::TextRange>) override {
    co_return std::vector<sdk::SemanticToken>{};
  }
  Task<std::vector<sdk::DocumentHighlight>> DocumentHighlightsAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::DocumentHighlight>{};
  }
  Task<std::optional<sdk::SignatureHelp>> SignatureHelpAsync(std::string, sdk::TextPosition,
      std::optional<std::string>) override {
    co_return std::nullopt;
  }
  Task<std::vector<sdk::TextEdit>> FormatDocumentAsync(std::string uri, std::optional<sdk::TextRange> range,
      sdk::FormattingOptions options) override {
    ++format_calls;
    if (on_format) {
      co_return co_await on_format(std::move(uri), std::move(range), options);
    }
    co_return std::vector<sdk::TextEdit>{};
  }
};

} // namespace

int main() {
  std::error_code ec;
  const auto temp_dir = std::filesystem::temp_directory_path() /
                        ("huxerui_ide_editing_safety_" +
                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto ws_dir = temp_dir / "workspace";
  const auto storage_dir = temp_dir / "storage";
  std::filesystem::create_directories(ws_dir, ec);
  std::filesystem::create_directories(storage_dir, ec);

  // Pure unit tests for ComputeSaveCleanupEdits (LF, CRLF, UTF-16 emoji columns, empty files).
  {
    auto empty_edits = ide::detail::RuntimeInternal::ComputeSaveCleanupEdits("", LineEnding::Lf, true, true);
    EXPECT(empty_edits.empty());

    const std::string lf_src = "hello   \n你好😀\t ";
    auto lf_edits = ide::detail::RuntimeInternal::ComputeSaveCleanupEdits(lf_src, LineEnding::Lf, true, true);
    EXPECT(lf_edits.size() == 2U);
    const std::string lf_out = ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(lf_src, lf_edits);
    EXPECT(lf_out == "hello\n你好😀\n");

    const std::string crlf_src = "alpha  \r\nbeta\t";
    auto crlf_edits = ide::detail::RuntimeInternal::ComputeSaveCleanupEdits(crlf_src, LineEnding::Crlf, true, true);
    const std::string crlf_out = ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(crlf_src, crlf_edits);
    EXPECT(crlf_out == "alpha\r\nbeta\r\n");

    auto already_clean = ide::detail::RuntimeInternal::ComputeSaveCleanupEdits("clean\n", LineEnding::Lf, true, true);
    EXPECT(already_clean.empty());
  }

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "SafetyTest",
                  .builtin_features = IdeBuiltinFeatures::MinimalEditor(),
                  .storage_directory_override = File(storage_dir.string()),
              }),
              [&](ApplicationContext&) {
                runtime = UseService<IdeRuntime>();
                app_scope = UseApplicationTaskScope();
              },
          },
      },
  };
  testing::UiTestOptions ui_opts{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  ui_opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
  testing::UiTest ui(app, std::move(ui_opts));
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.Pump();
  ui.Pump();
  EXPECT(app_scope.has_value());

  // Open workspace folder.
  {
    std::atomic<bool> ws_ready{false};
    app_scope->Launch([&]() -> Task<void> {
      auto res = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
      EXPECT(res.Succeeded());
      ws_ready = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_ready.load(); }));
  }

  // Unified save pipeline: trimTrailingWhitespace, insertFinalNewline, formatOnSave + version race protection, untitled rejection.
  {
    const auto cpp_path = ws_dir / "main.cpp";
    WriteTextFile(cpp_path, "int main() { return 0; }   ");
    const std::string cpp_uri = LocalPathToUri(cpp_path.string());

    auto mock_fmt = std::make_shared<MockFormatProvider>();
    mock_fmt->on_format = [](std::string, std::optional<sdk::TextRange>, sdk::FormattingOptions)
        -> Task<std::vector<sdk::TextEdit>> {
      co_return std::vector<sdk::TextEdit>{sdk::TextEdit{
          .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 27}},
          .new_text = "int main() {\n  return 0;  \n}",
      }};
    };
    runtime->Languages()->RegisterProvider(
        sdk::LanguageDescriptor{
            .provider_id = "test.mock.fmt",
            .display_name = "MockFormatter",
            .language_ids = {"cpp"},
            .role = sdk::ProviderRole::Primary,
            .priority = 100,
            .capabilities = sdk::LanguageCapabilities::kFormatting,
        },
        mock_fmt
    );

    EXPECT(runtime->Settings()->Set("editor.formatOnSave", true));
    EXPECT(runtime->Settings()->Set("files.trimTrailingWhitespace", true));
    EXPECT(runtime->Settings()->Set("files.insertFinalNewline", true));

    std::atomic<bool> save_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto opened = co_await runtime->Documents()->OpenUriAsync(cpp_uri);
      EXPECT(opened.Succeeded());
      EXPECT(runtime->Documents()->UpdateDocumentText(
          cpp_uri, "int main() { return 0; }   ",
          {DocumentChange{.range = std::nullopt, .text = "int main() { return 0; }   "}}));
      EXPECT(runtime->Documents()->HasDirtyDocuments());

      auto saved = co_await runtime->SaveDocumentAsync(cpp_uri);
      EXPECT(saved.Succeeded());
      EXPECT(!runtime->Documents()->HasDirtyDocuments());
      EXPECT(mock_fmt->format_calls.load() == 1);
      EXPECT(ReadTextFile(cpp_path) == "int main() {\n  return 0;\n}\n");

      // Version race protection: user edits while FormatDocumentAsync is in flight must discard stale format edits.
      mock_fmt->on_format = [runtime, cpp_uri](std::string, std::optional<sdk::TextRange>, sdk::FormattingOptions)
          -> Task<std::vector<sdk::TextEdit>> {
        // Simulate concurrent user edit before formatter responds.
        (void)runtime->Documents()->UpdateDocumentText(
            cpp_uri, "int user_typed = 42;\n",
            {DocumentChange{.range = std::nullopt, .text = "int user_typed = 42;\n"}});
        co_return std::vector<sdk::TextEdit>{sdk::TextEdit{
            .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 5}},
            .new_text = "STALE_CORRUPTION",
        }};
      };
      EXPECT(runtime->Documents()->UpdateDocumentText(
          cpp_uri, "int before_format = 1;\n",
          {DocumentChange{.range = std::nullopt, .text = "int before_format = 1;\n"}}));
      auto race_saved = co_await runtime->SaveDocumentAsync(cpp_uri);
      EXPECT(race_saved.Succeeded());
      EXPECT(ReadTextFile(cpp_path) == "int user_typed = 42;\n");

      save_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return save_done.load(); }));
    EXPECT(runtime->Settings()->Set("editor.formatOnSave", false));
    EXPECT(runtime->Settings()->Set("files.trimTrailingWhitespace", false));
    EXPECT(runtime->Settings()->Set("files.insertFinalNewline", false));
    (void)runtime->Languages()->UnregisterProvider("test.mock.fmt");
  }

  // Untitled draft behavior: SaveDocumentAsync returns Unsupported on explicit save, silent no-op on auto-save,
  // and SaveAsAsync promotes tab URI in-place.
  {
    auto draft = runtime->Documents()->CreateDraft();
    EXPECT(draft != nullptr && draft->is_untitled);
    const std::string draft_uri = draft->uri;
    EXPECT(runtime->Documents()->UpdateDocumentText(
        draft_uri, "draft text\n", {DocumentChange{.range = std::nullopt, .text = "draft text\n"}}));
    EXPECT(draft->IsDirty());

    const auto promoted_path = ws_dir / "promoted.txt";
    std::atomic<bool> untitled_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto auto_res = co_await runtime->SaveDocumentAsync(draft_uri, SaveDocumentOptions{.is_auto_save = true});
      EXPECT(auto_res.Succeeded());
      EXPECT(draft->IsDirty());

      auto explicit_res = co_await runtime->SaveDocumentAsync(draft_uri, SaveDocumentOptions{.is_auto_save = false});
      EXPECT(!explicit_res.Succeeded() && explicit_res.Error().code == IoErrorCode::Unsupported);
      EXPECT(draft->IsDirty());

      auto target_vf = runtime->Vfs()->FromLocalFile(File(promoted_path.string()), VirtualFileKind::File);
      const std::size_t tabs_before = runtime->Workbench()->EditorGroups().front().tabs.size();
      auto promoted = co_await runtime->Documents()->SaveAsAsync(draft_uri, target_vf);
      EXPECT(promoted.Succeeded());
      EXPECT(!promoted.Value()->is_untitled);
      EXPECT(!promoted.Value()->IsDirty());
      EXPECT(promoted.Value()->uri == LocalPathToUri(promoted_path.string()));
      EXPECT(ReadTextFile(promoted_path) == "draft text\n");
      EXPECT(runtime->Workbench()->EditorGroups().front().tabs.size() == tabs_before);
      untitled_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return untitled_done.load(); }));
  }

  // Auto-save engine: afterDelay debounce, onFocusChange, and onWindowChange.
  {
    const auto a_path = ws_dir / "auto_a.txt";
    const auto b_path = ws_dir / "auto_b.txt";
    WriteTextFile(a_path, "initial_a");
    WriteTextFile(b_path, "initial_b");
    const std::string a_uri = LocalPathToUri(a_path.string());
    const std::string b_uri = LocalPathToUri(b_path.string());

    std::atomic<bool> opened_both{false};
    app_scope->Launch([&]() -> Task<void> {
      EXPECT((co_await runtime->Documents()->OpenUriAsync(a_uri)).Succeeded());
      EXPECT((co_await runtime->Documents()->OpenUriAsync(b_uri)).Succeeded());
      opened_both = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return opened_both.load(); }));

    // afterDelay mode saves after configured debounce delay without trimming whitespace.
    EXPECT(runtime->Settings()->Set("files.trimTrailingWhitespace", true));
    EXPECT(runtime->Settings()->Set("files.autoSaveDelay", std::int64_t{200}));
    EXPECT(runtime->Settings()->Set("files.autoSave", std::string("afterDelay")));
    EXPECT(runtime->Documents()->UpdateDocumentText(
        a_uri, "delayed_v1   ", {DocumentChange{.range = std::nullopt, .text = "delayed_v1   "}}));
    EXPECT(runtime->Documents()->UpdateDocumentText(
        a_uri, "delayed_v2   ", {DocumentChange{.range = std::nullopt, .text = "delayed_v2   "}}));
    EXPECT(WaitForCondition(ui, [&] {
      const auto d = runtime->Documents()->Find(a_uri);
      return d && !d->IsDirty() && ReadTextFile(a_path) == "delayed_v2   ";
    }, 150));

    // onFocusChange saves previously active dirty file when activating another tab.
    EXPECT(runtime->Settings()->Set("files.autoSave", std::string("onFocusChange")));
    EXPECT(runtime->Documents()->SetActive(a_uri));
    EXPECT(runtime->Documents()->UpdateDocumentText(
        a_uri, "focus_saved", {DocumentChange{.range = std::nullopt, .text = "focus_saved"}}));
    EXPECT(runtime->Documents()->Find(a_uri)->IsDirty());
    EXPECT(runtime->Documents()->SetActive(b_uri));
    EXPECT(WaitForCondition(ui, [&] {
      const auto d = runtime->Documents()->Find(a_uri);
      return d && !d->IsDirty() && ReadTextFile(a_path) == "focus_saved";
    }, 100));

    // onWindowChange saves dirty files when window transitions to Inactive.
    EXPECT(runtime->Settings()->Set("files.autoSave", std::string("onWindowChange")));
    EXPECT(runtime->Documents()->UpdateDocumentText(
        b_uri, "window_saved", {DocumentChange{.range = std::nullopt, .text = "window_saved"}}));
    EXPECT(runtime->Documents()->Find(b_uri)->IsDirty());
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Inactive);
    EXPECT(WaitForCondition(ui, [&] {
      const auto d = runtime->Documents()->Find(b_uri);
      return d && !d->IsDirty() && ReadTextFile(b_path) == "window_saved";
    }, 100));
    ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);

    EXPECT(runtime->Settings()->Set("files.autoSave", std::string("off")));
    EXPECT(runtime->Settings()->Set("files.trimTrailingWhitespace", false));
  }

  // Split-aware dirty close guard & 3-button confirmation dialog (Cancel / Don't Save / Save).
  {
    (void)runtime->Documents()->CloseAll(true);
    ui.Pump();
    const auto split_path = ws_dir / "split_dirty.txt";
    WriteTextFile(split_path, "original");
    const std::string split_uri = LocalPathToUri(split_path.string());

    std::atomic<bool> opened{false};
    app_scope->Launch([&]() -> Task<void> {
      EXPECT((co_await runtime->Documents()->OpenUriAsync(split_uri)).Succeeded());
      opened = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return opened.load(); }));

    const std::string first_tab = runtime->Workbench()->ActiveEditorTabId();
    const std::string second_tab = runtime->Workbench()->SplitEditor(EditorSplitDirection::Right, first_tab);
    EXPECT(!second_tab.empty() && runtime->Workbench()->EditorGroupCount() == 2U);

    EXPECT(runtime->Documents()->UpdateDocumentText(
        split_uri, "unsaved_edit", {DocumentChange{.range = std::nullopt, .text = "unsaved_edit"}}));
    EXPECT(runtime->Documents()->HasDirtyDocuments());

    // Closing one duplicate split tab must NOT prompt and must keep the other split tab + dirty document open.
    EXPECT(ide::detail::WorkbenchInternal::CollectClosingUrisForTab(*runtime->Workbench(), second_tab).empty());
    ide::detail::RuntimeInternal::RequestCloseTab(*runtime, second_tab);
    ui.Pump();
    EXPECT(runtime->Workbench()->EditorGroupCount() == 1U);
    EXPECT(runtime->Documents()->Find(split_uri) != nullptr);
    EXPECT(runtime->Documents()->Find(split_uri)->IsDirty());

    // Closing the last remaining tab for the dirty document MUST trigger the 3-button confirmation dialog.
    EXPECT(ide::detail::WorkbenchInternal::CollectClosingUrisForTab(*runtime->Workbench(), first_tab).size() == 1U);
    ide::detail::RuntimeInternal::RequestCloseTab(*runtime, first_tab);
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Don't Save")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Cancel")).Exists());
    EXPECT(ui.Find(testing::UiSelector::Text("Save")).Exists());

    // Re-entrant close request while prompt is active must not crash or close prematurely.
    ide::detail::RuntimeInternal::RequestCloseTab(*runtime, first_tab);
    ui.Pump();
    EXPECT(runtime->Documents()->Find(split_uri) != nullptr);

    // Click Cancel -> tab stays open and dirty.
    ui.Find(testing::UiSelector::Text("Cancel")).Tap();
    ui.PumpAndSettle();
    EXPECT(runtime->Documents()->Find(split_uri) != nullptr);
    EXPECT(ReadTextFile(split_path) == "original");

    // Re-open dialog and click Don't Save -> tab closes, disk unchanged.
    ide::detail::RuntimeInternal::RequestCloseTab(*runtime, first_tab);
    ui.PumpAndSettle();
    ui.Find(testing::UiSelector::Text("Don't Save")).Tap();
    ui.PumpAndSettle();
    EXPECT(runtime->Documents()->Find(split_uri) == nullptr);
    EXPECT(ReadTextFile(split_path) == "original");

    // Re-open, edit again, request close, click Save -> file persisted AND tab closed.
    opened = false;
    app_scope->Launch([&]() -> Task<void> {
      EXPECT((co_await runtime->Documents()->OpenUriAsync(split_uri)).Succeeded());
      opened = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return opened.load(); }));
    EXPECT(runtime->Documents()->UpdateDocumentText(
        split_uri, "saved_on_close", {DocumentChange{.range = std::nullopt, .text = "saved_on_close"}}));
    ide::detail::RuntimeInternal::RequestCloseTab(*runtime, runtime->Workbench()->ActiveEditorTabId());
    ui.PumpAndSettle();
    ui.Find(testing::UiSelector::Text("Save")).Tap();
    EXPECT(WaitForCondition(ui, [&] {
      return runtime->Documents()->Find(split_uri) == nullptr && ReadTextFile(split_path) == "saved_on_close";
    }, 100));
  }

  // Multi-file WorkspaceEdit preview, atomic undo, clean-state restoration, 3-state conflict detection, and status action.
  {
    (void)runtime->Documents()->CloseAll(true);
    const auto open_path = ws_dir / "open.cpp";
    const auto closed_path = ws_dir / "closed.cpp";
    WriteTextFile(open_path, "int oldName = 1;\nreturn oldName;\n");
    WriteTextFile(closed_path, "extern int oldName;\nint f() { return oldName; }\n");
    const std::string open_uri = LocalPathToUri(open_path.string());
    const std::string closed_uri = LocalPathToUri(closed_path.string());

    std::atomic<bool> ws_edit_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto opened = co_await runtime->Documents()->OpenUriAsync(open_uri);
      EXPECT(opened.Succeeded());
      EXPECT(!opened.Value()->IsDirty());

      std::vector<sdk::FileTextEdits> batch{
          sdk::FileTextEdits{
              .uri = open_uri,
              .edits = {
                  sdk::TextEdit{.range = {sdk::TextPosition{0, 4}, sdk::TextPosition{0, 11}}, .new_text = "newName"},
                  sdk::TextEdit{.range = {sdk::TextPosition{1, 7}, sdk::TextPosition{1, 14}}, .new_text = "newName"},
              },
          },
          sdk::FileTextEdits{
              .uri = closed_uri,
              .edits = {
                  sdk::TextEdit{.range = {sdk::TextPosition{0, 11}, sdk::TextPosition{0, 18}}, .new_text = "newName"},
                  sdk::TextEdit{.range = {sdk::TextPosition{1, 17}, sdk::TextPosition{1, 24}}, .new_text = "newName"},
              },
          },
      };

      // Preview must be read-only and accurately report closed disk files + line diffs.
      auto preview = co_await runtime->Languages()->PreviewWorkspaceEditsAsync(batch, "Rename to newName");
      EXPECT(preview.Succeeded());
      EXPECT(preview.Value().files.size() == 2U);
      EXPECT(preview.Value().total_edits == 4U);
      EXPECT(preview.Value().closed_file_count == 1U);
      EXPECT(preview.Value().files[0].is_open && !preview.Value().files[1].is_open);
      EXPECT(preview.Value().files[0].hunks.size() == 2U);
      EXPECT(preview.Value().files[0].hunks[0].before_text == "int oldName = 1;");
      EXPECT(preview.Value().files[0].hunks[0].after_text == "int newName = 1;");
      // Zero side effects from preview.
      EXPECT(runtime->Documents()->Find(open_uri)->text == "int oldName = 1;\nreturn oldName;\n");
      EXPECT(ReadTextFile(closed_path) == "extern int oldName;\nint f() { return oldName; }\n");

      // Apply records undo transaction and updates both open buffer & closed disk file.
      EXPECT(!runtime->Languages()->CanUndoWorkspaceEdit());
      auto applied = co_await runtime->Languages()->ApplyWorkspaceEditsAsync(batch, "Rename to newName");
      EXPECT(applied.Succeeded() && applied.Value() == 2U);
      EXPECT(runtime->Languages()->CanUndoWorkspaceEdit());
      EXPECT(runtime->Commands()->ContextSnapshot().EvaluateWhen("canUndoWorkspaceEdit"));
      EXPECT(runtime->Documents()->Find(open_uri)->text == "int newName = 1;\nreturn newName;\n");
      EXPECT(runtime->Documents()->Find(open_uri)->IsDirty());
      EXPECT(ReadTextFile(closed_path) == "extern int newName;\nint f() { return newName; }\n");

      // Undo restores BOTH open buffer (clearing dirty state back to clean!) AND closed disk file.
      auto undone = co_await runtime->Languages()->UndoLastWorkspaceEditAsync(false);
      EXPECT(undone.Succeeded() && undone.Value() == 2U);
      EXPECT(!runtime->Languages()->CanUndoWorkspaceEdit());
      EXPECT(!runtime->Commands()->ContextSnapshot().EvaluateWhen("canUndoWorkspaceEdit"));
      EXPECT(runtime->Documents()->Find(open_uri)->text == "int oldName = 1;\nreturn oldName;\n");
      EXPECT(!runtime->Documents()->Find(open_uri)->IsDirty());
      EXPECT(ReadTextFile(closed_path) == "extern int oldName;\nint f() { return oldName; }\n");

      // 3-state conflict test: manual revert of open file (== before_text) must NOT falsely block undo of closed file.
      EXPECT((co_await runtime->Languages()->ApplyWorkspaceEditsAsync(batch, "Rename #2")).Succeeded());
      EXPECT(runtime->Documents()->UpdateDocumentText(
          open_uri, "int oldName = 1;\nreturn oldName;\n",
          {DocumentChange{.range = std::nullopt, .text = "int oldName = 1;\nreturn oldName;\n"}}));
      auto partial_undo = co_await runtime->Languages()->UndoLastWorkspaceEditAsync(false);
      EXPECT(partial_undo.Succeeded() && partial_undo.Value() == 1U);
      EXPECT(ReadTextFile(closed_path) == "extern int oldName;\nint f() { return oldName; }\n");

      // Real conflict test: manual edit after refactor blocks non-forced undo and succeeds with force=true.
      EXPECT((co_await runtime->Languages()->ApplyWorkspaceEditsAsync(batch, "Rename #3")).Succeeded());
      EXPECT(runtime->Documents()->UpdateDocumentText(
          open_uri, "int customManualEdit = 99;\n",
          {DocumentChange{.range = std::nullopt, .text = "int customManualEdit = 99;\n"}}));
      auto conflict = co_await runtime->Languages()->UndoLastWorkspaceEditAsync(false);
      EXPECT(!conflict.Succeeded() && conflict.Error().code == IoErrorCode::AlreadyExists);
      EXPECT(runtime->Languages()->CanUndoWorkspaceEdit());
      auto forced = co_await runtime->Languages()->UndoLastWorkspaceEditAsync(true);
      EXPECT(forced.Succeeded() && forced.Value() == 2U);
      EXPECT(runtime->Documents()->Find(open_uri)->text == "int oldName = 1;\nreturn oldName;\n");
      EXPECT(ReadTextFile(closed_path) == "extern int oldName;\nint f() { return oldName; }\n");

      // Closed-then-opened disk sync: refactor writes closed file on disk, user opens it, undo restores BOTH buffer & disk clean.
      EXPECT((co_await runtime->Languages()->ApplyWorkspaceEditsAsync(batch, "Rename #4")).Succeeded());
      auto opened_closed = co_await runtime->Documents()->OpenUriAsync(closed_uri);
      EXPECT(opened_closed.Succeeded() && !opened_closed.Value()->IsDirty());
      auto sync_undo = co_await runtime->Languages()->UndoLastWorkspaceEditAsync(false);
      EXPECT(sync_undo.Succeeded() && sync_undo.Value() == 2U);
      EXPECT(runtime->Documents()->Find(closed_uri)->text == "extern int oldName;\nint f() { return oldName; }\n");
      EXPECT(!runtime->Documents()->Find(closed_uri)->IsDirty());
      EXPECT(ReadTextFile(closed_path) == "extern int oldName;\nint f() { return oldName; }\n");

      // Workspace reset clears undo stack.
      EXPECT((co_await runtime->Languages()->ApplyWorkspaceEditsAsync(batch, "Rename #5")).Succeeded());
      EXPECT(runtime->Languages()->CanUndoWorkspaceEdit());
      ide::detail::LanguageInternal::ResetForWorkspaceChange(*runtime->Languages());
      EXPECT(!runtime->Languages()->CanUndoWorkspaceEdit());

      ws_edit_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_edit_done.load(); }, 200));

    // Status bar inline action pill works end-to-end.
    std::atomic<bool> status_action_clicked{false};
    runtime->Workbench()->SetStatusMessageWithAction(
        "Updated 2 file(s)", "Undo", [&] { status_action_clicked = true; }, false);
    ui.Pump();
    ui.Pump();
    EXPECT(ui.Find(testing::UiSelector::Text("Undo")).Exists());
    ui.Find(testing::UiSelector::Text("Undo")).Tap();
    ui.Pump();
    EXPECT(status_action_clicked.load());
  }

  (void)runtime->Documents()->CloseAll(true);
  ui.Pump();
  std::filesystem::remove_all(temp_dir, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_editing_safety\n";
    return 1;
  }
  std::cout << "test_editing_safety PASSED\n";
  return 0;
}
