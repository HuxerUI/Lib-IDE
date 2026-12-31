#pragma once
#ifndef HUXERUI_IDE_RECEIVERS_H
#define HUXERUI_IDE_RECEIVERS_H

/// @file
/// @brief Host-implemented receiver contracts shared across headless and UI plugin extensions.
///
/// Kept in a dedicated header separate from `<huxerui/ide/contracts.h>` and
/// `<huxerui/ide/ui_contracts.h>` to satisfy `Lib-PluginKit`'s codegen constraint that receiver
/// interfaces must not live in the same header as the extension interface referencing them.
/// Intentionally excludes `<huxerui/view.h>` so headless plugins never depend on `RemoteRender`.
///
/// @see huxerui/ide/contracts.h
/// @see huxerui/ide/ui_contracts.h

#include <optional>
#include <string>
#include <vector>

#include <huxerui/ide/detail/contract_macros.h>
#include <huxerui/ide/types.h>
#include <huxerui/task.h>

namespace huxerui::ide::sdk {

/// @brief Host-implemented receiver granted to a `LanguageProvider` headless subscription.
///
/// Remains valid for the lifetime of the `Subscription` returned by
/// `LanguageProvider::SubscribeEventsAsync()` and is revoked automatically once closed.
class IDE_REMOTE_CONTRACT("huxerui.ide.diagnostic-sink", 1) DiagnosticSink {
public:
  virtual ~DiagnosticSink() = default;

  /// @brief Publishes a complete diagnostics snapshot for one document from one provider bucket.
  /// @param provider_id Stable provider identifier owning this diagnostic bucket.
  /// @param report Diagnostics snapshot replacing any previous entries for `(provider_id, report.uri)`.
  /// @return Task completing once the host has accepted the snapshot.
  virtual Task<void> OnDiagnosticsUpdatedAsync(std::string provider_id, DiagnosticsReport report) = 0;

  /// @brief Signals that cached diagnostics for one or more documents are stale and should be re-pulled.
  /// @param provider_id Stable provider identifier issuing the invalidation.
  /// @param uris Canonical document URIs to refresh; empty vector requests refreshing all open documents.
  /// @return Task completing once the invalidation is queued.
  virtual Task<void> OnDiagnosticsInvalidatedAsync(std::string provider_id, std::vector<std::string> uris) = 0;

  /// @brief Reports background indexing, parsing, or static-analysis progress to the host status UI.
  /// @param provider_id Stable provider identifier reporting progress.
  /// @param progress Current progress payload (`done == true` clears the indicator).
  /// @return Task completing once the progress update is recorded.
  virtual Task<void> OnProgressAsync(std::string provider_id, ProgressUpdate progress) = 0;
};

/// @brief Host-implemented receiver streaming build/task console output and progress.
///
/// Scoped to a single invocation of `ProjectSystem::SyncAsync()` or `ProjectSystem::RunTaskAsync()`.
class IDE_REMOTE_CONTRACT("huxerui.ide.output-sink", 1) OutputSink {
public:
  virtual ~OutputSink() = default;

  /// @brief Appends a UTF-8 output chunk to the active host build/output channel.
  /// @param text Output chunk (may contain ANSI escape sequences).
  /// @param is_stderr `true` when the chunk originated from standard error.
  /// @return Task completing once the chunk has been buffered by the host.
  virtual Task<void> OnOutputAsync(std::string text, bool is_stderr) = 0;

  /// @brief Reports structured task progress to the workbench progress indicator.
  /// @param progress Current progress snapshot.
  /// @return Task completing once the progress update is recorded.
  virtual Task<void> OnProgressAsync(ProgressUpdate progress) = 0;

  /// @brief Reports a structured compiler, build-tool, or runtime diagnostic directly from the project system.
  ///
  /// Allows in-process and out-of-process `ProjectSystem` plugins to deliver exact clickable source
  /// locations (such as Gradle Problems API entries or resolved stack traces) without relying on
  /// host-side regex log parsing.
  ///
  /// @param diagnostic Structured diagnostic entry with severity, message, and optional source location.
  /// @return Task completing once the diagnostic has been recorded by the host.
  virtual Task<void> OnDiagnosticAsync(BuildDiagnostic diagnostic) = 0;
};

/// @brief Host-implemented receiver granted to a `ProjectSystem` headless subscription.
///
/// Delivers device hot-plug updates, build-script invalidations, and daemon progress for the
/// lifetime of the `Subscription` returned by `ProjectSystem::SubscribeEventsAsync()`.
class IDE_REMOTE_CONTRACT("huxerui.ide.project-event-sink", 1) ProjectEventSink {
public:
  virtual ~ProjectEventSink() = default;

  /// @brief Notifies the host that the set of reachable execution devices changed.
  /// @param system_id Project system identifier reporting the device list.
  /// @param devices Complete updated device snapshot.
  /// @return Task completing once the host updates its device selector.
  virtual Task<void> OnDevicesChangedAsync(std::string system_id, std::vector<TargetDevice> devices) = 0;

  /// @brief Notifies the host that build files changed externally and a project re-sync is recommended.
  /// @param system_id Project system identifier.
  /// @param root_uri Canonical URI of the invalidated project root directory.
  /// @return Task completing once the invalidation is recorded.
  virtual Task<void> OnProjectInvalidatedAsync(std::string system_id, std::string root_uri) = 0;

  /// @brief Reports background build-daemon or sync progress.
  /// @param system_id Project system identifier.
  /// @param progress Current progress payload.
  /// @return Task completing once the progress update is recorded.
  virtual Task<void> OnProgressAsync(std::string system_id, ProgressUpdate progress) = 0;
};

/// @brief Host-implemented receiver streaming live test execution status, timings, and output logs.
///
/// Scoped to a single invocation of `TestProvider::RunTestsAsync()`.
class IDE_REMOTE_CONTRACT("huxerui.ide.test-result-sink", 1) TestResultSink {
public:
  virtual ~TestResultSink() = default;

  /// @brief Delivers a streaming status update, duration, failure message, or output chunk for one test.
  /// @param update Structured status/log payload.
  /// @return Task completing once the host has recorded the update.
  virtual Task<void> OnTestUpdateAsync(TestRunUpdate update) = 0;
};

/// @brief Host-implemented callback bridge passed to mounted UI plugin views.
///
/// Supplied to `DocumentViewProvider::BuildDocumentView()` and `ToolPanelProvider::BuildPanelView()`.
/// Capabilities stay active while the returned `View` remains mounted and are revoked immediately on unmount.
class IDE_REMOTE_CONTRACT("huxerui.ide.workbench-bridge", 1) WorkbenchBridge {
public:
  virtual ~WorkbenchBridge() = default;

  /// @brief Opens a document in the center editor region and optionally navigates to a caret position.
  /// @param uri Canonical `VirtualFile` URI to open.
  /// @param position Optional zero-based target caret line and UTF-16 column.
  /// @return Task completing once the open/navigation request has been dispatched.
  virtual Task<void> OpenDocumentAsync(std::string uri, std::optional<TextPosition> position) = 0;

  /// @brief Executes a registered workbench command by its stable identifier.
  /// @param command_id Command identifier (for example `"ide.file.save"`).
  /// @param argument_json Optional UTF-8 or JSON argument string forwarded to the command handler.
  /// @return Task completing once the command has executed.
  virtual Task<void> ExecuteCommandAsync(std::string command_id, std::string argument_json) = 0;

  /// @brief Displays a non-blocking status or error message in the workbench status bar.
  /// @param message Human-readable UTF-8 status text.
  /// @param is_error `true` to style the status message with the theme error foreground.
  /// @return Task completing once the status message is posted.
  virtual Task<void> ShowStatusMessageAsync(std::string message, bool is_error) = 0;
};

} // namespace huxerui::ide::sdk

#endif // HUXERUI_IDE_RECEIVERS_H
