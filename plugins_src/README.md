# Plugins_src 目录

本目录是 C++ ABI 插件的示例源码，不参与主程序链接；编译产物为动态库，运行时由 `PluginManager` 从可执行文件同级 `plugins/` 目录加载。Android 构建不编译本目录。

## DemoPlugin

| 文件 | 职责 |
|---|---|
| `DemoPlugin/CMakeLists.txt` | `qt_add_library(DemoPlugin MODULE)`，`PREFIX ""`，链接 `Qt6::Core`，按构建类型输出到 `${CMAKE_BINARY_DIR}/<Config>/plugins` |
| `DemoPlugin/DemoPlugin.h` | `class DemoPlugin : public QObject, public ModelViewerPlugin`，含 `Q_PLUGIN_METADATA` / `Q_INTERFACES`，`name()` 返回 `"Demo PBR Plugin"` |
| `DemoPlugin/DemoPlugin.cpp` | 仅包含头文件，使 AUTOMOC 生成并编译插件元数据 |

`activate(QObject* api)` 通过 `QMetaObject::invokeMethod` 调用 `ViewerScriptApi` 的 `setRenderMode(6)`、`setDisplayStyle(3)`、`setBackground(0.08, 0.10, 0.35)`，演示插件如何只依赖接口而不链接主程序。

## 接口约定

`../src/plugin/ModelViewerPlugin.h` 定义纯虚接口 `name()` / `description()` / `activate(QObject* api)`，IID 为 `com.modelviewer.ModelViewerPlugin/1.0`。根 `CMakeLists.txt` 在 `if(NOT ANDROID AND NOT IOS)` 下 `add_subdirectory(plugins_src/DemoPlugin)`。

## 使用方式

将生成的 `DemoPlugin.dll` / `.so` / `.dylib` 复制到主程序旁的 `plugins/` 目录再启动；加载结果可在 Tools → Plugins 中查看。JS 脚本插件则放在同一个 `plugins/` 目录，由 `QJSEngine` 自动加载，两者互不依赖。
