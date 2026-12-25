#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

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

View EmptyRoot() {
  return Column {};
}

} // namespace

int main() {
  // 1. SyntaxRegistry alias & lookup behavior.
  {
    SyntaxRegistry syntaxes;
    syntaxes.RegisterGrammarJson("cpp", R"({"name":"cpp"})");
    syntaxes.RegisterGrammarJson("jsonc", R"({"name":"jsonc"})");
    EXPECT(syntaxes.GrammarJson("cpp").has_value());
    EXPECT(syntaxes.GrammarJson("c++").has_value());
    EXPECT(syntaxes.GrammarJson("HPP").has_value());
    EXPECT(syntaxes.GrammarJson("json").has_value());
    EXPECT(!syntaxes.GrammarJson("unknown_lang").has_value());
    EXPECT(syntaxes.RegisteredLanguages().size() == 2);
  }

  // 2. Async M1 services inside HuxerUI runtime: SQLite StateStore, Git + git:// VFS, LargeFilePolicy atomic save.
  {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path temp_dir =
        std::filesystem::temp_directory_path() / ("huxerui_ide_m1_test_" + std::to_string(nonce));
    std::filesystem::create_directories(temp_dir);

    bool done = false;
    bool ok = false;

    const Application app{
        EmptyRoot,
        AppOptions{
            .application_hooks = {[&](ApplicationContext&) {
              auto scope = UseApplicationTaskScope();
              scope.Launch([&, temp_dir]() -> Task<void> {
                // 2a. SQLite StateStore persistence round-trip.
                EXPECT(IsSqliteStateStoreAvailable());
                const File db_file = File(temp_dir.string()).Child("state.db");
                {
                  auto store = CreateSqliteStateStore(db_file);
                  EXPECT((co_await store->InitializeAsync()).Succeeded());
                  EXPECT((co_await store->SetPreferenceAsync("editor.fontSize", "15")).Succeeded());
                  EXPECT((co_await store->RecordRecentAsync(RecentEntry{
                              .uri = "file:///repo/main.cpp",
                              .display_name = "main.cpp",
                              .is_directory = false,
                              .last_opened_epoch_ms = 123456789,
                          }))
                             .Succeeded());
                  WorkspaceSessionRecord session;
                  session.workspace_uri = "file:///repo";
                  session.active_tab_uri = "file:///repo/main.cpp";
                  session.open_tabs.push_back(TabSessionEntry{
                      .uri = "file:///repo/main.cpp",
                      .cursor_line = 42,
                      .cursor_column = 7,
                      .scroll_y = 320.0F,
                      .pinned = true,
                  });
                  session.layout.left_visible = true;
                  session.layout.active_left_panel = "ide.explorer";
                  EXPECT((co_await store->SaveSessionAsync(session)).Succeeded());
                }
                {
                  auto store2 = CreateSqliteStateStore(db_file);
                  auto pref = co_await store2->GetPreferenceAsync("editor.fontSize");
                  EXPECT(pref.Succeeded() && pref->has_value() && *pref.Value() == "15");

                  auto recents = co_await store2->LoadRecentsAsync(10);
                  EXPECT(recents.Succeeded() && recents->size() == 1 && recents->front().display_name == "main.cpp");

                  auto loaded = co_await store2->LoadSessionAsync("file:///repo");
                  EXPECT(loaded.Succeeded() && loaded->has_value());
                  if (loaded.Succeeded() && loaded->has_value()) {
                    EXPECT(loaded.Value()->active_tab_uri == "file:///repo/main.cpp");
                    EXPECT(loaded.Value()->open_tabs.size() == 1);
                    EXPECT(loaded.Value()->open_tabs.front().cursor_line == 42);
                    EXPECT(loaded.Value()->open_tabs.front().pinned);
                    EXPECT(loaded.Value()->layout.left_visible);
                  }

                  // 2a-settings. Extensible categorized SettingsRegistry + plugin extension + store round-trip.
                  SettingsRegistry settings;
                  settings.Register(SettingDescriptor{
                      .id = "editor.fontSize",
                      .category = "Editor",
                      .subcategory = "Typography",
                      .title = "Font Size",
                      .kind = SettingKind::Float,
                      .default_value = 13.5,
                      .min_value = 9.0,
                      .max_value = 28.0,
                      .step = 0.5,
                  });
                  settings.Register(SettingDescriptor{
                      .id = "plugin.clice.inlayHints",
                      .category = "Extensions",
                      .subcategory = "Clice C++",
                      .title = "Inlay Hints",
                      .keywords = {"clang", "types"},
                      .kind = SettingKind::Bool,
                      .default_value = true,
                      .plugin_id = "clice",
                  });
                  bool notified = false;
                  auto sub = settings.Subscribe("editor.fontSize", [&](const std::string& id, const SettingValue& v) {
                    if (id == "editor.fontSize" && std::holds_alternative<double>(v) && std::get<double>(v) == 28.0) {
                      notified = true;
                    }
                  });
                  // Clamps out-of-range value to max_value (28.0).
                  EXPECT(settings.Set("editor.fontSize", 99.0));
                  EXPECT(notified);
                  EXPECT(settings.GetFloat("editor.fontSize") == 28.0);
                  EXPECT(settings.IsModified("editor.fontSize"));
                  EXPECT(settings.ModifiedCount() == 1);
                  EXPECT(settings.Categories().size() == 2);
                  EXPECT(settings.Search("clang", false).size() == 1);
                  EXPECT(settings.Search("", true).size() == 1);
                  EXPECT((co_await store2->SetPreferenceAsync("setting.plugin.clice.inlayHints", "false")).Succeeded());
                  settings.AttachStore(store2);
                  co_await settings.LoadFromStoreAsync();
                  EXPECT(!settings.GetBool("plugin.clice.inlayHints", true));
                  EXPECT(settings.ResetAll() == 2);
                  EXPECT(settings.ModifiedCount() == 0);
                  EXPECT(settings.UnregisterPlugin("clice") == 1);
                  EXPECT(settings.Categories().size() == 1);
                }

                // 2a-bis. DocumentManager tab lifecycle: Pin, LineEnding, Rename, CloseOthers/Right/Saved/All.
                auto vfs = std::make_shared<VfsRegistry>();
                {
                  DocumentManager tab_docs(vfs);
                  auto d1 = tab_docs.CreateDraft("one\n", "one.cpp", "cpp");
                  auto d2 = tab_docs.CreateDraft("two\n", "two.cpp", "cpp");
                  auto d3 = tab_docs.CreateDraft("three\n", "three.cpp", "cpp");
                  auto d4 = tab_docs.CreateDraft("four\n", "four.cpp", "cpp");
                  EXPECT(tab_docs.SetPinned(d1->uri, true));
                  EXPECT(tab_docs.Find(d1->uri)->is_pinned);
                  tab_docs.SetLineEnding(d2->uri, LineEnding::Crlf);
                  EXPECT(tab_docs.Find(d2->uri)->line_ending == LineEnding::Crlf);
                  EXPECT(tab_docs.Find(d2->uri)->IsDirty());

                  // CloseToRight of d2 closes d3 and d4 (neither is pinned).
                  EXPECT(tab_docs.CloseToRight(d2->uri) == 2);
                  EXPECT(tab_docs.OpenDocuments().size() == 2);

                  // CloseSaved closes clean d5 while keeping dirty d2 and pinned d1.
                  auto d5 = tab_docs.CreateDraft("five\n", "five.cpp", "cpp");
                  d5->saved_version = d5->version;
                  EXPECT(tab_docs.CloseSaved() == 1);
                  EXPECT(tab_docs.OpenDocuments().size() == 2);

                  // CloseOthers around d2 keeps pinned d1 and active d2.
                  auto d6 = tab_docs.CreateDraft("six\n", "six.cpp", "cpp");
                  EXPECT(tab_docs.CloseOthers(d2->uri) == 1);
                  EXPECT(tab_docs.Find(d1->uri) != nullptr);
                  EXPECT(tab_docs.Find(d6->uri) == nullptr);

                  // NotifyFileRenamed re-keys URI and display name.
                  const std::string old_u = d2->uri;
                  auto renamed_vf =
                      vfs->FromLocalFile(File((temp_dir / "renamed_two.cpp").string()), VirtualFileKind::File);
                  const std::string new_u = renamed_vf->GetUri();
                  EXPECT(tab_docs.NotifyFileRenamed(old_u, renamed_vf));
                  EXPECT(tab_docs.Find(old_u) == nullptr);
                  auto renamed_doc = tab_docs.Find(new_u);
                  EXPECT(renamed_doc != nullptr);
                  if (renamed_doc) {
                    EXPECT(renamed_doc->display_name == "renamed_two.cpp");
                  }

                  // CloseAll(false) keeps pinned d1; CloseAll(true) closes everything.
                  EXPECT(tab_docs.CloseAll(false) == 1);
                  EXPECT(tab_docs.OpenDocuments().size() == 1);
                  EXPECT(tab_docs.CloseAll(true) == 1);
                  EXPECT(tab_docs.OpenDocuments().empty());

                  // ReopenLastClosedAsync restores a closed persistent file tab.
                  const File reopen_file = File((temp_dir / "reopen_me.cpp").string());
                  EXPECT(co_await reopen_file.WriteStringAsync("int reopen = 1;\n"));
                  auto reopen_vf = vfs->FromLocalFile(reopen_file, VirtualFileKind::File);
                  auto opened_reopen = co_await tab_docs.OpenFileAsync(reopen_vf);
                  EXPECT(opened_reopen.Succeeded());
                  EXPECT(tab_docs.Close(opened_reopen.Value()->uri));
                  EXPECT(tab_docs.CanReopenClosedTab());
                  auto reopened = co_await tab_docs.ReopenLastClosedAsync();
                  EXPECT(reopened.Succeeded() && reopened.Value()->display_name == "reopen_me.cpp");
                }

                // 2a-ter. TextSearchService include/exclude globs & cross-file ReplaceInFilesAsync.
                {
                  const std::filesystem::path search_dir = temp_dir / "search_ws";
                  std::filesystem::create_directories(search_dir / "src");
                  std::filesystem::create_directories(search_dir / "docs");
                  EXPECT(co_await File((search_dir / "src" / "app.cpp").string())
                             .WriteStringAsync("int foo_token = 1;\nint bar = foo_token;\n"));
                  EXPECT(co_await File((search_dir / "docs" / "notes.md").string())
                             .WriteStringAsync("Mention foo_token in docs\n"));

                  std::vector<IndexedFileEntry> entries = {
                      IndexedFileEntry{
                          .uri = vfs->FromLocalFile(File((search_dir / "src" / "app.cpp").string()), VirtualFileKind::File)->GetUri(),
                          .relative_path = "src/app.cpp",
                          .file_name = "app.cpp",
                      },
                      IndexedFileEntry{
                          .uri = vfs->FromLocalFile(File((search_dir / "docs" / "notes.md").string()), VirtualFileKind::File)->GetUri(),
                          .relative_path = "docs/notes.md",
                          .file_name = "notes.md",
                      },
                  };

                  TextSearchService search(vfs);
                  TextSearchQuery q;
                  q.pattern = "foo_token";
                  q.include_glob = "*.cpp";
                  auto matches_cpp = co_await search.SearchFilesAsync(entries, q);
                  EXPECT(matches_cpp.Succeeded() && matches_cpp->size() == 1 &&
                         matches_cpp->front().matches.size() == 2);

                  TextSearchQuery q_excl;
                  q_excl.pattern = "foo_token";
                  q_excl.exclude_glob = "docs/*";
                  auto replaced = co_await search.ReplaceInFilesAsync(entries, q_excl, "baz_token");
                  EXPECT(replaced.Succeeded() && replaced->files_modified == 1 && replaced->replacements == 2);
                  auto cpp_after = co_await File((search_dir / "src" / "app.cpp").string()).ReadStringAsync();
                  auto md_after = co_await File((search_dir / "docs" / "notes.md").string()).ReadStringAsync();
                  EXPECT(cpp_after.Succeeded() && cpp_after.Value().find("baz_token") != std::string::npos);
                  EXPECT(md_after.Succeeded() && md_after.Value().find("foo_token") != std::string::npos);
                }

                // 2b. LargeFilePolicy + atomic save with text_override.
                const File large_file = File(temp_dir.string()).Child("big.log");
                const std::string big_payload(2048, 'A');
                EXPECT(co_await large_file.WriteStringAsync(big_payload));
                {
                  DocumentManager docs(vfs, LargeFilePolicy{.max_bytes = 512, .max_lines = 100});
                  auto vf = vfs->FromLocalFile(large_file, VirtualFileKind::File);
                  auto opened = co_await docs.OpenFileAsync(vf);
                  EXPECT(opened.Succeeded());
                  if (opened.Succeeded()) {
                    EXPECT(opened.Value()->is_large_file);
                    EXPECT(opened.Value()->text.empty()); // Large file does not duplicate buffer into std::string.
                    EXPECT((co_await docs.SaveAsync(opened.Value()->uri, std::string("UPDATED_LARGE"))).Succeeded());
                    auto reread = co_await large_file.ReadStringAsync();
                    EXPECT(reread.Succeeded() && reread.Value() == "UPDATED_LARGE");
                  }
                }

                // 2c. GitService + git:// VFS round-trip.
                if (IdeGitService::IsSupported()) {
                  const std::filesystem::path repo_dir = temp_dir / "git_repo";
                  std::filesystem::create_directories(repo_dir);
                  IdeGitService git(vfs);

                  auto init = co_await git.InitRepositoryAsync(File(repo_dir.string()));
                  EXPECT(init.Succeeded() && init->is_repository);
                  EXPECT(static_cast<std::string>(git.ObservableBranch()) == init->branch_name);

                  const File src_file = File(repo_dir.string()).Child("hello.cpp");
                  EXPECT(co_await src_file.WriteStringAsync("int main() { return 0; }\n"));

                  auto status1 = co_await git.RefreshStatusAsync();
                  EXPECT(status1.Succeeded() && status1->changes.size() == 1 && status1->changes.front().untracked);

                  EXPECT((co_await git.StageFilesAsync({"hello.cpp"})).Succeeded());
                  auto commit_sha = co_await git.CommitAsync("Initial commit");
                  EXPECT(commit_sha.Succeeded() && !commit_sha.Value().empty());

                  // Read committed blob via git://head/ VFS scheme!
                  auto git_vf = co_await vfs->ResolveAsync("git://head/hello.cpp");
                  EXPECT(git_vf.Succeeded());
                  if (git_vf.Succeeded()) {
                    auto blob_text = co_await git_vf.Value()->ReadTextAsync();
                    EXPECT(blob_text.Succeeded() && blob_text.Value() == "int main() { return 0; }\n");
                  }

                  // Modify working copy and verify unstaged change + HEAD baseline match.
                  EXPECT(co_await src_file.WriteStringAsync("int main() { return 1; }\n"));
                  auto status2 = co_await git.RefreshStatusAsync();
                  EXPECT(status2.Succeeded() && status2->changes.size() == 1 && status2->changes.front().unstaged);

                  auto head_text = co_await git.ReadHeadFileTextAsync("hello.cpp");
                  EXPECT(head_text.Succeeded() && head_text.Value() == "int main() { return 0; }\n");

                  // StageAll, UnstageAll, DiscardFiles, CreateBranch, SwitchBranch, Amend, Commits & Deltas.
                  EXPECT((co_await git.StageAllAsync()).Succeeded());
                  auto st_staged = co_await git.RefreshStatusAsync();
                  EXPECT(st_staged.Succeeded() && st_staged->changes.size() == 1 && st_staged->changes.front().staged);

                  EXPECT((co_await git.UnstageAllAsync()).Succeeded());
                  auto st_unstaged = co_await git.RefreshStatusAsync();
                  EXPECT(st_unstaged.Succeeded() && st_unstaged->changes.size() == 1 && st_unstaged->changes.front().unstaged);

                  EXPECT((co_await git.DiscardFilesAsync({"hello.cpp"})).Succeeded());
                  auto restored = co_await src_file.ReadStringAsync();
                  EXPECT(restored.Succeeded() && restored.Value() == "int main() { return 0; }\n");

                  // Create & switch branch, commit, amend, inspect history and commit file deltas.
                  EXPECT((co_await git.CreateBranchAsync("feature/polish", true)).Succeeded());
                  auto branches = co_await git.ListBranchesAsync();
                  EXPECT(branches.Succeeded() && branches->size() >= 2);
                  EXPECT(static_cast<std::string>(git.ObservableBranch()) == "feature/polish");

                  EXPECT(co_await src_file.WriteStringAsync("int main() { return 42; }\n"));
                  EXPECT((co_await git.StageAllAsync()).Succeeded());
                  auto c2 = co_await git.CommitAsync("Update return code");
                  EXPECT(c2.Succeeded() && !c2.Value().empty());

                  auto c2_amended = co_await git.CommitAsync("Update return code (amended)", true);
                  EXPECT(c2_amended.Succeeded() && !c2_amended.Value().empty());

                  auto commits = co_await git.RecentCommitsAsync(10);
                  EXPECT(commits.Succeeded() && commits->size() == 2);
                  EXPECT(commits->front().subject == "Update return code (amended)");

                  auto deltas = co_await git.CommitFilesAsync(commits->front().id);
                  EXPECT(deltas.Succeeded() && deltas->size() == 1 && deltas->front().path == "hello.cpp");

                  auto commit_blob = co_await git.ReadCommitFileTextAsync(commits->front().id, "hello.cpp");
                  EXPECT(commit_blob.Succeeded() && commit_blob.Value() == "int main() { return 42; }\n");

                  // Stash save + list + pop round-trip.
                  EXPECT(co_await src_file.WriteStringAsync("int main() { return 99; }\n"));
                  EXPECT((co_await git.SaveStashAsync("WIP test", false)).Succeeded());
                  auto stashes = co_await git.ListStashesAsync();
                  EXPECT(stashes.Succeeded() && stashes->size() == 1);
                  auto after_stash = co_await src_file.ReadStringAsync();
                  EXPECT(after_stash.Succeeded() && after_stash.Value() == "int main() { return 42; }\n");
                  EXPECT((co_await git.PopLatestStashAsync()).Succeeded());
                  auto after_pop = co_await src_file.ReadStringAsync();
                  EXPECT(after_pop.Succeeded() && after_pop.Value() == "int main() { return 99; }\n");
                }

                ok = true;
                done = true;
              });
            }},
        },
    };

    testing::UiTest ui(app, {.viewport = {800.0F, 600.0F}});
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{15};
    while (!done && std::chrono::steady_clock::now() < deadline) {
      ui.Pump(std::chrono::milliseconds{16});
      if (!done) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
      }
    }
    EXPECT(done && ok);

    std::error_code ec;
    std::filesystem::remove_all(temp_dir, ec);
  }

  if (g_failures > 0) {
    std::cerr << g_failures << " failure(s) in test_m1_services\n";
    return 1;
  }
  std::cout << "test_m1_services PASSED\n";
  return 0;
}
