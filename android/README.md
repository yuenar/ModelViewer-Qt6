# Android 目录

Android 平台打包输入：自定义 `AndroidManifest.xml` 与启动图标，由 `../src/CMakeLists.txt` 设置 `QT_ANDROID_PACKAGE_SOURCE_DIR` 后与 Qt 官方模板合并。

## 文件说明

- `AndroidManifest.xml` - Qt 6.9+ 模板风格；`application` 中 `android:label="ModelViewer"`、`android:icon="@drawable/icon"`、`android:hardwareAccelerated="true"`
- `res/drawable/icon.png` - 覆盖默认应用图标

## 关键配置

- Activity：`org.qtproject.qt.android.bindings.QtActivity`，`android:exported="true"`、`launchMode="singleTop"`、`screenOrientation="fullSensor"`，`meta-data android.app.lib_name = "ModelViewer"`
- 图形能力：`uses-feature android:glEsVersion="0x00030001"`（GLES 3.1，API ≤ 31 回退 qsb 的 `310 es` 变体）；Vulkan feature `required="false"`，API > 31 时优先 Vulkan
- 权限：`READ_EXTERNAL_STORAGE` 仅 `maxSdkVersion="32"`；Android 13+ 走 SAF `ACTION_OPEN_DOCUMENT`，无需存储权限（与旧扩展文档 §8.1 的描述不同，以 Manifest 为准）
- SDK：`QT_ANDROID_MIN_SDK_VERSION 26`、`QT_ANDROID_TARGET_SDK_VERSION 34`

## 构建与运行

用 Android kit 打开工程并构建 `ModelViewer_make_apk` 目标，或用 `../scripts/build_android.ps1`（脚本中的 `--target apk` 对 Qt 6.11 已过时）。APK 包名 `org.qtproject.example.ModelViewer`。运行根目录 `run.bat` 可清日志、启动并只看本进程日志。移动端架构与线程契约见 `../docs/ModelViewer-Qt6-移动端扩展文档.md`。
