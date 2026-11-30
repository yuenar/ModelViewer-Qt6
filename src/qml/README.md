# QML 目录

Android 端的 Qt Quick 界面（桌面端不使用），由 `../CMakeLists.txt` 的 `qt_add_qml_module(URI "ModelViewer" VERSION 1.0 RESOURCE_PREFIX "/qt/qml")` 纳入构建。

| 文件 | 职责 |
|---|---|
| `MobileViewer.qml` | 主 `ApplicationWindow` + `StackView`，`RhiView { bridge: ViewerBridge }`，手势层、底部统计 HUD、动画控制、提示横幅；用 `SafeArea.margins` 避让系统栏 |
| `ViewerToolBar.qml` | 顶部 `ToolBar`，汉堡按钮发 `menuRequested`，标题 `elide: Text.ElideMiddle`；图标来自 `qrc:/icons/...` |
| `GestureArea.qml` | 外层 `PinchArea` + 内层 `MouseArea`，发 `gestureBegin` / `rotated` / `panned` / `zoomed` / `doubleTapped` / `longPressed`；捏合缩放范围 0.05–20 |
| `ModelListPage.qml` | 5 种演示曲面（`createSurface(0..4)`）+ `FileHelper.recentModels()`；Android 用 SAF 选择，桌面调试用 `FileDialog` |
| `RenderModePanel.qml` | 右侧 `Drawer`：12 渲染模式、4 显示风格（对齐 `RhiRenderer::RenderMode` / `DisplayStyle`）、坐标轴/网格/剔除/LOD/法线长度等显示选项 |

## 约定与注意

- 桥接对象注册名：`ViewerBridge`、`FileHelper`；3D 控件注册名：`RhiView`（实现见 `../mobile/`）
- 主 QML 资源路径：`qrc:/qt/qml/ModelViewer/qml/MobileViewer.qml`（必须保留 `RESOURCE_PREFIX "/qt/qml"`）
- 两个 `Drawer` 不可同时切换：`MobileViewer.qml` 用 `pendingAction` / `runAfterClose()` 等菜单关闭后再打开渲染面板
- `GestureArea.qml` 捏合放大传负增量（因 `Camera::zoom()` 正值表示拉远）；滚轮 `angleDelta.y / 120.0` 供桌面调试
- 空场景时 `Component.onCompleted` 会 `createSurface(1)` 生成演示球
