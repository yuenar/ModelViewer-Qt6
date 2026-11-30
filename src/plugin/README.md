# Plugin 目录

桌面端的 C++ ABI 插件接口与加载器（Android 不编译）。示例插件在 `../../plugins_src/DemoPlugin`。

## 文件说明

- `ModelViewerPlugin.h` - 纯虚接口 `name()` / `description()` / `activate(QObject* api)`；IID `com.modelviewer.ModelViewerPlugin/1.0`，配 `Q_DECLARE_INTERFACE`
- `PluginManager.h/.cpp` - 扫描 `QCoreApplication::applicationDirPath() + "/plugins"`，加载 `dll` / `so` / `dylib` 并跳过文件名含 `.qsb` 的项，用 `qobject_cast<ModelViewerPlugin*>` 校验后调用 `activate()`

`activate()` 收到的 `api` 是 `ViewerScriptApi`，插件可通过 `QMetaObject::invokeMethod` 调用 `setRenderMode`、`setBackground`、`duplicateMesh` 等方法，无需链接主程序。

## 状态输出

- 成功：`NATIVE_PLUGIN: <name>`
- 失败：`NATIVE_PLUGIN_FAILED: <entry> (<error>)`
- `statusText()`：`No native plugins loaded` / `Native plugins failed: ...` / `Native plugins: ...`

`unloadAll()` 在 `loadAll()` 开头与析构时调用；Tools → Plugins 可查看加载结果。

## 与 JS 插件的区别

JS 脚本放在同一 `plugins/` 目录由 `QJSEngine` 自动加载，使用 `viewer.*` API；本目录处理的是编译后的原生动态库，两者互不依赖。
