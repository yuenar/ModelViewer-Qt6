# Core 模块

本模块包含 ModelViewer 的核心数据结构，定义了应用程序中使用的基础数据类型。

## 文件说明

### CpuMesh.h
定义了 CPU 端的网格数据结构。

**主要结构：**
```cpp
struct CpuMesh {
    struct Vertex {
        QVector3D position;    // 顶点位置
        QVector3D normal;      // 顶点法线
        QVector2D texCoord;    // 纹理坐标
        QVector4D tangent;     // 切线（w 为手性，法线贴图 TBN 使用）
    };
    
    QVector<Vertex> vertices;  // 顶点数组
    QVector<quint32> indices;  // 索引数组（每 3 个索引一个三角形）
    BoundingBox bbox;         // 包围盒（API 为 expand() / radius() / isEmpty()）
    QString name;             // 网格名称
    QVector3D baseColor;      // 材质基础色
    QImage diffuseTexture;    // 漫反射贴图（移动端由渲染线程上传）
    QImage normalTexture;     // 法线贴图（PBR）
    QImage metallicRoughnessTexture; // 金属度/粗糙度贴图（按 glTF 约定取 G/B 通道）
    float opacity = 1.0f;     // 不透明度
    int alphaMode = 0;        // 0 不透明 / 1 遮罩 / 2 混合
    QString nodeName;         // 所属节点
    QVector<QString> nodePath;            // 根 → 节点的名称链（节点动画用）
    QVector<QMatrix4x4> nodeRestLocals;   // 与 nodePath 平行的静止局部变换
    QMatrix4x4 restWorld;                 // 加载时烘焙到顶点的静止世界变换
    QVector<SkinVertex> skinWeights;      // 每顶点最多 4 根骨骼的蒙皮权重
    QVector<QString> boneNames;
    QVector<QMatrix4x4> boneOffsets;
    QVector<QMatrix4x4> boneBindMatrices;
    QVector<QVector<QString>> bonePaths;
    QVector<QVector<QMatrix4x4>> boneRestLocals;
};
```

**功能特点：**
- 支持位置、法线、纹理坐标、切线（tangent.w 为手性）的顶点格式
- 使用索引缓冲区优化渲染性能
- 内置包围盒用于快速碰撞检测和视锥剔除
- 携带节点动画链与骨骼蒙皮数据，桌面/移动端共用同一套动画逻辑

### Light.h
定义场景中的光照参数。

**主要功能：**
- 光源类型（`LightType`）、位置、方向、颜色、强度、衰减半径、聚光内外锥角
- 支持方向光、点光、聚光；启用/投影标记（`enabled` / `castShadow`）
- 渲染器最多接收 8 盏灯，`light[0]` 作为主光，阴影只由主光产生
- 为 PBR 渲染提供光照参数

### Material.h
定义材质属性和参数。

**主要功能：**
- 漫反射、镜面反射、自发光等基础材质属性
- PBR 材质参数（金属度、粗糙度等）
- 透明度 `opacity`、`alphaMode`（不透明 / 遮罩 / 混合）与 `alphaCutoff`
- 法线贴图强度 `normalScale` 与 Y 翻转 `normalFlipY`（DirectX 约定贴图需要开启）
- 纹理绑定和采样参数

### Animation.h/.cpp
定义动画数据与加载结果：
- `AnimationChannel` / `AnimationClip` - 节点关键帧与动画片段（名称、时长、通道）
- `ModelAsset` - `ModelLoader::loadCPU()` 的返回类型，含 `QVector<CpuMesh> meshes` 与
  `QVector<AnimationClip> animations`；移动端异步加载直接消费该结构

### ParametricSurface.h/.cpp
程序化生成 5 种演示曲面：平面、球体、圆环、圆柱、圆锥。移动端模型列表页通过该接口创建演示模型。

### TriangleBvh.h/.cpp
逐网格三角形 BVH，用于加速射线拾取（桌面 `RhiWidget` 与 Android `MobileViewerBridge` 共用）：

**主要功能：**
- `build(const CpuMesh&)` - 按三角形质心中位数递归二分，叶子最多 8 个三角形
- `intersect(mesh, origin, direction, maxT)` - 先做射线-AABB 测试，再在叶子内做
  Möller–Trumbore 精确求交，返回最近命中距离（未命中返回 `maxT`）
- 跳过索引越界的三角形；网格几何/变换/蒙皮更新后由 `RhiMesh` 惰性重建

### Log.h/.cpp
统一日志设施（D5）：接管 Qt 消息处理器，按 Debug/Info/Warning/Error 分级，
写入 `<AppLocalData>/logs/modelviewer.log`（2 MB 轮转、保留 3 份），内存保留最近
500 行。默认 Release 为 Info、Debug 构建为 Debug，可用 `MODELVIEWER_LOG_LEVEL`
或 Tools → Log Level 覆盖。`environmentSnapshot()` 生成应用/Qt/OS/CPU/路径快照，
与 `recentLines()` 一起供诊断包使用。

### IblData.h
`EnvironmentIbl`：等距柱状投影的预计算 IBL 数据，`levels[0]` 为原始环境，
后续每级为上一级球面模糊并减半尺寸的结果。渲染器按级上传为带 mip 的纹理：
漫反射取最粗级近似辐照度，镜面按 `sqrt(roughness)` 选级。

## 设计原则

- **数据导向**：专注于数据结构定义，不包含业务逻辑
- **内存效率**：使用 Qt 容器类，优化内存布局
- **类型安全**：使用强类型定义，减少类型转换错误
- **可扩展性**：结构设计便于添加新的顶点属性和材质参数

## 使用说明

这些核心数据结构被其他模块广泛使用：
- `loader` 模块将加载的模型数据填充到 `CpuMesh` 结构中，并返回 `ModelAsset`
- `renderer` 模块将这些数据上传到 GPU 进行渲染
- `ui` 模块使用这些结构进行参数编辑和显示
- `mobile` 模块的 `MobileViewerBridge` 持有 `ModelAsset.meshes` / `.animations`，
  并用 `CpuMesh::nodePath` / `skinWeights` 驱动节点动画与骨骼蒙皮
- `TriangleBvh` 由 `RhiMesh` 持有，供两个平台的拾取路径查询
- `Material` 的 alpha 字段由加载器从 glTF `alphaMode` 读取，并写入 GLB 导出与场景 JSON

## 注意事项

- 所有结构都使用 Qt 的数据类型（QVector3D、QVector2D 等）
- 顶点数据采用右手坐标系
- 法线向量假设为单位向量
