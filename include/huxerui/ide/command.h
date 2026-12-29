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
#include <huxerui/resource.h>
#include <huxerui/state.h>
#include <huxerui/window.h>

namespace huxerui::ide {

namespace detail {
struct CommandInternal;
} // namespace detail

/// @brief Single keyboard shortcut chord combining a layout-independent key code and modifiers.
struct KeyChord {
  /// Layout-independent HuxerUI `Key` code.
  Key key = Key::Unknown;
  /// Required modifier key bitflags (`shift`, `control`, `alt`, `meta`).
  KeyModifiers modifiers{};

  bool operator==(const KeyChord&) const = default;
};

/// @brief Portable keybinding trigger supporting single chords, two-chord sequences, and modifier double-taps.
struct KeyBinding {
  /// Primary chord (for modifier double-tap, `first.key` holds the normalized left modifier key such as `Key::ShiftLeft`).
  KeyChord first{};
  /// Optional second chord for two-step sequences (for example `Cmd+K Cmd+S`).
  std::optional<KeyChord> second;
  /// `true` when triggered by two rapid clean presses of the modifier key in `first.key` (for example Double Shift).
  bool double_tap = false;

  /// @brief Reports whether no key trigger is configured.
  bool IsEmpty() const noexcept { return first.key == Key::Unknown; }
  /// @brief Reports whether this trigger is a single key chord (eligible for native menu bar accelerators).
  bool IsSingleChord() const noexcept { return !double_tap && !IsEmpty() && !IsTwoChord(); }
  /// @brief Reports whether this trigger is a two-chord sequence.
  bool IsTwoChord() const noexcept { return !double_tap && second.has_value() && second->key != Key::Unknown; }
  /// @brief Reports whether this trigger is a clean modifier double-tap (for example Double Shift).
  bool IsDoubleTap() const noexcept { return double_tap && !IsEmpty(); }

  /// @brief Constructs a single-chord keybinding.
  static KeyBinding Chord(Key key, KeyModifiers modifiers = {}) noexcept {
    return KeyBinding{.first = KeyChord{key, modifiers}};
  }
  /// @brief Constructs a two-chord sequential keybinding.
  static KeyBinding Sequence(KeyChord first_chord, KeyChord second_chord) noexcept {
    return KeyBinding{.first = first_chord, .second = second_chord};
  }
  /// @brief Constructs a modifier double-tap keybinding (normalizes right-side modifiers to left-side identity).
  static KeyBinding DoubleTap(Key modifier_key) noexcept {
    if (modifier_key == Key::ShiftRight) modifier_key = Key::ShiftLeft;
    else if (modifier_key == Key::ControlRight) modifier_key = Key::ControlLeft;
    else if (modifier_key == Key::AltRight) modifier_key = Key::AltLeft;
    else if (modifier_key == Key::MetaRight) modifier_key = Key::MetaLeft;
    return KeyBinding{.first = KeyChord{modifier_key, {}}, .double_tap = true};
  }

  bool operator==(const KeyBinding&) const = default;
};

/// @brief CodeEditor line/buffer editing shortcut style synchronized with the active workbench Keymap preset.
enum class EditorKeymapStyle : std::uint8_t {
  /// JetBrains IDE line-editing shortcuts (for example `Cmd+Backspace` / `Ctrl+Y` delete line, `Cmd/Ctrl+D` duplicate).
  JetBrains = 0,
  /// Visual Studio Code line-editing shortcuts (for example `Cmd/Ctrl+Shift+K` delete line, `Alt+Up/Down` move line).
  VSCode = 1,
  /// Xcode line-editing shortcuts.
  Xcode = 2,
  /// Sublime Text line-editing shortcuts.
  Sublime = 3,
};

/// @brief Provenance of a command's currently active keybinding list.
enum class KeyBindingSource : std::uint8_t {
  /// Command has no active keybinding.
  None = 0,
  /// Inherited from `CommandDescriptor::default_shortcut`.
  CommandDefault = 1,
  /// Provided by the currently active `KeymapPreset`.
  Preset = 2,
  /// Explicitly customized (or unbound) by the user.
  User = 3,
};

/// @brief Named, extensible keymap preset overriding command bindings and CodeEditor line-editing shortcuts.
///
/// Built-in presets (`"jetbrains"`, `"vscode"`, `"xcode"`, `"sublime"`) are registered automatically.
/// Host applications and plugins may register additional presets via `CommandRegistry::RegisterKeymapPreset()`.
///
/// @code{.cpp}
/// huxerui::ide::KeymapPreset custom;
/// custom.id = "myide.custom";
/// custom.display_name = "MyIDE Custom";
/// custom.editor_style = huxerui::ide::EditorKeymapStyle::JetBrains;
/// custom.bindings["ide.quickOpen"] = {huxerui::ide::KeyBinding::DoubleTap(huxerui::Key::ShiftLeft)};
/// runtime->Commands()->RegisterKeymapPreset(std::move(custom));
/// @endcode
struct KeymapPreset {
  /// Stable unique preset identifier (for example `"jetbrains"`, `"vscode"`, `"xcode"`, `"sublime"`).
  std::string id;
  /// User-facing preset name shown in Settings (literal string or localized `StringResource`).
  StringVariant display_name;
  /// Concise description explaining the preset's conventions (literal string or localized `StringResource`).
  StringVariant description;
  /// CodeEditor line-editing shortcut style activated alongside this preset.
  EditorKeymapStyle editor_style = EditorKeymapStyle::JetBrains;
  /// Per-command binding overrides; an empty vector explicitly unbinds that command in this preset.
  std::map<std::string, std::vector<KeyBinding>, std::less<>> bindings;

  bool operator==(const KeymapPreset&) const = default;
};

/// @brief Effective keybinding resolution, display label, source, and conflict diagnostics for one command.
struct ResolvedCommandShortcut {
  /// Target command identifier.
  std::string command_id;
  /// Ordered active bindings (first entry is primary; empty means unbound).
  std::vector<KeyBinding> bindings;
  /// Platform-formatted label for the primary binding (empty when unbound).
  std::string primary_label;
  /// Origin of the active binding list.
  KeyBindingSource source = KeyBindingSource::None;
  /// Other command IDs sharing an identical active binding under non-disjoint `when` clauses.
  std::vector<std::string> conflicting_command_ids;

  bool operator==(const ResolvedCommandShortcut&) const = default;
};

/// @brief Typed context value stored in `CommandContext` for `CommandDescriptor::when` evaluation.
using ContextValue = std::variant<bool, std::int64_t, std::string>;

/// @brief Static metadata describing an executable workbench command.
struct CommandDescriptor {
  /// Stable unique command identifier (for example `"ide.file.save"`, `"ide.quickOpen"`).
  std::string id;
  /// User-facing command title shown in the Command Palette, tooltips, and menus (literal string or `StringResource`).
  StringVariant title;
  /// Optional grouping category label (literal string or localized `StringResource`, for example `"File"`, `"View"`).
  StringVariant category;
  /// Optional boolean guard expression evaluated against `CommandContext` (for example `"hasWorkspace && !isWeb"`).
  std::string when;
  /// Optional default keyboard shortcut chord registered on host windows.
  std::optional<KeyChord> default_shortcut;
  /// Optional human-readable shortcut hint label (auto-formatted from the resolved active shortcut).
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

/// @brief Thread-safe central registry of workbench commands, keymap presets, shortcuts, and context variables.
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

  // Command Registration & Execution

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

  // Context (`when` Evaluation)

  /// @brief Sets or updates a workbench context key evaluated by command `when` clauses.
  /// @param key Context variable name.
  /// @param value Context variable value.
  void SetContext(std::string key, ContextValue value);

  /// @brief Returns a thread-safe value snapshot of the current `CommandContext`.
  /// @return Copy of the active `CommandContext`.
  CommandContext ContextSnapshot() const;

  // Keymap Presets & User Overrides

  /// @brief Registers or replaces an extensible named `KeymapPreset` (built-in, host, or plugin).
  /// @param preset Preset descriptor and command binding table.
  void RegisterKeymapPreset(KeymapPreset preset);

  /// @brief Removes a registered keymap preset by identifier.
  /// @param preset_id Unique preset identifier.
  /// @return `true` if a matching preset existed and was removed.
  bool UnregisterKeymapPreset(std::string_view preset_id);

  /// @brief Returns all registered keymap presets in registration order.
  std::vector<KeymapPreset> KeymapPresets() const;

  /// @brief Returns the identifier of the currently active keymap preset (empty if none active).
  std::string ActiveKeymapId() const;

  /// @brief Switches the active keymap preset by identifier and increments `ObservableRevision()`.
  /// @param preset_id Identifier of a registered preset.
  /// @return `true` if `preset_id` exists and became active.
  bool SetActiveKeymap(std::string_view preset_id);

  /// @brief Returns the `EditorKeymapStyle` associated with the currently active keymap preset.
  EditorKeymapStyle ActiveEditorKeymapStyle() const;

  /// @brief Sets or clears a user custom binding override for `command_id` (empty vector explicitly unbinds).
  /// @param command_id Target command identifier.
  /// @param bindings Replacement binding list (empty to unbind).
  void SetUserBindings(std::string command_id, std::vector<KeyBinding> bindings);

  /// @brief Removes the user custom override for `command_id`, restoring the active preset or command default.
  /// @param command_id Target command identifier.
  /// @return `true` if a user override existed and was removed.
  bool ResetUserBindings(std::string_view command_id);

  /// @brief Clears all user custom keybinding overrides across all commands.
  void ResetAllUserBindings();

  /// @brief Returns a snapshot map of all user custom keybinding overrides.
  std::map<std::string, std::vector<KeyBinding>, std::less<>> UserBindings() const;

  /// @brief Resolves the active binding list, formatted label, provenance, and conflicts for `command_id`.
  /// @param command_id Target command identifier.
  ResolvedCommandShortcut ResolveShortcut(std::string_view command_id) const;

  /// @brief Returns the formatted primary shortcut label for `command_id` under the active keymap (empty if unbound).
  /// @param command_id Target command identifier.
  std::string ShortcutLabel(std::string_view command_id) const;

  /// @brief Returns resolved shortcut metadata and conflict diagnostics for all registered commands.
  std::vector<ResolvedCommandShortcut> AllResolvedShortcuts() const;

  // Shortcut Dispatch & Window Binding

  /// @brief Dispatches an incoming single keyboard chord to the first matching available command.
  /// @param key Layout-independent key code.
  /// @param modifiers Active modifier flags.
  /// @return `true` if a matching command satisfied its `when` guard and executed.
  bool DispatchShortcut(Key key, KeyModifiers modifiers) const;

  /// @brief Processes a full keyboard event (`Down` and `Up`) through the active keymap state machine.
  ///
  /// Handles single chords, two-chord sequences (with 1.5s timeout and `Escape` cancellation), and
  /// clean modifier double-taps (such as Double Shift) without false triggers during typing.
  ///
  /// @param event Incoming HuxerUI `KeyEvent`.
  /// @return `true` when the event matched a command or advanced/cancelled a pending chord sequence.
  bool HandleKeyEvent(const KeyEvent& event);

  /// @brief Cancels any in-progress two-chord prefix or double-tap state.
  void ClearPendingShortcutState();

  /// @brief Returns the active pending first chord when awaiting a second chord, or `std::nullopt`.
  std::optional<KeyChord> PendingChord() const;

  /// @brief Binds all currently resolved single-chord shortcuts to a HuxerUI window via `WindowHandle::OnShortcut()`.
  /// @note Must be invoked from an active composition (`[[huxerui::composable]]`) targeting `window`.
  ///       `IdeWorkbench()` dispatches `CommandRegistry` shortcuts automatically without requiring this call.
  /// @param window Target host window handle.
  void BindShortcutsToWindow(const WindowHandle& window) const;

  // Fine-Grained Reactive Observables

  /// @brief Returns a reactive revision counter incremented whenever commands, context keys, or keymaps change.
  /// @return Observable revision state for declarative UI (menus, command palette, editor keymaps).
  State<std::uint64_t> ObservableRevision() const;

  /// @brief Observable formatted label of the pending first chord (empty when idle) for status bar display.
  State<std::string> ObservablePendingChordLabel() const;

  // Static Key & Formatting Utilities

  /// @brief Returns the platform primary shortcut modifier (`meta` on macOS, `control` on Windows/Linux/Web).
  /// @param shift Include the Shift modifier when `true`.
  /// @param alt Include the Alt/Option modifier when `true`.
  /// @return Platform-appropriate `KeyModifiers` bitmask.
  static KeyModifiers PrimaryModifier(bool shift = false, bool alt = false) noexcept;

  /// @brief Formats a `KeyChord` into a concise platform-idiomatic shortcut label.
  /// @param chord Shortcut chord to format.
  /// @return Formatted label (for example `"⇧⌘P"` on macOS or `"Ctrl+Shift+P"` elsewhere).
  static std::string FormatShortcut(const KeyChord& chord);

  /// @brief Formats a `KeyBinding` (single chord, two-chord sequence, or modifier double-tap) for UI display.
  /// @param binding Keybinding trigger to format.
  /// @return Formatted platform-idiomatic label (empty when `binding.IsEmpty()`).
  static std::string FormatBinding(const KeyBinding& binding);

  /// @brief Serializes a `KeyBinding` into a stable, portable ASCII token string for persistence.
  /// @param binding Keybinding trigger to serialize.
  /// @return Serialized representation (for example `"Meta+Shift+O"`, `"Ctrl+K Ctrl+S"`, `"DoubleShift"`).
  static std::string SerializeBinding(const KeyBinding& binding);

  /// @brief Parses a portable ASCII keybinding string produced by `SerializeBinding()`.
  /// @param text Serialized binding string.
  /// @return Parsed `KeyBinding`, or `std::nullopt` if invalid or empty.
  static std::optional<KeyBinding> ParseBinding(std::string_view text);

private:
  friend struct detail::CommandInternal;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

} // namespace huxerui::ide
