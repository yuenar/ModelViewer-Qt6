# Tests 目录

本目录包含桌面端的自动化测试：不依赖 GPU 的 QtTest 单元测试，以及通过真实程序截图与基线比对的无头冒烟测试。对应 CI 配置见 `../.github/workflows/ci.yml`。

## 文件说明

| 文件 | 职责 |
|---|---|
| `CMakeLists.txt` | 定义 `ModelViewerTests`（`test_core.cpp`）与 `ModelViewerSmoke`（`smoke_compare.cpp`）两个目标，并注册 `core` / `smoke_screenshots` 两个 CTest 用例 |
| `test_core.cpp` | 核心数学与 I/O 单测：`QTEST_GUILESS_MAIN(CoreTests)`，不创建窗口、不依赖 GPU |
| `smoke_compare.cpp` | 启动真实 `ModelViewer` 渲染固定场景，与 `baseline/` 逐像素比对，失败时输出差异图 |
| `baseline/` | 4 张参考 PNG：`shaded_sphere.png`、`wireframe_torus.png`、`pbr_cone_axes.png`、`flat_cylinder.png` |

## 单元测试覆盖

`test_core.cpp` 共 9 个测试槽：

- `loggingWritesFile` - 日志落盘、内存最近记录与 `Log::shutdown()`
- `translationProvidesChinese` - 加载 `.qm` 校验 `MainWindow` / `PreferencesDialog` 译文
- `modelLoaderReportsCorruptFile` - 损坏 glTF 返回含 Reason 的错误信息
- `boundingBoxBasics` - 包围盒 `expand()` / `radius()` / `isEmpty()`
- `cameraProjectionRoundTrip` - 透视投影与反投影一致性
- `cameraFitOrthographicContainsBox` - 正交 `fitToView()` 包含包围盒
- `triangleBvhMatchesBruteForce` - BVH 与暴力 Möller–Trumbore 的 200 条随机射线一致性
- `exportObjAndStlAreParseable` - OBJ / STL 文本结构并用 assimp 回读校验三角面数
- `exportGlbIsParseable` - GLB 头/JSON、meshes/materials/images 数量与 assimp glTF2 回读

单元测试只编译纯数学/IO 源文件（`../src/math/{BoundingBox,Camera,TrackBall}.cpp`、`../src/core/{TriangleBvh,Log}.cpp`、`../src/loader/{ModelExporter,ModelLoader}.cpp`），链接 `Qt6::Core/Gui/Test` 与 `assimp::assimp`。翻译用例依赖 `add_dependencies(ModelViewerTests ModelViewer)` 与宏 `MODELVIEWER_QM_PATH`。

## 截图冒烟比对

```bash
ModelViewerSmoke --app <ModelViewer.exe> --baseline <dir> --work <dir> [--update]
```

- 固定参数：`--screenshot --delay 1200 --window-size 800x500 --hide-panels --language en --settings-dir`，每个用例使用独立的设置目录并设置 `QT_SCALE_FACTOR=1`、`QT_ENABLE_HIGHDPI_SCALING=0`
- 判定阈值：全图平均绝对差 `≤ 10`、单通道差 `> 24` 的像素占比 `≤ 5%`
- 失败时写出 `<name>_diff.png`；`--update` 会用当前渲染覆盖基线，仅在人工确认改动符合预期后使用
- CTest 中该用例设 `TIMEOUT 180`、`LABELS smoke`、`RUN_SERIAL TRUE`

## 运行方式

```bash
cmake -B build -S ..
cmake --build build
ctest --test-dir build --output-on-failure
```

## 已知范围

场景 JSON / `.mvproj` 往返尚未覆盖（依赖 `MainWindow` / `RhiWidget`，需先抽出无 UI 的编解码层）；测试网格与截图均由程序化场景生成，未加入外部模型夹具；像素容差用于兼容不同驱动，CI 目前只有 Windows 矩阵。
