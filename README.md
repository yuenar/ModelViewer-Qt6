# ModelViewer-Qt6

[English](#english) | [中文](#中文)

---

## English

A cross-platform 3D model viewer based on Qt6 RHI

### Project Overview

ModelViewer-Qt6 is a modern 3D model viewer that leverages Qt6's RHI (Rendering Hardware Interface) framework for cross-platform hardware-accelerated rendering. It supports multiple 3D model formats and provides rich rendering modes and interactive features. **Fully compatible with macOS, Windows, and Linux systems, with an Android (arm64-v8a) application built from the same rendering core.**

![Rendering Screenshot](screenshots/Screenshot%2021-07-24%20172616.jpg)

### Key Features

#### Core Functionality
- **Multi-format Support**: Based on Assimp library, supports OBJ, FBX, GLTF, 3DS, DAE, STL and other mainstream 3D formats
- **Cross-platform Rendering**: Supports OpenGL, DirectX, Vulkan, Metal and other graphics APIs through Qt RHI
- **Hardware Acceleration**: Full GPU utilization for high-performance rendering
- **Modern C++**: Uses C++17 standard and Google C++ coding conventions
- **macOS Native Support**: Optimized for macOS with Metal backend support

#### Android / Mobile
- **Separate entry point**: `src/main_mobile.cpp` (QGuiApplication + Qt Quick); desktop keeps `src/main.cpp` + Qt Widgets
- **QML UI**: `src/qml/` (main window, toolbar, gestures, model list, render-mode drawer); bridge objects `ViewerBridge` / `FileHelper`, 3D item `RhiView`
- **Backend selection**: `SDK_INT > 31` → Vulkan, otherwise OpenGL ES 3.1 (set via `QSG_RHI_BACKEND` before `QGuiApplication` starts)
- **File picking**: Android SAF `OPEN_DOCUMENT`; `content://` URIs are copied into app cache before Assimp loads them; recents persisted in `QSettings`
- **Touch gestures**: single-finger rotate, two-finger pan/pinch zoom, double-tap fit, long-press pick; mouse still works for desktop debugging
- iOS is **not implemented** in this iteration

#### Rendering Modes
- **Phong Shading**: Classic lighting model
- **Wireframe Mode**: Display model mesh topology
- **Normal Visualization**: Vertex and face normal display
- **Flat Shading**: Unlit flat color rendering
- **PBR Rendering**: Physically-based rendering
- **Shadow Mapping**: Real-time shadow effects
- **Skybox**: Environment background rendering
- **Selection Highlight**: Object selection effects
- **Clipping Plane**: Geometric clipping display
- **Split Screen**: Multi-rendering mode comparison

### Implementation Status (2026-11-21)

All 12 render modes are implemented and verified on Windows (D3D11):
Phong, Wireframe (deduplicated edges), normal RGB, face/vertex normal lines,
flat shading, PBR (Cook-Torrance + metallic/roughness), shadow mapping
(compare sampler + 3x3 PCF), procedural skybox, selection highlight (CPU ray
picking), clipping plane (fragment discard), split screen.

Additional implemented features:
- Display styles: Shaded / Wireframe / Wire-Shaded / Realistic
- Orbit camera (rotation acts on the camera), camera-basis panning,
  9 view presets, adaptive near/far
- Axis and ground grid, 3D axis labels (X/Y/Z), 4-viewport multi-view
- Multi-document tabs, object list (visibility, translate/rotate/scale, undo/redo),
  duplicate/rename/delete, recent files
- Async model loading, node transforms, material color extraction, OBJ/STL export
- 5 procedural surfaces (plane, sphere, torus, cylinder, cone)
- Screenshot with custom resolution, HUD text overlay, cursor feedback
- Per-object materials with a dynamic 256-slot material buffer
- Assimp diffuse textures and procedural PBR image-based lighting
- Section capping for the clipping plane
- MSAA (2x/4x/8x), FXAA and depth-based AO post-processing
- Frustum culling, distance LOD (vertex clustering), GPU buffer pool,
  shared-material batching, render statistics in the HUD
- Node keyframe animation and skeletal skinning (GPU skinning via dynamic
  bone UBO, up to 128 bones, CPU fallback beyond that)
- View history with smooth camera transitions (Alt+Left / Alt+Right)
- QJSEngine script console and `plugins/*.js` auto-loading
- C++ ABI plugins (`ModelViewerPlugin` + demo plugin in `plugins_src/`)
- Scene state JSON export/import and shared-file local collaboration sync
- LAN real-time collaboration over TCP with optional session token and
  per-object last-writer-wins merge (`--collab-host`, `--collab-join`,
  `--collab-token`)
- Runtime shader editor (edit `shaders/*.vert|frag`, compile with Qt `qsb`,
  hot-rebuild pipelines) and custom script tool editor
- Command-line automation flags (`--help`)

All planned feature groups are implemented.

### Rendering Effects Gallery

#### Basic Rendering
![Basic Rendering](screenshots/Slide1.PNG)

#### Advanced Rendering Modes
![Advanced Rendering](screenshots/Slide2.PNG)

#### Textures and Materials
![Texture Rendering](screenshots/Slide3.PNG)

#### Transparency and Reflection
![Transparency Reflection](screenshots/Screenshot%2021-07-24%20150032.jpg)

#### PBR Material Rendering
![PBR Rendering](screenshots/Slide4.PNG)

#### Skybox Environment
![Skybox](screenshots/Slide5.PNG)

#### Cross-section View
![Cross-section](screenshots/Slide6.PNG)

#### Multi Cross-section View
![Multi Cross-section](screenshots/Slide7.PNG)

#### Multiple Projection Modes
![Multiple Projections](screenshots/Screenshot%2021-07-24%20223138.jpg)

### Project Structure

```
ModelViewer-Qt6/
├── src/                    # Source code directory
│   ├── core/               # Core data structures
│   │   ├── CpuMesh.h      # CPU-side mesh data
│   │   ├── Light.h         # Light data structure
│   │   └── Material.h      # Material data structure
│   ├── loader/             # Model loader
│   │   ├── ModelLoader.h    # Loader interface
│   │   └── ModelLoader.cpp # Assimp implementation
│   ├── math/               # Math library
│   │   ├── BoundingBox.h   # Bounding box calculation
│   │   ├── Camera.h        # Camera control
│   │   ├── Camera.cpp
│   │   ├── TrackBall.h     # Trackball controller
│   │   └── TrackBall.cpp
│   ├── renderer/           # Rendering engine
│   │   ├── RhiMesh.h      # GPU mesh management
│   │   ├── RhiMesh.cpp
│   │   ├── RhiRenderer.h  # Main renderer
│   │   └── RhiRenderer.cpp
│   ├── ui/                 # Desktop UI (Qt Widgets; not built on Android)
│   │   ├── MainWindow.h    # Main window
│   │   ├── MainWindow.cpp
│   │   ├── RhiWidget.h     # RHI rendering widget
│   │   └── RhiWidget.cpp
│   ├── net/ plugin/        # Desktop-only collaboration / script plugins
│   ├── mobile/             # Android bridge layer
│   │   ├── MobileViewerBridge.h/.cpp
│   │   ├── MobileFileHelper.h/.cpp
│   │   ├── MobileFileHelper_android.cpp
│   │   └── MobileRhiItem.h/.cpp
│   ├── qml/                # Android Qt Quick UI (5 QML files)
│   ├── shaders/            # GLSL/HLSL/MSL shader sources
│   ├── main.cpp            # Desktop entry point
│   └── main_mobile.cpp     # Android entry point
├── android/                # Android manifest + launcher icon
├── scripts/                # build_android.ps1
├── run.bat                 # adb launch + filtered logcat for Android
├── res/                  # Resource files
├── textures/              # Texture resources
├── fonts/                # Font files
└── docs/                 # Documentation directory
```

### Technical Architecture

#### Rendering Pipeline
- **Qt RHI Abstraction Layer**: Unified graphics API interface
- **Multi-pipeline Support**: Independent rendering pipeline for each rendering mode
- **Unified Buffer Management**: Efficient GPU data management
- **Shader System**: Automatic compilation and multi-platform support

#### Data Flow
```
Model File → Assimp Loading → CpuMesh → RhiMesh → GPU Rendering
```

#### Interaction System
- **Trackball Control**: Intuitive 3D rotation
- **Camera System**: Perspective/orthographic projection switching
- **View Fitting**: Automatically adjust viewport to include entire model
- **Mouse Interaction**: Rotation, panning, zooming operations

### Build Requirements

#### System Requirements
- **Operating System**: Windows 10+, macOS 10.15+, Linux (Ubuntu 18.04+)
- **Compiler**: MSVC 2019+, GCC 8+, Clang 10+
- **Graphics Driver**: OpenGL 4.3+ or DirectX 11+ support

#### Dependencies
- **Qt 6.9.3+**: GUI framework and RHI support
- **Assimp 5.0+**: 3D model loading library
- **CMake 3.20+**: Build system

#### Build Instructions

##### macOS (Recommended)
```bash
# 1. Install dependencies via Homebrew
brew install qt@6 assimp cmake ninja

# 2. Configure and build
mkdir build && cd build
cmake -DCMAKE_PREFIX_PATH=/opt/homebrew ..
cmake --build . --config Release

# 3. Run the application
./ModelViewer
```

##### Windows (Visual Studio)

assimp 的查找顺序：vcpkg 已安装 → 本地源码 → 联网拉取 v5.4.3。走源码构建时
桌面端编译为静态库，不需要额外部署 assimp DLL，也不依赖网络。

```bash
# 方式 A（离线可用）：assimp 5.4.3 源码放在仓库同级目录，自动探测
#   <parent>/third_party/assimp-5.4.3/
#   或显式指定：cmake -B build -S . -DASSIMP_LOCAL_SOURCE_DIR=<assimp-src>

# 方式 B：用 vcpkg 装（根目录由 VCPKG_ROOT / D:/vcpkg / C:/vcpkg 自动探测）
git clone https://github.com/Microsoft/vcpkg.git
cd vcpkg && ./bootstrap-vcpkg.bat && vcpkg install assimp:x64-windows

# 配置（Qt 从 C:/Qt/6.* 或 D:/Qt/6.* 自动探测；也可 -DQT_ROOT=<path-to-qt-kit>）
cmake -B build -S .

# 构建
cmake --build build

# 运行（走 vcpkg 时 assimp/Qt DLL 需在 PATH，或 use windeployqt）
build/ModelViewer.exe
```

> 两种方式都找不到时才会联网 `FetchContent` 拉取 v5.4.3（需要能访问 GitHub）。
> vcpkg 模式下 `VCPKG_APPLOCAL_DEPS` 默认关闭，避免 `applocal.ps1` 在部分
> PowerShell/AMSI 环境崩溃；部署走 PATH 或 `windeployqt`。

##### Linux (Ubuntu/Debian)
```bash
# 1. Install dependencies
sudo apt-get install qt6-base-dev qt6-tools-dev libassimp-dev cmake ninja-build

# 2. Configure and build
mkdir build && cd build
cmake ..
cmake --build . --config Release

# 3. Run the application
./ModelViewer
```

##### Android (Qt Creator / Windows)
- Install Qt 6.9+ for Android (`arm64-v8a`), Android SDK (platform 34), NDK and JDK 17.
- Open the project with an Android kit and build/run the `ModelViewer_make_apk` target.
- The APK is written to `src/android-build-ModelViewer/build/outputs/apk/debug/`; package id is
  `org.qtproject.example.ModelViewer`, activity `org.qtproject.qt.android.bindings.QtActivity`.
- `scripts/build_android.ps1` configures with `-DANDROID_PLATFORM=android-26` (its `--target apk`
  line is stale for Qt 6.11 — use the generated `ModelViewer_make_apk` target instead).
- Run `run.bat` to clear logcat, launch the app, lock onto its PID and stream only its logs.
- Details and troubleshooting: `docs/ModelViewer-Qt6-移动端扩展文档.md`.

### Usage Guide

#### Basic Operations
1. **Open Model**: File → Open, select a supported 3D model file
2. **View Control**:
   - Left mouse drag: rotate (or the active interaction tool)
   - Middle/right mouse drag: pan
   - Mouse wheel: zoom
3. **Display Style**: View → Display Style
   (Shaded / Wireframe / Wire-Shaded / Realistic)
4. **Rendering Mode**: View menu (12 modes)
5. **Multi-View**: View → Multi-View (4 viewports)
6. **Object Dock**: right side, visibility + translate/rotate/scale + undo/redo
7. **Parametric Surfaces**: File → New Parametric Surface
8. **Export**: File → Save As / Export (OBJ / STL)

#### Advanced Features
- **Material Settings**: Tools → Material Settings, adjust lighting parameters
- **Light Settings**: Tools → Light Settings, configure light source properties
- **Background Settings**: Tools → Background Settings, customize background color
- **Screenshot**: Tools → Screenshot, save current rendering frame (optional WxH)
- **Anti-Aliasing / Post**: View → Anti-Aliasing (MSAA 2x/4x/8x),
  View → Post-Processing (FXAA, Depth AO)
- **Animation**: Tools → Animation (play/pause, stop, clip info)
- **Model Editing**: Edit menu or object dock (Duplicate `Ctrl+D`,
  Rename `F2`, Delete `Del`)
- **Script Console**: Tools → Script Console; `viewer.*` API and `console.log()`.
  JavaScript files in `plugins/` next to the executable auto-load.
- **Shader Editor**: Tools → Shader Editor; edit GLSL sources, compile with
  `qsb`, hot-reload pipelines, restore built-ins. CLI: `--shader <file>`.
- **Tool Editor**: Tools → Custom Tool Editor; create/edit/run `plugins/*.js`
  script tools.
- **C++ Plugins**: drop plugin DLLs into `plugins/`; a demo plugin is built
  from `plugins_src/DemoPlugin`.
- **Collaboration**: Tools → Collaboration (export/import scene JSON,
  local shared-file sync, or host/join a TCP session)
- **View History**: View → View History (Back / Forward, Alt+Left / Alt+Right)
- **Automation flags**: `--msaa`, `--fxaa`, `--ao`, `--animate`, `--anim-time`,
  `--script`, `--scene-export`, `--scene-import`, `--collab-host`,
  `--collab-join`, `--stats`
- **Desktop only**: script/shader/tool editors, C++ plugins and collaboration live in
  `src/ui/`, `src/net/` and `src/plugin/` and are **not built on Android**

#### Keyboard Shortcuts
- `Space`: Reset view, `F`: Fit to view
- `1`-`9`: View presets (front/back/left/right/top/bottom/isometric/dimetric/trimetric)
- `W`: Wireframe, `N`: Normals, `S`: Shadows, `L`: Lighting toggle
- `P`: Perspective/orthographic, `M`: Multi-view, `A`: Axis, `G`: Grid
- `R`/`T`/`Z`/`V`: Rotate/Pan/Zoom/Select tool
- `Ctrl+T` / `Ctrl+W`: New / close tab, `Ctrl+Z` / `Ctrl+Y`: Undo / redo
- `Ctrl+D` / `F2` / `Del`: Duplicate / rename / delete object
- `Ctrl+P`: Play/pause animation
- `Alt+Left` / `Alt+Right`: View history back / forward
- `F11`: Fullscreen

### Development Guide

#### Code Standards
- Follow Google C++ coding conventions
- Use clear comments and detailed API documentation
- Adopt modern C++ features (C++17)
- RAII resource management

#### Extension Development
1. **Add New Rendering Mode**:
   - Add enum value in `RhiRenderer.h`
   - Implement corresponding `buildXXXPipeline()` method
   - Create corresponding shader files

2. **Support New Model Format**:
   - Extend format list in `ModelLoader.cpp`
   - Add specific data conversion logic

3. **Custom UI Components**:
   - Inherit from existing widget classes
   - Use Qt signal-slot mechanism

### Performance Optimization

#### Rendering Optimization
- **Batch Rendering**: Reduce draw calls
- **Frustum Culling**: Avoid rendering invisible objects
- **LOD System**: Distance-based level of detail
- **Instanced Rendering**: Optimization for large numbers of identical objects

#### Memory Management
- **Object Pool**: Reuse temporary objects
- **Deferred Release**: Safe GPU resource release
- **Smart Pointers**: Automatic memory management

### Troubleshooting

#### Common Issues
1. **Model Loading Failure**
   - Check if file format is supported
   - Verify file path is correct
   - Check console error messages

2. **Rendering Anomalies**
   - Update graphics driver
   - Check OpenGL/DirectX support
   - Try different rendering modes

3. **Compilation Errors**
   - Verify dependency library versions
   - Check CMake configuration
   - Verify compiler version

4. **Android runtime / packaging issues**
   - `Cannot find application binary ... libModelViewer_arm64-v8a.so`: Debug postfix `d` must be
     disabled (`CMAKE_DEBUG_POSTFIX ""`)
   - `UnsatisfiedLinkError: libomp.so not found`: Android build must not link OpenMP
   - `No such file or directory` when loading `MobileViewer.qml`: keep
     `RESOURCE_PREFIX "/qt/qml"` in `qt_add_qml_module`
   - `undefined symbol: MobileFileHelper::pickModel()`: include `<QtCore/qglobal.h>`
     before the `Q_OS_ANDROID` guard in `MobileFileHelper_android.cpp`
   - Use `run.bat` to see only the app process log (including native crash stacks)

#### Debugging Tips
- Use Qt Creator debugger
- Enable RHI debug layer
- Check shader compilation logs
- Monitor GPU memory usage

### Contributing Guidelines

#### Commit Standards
- Use clear commit messages
- Follow existing code style
- Add appropriate tests
- Update relevant documentation

#### Development Workflow
1. Fork the project repository
2. Create a feature branch
3. Develop and test
4. Submit Pull Request

### License

This project is licensed under the Apache License 2.0. See [LICENSE](LICENSE) file for details.

### Acknowledgments

- **Qt Team**: Excellent cross-platform framework
- **Assimp Team**: Powerful 3D model loading library
- **Open Source Community**: Support from various tools and libraries

### Contact

- **Project Homepage**: https://github.com/yuenar/ModelViewer-Qt6
- **Issue Tracking**: GitHub Issues
- **Documentation**: Detailed documentation in docs/ directory

---

**Thank you for using ModelViewer-Qt6!** 🎉

If this project is helpful to you, please consider giving us a ⭐ Star!

---

## 中文

基于 Qt6 RHI 的跨平台 3D 模型查看器

## 项目简介

ModelViewer-Qt6 是一个现代化的 3D 模型查看器，使用 Qt6 的 RHI（Rendering Hardware Interface）框架实现跨平台硬件加速渲染。支持多种 3D 模型格式，提供丰富的渲染模式和交互功能。桌面端支持 Windows / macOS / Linux，**Android（arm64-v8a）使用同一套渲染核心另有独立入口**。

![渲染效果截图](screenshots/Screenshot%2021-07-24%20172616.jpg)

## 主要特性

### 核心功能
- **多格式支持**：基于 Assimp 库支持 OBJ、FBX、GLTF、3DS、DAE、STL 等主流 3D 格式
- **跨平台渲染**：通过 Qt RHI 支持 OpenGL、DirectX、Vulkan、Metal 等图形 API
- **硬件加速**：充分利用 GPU 进行高性能渲染
- **现代 C++**：使用 C++17 标准和 Google C++ 编码规范

### Android / 移动端
- **独立入口**：`src/main_mobile.cpp`（QGuiApplication + Qt Quick），桌面仍用 `src/main.cpp` + Qt Widgets
- **QML 界面**：`src/qml/` 下 5 个 QML；桥接单例 `ViewerBridge` / `FileHelper`，3D 控件 `RhiView`
- **后端选择**：`SDK_INT > 31` 用 Vulkan，否则 OpenGL ES 3.1；必须在 `QGuiApplication` 构造前写 `QSG_RHI_BACKEND`
- **文件选择**：Android SAF `OPEN_DOCUMENT`，`content://` URI 先拷贝到应用 cache 再交给 Assimp；最近打开存 `QSettings`
- **触摸手势**：单指旋转、双指平移/捏合缩放、双击适配、长按拾取；桌面调试鼠标同样可用
- iOS 本轮**未实现**

### 渲染模式
- **Phong 着色**：经典的光照模型
- **线框模式**：显示模型网格拓扑结构
- **法线可视化**：顶点法线和面法线显示
- **平面着色**：无光照的平面颜色渲染
- **PBR 渲染**：基于物理的渲染
- **阴影映射**：实时阴影效果
- **天空盒**：环境背景渲染
- **选择高亮**：物体选中效果
- **裁剪平面**：几何体裁剪显示
- **分屏对比**：多种渲染模式对比

### 实现状态（2026-11-21）

12 种渲染模式已全部实现并在 Windows（D3D11）验证通过：
Phong、线框（去重线段）、法线 RGB、面/顶点法线线段、平面着色、
PBR（Cook-Torrance + metallic/roughness）、阴影映射（比较采样器 + 3x3 PCF）、
程序化天空盒、选择高亮（CPU 射线拾取）、裁剪平面（片元 discard）、分屏。

新增功能：
- 四种显示风格：Shaded / Wireframe / Wire-Shaded / Realistic
- 相机绕 pivot 旋转、基于相机基向量的平移、9 个视图预设、自适应近远面
- 坐标轴 + 地面网格 + 3D 轴标签（X/Y/Z）、四视口多视图
- 多文档标签页、对象列表（可见性、平移/旋转/缩放、撤销/重做）、
  复制/重命名/删除、最近文件
- 异步加载、节点变换、材质颜色提取、OBJ/STL 导出
- 5 种参数曲面（平面/球/环/圆柱/圆锥）
- 自定义分辨率截图、HUD 文字覆盖层、光标反馈
- 逐对象材质（256 槽动态材质缓冲）
- Assimp 漫反射贴图 + PBR 程序化环境光照（IBL）
- 裁剪平面剖面的封盖几何
- MSAA（2x/4x/8x）、FXAA、基于深度的 AO 后处理
- 视锥剔除、距离 LOD（顶点聚类）、GPU 缓冲池、同材质批处理、HUD 渲染统计
- 节点关键帧动画与骨骼蒙皮（GPU 蒙皮：动态骨骼 UBO，最多 128 骨骼，超出回退 CPU）
- 视图历史与平滑相机过渡（Alt+← / Alt+→）
- QJSEngine 脚本控制台与 `plugins/*.js` 自动加载
- C++ ABI 插件（`ModelViewerPlugin` 接口 + `plugins_src/` 示例插件）
- 场景状态 JSON 导入/导出与共享文件本地协作同步
- 基于 TCP 的局域网实时协作（可选会话令牌 + 逐对象时间戳合并；`--collab-token`）
- 运行时着色器编辑器（编辑 `shaders/*.vert|frag`，用 Qt `qsb` 编译并热重建管线）
  与自定义脚本工具编辑器
- 命令行自动化参数（`--help`）

计划内的功能组已全部实现。

### 渲染效果展示

#### 基础渲染
![基础渲染](screenshots/Slide1.PNG)

#### 高级渲染模式
![高级渲染](screenshots/Slide2.PNG)

#### 纹理和材质
![纹理渲染](screenshots/Slide3.PNG)

#### 透明度和反射
![透明反射](screenshots/Screenshot%2021-07-24%20150032.jpg)

#### PBR 材质渲染
![PBR 渲染](screenshots/Slide4.PNG)

#### 天空盒环境
![天空盒](screenshots/Slide5.PNG)

#### 剖面视图
![剖面视图](screenshots/Slide6.PNG)

#### 多剖面视图
![多剖面](screenshots/Slide7.PNG)

#### 多投影模式
![多投影](screenshots/Screenshot%2021-07-24%20223138.jpg)

## 项目结构

```
ModelViewer-Qt6/
├── src/                    # 源代码目录
│   ├── core/               # 核心数据结构
│   │   ├── CpuMesh.h      # CPU 端网格数据
│   │   ├── Light.h         # 光源数据结构
│   │   └── Material.h      # 材质数据结构
│   ├── loader/             # 模型加载器
│   │   ├── ModelLoader.h    # 加载器接口
│   │   └── ModelLoader.cpp # Assimp 加载实现
│   ├── math/               # 数学库
│   │   ├── BoundingBox.h   # 包围盒计算
│   │   ├── Camera.h        # 摄像机控制
│   │   ├── Camera.cpp
│   │   ├── TrackBall.h     # 轨迹球控制器
│   │   └── TrackBall.cpp
│   ├── renderer/           # 渲染引擎
│   │   ├── RhiMesh.h      # GPU 网格管理
│   │   ├── RhiMesh.cpp
│   │   ├── RhiRenderer.h  # 主渲染器
│   │   └── RhiRenderer.cpp
│   ├── ui/                 # 桌面 UI（Qt Widgets，Android 不编译）
│   │   ├── MainWindow.h    # 主窗口
│   │   ├── MainWindow.cpp
│   │   ├── RhiWidget.h     # RHI 渲染控件
│   │   └── RhiWidget.cpp
│   ├── net/ plugin/        # 桌面协作会话 / 脚本插件（Android 不编译）
│   ├── mobile/             # Android 桥接层
│   │   ├── MobileViewerBridge.h/.cpp
│   │   ├── MobileFileHelper.h/.cpp
│   │   ├── MobileFileHelper_android.cpp
│   │   └── MobileRhiItem.h/.cpp
│   ├── qml/                # Android Qt Quick 界面（5 个 QML）
│   ├── shaders/            # 着色器源码（460 / 310 es / HLSL 50 / MSL 12）
│   ├── main.cpp           # 桌面入口
│   └── main_mobile.cpp    # Android 入口
├── android/               # AndroidManifest.xml + 图标
├── scripts/               # build_android.ps1
├── run.bat                # adb 启动 + 仅显示本进程日志
├── res/                  # 资源文件
├── textures/              # 纹理资源
├── fonts/                # 字体文件
└── docs/                 # 文档目录
```

## 技术架构

### 渲染管线
- **Qt RHI 抽象层**：统一的图形 API 接口
- **多管线支持**：每种渲染模式独立的渲染管线
- **统一缓冲区**：高效的 GPU 数据管理
- **着色器系统**：自动编译和多平台支持

### 数据流
```
模型文件 → Assimp 加载 → CpuMesh → RhiMesh → GPU 渲染
```

### 交互系统
- **轨迹球控制**：直观的 3D 旋转
- **摄像机系统**：透视/正交投影切换
- **视图适配**：自动调整视角以包含整个模型
- **鼠标交互**：旋转、平移、缩放操作

## 构建要求

### 系统要求
- **操作系统**：Windows 10+、macOS 10.15+、Linux (Ubuntu 18.04+)
- **编译器**：MSVC 2019+、GCC 8+、Clang 10+
- **图形驱动**：支持 OpenGL 4.3+ 或 DirectX 11+

### 依赖库
- **Qt 6.9.3+**：GUI 框架和 RHI 支持
- **vcpkg**：C++ 包管理器
- **Assimp 5.0+**：3D 模型加载库

### 构建步骤

#### Windows (Visual Studio)
```bash
# 1. 安装 vcpkg 与依赖
git clone https://github.com/Microsoft/vcpkg.git
cd vcpkg
./bootstrap-vcpkg.bat
vcpkg install assimp:x64-windows

# 2. 从仓库根目录配置（Qt 自动探测 D:/Qt/6.*）
cmake -B build -S .
#    若 Qt 安装在别处，追加 -DQT_ROOT=<Qt kit 路径>

# 3. 编译
cmake --build build --config Release

# 4. 运行（Qt/assimp DLL 需加入 PATH，或使用 windeployqt）
build/Release/ModelViewer.exe
```

> 默认关闭 `VCPKG_APPLOCAL_DEPS`，避免 `applocal.ps1` 在部分环境的
> PowerShell/AMSI 崩溃；依赖通过 PATH 或 `windeployqt` 部署。

#### Linux/macOS
```bash
# 1. 安装依赖
sudo apt-get install qt6-base-dev qt6-tools-dev assimp-dev

# 2. 配置和编译
mkdir build && cd build
cmake ..
make -j$(nproc)
```

#### Android（Qt Creator / Windows）
- 需要 Qt 6.9+ for Android（arm64-v8a）、Android SDK（platform 34）、NDK、JDK 17。
- 用 Android kit 打开工程，构建 `ModelViewer_make_apk` 目标；APK 位于
  `src/android-build-ModelViewer/build/outputs/apk/debug/`。
- 包名 `org.qtproject.example.ModelViewer`，入口 Activity
  `org.qtproject.qt.android.bindings.QtActivity`。
- `scripts/build_android.ps1` 用 `-DANDROID_PLATFORM=android-26` 配置；脚本里的
  `--target apk` 对 Qt 6.11 已过时，以上面的目标名为准。
- 运行根目录 `run.bat`：清日志 → 启动 → 锁定 PID → 只看本进程日志。
- 完整实现说明与故障排查见 `docs/ModelViewer-Qt6-移动端扩展文档.md`。

## 使用指南

### 基本操作
1. **打开模型**：文件 → 打开，选择支持的 3D 模型文件
2. **视图控制**：
   - 鼠标左键拖拽：旋转（或当前交互工具）
   - 鼠标中键/右键拖拽：平移
   - 鼠标滚轮：缩放
3. **显示风格**：视图 → Display Style（Shaded/Wireframe/Wire-Shaded/Realistic）
4. **渲染模式**：视图菜单（12 种）
5. **多视口**：视图 → Multi-View（四视口）
6. **对象面板**：右侧，可见性 + 平移/旋转/缩放 + 撤销/重做
7. **参数曲面**：文件 → New Parametric Surface
8. **导出**：文件 → Save As / Export（OBJ / STL）

### 高级功能
- **材质设置**：工具 → 材质设置，调整光照参数
- **光照设置**：工具 → 光照设置，配置光源属性
- **背景设置**：工具 → 背景设置，自定义背景颜色
- **截图功能**：工具 → 截图，保存当前渲染画面（可选 WxH 分辨率）
- **抗锯齿 / 后处理**：视图 → Anti-Aliasing（MSAA 2x/4x/8x）、
  视图 → Post-Processing（FXAA、Depth AO）
- **动画**：工具 → Animation（播放/暂停、停止、片段信息）
- **模型编辑**：编辑菜单或对象面板（复制 `Ctrl+D`、重命名 `F2`、删除 `Del`）
- **脚本控制台**：工具 → Script Console，使用 `viewer.*` API 与
  `console.log()`；可执行文件旁 `plugins/` 内的 `.js` 会自动加载
- **着色器编辑器**：工具 → Shader Editor，编辑 GLSL 源码，用 `qsb` 编译并热重建
  管线，可恢复内置版本；命令行 `--shader <file>`
- **工具编辑器**：工具 → Custom Tool Editor，新建/编辑/运行 `plugins/*.js` 脚本工具
- **C++ 插件**：将插件 DLL 放入 `plugins/`；`plugins_src/DemoPlugin` 提供示例插件
- **协作**：工具 → Collaboration（场景 JSON 导入/导出、共享文件本地同步、
  TCP 主机/加入会话）
- **视图历史**：视图 → View History（Back / Forward，Alt+← / Alt+→）
- **自动化参数**：`--msaa`、`--fxaa`、`--ao`、`--animate`、`--anim-time`、
  `--script`、`--shader`、`--scene-export`、`--scene-import`、`--collab-host`、
  `--collab-join`、`--collab-token`、`--stats`
- **仅桌面**：脚本/着色器/工具编辑器、C++ 插件、协作功能位于 `src/ui/`、`src/net/`、
  `src/plugin/`，Android 构建不编译

### 快捷键
- `Space`：重置视图，`F`：适配视图
- `1`-`9`：视图预设（前/后/左/右/顶/底/等轴测/二轴测/三轴测）
- `W`：线框，`N`：法线，`S`：阴影，`L`：光照切换
- `P`：透视/正交，`M`：多视口，`A`：坐标轴，`G`：网格
- `R`/`T`/`Z`/`V`：旋转/平移/缩放/选择工具
- `Ctrl+T` / `Ctrl+W`：新建/关闭标签页，`Ctrl+Z` / `Ctrl+Y`：撤销/重做
- `Ctrl+D` / `F2` / `Del`：复制 / 重命名 / 删除对象
- `Ctrl+P`：播放/暂停动画
- `Alt+←` / `Alt+→`：视图历史后退 / 前进
- `F11`：全屏模式

## 开发指南

### 代码规范
- 遵循 Google C++ 编码规范
- 使用中文注释，提供详细的 API 文档
- 采用现代 C++ 特性（C++17）
- RAII 资源管理

### 扩展开发
1. **添加新渲染模式**：
   - 在 `RhiRenderer.h` 中添加枚举值
   - 实现对应的 `buildXXXPipeline()` 方法
   - 创建相应的着色器文件

2. **支持新模型格式**：
   - 扩展 `ModelLoader.cpp` 中的格式列表
   - 添加特定的数据转换逻辑

3. **自定义 UI 组件**：
   - 继承现有控件类
   - 使用 Qt 信号槽机制

## 性能优化

### 渲染优化
- **批处理渲染**：减少绘制调用
- **视锥剔除**：避免渲染不可见物体
- **LOD 系统**：距离相关的细节层次
- **实例化渲染**：大量相同物体优化

### 内存管理
- **对象池**：复用临时对象
- **延迟释放**：GPU 资源安全释放
- **智能指针**：自动内存管理

## 故障排除

### 常见问题
1. **模型加载失败**
   - 检查文件格式是否支持
   - 确认文件路径正确
   - 查看控制台错误信息

2. **渲染异常**
   - 更新显卡驱动
   - 检查 OpenGL/DirectX 支持
   - 尝试不同的渲染模式

3. **编译错误**
   - 确认依赖库版本
   - 检查 CMake 配置
   - 验证编译器版本

4. **Android 运行 / 打包问题**
   - `Cannot find application binary ... libModelViewer_arm64-v8a.so`：必须清空 Debug 后缀
     （`CMAKE_DEBUG_POSTFIX ""`）
   - `UnsatisfiedLinkError: libomp.so not found`：Android 端不要链接 OpenMP
   - 加载 `MobileViewer.qml` 报 `No such file or directory`：`qt_add_qml_module` 必须显式
     `RESOURCE_PREFIX "/qt/qml"`
   - `undefined symbol: MobileFileHelper::pickModel()`：`MobileFileHelper_android.cpp` 在
     `Q_OS_ANDROID` 守卫之前先包含 `<QtCore/qglobal.h>`
   - 用 `run.bat` 只看本进程日志（包含原生崩溃栈）

### 调试技巧
- 使用 Qt Creator 调试器
- 启用 RHI 调试层
- 检查着色器编译日志
- 监控 GPU 内存使用

## 贡献指南

### 提交规范
- 使用清晰的提交信息
- 遵循现有代码风格
- 添加适当的测试
- 更新相关文档

### 开发流程
1. Fork 项目仓库
2. 创建功能分支
3. 开发和测试
4. 提交 Pull Request

## 许可证

本项目采用 Apache License 2.0 许可证，详见 [LICENSE](LICENSE) 文件。

## 致谢

- **Qt 团队**：提供优秀的跨平台框架
- **Assimp 团队**：强大的 3D 模型加载库
- **开源社区**：各种工具和库的支持

## 联系方式

- **项目主页**：https://github.com/yuenar/ModelViewer-Qt6
- **问题反馈**：GitHub Issues
- **文档**：docs/ 目录下的详细文档

---

**感谢使用 ModelViewer-Qt6！** 🎉

如果这个项目对您有帮助，请考虑给我们一个 ⭐ Star !
