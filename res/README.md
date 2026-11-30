# Res 目录

本目录存放随仓库分发的界面图标、材质球预览图与光标位图（2 个 ICO + 65 个 PNG）。

## 资源类别

- 工具栏 / 视图：`fileopen.png`、`filesave.png`、`export.png`、`import.png`、`wireframe.png`、`shaded.png`、`fit-all.png`、`Ortho.png`、`Perspective.png`、`section.png`、`showAxis.png` / `hideAxis.png`
- 视角：`front.png`、`back.png`、`left.png`、`right.png`、`top.png`、`bottom.png`、`isometric.png`、`dimetric.png`、`trimetric.png`、`multiview.png`
- 材质球：`gold.png`、`silver.png`、`brass.png`、`chrome.png`、`jade.png` 等
- 光标：`rotatecursor.png`、`pancursor.png`、`zoomcursor.png`、`window-zoom-cursor.png`

## 打包关系

- 桌面端：`../src/CMakeLists.txt` 的 `qt_add_resources(... "cursors" PREFIX "/res")` 打包光标，`RhiWidget.cpp` 以 `:/res/rotatecursor.png` 等路径引用
- 移动端：`qt_add_resources(... "mobile_icons" PREFIX "/icons" BASE "../res")` 打包 `fileopen.png`、`wireframe.png`、`fit-all.png`、`Ortho.png`、`Perspective.png`、`export.png`、`shaded.png`、`section.png`，QML 以 `qrc:/icons/...` 引用

并非所有 PNG 都进入 qrc；新增图标后若要给 QML 使用，需同时更新 `src/CMakeLists.txt` 的资源清单。移动端决定复用现有 PNG、不新增 SVG 图标，详见 `../docs/ModelViewer-Qt6-Android改造实施计划.md`。
