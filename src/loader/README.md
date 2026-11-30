# Loader 模块

本模块负责加载各种 3D 模型文件格式，将其转换为应用程序内部的 `CpuMesh` 数据结构。

## 文件说明

### ModelLoader.h
模型加载器的头文件，定义了加载器接口。

**主要接口：**
```cpp
#include "core/Animation.h"   // ModelAsset 定义在此

class ModelLoader {
public:
    ModelAsset loadCPU(const QString& filePath);  // 同步加载，返回网格 + 动画
};
```

`ModelAsset { QVector<CpuMesh> meshes; QVector<AnimationClip> animations; }` 定义在
`src/core/Animation.h`。加载失败时 `meshes` 为空。

### ModelLoader.cpp
模型加载器的实现文件。

**核心功能：**
- 基于 Assimp 库的多格式模型加载
- 自动格式检测和验证
- 数据格式转换和优化
- 错误处理和日志记录
- 从 Assimp 读取 glTF `alphaMode` / `baseColorFactor.a`、法线/金属粗糙度贴图、
  切线与 PBR 因子；透明度写入 `CpuMesh::opacity` / `alphaMode` / `alphaCutoff`
- 加载失败时通过 `ModelAsset::errorMessage` 返回原因与建议（不支持格式、Assimp 失败、
  贴图缺失），并写日志

### ModelExporter.h/.cpp
导出器（D3）：把当前场景的 `CpuMesh` 写出为常用交换格式。

**主要接口：**
```cpp
bool exportOBJ(const QVector<CpuMesh>& meshes, const QString& path, QString* error);
bool exportSTL(const QVector<CpuMesh>& meshes, const QString& path, QString* error);
bool exportGLB(const GltfScene& scene, const QString& path, QString* error);
```

`GltfScene` 包含 `meshes`、逐网格 `materials` / `meshTransforms` 与 `nodes`
（`GltfNode` 描述名称、父节点索引、局部变换、直接挂载的网格索引）。
`exportGLB()` 手写 glTF 2.0 二进制容器：

- POSITION / NORMAL / TEXCOORD_0 / TANGENT（float）+ Uint32 索引，position 带 min/max
- 逐网格 PBR 材质：baseColorFactor、metallic/roughness factor、alphaMode/alphaCutoff、
  normalTexture（按 `normalFlipY` 决定是否翻转 Y）
- 漫反射 / 金属粗糙度 / 法线贴图编码为 PNG 并内嵌 `bufferView`，按 `QImage::cacheKey()` 去重
- 场景节点层级与网格局部变换写入 `nodes` / `meshes`；未导出骨骼、蒙皮与动画
- 使用 `QSaveFile` 原子写入，失败原因写入 `errorMessage`

### EnvironmentMap.h/.cpp
HDRI 环境贴图加载与 IBL 预处理（A6）：

- `EnvironmentMap::load()` - 解码 Radiance HDR（自实现 RGBE/RLE）、EXR/PNG/JPG
  （Qt imageformats，缺失插件会返回明确错误），sRGB→线性，宽度限制 2048 并盒式降采样
- `computeIbl()` - 逐级“球面模糊 + 2x2 降采样”，得到粗糙度递增的等距柱状 IBL 层级
- `loadOrComputeIbl()` - 按“源像素内容哈希 + 尺寸 + IBL 参数”缓存到应用缓存目录的
  `ibl/`，命中直接读取，损坏自动重算

## 支持的文件格式

通过 Assimp 库，支持以下主流 3D 模型格式：

**常用格式：**
- OBJ (.obj) - Wavefront OBJ 文件
- FBX (.fbx) - Autodesk FBX 文件
- GLTF (.gltf, .glb) - GL Transmission Format
- 3DS (.3ds) - 3D Studio Max 文件
- DAE (.dae) - COLLADA 文件
- STL (.stl) - 立体光刻文件

**其他格式：**
- BLEND (.blend) - Blender 文件
- X (.x) - DirectX X 文件
- PLY (.ply) - Stanford PLY 文件
- 等等...

## 加载流程

1. **文件验证** - 检查文件是否存在和格式是否支持
2. **Assimp 导入** - 使用 Assimp 导入场景数据
3. **数据转换** - 将 Assimp 数据结构转换为 `CpuMesh`
4. **坐标系统转换** - 统一为右手坐标系
5. **法线计算** - 为缺失法线的网格计算顶点法线
6. **包围盒计算** - 计算每个网格的包围盒
7. **内存优化** - 优化顶点数据和索引数组

## 数据处理

**顶点数据处理：**
- 位置坐标直接映射
- 法线向量标准化
- 纹理坐标翻转（Y 轴）
- 切线空间计算（如需要）

**网格优化：**
- 移除重复顶点
- 优化索引顺序
- 计算包围盒
- 验证数据完整性

## 错误处理

- 文件不存在或无法读取
- 不支持的文件格式
- Assimp 导入失败
- 数据转换错误
- 内存不足等异常情况

## 导出格式

| 格式 | 接口 | 说明 |
|---|---|---|
| OBJ | `exportOBJ()` | 位置 + 法线 + 面索引，不写贴图 |
| STL | `exportSTL()` | ASCII 三角面 + 面法线 |
| GLB | `exportGLB()` | glTF 2.0 二进制，含节点层级、PBR 材质与内嵌 PNG 贴图；不含动画 |

桌面端 File → Save As / Export 支持三种格式，命令行 `--export <file>` 按扩展名分派；
`--turntable <dir>` 与 `--view-shots <dir>` 输出 PNG 序列，不经过本模块。

## 性能考虑

- `loadCPU()` 是同步接口，本身不创建线程
- 桌面 / 移动端的不阻塞加载由调用方完成：移动端 `MobileViewerBridge::loadModel()` 用
  `QtConcurrent::run` + `QFutureWatcher<ModelAsset>`，回调回 GUI 线程更新场景
- 缓存机制（可扩展）

## 使用示例

```cpp
ModelLoader loader;
ModelAsset asset = loader.loadCPU("model.obj");

if (!asset.meshes.isEmpty()) {
    for (const auto& mesh : asset.meshes) {
        qDebug() << "Loaded mesh with" << mesh.vertices.size() << "vertices";
    }
    // asset.animations 可直接交给动画系统 / MobileViewerBridge
}
```

## 依赖项

- **Assimp** - Open Asset Import Library，用于多格式 3D 模型加载
- **Qt Core** - 用于文件路径处理和容器类

## Android 文件来源

Android 上系统文件选择器返回的是 `content://` URI，Assimp / `QFile` 不能直接读取。
`MobileFileHelper_android.cpp` 通过 `ContentResolver.openInputStream` 把内容拷贝到
`<CacheLocation>/modelview_import/<时间戳>[.ext]` 后，`MobileViewer.qml` 才把该本地路径
传给 `ViewerBridge.loadModel()` → `loadCPU()`。

## 扩展性

模块设计支持：
- 添加新的文件格式支持
- 自定义数据转换规则
- 由调用方实现进度反馈与异步加载（移动端已实现）
