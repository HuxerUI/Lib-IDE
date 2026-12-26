# Android Gradle Plugin for HuxerUI Lib-IDE

Standalone `Lib-PluginKit` v1 external plugin implementing `huxerui::ide::sdk::ProjectSystem` for Android Gradle projects.

## Capabilities

- **Project Discovery (`ProbeAsync`)**: Detects standard Android Gradle repositories (`settings.gradle` / `settings.gradle.kts`) and nested HuxerUI Android shells (`platform/android`), coexisting cleanly alongside built-in CMake / HuxerUI project systems in L2 multi-project workspaces.
- **Model Sync (`SyncAsync`)**: Discovers Gradle modules, `debug`/`release` variants, `assemble`/`test`/`install`/`clean` tasks, Android application run configurations, and Java/Kotlin `LanguageWorkspaceEnv` metadata.
- **Streaming Builds & Clickable Diagnostics (`RunTaskAsync`)**: Executes `gradlew` with cooperative cancellation (`GetInvocationStopToken()`), streams output live, and emits structured `BuildDiagnostic` entries for `javac`, `kotlinc`, and Gradle script errors.
- **ADB Device Monitoring & Deployment (`ListDevicesAsync`, `SubscribeEventsAsync`, `RunConfigurationAsync`)**: Discovers connected ADB devices/emulators, pushes hot-plug updates via headless `Subscription<>`, installs built APKs (`adb install -r`), and launches the main Activity.
- **Zero UI / RemoteRender Dependency**: Links only the shared HuxerUI SDK and the published headless `Lib-IDE` Plugin SDK (`contracts.bindings.h`).

## Build & Package

First build a `Lib-IDE` host with `HUXERUI_IDE_ENABLE_PLUGINKIT=ON` (such as `examples/nib`) to export the `Lib-IDE` Plugin SDK (`plugin-sdk/<Config>`), then build this standalone project against that SDK:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DHUXERUI_HOME="$HUXERUI_HOME" \
  -DLIB_IDE_PLUGIN_SDK="/path/to/plugin-sdk/Debug"
cmake --build build
```

The installable package directory is staged at:

```text
build/packages/ide-android-gradle/<Config>/
  ├── plugin.json
  └── plugin.dll / libplugin.so / libplugin.dylib
```

In Nib, open the **Extensions** panel (`Ctrl+Shift+X` / `Cmd+Shift+X`), click **+** → **Install from Folder...** (or **Install from .hpk...**), select `build/packages/ide-android-gradle/<Config>`, review the permissions dialog, and click **Install**.
