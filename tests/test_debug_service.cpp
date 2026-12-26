#include <huxerui/huxerui.h>
#include <huxerui/ide.h>
#include <huxerui/testing/ui_test.h>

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

bool WaitForCondition(testing::UiTest& ui, const std::function<bool()>& pred, int max_iters = 200) {
  for (int i = 0; i < max_iters; ++i) {
    ui.Pump();
    if (pred()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return pred();
}

std::string MockDapPythonScript(const std::string& source_path) {
  std::string escaped_path;
  for (char c : source_path) {
    if (c == '\\') {
      escaped_path += "\\\\";
    } else if (c == '"') {
      escaped_path += "\\\"";
    } else {
      escaped_path.push_back(c);
    }
  }
  return std::string(R"PY(
import json
import sys

SRC_PATH = ")PY") + escaped_path + R"PY("
seq_counter = 1
current_line = 3
pending_launch = None
bp_calls = 0

def send(obj):
    global seq_counter
    obj["seq"] = seq_counter
    seq_counter += 1
    body = json.dumps(obj).encode("utf-8")
    header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
    sys.stdout.buffer.write(header + body)
    sys.stdout.buffer.flush()

def respond(req, success=True, body=None, message=None):
    msg = {
        "type": "response",
        "request_seq": req["seq"],
        "command": req["command"],
        "success": success,
    }
    if body is not None:
        msg["body"] = body
    if message is not None:
        msg["message"] = message
    send(msg)

def emit_event(name, body=None):
    msg = {"type": "event", "event": name}
    if body is not None:
        msg["body"] = body
    send(msg)

def read_message():
    headers = {}
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        s = line.decode("ascii", errors="ignore").strip()
        if s == "":
            break
        if ":" in s:
            k, v = s.split(":", 1)
            headers[k.strip().lower()] = v.strip()
    length = int(headers.get("content-length", "0"))
    if length <= 0:
        return None
    data = sys.stdin.buffer.read(length)
    if len(data) < length:
        return None
    return json.loads(data.decode("utf-8"))

while True:
    req = read_message()
    if req is None:
        break
    if req.get("type") != "request":
        continue
    cmd = req.get("command")
    args = req.get("arguments") or {}

    if cmd == "initialize":
        respond(req, True, {
            "supportsConfigurationDoneRequest": True,
            "supportsConditionalBreakpoints": True,
            "supportsHitConditionalBreakpoints": True,
            "supportsLogPoints": True,
        })
    elif cmd == "launch":
        # Mirror lldb-dap ordering: emit initialized first, defer launch response until configurationDone.
        pending_launch = req
        emit_event("initialized")
    elif cmd == "setBreakpoints":
        bp_calls += 1
        bps = []
        for idx, b in enumerate(args.get("breakpoints", [])):
            ln = int(b.get("line", 1))
            bps.append({
                "id": idx + 1,
                "verified": True,
                "line": ln,
                "source": {"path": SRC_PATH, "name": "main.cpp"},
            })
        respond(req, True, {"breakpoints": bps})
    elif cmd == "configurationDone":
        respond(req, True, {})
        if pending_launch is not None:
            respond(pending_launch, True, {})
            pending_launch = None
        emit_event("output", {
            "category": "stdout",
            "output": "Mock target started\n",
            "source": {"path": SRC_PATH, "name": "main.cpp"},
            "line": 2,
        })
        emit_event("stopped", {
            "reason": "breakpoint",
            "description": "Paused on breakpoint",
            "threadId": 1,
            "allThreadsStopped": True,
        })
    elif cmd == "threads":
        respond(req, True, {
            "threads": [
                {"id": 1, "name": "Main Thread"},
                {"id": 2, "name": "Worker Thread"},
            ]
        })
    elif cmd == "stackTrace":
        tid = int(args.get("threadId", 1))
        if tid == 2:
            respond(req, True, {
                "stackFrames": [
                    {
                        "id": 201,
                        "name": "worker_loop()",
                        "source": {"path": SRC_PATH, "name": "main.cpp"},
                        "line": 6,
                        "column": 1,
                    }
                ]
            })
        else:
            respond(req, True, {
                "stackFrames": [
                    {
                        "id": 101,
                        "name": "compute(int)",
                        "source": {"path": SRC_PATH, "name": "main.cpp"},
                        "line": current_line,
                        "column": 1,
                    },
                    {
                        "id": 102,
                        "name": "main()",
                        "source": {"path": SRC_PATH, "name": "main.cpp"},
                        "line": 7,
                        "column": 1,
                    },
                ]
            })
    elif cmd == "scopes":
        fid = int(args.get("frameId", 101))
        if fid == 102:
            respond(req, True, {
                "scopes": [{"name": "Locals", "variablesReference": 3000, "expensive": False}]
            })
        else:
            respond(req, True, {
                "scopes": [
                    {"name": "Locals", "variablesReference": 1000, "expensive": False},
                    {"name": "Registers", "variablesReference": 1001, "expensive": True},
                ]
            })
    elif cmd == "variables":
        ref = int(args.get("variablesReference", 0))
        if ref == 1000:
            respond(req, True, {
                "variables": [
                    {"name": "count", "value": "42", "type": "int", "evaluateName": "count", "variablesReference": 0},
                    {"name": "state", "value": "{x=10, y=20}", "type": "Point", "evaluateName": "state", "variablesReference": 2000},
                ]
            })
        elif ref == 2000:
            respond(req, True, {
                "variables": [
                    {"name": "x", "value": "10", "type": "int", "evaluateName": "state.x", "variablesReference": 0},
                    {"name": "y", "value": "20", "type": "int", "evaluateName": "state.y", "variablesReference": 0},
                ]
            })
        elif ref == 3000:
            respond(req, True, {
                "variables": [
                    {"name": "argc", "value": "1", "type": "int", "evaluateName": "argc", "variablesReference": 0},
                ]
            })
        else:
            respond(req, True, {"variables": []})
    elif cmd == "evaluate":
        expr = str(args.get("expression", "")).strip()
        if expr == "count + 1":
            respond(req, True, {"result": "43", "type": "int", "variablesReference": 0})
        elif expr == "count":
            respond(req, True, {"result": "42", "type": "int", "variablesReference": 0})
        elif expr == "crash_adapter":
            sys.exit(2)
        else:
            respond(req, False, None, f"Unknown symbol '{expr}'")
    elif cmd == "next":
        current_line += 1
        respond(req, True, {})
        emit_event("continued", {"threadId": 1, "allThreadsContinued": True})
        emit_event("stopped", {"reason": "step", "threadId": 1, "allThreadsStopped": True})
    elif cmd == "stepIn":
        current_line += 1
        respond(req, True, {})
        emit_event("stopped", {"reason": "step", "threadId": 1, "allThreadsStopped": True})
    elif cmd == "stepOut":
        current_line = 7
        respond(req, True, {})
        emit_event("stopped", {"reason": "step", "threadId": 1, "allThreadsStopped": True})
    elif cmd == "continue":
        respond(req, True, {"allThreadsContinued": True})
        emit_event("continued", {"threadId": 1, "allThreadsContinued": True})
    elif cmd == "pause":
        respond(req, True, {})
        emit_event("stopped", {"reason": "pause", "threadId": 1, "allThreadsStopped": True})
    elif cmd == "disconnect":
        respond(req, True, {})
        emit_event("terminated")
        break
    else:
        respond(req, False, None, f"Unsupported command {cmd}")
)PY";
}

class MockDebugProvider final : public sdk::DebugProvider {
public:
  MockDebugProvider(std::string python_exe, std::string script_path)
      : python_exe_(std::move(python_exe)), script_path_(std::move(script_path)) {}

  Task<std::optional<sdk::DapLaunchSpec>> ResolveLaunchSpecAsync(
      std::string adapter_id,
      std::string,
      std::optional<std::string>
  ) override {
    ++resolve_count;
    if (adapter_id != "mock-dap") {
      co_return std::nullopt;
    }
    co_return sdk::DapLaunchSpec{
        .adapter_id = "mock-dap",
        .adapter_executable = python_exe_,
        .adapter_arguments = {"-u", script_path_},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json = {},
    };
  }

  Task<std::vector<std::string>> ListAdaptersAsync() override {
    co_return std::vector<std::string>{"mock-dap"};
  }

  std::atomic<int> resolve_count{0};

private:
  std::string python_exe_;
  std::string script_path_;
};

class MockDebugProjectSystem final : public sdk::ProjectSystem {
public:
  Task<sdk::ProjectProbeResult> ProbeAsync(std::string directory_uri) override {
    co_return sdk::ProjectProbeResult{
        .detected = true,
        .project_name = "DemoApp",
        .confidence = 90,
        .marker_uris = {directory_uri + "/CMakeLists.txt"},
    };
  }

  Task<ProjectSnapshot> SyncAsync(
      std::string directory_uri,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    ProjectSnapshot snap;
    snap.system_id = "mock-build";
    snap.root_uri = VfsRegistry::NormalizeUri(directory_uri);
    snap.name = "DemoApp";
    snap.variants = {sdk::BuildVariant{.id = "debug", .name = "Debug", .target_platform = "macos"}};
    snap.active_variant_id = "debug";
    snap.tasks = {sdk::ProjectTask{.id = "build:demo", .name = "Build DemoApp", .category = "build"}};
    snap.run_configs = {sdk::RunConfig{
        .id = "run:demo",
        .name = "DemoApp",
        .build_task_id = "build:demo",
        .kind = "app",
        .supports_debug = true,
    }};
    co_return snap;
  }

  Task<sdk::Subscription<>> SubscribeEventsAsync(std::string, std::shared_ptr<sdk::ProjectEventSink>) override {
    co_return sdk::Subscription<>{};
  }

  Task<std::int32_t> RunTaskAsync(
      std::string,
      std::string,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink> output
  ) override {
    ++build_count;
    if (output) {
      co_await output->OnOutputAsync("Built DemoApp successfully\n", false);
    }
    co_return 0;
  }

  Task<std::int32_t> RunConfigurationAsync(
      std::string,
      std::string,
      std::optional<std::string>,
      std::shared_ptr<sdk::OutputSink>
  ) override {
    co_return 0;
  }

  Task<std::vector<sdk::TargetDevice>> ListDevicesAsync(std::string) override {
    co_return std::vector<sdk::TargetDevice>{
        sdk::TargetDevice{.id = "host:desktop", .name = "This Host", .platform = "desktop", .online = true},
    };
  }

  Task<std::optional<sdk::DapLaunchSpec>> PrepareDebugAsync(
      std::string,
      std::string,
      std::optional<std::string>
  ) override {
    ++prepare_debug_count;
    co_return sdk::DapLaunchSpec{
        .adapter_id = "mock-dap",
        .adapter_executable = {},
        .adapter_arguments = {},
        .remote_endpoint = std::nullopt,
        .launch_arguments_json = R"({"program":"/tmp/demo","cwd":"/tmp"})",
    };
  }

  std::atomic<int> build_count{0};
  std::atomic<int> prepare_debug_count{0};
};

View DebugTestHostApp() {
  return IdeWorkbench();
}

testing::UiTestOptions MakeUiTestOpts(Size viewport = {1280.0F, 820.0F}) {
  testing::UiTestOptions opts{.viewport = viewport};
#if defined(HUXERUI_IDE_TEST_BUILTIN_RESOURCES)
  const std::filesystem::path builtin_res_dir(HUXERUI_IDE_TEST_BUILTIN_RESOURCES);
  if (std::filesystem::is_directory(builtin_res_dir)) {
    opts.resource_provider = std::make_shared<DirectoryPlatformResources>(builtin_res_dir);
  }
#endif
  return opts;
}

void TestBreakpointsLineShiftAndPersistence(const std::filesystem::path& temp_root) {
  std::cout << "[test] Breakpoints CRUD, line shifting, and persistence...\n";

  const std::filesystem::path ws_dir = temp_root / "bp_ws";
  const std::filesystem::path storage_dir = temp_root / "bp_storage";
  const std::filesystem::path file_path = ws_dir / "main.cpp";
  WriteTextFile(file_path, "int a = 1;\nint b = 2;\nint c = 3;\nint d = 4;\nint e = 5;\n");

  const std::string file_uri = VfsRegistry::LocalPathToUri(file_path.string());

  {
    std::shared_ptr<IdeRuntime> runtime;
    std::optional<TaskScope> app_scope;
    const Application app{
        DebugTestHostApp,
        AppOptions{
            .application_hooks = {
                Install({
                    .app_name = "TestIDE",
                    .builtin_features = IdeBuiltinFeatures::None(),
                    .storage_directory_override = File(storage_dir.string()),
                    .modules = {[&](IdeRuntime& rt) { runtime = rt.shared_from_this(); }},
                }),
                [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
            },
            .window_hooks = {InstallWindow()},
        },
    };
    testing::UiTest ui(app, MakeUiTestOpts({1200.0F, 760.0F}));
    ui.Pump();
    EXPECT(runtime != nullptr && app_scope.has_value());

    std::atomic<bool> ws_ready{false};
    app_scope->Launch([runtime, ws_dir, &ws_ready]() -> Task<void> {
      (void)co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
      ws_ready.store(true);
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_ready.load(); }));

    EXPECT(runtime->Debug()->ToggleBreakpoint(file_uri, 2));
    EXPECT(runtime->Debug()->ToggleBreakpoint(file_uri, 4));
    auto bps = runtime->Debug()->BreakpointsForUri(file_uri);
    EXPECT(bps.size() == 2);
    EXPECT(bps[0].line == 2);
    EXPECT(bps[1].line == 4);

    // Update condition and logpoint on first breakpoint.
    EXPECT(runtime->Debug()->SetBreakpointCondition(bps[0].id, "b > 1", "2", ""));
    EXPECT(runtime->Debug()->SetBreakpointEnabled(bps[1].id, false));

    // Simulate inserting 2 lines at line 1 via DocumentEventBus -> lines 2 and 4 shift to 4 and 6.
    DocumentEvent edit_evt;
    edit_evt.kind = DocumentEventKind::DidChange;
    edit_evt.uri = file_uri;
    edit_evt.changes.push_back(DocumentChange{
        .range = ide::TextRange{ide::TextPosition{1, 0}, ide::TextPosition{1, 0}},
        .text = "// line 1\n// line 2\n",
    });
    runtime->Debug()->HandleDocumentEvent(edit_evt);

    bps = runtime->Debug()->BreakpointsForUri(file_uri);
    EXPECT(bps.size() == 2);
    EXPECT(bps[0].line == 4);
    EXPECT(bps[0].condition == "b > 1");
    EXPECT(bps[0].hit_condition == "2");
    EXPECT(bps[1].line == 6);
    EXPECT(!bps[1].enabled);

    const std::uint64_t watch_id = runtime->Debug()->AddWatch("count + 1");
    EXPECT(watch_id != 0);

    // Give async preference persistence a few event loop pumps to flush to IdeStateStore.
    for (int i = 0; i < 20; ++i) {
      ui.Pump();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

  // Recreate runtime on same storage_dir & workspace -> verify breakpoints & watches restored.
  {
    std::shared_ptr<IdeRuntime> runtime;
    std::optional<TaskScope> app_scope;
    const Application app{
        DebugTestHostApp,
        AppOptions{
            .application_hooks = {
                Install({
                    .app_name = "TestIDE",
                    .builtin_features = IdeBuiltinFeatures::None(),
                    .storage_directory_override = File(storage_dir.string()),
                    .modules = {[&](IdeRuntime& rt) { runtime = rt.shared_from_this(); }},
                }),
                [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
            },
            .window_hooks = {InstallWindow()},
        },
    };
    testing::UiTest ui(app, MakeUiTestOpts({1200.0F, 760.0F}));
    ui.Pump();
    EXPECT(runtime != nullptr && app_scope.has_value());

    std::atomic<bool> ws_ready{false};
    app_scope->Launch([runtime, ws_dir, &ws_ready]() -> Task<void> {
      (void)co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
      ws_ready.store(true);
    });
    EXPECT(WaitForCondition(ui, [&] { return ws_ready.load(); }));

    auto restored = runtime->Debug()->BreakpointsForUri(file_uri);
    EXPECT(restored.size() == 2);
    if (restored.size() == 2) {
      EXPECT(restored[0].line == 4);
      EXPECT(restored[0].condition == "b > 1");
      EXPECT(restored[0].hit_condition == "2");
      EXPECT(restored[1].line == 6);
      EXPECT(!restored[1].enabled);
    }
    const auto snap = runtime->Debug()->Snapshot();
    EXPECT(snap.watches.size() == 1);
    if (snap.watches.size() == 1) {
      EXPECT(snap.watches[0].expression == "count + 1");
    }
  }
}

void TestEndToEndMockDapAndWorkbenchUi(const std::filesystem::path& temp_root) {
  auto python_exe = FindExecutableOnPath("python3");
  if (!python_exe) {
    std::cout << "[test] python3 not found on PATH; skipping stdio mock DAP test.\n";
    return;
  }

  std::cout << "[test] End-to-end stdio mock DAP lifecycle, stepping, variables, watches, console, and UI...\n";

  const std::filesystem::path ws_dir = temp_root / "dap_ws";
  const std::filesystem::path storage_dir = temp_root / "dap_storage";
  const std::filesystem::path src_path = ws_dir / "main.cpp";
  const std::filesystem::path script_path = temp_root / "mock_dap.py";

  WriteTextFile(ws_dir / "CMakeLists.txt", "cmake_minimum_required(VERSION 3.20)\nproject(DemoApp)\n");
  WriteTextFile(
      src_path,
      "int compute(int x) {\n"
      "  int count = x * 2;\n"
      "  int next = count + 1;\n"
      "  return next;\n"
      "}\n"
      "int worker_loop() { return 0; }\n"
      "int main() { return compute(21); }\n"
  );
  WriteTextFile(script_path, MockDapPythonScript(src_path.string()));

  const std::string src_uri = VfsRegistry::LocalPathToUri(src_path.string());

  auto mock_project = std::make_shared<MockDebugProjectSystem>();
  auto mock_provider = std::make_shared<MockDebugProvider>(*python_exe, script_path.string());

  std::shared_ptr<IdeRuntime> runtime;
  std::optional<TaskScope> app_scope;
  const Application app{
      DebugTestHostApp,
      AppOptions{
          .application_hooks = {
              Install({
                  .app_name = "TestIDE",
                  .builtin_features = IdeBuiltinFeatures::All(),
                  .storage_directory_override = File(storage_dir.string()),
                  .modules = {[&](IdeRuntime& rt) {
                    runtime = rt.shared_from_this();
                    rt.Projects()->RegisterSystem(
                        ProjectSystemDescriptor{.system_id = "mock-build", .display_name = "MockBuild", .priority = 90},
                        mock_project
                    );
                    rt.Debug()->RegisterProvider(
                        DebugProviderDescriptor{
                            .provider_id = "test.mock-dap",
                            .display_name = "Mock DAP",
                            .adapter_ids = {"mock-dap"},
                            .priority = 100,
                        },
                        mock_provider
                    );
                  }},
              }),
              [&](ApplicationContext&) { app_scope = UseApplicationTaskScope(); },
          },
          .window_hooks = {InstallWindow()},
      },
  };

  std::atomic<int> nav_hits{0};
  std::uint32_t last_nav_line = 999;

  testing::UiTest ui(app, MakeUiTestOpts({1280.0F, 820.0F}));
  ui.Pump();
  EXPECT(runtime != nullptr && app_scope.has_value());

  runtime->Debug()->SetSourceNavigator(
      [runtime, &nav_hits, &last_nav_line, app_scope](std::string uri, ide::TextPosition pos) {
        last_nav_line = pos.line;
        ++nav_hits;
        app_scope->Launch([runtime, uri = std::move(uri), pos]() -> Task<void> {
          (void)co_await runtime->OpenFileAtPositionAsync(uri, pos);
        });
      }
  );

  // Open workspace and confirm project detected & debuggable.
  std::atomic<bool> ws_opened{false};
  app_scope->Launch([runtime, ws_dir, &ws_opened]() -> Task<void> {
    (void)co_await runtime->OpenLocalDirectoryAsync(ws_dir.string());
    ws_opened.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] { return ws_opened.load(); }));
  EXPECT(runtime->Debug()->CanDebugActiveProject());

  // Set breakpoint on line 2 (0-based -> line 3 in DAP) and add watch expression.
  EXPECT(runtime->Debug()->ToggleBreakpoint(src_uri, 2));
  EXPECT(runtime->Debug()->AddWatch("count + 1") != 0);

  // Reveal Debug panel and launch via active project (tests build_before_launch + PrepareDebugAsync + DebugProvider).
  runtime->Workbench()->ShowPanel("ide.debug", false);
  ui.Pump();
  EXPECT(ui.Find(testing::UiSelector::Key("ide-debug-panel")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("titlebar-project-debug")).Exists());

  std::atomic<bool> launch_done{false};
  std::atomic<bool> launch_ok{false};
  app_scope->Launch([runtime, &launch_done, &launch_ok]() -> Task<void> {
    auto res = co_await runtime->Debug()->StartActiveProjectAsync();
    launch_ok.store(res.Succeeded());
    launch_done.store(true);
  });

  EXPECT(WaitForCondition(ui, [&] { return launch_done.load(); }));
  EXPECT(launch_ok.load());
  EXPECT(mock_project->build_count.load() == 1);
  EXPECT(mock_project->prepare_debug_count.load() == 1);
  EXPECT(mock_provider->resolve_count.load() == 1);

  // Wait until `stopped` event drives threads -> stackTrace -> scopes -> Locals -> Watch evaluation.
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Debug()->Snapshot();
    return s.status == DebugSessionStatus::Paused && !s.frames.empty() && !s.variables_by_ref.empty() &&
           !s.watches.empty() && s.watches.front().value == "43";
  }));

  auto snap = runtime->Debug()->Snapshot();
  EXPECT(snap.stop_reason == "breakpoint");
  EXPECT(snap.threads.size() == 2);
  EXPECT(snap.frames.size() == 2);
  EXPECT(snap.active_frame.has_value());
  EXPECT(snap.active_frame->line == 2);
  EXPECT(snap.scopes.size() == 2);
  EXPECT(snap.variables_by_ref.contains(1000));
  EXPECT(snap.variables_by_ref.at(1000).size() == 2);
  EXPECT(snap.watches.front().value == "43");
  EXPECT(snap.watches.front().type == "int");
  EXPECT(nav_hits.load() >= 1);
  EXPECT(last_nav_line == 2);

  // Verify breakpoint verification status was populated by setBreakpoints response.
  auto bps = runtime->Debug()->BreakpointsForUri(src_uri);
  EXPECT(bps.size() == 1 && bps[0].verified);

  // Verify Workbench UI suppresses the redundant editor debug bar while the docked Debug panel
  // is visible, and renders frame rows & variables tree with comfortable height.
  ui.PumpAndSettle();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-debug-session-bar")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-tab-debugger")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-tab-console")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-tab-breakpoints")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-variables-tree")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-frame-101")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-variables-tree")).One().bounds.height >= 70.0F);

  // Verify the fallback editor debug bar automatically appears when switching away from the Debug panel
  // or hiding the bottom dock, then hides again once Debug is shown.
  runtime->Workbench()->ShowPanel("ide.output", false);
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("editor-debug-session-bar")).Exists());
  runtime->Workbench()->HideZone(PanelZone::Bottom);
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("editor-debug-session-bar")).Exists());
  runtime->Workbench()->ShowPanel("ide.debug", false);
  ui.PumpAndSettle();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-debug-session-bar")).Exists());

  // Verify switching Debug panel sub-tabs between Console, Breakpoints, and Debugger.
  ui.Find(testing::UiSelector::Key("debug-tab-console")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("debug-console-list")).Exists());
  EXPECT(ui.Find(testing::UiSelector::Key("debug-console-list")).One().bounds.width >= 600.0F);

  ui.Find(testing::UiSelector::Key("debug-tab-breakpoints")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("debug-bp-row-" + std::to_string(bps.front().id))).Exists());

  ui.Find(testing::UiSelector::Key("debug-tab-debugger")).Tap();
  ui.PumpAndSettle();
  EXPECT(ui.Find(testing::UiSelector::Key("debug-variables-tree")).Exists());

  // Verify lazy expansion of structured variable `state` (variablesReference = 2000).
  std::atomic<bool> expand_done{false};
  std::vector<DebugVariable> expanded_children;
  app_scope->Launch([runtime, &expand_done, &expanded_children]() -> Task<void> {
    expanded_children = co_await runtime->Debug()->ExpandVariableAsync(2000);
    expand_done.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] { return expand_done.load(); }));
  EXPECT(expanded_children.size() == 2);
  EXPECT(expanded_children[0].name == "x" && expanded_children[0].value == "10");

  // Verify hover evaluation and Debug Console REPL evaluation.
  std::atomic<bool> hover_done{false};
  std::string hover_val;
  app_scope->Launch([runtime, &hover_done, &hover_val]() -> Task<void> {
    auto res = co_await runtime->Debug()->EvaluateAsync("count", "hover");
    if (res.Succeeded()) {
      hover_val = res.Value().value;
    }
    co_await runtime->Debug()->SubmitConsoleExpressionAsync("count + 1");
    hover_done.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] { return hover_done.load(); }));
  EXPECT(hover_val == "42");
  snap = runtime->Debug()->Snapshot();
  bool found_repl_result = false;
  bool found_stdout = false;
  for (const auto& entry : snap.console_entries) {
    if (entry.category == DebugConsoleCategory::Result && entry.text.find("43") != std::string::npos) {
      found_repl_result = true;
    }
    if (entry.category == DebugConsoleCategory::Stdout && entry.text.find("Mock target started") != std::string::npos) {
      found_stdout = true;
    }
  }
  EXPECT(found_repl_result);
  EXPECT(found_stdout);

  // Verify Step Over advances line from 2 (0-based) to 3 (0-based).
  std::atomic<bool> step_called{false};
  app_scope->Launch([runtime, &step_called]() -> Task<void> {
    (void)co_await runtime->Debug()->StepOverAsync();
    step_called.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] {
    const auto s = runtime->Debug()->Snapshot();
    return step_called.load() && s.status == DebugSessionStatus::Paused && s.active_frame && s.active_frame->line == 3;
  }));

  // Verify switching frame to main() (id=102) reloads frame locals (`argc = 1`).
  std::atomic<bool> frame_switched{false};
  app_scope->Launch([runtime, &frame_switched]() -> Task<void> {
    co_await runtime->Debug()->SelectFrameAsync(102);
    frame_switched.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] { return frame_switched.load(); }));
  snap = runtime->Debug()->Snapshot();
  EXPECT(snap.active_frame_id == 102);
  EXPECT(snap.variables_by_ref.contains(3000));

  // Verify live breakpoint addition while paused triggers setBreakpoints and verifies the new breakpoint.
  EXPECT(runtime->Debug()->ToggleBreakpoint(src_uri, 3));
  EXPECT(WaitForCondition(ui, [&] {
    auto cur = runtime->Debug()->BreakpointsForUri(src_uri);
    return cur.size() == 2 && cur[0].verified && cur[1].verified;
  }));

  // Verify Continue -> Running, then Pause -> Paused.
  std::atomic<bool> cont_ok{false};
  app_scope->Launch([runtime, &cont_ok]() -> Task<void> {
    auto r = co_await runtime->Debug()->ContinueAsync();
    cont_ok.store(r.Succeeded());
  });
  EXPECT(WaitForCondition(ui, [&] {
    return cont_ok.load() && runtime->Debug()->Snapshot().status == DebugSessionStatus::Running;
  }));

  std::atomic<bool> pause_ok{false};
  app_scope->Launch([runtime, &pause_ok]() -> Task<void> {
    auto r = co_await runtime->Debug()->PauseAsync();
    pause_ok.store(r.Succeeded());
  });
  EXPECT(WaitForCondition(ui, [&] {
    return pause_ok.load() && runtime->Debug()->Snapshot().status == DebugSessionStatus::Paused;
  }));

  // Verify unexpected adapter crash recovers gracefully back to Idle with an error logged.
  app_scope->Launch([runtime]() -> Task<void> {
    (void)co_await runtime->Debug()->EvaluateAsync("crash_adapter", "repl");
  });
  EXPECT(WaitForCondition(ui, [&] { return runtime->Debug()->Snapshot().status == DebugSessionStatus::Idle; }));
  snap = runtime->Debug()->Snapshot();
  EXPECT(!snap.last_error.empty());
  EXPECT(!snap.active_frame.has_value());

  // Restart cleanly and stop gracefully via StopAsync().
  std::atomic<bool> restarted{false};
  app_scope->Launch([runtime, &restarted]() -> Task<void> {
    auto r = co_await runtime->Debug()->RestartAsync();
    restarted.store(r.Succeeded());
  });
  EXPECT(WaitForCondition(ui, [&] {
    return restarted.load() && runtime->Debug()->Snapshot().status == DebugSessionStatus::Paused;
  }));

  std::atomic<bool> stopped{false};
  app_scope->Launch([runtime, &stopped]() -> Task<void> {
    co_await runtime->Debug()->StopAsync();
    stopped.store(true);
  });
  EXPECT(WaitForCondition(ui, [&] {
    return stopped.load() && runtime->Debug()->Snapshot().status == DebugSessionStatus::Idle;
  }));
  ui.Pump();
  EXPECT(!ui.Find(testing::UiSelector::Key("editor-debug-session-bar")).Exists());
}

} // namespace

int main() {
  const std::filesystem::path temp_root =
      std::filesystem::temp_directory_path() /
      ("huxerui_ide_debug_test_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::filesystem::create_directories(temp_root);

  TestBreakpointsLineShiftAndPersistence(temp_root);
  TestEndToEndMockDapAndWorkbenchUi(temp_root);

  std::error_code ec;
  std::filesystem::remove_all(temp_root, ec);

  if (g_failures > 0) {
    std::cerr << "ide_test_debug_service FAILED with " << g_failures << " failure(s).\n";
    return 1;
  }
  std::cout << "ide_test_debug_service PASSED.\n";
  return 0;
}
