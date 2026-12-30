#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/process.h>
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

bool RunGitSync(const std::filesystem::path& cwd, std::vector<std::string> args) {
  huxerui::process::ProcessOptions opts;
  opts.executable = "git";
  opts.arguments = std::move(args);
  opts.working_directory = cwd.string();
  opts.stdin_mode = huxerui::process::StdioMode::Null;
  opts.stdout_mode = huxerui::process::StdioMode::Pipe;
  opts.stderr_mode = huxerui::process::StdioMode::Pipe;
  opts.kill_on_destroy = true;
  auto spawned = huxerui::process::Process::Spawn(opts);
  if (!spawned.Succeeded()) {
    std::cerr << "[git spawn failed] " << spawned.Error().message << "\n";
    return false;
  }
  auto proc = std::move(spawned).Value();
  auto waited = proc.Wait(std::chrono::milliseconds{15000});
  if (!waited.Succeeded() || waited->exit_code != 0) {
    std::cerr << "[git command failed] exit=" << (waited.Succeeded() ? waited->exit_code : -1) << "\n";
    return false;
  }
  return true;
}

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_ticks = 250) {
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

void RunConflictParserUnitTests() {
  // Standard 2-way conflict (LF).
  {
    const std::string text =
        "header\n"
        "<<<<<<< HEAD\n"
        "local_a\n"
        "local_b\n"
        "=======\n"
        "remote_a\n"
        ">>>>>>> origin/main\n"
        "footer\n";
    const auto blocks = ide::detail::GitInternal::ParseConflictBlocks(text);
    EXPECT(blocks.size() == 1U);
    if (blocks.size() == 1U) {
      EXPECT(blocks[0].start_line == 1U);
      EXPECT(!blocks[0].has_base);
      EXPECT(blocks[0].separator_line == 4U);
      EXPECT(blocks[0].end_line == 6U);
      EXPECT(blocks[0].current_label == "HEAD");
      EXPECT(blocks[0].incoming_label == "origin/main");

      auto cur = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Current);
      EXPECT(cur.has_value());
      if (cur) {
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*cur}) ==
               "header\nlocal_a\nlocal_b\nfooter\n");
      }

      auto inc = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Incoming);
      EXPECT(inc.has_value());
      if (inc) {
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*inc}) == "header\nremote_a\nfooter\n");
      }

      auto both = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Both);
      EXPECT(both.has_value());
      if (both) {
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*both}) ==
               "header\nlocal_a\nlocal_b\nremote_a\nfooter\n");
      }
    }
  }

  // Diff3 conflict with base section (`|||||||`).
  {
    const std::string text =
        "<<<<<<< ours\n"
        "alpha\n"
        "||||||| base\n"
        "orig\n"
        "=======\n"
        "beta\n"
        ">>>>>>> theirs\n";
    const auto blocks = ide::detail::GitInternal::ParseConflictBlocks(text);
    EXPECT(blocks.size() == 1U);
    if (blocks.size() == 1U) {
      EXPECT(blocks[0].has_base);
      EXPECT(blocks[0].base_line == 2U);
      EXPECT(blocks[0].separator_line == 4U);
      EXPECT(blocks[0].end_line == 6U);

      auto cur = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Current);
      auto both = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Both);
      EXPECT(cur.has_value() && both.has_value());
      if (cur && both) {
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*cur}) == "alpha\n");
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*both}) == "alpha\nbeta\n");
      }
    }
  }

  // Empty current side + CRLF preservation.
  {
    const std::string text =
        "top\r\n"
        "<<<<<<< HEAD\r\n"
        "=======\r\n"
        "added_1\r\n"
        "added_2\r\n"
        ">>>>>>> feat\r\n"
        "bot\r\n";
    const auto blocks = ide::detail::GitInternal::ParseConflictBlocks(text);
    EXPECT(blocks.size() == 1U);
    if (blocks.size() == 1U) {
      auto cur = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Current);
      auto both = ide::detail::GitInternal::BuildConflictResolutionEdit(text, blocks[0], ide::detail::GitConflictChoice::Both);
      EXPECT(cur.has_value() && both.has_value());
      if (cur && both) {
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*cur}) == "top\r\nbot\r\n");
        EXPECT(ide::detail::RuntimeInternal::ApplyTextEditsToUtf8(text, {*both}) == "top\r\nadded_1\r\nadded_2\r\nbot\r\n");
      }
    }
  }

  // Multiple conflicts in one file.
  {
    const std::string text =
        "<<<<<<< A\n1\n=======\n2\n>>>>>>> B\n"
        "mid\n"
        "<<<<<<< A\n3\n=======\n4\n>>>>>>> B\n";
    const auto blocks = ide::detail::GitInternal::ParseConflictBlocks(text);
    EXPECT(blocks.size() == 2U);
    if (blocks.size() == 2U) {
      EXPECT(blocks[0].start_line == 0U && blocks[0].end_line == 4U);
      EXPECT(blocks[1].start_line == 6U && blocks[1].end_line == 10U);
    }
  }
}

void RunRemoteSyncBranchAndConflictUiTests() {
  if (!IdeGitService::IsSupported() || !huxerui::process::Process::IsSupported()) {
    return;
  }

  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / ("huxerui_ide_git_wf_" + std::to_string(nonce));
  const std::filesystem::path bare_origin = root / "origin.git";
  const std::filesystem::path repo_a = root / "repo_a";
  const std::filesystem::path repo_b = root / "repo_b";
  const std::filesystem::path app_data = root / "app_data";
  std::filesystem::create_directories(bare_origin);
  std::filesystem::create_directories(repo_a);
  std::filesystem::create_directories(app_data);

  EXPECT(RunGitSync(bare_origin, {"init", "--bare", "-b", "main"}));
  EXPECT(RunGitSync(repo_a, {"init", "-b", "main"}));
  EXPECT(RunGitSync(repo_a, {"config", "user.name", "Test User"}));
  EXPECT(RunGitSync(repo_a, {"config", "user.email", "test@example.com"}));
  EXPECT(RunGitSync(repo_a, {"remote", "add", "origin", bare_origin.string()}));
  WriteTextFile(repo_a / "conflict.txt", "line_base\n");
  EXPECT(RunGitSync(repo_a, {"add", "."}));
  EXPECT(RunGitSync(repo_a, {"commit", "-m", "initial commit"}));

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  IdeBuiltinFeatures features = IdeBuiltinFeatures::MinimalEditor();
  features.git = true;
  features.explorer = true;
  const Application app{
      []() -> View { return IdeWorkbench(); },
      AppOptions{
          .application_hooks = {
              Install(IdeOptions{
                  .app_name = "GitWorkflowTest",
                  .builtin_features = features,
                  .storage_directory_override = File(app_data.string()),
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

  EXPECT(runtime != nullptr);
  EXPECT(app_scope.has_value());
  if (!runtime || !app_scope) {
    std::filesystem::remove_all(root);
    return;
  }

  auto scope = app_scope;

  // 1. Open Repo A and verify Publish Branch (Push sets upstream + clears ahead).
  {
    std::atomic<bool> done{false};
    scope->Launch([&]() -> Task<void> {
      auto open_res = co_await runtime->OpenLocalDirectoryAsync(repo_a.string());
      EXPECT(open_res.Succeeded());
      const auto initial = runtime->Git()->Snapshot();
      EXPECT(initial.is_repository);
      EXPECT(initial.has_remote);
      EXPECT(initial.branch_name == "main");
      EXPECT(initial.upstream_name.empty());

      // Publish main to bare origin.
      auto pub = co_await runtime->Git()->PushAsync({}, true);
      EXPECT(pub.Succeeded());
      if (pub.Succeeded()) {
        EXPECT(pub->upstream_name == "origin/main");
        EXPECT(pub->ahead == 0U);
        EXPECT(pub->behind == 0U);
      }

      // Create a local branch, commit, push to origin, switch back, delete local, then checkout remote branch.
      auto created = co_await runtime->Git()->CreateBranchAsync("feat/topic", true);
      EXPECT(created.Succeeded());
      WriteTextFile(repo_a / "feature.txt", "feature content\n");
      EXPECT((co_await runtime->Git()->StageAllAsync()).Succeeded());
      EXPECT((co_await runtime->Git()->CommitAsync("add feature")).Succeeded());
      auto pub_feat = co_await runtime->Git()->PushAsync({}, true);
      EXPECT(pub_feat.Succeeded());
      if (pub_feat.Succeeded()) {
        EXPECT(pub_feat->upstream_name == "origin/feat/topic");
      }

      // Delete current branch must fail safely.
      EXPECT(!(co_await runtime->Git()->DeleteBranchAsync("feat/topic")).Succeeded());

      // Switch to main, delete local feat/topic, then checkout from origin/feat/topic.
      EXPECT((co_await runtime->Git()->SwitchBranchAsync("main")).Succeeded());
      EXPECT((co_await runtime->Git()->DeleteBranchAsync("feat/topic")).Succeeded());

      auto checked_out = co_await runtime->Git()->CheckoutRemoteBranchAsync("origin/feat/topic");
      EXPECT(checked_out.Succeeded());
      if (checked_out.Succeeded()) {
        EXPECT(checked_out->branch_name == "feat/topic");
        EXPECT(checked_out->upstream_name == "origin/feat/topic");
      }

      // Switch back to main and fast-forward merge feat/topic into main.
      EXPECT((co_await runtime->Git()->SwitchBranchAsync("main")).Succeeded());
      auto merged = co_await runtime->Git()->MergeBranchAsync("feat/topic");
      EXPECT(merged.Succeeded());
      if (merged.Succeeded()) {
        EXPECT(!merged->has_conflicts);
        EXPECT(merged->summary.ahead == 1U);
      }
      EXPECT((co_await runtime->Git()->PushAsync()).Succeeded());
      EXPECT(runtime->Git()->Snapshot().ahead == 0U);
      done.store(true);
    });
    EXPECT(WaitForCondition(ui, [&] { return done.load(); }));
  }

  // 2. Create divergent commit in Repo B and push to origin, plus conflicting local commit in Repo A.
  EXPECT(RunGitSync(root, {"clone", bare_origin.string(), repo_b.string()}));
  EXPECT(RunGitSync(repo_b, {"config", "user.name", "Remote User"}));
  EXPECT(RunGitSync(repo_b, {"config", "user.email", "remote@example.com"}));
  WriteTextFile(repo_b / "conflict.txt", "remote_line\n");
  EXPECT(RunGitSync(repo_b, {"add", "conflict.txt"}));
  EXPECT(RunGitSync(repo_b, {"commit", "-m", "remote edit"}));
  EXPECT(RunGitSync(repo_b, {"push", "origin", "main"}));

  WriteTextFile(repo_a / "conflict.txt", "local_line\n");

  // Fetch -> verify ahead=1, behind=1 -> FF-only rejects -> Merge pauses with conflict -> Abort restores -> Merge again.
  {
    std::atomic<bool> done{false};
    scope->Launch([&]() -> Task<void> {
      EXPECT((co_await runtime->Git()->StageFilesAsync({"conflict.txt"})).Succeeded());
      EXPECT((co_await runtime->Git()->CommitAsync("local edit")).Succeeded());

      auto fetched = co_await runtime->Git()->FetchAsync();
      EXPECT(fetched.Succeeded());
      if (fetched.Succeeded()) {
        EXPECT(fetched->ahead == 1U);
        EXPECT(fetched->behind == 1U);
      }

      auto ff_pull = co_await runtime->Git()->PullAsync(GitPullMode::FastForwardOnly);
      EXPECT(!ff_pull.Succeeded());

      auto merge_pull = co_await runtime->Git()->PullAsync(GitPullMode::Merge);
      EXPECT(merge_pull.Succeeded());
      if (merge_pull.Succeeded()) {
        EXPECT(merge_pull->has_conflicts);
        EXPECT(merge_pull->summary.active_operation == GitOperationKind::Merge);
        EXPECT(merge_pull->summary.conflict_count == 1U);
        EXPECT(merge_pull->summary.can_abort_operation);
      }

      // Abort must cleanly restore repo A back to local_line.
      auto aborted = co_await runtime->Git()->AbortOperationAsync();
      EXPECT(aborted.Succeeded());
      if (aborted.Succeeded()) {
        EXPECT(aborted->active_operation == GitOperationKind::None);
        EXPECT(aborted->conflict_count == 0U);
      }
      EXPECT(ReadTextFile(repo_a / "conflict.txt") == "local_line\n");

      // Re-trigger merge conflict for full UI resolution workflow!
      auto merge_again = co_await runtime->Git()->PullAsync(GitPullMode::Merge);
      EXPECT(merge_again.Succeeded() && merge_again->has_conflicts);
      EXPECT(ReadTextFile(repo_a / "conflict.txt").find("<<<<<<<") != std::string::npos);
      done.store(true);
    });
    EXPECT(WaitForCondition(ui, [&] { return done.load(); }));
  }

  // 3. UI verification: Status Bar badges + Git Panel Operation Banner & Conflicts + CodeEditor Conflict Bar!
  runtime->Workbench()->ShowPanel("ide.git", false);
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("status-git-sync")).Exists() &&
           ui.Find(testing::UiSelector::Key("status-git-conflicts")).Exists() &&
           ui.Find(testing::UiSelector::Key("git-operation-banner")).Exists() &&
           ui.Find(testing::UiSelector::Key("git-op-continue")).Exists() &&
           ui.Find(testing::UiSelector::Key("git-op-abort")).Exists() &&
           ui.Find(testing::UiSelector::Key("sec:conflicts")).Exists();
  }));

  // Open conflicted file in CodeEditor.
  {
    std::atomic<bool> opened{false};
    scope->Launch([&]() -> Task<void> {
      auto res = co_await runtime->Documents()->OpenUriAsync(LocalPathToUri((repo_a / "conflict.txt").string()));
      EXPECT(res.Succeeded());
      opened.store(true);
    });
    EXPECT(WaitForCondition(ui, [&] { return opened.load(); }));
  }

  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("editor-conflict-bar")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-conflict-accept-current")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-conflict-accept-incoming")).Exists() &&
           ui.Find(testing::UiSelector::Key("editor-conflict-accept-both")).Exists();
  }));

  // Click "Accept Both" -> conflict markers cleared -> bar switches to "Save & Mark Resolved".
  ui.Find(testing::UiSelector::Key("editor-conflict-accept-both")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    return ui.Find(testing::UiSelector::Key("editor-conflict-mark-resolved")).Exists();
  }));

  // Click "Save & Mark Resolved" -> Git conflict_count drops to 0 and Continue becomes ready.
  ui.Find(testing::UiSelector::Key("editor-conflict-mark-resolved")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto snap = runtime->Git()->Snapshot();
    return snap.conflict_count == 0U && snap.can_continue_operation;
  }));

  // Click "Continue" in the Git Panel Operation Banner -> finishes merge commit cleanly.
  ui.Find(testing::UiSelector::Key("git-op-continue")).Tap();
  EXPECT(WaitForCondition(ui, [&] {
    const auto snap = runtime->Git()->Snapshot();
    return snap.active_operation == GitOperationKind::None && snap.conflict_count == 0U && snap.ahead == 2U &&
           snap.behind == 0U;
  }));

  const std::string resolved_disk = ReadTextFile(repo_a / "conflict.txt");
  EXPECT(resolved_disk.find("local_line") != std::string::npos);
  EXPECT(resolved_disk.find("remote_line") != std::string::npos);
  EXPECT(resolved_disk.find("<<<<<<<") == std::string::npos);

  runtime->Git()->CloseRepository();
  ui.Pump(std::chrono::milliseconds(30));
  std::filesystem::remove_all(root);
}

} // namespace

int main() {
  RunConflictParserUnitTests();
  RunRemoteSyncBranchAndConflictUiTests();
  if (g_failures > 0) {
    std::cerr << g_failures << " assertion(s) failed\n";
    return 1;
  }
  return 0;
}
