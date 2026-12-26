#pragma once

/// @file
/// @brief Workbench `CommandRegistry`, keyboard shortcut chords, and declarative `when`-clause evaluator.
///
/// Decouples UI menus, toolbar buttons, Command Palette entries, and window keyboard shortcuts
/// from service implementations. Commands carry optional `when` guard expressions evaluated
/// against live `CommandContext` variables (such as `hasWorkspace`, `hasActiveDocument`,
/// `isWeb`, or `localTerminalSupported`).
///
/// @see huxerui/ide/app.h
/// @see huxerui/ide/workbench.h

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <huxerui/event.h>
#include <huxerui/state.h>
#include <huxerui/window.h>

namespace huxerui::ide {

/// @brief Single keyboard shortcut chord combining a layout-independent key code and modifiers.
struct KeyChord {
  /// Layout-independent HuxerUI `Key` code.
  Key key = Key::Unknown;
  /// Required modifier key bitflags (`shift`, `control`, `alt`, `meta`).
  KeyModifiers modifiers{};

  bool operator==(const KeyChord&) const = default;
};

/// @brief Typed context value stored in `CommandContext` for `CommandDescriptor::when` evaluation.
using ContextValue = std::variant<bool, std::int64_t, std::string>;

/// @brief Static metadata describing an executable workbench command.
struct CommandDescriptor {
  /// Stable unique command identifier (for example `"ide.file.save"`, `"ide.quickOpen"`).
  std::string id;
  /// User-facing command title shown in the Command Palette, tooltips, and menus.
  std::string title;
  /// Optional grouping category (for example `"File"`, `"View"`, `"Edit"`, `"Workspace"`).
  std::string category;
  /// Optional boolean guard expression evaluated against `CommandContext` (for example `"hasWorkspace && !isWeb"`).
  std::string when;
  /// Optional default keyboard shortcut chord registered on host windows.
  std::optional<KeyChord> default_shortcut;
  /// Optional human-readable shortcut hint label (auto-formatted from `default_shortcut` if empty).
  std::string shortcut_label;

  bool operator==(const CommandDescriptor&) const = default;
};

/// @brief Key-value context map and recursive-descent evaluator for declarative `when` expressions.
///
/// Supports logical negation (`!`), conjunction (`&&`), disjunction (`||`), equality (`==`, `!=`),
/// grouping parentheses `(...)`, boolean/integer/string literals, and bare context key truthiness.
///
/// @code{.cpp}
/// huxerui::ide::CommandContext ctx;
/// ctx.Set("hasWorkspace", true);
/// ctx.Set("platform", std::string{"macos"});
/// bool ok = ctx.EvaluateWhen("hasWorkspace && platform == 'macos'");
/// @endcode
class CommandContext final {
public:
  /// @brief Constructs an empty context map.
  CommandContext() = default;

  /// @brief Sets or overwrites a context variable.
  /// @param key Variable name referenced by `when` expressions.
  /// @param value Boolean, 64-bit integer, or UTF-8 string value.
  void Set(std::string key, ContextValue value);

  /// @brief Removes a context variable if present.
  /// @param key Variable name to erase.
  void Erase(std::string_view key);

  /// @brief Retrieves the stored value for a context variable.
  /// @param key Variable name to look up.
  /// @return Stored `ContextValue`, or `std::nullopt` if unset.
  std::optional<ContextValue> Get(std::string_view key) const;

  /// @brief Evaluates whether a context variable exists and is truthy.
  ///
  /// Truthiness rules: `bool` is its value, `std::int64_t` is `!= 0`, `std::string` is `!empty()`.
  ///
  /// @param key Variable name to test.
  /// @return `true` when `key` exists and is truthy; `false` otherwise.
  bool IsTruthy(std::string_view key) const;

  /// @brief Evaluates a declarative `when` clause expression against the current variables.
  /// @param expression Boolean guard expression; empty or whitespace-only expressions always return `true`.
  /// @return `true` when the expression evaluates true; `false` when false or syntactically invalid.
  bool EvaluateWhen(std::string_view expression) const;

private:
  std::map<std::string, ContextValue, std::less<>> values_;
};

/// @brief Execution callback invoked when a registered command runs.
///
/// Receives an optional command argument string (empty when triggered from shortcuts or palettes).
using CommandHandler = std::function<void(std::string_view argument)>;

/// @brief Thread-safe central registry of workbench commands, keyboard shortcuts, and context variables.
///
/// Handlers execute outside internal registry locks so commands may safely register, query,
/// or invoke other commands without deadlocking.
class CommandRegistry final {
public:
  /// @brief Constructs an empty command registry.
  CommandRegistry();
  CommandRegistry(const CommandRegistry&) = delete;
  CommandRegistry& operator=(const CommandRegistry&) = delete;
  ~CommandRegistry();

  /// @brief Registers or replaces a command descriptor and its execution handler.
  /// @param descriptor Command metadata including unique `id`, `title`, optional `when`, and shortcut.
  /// @param handler Callback executed when the command is invoked.
  void RegisterCommand(CommandDescriptor descriptor, CommandHandler handler);

  /// @brief Removes a registered command by identifier.
  /// @param command_id Unique command identifier to remove.
  /// @return `true` if the command existed and was removed, `false` otherwise.
  bool UnregisterCommand(std::string_view command_id);

  /// @brief Looks up a registered command descriptor by identifier.
  /// @param command_id Unique command identifier.
  /// @return Matching `CommandDescriptor`, or `std::nullopt` if unregistered.
  std::optional<CommandDescriptor> Find(std::string_view command_id) const;

  /// @brief Returns all registered commands in stable registration order.
  /// @return Snapshot vector of registered `CommandDescriptor`s.
  std::vector<CommandDescriptor> AllCommands() const;

  /// @brief Returns all registered commands whose `when` clause currently evaluates to `true`.
  /// @return Filtered vector of currently enabled `CommandDescriptor`s.
  std::vector<CommandDescriptor> AvailableCommands() const;

  /// @brief Executes a registered command if its `when` guard is satisfied.
  /// @param command_id Unique identifier of the command to execute.
  /// @param argument Optional argument text or JSON passed to the `CommandHandler`.
  /// @param ignore_when When `true`, skips `when`-clause evaluation and runs the handler unconditionally.
  /// @return `true` if the command existed, passed its `when` guard (or `ignore_when` was `true`), and ran.
  bool Execute(std::string_view command_id, std::string_view argument = {}, bool ignore_when = false) const;

  /// @brief Dispatches an incoming keyboard chord to the first matching available command.
  /// @param key Layout-independent key code.
  /// @param modifiers Active modifier flags.
  /// @return `true` if a matching command satisfied its `when` guard and executed.
  bool DispatchShortcut(Key key, KeyModifiers modifiers) const;

  /// @brief Sets or updates a workbench context key evaluated by command `when` clauses.
  /// @param key Context variable name.
  /// @param value Context variable value.
  void SetContext(std::string key, ContextValue value);

  /// @brief Returns a thread-safe value snapshot of the current `CommandContext`.
  /// @return Copy of the active `CommandContext`.
  CommandContext ContextSnapshot() const;

  /// @brief Returns a reactive revision counter incremented whenever commands or context keys change.
  /// @return Observable revision state for declarative UI (menus, command palette).
  State<std::uint64_t> ObservableRevision() const;

  /// @brief Binds all currently registered shortcut chords to a HuxerUI window via `WindowHandle::OnShortcut()`.
  /// @note Must be invoked from an active composition (`[[huxerui::composable]]`) targeting `window`.
  ///       `IdeWorkbench()` dispatches `CommandRegistry` shortcuts automatically without requiring this call.
  /// @param window Target host window handle.
  void BindShortcutsToWindow(const WindowHandle& window) const;

  /// @brief Returns the platform primary shortcut modifier (`meta` on macOS, `control` on Windows/Linux/Web).
  /// @param shift Include the Shift modifier when `true`.
  /// @param alt Include the Alt/Option modifier when `true`.
  /// @return Platform-appropriate `KeyModifiers` bitmask.
  static KeyModifiers PrimaryModifier(bool shift = false, bool alt = false) noexcept;

  /// @brief Formats a `KeyChord` into a concise platform-idiomatic shortcut label.
  /// @param chord Shortcut chord to format.
  /// @return Formatted label (for example `"Cmd+Shift+P"` on macOS or `"Ctrl+Shift+P"` elsewhere).
  static std::string FormatShortcut(const KeyChord& chord);

private:
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
