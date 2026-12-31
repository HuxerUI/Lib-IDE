#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include "../src/core/runtime_internal.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

#define EXPECT(cond)                                                                           \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__ << "]: " #cond << "\n";            \
      ++g_failures;                                                                            \
    }                                                                                          \
  } while (false)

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
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_iters = 160) {
  for (int i = 0; i < max_iters; ++i) {
    ui.Pump();
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

class MockLanguageProvider final : public sdk::LanguageProvider {
public:
  explicit MockLanguageProvider(std::string id, sdk::DiagnosticSeverity diag_sev, std::string diag_msg)
      : id_(std::move(id)), diag_sev_(diag_sev), diag_msg_(std::move(diag_msg)) {}

  Task<sdk::Subscription<>> SubscribeEventsAsync(sdk::LanguageWorkspaceEnv env,
      std::shared_ptr<sdk::DiagnosticSink> sink) override {
    ++subscribe_count;
    last_env = std::move(env);
    sink_ = std::move(sink);
#if !defined(HUXERUI_IDE_HAS_PLUGINKIT)
    co_return sdk::Subscription<>::Create([this] { ++unsubscribe_count; });
#else
    co_return sdk::Subscription<>{};
#endif
  }

  Task<sdk::DocumentSyncResult> DidOpenAsync(std::string uri, std::string, std::uint64_t version,
      std::string) override {
    ++did_open_count;
    last_opened_uri = uri;
    if (sink_) {
      sdk::DiagnosticsReport report;
      report.uri = uri;
      report.document_version = version;
      report.items.push_back(sdk::Diagnostic{
          .range = sdk::TextRange{sdk::TextPosition{1, 4}, sdk::TextPosition{1, 10}},
          .severity = diag_sev_,
          .source = id_,
          .message = diag_msg_,
      });
      co_await sink_->OnDiagnosticsUpdatedAsync(id_, std::move(report));
    }
    co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = false};
  }

  Task<sdk::DocumentSyncResult> DidChangeAsync(std::string, std::uint64_t version,
      std::vector<sdk::DocumentChange>) override {
    ++did_change_count;
    co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = false};
  }

  Task<sdk::DocumentSyncResult> DidSaveAsync(std::string, std::uint64_t version) override {
    ++did_save_count;
    co_return sdk::DocumentSyncResult{.diagnostics_revision = version, .has_diagnostics_update = false};
  }

  Task<void> DidCloseAsync(std::string) override {
    ++did_close_count;
    co_return;
  }

  Task<sdk::DiagnosticsReport> PullDiagnosticsAsync(sdk::DiagnosticsRequest req) override {
    co_return sdk::DiagnosticsReport{.uri = std::move(req.uri), .document_version = req.document_version};
  }

  Task<std::vector<sdk::CompletionItem>> CompleteAsync(std::string, sdk::TextPosition,
      std::optional<std::string>) override {
    co_return std::vector<sdk::CompletionItem>{
        sdk::CompletionItem{
            .label = "computeSum",
            .detail = "int computeSum(int a, int b)",
            .insert_text = "computeSum",
            .kind = sdk::CompletionKind::Function,
        },
    };
  }

  Task<std::optional<sdk::HoverInfo>> HoverAsync(std::string, sdk::TextPosition) override {
    co_return sdk::HoverInfo{
        .markdown = "int computeSum(int a, int b) -- returns sum of two integers",
    };
  }

  Task<std::vector<sdk::Location>> DefinitionAsync(std::string uri, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}}},
    };
  }

  Task<std::vector<sdk::Location>> ImplementationAsync(std::string uri, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}}},
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{2, 9}, sdk::TextPosition{2, 19}}},
    };
  }

  Task<std::vector<sdk::Location>> TypeDefinitionAsync(std::string uri, sdk::TextPosition) override {
    co_return std::vector<sdk::Location>{
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 3}}},
    };
  }

  Task<std::optional<std::string>> SwitchSourceHeaderAsync(std::string) override {
    co_return std::nullopt;
  }

  Task<std::vector<sdk::CallHierarchyItem>> PrepareCallHierarchyAsync(std::string uri, sdk::TextPosition) override {
    co_return std::vector<sdk::CallHierarchyItem>{
        sdk::CallHierarchyItem{
            .name = "computeSum",
            .detail = "calc",
            .kind = 12,
            .uri = uri,
            .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{3, 1}},
            .selection_range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}},
            .opaque_data_json = "{\"sym\":\"computeSum\"}",
        },
    };
  }

  Task<std::vector<sdk::CallHierarchyCall>> IncomingCallsAsync(sdk::CallHierarchyItem item) override {
    if (item.name == "computeSum") {
      const std::string target_uri = !call_target_uri.empty() ? call_target_uri : item.uri;
      co_return std::vector<sdk::CallHierarchyCall>{
          sdk::CallHierarchyCall{
              .item = sdk::CallHierarchyItem{
                  .name = "runPipeline",
                  .detail = "helper",
                  .kind = 12,
                  .uri = target_uri,
                  .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 20}},
                  .selection_range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 15}},
              },
              .from_ranges = {sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 15}}},
          },
      };
    }
    co_return std::vector<sdk::CallHierarchyCall>{};
  }

  Task<std::vector<sdk::CallHierarchyCall>> OutgoingCallsAsync(sdk::CallHierarchyItem item) override {
    if (item.name == "computeSum") {
      const std::string target_uri = !call_target_uri.empty() ? call_target_uri : item.uri;
      co_return std::vector<sdk::CallHierarchyCall>{
          sdk::CallHierarchyCall{
              .item = sdk::CallHierarchyItem{
                  .name = "addNumbers",
                  .detail = "math",
                  .kind = 12,
                  .uri = target_uri,
                  .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 10}},
                  .selection_range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{0, 10}},
              },
              .from_ranges = {sdk::TextRange{sdk::TextPosition{2, 9}, sdk::TextPosition{2, 19}}},
          },
      };
    }
    co_return std::vector<sdk::CallHierarchyCall>{};
  }

  std::string call_target_uri;

  Task<std::vector<sdk::Location>> ReferencesAsync(std::string uri, sdk::TextPosition, bool) override {
    co_return std::vector<sdk::Location>{
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}}},
        sdk::Location{.uri = uri, .range = sdk::TextRange{sdk::TextPosition{2, 9}, sdk::TextPosition{2, 19}}},
    };
  }

  Task<std::vector<sdk::FileTextEdits>> RenameAsync(std::string uri, sdk::TextPosition, std::string new_name) override {
    co_return std::vector<sdk::FileTextEdits>{
        sdk::FileTextEdits{
            .uri = uri,
            .edits = {sdk::TextEdit{
                .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}},
                .new_text = new_name,
            }},
        },
    };
  }

  Task<std::vector<sdk::DocumentSymbolEntry>> DocumentSymbolsAsync(std::string) override {
    co_return std::vector<sdk::DocumentSymbolEntry>{
        sdk::DocumentSymbolEntry{
            .name = "Calculator",
            .detail = "class",
            .kind = 5,
            .range = sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{5, 1}},
            .selection_range = sdk::TextRange{sdk::TextPosition{0, 6}, sdk::TextPosition{0, 16}},
            .parent_index = -1,
        },
        sdk::DocumentSymbolEntry{
            .name = "computeSum",
            .detail = "(int, int)",
            .kind = 6,
            .range = sdk::TextRange{sdk::TextPosition{2, 2}, sdk::TextPosition{4, 3}},
            .selection_range = sdk::TextRange{sdk::TextPosition{2, 6}, sdk::TextPosition{2, 16}},
            .parent_index = 0,
        },
    };
  }

  Task<std::vector<sdk::CodeAction>> CodeActionsAsync(std::string uri, sdk::TextRange,
      std::vector<sdk::Diagnostic>) override {
    co_return std::vector<sdk::CodeAction>{
        sdk::CodeAction{
            .title = "Fix missing semicolon",
            .kind = "quickfix",
            .is_preferred = true,
            .edits = {sdk::FileTextEdits{
                .uri = uri,
                .edits = {sdk::TextEdit{
                    .range = sdk::TextRange{sdk::TextPosition{1, 13}, sdk::TextPosition{1, 13}},
                    .new_text = ";",
                }},
            }},
        },
    };
  }

  Task<std::vector<sdk::InlayHint>> InlayHintsAsync(std::string, sdk::TextRange) override {
    co_return std::vector<sdk::InlayHint>{
        sdk::InlayHint{.position = sdk::TextPosition{2, 17}, .label = "a:", .kind = 2, .padding_right = true},
    };
  }

  Task<std::vector<sdk::SemanticToken>> SemanticTokensAsync(std::string, std::optional<sdk::TextRange>) override {
    co_return std::vector<sdk::SemanticToken>{
        sdk::SemanticToken{
            .line = 0,
            .start_column = 4,
            .length = 10,
            .kind = sdk::SemanticTokenKind::Function,
            .modifiers = sdk::SemanticTokenModifiers::kDefinition,
        },
        sdk::SemanticToken{
            .line = 1,
            .start_column = 6,
            .length = 1,
            .kind = sdk::SemanticTokenKind::Variable,
            .modifiers = sdk::SemanticTokenModifiers::kDeprecated,
        },
    };
  }

  Task<std::vector<sdk::DocumentHighlight>> DocumentHighlightsAsync(std::string, sdk::TextPosition) override {
    co_return std::vector<sdk::DocumentHighlight>{
        sdk::DocumentHighlight{
            .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 14}},
            .kind = sdk::DocumentHighlightKind::Write,
        },
        sdk::DocumentHighlight{
            .range = sdk::TextRange{sdk::TextPosition{2, 9}, sdk::TextPosition{2, 19}},
            .kind = sdk::DocumentHighlightKind::Read,
        },
    };
  }

  Task<std::optional<sdk::SignatureHelp>> SignatureHelpAsync(std::string, sdk::TextPosition,
      std::optional<std::string>) override {
    co_return sdk::SignatureHelp{
        .signatures = {
            sdk::SignatureInfo{
                .label = "int computeSum(int a, int b)",
                .documentation = "Computes sum of two integers",
                .parameters = {
                    sdk::ParameterInfo{.label = "int a", .documentation = "First addend", .label_start = 15, .label_end = 20},
                    sdk::ParameterInfo{.label = "int b", .documentation = "Second addend", .label_start = 22, .label_end = 27},
                },
            },
            sdk::SignatureInfo{
                .label = "double computeSum(double a, double b)",
                .documentation = "Computes sum of two doubles",
                .parameters = {
                    sdk::ParameterInfo{.label = "double a"},
                    sdk::ParameterInfo{.label = "double b"},
                },
            },
        },
        .active_signature = 0,
        .active_parameter = 1,
    };
  }

  Task<std::vector<sdk::TextEdit>> FormatDocumentAsync(std::string, std::optional<sdk::TextRange>,
      sdk::FormattingOptions) override {
    co_return std::vector<sdk::TextEdit>{
        sdk::TextEdit{
            .range = sdk::TextRange{sdk::TextPosition{1, 0}, sdk::TextPosition{1, 2}},
            .new_text = "    ",
        },
    };
  }

  std::atomic<int> subscribe_count{0};
  std::atomic<int> unsubscribe_count{0};
  std::atomic<int> did_open_count{0};
  std::atomic<int> did_change_count{0};
  std::atomic<int> did_save_count{0};
  std::atomic<int> did_close_count{0};
  sdk::LanguageWorkspaceEnv last_env;
  std::string last_opened_uri;

private:
  std::string id_;
  sdk::DiagnosticSeverity diag_sev_;
  std::string diag_msg_;
  std::shared_ptr<sdk::DiagnosticSink> sink_;
};

[[huxerui::composable]]
View LanguageTestHostApp() {
  return IdeWorkbench();
}

} // namespace

int main() {
  const auto temp_dir = std::filesystem::temp_directory_path() / "huxerui_ide_test_language_service";
  std::error_code ec;
  std::filesystem::remove_all(temp_dir, ec);
  const auto ws_dir = temp_dir / "workspace";
  const auto store_dir = temp_dir / "store";
  const auto main_cpp = ws_dir / "src" / "main.cpp";
  const auto helper_cpp = ws_dir / "src" / "helper.cpp";
  const auto widget_h = ws_dir / "src" / "widget.h";
  const auto widget_cpp = ws_dir / "src" / "widget.cpp";
  const auto math_hpp = ws_dir / "include" / "calc" / "math_ops.hpp";
  const auto math_cpp = ws_dir / "src" / "calc" / "math_ops.cpp";
  WriteTextFile(main_cpp, "int computeSum(int a, int b) {\n  int x = 123\n  return computeSum(a, b);\n}\n");
  WriteTextFile(helper_cpp, "int helperValue = 42;\n");
  WriteTextFile(widget_h, "struct Widget {};\n");
  WriteTextFile(widget_cpp, "#include \"widget.h\"\n");
  WriteTextFile(math_hpp, "int mathAdd(int a, int b);\n");
  WriteTextFile(math_cpp, "#include \"calc/math_ops.hpp\"\nint mathAdd(int a, int b) { return a + b; }\n");

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  std::atomic<bool> high_available{true};
  std::atomic<int> high_probe_calls{0};

  auto high_primary = std::make_shared<MockLanguageProvider>("mock.clice", sdk::DiagnosticSeverity::Error,
      "expected ';' at end of declaration");
  high_primary->call_target_uri = LocalPathToUri(helper_cpp.string());
  auto low_primary = std::make_shared<MockLanguageProvider>("mock.clangd", sdk::DiagnosticSeverity::Error,
      "clangd fallback diagnostic");
  auto supplement = std::make_shared<MockLanguageProvider>("mock.linter", sdk::DiagnosticSeverity::Warning,
      "unused variable 'x'");

  const Application app{
      LanguageTestHostApp,
      AppOptions{
          .application_hooks = {
              Install({
                  .app_name = "LangTestIDE",
                  .url_scheme = "langtest",
                  .storage_directory_override = File(store_dir.string()),
                  .modules = {[&](IdeRuntime& rt) {
                    runtime = rt.shared_from_this();
                    constexpr std::uint64_t kAllCaps =
                        sdk::LanguageCapabilities::kDiagnostics |
                        sdk::LanguageCapabilities::kCompletion |
                        sdk::LanguageCapabilities::kHover |
                        sdk::LanguageCapabilities::kDefinition |
                        sdk::LanguageCapabilities::kReferences |
                        sdk::LanguageCapabilities::kRename |
                        sdk::LanguageCapabilities::kDocumentSymbols |
                        sdk::LanguageCapabilities::kSemanticTokens |
                        sdk::LanguageCapabilities::kCodeActions |
                        sdk::LanguageCapabilities::kInlayHints |
                        sdk::LanguageCapabilities::kFormatting |
                        sdk::LanguageCapabilities::kDocumentHighlights |
                        sdk::LanguageCapabilities::kSignatureHelp |
                        sdk::LanguageCapabilities::kImplementation |
                        sdk::LanguageCapabilities::kTypeDefinition |
                        sdk::LanguageCapabilities::kCallHierarchy;
                    rt.Languages()->RegisterProvider(
                        sdk::LanguageDescriptor{
                            .provider_id = "mock.clice",
                            .display_name = "MockClice",
                            .language_ids = {"c", "cpp"},
                            .role = sdk::ProviderRole::Primary,
                            .priority = 100,
                            .capabilities = kAllCaps,
                            .trigger_characters = {".", ":", ">"},
                        },
                        high_primary,
                        {},
                        [&]() {
                          ++high_probe_calls;
                          return high_available.load();
                        }
                    );
                    rt.Languages()->RegisterProvider(
                        sdk::LanguageDescriptor{
                            .provider_id = "mock.clangd",
                            .display_name = "MockClangd",
                            .language_ids = {"c", "cpp"},
                            .role = sdk::ProviderRole::Primary,
                            .priority = 50,
                            .capabilities = kAllCaps,
                        },
                        low_primary
                    );
                    rt.Languages()->RegisterProvider(
                        sdk::LanguageDescriptor{
                            .provider_id = "mock.linter",
                            .display_name = "MockLinter",
                            .language_ids = {"cpp"},
                            .role = sdk::ProviderRole::Supplement,
                            .priority = 10,
                            .capabilities = sdk::LanguageCapabilities::kDiagnostics,
                        },
                        supplement,
                        "acme.linter"
                    );
                  }},
              }),
              [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
          },
      },
  };

  testing::UiTestOptions opts{.viewport = {1280.0F, 820.0F}};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  opts.resource_provider = std::make_shared<DirectoryPlatformResources>(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
#endif
  testing::UiTest ui(app, std::move(opts));
  ui.UpdateWindowLifecycleState(WindowLifecycleState::Active);
  ui.PumpAndSettle();

  EXPECT(runtime != nullptr);
  EXPECT(app_scope.has_value());

  // Lazy activation: opening workspace without opening any C++ file must not spawn any language provider.
  std::atomic<bool> ws_opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    EXPECT(res.Succeeded());
    ws_opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return ws_opened.load(); }));
  EXPECT(high_primary->subscribe_count.load() == 0);
  EXPECT(low_primary->subscribe_count.load() == 0);

  // Opening a C++ file activates high-priority primary + supplement while suppressing low-priority primary.
  const std::string main_uri = LocalPathToUri(main_cpp.string());
  std::atomic<bool> doc_opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->Documents()->OpenUriAsync(main_uri);
    EXPECT(res.Succeeded());
    doc_opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return doc_opened.load(); }));
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Languages()->Snapshot();
    return s.error_count == 1U && s.warning_count == 1U;
  }));
  ui.PumpAndSettle();

  EXPECT(high_primary->subscribe_count.load() == 1);
  EXPECT(high_primary->did_open_count.load() == 1);
  EXPECT(supplement->subscribe_count.load() == 1);
  EXPECT(low_primary->subscribe_count.load() == 0);
  EXPECT(runtime->Languages()->DiagnosticsForUri(main_uri).size() == 2U);

  // Non-LSP providers expose descriptor-declared trigger characters cleanly.
  const auto cpp_triggers = runtime->Languages()->TriggerCharactersForLanguage("cpp");
  EXPECT(std::find(cpp_triggers.begin(), cpp_triggers.end(), ":") != cpp_triggers.end());
  EXPECT(std::find(cpp_triggers.begin(), cpp_triggers.end(), ">") != cpp_triggers.end());

  // Cached availability: building snapshots must not re-run availability probes on every call.
  const int probes_before_snaps = high_probe_calls.load();
  (void)runtime->Languages()->Snapshot();
  (void)runtime->Languages()->ActivePrimaryForLanguage("cpp");
  EXPECT(high_probe_calls.load() == probes_before_snaps);

  // Synthetic documents of any scheme are excluded from language intelligence without scheme special cases.
  EXPECT(runtime->Languages()->IsSemanticDocument(main_uri));
  EXPECT(!runtime->Languages()->IsSemanticDocument("diff://git/src/main.cpp"));
  EXPECT(!runtime->Languages()->IsSemanticDocument("settings://preferences"));
  (void)runtime->Documents()->OpenSyntheticDocument("customview://demo", "Custom Demo", "cpp", true);
  EXPECT(!runtime->Languages()->IsSemanticDocument("customview://demo"));
  ui.PumpAndSettle();
  EXPECT(high_primary->did_open_count.load() == 1);
  (void)runtime->Documents()->Close("customview://demo");
  (void)runtime->Documents()->SetActive(main_uri);
  ui.PumpAndSettle();

  // Status bar reflects active language server and diagnostic counts; tapping Problems badge opens Problems panel.
  EXPECT(ui.Find(testing::UiSelector::Key("status-problems-badge")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("status-language-badge")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("MockClice")).Exists());

  ui.Find(testing::UiSelector::Key("status-problems-badge")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("ide-problems-panel")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("expected ';' at end of declaration")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("unused variable 'x'")).Exists());

  // Clicking a diagnostic in Problems navigates directly to the diagnostic line and column.
  ui.Find(testing::UiSelector::Text("expected ';' at end of declaration")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(main_uri);
    return d != nullptr && d->cursor.line == 1U && d->cursor.column == 4U;
  }));

  // Outline panel renders hierarchical DocumentSymbolEntry tree and jumps on symbol selection.
  runtime->Workbench()->ShowPanel("ide.outline", false);
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("ide-outline-panel")).Exists() &&
           ui.Find(testing::UiSelector::Text("Calculator")).Exists() &&
           ui.Find(testing::UiSelector::Text("computeSum")).Exists();
  }));
  ui.Find(testing::UiSelector::Text("computeSum")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(main_uri);
    return d != nullptr && d->cursor.line == 2U && d->cursor.column == 6U;
  }));

  // Interactive semantic commands: Hover (dismissable via Esc), Signature Help, Format, Find References, Quick Fix.
  (void)runtime->Commands()->Execute("ide.language.hover");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("editor-hover-card")).Exists(); }));
  EXPECT(ui.Find(testing::UiSelector::Text("int computeSum(int a, int b) -- returns sum of two integers")).Exists());
  ui.PressKey(Key::Escape);
  ui.PumpAndSettle();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-hover-card")).Exists());

  (void)runtime->Commands()->Execute("ide.language.signatureHelp");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("editor-signature-help-card")).Exists(); }));
  EXPECT(ui.Find(testing::UiSelector::Text("1/2")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Text("Second addend")).Exists());
  ui.PressKey(Key::Escape);
  ui.PumpAndSettle();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-signature-help-card")).Exists());

  // Semantic tokens toggle & DocumentHighlights facade checks.
  std::atomic<bool> sem_hl_checked{false};
  app_scope->Launch([&]() -> Task<void> {
    auto toks = co_await runtime->Languages()->SemanticTokensAsync(main_uri);
    EXPECT(toks.size() == 2U && toks[0].kind == sdk::SemanticTokenKind::Function &&
           (toks[1].modifiers & sdk::SemanticTokenModifiers::kDeprecated) != 0u);
    runtime->Languages()->SetSemanticHighlightingEnabled(false);
    auto disabled_toks = co_await runtime->Languages()->SemanticTokensAsync(main_uri);
    EXPECT(disabled_toks.empty());
    runtime->Languages()->SetSemanticHighlightingEnabled(true);

    auto doc_hl = co_await runtime->Languages()->DocumentHighlightsAsync(main_uri, sdk::TextPosition{0, 6});
    EXPECT(doc_hl.size() == 2U && doc_hl[0].kind == sdk::DocumentHighlightKind::Write &&
           doc_hl[1].kind == sdk::DocumentHighlightKind::Read);
    sem_hl_checked = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return sem_hl_checked.load(); }));

  (void)runtime->Commands()->Execute("ide.language.findReferences");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("editor-locations-card")).Exists(); }));
  EXPECT(ui.Find(testing::UiSelector::Key("loc-item-0")).Exists());
  ui.Find(testing::UiSelector::Key("loc-item-0")).Tap();
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-locations-card")).Exists());

  // Go to Implementation (multi-location card) & Go to Type Definition (direct jump).
  (void)runtime->Commands()->Execute("ide.language.gotoImplementation");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("editor-locations-card")).Exists(); }));
  EXPECT(ui.Find(testing::UiSelector::Text("Implementations (2)")).Exists());
  ui.Find(testing::UiSelector::Key("loc-item-0")).Tap();
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-locations-card")).Exists());

  (void)runtime->Commands()->Execute("ide.language.gotoTypeDefinition");
  ui.PumpAndSettle();

  // Call Hierarchy on-demand Right-zone panel: zero footprint before invocation, then mounts in Right zone.
  EXPECT(!runtime->Panels()->Find("ide.callHierarchy").has_value());
  (void)runtime->Commands()->Execute("ide.language.callHierarchy");
  EXPECT(WaitForCondition(ui, [&] {
    return runtime->Workbench()->IsZoneVisible(PanelZone::Right) &&
           runtime->Workbench()->ActivePanelInZone(PanelZone::Right) == "ide.callHierarchy" &&
           ui.Find(testing::UiSelector::Key("ide-call-hierarchy-panel")).Exists() &&
           ui.Find(testing::UiSelector::Text("computeSum")).Exists() &&
           ui.Find(testing::UiSelector::Text("runPipeline")).Exists();
  }));
  // Toggle Outgoing Calls and verify callee appears, then toggle back to Incoming Calls.
  ui.Find(testing::UiSelector::Key("call-hierarchy-outgoing")).Tap();
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("addNumbers")).Exists(); }));
  ui.Find(testing::UiSelector::Key("call-hierarchy-incoming")).Tap();
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Text("runPipeline")).Exists(); }));
  runtime->Workbench()->HideZone(PanelZone::Right);
  ui.PumpAndSettle();

  // Non-LSP Switch Header / Source heuristic fallback (same-directory sibling + include/ <-> src/ PathIndex mirror).
  const std::string widget_h_uri = LocalPathToUri(widget_h.string());
  const std::string widget_cpp_uri = LocalPathToUri(widget_cpp.string());
  const std::string math_hpp_uri = LocalPathToUri(math_hpp.string());
  const std::string math_cpp_uri = LocalPathToUri(math_cpp.string());
  std::atomic<bool> switch_checked{false};
  app_scope->Launch([&]() -> Task<void> {
    auto sw1 = co_await runtime->Languages()->SwitchSourceHeaderAsync(widget_h_uri);
    EXPECT(sw1.has_value() && *sw1 == widget_cpp_uri);
    auto sw2 = co_await runtime->Languages()->SwitchSourceHeaderAsync(widget_cpp_uri);
    EXPECT(sw2.has_value() && *sw2 == widget_h_uri);
    auto sw3 = co_await runtime->Languages()->SwitchSourceHeaderAsync(math_hpp_uri);
    EXPECT(sw3.has_value() && *sw3 == math_cpp_uri);
    auto sw4 = co_await runtime->Languages()->SwitchSourceHeaderAsync(math_cpp_uri);
    EXPECT(sw4.has_value() && *sw4 == math_hpp_uri);

    auto opened_hdr = co_await runtime->Documents()->OpenUriAsync(math_hpp_uri);
    EXPECT(opened_hdr.Succeeded());
    switch_checked = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return switch_checked.load() && runtime->Documents()->ActiveUri() == math_hpp_uri; }));
  (void)runtime->Commands()->Execute("ide.language.switchSourceHeader");
  EXPECT(WaitForCondition(ui, [&] { return runtime->Documents()->ActiveUri() == math_cpp_uri; }));
  (void)runtime->Documents()->Close(math_hpp_uri);
  (void)runtime->Documents()->Close(math_cpp_uri);
  (void)runtime->Documents()->SetActive(main_uri);
  ui.PumpAndSettle();

  (void)runtime->Commands()->Execute("ide.language.codeActions");
  EXPECT(WaitForCondition(ui, [&] { return ui.Find(testing::UiSelector::Key("editor-code-actions-card")).Exists(); }));
  ui.Find(testing::UiSelector::Key("code-action-item-0")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(main_uri);
    return d != nullptr && d->text.find("int x = 123;") != std::string::npos;
  }));

  (void)runtime->Commands()->Execute("ide.language.formatDocument");
  EXPECT(WaitForCondition(ui, [&] {
    const auto d = runtime->Documents()->Find(main_uri);
    return d != nullptr && d->text.find("    int x = 123;") != std::string::npos;
  }));

  // ApplyWorkspaceEditsAsync also updates closed files on disk cleanly.
  const std::string helper_uri = LocalPathToUri(helper_cpp.string());
  std::atomic<bool> disk_edit_done{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->Languages()->ApplyWorkspaceEditsAsync({
        sdk::FileTextEdits{
            .uri = helper_uri,
            .edits = {sdk::TextEdit{
                .range = sdk::TextRange{sdk::TextPosition{0, 4}, sdk::TextPosition{0, 15}},
                .new_text = "renamedVal",
            }},
        },
    });
    EXPECT(res.Succeeded() && res.Value() == 1U);
    disk_edit_done = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return disk_edit_done.load(); }));
  EXPECT(ReadTextFile(helper_cpp).find("int renamedVal = 42;") != std::string::npos);

  // Project compile environment update propagates cleanly into the active provider, preserving first-wins priority.
  ide::detail::LanguageInternal::UpdateWorkspaceEnvs(*runtime->Languages(), {
      sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = LocalPathToUri(ws_dir.string()),
          .language_id = "cpp",
          .properties = {{"cpp.compile_commands_dir", (ws_dir / "build").string()}},
      },
      sdk::LanguageWorkspaceEnv{
          .workspace_root_uri = LocalPathToUri(ws_dir.string()),
          .language_id = "cpp",
          .properties = {{"cpp.compile_commands_dir", (ws_dir / "lower-priority-build").string()}},
      },
  });
  EXPECT(WaitForCondition(ui, [&] {
    const auto it = high_primary->last_env.properties.find("cpp.compile_commands_dir");
    return it != high_primary->last_env.properties.end() &&
           (it->second.ends_with("/build") || it->second.ends_with("\\build"));
  }));

  // Problems panel "Show Current File Only" updates severity chip counts dynamically.
  runtime->Workbench()->ShowPanel("ide.problems", false);
  ui.PumpAndSettle();
  std::atomic<bool> helper_opened{false};
  app_scope->Launch([&]() -> Task<void> {
    auto res = co_await runtime->Documents()->OpenUriAsync(helper_uri);
    EXPECT(res.Succeeded());
    helper_opened = true;
  });
  EXPECT(WaitForCondition(ui, [&] { return helper_opened.load(); }));
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Languages()->Snapshot();
    return s.error_count == 2U && s.warning_count == 2U;
  }));
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("problems-filter-errors")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("problems-filter-errors-count")).One().text ==
         std::optional<std::string>("2"));
  ui.Find(testing::UiSelector::Key("problems-current-file-only")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("problems-filter-errors-count")).One().text ==
         std::optional<std::string>("1"));
  ui.Find(testing::UiSelector::Key("problems-current-file-only")).Tap();
  (void)runtime->Documents()->Close(helper_uri);
  (void)runtime->Documents()->SetActive(main_uri);
  ui.PumpAndSettle();

  // Primary override change notifications fire cleanly.
  std::string notified_lang;
  std::string notified_override;
  auto override_sub = runtime->Languages()->SubscribePrimaryOverrideChanged(
      [&](std::string_view lang, std::string_view ov) {
        notified_lang = std::string(lang);
        notified_override = std::string(ov);
      });
  runtime->Languages()->SetPrimaryOverride("cpp", "disabled");
  EXPECT(notified_lang == "cpp" && notified_override == "disabled");
  runtime->Languages()->SetPrimaryOverride("cpp", "auto");
  override_sub.Reset();

  // Unloading supplement plugin removes only the supplement's diagnostics while retaining primary diagnostics.
  EXPECT(runtime->Languages()->UnregisterPlugin("acme.linter") == 1U);
  EXPECT(runtime->Languages()->Snapshot().warning_count == 0U);
  EXPECT(runtime->Languages()->Snapshot().error_count >= 1U);

  // Automatic priority fallback via RefreshAvailability(): when high-priority server becomes unavailable,
  // RefreshAvailability re-evaluates probes and falls back to low_primary without needing a manual override.
  const int probes_before_refresh = high_probe_calls.load();
  high_available.store(false);
  runtime->Languages()->RefreshAvailability();
  EXPECT(high_probe_calls.load() > probes_before_refresh);
  EXPECT(WaitForCondition(ui, [&] {
    const auto active = runtime->Languages()->ActivePrimaryForLanguage("cpp");
    return active.has_value() && active->provider_id == "mock.clangd" && low_primary->subscribe_count.load() == 1;
  }));
  EXPECT(WaitForCondition(ui, [&] {
    const auto diags = runtime->Languages()->DiagnosticsForUri(main_uri);
    return diags.size() == 1U && diags[0].message == "clangd fallback diagnostic";
  }));

  // End-to-end real stdio JSON-RPC 2.0 test of LspLanguageAdapter against a local Python mock LSP server.
  if (IsSubprocessSupported() && FindExecutableOnPath("python3").has_value()) {
    const auto script_path = temp_dir / "mock_lsp.py";
    WriteTextFile(
        script_path,
        "import json, sys\n"
        "def send(obj):\n"
        "    body = json.dumps(obj).encode('utf-8')\n"
        "    hdr = f'Content-Length: {len(body)}\\r\\n\\r\\n'.encode('ascii')\n"
        "    sys.stdout.buffer.write(hdr + body)\n"
        "    sys.stdout.buffer.flush()\n"
        "def recv():\n"
        "    length = 0\n"
        "    while True:\n"
        "        line = sys.stdin.buffer.readline()\n"
        "        if not line:\n"
        "            return None\n"
        "        if line in (b'\\r\\n', b'\\n'):\n"
        "            break\n"
        "        if line.lower().startswith(b'content-length:'):\n"
        "            length = int(line.split(b':', 1)[1].strip())\n"
        "    if length <= 0:\n"
        "        return None\n"
        "    return json.loads(sys.stdin.buffer.read(length).decode('utf-8'))\n"
        "init_ok = False\n"
        "inlay_calls = 0\n"
        "sem_calls = 0\n"
        "did_change_seen = False\n"
        "last_opened_uri = ''\n"
        "while True:\n"
        "    msg = recv()\n"
        "    if msg is None:\n"
        "        break\n"
        "    method = msg.get('method')\n"
        "    req_id = msg.get('id')\n"
        "    if method == 'initialize':\n"
        "        params = msg.get('params', {})\n"
        "        opts = params.get('initializationOptions') or {}\n"
        "        ws_caps = (params.get('capabilities') or {}).get('workspace') or {}\n"
        "        td_caps = (params.get('capabilities') or {}).get('textDocument') or {}\n"
        "        comp_caps = td_caps.get('completion') or {}\n"
        "        comp_item_caps = comp_caps.get('completionItem') or {}\n"
        "        comp_ok = bool(comp_caps.get('contextSupport')) and bool(comp_item_caps.get('snippetSupport')) and bool(comp_item_caps.get('insertReplaceSupport'))\n"
        "        nav_ok = bool((td_caps.get('implementation') or {}).get('linkSupport')) and bool((td_caps.get('typeDefinition') or {}).get('linkSupport')) and ('callHierarchy' in td_caps)\n"
        "        refresh_ok = bool((ws_caps.get('inlayHint') or {}).get('refreshSupport')) and bool((ws_caps.get('semanticTokens') or {}).get('refreshSupport'))\n"
        "        init_ok = ('-isystem' in (opts.get('fallbackFlags') or [])) and refresh_ok and comp_ok and nav_ok\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':{'capabilities':{\n"
        "            'textDocumentSync':2,\n"
        "            'completionProvider':{'triggerCharacters':['.', ':'],'resolveProvider':True},\n"
        "            'hoverProvider':True,\n"
        "            'signatureHelpProvider':{'triggerCharacters':['(', ',']},\n"
        "            'documentHighlightProvider':True,\n"
        "            'documentFormattingProvider':True,\n"
        "            'documentRangeFormattingProvider':True,\n"
        "            'definitionProvider':True,\n"
        "            'implementationProvider':True,\n"
        "            'typeDefinitionProvider':True,\n"
        "            'callHierarchyProvider':True,\n"
        "            'documentSymbolProvider':True,\n"
        "            'workspaceSymbolProvider':True,\n"
        "            'inlayHintProvider':True,\n"
        "            'semanticTokensProvider':{\n"
        "                'legend':{'tokenTypes':['function','type','variable'],'tokenModifiers':['declaration','deprecated']},\n"
        "                'full':True\n"
        "            }\n"
        "        }}})\n"
        "    elif method == 'textDocument/didOpen':\n"
        "        uri = msg['params']['textDocument']['uri']\n"
        "        last_opened_uri = uri\n"
        "        send({'jsonrpc':'2.0','method':'textDocument/publishDiagnostics','params':{\n"
        "            'uri':uri,'diagnostics':[{\n"
        "                'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':3}},\n"
        "                'severity':1,'source':'py-mock-lsp','message':('stdio diagnostic ok' if init_ok else 'missing init opts')\n"
        "            }]\n"
        "        }})\n"
        "    elif method == 'textDocument/didChange':\n"
        "        did_change_seen = True\n"
        "    elif method == 'textDocument/completion':\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':{'isIncomplete':True,'items':[\n"
        "            {\n"
        "                'label':' stdioSymbol(x)',\n"
        "                'kind':3,\n"
        "                'detail':('synced' if did_change_seen else 'initial'),\n"
        "                'filterText':'stdioSymbol',\n"
        "                'insertText':'stdioSymbol(${1:x})',\n"
        "                'insertTextFormat':2,\n"
        "                'additionalTextEdits':[{'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':0}},'newText':'use std::fmt;\\n'}],\n"
        "                'data':{'id':42}\n"
        "            }\n"
        "        ]}})\n"
        "    elif method == 'completionItem/resolve':\n"
        "        item = dict(msg.get('params') or {})\n"
        "        item['documentation'] = {'kind':'markdown','value':'Resolved stdio docs'}\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':item})\n"
        "    elif method == 'textDocument/hover':\n"
        "        pos = msg.get('params', {}).get('position', {})\n"
        "        if pos.get('line') == 99:\n"
        "            sys.exit(1)\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':{'contents':{'kind':'markdown','value':'stdio hover doc'}}})\n"
        "    elif method == 'textDocument/definition':\n"
        "        uri = msg['params']['textDocument']['uri']\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[{'uri':uri,'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':5}}}]})\n"
        "    elif method == 'textDocument/implementation':\n"
        "        uri = msg['params']['textDocument']['uri']\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[{'targetUri':uri,'targetRange':{'start':{'line':0,'character':0},'end':{'line':0,'character':9}},'targetSelectionRange':{'start':{'line':0,'character':3},'end':{'line':0,'character':7}}}]})\n"
        "    elif method == 'textDocument/typeDefinition':\n"
        "        uri = msg['params']['textDocument']['uri']\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':{'uri':uri,'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':2}}}})\n"
        "    elif method == 'textDocument/switchSourceHeader':\n"
        "        uri = msg['params']['uri']\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':uri.replace('.rs', '.h')})\n"
        "    elif method == 'textDocument/prepareCallHierarchy':\n"
        "        uri = msg['params']['textDocument']['uri']\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[{\n"
        "            'name':'main','detail':'crate','kind':12,'uri':uri,\n"
        "            'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':12}},\n"
        "            'selectionRange':{'start':{'line':0,'character':3},'end':{'line':0,'character':7}},\n"
        "            'data':{'token':'ch-1'}\n"
        "        }]})\n"
        "    elif method == 'callHierarchy/incomingCalls':\n"
        "        item = (msg.get('params') or {}).get('item') or {}\n"
        "        tok = (item.get('data') or {}).get('token')\n"
        "        if tok == 'ch-1':\n"
        "            send({'jsonrpc':'2.0','id':req_id,'result':[{\n"
        "                'from':{'name':'bootstrap','detail':'rt','kind':12,'uri':item['uri'],\n"
        "                        'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':9}},\n"
        "                        'selectionRange':{'start':{'line':0,'character':0},'end':{'line':0,'character':9}}},\n"
        "                'fromRanges':[{'start':{'line':0,'character':1},'end':{'line':0,'character':5}}]\n"
        "            }]})\n"
        "        else:\n"
        "            send({'jsonrpc':'2.0','id':req_id,'result':[]})\n"
        "    elif method == 'callHierarchy/outgoingCalls':\n"
        "        item = (msg.get('params') or {}).get('item') or {}\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[{\n"
        "            'to':{'name':'init_logger','detail':'log','kind':12,'uri':item['uri'],\n"
        "                  'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':11}},\n"
        "                  'selectionRange':{'start':{'line':0,'character':0},'end':{'line':0,'character':11}}},\n"
        "            'fromRanges':[{'start':{'line':0,'character':2},'end':{'line':0,'character':6}}]\n"
        "        }]})\n"
        "    elif method == 'textDocument/documentSymbol':\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[{\n"
        "            'name':'StdioRoot','kind':5,'range':{'start':{'line':0,'character':0},'end':{'line':1,'character':0}},\n"
        "            'selectionRange':{'start':{'line':0,'character':0},'end':{'line':0,'character':5}},\n"
        "            'children':[{'name':'innerFn','kind':12,'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':5}},'selectionRange':{'start':{'line':0,'character':0},'end':{'line':0,'character':5}}}]\n"
        "        }]})\n"
        "    elif method == 'workspace/symbol':\n"
        "        q = (msg.get('params') or {}).get('query', '')\n"
        "        items = []\n"
        "        if (not q) or ('calc' in q.lower()):\n"
        "            items.append({\n"
        "                'name':'GlobalCalc','kind':5,'containerName':'math',\n"
        "                'location':{'uri':last_opened_uri,'range':{'start':{'line':0,'character':3},'end':{'line':0,'character':7}}}\n"
        "            })\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':items})\n"
        "    elif method == 'textDocument/inlayHint':\n"
        "        inlay_calls += 1\n"
        "        if inlay_calls == 1:\n"
        "            send({'jsonrpc':'2.0','id':req_id,'error':{'code':-32801,'message':'ContentModified'}})\n"
        "        else:\n"
        "            send({'jsonrpc':'2.0','id':req_id,'result':[{'position':{'line':0,'character':4},'label':': int','kind':1}]})\n"
        "            send({'jsonrpc':'2.0','id':9001,'method':'workspace/inlayHint/refresh','params':None})\n"
        "    elif method == 'textDocument/semanticTokens/full':\n"
        "        sem_calls += 1\n"
        "        if sem_calls == 1:\n"
        "            send({'jsonrpc':'2.0','id':req_id,'error':{'code':-32801,'message':'ContentModified'}})\n"
        "        else:\n"
        "            send({'jsonrpc':'2.0','id':req_id,'result':{'data':[0,3,4,0,3]}})\n"
        "    elif method == 'textDocument/documentHighlight':\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[\n"
        "            {'range':{'start':{'line':0,'character':3},'end':{'line':0,'character':7}},'kind':3},\n"
        "            {'range':{'start':{'line':0,'character':9},'end':{'line':0,'character':10}},'kind':2}\n"
        "        ]})\n"
        "    elif method == 'textDocument/signatureHelp':\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':{\n"
        "            'signatures':[{'label':'fn main(x: i32)','parameters':[{'label':[8,14],'documentation':'arg x'}]}],\n"
        "            'activeSignature':0,'activeParameter':0\n"
        "        }})\n"
        "    elif method in ('textDocument/formatting', 'textDocument/rangeFormatting'):\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':[\n"
        "            {'range':{'start':{'line':0,'character':0},'end':{'line':0,'character':12}},'newText':'fn main() { }'}\n"
        "        ]})\n"
        "    elif method == 'shutdown':\n"
        "        send({'jsonrpc':'2.0','id':req_id,'result':None})\n"
        "    elif method == 'exit':\n"
        "        break\n"
    );

    ide::detail::LanguageInternal::UpdateWorkspaceEnvs(*runtime->Languages(), {
        sdk::LanguageWorkspaceEnv{
            .workspace_root_uri = LocalPathToUri(ws_dir.string()),
            .language_id = "rust",
            .properties = {{"sdk_inc", "/sdk/include"}},
        },
    });
    auto py_lsp = std::make_shared<LspLanguageAdapter>(LspServerConfig{
        .provider_id = "test.stdio.lsp",
        .display_name = "PyMockLSP",
        .executable = "python3",
        .base_arguments = {"-u", script_path.string()},
        .resolve_initialization_options = [](const sdk::LanguageWorkspaceEnv& env) -> std::string {
          if (const auto it = env.properties.find("sdk_inc"); it != env.properties.end() && !it->second.empty()) {
            return "{\"fallbackFlags\":[\"-isystem\",\"" + it->second + "\"]}";
          }
          return {};
        },
    });
    EXPECT(py_lsp->IsAvailable());
    runtime->Languages()->RegisterProvider(
        sdk::LanguageDescriptor{
            .provider_id = "test.stdio.lsp",
            .display_name = "PyMockLSP",
            .language_ids = {"rust"},
            .role = sdk::ProviderRole::Primary,
            .priority = 100,
            .capabilities = sdk::LanguageCapabilities::kDiagnostics | sdk::LanguageCapabilities::kCompletion |
                            sdk::LanguageCapabilities::kHover | sdk::LanguageCapabilities::kDefinition |
                            sdk::LanguageCapabilities::kDocumentSymbols | sdk::LanguageCapabilities::kInlayHints,
        },
        py_lsp
    );

    const auto rust_file = ws_dir / "src" / "lib.rs";
    WriteTextFile(rust_file, "fn main() {}\n");
    const std::string rust_uri = LocalPathToUri(rust_file.string());

    std::atomic<bool> lsp_verified{false};
    app_scope->Launch([&]() -> Task<void> {
      auto opened = co_await runtime->Documents()->OpenUriAsync(rust_uri);
      EXPECT(opened.Succeeded());

      auto comps = co_await runtime->Languages()->CompleteAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(comps.size() == 1U && comps[0].label == " stdioSymbol(x)" &&
             comps[0].detail == "initial" &&
             comps[0].filter_text == "stdioSymbol" && comps[0].is_snippet &&
             comps[0].insert_text == "stdioSymbol(${1:x})" &&
             comps[0].additional_text_edits.size() == 1U &&
             comps[0].additional_text_edits[0].new_text == "use std::fmt;\n");

      // Immediate edit followed by completion must flush didChange before textDocument/completion.
      EXPECT(runtime->Documents()->UpdateDocumentText(
          rust_uri,
          "fn main() { let x = 1; }\n",
          {DocumentChange{.text = "fn main() { let x = 1; }\n"}}));
      auto synced_comps = co_await runtime->Languages()->CompleteAsync(rust_uri, sdk::TextPosition{0, 18});
      EXPECT(synced_comps.size() == 1U && synced_comps[0].detail == "synced");

      auto hov = co_await runtime->Languages()->HoverAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(hov.has_value() && hov->markdown == "stdio hover doc");

      auto defs = co_await runtime->Languages()->DefinitionAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(defs.size() == 1U && defs[0].uri == rust_uri);

      auto impls = co_await runtime->Languages()->ImplementationAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(impls.size() == 1U && impls[0].uri == rust_uri && impls[0].range.start.column == 3U);

      auto tdefs = co_await runtime->Languages()->TypeDefinitionAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(tdefs.size() == 1U && tdefs[0].uri == rust_uri && tdefs[0].range.end.column == 2U);

      auto switched = co_await runtime->Languages()->SwitchSourceHeaderAsync(rust_uri);
      EXPECT(switched.has_value() && switched->ends_with("/lib.h"));

      auto ch_items = co_await runtime->Languages()->PrepareCallHierarchyAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(ch_items.size() == 1U && ch_items[0].name == "main" && !ch_items[0].opaque_data_json.empty());
      if (!ch_items.empty()) {
        auto incoming = co_await runtime->Languages()->IncomingCallsAsync(ch_items[0]);
        EXPECT(incoming.size() == 1U && incoming[0].item.name == "bootstrap" && incoming[0].from_ranges.size() == 1U &&
               incoming[0].from_ranges[0].start.column == 1U);
        auto outgoing = co_await runtime->Languages()->OutgoingCallsAsync(ch_items[0]);
        EXPECT(outgoing.size() == 1U && outgoing[0].item.name == "init_logger" && outgoing[0].from_ranges.size() == 1U &&
               outgoing[0].from_ranges[0].start.column == 2U);
      }

      auto syms = co_await runtime->Languages()->DocumentSymbolsAsync(rust_uri);
      EXPECT(syms.size() == 2U && syms[0].name == "StdioRoot" && syms[1].name == "innerFn" && syms[1].parent_index == 0);

      auto ws_syms = co_await runtime->Languages()->WorkspaceSymbolsAsync("Calc");
      EXPECT(ws_syms.size() == 1U && ws_syms[0].name == "GlobalCalc" &&
             ws_syms[0].container_name == "math" && ws_syms[0].location.uri == rust_uri &&
             ws_syms[0].location.range.start.column == 3U);

      auto hints = co_await runtime->Languages()->InlayHintsAsync(
          rust_uri, sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{1, 0}});
      EXPECT(hints.size() == 1U && hints[0].label == ": int");

      auto sem_toks = co_await runtime->Languages()->SemanticTokensAsync(
          rust_uri, sdk::TextRange{sdk::TextPosition{0, 0}, sdk::TextPosition{1, 0}});
      EXPECT(sem_toks.size() == 1U && sem_toks[0].line == 0U && sem_toks[0].start_column == 3U &&
             sem_toks[0].length == 4U && sem_toks[0].kind == sdk::SemanticTokenKind::Function &&
             (sem_toks[0].modifiers & sdk::SemanticTokenModifiers::kDeclaration) != 0u &&
             (sem_toks[0].modifiers & sdk::SemanticTokenModifiers::kDeprecated) != 0u);

      auto doc_hls = co_await runtime->Languages()->DocumentHighlightsAsync(rust_uri, sdk::TextPosition{0, 4});
      EXPECT(doc_hls.size() == 2U && doc_hls[0].kind == sdk::DocumentHighlightKind::Write &&
             doc_hls[1].kind == sdk::DocumentHighlightKind::Read);

      auto sig = co_await runtime->Languages()->SignatureHelpAsync(rust_uri, sdk::TextPosition{0, 8}, "(");
      EXPECT(sig.has_value() && sig->signatures.size() == 1U && sig->signatures[0].parameters.size() == 1U &&
             sig->signatures[0].parameters[0].label_start == 8U && sig->signatures[0].parameters[0].label_end == 14U &&
             sig->signatures[0].parameters[0].documentation == "arg x");

      auto fmt_edits = co_await runtime->Languages()->FormatDocumentAsync(rust_uri, std::nullopt, {});
      EXPECT(fmt_edits.size() == 1U && fmt_edits[0].new_text == "fn main() { }");

      lsp_verified = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return lsp_verified.load(); }, 300));
    EXPECT(WaitForCondition(ui, [&] {
      const auto diags = runtime->Languages()->DiagnosticsForUri(rust_uri);
      return diags.size() == 1U && diags[0].message == "stdio diagnostic ok";
    }, 300));

    // Unexpected server crash updates active=false & last_error, then next query re-activates cleanly.
    std::atomic<bool> crash_hover_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto crashed_hov = co_await runtime->Languages()->HoverAsync(rust_uri, sdk::TextPosition{99, 0});
      EXPECT(!crashed_hov.has_value());
      crash_hover_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return crash_hover_done.load(); }, 300));
    EXPECT(WaitForCondition(ui, [&] {
      const auto snap = runtime->Languages()->Snapshot();
      for (const auto& s : snap.servers) {
        if (s.provider_id == "test.stdio.lsp") {
          return !s.active && !s.last_error.empty();
        }
      }
      return false;
    }, 300));

    std::atomic<bool> recovered_done{false};
    app_scope->Launch([&]() -> Task<void> {
      auto hov = co_await runtime->Languages()->HoverAsync(rust_uri, sdk::TextPosition{0, 3});
      EXPECT(hov.has_value() && hov->markdown == "stdio hover doc");
      recovered_done = true;
    });
    EXPECT(WaitForCondition(ui, [&] { return recovered_done.load(); }, 300));
    EXPECT(WaitForCondition(ui, [&] {
      const auto snap = runtime->Languages()->Snapshot();
      for (const auto& s : snap.servers) {
        if (s.provider_id == "test.stdio.lsp") {
          return s.active && s.last_error.empty();
        }
      }
      return false;
    }, 300));

    // Cleanly shut down stdio mock LSP server.
    ide::detail::LanguageInternal::ResetForWorkspaceChange(*runtime->Languages());
  }

  std::filesystem::remove_all(temp_dir, ec);

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_language_service\n";
    return 1;
  }
  std::cout << "test_language_service PASSED\n";
  return 0;
}
