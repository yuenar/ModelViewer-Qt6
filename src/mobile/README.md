# Mobile 目录

Android 桥接层：把桌面共用渲染核心暴露给 Qt Quick / QML。桌面端不编译本目录，桌面 UI 在 `../ui/`。

## 文件说明

| 文件 | 职责 |
|---|---|
| `MobileViewerBridge.h/.cpp` | QML 单例 `ViewerBridge`，持有 `Camera` / `Light` / `Material` / `QVector<RhiMesh*>` / 动画，提供加载、曲面、渲染模式、手势、拾取、截图等槽位 |
| `MobileFileHelper.h/.cpp` | QML 单例 `FileHelper`：最近打开（QSettings，上限 10 条）、非 Android 的 `FileDialog` 兜底 |
| `MobileFileHelper_android.cpp` | Android SAF `OPEN_DOCUMENT` + JNI，`content://` URI 经 ContentResolver 拷贝到应用 cache 后发 `fileSelected(path)` |
| `MobileRhiItem.h/.cpp` | QML 类型 `RhiView`（`QQuickRhiItem` 子类）及渲染线程实现 `MobileRhiItemRenderer`，复用 `RhiRenderer` |

## 线程契约

- `MobileViewerBridge` 只在 GUI 线程访问；标注 `[SG-sync]` 的方法（`takeUploadResetRequest`、`takeScreenshotRequest`、`reclaimRetiredMeshes`、`deliverScreenshot`、`setStatsSnapshot` 等）才允许渲染线程在 `synchronize()` 内调用
- `MobileRhiItemRenderer::synchronize()` 逐字段拷贝相机/场景快照（`Camera` 禁止拷贝且 fov 无 setter，两侧 fov 恒为默认 45°），`render()` 调用 `m_renderer->render(...)`
- 截图用异步 `QRhiReadbackResult` 在下一帧组装；按需渲染：动画定时器仅播放时运行，后台自动暂停
- 拾取与桌面共用 `../core/TriangleBvh`（C1），`MobileViewerBridge::pickMesh()` 逐网格查询 BVH

## QML 接口

`main_mobile.cpp` 注册 QML 单例 `ViewerBridge` / `FileHelper` 与类型 `RhiView`（URI `ModelViewer`），QML 文件在 `../qml/`。

## 构建注意

`../CMakeLists.txt` 的 `if(ANDROID)` 分支用 `GLOB_RECURSE "mobile/*.cpp" "mobile/*.h"` 编入源码；必须保持 `CMAKE_DEBUG_POSTFIX ""`、`RESOURCE_PREFIX "/qt/qml"`、不链接 OpenMP。`MobileFileHelper_android.cpp` 在 `Q_OS_ANDROID` 守卫之前先包含 `<QtCore/qglobal.h>`。
