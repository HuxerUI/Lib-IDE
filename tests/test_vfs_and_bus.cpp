#include <huxerui/dap.h>
#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace huxerui;
using namespace huxerui::ide;

namespace {

int g_failures = 0;

void Expect(bool condition, const char* expr, int line) {
  if (!condition) {
    std::cerr << "FAIL [test_vfs_and_bus.cpp:" << line << "]: " << expr << "\n";
    ++g_failures;
  }
}

#define EXPECT(cond) Expect((cond), #cond, __LINE__)

View EmptyRoot() {
  return Text("test");
}

} // namespace

int main() {
  // 1. URI normalization & scheme/extension extraction.
  EXPECT(VfsRegistry::NormalizeUri("FILE:///tmp//a///b.cpp/") == "file:///tmp/a/b.cpp");
  EXPECT(VfsRegistry::NormalizeUri("file:///c:/Users/Dev/main.cpp") == "file:///C:/Users/Dev/main.cpp");
  EXPECT(VfsRegistry::ExtractScheme("memory:///drafts/1/Untitled.md") == "memory");
  EXPECT(VfsRegistry::ExtractExtension("CMakeLists.txt") == "txt");
  EXPECT(VfsRegistry::ExtractExtension("/src/main.CPP") == "cpp");
  EXPECT(DocumentManager::DetectLanguageId("CMakeLists.txt") == "cmake");
  EXPECT(DocumentManager::DetectLanguageId("README.md") == "markdown");
  EXPECT(DocumentManager::DetectLanguageId("engine.cpp") == "cpp");
  EXPECT(DocumentManager::DetectLineEnding("a\r\nb\r\n") == LineEnding::Crlf);
  EXPECT(DocumentManager::DetectLineEnding("a\nb\n") == LineEnding::Lf);

  // 2. DocumentEventBus RAII subscription, unsubscribe-during-dispatch, and reentrancy guard.
  {
    DocumentEventBus bus;
    int seen_a = 0;
    int seen_b = 0;
    DocumentEventBus::Subscription sub_a;
    sub_a = bus.Subscribe([&](const DocumentEvent&) {
      ++seen_a;
      // Safe unsubscribe during dispatch.
      sub_a.Reset();
    });
    auto sub_b = bus.Subscribe([&](const DocumentEvent&) { ++seen_b; });
    EXPECT(bus.SubscriberCount() == 2);

    DocumentEvent ev{.kind = DocumentEventKind::DidChange, .uri = "memory:///a", .version = 2};
    EXPECT(bus.Publish(ev));
    EXPECT(seen_a == 1);
    EXPECT(seen_b == 1);
    EXPECT(bus.SubscriberCount() == 1);

    EXPECT(bus.Publish(ev));
    EXPECT(seen_a == 1);
    EXPECT(seen_b == 2);

    // Reentrancy guard prevents infinite loops.
    int depth_hits = 0;
    auto sub_reenter = bus.Subscribe([&](const DocumentEvent& e) {
      ++depth_hits;
      (void)bus.Publish(e);
    });
    EXPECT(bus.Publish(ev));
    EXPECT(depth_hits == 8);
  }

  // 3. CommandContext `when` expression evaluator.
  {
    CommandContext ctx;
    ctx.Set("hasWorkspace", true);
    ctx.Set("isWeb", false);
    ctx.Set("lang", std::string("cpp"));
    EXPECT(ctx.EvaluateWhen(""));
    EXPECT(ctx.EvaluateWhen("hasWorkspace && !isWeb"));
    EXPECT(!ctx.EvaluateWhen("hasWorkspace && isWeb"));
    EXPECT(ctx.EvaluateWhen("lang == 'cpp' || isWeb"));
    EXPECT(ctx.EvaluateWhen("lang != 'rust' && (hasWorkspace || isWeb)"));
  }

  // 4. DAP Content-Length incremental framer across split chunks.
  {
    const std::string payload = R"({"seq":1,"type":"request","command":"initialize"})";
    const Bytes frame = dap::DapFramer::EncodeFrame(payload);
    dap::DapFramer framer;
    const std::size_t split = 10;
    framer.Feed(std::span<const std::byte>(frame.data(), split));
    auto partial = framer.TryExtractMessage();
    EXPECT(partial.Succeeded() && !partial->has_value());
    framer.Feed(std::span<const std::byte>(frame.data() + split, frame.size() - split));
    auto full = framer.TryExtractMessage();
    EXPECT(full.Succeeded() && full->has_value() && *full.Value() == payload);
  }

  // 5. PathIndex fuzzy ranking.
  {
    PathIndex index;
    index.ReplaceAll({
        {.uri = "file:///repo/src/core/vfs_registry.cpp",
         .relative_path = "src/core/vfs_registry.cpp",
         .file_name = "vfs_registry.cpp"},
        {.uri = "file:///repo/include/huxerui/ide/vfs.h",
         .relative_path = "include/huxerui/ide/vfs.h",
         .file_name = "vfs.h"},
        {.uri = "file:///repo/README.md", .relative_path = "README.md", .file_name = "README.md"},
    });
    const auto hits = index.Search("vfsr", 10);
    EXPECT(hits.size() == 1);
    EXPECT(hits.front().entry.file_name == "vfs_registry.cpp");
  }

  // 6. Async VFS, DocumentManager atomic save, Search, and StateStore inside a HuxerUI UiTest runtime.
  {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() / ("huxerui_ide_vfs_test_" + std::to_string(nonce));
    std::filesystem::create_directories(temp_dir);

    bool async_done = false;
    bool async_ok = false;

    const Application app{
        EmptyRoot,
        AppOptions{
            .application_hooks = {[&](ApplicationContext&) {
              auto scope = UseApplicationTaskScope();
              scope.Launch([&, temp_dir]() -> Task<void> {
                auto vfs = std::make_shared<VfsRegistry>();

                // Memory VFS round-trip.
                auto mem_file = vfs->Memory()->PutFile("notes/todo.md", "# Todo\n");
                auto mem_text = co_await mem_file->ReadTextAsync();
                EXPECT(mem_text.Succeeded() && mem_text.Value() == "# Todo\n");

                // Local VFS + DocumentManager atomic save round-trip.
                auto dir_vf = vfs->FromLocalFile(File(temp_dir.string()), VirtualFileKind::Directory);
                auto created = co_await dir_vf->CreateChildFileAsync("sample.cpp");
                EXPECT(created.Succeeded());
                if (created.Succeeded()) {
                  auto created_vf = created.Value();
                  EXPECT((co_await created_vf->WriteTextAsync("int value = 1;\n")).Succeeded());

                  DocumentManager docs(vfs, LargeFilePolicy{.max_bytes = 1024, .max_lines = 100});
                  auto opened = co_await docs.OpenFileAsync(created_vf);
                  EXPECT(opened.Succeeded());
                  if (opened.Succeeded()) {
                    auto doc = opened.Value();
                    EXPECT(!doc->IsDirty());
                    EXPECT(doc->language_id == "cpp");
                    EXPECT(docs.UpdateDocumentText(doc->uri, "int value = 42;\n"));
                    EXPECT(doc->IsDirty());
                    EXPECT((co_await docs.SaveAsync(doc->uri)).Succeeded());
                    EXPECT(!doc->IsDirty());

                    auto reread = co_await created_vf->ReadTextAsync();
                    EXPECT(reread.Succeeded() && reread.Value() == "int value = 42;\n");
                  }

                  // TextSearchService verification.
                  PathIndex idx;
                  auto count = co_await idx.IndexDirectoryAsync(dir_vf);
                  EXPECT(count.Succeeded() && count.Value() == 1);
                  TextSearchService search(vfs);
                  auto found = co_await search.SearchFilesAsync(
                      {{.uri = created_vf->GetUri(), .relative_path = "sample.cpp", .file_name = "sample.cpp"}},
                      TextSearchQuery{.pattern = "value", .whole_word = true}
                  );
                  EXPECT(found.Succeeded() && found->size() == 1 && found->front().matches.size() == 1);
                }

                // FileStateStore round-trip.
                auto store = CreateFileStateStore(File(temp_dir.string()).Child("state.json"));
                EXPECT((co_await store->InitializeAsync()).Succeeded());
                EXPECT((co_await store->SetPreferenceAsync("theme", "dark")).Succeeded());
                WorkspaceSessionRecord sess;
                sess.workspace_uri = dir_vf->GetUri();
                sess.active_tab_uri = "file:///tmp/a.cpp";
                sess.layout.left_visible = true;
                sess.layout.active_left_panel = "ide.explorer";
                EXPECT((co_await store->SaveSessionAsync(sess)).Succeeded());

                auto store2 = CreateFileStateStore(File(temp_dir.string()).Child("state.json"));
                auto loaded_pref = co_await store2->GetPreferenceAsync("theme");
                EXPECT(loaded_pref.Succeeded() && loaded_pref->has_value() && *loaded_pref.Value() == "dark");
                auto loaded_sess = co_await store2->LoadSessionAsync(dir_vf->GetUri());
                EXPECT(loaded_sess.Succeeded() && loaded_sess->has_value() &&
                       loaded_sess.Value()->active_tab_uri == "file:///tmp/a.cpp" &&
                       loaded_sess.Value()->layout.left_visible);

                async_ok = true;
                async_done = true;
              });
            }},
        },
    };

    testing::UiTest ui(app, {.viewport = {800.0F, 600.0F}});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    while (!async_done && std::chrono::steady_clock::now() < deadline) {
      ui.Pump(std::chrono::milliseconds{16});
      if (!async_done) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
      }
    }
    EXPECT(async_done && async_ok);

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_vfs_and_bus\n";
    return 1;
  }
  std::cout << "test_vfs_and_bus PASSED\n";
  return 0;
}
