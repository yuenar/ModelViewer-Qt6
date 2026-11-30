# Scripts 目录

本目录包含平台构建辅助脚本，当前只有 `build_android.ps1`（PowerShell）。

## build_android.ps1

配置并构建 Android（arm64-v8a）工程：

```powershell
.\scripts\build_android.ps1 -QtAndroidRoot D:\Qt\6.11.1\android_arm64_v8a `
  -NdkRoot $env:ANDROID_NDK_ROOT -Abi arm64-v8a
```

参数与默认值：

| 参数 | 默认值 | 说明 |
|---|---|---|
| `-QtAndroidRoot` | 环境变量 `QT_ANDROID_ROOT` | Qt for Android 套件根目录 |
| `-NdkRoot` | 环境变量 `ANDROID_NDK_ROOT` | NDK 根目录（校验 `build/cmake/android.toolchain.cmake`） |
| `-SdkRoot` | 环境变量 `ANDROID_SDK_ROOT` | Android SDK 根目录 |
| `-Abi` | `arm64-v8a` | 目标 ABI |
| `-BuildDir` | `build-android` | 构建目录 |

核心命令为 `cmake -B build-android -S <repoRoot> -DCMAKE_TOOLCHAIN_FILE=<toolchain> -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-26 -DCMAKE_PREFIX_PATH=$QtAndroidRoot ...`，随后 `cmake --build build-android --target apk --parallel`。APK 输出在 `build-android/android-build/build/outputs/apk`。

## 前提与已知问题

- 需要 Qt 6.9+ for Android（arm64-v8a）、Android SDK platform 34+、NDK r26+、JDK 17
- assimp 优先 `find_package`，否则由 CMake `FetchContent` 拉取 v5.4.3（需要网络）
- 脚本里的 `--target apk` 对 Qt 6.11 已过时；Qt Creator 中请使用生成的 `ModelViewer_make_apk` 目标（详见根目录 README 的 Android 章节）
- 运行 / 日志过滤请用仓库根目录的 `run.bat`（清日志 → 启动 → 锁定 PID → 只看本进程日志）
