#pragma once

/// @file
/// @brief Umbrella public header for the `HuxerUI::IDE` (`Lib-IDE`) framework.
///
/// External host applications (such as general-purpose or domain-specific IDEs) include only
/// `<huxerui/ide.h>` and link `HuxerUI::IDE`. Pulls in the full core runtime, virtual
/// file system, progressive L0/L1/L2 workspace, document/syntax management, command and
/// shortcut registry, Git facade, persistent state storage, adaptive six-platform
/// workbench UI, and `Lib-PluginKit`-compatible extension contracts.
///
/// @code{.cpp}
/// #include <huxerui/huxerui.h>
/// #include <huxerui/ide.h>
///
/// huxerui::View App() {
///   return huxerui::ide::IdeWorkbench();
/// }
///
/// const huxerui::Application application{
///     App,
///     huxerui::AppOptions{
///         .window = {.title = "MyIDE", .initial_size = {1280.0F, 820.0F}},
///         .single_instance = true,
///         .application_hooks = {huxerui::ide::Install({.app_name = "MyIDE", .url_scheme = "myide"})},
///     },
/// };
/// @endcode

#include <huxerui/ide/app.h>
#include <huxerui/ide/command.h>
#include <huxerui/ide/contracts.h>
#include <huxerui/ide/debug.h>
#include <huxerui/ide/document.h>
#include <huxerui/ide/extension_points.h>
#include <huxerui/ide/git.h>
#include <huxerui/ide/language.h>
#include <huxerui/ide/plugin.h>
#include <huxerui/ide/process.h>
#include <huxerui/ide/project.h>
#include <huxerui/ide/project_templates.h>
#include <huxerui/ide/receivers.h>
#include <huxerui/ide/settings.h>
#include <huxerui/ide/storage.h>
#include <huxerui/ide/subscription.h>
#include <huxerui/ide/testing.h>
#include <huxerui/ide/theme.h>
#include <huxerui/ide/types.h>
#include <huxerui/ide/ui_contracts.h>
#include <huxerui/ide/uri.h>
#include <huxerui/ide/vfs.h>
#include <huxerui/ide/workbench.h>
#include <huxerui/ide/workspace.h>
