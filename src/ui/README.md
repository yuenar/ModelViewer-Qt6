# UI 模块

本模块提供 ModelViewer **桌面端**的用户界面，基于 Qt Widgets 框架实现，包含主窗口、渲染控件和各种设置对话框。Android 不编译本目录，其界面在 `src/qml/`（Qt Quick）与 `src/mobile/`（桥接层）中。

## 移动端 UI（Qt Quick，Android）

MobileRhiItem（`src/mobile/MobileRhiItem.h/.cpp`）是 QML 中的 3D 控件，注册名 `RhiView`，替代桌面的 `RhiWidget`；桥接对象 `ViewerBridge` / `FileHelper` 在 `main_mobile.cpp` 中注册为 QML 单例。

| QML 文件 | 职责 |
|---|---|
| `MobileViewer.qml` | 主界面：`StackView`、`RhiView`、手势层、底部统计 HUD、动画控制、提示横幅 |
| `ViewerToolBar.qml` | 打开模型 / 渲染面板 / 适配视图 / 投影切换 / 截图 |
| `GestureArea.qml` | 单指旋转、双指平移与捏合缩放、双击适配、长按拾取 |
| `ModelListPage.qml` | 5 种参数曲面 + 最近打开 + 系统文件选择器 |
| `RenderModePanel.qml` | 右侧 Drawer：12 渲染模式、4 显示风格、显示选项 |

移动端使用 `QQuickStyle::setStyle("Material")` 与 `Material.Dark` 主题；与桌面 UI 不共享代码，只共享 C++ 渲染核心与桥接数据。

## 文件说明

### MainWindow.h/cpp
应用程序主窗口类。

**主要功能：**
- 菜单栏和工具栏管理
- 中央渲染窗口的布局
- 文件操作（打开、保存、导出；OBJ / STL / GLB；转盘与四视图截图；`.mvproj` 工程）
- 视图模式切换
- 对象层级树、多选/批量编辑、测量与标注管理、偏好设置、性能诊断面板
- 统一撤销栈（名称/可见性/变换/材质/删除/复制，上限 100 条）、文件拖放与最近文件管理
- 中英文界面切换（`--language auto|en|zh`）与关键错误提示、诊断包导出
- 状态栏信息显示

**核心组件：**
```cpp
class MainWindow : public QMainWindow {
    Q_OBJECT
    
private:
    RhiWidget* m_renderWidget;      // 中央渲染控件
    QMenuBar* m_menuBar;            // 菜单栏
    QToolBar* m_toolBar;            // 工具栏
    QStatusBar* m_statusBar;        // 状态栏
    
    // 对话框
    LightDialog* m_lightDialog;     // 光照设置对话框（列表式多灯管理）
    MaterialDialog* m_materialDialog; // 材质编辑对话框（含 alpha / 法线贴图参数）
};
```

**第二轮新增入口：** File → Export Turntable / Export View Screenshots；
Tools → Preferences...（Ctrl+,）、Log Level、Export Diagnostic Package...、
File Associations（Windows 用户级 Open with）、Gizmo（Move/Rotate/Scale/Local Axes）；
View → Diagnostics Panel（F12）。`exportTurntable(dir, frames)` 逐帧调用
`RhiWidget::orbitCamera()` 并写 `frame_000.png...`；`exportViewScreenshots(dir)`
依次应用前/侧/顶/等轴测预设写 `front/side/top/iso.png`。

### RhiWidget.h/cpp
基于 Qt RHI 的渲染窗口控件。

**主要功能：**
- RHI 渲染上下文管理
- 鼠标和键盘事件处理
- 摄像机控制（轨道球、`orbitCamera()` 转盘旋转、视图预设）
- 渲染循环和帧率控制
- 窗口大小变化的响应
- 三角形 BVH 拾取、多选/框选、gizmo 拖拽、测量/标注覆盖层
- 节点层级树与父子变换合成、视图历史、性能计时（120 帧曲线 + 事件时间线）

**事件处理：**
```cpp
class RhiWidget : public QRhiWidget {
    Q_OBJECT
    
protected:
    void mousePressEvent(QMouseEvent* event) override;      // 鼠标按下
    void mouseMoveEvent(QMouseEvent* event) override;       // 鼠标移动
    void mouseReleaseEvent(QMouseEvent* event) override;    // 鼠标释放
    void wheelEvent(QWheelEvent* event) override;           // 鼠标滚轮
    void keyPressEvent(QKeyEvent* event) override;          // 键盘输入
    
private:
    Camera m_camera;              // 摄像机
    TrackBall m_trackBall;        // 轨迹球控制器
    RhiRenderer* m_renderer;     // 渲染器实例
};
```

### LightDialog.h/cpp
光照设置对话框。

**主要功能：**
- 光源类型选择（点光源、方向光、聚光灯）
- 光源位置、颜色、强度设置
- 环境光、漫反射、镜面反射参数
- 实时预览光照效果

**控制参数：**
- 光源位置 (x, y, z)
- 光源颜色 (RGB)
- 光照强度
- 衰减系数
- 聚光灯角度和方向

### MaterialDialog.h/cpp
材质属性编辑对话框。

**主要功能：**
- 基础材质参数设置
- PBR 材质参数调整
- 纹理文件加载和预览
- 材质保存和加载

**材质参数：**
- 漫反射颜色
- 镜面反射颜色
- 自发光颜色
- 金属度 (Metallic)
- 粗糙度 (Roughness)
- 法线贴图强度
- 不透明度、alpha 模式（不透明 / 遮罩 / 混合）与阈值、法线贴图 Y 翻转

### PreferencesDialog.h/cpp（第二轮新增）
集中管理全局偏好（渲染模式 / 显示风格 / 抗锯齿与后处理 / 色调映射与曝光 /
背景色 / 坐标轴与网格 / 裁剪 / 材质 / 多灯 / 测量单位 / gizmo 模式等），
支持 Reset Defaults、语言下拉（跟随系统 / English / 简体中文），
通过 `QSettings` 的 `preferences/*` 键读写；窗口几何与停靠布局用
`saveGeometry()` / `saveState()` 持久化。

### DiagnosticsPanel / 测量标注 UI（第二轮新增）
F12 打开底部停靠的性能面板：近 120 帧时间曲线（>33 ms 标红）、后端/设备、
FPS、渲染统计、最近事件列表与 CSV 报告导出。测量支持两点距离、三点角度、
选中对象或整场景包围盒；标注锚定三维点并带引线，两者均可逐条删除与全部清除，
写入场景 JSON / `.mvproj` 工程并合成到截图（gizmo 不进入截图）。

## 交互设计

### 鼠标控制
- **左键拖拽** - 旋转模型
- **右键拖拽** - 平移视图
- **滚轮** - 缩放视图
- **中键拖拽** - 快速平移

### 键盘快捷键
- **Space** - 重置视图
- **F** - 聚焦选中物体
- **W** - 切换线框模式
- **N** - 显示法线
- **L** - 切换光照
- **S** - 切换阴影
- **F12** - 性能诊断面板，**Ctrl+,** - 偏好设置
- **W / E / R** - gizmo 平移 / 旋转 / 缩放（Tools → Gizmo 激活时），**L** - 局部坐标轴

### 菜单结构
（以下为桌面端；移动端对应工具栏 + Drawer + StackView，见上表）
```
文件(F)
├── 打开模型(O)...
├── 保存场景(S)...
├── 导出(E)...
└── 退出(X)

视图(V)
├── 重置视图(R)
├── 聚焦(F)
├── 线框模式(W)
├── 显示法线(N)
└── 全屏(F11)

工具(T)
├── 光照设置(L)...
├── 材质编辑(M)...
└── 渲染设置(R)...

帮助(H)
├── 关于(A)...
└── 文档(D)...
```

## 界面布局

### 主窗口布局
```
┌─────────────────────────────────────┐
│ 菜单栏                               │
├─────────────────────────────────────┤
│ 工具栏                               │
├─────────────────────────────────────┤
│                                     │
│            渲染窗口                  │
│                                     │
│                                     │
├─────────────────────────────────────┤
│ 状态栏                               │
└─────────────────────────────────────┘
```

### 对话框设计
- **模态对话框** - 光照和材质设置
- **属性面板** - 参数分组和滑块控制
- **实时预览** - 参数变化即时反馈
- **预设管理** - 常用配置保存和加载

## 主题和样式

### 外观设置
- **桌面**：深色主题 / 浅色主题 / QSS 样式表，4K 高 DPI 适配
- **移动端**：`QQuickStyle::setStyle("Material")` + `Material.theme: Material.Dark`，背景 `#0e0e14`

### 字体和图标
- **系统字体** - 跟随系统设置
- **矢量图标** - 高 DPI 缩放
- **工具提示** - 功能说明提示
- **状态指示** - 加载和错误状态

## 国际化支持

### 多语言
- **中文（简体）** - 默认语言
- **英文** - 可选语言
- **动态切换** - 运行时语言切换（菜单/偏好对话框；切换后重启生效）
- **翻译文件** - `translations/modelviewer_zh_CN.ts`，由 `qt_add_lrelease` 编译为
  `:/i18n/modelviewer_zh_CN.qm`；`--language auto|en|zh` 或偏好中的 Language 下拉选择
- **当前范围** - 主菜单与 PreferencesDialog 已覆盖；其它对话框、对象面板与状态栏提示尚未翻译

### 本地化
- **数字格式** - 地区相关的数字显示
- **日期时间** - 本地化日期格式
- **文件编码** - UTF-8 文件名支持

## 性能优化

### 渲染优化
- **垂直同步** - 防止画面撕裂
- **帧率限制** - 可配置帧率上限
- **后台渲染** - 空闲时降低渲染频率
- **LOD 切换** - 视角相关细节层次

### 界面响应
- **异步加载** - 大文件后台加载
- **进度显示** - 加载进度条和取消
- **延迟更新** - 参数调整防抖动
- **内存管理** - 及时释放资源

## 使用示例

```cpp
// 创建主窗口
MainWindow window;
window.show();

// 设置光照
LightDialog lightDialog;
lightDialog.setLightType(LightType::Point);
lightDialog.setPosition(QVector3D(1, 1, 1));
lightDialog.exec();

// 编辑材质
MaterialDialog materialDialog;
materialDialog.setMetallic(0.8);
materialDialog.setRoughness(0.2);
materialDialog.exec();
```

## 依赖项

- **Qt Widgets** - 桌面用户界面框架（移动端不链接）
- **Qt Quick / Quick Controls 2 / QML** - 移动端界面（注册在 URI `ModelViewer`）
- **Qt Gui** - 图形和事件处理
- **Renderer 模块** - 渲染功能调用
- **Core 模块** - 数据结构访问

## 扩展性

模块设计支持：
- 自定义界面主题
- 插件式工具栏
- 自定义快捷键
- 脚本化界面操作
