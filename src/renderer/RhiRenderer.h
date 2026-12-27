// Copyright 2026 ModelViewer Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#ifndef MODELVIEWER_SRC_RENDERER_RHIRENDERER_H_
#define MODELVIEWER_SRC_RENDERER_RHIRENDERER_H_

#include <rhi/qrhi.h>
#include <QHash>
#include <QImage>
#include <QMatrix4x4>
#include <QMutex>
#include <QSize>
#include <QString>
#include <QVector>
#include <QVector4D>

#include "../math/Camera.h"
#include "../math/Frustum.h"
#include "../core/Material.h"
#include "../core/Light.h"
#include "../core/IblData.h"
#include "../core/CpuMesh.h"
#include "BufferPool.h"

class RhiMesh;

/// @brief 帧统一缓冲区（std140，与着色器 FrameUBO 一致）
///
/// 支持最多 8 盏灯：lightPosition.xyz + type、lightDirection.xyz + intensity、
/// lightColor.rgb + range、lightSpot = (cosInner, cosOuter, castShadow, enabled)。
struct alignas(16) FrameUBOData {
  static constexpr int kMaxLights = 8;
  float model[16];
  float view[16];
  float projection[16];
  float normalMatrix[16];
  // 旧版单光字段保留在原偏移，避免未改造的着色器读到错位数据
  float lightPos[3];          float _pad0;
  float legacyLightColor[3];  float _pad1;
  float viewPos[3];           float lightCount;   ///< viewPos.w 打包灯数
  float lightSpace[16];
  float shadowBias[16];
  float lightPosition[kMaxLights][4];
  float lightDirection[kMaxLights][4];
  float lightColor[kMaxLights][4];
  float lightSpot[kMaxLights][4];
  // 级联阴影：第二级矩阵与参数追加在末尾，不影响旧着色器读取的偏移
  float lightSpaceCascade1[16];
  float shadowBiasCascade1[16];
  float shadowParams[4];   ///< x=切换距离, y=PCF 半径(texel), z=调试, w=启用
};

/// @brief 材质统一缓冲区（std140，与着色器 MaterialUBO 一致）
struct alignas(16) MaterialUBOData {
  float ambient[3];  float shininess;
  float diffuse[3];  float metallic;
  float specular[3]; float roughness;
  float opacity;      ///< 不透明度
  float alphaMode;    ///< 0 不透明 / 1 遮罩 / 2 混合
  float alphaCutoff;  ///< 遮罩阈值
  float padding0;
  float normalMapEnabled;    ///< 1 使用法线贴图
  float normalFlipY;         ///< 1 翻转法线贴图 Y
  float normalScale;         ///< 法线贴图强度
  float metalRoughMapEnabled;///< 1 使用金属度-粗糙度贴图（G=粗糙，B=金属）
};

/// @brief 渐变背景统一缓冲区
struct alignas(16) BackgroundUBOData {
  float topColor[4];
  float botColor[4];
};

/// @brief 环境贴图参数（PBR IBL 与天空盒共用）
struct alignas(16) EnvironmentUBOData {
  float intensity;   ///< 环境光强度倍率
  float rotation;    ///< 环境绕 Y 轴旋转（弧度）
  float enabled;     ///< 1 = 使用 HDRI，0 = 程序化天空
  float maxMip;      ///< 环境纹理最大 mip 级别
};

/// @brief 法线可视化参数
struct alignas(16) NormalUBOData {
  float color[3];
  float length;
};

/// @brief 裁剪平面参数（世界空间，dot(plane, vec4(pos,1)) >= 0 保留）
struct alignas(16) ClipUBOData {
  float plane[4];
};

/// @brief 阴影渲染参数
struct alignas(16) ShadowUBOData {
  float lightSpace[16];
  float shadowBias[16];
};

/// @brief 后处理参数（FXAA / 深度 AO / 色调映射 / Bloom / 暗角 / 描边）
struct alignas(16) PostUBOData {
  float texelX;
  float texelY;
  float flipY;
  float aoStrength;
  float nearPlane;
  float farPlane;
  float aoRadius;
  float fxaaEnabled;
  float aoEnabled;
  float exposure;
  float tonemapEnabled;  ///< 1 启用 ACES 色调映射 + 线性→sRGB 编码
  float transparentEnabled;  ///< 1 输出透明背景（保留场景 alpha）
  float bloomEnabled;
  float bloomIntensity;
  float vignetteStrength;
  float outlineStrength;
  float outlineWidth;    ///< 描边采样宽度（像素）
  float padding2;
  float padding3;
  float padding4;
};

/// @brief Bloom 亮部提取 / 模糊参数
struct alignas(16) BloomUBOData {
  float texelX;
  float texelY;
  float threshold;
  float intensity;
  float dirX;
  float dirY;
  float padding0;
  float padding1;
};

/// @brief GPU 蒙皮参数（与着色器 SkinUBO 一致）
///
/// bones 为骨骼蒙皮矩阵（含逆绑定矩阵）；objectMatrix 在蒙皮后应用，
/// 用于保留逐对象的用户变换。骨骼数超过上限的对象回退到 CPU 蒙皮。
struct alignas(16) SkinUBOData {
  float bones[128][16];
  float objectMatrix[16];
  float objectNormalMatrix[16];
  int boneCount = 0;
  int skinEnabled = 0;
  float padding[2] = {0.0f, 0.0f};
};

/// @brief 选择高亮颜色
struct alignas(16) SelectionUBOData {
  float color[4];
};

/// @brief 天空盒参数
struct alignas(16) SkyboxUBOData {
  float projection[16];
  float view[16];
};

/// @brief 渲染模式枚举
enum class RenderMode {
  Phong = 0,
  Wireframe = 1,
  Normals = 2,
  FaceNormals = 3,
  VertexNormals = 4,
  FlatShading = 5,
  PBR = 6,
  ShadowMapping = 7,
  Skybox = 8,
  Selection = 9,
  ClippingPlane = 10,
  SplitScreen = 11
};

/// @brief 显示风格（叠加在渲染模式之上）
enum class DisplayStyle {
  Shaded = 0,
  Wireframe = 1,
  WireShaded = 2,
  Realistic = 3
};

/// @brief 单帧渲染统计（HUD 展示 / 性能验证）
struct RenderStats {
  int objects = 0;        ///< 场景对象总数
  int drawn = 0;          ///< 实际绘制对象数
  int culled = 0;         ///< 视锥剔除对象数
  int drawCalls = 0;      ///< 绘制调用次数
  int triangles = 0;      ///< 提交的三角形数量
  int lod0 = 0;           ///< 使用 LOD0 的对象数
  int lod1 = 0;           ///< 使用 LOD1 的对象数
  int lod2 = 0;           ///< 使用 LOD2 的对象数
  int pooledBuffers = 0;  ///< 缓冲池缓存数量
  int materialBatches = 0;///< 材质状态切换次数（批处理效果）
};

/// @brief 基于 Qt RHI 的跨平台渲染器
class RhiRenderer {
 public:
  RhiRenderer(QRhi* rhi, QRhiRenderTarget* rt);
  ~RhiRenderer();

  void initialize(QRhiCommandBuffer* cb);
  void releaseResources();

  void setRenderTarget(QRhiRenderTarget* rt);
  void rebuildPipelines();
  /// @brief 主动回收可重建的 GPU/CPU 缓存（如后台切换或低内存警告）
  void trimMemory(const QVector<RhiMesh*>& meshes);

  /// @brief 运行时着色器覆盖（资源路径 -> 磁盘 qsb 路径）
  void setShaderOverride(const QString& resourcePath, const QString& filePath);
  void clearShaderOverride(const QString& resourcePath);
  void clearShaderOverrides();

  /// @brief 请求在下一帧重建全部管线（线程安全）
  void requestPipelineRebuild() { m_pipelineRebuildRequested = true; }

  QRhi* rhi() const { return m_rhi; }
  bool isInitialized() const { return m_initialized; }

  void setRenderMode(int mode);
  RenderMode renderMode() const { return m_renderMode; }

  void setDisplayStyle(int style);
  DisplayStyle displayStyle() const { return m_displayStyle; }

  void setMultiView(bool enabled);
  bool isMultiView() const { return m_multiView; }

  void setAxisVisible(bool visible);
  void setGridVisible(bool visible);

  void uploadMeshes(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes);
  void resetMeshUploadFlag();

  void setBackgroundColors(const QVector3D& topColor, const QVector3D& botColor);
  void setNormalLength(float length);
  void setClipPlane(const QVector4D& plane);
  void setSelectedMesh(int index) {
    m_selectedMeshes = index >= 0 ? QVector<int>{index} : QVector<int>();
  }
  void setSelectedMeshes(const QVector<int>& indices) {
    m_selectedMeshes = indices;
  }
  int selectedMesh() const {
    return m_selectedMeshes.isEmpty() ? -1 : m_selectedMeshes.first();
  }
  const QVector<int>& selectedMeshes() const { return m_selectedMeshes; }

  /// @brief 设置场景漫反射贴图（空图片则使用 1x1 白色回退）
  void setDiffuseTexture(const QImage& image);

  /// @brief 设置环境贴图（等距柱状投影，线性 RGBA 浮点）
  ///
  /// 像素为线性空间；渲染器会建 RGBA16F（失败回退 RGBA8）纹理与 mip 链，
  /// 粗糙度反射通过 mip 级别近似预过滤。传空数据等价于清除环境。
  void setEnvironmentMap(const QVector<float>& rgba, int width, int height,
                         const QString& source);
  /// @brief 设置预卷积的 IBL 层级（漫反射辐照度 + 粗糙度 mip）
  ///
  /// 由 EnvironmentMap::loadOrComputeIbl 生成（带磁盘缓存）。未设置时
  /// PBR 的环境项退回 1x1 黑色占位。
  void setEnvironmentIbl(const EnvironmentIbl& ibl);
  void clearEnvironmentMap();
  bool hasEnvironmentMap() const { return m_envEnabled; }
  QString environmentSource() const { return m_envSource; }

  /// @brief 环境光强度（默认 1.0）
  void setEnvironmentIntensity(float intensity) {
    m_envIntensity = qBound(0.0f, intensity, 16.0f);
  }
  float environmentIntensity() const { return m_envIntensity; }

  /// @brief 环境绕 Y 轴旋转（弧度）
  void setEnvironmentRotation(float radians) { m_envRotation = radians; }
  float environmentRotation() const { return m_envRotation; }

  /// @brief 阴影贴图分辨率（256–4096），改变后重建阴影资源与管线
  void setShadowMapResolution(int resolution);
  int shadowMapResolution() const { return m_shadowResolution; }

  /// @brief 阴影柔和度（0 硬边 / 1 3x3 / 2 5x5）
  void setShadowSoftness(float softness) {
    m_shadowSoftness = qBound(0.0f, softness, 2.0f);
  }
  float shadowSoftness() const { return m_shadowSoftness; }

  /// @brief 阴影调试视图（仅阴影渲染模式下输出阴影因子）
  void setShadowDebugView(bool enabled) { m_shadowDebug = enabled; }
  bool isShadowDebugView() const { return m_shadowDebug; }

  /// @brief 视锥剔除开关（默认开启）
  void setCullingEnabled(bool enabled) { m_cullEnabled = enabled; }
  bool isCullingEnabled() const { return m_cullEnabled; }

  /// @brief 距离 LOD 开关（默认开启）
  void setLodEnabled(bool enabled) { m_lodEnabled = enabled; }
  bool isLodEnabled() const { return m_lodEnabled; }

  /// @brief 最近一帧的渲染统计
  const RenderStats& stats() const { return m_stats; }

  /// @brief 逐对象贴图已建立的槽位数量（含槽 0 的回退贴图）
  int textureSlotCount() const { return m_textureSlots.size(); }
  /// @brief 指定对象实际使用的贴图槽（0 = 回退贴图）
  int meshTextureSlot(int meshIndex) const {
    return m_meshTextureSlot.value(meshIndex, 0);
  }

  /// @brief 指定对象是否带法线贴图（决定 PBR 是否启用 TBN 采样）
  bool meshHasNormalTexture(int meshIndex) const {
    const int slot = m_meshTextureSlot.value(meshIndex, 0);
    if (slot <= 0 || slot >= m_textureSlots.size()) {
      return false;
    }
    return m_textureSlots[slot].normalTexture != nullptr;
  }

  /// @brief 指定对象是否带金属度-粗糙度贴图
  bool meshHasMetalRoughTexture(int meshIndex) const {
    const int slot = m_meshTextureSlot.value(meshIndex, 0);
    if (slot <= 0 || slot >= m_textureSlots.size()) {
      return false;
    }
    return m_textureSlots[slot].metalRoughTexture != nullptr;
  }

  /// @brief 后处理开关（FXAA / 深度 AO / 色调映射）
  ///
  /// 开启后场景先渲染到离屏纹理，再通过全屏后处理通道输出。
  /// 与 MSAA 互斥：MSAA 开启时应关闭后处理。
  void setPostProcessing(bool fxaa, bool ao, float aoStrength = 0.6f);

  /// @brief 色调映射开关（ACES 近似 + 线性→sRGB 编码）
  ///
  /// 开启后走离屏路径：场景以线性值（优先 RGBA16F，不支持时退化为 RGBA8）
  /// 渲染到中间目标，再由后处理通道完成曝光、色调映射与 sRGB 编码。
  /// 关闭时保持原有的直接输出行为。
  void setToneMapping(bool enabled);
  bool isToneMappingEnabled() const { return m_tonemapEnabled; }

  /// @brief 曝光倍率（仅色调映射路径生效）
  ///
  /// 默认 0.45 是经验值：场景着色输出接近显示域，经 ACES + sRGB 编码后
  /// 整体会明显变亮，用 0.45 把中间调拉回开启前的观感，只保留高光滚降。
  void setExposure(float exposure) { m_exposure = qBound(0.05f, exposure, 8.0f); }
  float exposure() const { return m_exposure; }

  /// @brief 透明背景：清屏 alpha=0 且跳过背景/天空盒，用于导出带 alpha 的 PNG
  void setTransparentBackground(bool enabled) {
    m_transparentBackground = enabled;
  }
  bool isTransparentBackground() const { return m_transparentBackground; }

  bool isFxaaEnabled() const { return m_fxaaEnabled; }
  bool isAoEnabled() const { return m_aoEnabled; }
  /// @brief 各 pass 最近一帧的 CPU 命令录制耗时（毫秒）
  float shadowPassMs() const { return m_shadowPassMs; }
  float scenePassMs() const { return m_scenePassMs; }
  float postPassMs() const { return m_postPassMs; }
  bool isPostEnabled() const {
    return m_fxaaEnabled || m_aoEnabled || m_tonemapEnabled ||
           m_bloomEnabled || m_vignetteEnabled || m_outlineEnabled;
  }

  /// @brief Bloom 开关与强度
  void setBloom(bool enabled, float intensity = 0.6f);
  bool isBloomEnabled() const { return m_bloomEnabled; }
  /// @brief 暗角强度（0 关闭）
  void setVignette(float strength);
  /// @brief 深度描边开关与强度（width 为像素）
  void setOutline(bool enabled, float strength = 0.6f, float width = 1.5f);
  bool isOutlineEnabled() const { return m_outlineEnabled; }

  void render(QRhiCommandBuffer* cb,
              const QVector<RhiMesh*>& meshes,
              const Camera& cam,
              const QVector<Light>& lights,
              const Material& mat);

 private:
  struct PipelineDesc {
    QString vertShader;
    QString fragShader;
    QRhiVertexInputLayout layout;
    QRhiShaderResourceBindings* srb = nullptr;
    QRhiGraphicsPipeline::Topology topology = QRhiGraphicsPipeline::Triangles;
    bool depthTest = true;
    bool depthWrite = true;
    QRhiGraphicsPipeline::CompareOp depthOp = QRhiGraphicsPipeline::Less;
    QRhiGraphicsPipeline::CullMode cull = QRhiGraphicsPipeline::Back;
    QRhiGraphicsPipeline::FrontFace frontFace = QRhiGraphicsPipeline::CCW;
    QRhiRenderPassDescriptor* renderPass = nullptr;
    int sampleCount = -1;   ///< -1 自动（离屏/交换链），否则使用指定采样数
    bool blending = false;  ///< 开启标准 alpha 混合（透明对象使用）
  };

  QRhiGraphicsPipeline* createPipeline(const PipelineDesc& desc);
  QShader loadShader(const QString& qsbPath);

  void createBuffers(QRhiCommandBuffer* cb);
  void destroyBuffers();
  void createShadowResources();
  void destroyShadowResources();
  void buildShadowPipelines();
  void destroyShadowPipelines();
  void createSkyboxGeometry(QRhiCommandBuffer* cb);
  void destroySkyboxGeometry();
  void createDiffuseTexture();
  void destroyDiffuseTexture();

  /// @brief 环境贴图：创建纹理（含 mip 链）与上传
  void createEnvironmentTexture();
  void destroyEnvironmentTexture();
  void uploadEnvironmentTexture(QRhiResourceUpdateBatch* batch);
  /// @brief 预卷积 IBL 纹理（作为 PBR 环境项来源）
  void createEnvironmentIblTexture();
  void destroyEnvironmentIblTexture();
  void uploadEnvironmentIblTexture(QRhiResourceUpdateBatch* batch);

  /// @brief 创建/重建离屏场景渲染目标（尺寸变化时）
  void ensureSceneTarget(const QSize& size);
  void destroySceneTarget();
  void createPostResources();
  void destroyPostResources();
  void drawPost(QRhiCommandBuffer* cb);
  /// @brief Bloom：亮部提取 + 水平/垂直高斯模糊（在最终 post pass 之前）
  void drawBloomPasses(QRhiCommandBuffer* cb);
  void createBloomResources();
  void destroyBloomResources();

  /// @brief 后处理状态变化后重建管线与离屏目标
  void updatePostState();

  // ── 逐对象贴图 ────────────────────────────────────────────
  /// @brief 单个贴图槽：漫反射 + 法线 + 金属粗糙度，共用过滤设置
  ///
  /// 槽 0 保留给回退贴图，不在此表；法线/金属粗糙度贴图缺失时槽内为
  /// nullptr，绘制时回退到全局中性贴图。
  struct TextureSlot {
    QRhiTexture* texture = nullptr;
    QRhiTexture* normalTexture = nullptr;
    QRhiTexture* metalRoughTexture = nullptr;
    QRhiSampler* sampler = nullptr;
  };

  /// @brief 带贴图绑定的 SRB 种类（绑定布局不同，变体不可混用）
  enum TexturedSrbKind {
    kTexturedBasic = 0,     ///< phong / flat / pbr：绑定 0、1、3、4
    kTexturedShadowed = 1,  ///< shadowed_phong：额外绑定 2（阴影图）
    kTexturedClipped = 2,   ///< clipped_mesh：额外绑定 2（裁剪 UBO）
    kTexturedKindCount = 3
  };

  /// @brief 按网格自带的 CpuMesh 贴图重建贴图槽与 SRB 变体（需在帧内调用）
  void rebuildTextureSlots(QRhiResourceUpdateBatch* batch,
                           const QVector<RhiMesh*>& meshes);
  /// @brief 创建一个带贴图的 SRB 变体
  QRhiShaderResourceBindings* createTexturedSrb(TexturedSrbKind kind,
                                                QRhiTexture* texture,
                                                QRhiTexture* normalTexture,
                                                QRhiTexture* metalRoughTexture,
                                                QRhiSampler* sampler);
  /// @brief 创建纹理并按需生成 mip 链后上传（加载期一次性）
  QRhiTexture* createTextureWithMips(QRhiResourceUpdateBatch* batch,
                                     const QImage& image);
  /// @brief 为所有已存在的贴图槽建立三类 SRB 变体
  void buildTextureSrbVariants();
  /// @brief 释放贴图槽与全部 SRB 变体
  void destroyTextureSlots();
  /// @brief 取某个网格应使用的 SRB（槽 0 或无变体时回退到基础 SRB）
  QRhiShaderResourceBindings* srbForMesh(QRhiShaderResourceBindings* base,
                                         int meshIndex) const;
  /// @brief 基础 SRB 对应的带贴图种类，未知返回 -1
  int texturedKindOf(QRhiShaderResourceBindings* base) const;
  /// @brief 贴图内容哈希（同内容不同对象共享一个槽）
  static quint64 imageKey(const QImage& image);

  void rebuildCapGeometry(const QVector<RhiMesh*>& meshes);
  void uploadCapGeometry(QRhiResourceUpdateBatch* batch);
  void drawCap(QRhiCommandBuffer* cb, int slot);

  void createLabelResources(QRhiCommandBuffer* cb);
  void destroyLabelResources();
  void drawAxisLabels(QRhiCommandBuffer* cb, int slot);

  void buildAllPipelines();
  void destroyPipelines();

  FrameUBOData makeFrameData(const Camera& cam, const QVector<Light>& lights,
                             float aspect, const QMatrix4x4& lightSpace0,
                             const QMatrix4x4& bias0,
                             const QMatrix4x4& lightSpace1,
                             const QMatrix4x4& bias1,
                             float splitDistance) const;

  void uploadAxisGrid(QRhiResourceUpdateBatch* batch);
  void drawAxisGrid(QRhiCommandBuffer* cb, int slot);

  void renderShadowPass(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes,
                        const QMatrix4x4& lightSpace0,
                        const QMatrix4x4& bias0,
                        const QMatrix4x4& lightSpace1,
                        const QMatrix4x4& bias1);
  void drawBackground(QRhiCommandBuffer* cb);
  void drawSkybox(QRhiCommandBuffer* cb);
  void drawMeshesIndexed(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes,
                         QRhiShaderResourceBindings* srb, int slot,
                         bool useMaterial = false,
                         QRhiGraphicsPipeline* blendPipeline = nullptr);
  void drawWireframe(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes,
                     QRhiShaderResourceBindings* srb, int slot);
  void drawNormalLines(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes,
                       bool faceNormals, QRhiShaderResourceBindings* srb, int slot);
  void drawSurface(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes, int slot);
  void drawWireOverlay(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes, int slot);
  void drawMultiView(QRhiCommandBuffer* cb, const QVector<RhiMesh*>& meshes,
                     float width, float height);
  void updateSceneBounds(const QVector<RhiMesh*>& meshes);

  /// @brief 切换当前视口的相机状态（视锥、LOD、包围球测试使用）
  void beginSlot(int slot);
  bool isMeshCulled(const RhiMesh* mesh) const;
  int lodLevelFor(const RhiMesh* mesh) const;

  QRhiCommandBuffer::DynamicOffset frameOffset(int slot) const {
    return QRhiCommandBuffer::DynamicOffset(
        0, quint32(slot) * quint32(m_frameStride));
  }

  QRhiCommandBuffer::DynamicOffset materialOffset(int slot) const {
    return QRhiCommandBuffer::DynamicOffset(
        1, quint32(slot) * quint32(m_materialStride));
  }

  QRhiCommandBuffer::DynamicOffset skinOffset(int slot) const {
    return QRhiCommandBuffer::DynamicOffset(
        4, quint32(slot) * quint32(m_skinStride));
  }

  // ── 顶点布局 ──────────────────────────────────────────────
  static QRhiVertexInputLayout meshInputLayout();
  static QRhiVertexInputLayout lineInputLayout();
  static QRhiVertexInputLayout backgroundInputLayout();
  static QRhiVertexInputLayout skyboxInputLayout();
  static QRhiVertexInputLayout colorVertexInputLayout();

  QRhi* m_rhi = nullptr;
  QRhiRenderTarget* m_rt = nullptr;
  bool m_initialized = false;
  QHash<QString, QString> m_shaderOverrides;
  QMutex m_shaderMutex;
  bool m_pipelineRebuildRequested = false;

  // ── 公共 UBO ──────────────────────────────────────────────
  QRhiBuffer* m_frameUBO = nullptr;      ///< 动态偏移，多槽位
  int m_frameStride = 0;
  int m_frameSlots = 8;
  QRhiBuffer* m_materialUBO = nullptr;
  int m_materialStride = 0;
  int m_materialSlots = 256;
  QRhiBuffer* m_skinUBO = nullptr;
  int m_skinStride = 0;
  int m_skinSlots = 256;
  QRhiTexture* m_diffuseTexture = nullptr;
  QRhiSampler* m_diffuseSampler = nullptr;
  QImage m_diffuseImage;
  bool m_diffuseDirty = false;
  bool m_diffuseUploadPending = false;
  /// @brief 中性回退贴图：法线 (0.5,0.5,1) 与金属粗糙度 (1,1,1)
  QRhiTexture* m_defaultNormalTexture = nullptr;
  QRhiTexture* m_defaultMetalRoughTexture = nullptr;
  bool m_defaultAuxUploadPending = false;

  // ── 环境贴图（等距柱状，线性浮点）────────────────────────
  QRhiTexture* m_envTexture = nullptr;          ///< 当前 HDRI 纹理
  QRhiTexture* m_envFallbackTexture = nullptr;  ///< 未加载时的 1x1 黑色占位
  QRhiTexture* m_iblTexture = nullptr;          ///< 预卷积 IBL（带粗糙度 mip）
  QRhiSampler* m_envSampler = nullptr;
  QRhiBuffer* m_envUBO = nullptr;
  QVector<float> m_envPixels;                   ///< 待上传的线性像素
  EnvironmentIbl m_ibl;                         ///< 待上传的 IBL 层级
  int m_envWidth = 0;
  int m_envHeight = 0;
  int m_envMipLevels = 1;
  int m_iblMipLevels = 0;
  bool m_envEnabled = false;
  bool m_envDirty = false;
  bool m_envUploadPending = false;
  bool m_iblUploadPending = false;
  bool m_envHdr = true;                         ///< 环境纹理是否为 RGBA16F
  bool m_iblHdr = true;                         ///< IBL 纹理是否为 RGBA16F
  float m_envIntensity = 1.0f;
  float m_envRotation = 0.0f;
  QString m_envSource;

  // ── 逐对象贴图 ────────────────────────────────────────────
  QVector<TextureSlot> m_textureSlots;      ///< 索引即槽号，0 为占位（回退）
  QHash<quint64, int> m_textureSlotByKey;   ///< 内容哈希 → 槽号
  QVector<int> m_meshTextureSlot;           ///< 每个对象使用的贴图槽（0 回退）
  QVector<QRhiShaderResourceBindings*> m_srbVariants[kTexturedKindCount];
  QRhiBuffer* m_bgUBO = nullptr;
  QRhiBuffer* m_bgVBuf = nullptr;
  QRhiBuffer* m_normalUBO = nullptr;
  QRhiBuffer* m_clipUBO = nullptr;
  QRhiBuffer* m_selectionUBO = nullptr;
  QRhiBuffer* m_shadowUBO = nullptr;
  QRhiBuffer* m_skyboxUBO = nullptr;
  QRhiBuffer* m_skyboxVBuf = nullptr;

  // ── 坐标轴 / 网格 ─────────────────────────────────────────
  QRhiBuffer* m_axisVBuf = nullptr;
  QRhiBuffer* m_gridVBuf = nullptr;
  int m_axisVertexCount = 0;
  int m_gridVertexCount = 0;
  bool m_axisDirty = true;
  bool m_axisVisible = false;
  bool m_gridVisible = false;

  // ── 背景 ──────────────────────────────────────────────────
  QRhiGraphicsPipeline* m_bgPipeline = nullptr;
  QRhiShaderResourceBindings* m_bgSrb = nullptr;

  // ── 基础着色 ──────────────────────────────────────────────
  QRhiGraphicsPipeline* m_phongPipeline = nullptr;
  QRhiShaderResourceBindings* m_phongSrb = nullptr;
  QRhiGraphicsPipeline* m_wireframePipeline = nullptr;
  QRhiGraphicsPipeline* m_wireOverlayPipeline = nullptr;
  QRhiShaderResourceBindings* m_wireframeSrb = nullptr;
  QRhiGraphicsPipeline* m_normalsPipeline = nullptr;
  QRhiShaderResourceBindings* m_normalsSrb = nullptr;
  QRhiGraphicsPipeline* m_flatPipeline = nullptr;
  QRhiShaderResourceBindings* m_flatSrb = nullptr;
  QRhiGraphicsPipeline* m_pbrPipeline = nullptr;
  QRhiShaderResourceBindings* m_pbrSrb = nullptr;

  // ── 透明混合管线（与对应基础管线同布局，仅开启 alpha 混合、关闭深度写入）──
  QRhiGraphicsPipeline* m_phongBlendPipeline = nullptr;
  QRhiGraphicsPipeline* m_flatBlendPipeline = nullptr;
  QRhiGraphicsPipeline* m_pbrBlendPipeline = nullptr;
  QRhiGraphicsPipeline* m_shadowedPhongBlendPipeline = nullptr;
  QRhiGraphicsPipeline* m_clippedBlendPipeline = nullptr;
  /// @brief 每个对象是否为混合模式（每帧按材质刷新）
  QVector<bool> m_meshBlended;

  // ── 法线线段 ──────────────────────────────────────────────
  QRhiGraphicsPipeline* m_normalLinesPipeline = nullptr;
  QRhiShaderResourceBindings* m_normalLinesSrb = nullptr;

  // ── 坐标轴 / 网格管线 ─────────────────────────────────────
  QRhiGraphicsPipeline* m_axisPipeline = nullptr;
  QRhiShaderResourceBindings* m_axisSrb = nullptr;

  // ── 阴影（两级级联）──────────────────────────────────────
  static constexpr int kShadowCascades = 2;
  QRhiGraphicsPipeline* m_shadowPipeline = nullptr;
  QRhiShaderResourceBindings* m_shadowSrb = nullptr;
  QRhiGraphicsPipeline* m_shadowedPhongPipeline = nullptr;
  QRhiShaderResourceBindings* m_shadowedPhongSrb = nullptr;
  QRhiTexture* m_shadowTexture[kShadowCascades] = {nullptr, nullptr};
  QRhiSampler* m_shadowSampler = nullptr;
  QRhiTextureRenderTarget* m_shadowRt[kShadowCascades] = {nullptr, nullptr};
  QRhiRenderPassDescriptor* m_shadowRp[kShadowCascades] = {nullptr, nullptr};
#if defined(PLATFORM_ANDROID)
  int m_shadowResolution = 1024;
#else
  int m_shadowResolution = 2048;
#endif
  float m_shadowSoftness = 1.0f;
  bool m_shadowDebug = false;
  bool m_shadowDirty = false;

  // ── 天空盒 ────────────────────────────────────────────────
  QRhiGraphicsPipeline* m_skyboxPipeline = nullptr;
  QRhiShaderResourceBindings* m_skyboxSrb = nullptr;

  // ── 选择高亮 ──────────────────────────────────────────────
  QRhiGraphicsPipeline* m_selectionPipeline = nullptr;
  QRhiShaderResourceBindings* m_selectionSrb = nullptr;

  // ── 后处理（FXAA / AO / 色调映射）────────────────────────
  bool m_fxaaEnabled = false;
  bool m_aoEnabled = false;
  bool m_tonemapEnabled = false;   ///< ACES 色调映射 + sRGB 编码
  bool m_transparentBackground = false;  ///< 透明背景（截图 PNG alpha）
  float m_shadowPassMs = 0.0f;     ///< 阴影 pass CPU 录制耗时
  float m_scenePassMs = 0.0f;      ///< 主场景 pass CPU 录制耗时
  float m_postPassMs = 0.0f;       ///< 后处理 pass CPU 录制耗时
  float m_exposure = 0.45f;        ///< 曝光倍率（经验默认值，见 setExposure 注释）
  bool m_sceneHdr = false;         ///< 场景中间目标是否为 RGBA16F
  float m_aoStrength = 0.6f;
  QRhiTexture* m_sceneColor = nullptr;
  QRhiTexture* m_sceneDepth = nullptr;
  QRhiTextureRenderTarget* m_sceneRt = nullptr;
  QRhiRenderPassDescriptor* m_sceneRp = nullptr;
  QRhiSampler* m_sceneColorSampler = nullptr;
  QRhiSampler* m_sceneDepthSampler = nullptr;
  QSize m_sceneSize;
  QRhiBuffer* m_postUBO = nullptr;
  QRhiBuffer* m_postVBuf = nullptr;
  QRhiGraphicsPipeline* m_postPipeline = nullptr;
  QRhiShaderResourceBindings* m_postSrb = nullptr;

  // ── Bloom（半分辨率两级模糊）────────────────────────────
  bool m_bloomEnabled = false;
  float m_bloomIntensity = 0.6f;
  bool m_vignetteEnabled = false;
  float m_vignetteStrength = 0.35f;
  bool m_outlineEnabled = false;
  float m_outlineStrength = 0.6f;
  float m_outlineWidth = 1.5f;
  QSize m_bloomSize;
  QRhiBuffer* m_bloomUBO = nullptr;
  QRhiTexture* m_bloomColorA = nullptr;
  QRhiTexture* m_bloomColorB = nullptr;
  QRhiTextureRenderTarget* m_bloomRtA = nullptr;
  QRhiTextureRenderTarget* m_bloomRtB = nullptr;
  QRhiRenderPassDescriptor* m_bloomRpA = nullptr;
  QRhiRenderPassDescriptor* m_bloomRpB = nullptr;
  QRhiSampler* m_bloomSampler = nullptr;
  QRhiGraphicsPipeline* m_bloomBrightPipeline = nullptr;
  QRhiShaderResourceBindings* m_bloomBrightSrb = nullptr;
  QRhiGraphicsPipeline* m_bloomBlurPipeline = nullptr;
  QRhiShaderResourceBindings* m_bloomBlurSrbA = nullptr;
  QRhiShaderResourceBindings* m_bloomBlurSrbB = nullptr;
  QRhiRenderPassDescriptor* m_pipelineRp = nullptr;  ///< 场景管线使用的渲染通道

  // ── 裁剪平面 ──────────────────────────────────────────────
  QRhiGraphicsPipeline* m_clippedPipeline = nullptr;
  QRhiShaderResourceBindings* m_clippedSrb = nullptr;

  // ── 剖面封盖 ──────────────────────────────────────────────
  QRhiGraphicsPipeline* m_capPipeline = nullptr;
  QRhiShaderResourceBindings* m_capSrb = nullptr;
  QRhiBuffer* m_capVBuf = nullptr;
  int m_capVertexCount = 0;
  bool m_capDirty = true;
  QVector<QVector3D> m_capVerts;

  // ── 3D 文字标注（轴标签）──────────────────────────────────
  QRhiTexture* m_labelTexture = nullptr;
  QRhiSampler* m_labelSampler = nullptr;
  QRhiGraphicsPipeline* m_labelPipeline = nullptr;
  QRhiShaderResourceBindings* m_labelSrb = nullptr;
  QRhiBuffer* m_labelVBuf = nullptr;
  int m_labelVertexCount = 0;

  // ── 状态 ──────────────────────────────────────────────────
  RenderMode m_renderMode = RenderMode::Phong;
  DisplayStyle m_displayStyle = DisplayStyle::Shaded;
  bool m_multiView = false;
  bool m_meshesUploaded = false;
  QVector<int> m_selectedMeshes;

  // ── 剔除 / LOD / 批处理 / 缓冲池 ──────────────────────────
  BufferPool m_bufferPool;             ///< 网格 GPU 缓冲对象池
  bool m_cullEnabled = true;
  bool m_lodEnabled = true;
  Frustum m_frustum;                   ///< 当前视口视锥
  bool m_frustumValid = false;
  QVector3D m_slotEye[4];              ///< 各视口相机位置
  QMatrix4x4 m_slotViewProj[4];        ///< 各视口 view-projection
  float m_slotProjScale[4] = {0.4f, 0.4f, 0.4f, 0.4f};
  int m_currentSlot = 0;
  QVector<int> m_meshMaterialSlot;     ///< 每个对象复用的材质槽位
  QVector<int> m_meshSkinSlot;         ///< 每个对象的蒙皮槽位（0 = 无蒙皮）
  RenderStats m_stats;

  QVector3D m_bgTopColor{0.2f, 0.2f, 0.3f};
  QVector3D m_bgBotColor{0.1f, 0.1f, 0.15f};
  float m_normalLength = 0.1f;
  QVector4D m_clipPlane{-1.0f, 0.0f, 0.0f, 0.0f};
  QVector3D m_sceneCenter{0.0f, 0.0f, 0.0f};
  float m_sceneRadius = 1.0f;
  QVector3D m_sceneMin{-1.0f, -1.0f, -1.0f};
};

#endif  // MODELVIEWER_SRC_RENDERER_RHIRENDERER_H_
