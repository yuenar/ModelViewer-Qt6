# Translations 目录

本目录保存桌面端的 Qt Linguist 翻译源文件，当前只有 `modelviewer_zh_CN.ts`（`<TS version="2.1" language="zh_CN">`）。

## 内容范围

- 约 251 条 `<message>`，6 个上下文：`MainWindow`、`PreferencesDialog`、`MobileViewer`、`ModelListPage`、`RenderModePanel`、`ViewerToolBar`
- `<location>` 行号指向源码，例如 `MainWindow.cpp` 中的 `&File → 文件(&F)`、`Preferences → 偏好设置`
- 第二轮（D6）已覆盖主菜单全部 `tr()` 文案与动态列表（`QT_TRANSLATE_NOOP` + `tr(def.text)`），以及 `PreferencesDialog` 的全部文案
- 其它对话框（材质 / 灯光 / 背景 / 文件关联）、对象面板与状态栏提示尚未翻译；数值 / 单位格式未本地化

## 构建链

`../src/CMakeLists.txt` 使用：

```cmake
find_package(Qt6 COMPONENTS LinguistTools)
qt_add_lrelease(ModelViewer TS_FILES ../translations/modelviewer_zh_CN.ts
                QM_FILES_OUTPUT_VARIABLE ...)
qt_add_resources(... PREFIX "/i18n")
```

生成的 `.qm` 位于 `${CMAKE_BINARY_DIR}/src/modelviewer_zh_CN.qm`，并以 `:/i18n/modelviewer_zh_CN.qm` 嵌入可执行文件。这里刻意不使用 `qt_add_translations`：它会把着色器等相对路径源文件暴露给 IDE，在根作用域解析失败。

## 语言选择

`main.cpp` 支持 `--language auto|en|zh`；未指定时读取 `preferences/language`，`auto` 跟随系统语言。切换后重启生效，偏好对话框确认时会给出提示。

## 维护提示

- 修改 UI 文案后需要重新运行 `lupdate` 更新 `.ts`，构建时由 `lrelease` 生成 `.qm`
- `../tests/test_core.cpp` 的 `translationProvidesChinese()` 校验三条译文（`&File`、`Preferences`、`&Wireframe`），译文损坏会导致 CTest 失败
