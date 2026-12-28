#include <huxerui/ide/command.h>
#include <huxerui/ide/workbench.h>

#include "core/runtime_internal.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::ide {
namespace {

constexpr bool IsMacOsDesktop() noexcept {
#if defined(__APPLE__) && !(defined(TARGET_OS_IOS) && TARGET_OS_IOS)
  return true;
#else
  return false;
#endif
}

bool IsModifierKey(Key key) noexcept {
  return key == Key::ShiftLeft || key == Key::ShiftRight || key == Key::ControlLeft || key == Key::ControlRight ||
         key == Key::AltLeft || key == Key::AltRight || key == Key::MetaLeft || key == Key::MetaRight;
}

Key NormalizeModifierKey(Key key) noexcept {
  if (key == Key::ShiftRight) return Key::ShiftLeft;
  if (key == Key::ControlRight) return Key::ControlLeft;
  if (key == Key::AltRight) return Key::AltLeft;
  if (key == Key::MetaRight) return Key::MetaLeft;
  return key;
}

KeyBinding NormalizeBinding(KeyBinding binding) noexcept {
  if (binding.double_tap) {
    binding.first.key = NormalizeModifierKey(binding.first.key);
    binding.first.modifiers = KeyModifiers{};
    binding.second.reset();
  } else if (binding.second && binding.second->key == Key::Unknown) {
    binding.second.reset();
  }
  return binding;
}

std::string KeyDisplayName(Key key) {
  if (key >= Key::A && key <= Key::Z) {
    return std::string(1, static_cast<char>('A' + (static_cast<int>(key) - static_cast<int>(Key::A))));
  }
  if (key >= Key::Digit0 && key <= Key::Digit9) {
    return std::string(1, static_cast<char>('0' + (static_cast<int>(key) - static_cast<int>(Key::Digit0))));
  }
  if (key >= Key::F1 && key <= Key::F24) {
    return "F" + std::to_string(1 + (static_cast<int>(key) - static_cast<int>(Key::F1)));
  }
  if (key >= Key::Numpad0 && key <= Key::Numpad9) {
    return "Num" + std::to_string(static_cast<int>(key) - static_cast<int>(Key::Numpad0));
  }
  switch (key) {
    case Key::Backquote: return "`";
    case Key::Minus: return "-";
    case Key::Equal: return "=";
    case Key::BracketLeft: return "[";
    case Key::BracketRight: return "]";
    case Key::Backslash: return "\\";
    case Key::Semicolon: return ";";
    case Key::Quote: return "'";
    case Key::Comma: return ",";
    case Key::Period: return ".";
    case Key::Slash: return "/";
    case Key::PageUp: return IsMacOsDesktop() ? "⇞" : "PgUp";
    case Key::PageDown: return IsMacOsDesktop() ? "⇟" : "PgDn";
    case Key::Home: return IsMacOsDesktop() ? "↖" : "Home";
    case Key::End: return IsMacOsDesktop() ? "↘" : "End";
    case Key::ArrowLeft: return IsMacOsDesktop() ? "←" : "Left";
    case Key::ArrowRight: return IsMacOsDesktop() ? "→" : "Right";
    case Key::ArrowUp: return IsMacOsDesktop() ? "↑" : "Up";
    case Key::ArrowDown: return IsMacOsDesktop() ? "↓" : "Down";
    case Key::Enter: return IsMacOsDesktop() ? "↵" : "Enter";
    case Key::Backspace: return IsMacOsDesktop() ? "⌫" : "Backspace";
    case Key::Delete: return IsMacOsDesktop() ? "⌦" : "Del";
    case Key::Insert: return "Ins";
    case Key::Escape: return IsMacOsDesktop() ? "⎋" : "Esc";
    case Key::Tab: return IsMacOsDesktop() ? "⇥" : "Tab";
    case Key::Space: return "Space";
    case Key::ShiftLeft:
    case Key::ShiftRight: return IsMacOsDesktop() ? "⇧" : "Shift";
    case Key::ControlLeft:
    case Key::ControlRight: return IsMacOsDesktop() ? "⌃" : "Ctrl";
    case Key::AltLeft:
    case Key::AltRight: return IsMacOsDesktop() ? "⌥" : "Alt";
    case Key::MetaLeft:
    case Key::MetaRight: return IsMacOsDesktop() ? "⌘" : "Meta";
    case Key::NumpadAdd: return "Num+";
    case Key::NumpadSubtract: return "Num-";
    case Key::NumpadMultiply: return "Num*";
    case Key::NumpadDivide: return "Num/";
    case Key::NumpadDecimal: return "Num.";
    case Key::NumpadEnter: return "NumEnter";
    default: return {};
  }
}

std::string KeySerializeToken(Key key) {
  if (key >= Key::A && key <= Key::Z) {
    return std::string(1, static_cast<char>('A' + (static_cast<int>(key) - static_cast<int>(Key::A))));
  }
  if (key >= Key::Digit0 && key <= Key::Digit9) {
    return std::string(1, static_cast<char>('0' + (static_cast<int>(key) - static_cast<int>(Key::Digit0))));
  }
  if (key >= Key::F1 && key <= Key::F24) {
    return "F" + std::to_string(1 + (static_cast<int>(key) - static_cast<int>(Key::F1)));
  }
  if (key >= Key::Numpad0 && key <= Key::Numpad9) {
    return "Numpad" + std::to_string(static_cast<int>(key) - static_cast<int>(Key::Numpad0));
  }
  switch (key) {
    case Key::Backquote: return "Backquote";
    case Key::Minus: return "Minus";
    case Key::Equal: return "Equal";
    case Key::BracketLeft: return "BracketLeft";
    case Key::BracketRight: return "BracketRight";
    case Key::Backslash: return "Backslash";
    case Key::Semicolon: return "Semicolon";
    case Key::Quote: return "Quote";
    case Key::Comma: return "Comma";
    case Key::Period: return "Period";
    case Key::Slash: return "Slash";
    case Key::PageUp: return "PageUp";
    case Key::PageDown: return "PageDown";
    case Key::Home: return "Home";
    case Key::End: return "End";
    case Key::ArrowLeft: return "ArrowLeft";
    case Key::ArrowRight: return "ArrowRight";
    case Key::ArrowUp: return "ArrowUp";
    case Key::ArrowDown: return "ArrowDown";
    case Key::Enter: return "Enter";
    case Key::Backspace: return "Backspace";
    case Key::Delete: return "Delete";
    case Key::Insert: return "Insert";
    case Key::Escape: return "Escape";
    case Key::Tab: return "Tab";
    case Key::Space: return "Space";
    case Key::ShiftLeft:
    case Key::ShiftRight: return "Shift";
    case Key::ControlLeft:
    case Key::ControlRight: return "Control";
    case Key::AltLeft:
    case Key::AltRight: return "Alt";
    case Key::MetaLeft:
    case Key::MetaRight: return "Meta";
    case Key::NumpadAdd: return "NumpadAdd";
    case Key::NumpadSubtract: return "NumpadSubtract";
    case Key::NumpadMultiply: return "NumpadMultiply";
    case Key::NumpadDivide: return "NumpadDivide";
    case Key::NumpadDecimal: return "NumpadDecimal";
    case Key::NumpadEnter: return "NumpadEnter";
    default: return {};
  }
}

std::string LowerAscii(std::string_view s) {
  std::string out(s);
  for (char& ch : out) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }
  return out;
}

std::string_view TrimAscii(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) s.remove_suffix(1);
  return s;
}

Key ParseKeyToken(std::string_view raw) {
  const std::string t = LowerAscii(TrimAscii(raw));
  if (t.size() == 1) {
    const char c = t[0];
    if (c >= 'a' && c <= 'z') return static_cast<Key>(static_cast<int>(Key::A) + (c - 'a'));
    if (c >= '0' && c <= '9') return static_cast<Key>(static_cast<int>(Key::Digit0) + (c - '0'));
    if (c == '`') return Key::Backquote;
    if (c == '-') return Key::Minus;
    if (c == '=') return Key::Equal;
    if (c == '[') return Key::BracketLeft;
    if (c == ']') return Key::BracketRight;
    if (c == '\\') return Key::Backslash;
    if (c == ';') return Key::Semicolon;
    if (c == '\'') return Key::Quote;
    if (c == ',') return Key::Comma;
    if (c == '.') return Key::Period;
    if (c == '/') return Key::Slash;
  }
  if (t.size() >= 2 && t[0] == 'f') {
    bool all_digits = true;
    int num = 0;
    for (std::size_t i = 1; i < t.size(); ++i) {
      if (t[i] < '0' || t[i] > '9') {
        all_digits = false;
        break;
      }
      num = num * 10 + (t[i] - '0');
    }
    if (all_digits && num >= 1 && num <= 24) {
      return static_cast<Key>(static_cast<int>(Key::F1) + (num - 1));
    }
  }
  if (t.starts_with("numpad") && t.size() == 7 && t[6] >= '0' && t[6] <= '9') {
    return static_cast<Key>(static_cast<int>(Key::Numpad0) + (t[6] - '0'));
  }
  if (t == "backquote") return Key::Backquote;
  if (t == "minus") return Key::Minus;
  if (t == "equal") return Key::Equal;
  if (t == "bracketleft") return Key::BracketLeft;
  if (t == "bracketright") return Key::BracketRight;
  if (t == "backslash") return Key::Backslash;
  if (t == "semicolon") return Key::Semicolon;
  if (t == "quote") return Key::Quote;
  if (t == "comma") return Key::Comma;
  if (t == "period") return Key::Period;
  if (t == "slash") return Key::Slash;
  if (t == "pageup" || t == "pgup") return Key::PageUp;
  if (t == "pagedown" || t == "pgdn") return Key::PageDown;
  if (t == "home") return Key::Home;
  if (t == "end") return Key::End;
  if (t == "arrowleft" || t == "left") return Key::ArrowLeft;
  if (t == "arrowright" || t == "right") return Key::ArrowRight;
  if (t == "arrowup" || t == "up") return Key::ArrowUp;
  if (t == "arrowdown" || t == "down") return Key::ArrowDown;
  if (t == "enter" || t == "return") return Key::Enter;
  if (t == "backspace") return Key::Backspace;
  if (t == "delete" || t == "del") return Key::Delete;
  if (t == "insert" || t == "ins") return Key::Insert;
  if (t == "escape" || t == "esc") return Key::Escape;
  if (t == "tab") return Key::Tab;
  if (t == "space") return Key::Space;
  if (t == "shift") return Key::ShiftLeft;
  if (t == "control" || t == "ctrl") return Key::ControlLeft;
  if (t == "alt" || t == "opt" || t == "option") return Key::AltLeft;
  if (t == "meta" || t == "cmd" || t == "command") return Key::MetaLeft;
  if (t == "numpadadd") return Key::NumpadAdd;
  if (t == "numpadsubtract") return Key::NumpadSubtract;
  if (t == "numpadmultiply") return Key::NumpadMultiply;
  if (t == "numpaddivide") return Key::NumpadDivide;
  if (t == "numpaddecimal") return Key::NumpadDecimal;
  if (t == "numpadenter") return Key::NumpadEnter;
  return Key::Unknown;
}

std::string SerializeChord(const KeyChord& chord) {
  if (chord.key == Key::Unknown) {
    return {};
  }
  std::string out;
  if (chord.modifiers.control) out += "Ctrl+";
  if (chord.modifiers.alt) out += "Alt+";
  if (chord.modifiers.shift) out += "Shift+";
  if (chord.modifiers.meta) out += "Meta+";
  out += KeySerializeToken(chord.key);
  return out;
}

std::optional<KeyChord> ParseChord(std::string_view token) {
  token = TrimAscii(token);
  if (token.empty()) {
    return std::nullopt;
  }
  KeyChord chord{};
  std::size_t start = 0;
  while (start < token.size()) {
    const std::size_t plus = token.find('+', start);
    const std::string_view part =
        TrimAscii(plus == std::string_view::npos ? token.substr(start) : token.substr(start, plus - start));
    const std::string low = LowerAscii(part);
    if (plus != std::string_view::npos) {
      if (low == "ctrl" || low == "control") {
        chord.modifiers.control = true;
      } else if (low == "alt" || low == "opt" || low == "option") {
        chord.modifiers.alt = true;
      } else if (low == "shift") {
        chord.modifiers.shift = true;
      } else if (low == "meta" || low == "cmd" || low == "command") {
        chord.modifiers.meta = true;
      } else if (low == "primary") {
        const auto pm = CommandRegistry::PrimaryModifier();
        if (pm.meta) chord.modifiers.meta = true;
        if (pm.control) chord.modifiers.control = true;
      } else {
        return std::nullopt;
      }
      start = plus + 1;
    } else {
      chord.key = ParseKeyToken(part);
      break;
    }
  }
  if (chord.key == Key::Unknown) {
    return std::nullopt;
  }
  return chord;
}

// Conservative check for provably disjoint top-level conjuncts (e.g. `isWeb` vs `!isWeb`).
bool AreWhenClausesDisjoint(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty()) {
    return false;
  }
  auto extract_conjuncts = [](std::string_view expr) {
    std::set<std::string, std::less<>> pos;
    std::set<std::string, std::less<>> neg;
    if (expr.find("||") != std::string_view::npos) {
      return std::pair{pos, neg};
    }
    std::size_t i = 0;
    while (i < expr.size()) {
      const std::size_t amp = expr.find("&&", i);
      std::string_view atom =
          TrimAscii(amp == std::string_view::npos ? expr.substr(i) : expr.substr(i, amp - i));
      if (!atom.empty()) {
        if (atom.front() == '!') {
          atom.remove_prefix(1);
          atom = TrimAscii(atom);
          if (!atom.empty()) {
            neg.emplace(atom);
          }
        } else {
          pos.emplace(atom);
        }
      }
      if (amp == std::string_view::npos) break;
      i = amp + 2;
    }
    return std::pair{pos, neg};
  };
  const auto [pos_a, neg_a] = extract_conjuncts(a);
  const auto [pos_b, neg_b] = extract_conjuncts(b);
  for (const auto& p : pos_a) {
    if (neg_b.contains(p)) return true;
  }
  for (const auto& p : pos_b) {
    if (neg_a.contains(p)) return true;
  }
  return false;
}

// Recursive-descent evaluator for `when` clauses supporting:
//   expr := or_expr
//   or_expr := and_expr ( '||' and_expr )*
//   and_expr := unary ( '&&' unary )*
//   unary := '!' unary | '(' expr ')' | atom
//   atom := ident ( ('==' | '!=') literal )?
class WhenParser final {
public:
  WhenParser(const CommandContext& ctx, std::string_view input) : ctx_(ctx), input_(input) {}

  bool Parse() {
    SkipWs();
    if (pos_ >= input_.size()) {
      return true;
    }
    return ParseOr();
  }

private:
  void SkipWs() {
    while (pos_ < input_.size() && std::isspace(static_cast<unsigned char>(input_[pos_])) != 0) {
      ++pos_;
    }
  }

  bool Match(std::string_view token) {
    SkipWs();
    if (input_.substr(pos_).starts_with(token)) {
      pos_ += token.size();
      return true;
    }
    return false;
  }

  std::string ParseIdentOrString() {
    SkipWs();
    if (pos_ >= input_.size()) {
      return {};
    }
    if (input_[pos_] == '\'' || input_[pos_] == '"') {
      const char quote = input_[pos_++];
      const std::size_t start = pos_;
      while (pos_ < input_.size() && input_[pos_] != quote) {
        ++pos_;
      }
      std::string val(input_.substr(start, pos_ - start));
      if (pos_ < input_.size()) {
        ++pos_;
      }
      return val;
    }
    const std::size_t start = pos_;
    while (pos_ < input_.size()) {
      const unsigned char ch = static_cast<unsigned char>(input_[pos_]);
      if (std::isalnum(ch) != 0 || ch == '_' || ch == '.' || ch == '-') {
        ++pos_;
      } else {
        break;
      }
    }
    return std::string(input_.substr(start, pos_ - start));
  }

  bool ParseOr() {
    bool left = ParseAnd();
    while (Match("||")) {
      const bool right = ParseAnd();
      left = left || right;
    }
    return left;
  }

  bool ParseAnd() {
    bool left = ParseUnary();
    while (Match("&&")) {
      const bool right = ParseUnary();
      left = left && right;
    }
    return left;
  }

  bool ParseUnary() {
    SkipWs();
    if (Match("!")) {
      return !ParseUnary();
    }
    if (Match("(")) {
      const bool inner = ParseOr();
      (void)Match(")");
      return inner;
    }
    return ParseAtom();
  }

  bool ParseAtom() {
    const std::string lhs = ParseIdentOrString();
    if (lhs.empty()) {
      return false;
    }
    if (Match("==")) {
      return CompareEqual(lhs, ParseIdentOrString());
    }
    if (Match("!=")) {
      return !CompareEqual(lhs, ParseIdentOrString());
    }
    if (lhs == "true") return true;
    if (lhs == "false") return false;
    return ctx_.IsTruthy(lhs);
  }

  bool CompareEqual(const std::string& key, const std::string& rhs) const {
    const auto val = ctx_.Get(key);
    if (!val) {
      return rhs.empty() || rhs == "false";
    }
    if (const auto* b = std::get_if<bool>(&*val)) {
      return (*b && rhs == "true") || (!*b && rhs == "false");
    }
    if (const auto* i = std::get_if<std::int64_t>(&*val)) {
      return std::to_string(*i) == rhs;
    }
    if (const auto* s = std::get_if<std::string>(&*val)) {
      return *s == rhs;
    }
    return false;
  }

  const CommandContext& ctx_;
  std::string_view input_;
  std::size_t pos_ = 0;
};

} // namespace

void CommandContext::Set(std::string key, ContextValue value) {
  values_[std::move(key)] = std::move(value);
}

void CommandContext::Erase(std::string_view key) {
  if (const auto it = values_.find(key); it != values_.end()) {
    values_.erase(it);
  }
}

std::optional<ContextValue> CommandContext::Get(std::string_view key) const {
  if (const auto it = values_.find(key); it != values_.end()) {
    return it->second;
  }
  return std::nullopt;
}

bool CommandContext::IsTruthy(std::string_view key) const {
  const auto val = Get(key);
  if (!val) {
    return false;
  }
  if (const auto* b = std::get_if<bool>(&*val)) {
    return *b;
  }
  if (const auto* i = std::get_if<std::int64_t>(&*val)) {
    return *i != 0;
  }
  if (const auto* s = std::get_if<std::string>(&*val)) {
    return !s->empty();
  }
  return false;
}

bool CommandContext::EvaluateWhen(std::string_view expression) const {
  WhenParser parser(*this, expression);
  return parser.Parse();
}

struct CommandRegistry::Impl final {
  static constexpr std::chrono::milliseconds kPendingChordTimeout{1500};
  static constexpr std::chrono::milliseconds kDoubleTapMaxHold{300};
  static constexpr std::chrono::milliseconds kDoubleTapMaxInterval{380};

  struct Entry {
    CommandDescriptor descriptor;
    CommandHandler handler;
  };

  mutable std::mutex mutex;
  std::vector<Entry> commands;
  CommandContext context;
  std::vector<KeymapPreset> presets;
  std::string active_preset_id;
  std::map<std::string, std::vector<KeyBinding>, std::less<>> user_overrides;
  std::function<void()> on_keymap_changed;
  std::atomic<int> dispatch_suppressed{0};

  // Two-chord prefix state machine.
  std::optional<KeyChord> pending_chord;
  std::chrono::steady_clock::time_point pending_chord_time{};

  // Modifier double-tap state machine (Shift / Ctrl / Alt / Meta).
  Key armed_modifier = Key::Unknown;
  std::chrono::steady_clock::time_point armed_down_time{};
  Key last_tap_modifier = Key::Unknown;
  std::chrono::steady_clock::time_point last_tap_up_time{};

  detail::ReactiveCell<std::uint64_t> revision{1};
  detail::ReactiveCell<std::string> pending_chord_label{""};

  void BumpRevision() {
    revision.Set(revision.Get() + 1);
  }

  const KeymapPreset* FindActivePresetLocked() const {
    if (active_preset_id.empty()) {
      return nullptr;
    }
    for (const auto& preset : presets) {
      if (preset.id == active_preset_id) {
        return &preset;
      }
    }
    return nullptr;
  }

  std::pair<std::vector<KeyBinding>, KeyBindingSource> ResolveBindingsLocked(
      std::string_view command_id, const CommandDescriptor* desc_hint) const {
    if (const auto it = user_overrides.find(command_id); it != user_overrides.end()) {
      return {it->second, KeyBindingSource::User};
    }
    if (const auto* preset = FindActivePresetLocked()) {
      if (const auto it = preset->bindings.find(command_id); it != preset->bindings.end()) {
        return {it->second, KeyBindingSource::Preset};
      }
    }
    const CommandDescriptor* desc = desc_hint;
    if (!desc) {
      for (const auto& entry : commands) {
        if (entry.descriptor.id == command_id) {
          desc = &entry.descriptor;
          break;
        }
      }
    }
    if (desc && desc->default_shortcut && desc->default_shortcut->key != Key::Unknown) {
      return {{KeyBinding::Chord(desc->default_shortcut->key, desc->default_shortcut->modifiers)},
              KeyBindingSource::CommandDefault};
    }
    return {{}, KeyBindingSource::None};
  }

  std::string PrimaryLabelForBindings(const std::vector<KeyBinding>& bindings) const {
    if (bindings.empty()) {
      return {};
    }
    return CommandRegistry::FormatBinding(bindings.front());
  }

  CommandDescriptor MaterializeDescriptorLocked(const Entry& entry) const {
    CommandDescriptor out = entry.descriptor;
    const auto [bindings, source] = ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
    (void)source;
    out.shortcut_label = PrimaryLabelForBindings(bindings);
    return out;
  }

  void ClearPendingLocked(bool& cleared_label) {
    if (pending_chord.has_value()) {
      pending_chord.reset();
      cleared_label = true;
    }
  }
};

CommandRegistry::CommandRegistry() : impl_(std::make_shared<Impl>()) {}
CommandRegistry::~CommandRegistry() = default;

// Command Registration & Execution

void CommandRegistry::RegisterCommand(CommandDescriptor descriptor, CommandHandler handler) {
  if (descriptor.id.empty() || !handler) {
    return;
  }
  if (descriptor.shortcut_label.empty() && descriptor.default_shortcut) {
    descriptor.shortcut_label = FormatShortcut(*descriptor.default_shortcut);
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool updated = false;
    for (auto& entry : impl_->commands) {
      if (entry.descriptor.id == descriptor.id) {
        entry.descriptor = std::move(descriptor);
        entry.handler = std::move(handler);
        updated = true;
        break;
      }
    }
    if (!updated) {
      impl_->commands.push_back({std::move(descriptor), std::move(handler)});
    }
  }
  impl_->BumpRevision();
}

bool CommandRegistry::UnregisterCommand(std::string_view command_id) {
  bool removed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->commands.size();
    std::erase_if(impl_->commands, [&](const Impl::Entry& e) { return e.descriptor.id == command_id; });
    removed = impl_->commands.size() != before;
  }
  if (removed) {
    impl_->BumpRevision();
  }
  return removed;
}

std::optional<CommandDescriptor> CommandRegistry::Find(std::string_view command_id) const {
  std::lock_guard lock(impl_->mutex);
  for (const auto& entry : impl_->commands) {
    if (entry.descriptor.id == command_id) {
      return impl_->MaterializeDescriptorLocked(entry);
    }
  }
  return std::nullopt;
}

std::vector<CommandDescriptor> CommandRegistry::AllCommands() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<CommandDescriptor> result;
  result.reserve(impl_->commands.size());
  for (const auto& entry : impl_->commands) {
    result.push_back(impl_->MaterializeDescriptorLocked(entry));
  }
  return result;
}

std::vector<CommandDescriptor> CommandRegistry::AvailableCommands() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<CommandDescriptor> result;
  for (const auto& entry : impl_->commands) {
    if (impl_->context.EvaluateWhen(entry.descriptor.when)) {
      result.push_back(impl_->MaterializeDescriptorLocked(entry));
    }
  }
  return result;
}

bool CommandRegistry::Execute(std::string_view command_id, std::string_view argument, bool ignore_when) const {
  CommandHandler handler;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      if (entry.descriptor.id == command_id) {
        if (!ignore_when && !impl_->context.EvaluateWhen(entry.descriptor.when)) {
          return false;
        }
        handler = entry.handler;
        break;
      }
    }
  }
  if (!handler) {
    return false;
  }
  handler(argument);
  return true;
}

// Context (`when` Evaluation)

void CommandRegistry::SetContext(std::string key, ContextValue value) {
  bool changed = false;
  {
    std::lock_guard lock(impl_->mutex);
    const auto existing = impl_->context.Get(key);
    if (!existing || *existing != value) {
      impl_->context.Set(std::move(key), std::move(value));
      changed = true;
    }
  }
  if (changed) {
    impl_->BumpRevision();
  }
}

CommandContext CommandRegistry::ContextSnapshot() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->context;
}

// Keymap Presets & User Overrides

void CommandRegistry::RegisterKeymapPreset(KeymapPreset preset) {
  if (preset.id.empty()) {
    return;
  }
  for (auto& [cmd_id, list] : preset.bindings) {
    (void)cmd_id;
    for (auto& b : list) {
      b = NormalizeBinding(b);
    }
    std::erase_if(list, [](const KeyBinding& b) { return b.IsEmpty(); });
  }
  {
    std::lock_guard lock(impl_->mutex);
    bool replaced = false;
    for (auto& existing : impl_->presets) {
      if (existing.id == preset.id) {
        existing = std::move(preset);
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      impl_->presets.push_back(std::move(preset));
    }
    if (impl_->active_preset_id.empty() && !impl_->presets.empty()) {
      impl_->active_preset_id = impl_->presets.front().id;
    }
  }
  impl_->BumpRevision();
}

bool CommandRegistry::UnregisterKeymapPreset(std::string_view preset_id) {
  bool removed = false;
  std::function<void()> cb;
  {
    std::lock_guard lock(impl_->mutex);
    const auto before = impl_->presets.size();
    std::erase_if(impl_->presets, [&](const KeymapPreset& p) { return p.id == preset_id; });
    removed = impl_->presets.size() != before;
    if (removed && impl_->active_preset_id == preset_id) {
      impl_->active_preset_id = impl_->presets.empty() ? std::string{} : impl_->presets.front().id;
      cb = impl_->on_keymap_changed;
    }
  }
  if (removed) {
    impl_->BumpRevision();
    if (cb) {
      cb();
    }
  }
  return removed;
}

std::vector<KeymapPreset> CommandRegistry::KeymapPresets() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->presets;
}

std::string CommandRegistry::ActiveKeymapId() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->active_preset_id;
}

bool CommandRegistry::SetActiveKeymap(std::string_view preset_id) {
  bool changed = false;
  bool found = false;
  bool cleared_pending = false;
  std::function<void()> cb;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& preset : impl_->presets) {
      if (preset.id == preset_id) {
        found = true;
        if (impl_->active_preset_id != preset.id) {
          impl_->active_preset_id = preset.id;
          impl_->ClearPendingLocked(cleared_pending);
          changed = true;
          cb = impl_->on_keymap_changed;
        }
        break;
      }
    }
  }
  if (cleared_pending) {
    impl_->pending_chord_label.Set({});
  }
  if (changed) {
    impl_->BumpRevision();
    if (cb) {
      cb();
    }
  }
  return found;
}

EditorKeymapStyle CommandRegistry::ActiveEditorKeymapStyle() const {
  std::lock_guard lock(impl_->mutex);
  if (const auto* preset = impl_->FindActivePresetLocked()) {
    return preset->editor_style;
  }
  return EditorKeymapStyle::JetBrains;
}

void CommandRegistry::SetUserBindings(std::string command_id, std::vector<KeyBinding> bindings) {
  if (command_id.empty()) {
    return;
  }
  for (auto& b : bindings) {
    b = NormalizeBinding(b);
  }
  std::erase_if(bindings, [](const KeyBinding& b) { return b.IsEmpty(); });
  std::function<void()> cb;
  bool cleared_pending = false;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->user_overrides[std::move(command_id)] = std::move(bindings);
    impl_->ClearPendingLocked(cleared_pending);
    cb = impl_->on_keymap_changed;
  }
  if (cleared_pending) {
    impl_->pending_chord_label.Set({});
  }
  impl_->BumpRevision();
  if (cb) {
    cb();
  }
}

bool CommandRegistry::ResetUserBindings(std::string_view command_id) {
  bool removed = false;
  std::function<void()> cb;
  {
    std::lock_guard lock(impl_->mutex);
    if (const auto it = impl_->user_overrides.find(command_id); it != impl_->user_overrides.end()) {
      impl_->user_overrides.erase(it);
      removed = true;
      cb = impl_->on_keymap_changed;
    }
  }
  if (removed) {
    impl_->BumpRevision();
    if (cb) {
      cb();
    }
  }
  return removed;
}

void CommandRegistry::ResetAllUserBindings() {
  bool had_any = false;
  std::function<void()> cb;
  {
    std::lock_guard lock(impl_->mutex);
    if (!impl_->user_overrides.empty()) {
      impl_->user_overrides.clear();
      had_any = true;
      cb = impl_->on_keymap_changed;
    }
  }
  if (had_any) {
    impl_->BumpRevision();
    if (cb) {
      cb();
    }
  }
}

std::map<std::string, std::vector<KeyBinding>, std::less<>> CommandRegistry::UserBindings() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->user_overrides;
}

ResolvedCommandShortcut CommandRegistry::ResolveShortcut(std::string_view command_id) const {
  std::lock_guard lock(impl_->mutex);
  const Impl::Entry* target_entry = nullptr;
  for (const auto& entry : impl_->commands) {
    if (entry.descriptor.id == command_id) {
      target_entry = &entry;
      break;
    }
  }
  auto [bindings, source] = impl_->ResolveBindingsLocked(command_id, target_entry ? &target_entry->descriptor : nullptr);
  ResolvedCommandShortcut out{
      .command_id = std::string(command_id),
      .primary_label = impl_->PrimaryLabelForBindings(bindings),
      .source = source,
  };
  if (target_entry && !bindings.empty()) {
    for (const auto& other : impl_->commands) {
      if (other.descriptor.id == command_id) {
        continue;
      }
      if (AreWhenClausesDisjoint(target_entry->descriptor.when, other.descriptor.when)) {
        continue;
      }
      const auto [other_bindings, other_src] = impl_->ResolveBindingsLocked(other.descriptor.id, &other.descriptor);
      (void)other_src;
      for (const auto& b : bindings) {
        if (std::find(other_bindings.begin(), other_bindings.end(), b) != other_bindings.end()) {
          out.conflicting_command_ids.push_back(other.descriptor.id);
          break;
        }
      }
    }
  }
  out.bindings = std::move(bindings);
  return out;
}

std::string CommandRegistry::ShortcutLabel(std::string_view command_id) const {
  std::lock_guard lock(impl_->mutex);
  const auto [bindings, source] = impl_->ResolveBindingsLocked(command_id, nullptr);
  (void)source;
  return impl_->PrimaryLabelForBindings(bindings);
}

std::vector<ResolvedCommandShortcut> CommandRegistry::AllResolvedShortcuts() const {
  std::lock_guard lock(impl_->mutex);
  std::vector<ResolvedCommandShortcut> result;
  result.reserve(impl_->commands.size());
  for (const auto& entry : impl_->commands) {
    auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
    std::string label = impl_->PrimaryLabelForBindings(bindings);
    result.push_back(ResolvedCommandShortcut{
        .command_id = entry.descriptor.id,
        .bindings = std::move(bindings),
        .primary_label = std::move(label),
        .source = source,
    });
  }

  // Pairwise conflict detection across commands with non-disjoint `when` clauses.
  for (std::size_t i = 0; i < result.size(); ++i) {
    if (result[i].bindings.empty()) {
      continue;
    }
    const std::string_view when_i = impl_->commands[i].descriptor.when;
    for (std::size_t j = i + 1; j < result.size(); ++j) {
      if (result[j].bindings.empty()) {
        continue;
      }
      if (AreWhenClausesDisjoint(when_i, impl_->commands[j].descriptor.when)) {
        continue;
      }
      bool shares_binding = false;
      for (const auto& bi : result[i].bindings) {
        if (std::find(result[j].bindings.begin(), result[j].bindings.end(), bi) != result[j].bindings.end()) {
          shares_binding = true;
          break;
        }
      }
      if (shares_binding) {
        result[i].conflicting_command_ids.push_back(result[j].command_id);
        result[j].conflicting_command_ids.push_back(result[i].command_id);
      }
    }
  }
  return result;
}

// Shortcut Dispatch & Window Binding

bool CommandRegistry::DispatchShortcut(Key key, KeyModifiers modifiers) const {
  if (impl_->dispatch_suppressed.load(std::memory_order_acquire) > 0) {
    return false;
  }
  const KeyChord incoming{key, modifiers};
  CommandHandler handler;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      if (!impl_->context.EvaluateWhen(entry.descriptor.when)) {
        continue;
      }
      const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
      (void)source;
      for (const auto& b : bindings) {
        if (b.IsSingleChord() && b.first == incoming) {
          handler = entry.handler;
          break;
        }
      }
      if (handler) {
        break;
      }
    }
  }
  if (!handler) {
    return false;
  }
  handler({});
  return true;
}

bool CommandRegistry::HandleKeyEvent(const KeyEvent& event) {
  if (impl_->dispatch_suppressed.load(std::memory_order_acquire) > 0) {
    return false;
  }
  const auto now = std::chrono::steady_clock::now();

  // Handle clean modifier double-taps (such as Double Shift) on Down/Up pairs.
  if (IsModifierKey(event.key)) {
    const Key norm_mod = NormalizeModifierKey(event.key);
    CommandHandler double_tap_handler;
    bool cleared_pending = false;
    {
      std::lock_guard lock(impl_->mutex);
      if (event.type == KeyEventType::Down) {
        if (event.repeat) {
          impl_->armed_modifier = Key::Unknown;
          impl_->last_tap_modifier = Key::Unknown;
          return false;
        }
        const bool other_mods_held =
            (norm_mod != Key::ShiftLeft && event.modifiers.shift) ||
            (norm_mod != Key::ControlLeft && event.modifiers.control) ||
            (norm_mod != Key::AltLeft && event.modifiers.alt) ||
            (norm_mod != Key::MetaLeft && event.modifiers.meta);
        if (other_mods_held) {
          impl_->armed_modifier = Key::Unknown;
          impl_->last_tap_modifier = Key::Unknown;
          return false;
        }
        impl_->armed_modifier = norm_mod;
        impl_->armed_down_time = now;
      } else if (event.type == KeyEventType::Up) {
        if (impl_->armed_modifier == norm_mod) {
          const auto hold_dur = std::chrono::duration_cast<std::chrono::milliseconds>(now - impl_->armed_down_time);
          impl_->armed_modifier = Key::Unknown;
          if (hold_dur <= Impl::kDoubleTapMaxHold) {
            if (impl_->last_tap_modifier == norm_mod &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - impl_->last_tap_up_time) <=
                    Impl::kDoubleTapMaxInterval) {
              impl_->last_tap_modifier = Key::Unknown;
              impl_->ClearPendingLocked(cleared_pending);
              const KeyBinding target = KeyBinding::DoubleTap(norm_mod);
              for (const auto& entry : impl_->commands) {
                if (!impl_->context.EvaluateWhen(entry.descriptor.when)) {
                  continue;
                }
                const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
                (void)source;
                for (const auto& b : bindings) {
                  if (b == target) {
                    double_tap_handler = entry.handler;
                    break;
                  }
                }
                if (double_tap_handler) {
                  break;
                }
              }
            } else {
              impl_->last_tap_modifier = norm_mod;
              impl_->last_tap_up_time = now;
            }
          } else {
            impl_->last_tap_modifier = Key::Unknown;
          }
        }
      }
    }
    if (cleared_pending) {
      impl_->pending_chord_label.Set({});
    }
    if (double_tap_handler) {
      double_tap_handler({});
      return true;
    }
    return false;
  }

  // Any non-modifier key down immediately disarms modifier double-tap so capital letters or
  // Shift+<key> chords never falsely trigger Double Shift.
  if (event.type != KeyEventType::Down || event.repeat) {
    return false;
  }

  const KeyChord incoming{event.key, event.modifiers};
  CommandHandler handler;
  bool consumed = false;
  std::optional<std::string> next_pending_label;

  {
    std::lock_guard lock(impl_->mutex);
    impl_->armed_modifier = Key::Unknown;
    impl_->last_tap_modifier = Key::Unknown;

    // Expire stale pending chord prefixes before matching.
    if (impl_->pending_chord.has_value() &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - impl_->pending_chord_time) >
            Impl::kPendingChordTimeout) {
      impl_->pending_chord.reset();
      next_pending_label = std::string{};
    }

    if (impl_->pending_chord.has_value()) {
      const KeyChord prefix = *impl_->pending_chord;
      impl_->pending_chord.reset();
      next_pending_label = std::string{};

      if (incoming.key == Key::Escape && !incoming.modifiers.shift && !incoming.modifiers.control &&
          !incoming.modifiers.alt && !incoming.modifiers.meta) {
        consumed = true;
      } else {
        for (const auto& entry : impl_->commands) {
          if (!impl_->context.EvaluateWhen(entry.descriptor.when)) {
            continue;
          }
          const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
          (void)source;
          for (const auto& b : bindings) {
            if (b.IsTwoChord() && b.first == prefix && *b.second == incoming) {
              handler = entry.handler;
              consumed = true;
              break;
            }
          }
          if (handler) {
            break;
          }
        }
        // Unmatched second key cancels the pending sequence cleanly without swallowing unrelated text input.
      }
    } else {
      bool starts_two_chord = false;
      for (const auto& entry : impl_->commands) {
        if (!impl_->context.EvaluateWhen(entry.descriptor.when)) {
          continue;
        }
        const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
        (void)source;
        for (const auto& b : bindings) {
          if (b.IsTwoChord() && b.first == incoming) {
            starts_two_chord = true;
            break;
          }
        }
        if (starts_two_chord) {
          break;
        }
      }

      if (starts_two_chord) {
        impl_->pending_chord = incoming;
        impl_->pending_chord_time = now;
        next_pending_label = FormatShortcut(incoming);
        consumed = true;
      } else {
        for (const auto& entry : impl_->commands) {
          if (!impl_->context.EvaluateWhen(entry.descriptor.when)) {
            continue;
          }
          const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
          (void)source;
          for (const auto& b : bindings) {
            if (b.IsSingleChord() && b.first == incoming) {
              handler = entry.handler;
              consumed = true;
              break;
            }
          }
          if (handler) {
            break;
          }
        }
      }
    }
  }

  if (next_pending_label.has_value()) {
    impl_->pending_chord_label.Set(std::move(*next_pending_label));
  }
  if (handler) {
    handler({});
    return true;
  }
  return consumed;
}

void CommandRegistry::ClearPendingShortcutState() {
  bool cleared = false;
  {
    std::lock_guard lock(impl_->mutex);
    impl_->ClearPendingLocked(cleared);
    impl_->armed_modifier = Key::Unknown;
    impl_->last_tap_modifier = Key::Unknown;
  }
  if (cleared) {
    impl_->pending_chord_label.Set({});
  }
}

std::optional<KeyChord> CommandRegistry::PendingChord() const {
  std::lock_guard lock(impl_->mutex);
  return impl_->pending_chord;
}

void CommandRegistry::BindShortcutsToWindow(const WindowHandle& window) const {
  std::vector<KeyChord> unique_chords;
  {
    std::lock_guard lock(impl_->mutex);
    for (const auto& entry : impl_->commands) {
      const auto [bindings, source] = impl_->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
      (void)source;
      for (const auto& b : bindings) {
        if (!b.IsSingleChord()) {
          continue;
        }
        if (std::find(unique_chords.begin(), unique_chords.end(), b.first) == unique_chords.end()) {
          unique_chords.push_back(b.first);
        }
      }
    }
  }

  std::weak_ptr<Impl> weak_impl = impl_;
  for (const KeyChord& chord : unique_chords) {
    window.OnShortcut(chord.key, chord.modifiers, [weak_impl, chord]() -> bool {
      auto impl = weak_impl.lock();
      if (!impl || impl->dispatch_suppressed.load(std::memory_order_acquire) > 0) {
        return false;
      }
      CommandHandler handler;
      {
        std::lock_guard lock(impl->mutex);
        for (const auto& entry : impl->commands) {
          if (!impl->context.EvaluateWhen(entry.descriptor.when)) {
            continue;
          }
          const auto [bindings, source] = impl->ResolveBindingsLocked(entry.descriptor.id, &entry.descriptor);
          (void)source;
          for (const auto& b : bindings) {
            if (b.IsSingleChord() && b.first == chord) {
              handler = entry.handler;
              break;
            }
          }
          if (handler) {
            break;
          }
        }
      }
      if (!handler) {
        return false;
      }
      handler({});
      return true;
    });
  }
}

// Fine-Grained Reactive Observables

State<std::uint64_t> CommandRegistry::ObservableRevision() const {
  return impl_->revision.Observable();
}

State<std::string> CommandRegistry::ObservablePendingChordLabel() const {
  return impl_->pending_chord_label.Observable();
}

// Static Key & Formatting Utilities

KeyModifiers CommandRegistry::PrimaryModifier(bool shift, bool alt) noexcept {
  KeyModifiers mods{};
  mods.shift = shift;
  mods.alt = alt;
  if (IsMacOsDesktop()) {
    mods.meta = true;
  } else {
    mods.control = true;
  }
  return mods;
}

std::string CommandRegistry::FormatShortcut(const KeyChord& chord) {
  if (chord.key == Key::Unknown) {
    return {};
  }
  std::string out;
  if (IsMacOsDesktop()) {
    if (chord.modifiers.control) out += "⌃";
    if (chord.modifiers.alt) out += "⌥";
    if (chord.modifiers.shift) out += "⇧";
    if (chord.modifiers.meta) out += "⌘";
    out += KeyDisplayName(chord.key);
    return out;
  }
  if (chord.modifiers.control) out += "Ctrl+";
  if (chord.modifiers.alt) out += "Alt+";
  if (chord.modifiers.shift) out += "Shift+";
  if (chord.modifiers.meta) out += "Meta+";
  out += KeyDisplayName(chord.key);
  return out;
}

std::string CommandRegistry::FormatBinding(const KeyBinding& binding) {
  const KeyBinding norm = NormalizeBinding(binding);
  if (norm.IsEmpty()) {
    return {};
  }
  if (norm.IsDoubleTap()) {
    const std::string key_label = KeyDisplayName(norm.first.key);
    if (key_label.empty()) {
      return {};
    }
    return IsMacOsDesktop() ? (key_label + key_label) : (key_label + " " + key_label);
  }
  std::string first_str = FormatShortcut(norm.first);
  if (norm.IsTwoChord()) {
    return first_str + " " + FormatShortcut(*norm.second);
  }
  return first_str;
}

std::string CommandRegistry::SerializeBinding(const KeyBinding& binding) {
  const KeyBinding norm = NormalizeBinding(binding);
  if (norm.IsEmpty()) {
    return {};
  }
  if (norm.IsDoubleTap()) {
    const std::string tok = KeySerializeToken(norm.first.key);
    return tok.empty() ? std::string{} : ("Double" + tok);
  }
  std::string first_str = SerializeChord(norm.first);
  if (first_str.empty()) {
    return {};
  }
  if (norm.IsTwoChord()) {
    const std::string second_str = SerializeChord(*norm.second);
    if (second_str.empty()) {
      return first_str;
    }
    return first_str + " " + second_str;
  }
  return first_str;
}

std::optional<KeyBinding> CommandRegistry::ParseBinding(std::string_view text) {
  text = TrimAscii(text);
  if (text.empty()) {
    return std::nullopt;
  }
  const std::string low = LowerAscii(text);
  if (low.starts_with("double")) {
    const Key mod_key = ParseKeyToken(text.substr(6));
    if (IsModifierKey(mod_key)) {
      return KeyBinding::DoubleTap(mod_key);
    }
    return std::nullopt;
  }
  const std::size_t space = text.find(' ');
  if (space != std::string_view::npos) {
    const auto first = ParseChord(text.substr(0, space));
    const auto second = ParseChord(text.substr(space + 1));
    if (first && second) {
      return KeyBinding::Sequence(*first, *second);
    }
    return std::nullopt;
  }
  if (const auto single = ParseChord(text)) {
    return KeyBinding::Chord(single->key, single->modifiers);
  }
  return std::nullopt;
}

namespace detail {

void CommandInternal::SetKeymapChangeCallback(CommandRegistry& registry, std::function<void()> callback) {
  std::lock_guard lock(registry.impl_->mutex);
  registry.impl_->on_keymap_changed = std::move(callback);
}

void CommandInternal::LoadUserBindings(CommandRegistry& registry,
    std::map<std::string, std::vector<KeyBinding>, std::less<>> overrides) {
  for (auto& [cmd_id, list] : overrides) {
    (void)cmd_id;
    for (auto& b : list) {
      b = NormalizeBinding(b);
    }
    std::erase_if(list, [](const KeyBinding& b) { return b.IsEmpty(); });
  }
  {
    std::lock_guard lock(registry.impl_->mutex);
    registry.impl_->user_overrides = std::move(overrides);
  }
  registry.impl_->BumpRevision();
}

void CommandInternal::SetShortcutDispatchSuppressed(CommandRegistry& registry, bool suppressed) {
  if (suppressed) {
    registry.impl_->dispatch_suppressed.fetch_add(1, std::memory_order_acq_rel);
    registry.ClearPendingShortcutState();
  } else {
    int prev = registry.impl_->dispatch_suppressed.load(std::memory_order_acquire);
    while (prev > 0 &&
           !registry.impl_->dispatch_suppressed.compare_exchange_weak(prev, prev - 1, std::memory_order_acq_rel)) {
    }
  }
}

bool CommandInternal::IsShortcutDispatchSuppressed(const CommandRegistry& registry) {
  return registry.impl_->dispatch_suppressed.load(std::memory_order_acquire) > 0;
}

std::vector<KeyChord> CommandInternal::CollectMenuBarBoundChords(const CommandRegistry& commands,
    const MenuRegistry& menus) {
  std::vector<KeyChord> bound_chords;
  const auto cmd_ctx = commands.ContextSnapshot();
  std::lock_guard lock(commands.impl_->mutex);
  for (const auto& menu_desc : menus.AllMenus()) {
    for (const auto& contrib : menus.ItemsInMenu(menu_desc.id)) {
      if (!contrib.when.empty() && !cmd_ctx.EvaluateWhen(contrib.when)) {
        continue;
      }
      if (contrib.command_id.empty()) {
        continue;
      }
      const auto [bindings, source] = commands.impl_->ResolveBindingsLocked(contrib.command_id, nullptr);
      (void)source;
      for (const auto& b : bindings) {
        if (!b.IsSingleChord()) {
          continue;
        }
        if (std::find(bound_chords.begin(), bound_chords.end(), b.first) == bound_chords.end()) {
          bound_chords.push_back(b.first);
        }
        break;
      }
    }
  }
  return bound_chords;
}

} // namespace detail

} // namespace huxerui::ide
