#include <huxerui/ide/app.h>

#include <huxerui/fswatch.h>
#include <huxerui/process.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace huxerui::ide {

IdeHostCapabilities DetectHostCapabilities() {
  IdeHostCapabilities caps;

#if defined(__EMSCRIPTEN__)
  caps.platform_name = "web";
  caps.is_web = true;
  caps.is_mobile = false;
  caps.local_shell = false;
  caps.multi_window = false;
#elif defined(__ANDROID__)
  caps.platform_name = "android";
  caps.is_mobile = true;
  caps.local_shell = false;
  caps.multi_window = false;
#elif defined(__APPLE__) && defined(TARGET_OS_IOS) && TARGET_OS_IOS
  caps.platform_name = "ios";
  caps.is_mobile = true;
  caps.local_shell = false;
  caps.multi_window = false;
#elif defined(__APPLE__)
  caps.platform_name = "macos";
  caps.local_shell = true;
  caps.multi_window = true;
#elif defined(_WIN32)
  caps.platform_name = "windows";
  caps.local_shell = true;
  caps.multi_window = true;
#else
  caps.platform_name = "linux";
  caps.local_shell = true;
  caps.multi_window = true;
#endif

  caps.local_process = process::Process::IsSupported();
  caps.local_fswatch = fswatch::FileWatcher::IsSupported();

#if defined(HUXERUI_IDE_HAS_GIT) && !defined(__EMSCRIPTEN__)
  caps.local_git = true;
#else
  caps.local_git = false;
#endif

#if defined(HUXERUI_IDE_HAS_SQLITE) && !defined(__EMSCRIPTEN__)
  caps.local_sqlite = true;
#else
  caps.local_sqlite = false;
#endif

#if defined(HUXERUI_IDE_HAS_PLUGINKIT) && !defined(__EMSCRIPTEN__)
  caps.plugin_host = true;
#else
  caps.plugin_host = false;
#endif

  // HuxerUI 0.8.0 FileDropTarget supports mixed file + directory drops on desktop hosts.
  caps.directory_drop = !caps.is_mobile && !caps.is_web;
  caps.remote_companion = true;
  return caps;
}

} // namespace huxerui::ide
