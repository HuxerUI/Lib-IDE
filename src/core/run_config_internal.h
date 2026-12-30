#pragma once

/// @file
/// @brief Internal run-configuration serialization, validation, and process/DAP launch synthesis helpers.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <huxerui/ide/process.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/types.h>
#include <huxerui/stream.h>

namespace huxerui::ide::detail {

/// Splits a single-line shell argument string into individual arguments, respecting quotes and escapes.
std::vector<std::string> SplitShellArguments(std::string_view input);

/// Formats an argument vector into a single-line shell string that round-trips through `SplitShellArguments()`.
std::string JoinShellArguments(const std::vector<std::string>& args);

/// Expands `${workspaceFolder}`, `${workspaceFolderBasename}`, and `${env:NAME}` tokens in `input`.
std::string ExpandLaunchVariables(std::string_view input, std::string_view workspace_dir);

/// Parses the trailing numeric sequence from a host-assigned `"user:<N>"` ID (`0` when not matched).
std::uint64_t ParseUserRunConfigSeq(std::string_view id) noexcept;

/// Serializes persisted user-created and modified configurations plus the active config ID to JSON.
std::string SerializeSavedRunConfigs(const std::vector<RunConfiguration>& saved_configs,
    std::string_view active_config_id);

/// Parses a persisted run-configuration JSON payload into `out_configs` and `out_active_id`.
bool ParseSavedRunConfigs(std::string_view raw, std::vector<RunConfiguration>& out_configs,
    std::string& out_active_id);

/// Builds a `sdk::RunTargetOptions` payload by expanding user overrides for a custom-runner project target.
sdk::RunTargetOptions BuildCustomRunTargetOptions(const ProjectTargetLaunch& target, std::string_view workspace_dir);

/// Synthesizes a local `IdeProcessSpec` for an `ExecutableLaunch` or a `LaunchMode::LocalExecutable` project target.
IoResult<IdeProcessSpec> BuildLocalRunProcessSpec(const RunConfiguration& config,
    const std::optional<sdk::LaunchPlan>& target_plan, std::string_view workspace_dir);

/// Synthesizes a `sdk::DapLaunchSpec` for `ExecutableLaunch`, `AttachLaunch`, or a resolved `ProjectTargetLaunch`.
IoResult<sdk::DapLaunchSpec> BuildDapLaunchSpec(const RunConfiguration& config,
    const std::optional<sdk::LaunchPlan>& target_plan, std::string_view workspace_dir);

/// Returns `true` when `json_text` is empty or parses as a valid JSON object (`{...}`).
bool IsValidOptionalJsonObject(std::string_view json_text);

} // namespace huxerui::ide::detail
