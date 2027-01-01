#include <huxerui/ide/command.h>

#include "core/runtime_internal.h"

#include <memory>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
#include <huxerui/codeeditor.h>
#endif

namespace huxerui::ide::detail {
namespace {

constexpr bool IsMacOsDesktop() noexcept {
#if defined(__APPLE__) && !(defined(TARGET_OS_IOS) && TARGET_OS_IOS)
  return true;
#else
  return false;
#endif
}

KeyModifiers Primary(bool shift = false, bool alt = false) noexcept {
  return CommandRegistry::PrimaryModifier(shift, alt);
}

KeyBinding Chord(Key key, KeyModifiers mods = {}) noexcept {
  return KeyBinding::Chord(key, mods);
}

KeyBinding Seq(KeyChord a, KeyChord b) noexcept {
  return KeyBinding::Sequence(a, b);
}

KeymapPreset BuildJetBrainsPreset() {
  KeymapPreset p;
  p.id = "jetbrains";
  p.display_name = "JetBrains";
  p.description = "IntelliJ IDEA / CLion / Android Studio keymap (Double Shift, Cmd/Ctrl+B, Shift+F6, F7/F8).";
  p.editor_style = EditorKeymapStyle::JetBrains;
  auto& b = p.bindings;

  if constexpr (IsMacOsDesktop()) {
    // Palettes & Navigation
    b["ide.quickOpen"] = {KeyBinding::DoubleTap(Key::ShiftLeft), Chord(Key::O, Primary(true))};
    b["ide.commandPalette"] = {Chord(Key::A, Primary(true))};
    b["ide.file.openRecent"] = {Chord(Key::E, Primary())};
    b["ide.nav.workspaceSymbols"] = {Chord(Key::O, Primary())};
    b["ide.nav.gotoSymbol"] = {Chord(Key::F12, Primary())};
    b["ide.edit.gotoLine"] = {Chord(Key::L, Primary())};
    b["ide.nav.back"] = {Chord(Key::BracketLeft, Primary()), Chord(Key::ArrowLeft, Primary(false, true))};
    b["ide.nav.forward"] = {Chord(Key::BracketRight, Primary()), Chord(Key::ArrowRight, Primary(false, true))};

    // File & Editing
    b["ide.file.newDraft"] = {Chord(Key::N, Primary())};
    b["ide.file.save"] = {Chord(Key::S, Primary())};
    b["ide.file.saveAll"] = {Chord(Key::S, Primary(false, true))};
    b["ide.file.close"] = {Chord(Key::W, Primary())};
    b["ide.file.reopenClosed"] = {Chord(Key::T, Primary(true))};
    b["ide.edit.find"] = {Chord(Key::F, Primary())};
    b["ide.edit.replace"] = {Chord(Key::R, Primary())};
    b["ide.edit.findNext"] = {Chord(Key::G, Primary()), Chord(Key::F3)};
    b["ide.edit.findPrevious"] = {Chord(Key::G, Primary(true)), Chord(Key::F3, KeyModifiers{.shift = true})};
    b["ide.search.findInFiles"] = {Chord(Key::F, Primary(true))};

    // Language Intelligence
    b["ide.language.complete"] = {Chord(Key::Space, KeyModifiers{.control = true})};
    b["ide.language.signatureHelp"] = {Chord(Key::P, Primary())};
    b["ide.language.gotoDefinition"] = {Chord(Key::B, Primary())};
    b["ide.language.gotoImplementation"] = {Chord(Key::B, Primary(false, true))};
    b["ide.language.gotoTypeDefinition"] = {Chord(Key::B, Primary(true))};
    b["ide.language.switchSourceHeader"] = {Chord(Key::O, KeyModifiers{.alt = true})};
    b["ide.language.callHierarchy"] = {Chord(Key::H, KeyModifiers{.control = true, .alt = true})};
    b["ide.language.findReferences"] = {Chord(Key::F7, KeyModifiers{.alt = true})};
    b["ide.language.rename"] = {Chord(Key::F6, KeyModifiers{.shift = true})};
    b["ide.language.codeActions"] = {Chord(Key::Enter, KeyModifiers{.alt = true})};
    b["ide.language.formatDocument"] = {Chord(Key::L, Primary(false, true))};

    // Build, Run & Debug
    b["ide.project.build"] = {Chord(Key::F9, Primary())};
    b["ide.project.run"] = {Chord(Key::R, KeyModifiers{.control = true})};
    b["ide.project.stop"] = {Chord(Key::F2, Primary())};
    b["ide.debug.start"] = {Chord(Key::D, KeyModifiers{.control = true})};
    b["ide.debug.stop"] = {Chord(Key::F2, Primary(true))};
    b["ide.debug.restart"] = {Chord(Key::R, Primary(false, true))};
    b["ide.debug.pause"] = {Chord(Key::F6, KeyModifiers{})};
    b["ide.debug.stepOver"] = {Chord(Key::F8, KeyModifiers{})};
    b["ide.debug.stepInto"] = {Chord(Key::F7, KeyModifiers{})};
    b["ide.debug.stepOut"] = {Chord(Key::F8, KeyModifiers{.shift = true})};
    b["ide.debug.toggleBreakpoint"] = {Chord(Key::F8, Primary())};

    // Git Hunks
    b["ide.git.nextChange"] = {Chord(Key::ArrowDown, KeyModifiers{.shift = true, .control = true, .alt = true})};
    b["ide.git.prevChange"] = {Chord(Key::ArrowUp, KeyModifiers{.shift = true, .control = true, .alt = true})};

    // Tool Windows, Splits & Settings
    b["ide.view.toggleLeftZone"] = {Chord(Key::Digit1, Primary())};
    b["ide.view.toggleRightZone"] = {Chord(Key::Digit2, Primary())};
    b["ide.view.toggleBottomZone"] = {Chord(Key::Digit4, Primary())};
    b["ide.explorer.focus"] = {Chord(Key::E, Primary(true))};
    b["ide.git.focus"] = {Chord(Key::Digit9, Primary())};
    b["ide.panel.problems"] = {Chord(Key::Digit6, Primary())};
    b["ide.panel.outline"] = {Chord(Key::Digit7, Primary())};
    b["ide.panel.extensions"] = {Chord(Key::X, Primary(true))};
    b["ide.terminal.toggle"] = {Chord(Key::F12, KeyModifiers{.alt = true})};
    b["ide.view.settings"] = {Chord(Key::Comma, Primary())};
    b["ide.view.keymaps"] = {Chord(Key::Comma, Primary(false, true))};
    b["ide.view.toggleWordWrap"] = {Chord(Key::Z, KeyModifiers{.alt = true})};
    b["ide.view.zoomIn"] = {Chord(Key::Equal, Primary())};
    b["ide.view.zoomOut"] = {Chord(Key::Minus, Primary())};
    b["ide.view.zoomReset"] = {Chord(Key::Digit0, Primary())};

    // Editor Splits & Tabs
    b["ide.editor.splitRight"] = {Chord(Key::Backslash, Primary())};
    b["ide.editor.splitDown"] = {Chord(Key::Backslash, Primary(false, true))};
    b["ide.editor.focusGroup1"] = {Chord(Key::Digit1, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.focusGroup2"] = {Chord(Key::Digit2, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.focusGroup3"] = {Chord(Key::Digit3, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.focusNextGroup"] = {Chord(Key::ArrowRight, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.focusPreviousGroup"] = {Chord(Key::ArrowLeft, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.nextTab"] = {Chord(Key::ArrowRight, KeyModifiers{.control = true})};
    b["ide.editor.previousTab"] = {Chord(Key::ArrowLeft, KeyModifiers{.control = true})};
  } else {
    // Palettes & Navigation (Windows / Linux / Web JetBrains Default)
    b["ide.quickOpen"] = {KeyBinding::DoubleTap(Key::ShiftLeft), Chord(Key::N, KeyModifiers{.shift = true, .control = true})};
    b["ide.commandPalette"] = {Chord(Key::A, KeyModifiers{.shift = true, .control = true})};
    b["ide.file.openRecent"] = {Chord(Key::E, KeyModifiers{.control = true})};
    b["ide.nav.workspaceSymbols"] = {Chord(Key::N, KeyModifiers{.control = true})};
    b["ide.nav.gotoSymbol"] = {Chord(Key::F12, KeyModifiers{.control = true})};
    b["ide.edit.gotoLine"] = {Chord(Key::G, KeyModifiers{.control = true})};
    b["ide.nav.back"] = {Chord(Key::ArrowLeft, KeyModifiers{.control = true, .alt = true})};
    b["ide.nav.forward"] = {Chord(Key::ArrowRight, KeyModifiers{.control = true, .alt = true})};

    // File & Editing
    b["ide.file.newDraft"] = {Chord(Key::Insert, KeyModifiers{.control = true, .alt = true})};
    b["ide.file.save"] = {Chord(Key::S, KeyModifiers{.control = true})};
    b["ide.file.saveAll"] = {Chord(Key::S, KeyModifiers{.shift = true, .control = true})};
    b["ide.file.close"] = {Chord(Key::F4, KeyModifiers{.control = true}), Chord(Key::W, KeyModifiers{.control = true})};
    b["ide.file.reopenClosed"] = {Chord(Key::T, KeyModifiers{.shift = true, .control = true})};
    b["ide.edit.find"] = {Chord(Key::F, KeyModifiers{.control = true})};
    b["ide.edit.replace"] = {Chord(Key::R, KeyModifiers{.control = true})};
    b["ide.edit.findNext"] = {Chord(Key::F3)};
    b["ide.edit.findPrevious"] = {Chord(Key::F3, KeyModifiers{.shift = true})};
    b["ide.search.findInFiles"] = {Chord(Key::F, KeyModifiers{.shift = true, .control = true})};

    // Language Intelligence
    b["ide.language.complete"] = {Chord(Key::Space, KeyModifiers{.control = true})};
    b["ide.language.signatureHelp"] = {Chord(Key::P, KeyModifiers{.control = true})};
    b["ide.language.gotoDefinition"] = {Chord(Key::B, KeyModifiers{.control = true})};
    b["ide.language.gotoImplementation"] = {Chord(Key::B, KeyModifiers{.control = true, .alt = true})};
    b["ide.language.gotoTypeDefinition"] = {Chord(Key::B, KeyModifiers{.shift = true, .control = true})};
    b["ide.language.switchSourceHeader"] = {Chord(Key::O, KeyModifiers{.alt = true})};
    b["ide.language.callHierarchy"] = {Chord(Key::H, KeyModifiers{.control = true, .alt = true})};
    b["ide.language.findReferences"] = {Chord(Key::F7, KeyModifiers{.alt = true})};
    b["ide.language.rename"] = {Chord(Key::F6, KeyModifiers{.shift = true})};
    b["ide.language.codeActions"] = {Chord(Key::Enter, KeyModifiers{.alt = true})};
    b["ide.language.formatDocument"] = {Chord(Key::L, KeyModifiers{.control = true, .alt = true})};

    // Build, Run & Debug
    b["ide.project.build"] = {Chord(Key::F9, KeyModifiers{.control = true})};
    b["ide.project.run"] = {Chord(Key::F10, KeyModifiers{.shift = true})};
    b["ide.project.stop"] = {Chord(Key::F2, KeyModifiers{.control = true})};
    b["ide.debug.start"] = {Chord(Key::F9, KeyModifiers{.shift = true})};
    b["ide.debug.stop"] = {Chord(Key::F2, KeyModifiers{.shift = true, .control = true})};
    b["ide.debug.restart"] = {Chord(Key::F5, KeyModifiers{.control = true})};
    b["ide.debug.pause"] = {Chord(Key::F6, KeyModifiers{})};
    b["ide.debug.stepOver"] = {Chord(Key::F8, KeyModifiers{})};
    b["ide.debug.stepInto"] = {Chord(Key::F7, KeyModifiers{})};
    b["ide.debug.stepOut"] = {Chord(Key::F8, KeyModifiers{.shift = true})};
    b["ide.debug.toggleBreakpoint"] = {Chord(Key::F8, KeyModifiers{.control = true})};

    // Git Hunks
    b["ide.git.nextChange"] = {Chord(Key::ArrowDown, KeyModifiers{.shift = true, .control = true, .alt = true})};
    b["ide.git.prevChange"] = {Chord(Key::ArrowUp, KeyModifiers{.shift = true, .control = true, .alt = true})};

    // Tool Windows, Splits & Settings
    b["ide.view.toggleLeftZone"] = {Chord(Key::Digit1, KeyModifiers{.alt = true})};
    b["ide.view.toggleRightZone"] = {Chord(Key::Digit2, KeyModifiers{.alt = true})};
    b["ide.view.toggleBottomZone"] = {Chord(Key::Digit4, KeyModifiers{.alt = true})};
    b["ide.explorer.focus"] = {Chord(Key::E, KeyModifiers{.shift = true, .control = true})};
    b["ide.git.focus"] = {Chord(Key::Digit9, KeyModifiers{.alt = true})};
    b["ide.panel.problems"] = {Chord(Key::Digit6, KeyModifiers{.alt = true})};
    b["ide.panel.outline"] = {Chord(Key::Digit7, KeyModifiers{.alt = true})};
    b["ide.panel.extensions"] = {Chord(Key::X, KeyModifiers{.shift = true, .control = true})};
    b["ide.terminal.toggle"] = {Chord(Key::F12, KeyModifiers{.alt = true})};
    b["ide.view.settings"] = {Chord(Key::S, KeyModifiers{.control = true, .alt = true})};
    b["ide.view.keymaps"] = {Chord(Key::Comma, KeyModifiers{.control = true, .alt = true})};
    b["ide.view.toggleWordWrap"] = {Chord(Key::Z, KeyModifiers{.alt = true})};
    b["ide.view.zoomIn"] = {Chord(Key::Equal, KeyModifiers{.control = true})};
    b["ide.view.zoomOut"] = {Chord(Key::Minus, KeyModifiers{.control = true})};
    b["ide.view.zoomReset"] = {Chord(Key::Digit0, KeyModifiers{.control = true})};

    // Editor Splits & Tabs
    b["ide.editor.splitRight"] = {Chord(Key::Backslash, KeyModifiers{.control = true})};
    b["ide.editor.splitDown"] = {Chord(Key::Backslash, KeyModifiers{.control = true, .alt = true})};
    b["ide.editor.focusGroup1"] = {Chord(Key::Digit1, KeyModifiers{.control = true})};
    b["ide.editor.focusGroup2"] = {Chord(Key::Digit2, KeyModifiers{.control = true})};
    b["ide.editor.focusGroup3"] = {Chord(Key::Digit3, KeyModifiers{.control = true})};
    b["ide.editor.focusNextGroup"] = {Chord(Key::ArrowRight, KeyModifiers{.shift = true, .control = true, .alt = true})};
    b["ide.editor.focusPreviousGroup"] = {Chord(Key::ArrowLeft, KeyModifiers{.shift = true, .control = true, .alt = true})};
    b["ide.editor.nextTab"] = {Chord(Key::ArrowRight, KeyModifiers{.alt = true})};
    b["ide.editor.previousTab"] = {Chord(Key::ArrowLeft, KeyModifiers{.alt = true})};
  }
  return p;
}

KeymapPreset BuildVsCodePreset() {
  KeymapPreset p;
  p.id = "vscode";
  p.display_name = "VS Code";
  p.description = "Visual Studio Code keymap (Cmd/Ctrl+P, F12, F2, F5/F10/F11, Cmd/Ctrl+K Cmd/Ctrl+S).";
  p.editor_style = EditorKeymapStyle::VSCode;
  auto& b = p.bindings;

  b["ide.quickOpen"] = {Chord(Key::P, Primary())};
  b["ide.commandPalette"] = {Chord(Key::P, Primary(true)), Chord(Key::F1, KeyModifiers{})};
  b["ide.file.openRecent"] = {IsMacOsDesktop() ? Chord(Key::R, KeyModifiers{.control = true})
                                               : Chord(Key::R, KeyModifiers{.control = true, .alt = true})};
  b["ide.nav.gotoSymbol"] = {Chord(Key::O, Primary(true))};
  b["ide.nav.workspaceSymbols"] = {Chord(Key::T, Primary())};
  b["ide.edit.gotoLine"] = {Chord(Key::G, KeyModifiers{.control = true})};
  b["ide.nav.back"] = {IsMacOsDesktop() ? Chord(Key::Minus, KeyModifiers{.control = true})
                                        : Chord(Key::ArrowLeft, KeyModifiers{.alt = true})};
  b["ide.nav.forward"] = {IsMacOsDesktop() ? Chord(Key::Minus, KeyModifiers{.shift = true, .control = true})
                                           : Chord(Key::ArrowRight, KeyModifiers{.alt = true})};

  b["ide.file.newDraft"] = {Chord(Key::N, Primary())};
  b["ide.file.save"] = {Chord(Key::S, Primary())};
  b["ide.file.saveAll"] = {Chord(Key::S, Primary(false, true))};
  b["ide.file.close"] = {Chord(Key::W, Primary())};
  b["ide.file.reopenClosed"] = {Chord(Key::T, Primary(true))};
  b["ide.edit.find"] = {Chord(Key::F, Primary())};
  b["ide.edit.replace"] = {IsMacOsDesktop() ? Chord(Key::F, Primary(false, true))
                                            : Chord(Key::H, KeyModifiers{.control = true})};
  b["ide.edit.findNext"] = {Chord(Key::F3)};
  b["ide.edit.findPrevious"] = {Chord(Key::F3, KeyModifiers{.shift = true})};
  b["ide.search.findInFiles"] = {Chord(Key::F, Primary(true))};

  b["ide.language.complete"] = {Chord(Key::Space, KeyModifiers{.control = true})};
  b["ide.language.signatureHelp"] = {Chord(Key::Space, Primary(true))};
  b["ide.language.gotoDefinition"] = {Chord(Key::F12, KeyModifiers{})};
  b["ide.language.gotoImplementation"] = {Chord(Key::F12, Primary())};
  b["ide.language.gotoTypeDefinition"] = {Chord(Key::F12, Primary(true))};
  b["ide.language.switchSourceHeader"] = {Chord(Key::O, KeyModifiers{.alt = true})};
  b["ide.language.callHierarchy"] = {Chord(Key::H, KeyModifiers{.shift = true, .alt = true})};
  b["ide.language.findReferences"] = {Chord(Key::F12, KeyModifiers{.shift = true})};
  b["ide.language.rename"] = {Chord(Key::F2, KeyModifiers{})};
  b["ide.language.codeActions"] = {Chord(Key::Period, Primary())};
  b["ide.language.formatDocument"] = {Chord(Key::F, KeyModifiers{.shift = true, .alt = true})};

  b["ide.project.build"] = {Chord(Key::B, Primary(true))};
  b["ide.project.run"] = {Chord(Key::F5, KeyModifiers{.control = true})};
  b["ide.project.stop"] = {Chord(Key::Period, Primary(false, true))};
  b["ide.debug.start"] = {Chord(Key::F5, KeyModifiers{})};
  b["ide.debug.stop"] = {Chord(Key::F5, KeyModifiers{.shift = true})};
  b["ide.debug.restart"] = {Chord(Key::F5, Primary(true))};
  b["ide.debug.pause"] = {Chord(Key::F6, KeyModifiers{})};
  b["ide.debug.stepOver"] = {Chord(Key::F10, KeyModifiers{})};
  b["ide.debug.stepInto"] = {Chord(Key::F11, KeyModifiers{})};
  b["ide.debug.stepOut"] = {Chord(Key::F11, KeyModifiers{.shift = true})};
  b["ide.debug.toggleBreakpoint"] = {Chord(Key::F9, KeyModifiers{})};

  b["ide.git.nextChange"] = {Chord(Key::F5, KeyModifiers{.alt = true})};
  b["ide.git.prevChange"] = {Chord(Key::F5, KeyModifiers{.shift = true, .alt = true})};

  b["ide.view.toggleLeftZone"] = {Chord(Key::B, Primary())};
  b["ide.view.toggleRightZone"] = {Chord(Key::B, Primary(false, true))};
  b["ide.view.toggleBottomZone"] = {Chord(Key::J, Primary())};
  b["ide.explorer.focus"] = {Chord(Key::E, Primary(true))};
  b["ide.git.focus"] = {Chord(Key::G, Primary(true))};
  b["ide.panel.problems"] = {Chord(Key::M, Primary(true))};
  b["ide.panel.extensions"] = {Chord(Key::X, Primary(true))};
  b["ide.terminal.toggle"] = {Chord(Key::Backquote, KeyModifiers{.control = true})};
  b["ide.view.settings"] = {Chord(Key::Comma, Primary())};
  b["ide.view.keymaps"] = {Seq(KeyChord{Key::K, Primary()}, KeyChord{Key::S, Primary()})};
  b["ide.view.toggleWordWrap"] = {Chord(Key::Z, KeyModifiers{.alt = true})};
  b["ide.view.zoomIn"] = {Chord(Key::Equal, Primary())};
  b["ide.view.zoomOut"] = {Chord(Key::Minus, Primary())};
  b["ide.view.zoomReset"] = {Chord(Key::Digit0, Primary())};

  b["ide.editor.splitRight"] = {Chord(Key::Backslash, Primary())};
  b["ide.editor.splitDown"] = {Chord(Key::Backslash, Primary(false, true))};
  b["ide.editor.focusGroup1"] = {Chord(Key::Digit1, Primary())};
  b["ide.editor.focusGroup2"] = {Chord(Key::Digit2, Primary())};
  b["ide.editor.focusGroup3"] = {Chord(Key::Digit3, Primary())};
  b["ide.editor.focusNextGroup"] = {Chord(Key::ArrowRight, Primary(false, true))};
  b["ide.editor.focusPreviousGroup"] = {Chord(Key::ArrowLeft, Primary(false, true))};
  b["ide.editor.nextTab"] = {Chord(Key::PageDown, Primary())};
  b["ide.editor.previousTab"] = {Chord(Key::PageUp, Primary())};

  return p;
}

KeymapPreset BuildXcodePreset() {
  KeymapPreset p;
  p.id = "xcode";
  p.display_name = "Xcode";
  p.description = "Apple Xcode keymap (Shift+Cmd+O Open Quickly, Cmd+B Build, Cmd+R Run, Cmd+\\ Breakpoint).";
  p.editor_style = EditorKeymapStyle::Xcode;
  auto& b = p.bindings;

  b["ide.quickOpen"] = {Chord(Key::O, Primary(true))};
  b["ide.commandPalette"] = {Chord(Key::A, Primary(true))};
  b["ide.file.openRecent"] = {IsMacOsDesktop() ? Chord(Key::E, KeyModifiers{.control = true, .meta = true})
                                               : Chord(Key::E, KeyModifiers{.shift = true, .control = true})};
  b["ide.nav.gotoSymbol"] = {IsMacOsDesktop() ? Chord(Key::Digit6, KeyModifiers{.control = true})
                                              : Chord(Key::O, KeyModifiers{.control = true, .alt = true})};
  b["ide.nav.workspaceSymbols"] = {Chord(Key::D, Primary(true))};
  b["ide.edit.gotoLine"] = {Chord(Key::L, Primary())};
  b["ide.nav.back"] = {IsMacOsDesktop() ? Chord(Key::ArrowLeft, KeyModifiers{.control = true, .meta = true})
                                        : Chord(Key::ArrowLeft, KeyModifiers{.alt = true})};
  b["ide.nav.forward"] = {IsMacOsDesktop() ? Chord(Key::ArrowRight, KeyModifiers{.control = true, .meta = true})
                                           : Chord(Key::ArrowRight, KeyModifiers{.alt = true})};

  b["ide.file.newDraft"] = {Chord(Key::N, Primary())};
  b["ide.file.save"] = {Chord(Key::S, Primary())};
  b["ide.file.saveAll"] = {Chord(Key::S, Primary(false, true))};
  b["ide.file.close"] = {Chord(Key::W, Primary())};
  b["ide.file.reopenClosed"] = {Chord(Key::T, Primary(true))};
  b["ide.edit.find"] = {Chord(Key::F, Primary())};
  b["ide.edit.replace"] = {Chord(Key::F, Primary(false, true))};
  b["ide.edit.findNext"] = {Chord(Key::G, Primary()), Chord(Key::F3)};
  b["ide.edit.findPrevious"] = {Chord(Key::G, Primary(true)), Chord(Key::F3, KeyModifiers{.shift = true})};
  b["ide.search.findInFiles"] = {Chord(Key::F, Primary(true))};

  b["ide.language.complete"] = {Chord(Key::Space, KeyModifiers{.control = true})};
  b["ide.language.signatureHelp"] = {Chord(Key::Space, Primary(true))};
  b["ide.language.gotoDefinition"] = {IsMacOsDesktop() ? Chord(Key::J, KeyModifiers{.control = true, .meta = true})
                                                       : Chord(Key::F12, KeyModifiers{})};
  b["ide.language.gotoImplementation"] = {IsMacOsDesktop()
                                              ? Chord(Key::J, KeyModifiers{.shift = true, .control = true, .meta = true})
                                              : Chord(Key::F12, KeyModifiers{.control = true})};
  b["ide.language.gotoTypeDefinition"] = {Chord(Key::F12, Primary(true))};
  b["ide.language.switchSourceHeader"] = {IsMacOsDesktop()
                                              ? Chord(Key::ArrowUp, KeyModifiers{.control = true, .meta = true})
                                              : Chord(Key::O, KeyModifiers{.alt = true})};
  b["ide.language.callHierarchy"] = {IsMacOsDesktop() ? Chord(Key::H, KeyModifiers{.control = true, .meta = true})
                                                      : Chord(Key::H, KeyModifiers{.shift = true, .alt = true})};
  b["ide.language.findReferences"] = {Chord(Key::F12, KeyModifiers{.shift = true})};
  b["ide.language.rename"] = {IsMacOsDesktop() ? Chord(Key::E, KeyModifiers{.shift = true, .control = true, .meta = true})
                                               : Chord(Key::F2, KeyModifiers{})};
  b["ide.language.codeActions"] = {Chord(Key::Enter, KeyModifiers{.alt = true})};
  b["ide.language.formatDocument"] = {IsMacOsDesktop() ? Chord(Key::I, KeyModifiers{.control = true})
                                                       : Chord(Key::F, KeyModifiers{.shift = true, .alt = true})};

  b["ide.project.build"] = {Chord(Key::B, Primary())};
  b["ide.project.run"] = {Chord(Key::R, Primary())};
  b["ide.project.stop"] = {Chord(Key::Period, Primary())};
  b["ide.debug.start"] = {Chord(Key::Y, Primary())};
  b["ide.debug.stop"] = {Chord(Key::Period, Primary(true))};
  b["ide.debug.restart"] = {Chord(Key::R, Primary(false, true))};
  b["ide.debug.pause"] = {Chord(Key::Y, KeyModifiers{.control = true, .alt = !IsMacOsDesktop(), .meta = IsMacOsDesktop()})};
  b["ide.debug.stepOver"] = {Chord(Key::F6, KeyModifiers{})};
  b["ide.debug.stepInto"] = {Chord(Key::F7, KeyModifiers{})};
  b["ide.debug.stepOut"] = {Chord(Key::F8, KeyModifiers{})};
  b["ide.debug.toggleBreakpoint"] = {Chord(Key::Backslash, Primary())};

  b["ide.git.nextChange"] = {Chord(Key::F5, KeyModifiers{.alt = true})};
  b["ide.git.prevChange"] = {Chord(Key::F5, KeyModifiers{.shift = true, .alt = true})};

  b["ide.view.toggleLeftZone"] = {Chord(Key::Digit0, Primary())};
  b["ide.view.toggleRightZone"] = {Chord(Key::Digit0, Primary(false, true))};
  b["ide.view.toggleBottomZone"] = {Chord(Key::Y, Primary(true))};
  b["ide.explorer.focus"] = {Chord(Key::Digit1, Primary())};
  b["ide.git.focus"] = {Chord(Key::Digit2, Primary())};
  b["ide.panel.problems"] = {Chord(Key::Digit5, Primary())};
  b["ide.panel.extensions"] = {Chord(Key::X, Primary(true))};
  b["ide.terminal.toggle"] = {Chord(Key::Backquote, KeyModifiers{.control = true})};
  b["ide.view.settings"] = {Chord(Key::Comma, Primary())};
  b["ide.view.keymaps"] = {Chord(Key::Comma, Primary(false, true))};
  b["ide.view.toggleWordWrap"] = {Chord(Key::Z, KeyModifiers{.alt = true})};
  b["ide.view.zoomIn"] = {Chord(Key::Equal, Primary())};
  b["ide.view.zoomOut"] = {Chord(Key::Minus, Primary())};
  b["ide.view.zoomReset"] = {IsMacOsDesktop() ? Chord(Key::Digit0, KeyModifiers{.control = true, .meta = true})
                                              : Chord(Key::Digit0, KeyModifiers{.shift = true, .control = true, .alt = true})};

  b["ide.editor.splitRight"] = {Chord(Key::Backslash, Primary(false, true))};
  b["ide.editor.splitDown"] = {Chord(Key::Backslash, Primary(true))};
  b["ide.editor.focusGroup1"] = {Chord(Key::Digit1, Primary(false, true))};
  b["ide.editor.focusGroup2"] = {Chord(Key::Digit2, Primary(false, true))};
  b["ide.editor.focusGroup3"] = {Chord(Key::Digit3, Primary(false, true))};
  b["ide.editor.focusNextGroup"] = {Chord(Key::ArrowRight, Primary(false, true))};
  b["ide.editor.focusPreviousGroup"] = {Chord(Key::ArrowLeft, Primary(false, true))};
  b["ide.editor.nextTab"] = {Chord(Key::PageDown, Primary())};
  b["ide.editor.previousTab"] = {Chord(Key::PageUp, Primary())};

  return p;
}

KeymapPreset BuildSublimePreset() {
  KeymapPreset p;
  p.id = "sublime";
  p.display_name = "Sublime Text";
  p.description = "Sublime Text keymap (Cmd/Ctrl+P Goto Anything, Cmd/Ctrl+R Symbol, Cmd/Ctrl+K B Sidebar).";
  p.editor_style = EditorKeymapStyle::Sublime;
  auto& b = p.bindings;

  b["ide.quickOpen"] = {Chord(Key::P, Primary())};
  b["ide.commandPalette"] = {Chord(Key::P, Primary(true))};
  b["ide.file.openRecent"] = {IsMacOsDesktop() ? Chord(Key::R, KeyModifiers{.control = true, .meta = true})
                                               : Chord(Key::R, KeyModifiers{.control = true, .alt = true})};
  b["ide.nav.gotoSymbol"] = {Chord(Key::R, Primary())};
  b["ide.nav.workspaceSymbols"] = {Chord(Key::R, Primary(true))};
  b["ide.edit.gotoLine"] = {Chord(Key::G, KeyModifiers{.control = true})};
  b["ide.nav.back"] = {IsMacOsDesktop() ? Chord(Key::Minus, KeyModifiers{.control = true})
                                        : Chord(Key::ArrowLeft, KeyModifiers{.alt = true})};
  b["ide.nav.forward"] = {IsMacOsDesktop() ? Chord(Key::Minus, KeyModifiers{.shift = true, .control = true})
                                           : Chord(Key::ArrowRight, KeyModifiers{.alt = true})};

  b["ide.file.newDraft"] = {Chord(Key::N, Primary())};
  b["ide.file.save"] = {Chord(Key::S, Primary())};
  b["ide.file.saveAll"] = {Chord(Key::S, Primary(false, true))};
  b["ide.file.close"] = {Chord(Key::W, Primary())};
  b["ide.file.reopenClosed"] = {Chord(Key::T, Primary(true))};
  b["ide.edit.find"] = {Chord(Key::F, Primary())};
  b["ide.edit.replace"] = {IsMacOsDesktop() ? Chord(Key::F, Primary(false, true))
                                            : Chord(Key::H, KeyModifiers{.control = true})};
  b["ide.edit.findNext"] = {Chord(Key::F3)};
  b["ide.edit.findPrevious"] = {Chord(Key::F3, KeyModifiers{.shift = true})};
  b["ide.search.findInFiles"] = {Chord(Key::F, Primary(true))};

  b["ide.language.complete"] = {Chord(Key::Space, KeyModifiers{.control = true})};
  b["ide.language.signatureHelp"] = {Chord(Key::Space, Primary(true))};
  b["ide.language.gotoDefinition"] = {Chord(Key::F12, KeyModifiers{})};
  b["ide.language.gotoImplementation"] = {Chord(Key::F12, Primary())};
  b["ide.language.gotoTypeDefinition"] = {Chord(Key::F12, Primary(true))};
  b["ide.language.switchSourceHeader"] = {Chord(Key::O, KeyModifiers{.alt = true})};
  b["ide.language.callHierarchy"] = {Chord(Key::H, KeyModifiers{.shift = true, .alt = true})};
  b["ide.language.findReferences"] = {Chord(Key::F12, KeyModifiers{.shift = true})};
  b["ide.language.rename"] = {Chord(Key::F2, KeyModifiers{})};
  b["ide.language.codeActions"] = {Chord(Key::Enter, KeyModifiers{.alt = true})};
  b["ide.language.formatDocument"] = {Chord(Key::F, KeyModifiers{.shift = true, .alt = true})};

  b["ide.project.build"] = {Chord(Key::B, Primary())};
  b["ide.project.run"] = {Chord(Key::B, Primary(true))};
  b["ide.project.stop"] = {Chord(Key::Period, Primary())};
  b["ide.debug.start"] = {Chord(Key::F5, KeyModifiers{})};
  b["ide.debug.stop"] = {Chord(Key::F5, KeyModifiers{.shift = true})};
  b["ide.debug.restart"] = {Chord(Key::F5, Primary(true))};
  b["ide.debug.pause"] = {Chord(Key::F6, KeyModifiers{})};
  b["ide.debug.stepOver"] = {Chord(Key::F10, KeyModifiers{})};
  b["ide.debug.stepInto"] = {Chord(Key::F11, KeyModifiers{})};
  b["ide.debug.stepOut"] = {Chord(Key::F11, KeyModifiers{.shift = true})};
  b["ide.debug.toggleBreakpoint"] = {Chord(Key::F9, KeyModifiers{})};

  b["ide.git.nextChange"] = {Chord(Key::F5, KeyModifiers{.alt = true})};
  b["ide.git.prevChange"] = {Chord(Key::F5, KeyModifiers{.shift = true, .alt = true})};

  b["ide.view.toggleLeftZone"] = {Seq(KeyChord{Key::K, Primary()}, KeyChord{Key::B, Primary()})};
  b["ide.view.toggleRightZone"] = {Chord(Key::B, Primary(false, true))};
  b["ide.view.toggleBottomZone"] = {Chord(Key::J, Primary())};
  b["ide.explorer.focus"] = {Chord(Key::E, Primary(true))};
  b["ide.git.focus"] = {Chord(Key::G, Primary(true))};
  b["ide.panel.problems"] = {Chord(Key::M, Primary(true))};
  b["ide.panel.extensions"] = {Chord(Key::X, Primary(true))};
  b["ide.terminal.toggle"] = {Chord(Key::Backquote, KeyModifiers{.control = true})};
  b["ide.view.settings"] = {Chord(Key::Comma, Primary())};
  b["ide.view.keymaps"] = {Seq(KeyChord{Key::K, Primary()}, KeyChord{Key::S, Primary()})};
  b["ide.view.toggleWordWrap"] = {Chord(Key::Z, KeyModifiers{.alt = true})};
  b["ide.view.zoomIn"] = {Chord(Key::Equal, Primary())};
  b["ide.view.zoomOut"] = {Chord(Key::Minus, Primary())};
  b["ide.view.zoomReset"] = {Chord(Key::Digit0, Primary())};

  b["ide.editor.splitRight"] = {Chord(Key::Backslash, Primary())};
  b["ide.editor.splitDown"] = {Chord(Key::Backslash, Primary(false, true))};
  b["ide.editor.focusGroup1"] = {Chord(Key::Digit1, Primary())};
  b["ide.editor.focusGroup2"] = {Chord(Key::Digit2, Primary())};
  b["ide.editor.focusGroup3"] = {Chord(Key::Digit3, Primary())};
  b["ide.editor.focusNextGroup"] = {Chord(Key::ArrowRight, Primary(false, true))};
  b["ide.editor.focusPreviousGroup"] = {Chord(Key::ArrowLeft, Primary(false, true))};
  b["ide.editor.nextTab"] = {Chord(Key::PageDown, Primary())};
  b["ide.editor.previousTab"] = {Chord(Key::PageUp, Primary())};

  return p;
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
namespace ce = huxerui::codeeditor;

ce::EditorKeyMap BuildEditorKeyMapForStyle(EditorKeymapStyle style) {
  ce::EditorKeyMap km;
  const auto add = [&km](ce::KeyModifier mods, ce::KeyCode key, ce::EditorBuiltinCommand cmd) {
    km.AddBinding(ce::KeyBinding{.first = ce::KeyChord{mods, key},
                                 .second = {},
                                 .command = static_cast<ce::EditorCommandId>(cmd)});
  };
  const ce::KeyModifier pri = IsMacOsDesktop() ? ce::KeyModifier::META : ce::KeyModifier::CTRL;

  // Base navigation, selection, clipboard, and undo/redo shared across all keymap styles.
  add(ce::KeyModifier::NONE, ce::KeyCode::LEFT, ce::EditorBuiltinCommand::CURSOR_LEFT);
  add(ce::KeyModifier::NONE, ce::KeyCode::RIGHT, ce::EditorBuiltinCommand::CURSOR_RIGHT);
  add(ce::KeyModifier::NONE, ce::KeyCode::UP, ce::EditorBuiltinCommand::CURSOR_UP);
  add(ce::KeyModifier::NONE, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::CURSOR_DOWN);
  add(ce::KeyModifier::NONE, ce::KeyCode::HOME, ce::EditorBuiltinCommand::CURSOR_LINE_START);
  add(ce::KeyModifier::NONE, ce::KeyCode::END, ce::EditorBuiltinCommand::CURSOR_LINE_END);
  add(ce::KeyModifier::NONE, ce::KeyCode::PAGE_UP, ce::EditorBuiltinCommand::CURSOR_PAGE_UP);
  add(ce::KeyModifier::NONE, ce::KeyCode::PAGE_DOWN, ce::EditorBuiltinCommand::CURSOR_PAGE_DOWN);

  add(ce::KeyModifier::SHIFT, ce::KeyCode::LEFT, ce::EditorBuiltinCommand::SELECT_LEFT);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::RIGHT, ce::EditorBuiltinCommand::SELECT_RIGHT);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::UP, ce::EditorBuiltinCommand::SELECT_UP);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::SELECT_DOWN);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::HOME, ce::EditorBuiltinCommand::SELECT_LINE_START);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::END, ce::EditorBuiltinCommand::SELECT_LINE_END);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::PAGE_UP, ce::EditorBuiltinCommand::SELECT_PAGE_UP);
  add(ce::KeyModifier::SHIFT, ce::KeyCode::PAGE_DOWN, ce::EditorBuiltinCommand::SELECT_PAGE_DOWN);

  add(ce::KeyModifier::NONE, ce::KeyCode::BACKSPACE, ce::EditorBuiltinCommand::BACKSPACE);
  add(ce::KeyModifier::NONE, ce::KeyCode::DELETE_KEY, ce::EditorBuiltinCommand::DELETE_FORWARD);
  add(ce::KeyModifier::NONE, ce::KeyCode::TAB, ce::EditorBuiltinCommand::INSERT_TAB);
  add(ce::KeyModifier::NONE, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_NEWLINE);

  add(pri, ce::KeyCode::A, ce::EditorBuiltinCommand::SELECT_ALL);
  add(pri, ce::KeyCode::Z, ce::EditorBuiltinCommand::UNDO);
  add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::Z, ce::EditorBuiltinCommand::REDO);
  add(pri, ce::KeyCode::C, ce::EditorBuiltinCommand::COPY);
  add(pri, ce::KeyCode::V, ce::EditorBuiltinCommand::PASTE);
  add(pri, ce::KeyCode::X, ce::EditorBuiltinCommand::CUT);
  add(ce::KeyModifier::CTRL, ce::KeyCode::SPACE, ce::EditorBuiltinCommand::TRIGGER_COMPLETION);

  switch (style) {
    case EditorKeymapStyle::JetBrains:
      if constexpr (IsMacOsDesktop()) {
        add(ce::KeyModifier::META, ce::KeyCode::BACKSPACE, ce::EditorBuiltinCommand::DELETE_LINE);
      } else {
        add(ce::KeyModifier::CTRL, ce::KeyCode::Y, ce::EditorBuiltinCommand::DELETE_LINE);
      }
      add(pri, ce::KeyCode::D, ce::EditorBuiltinCommand::COPY_LINE_DOWN);
      add(ce::KeyModifier::ALT | ce::KeyModifier::SHIFT, ce::KeyCode::UP, ce::EditorBuiltinCommand::MOVE_LINE_UP);
      add(ce::KeyModifier::ALT | ce::KeyModifier::SHIFT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::MOVE_LINE_DOWN);
      add(ce::KeyModifier::SHIFT, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_BELOW);
      add(pri | ce::KeyModifier::ALT, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_ABOVE);
      break;

    case EditorKeymapStyle::VSCode:
      if constexpr (!IsMacOsDesktop()) {
        add(ce::KeyModifier::CTRL, ce::KeyCode::Y, ce::EditorBuiltinCommand::REDO);
      }
      add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::K, ce::EditorBuiltinCommand::DELETE_LINE);
      add(ce::KeyModifier::ALT, ce::KeyCode::UP, ce::EditorBuiltinCommand::MOVE_LINE_UP);
      add(ce::KeyModifier::ALT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::MOVE_LINE_DOWN);
      add(ce::KeyModifier::ALT | ce::KeyModifier::SHIFT, ce::KeyCode::UP, ce::EditorBuiltinCommand::COPY_LINE_UP);
      add(ce::KeyModifier::ALT | ce::KeyModifier::SHIFT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::COPY_LINE_DOWN);
      add(pri, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_BELOW);
      add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_ABOVE);
      break;

    case EditorKeymapStyle::Xcode:
      add(ce::KeyModifier::CTRL | ce::KeyModifier::SHIFT, ce::KeyCode::K, ce::EditorBuiltinCommand::DELETE_LINE);
      add(pri, ce::KeyCode::D, ce::EditorBuiltinCommand::COPY_LINE_DOWN);
      add(ce::KeyModifier::ALT, ce::KeyCode::UP, ce::EditorBuiltinCommand::MOVE_LINE_UP);
      add(ce::KeyModifier::ALT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::MOVE_LINE_DOWN);
      add(pri, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_BELOW);
      add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_ABOVE);
      break;

    case EditorKeymapStyle::Sublime:
      if constexpr (!IsMacOsDesktop()) {
        add(ce::KeyModifier::CTRL, ce::KeyCode::Y, ce::EditorBuiltinCommand::REDO);
      }
      add(ce::KeyModifier::CTRL | ce::KeyModifier::SHIFT, ce::KeyCode::K, ce::EditorBuiltinCommand::DELETE_LINE);
      add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::D, ce::EditorBuiltinCommand::COPY_LINE_DOWN);
      if constexpr (IsMacOsDesktop()) {
        add(ce::KeyModifier::CTRL | ce::KeyModifier::META, ce::KeyCode::UP, ce::EditorBuiltinCommand::MOVE_LINE_UP);
        add(ce::KeyModifier::CTRL | ce::KeyModifier::META, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::MOVE_LINE_DOWN);
      } else {
        add(ce::KeyModifier::CTRL | ce::KeyModifier::SHIFT, ce::KeyCode::UP, ce::EditorBuiltinCommand::MOVE_LINE_UP);
        add(ce::KeyModifier::CTRL | ce::KeyModifier::SHIFT, ce::KeyCode::DOWN, ce::EditorBuiltinCommand::MOVE_LINE_DOWN);
      }
      add(pri, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_BELOW);
      add(pri | ce::KeyModifier::SHIFT, ce::KeyCode::ENTER, ce::EditorBuiltinCommand::INSERT_LINE_ABOVE);
      break;
  }

  return km;
}
#endif

} // namespace

void CommandInternal::RegisterBuiltinKeymapPresets(CommandRegistry& registry) {
  registry.RegisterKeymapPreset(BuildJetBrainsPreset());
  registry.RegisterKeymapPreset(BuildVsCodePreset());
  registry.RegisterKeymapPreset(BuildXcodePreset());
  registry.RegisterKeymapPreset(BuildSublimePreset());
  (void)registry.SetActiveKeymap("jetbrains");
}

#if defined(HUXERUI_IDE_HAS_CODEEDITOR)
std::shared_ptr<const huxerui::codeeditor::EditorKeyMap> RuntimeInternal::SharedKeyMap(EditorKeymapStyle style) {
  static const auto kJetBrains = std::make_shared<const ce::EditorKeyMap>(BuildEditorKeyMapForStyle(EditorKeymapStyle::JetBrains));
  static const auto kVsCode = std::make_shared<const ce::EditorKeyMap>(BuildEditorKeyMapForStyle(EditorKeymapStyle::VSCode));
  static const auto kXcode = std::make_shared<const ce::EditorKeyMap>(BuildEditorKeyMapForStyle(EditorKeymapStyle::Xcode));
  static const auto kSublime = std::make_shared<const ce::EditorKeyMap>(BuildEditorKeyMapForStyle(EditorKeymapStyle::Sublime));
  switch (style) {
    case EditorKeymapStyle::JetBrains: return kJetBrains;
    case EditorKeymapStyle::VSCode: return kVsCode;
    case EditorKeymapStyle::Xcode: return kXcode;
    case EditorKeymapStyle::Sublime: return kSublime;
  }
  return kJetBrains;
}
#endif

} // namespace huxerui::ide::detail
