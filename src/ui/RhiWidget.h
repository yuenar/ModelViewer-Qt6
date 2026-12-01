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

#ifndef MODELVIEWER_SRC_UI_RHIWIDGET_H_
#define MODELVIEWER_SRC_UI_RHIWIDGET_H_

#include <QRhiWidget>
#include <QElapsedTimer>
#include <QHash>
#include <QMatrix4x4>
#include <QPoint>
#include <QRect>
#include <QTimer>
#include <QVector4D>
#include "../math/Camera.h"
#include "../core/Material.h"
#include "../core/Light.h"
#include "../core/IblData.h"
#include "../core/Animation.h"
#include "../renderer/RhiMesh.h"

class RhiRenderer;
class QPainter;
class QWidget;

/// @brief 交互工具
enum class ToolMode {
  Rotate = 0,
  Pan = 1,
  Zoom = 2,
  Select = 3
};

/// @brief 基于 Qt RHI 的 3D 渲染控件
class RhiWidget : public QRhiWidget {
  Q_OBJECT

 public:
  explicit RhiWidget(QWidget* parent = nullptr);
  ~RhiWidget() override;

  void loadModel(const QString& filePath);
  void setCPUMeshes(const QVector<CpuMesh>& meshes, const QString& label);

  void setRenderMode(int mode);
  int renderMode() const { return m_renderMode; }
  void setDisplayStyle(int style);
  int displayStyle() const { return m_displayStyle; }
  void setMultiView(bool enabled);
  bool isMultiView() const { return m_multiView; }

  void setMaterial(const Material& mat);
  Material getMaterial() const { return m_material; }
  void setMeshMaterial(int index, const Material& mat);
  Material meshMaterial(int index) const;
  void setLight(const Light& light);
  Light getLight() const;
  void setLights(const QVector<Light>& lights);
  const QVector<Light>& lights() const { return m_lights; }

  // ── 阴影设置 ─────────────────────────────────────────────
  void setShadowMapResolution(int resolution);
  int shadowMapResolution() const { return m_shadowResolution; }
  void setShadowSoftness(float softness);
  float shadowSoftness() const { return m_shadowSoftness; }
  void setShadowDebugView(bool enabled);
  bool isShadowDebugView() const { return m_shadowDebug; }

  // ── 后处理效果 ───────────────────────────────────────────
  void setBloomEnabled(bool enabled);
  bool isBloomEnabled() const { return m_bloomEnabled; }
  void setBloomIntensity(float intensity);
  float bloomIntensity() const { return m_bloomIntensity; }
  void setVignetteEnabled(bool enabled);
  bool isVignetteEnabled() const { return m_vignetteEnabled; }
  void setOutlineEnabled(bool enabled);
  bool isOutlineEnabled() const { return m_outlineEnabled; }
  float vignetteStrength() const { return m_vignetteStrength; }

  void setBackgroundColors(const QVector3D& topColor, const QVector3D& botColor);
  QVector3D backgroundTopColor() const { return m_bgTopColor; }
  QVector3D backgroundBottomColor() const { return m_bgBotColor; }
  /// @brief 透明背景：清屏 alpha=0 并跳过背景/天空盒（导出带 alpha 的 PNG）
  void setTransparentBackground(bool enabled);
  bool isTransparentBackground() const { return m_transparentBackground; }

  // ── 环境贴图（HDRI）─────────────────────────────────────
  /// @brief 加载等距柱状环境贴图（.hdr / .exr / LDR 图片）
  bool loadEnvironment(const QString& path, QString* error = nullptr);
  void clearEnvironment();
  bool hasEnvironment() const { return m_hasEnvironment; }
  QString environmentSource() const { return m_envSource; }
  void setEnvironmentIntensity(float intensity);
  float environmentIntensity() const { return m_envIntensity; }
  void setEnvironmentRotationDegrees(float degrees);
  float environmentRotationDegrees() const { return m_envRotationDeg; }
  void fitToView();
  /// @brief 把相机适配到当前选中对象（对齐移动端“聚焦”）
  void focusSelection();
  void applyViewPreset(int preset);
  /// @brief 绕目标点与 Y 轴旋转相机（转盘导出）
  void orbitCamera(float degrees);

  void applyMaterialPreset(const QString& name);

  void saveScreenshot(const QString& filePath);
  bool saveScreenshotEx(const QString& filePath, const QString& format = "png",
                        int quality = 95);
  bool saveScreenshotScaled(const QString& filePath, int width, int height);
  /// @brief 抓取当前画面（含测量/标注叠加），供拼图等内存合成使用
  QImage grabScreenshot();
  QString getModelStatistics() const;

  void setProjectionType(ProjectionType type);
  void toggleProjection();
  bool isOrthographic() const;

  void setNormalLength(float length);
  /// @brief 贴图最大边长（0 = 不限制），下次加载模型时生效（A3）
  void setTextureMaxSize(int maxSize);
  int textureMaxSize() const { return m_textureMaxSize; }
  /// @brief 最近一次加载的贴图统计（张数 / 估算显存 / 最大边长）
  QString textureStatsText() const { return m_textureStatsText; }
  void setClippingPlane(const QVector4D& plane);
  QVector4D clippingPlane() const { return m_clipPlane; }

  void selectMesh(int index);
  /// @brief 主选中对象（多选时为首个），无选中返回 -1
  int selectedMesh() const {
    return m_selectedMeshes.isEmpty() ? -1 : m_selectedMeshes.first();
  }
  QVector<int> selectedMeshes() const { return m_selectedMeshes; }
  int selectedMeshCount() const { return m_selectedMeshes.size(); }
  bool isMeshSelected(int index) const {
    return m_selectedMeshes.contains(index);
  }
  /// @brief 直接设置选中集合（越界索引会被忽略）
  void setSelectedMeshes(const QVector<int>& indices);
  /// @brief Ctrl 单击：切换某个对象的选中状态
  void toggleMeshSelection(int index);

  void setAxisVisible(bool visible);
  bool isAxisVisible() const { return m_axisVisible; }
  void setGridVisible(bool visible);
  bool isGridVisible() const { return m_gridVisible; }

  void setToolMode(ToolMode mode);
  ToolMode toolMode() const { return m_toolMode; }

  // ── 变换 gizmo ───────────────────────────────────────────
  enum class GizmoMode { Translate = 0, Rotate = 1, Scale = 2 };
  void setGizmoMode(GizmoMode mode);
  GizmoMode gizmoMode() const { return m_gizmoMode; }
  /// @brief gizmo 作用节点（-1 表示跟随网格选择）
  void setGizmoNode(int node);
  int gizmoNode() const { return m_gizmoNode; }
  void setGizmoLocalSpace(bool local);
  bool isGizmoLocalSpace() const { return m_gizmoLocalSpace; }
  bool isGizmoDragging() const { return m_gizmoDragging; }
  /// @brief 供叠加层绘制 gizmo（内部使用）
  void paintGizmo(QPainter& painter) const;

  // ── 测量与标注 ───────────────────────────────────────────
  struct Measurement {
    int type = 0;  ///< 0 距离 / 1 角度 / 2 包围盒
    QVector<QVector3D> points;
    QString text;
  };
  struct Annotation {
    QVector3D anchor;
    QString text;
    bool visible = true;
  };
  /// @brief 测量模式：0 关闭 / 1 测距 / 2 测角 / 3 标注
  void setMeasureMode(int mode);
  int measureMode() const { return m_measureMode; }
  void clearMeasurements();
  void clearAnnotations();
  void addBoundingBoxMeasurement();
  int measurementCount() const { return m_measurements.size(); }
  QString measurementText(int index) const;
  void removeMeasurement(int index);
  int annotationCount() const { return m_annotations.size(); }
  QString annotationText(int index) const;
  QVector3D annotationAnchor(int index) const;
  void addAnnotation(const QVector3D& anchor, const QString& text);
  void removeAnnotation(int index);
  /// @brief 显示单位：0 mm / 1 cm / 2 m / 3 inch
  void setMeasureUnit(int unit);
  int measureUnit() const { return m_measureUnit; }
  void setAnnotationsVisible(bool visible);
  bool annotationsVisible() const { return m_annotationsVisible; }
  const QVector<Measurement>& measurements() const { return m_measurements; }
  void setMeasurements(const QVector<Measurement>& values);
  const QVector<Annotation>& annotations() const { return m_annotations; }
  void setAnnotations(const QVector<Annotation>& values);
  /// @brief 绘制测量/标注叠加内容（供内部 Overlay 与截图使用）
  void paintSceneOverlay(QPainter& painter) const;

  // ── 性能诊断 ─────────────────────────────────────────────
  struct FrameSample {
    float totalMs = 0.0f;   ///< 与上一帧的间隔
    float updateMs = 0.0f;  ///< 本帧场景/相机更新耗时
    float recordMs = 0.0f;  ///< 渲染命令记录耗时
    float shadowMs = 0.0f;  ///< 阴影 pass 录制耗时
    float sceneMs = 0.0f;   ///< 主场景 pass 录制耗时
    float postMs = 0.0f;    ///< 后处理 pass 录制耗时
  };
  struct DiagnosticEvent {
    qint64 timeMs = 0;  ///< 自控件创建以来的毫秒
    QString category;
    QString detail;
    float durationMs = 0.0f;
  };
  void recordDiagnosticEvent(const QString& category, const QString& detail,
                             float durationMs = 0.0f);
  void clearDiagnostics();
  const QVector<FrameSample>& frameSamples() const { return m_frameSamples; }
  const QVector<DiagnosticEvent>& diagnosticEvents() const {
    return m_diagnosticEvents;
  }
  float lastFrameMs() const { return m_lastFrameMs; }
  float lastUpdateMs() const { return m_lastUpdateMs; }
  float lastRecordMs() const { return m_lastRecordMs; }
  QString graphicsInfo() const;
  QString diagnosticsReport() const;

  // ── 对象列表接口 ─────────────────────────────────────────
  int meshCount() const { return m_meshes.size(); }
  QString meshName(int index) const;
  bool isMeshVisible(int index) const;
  void setMeshVisible(int index, bool visible);
  QMatrix4x4 meshTransform(int index) const;
  void setMeshTransform(int index, const QMatrix4x4& transform);
  void resetMeshTransform(int index);
  /// @brief 网格世界变换 = 祖先节点变换乘积 × 网格局部变换
  QMatrix4x4 meshWorldTransform(int index) const;
  /// @brief 以世界变换写回网格（自动换算为父节点局部空间），失败返回 false
  bool setMeshWorldTransform(int index, const QMatrix4x4& transform);
  void showAllMeshes(bool visible);
  void swapMeshVisibility();

  /// @brief 模型编辑：删除 / 复制 / 重命名
  bool removeMeshAt(int index);
  int duplicateMeshAt(int index);
  bool renameMeshAt(int index, const QString& name);
  /// @brief 未变换的原始网格数据（供删除撤销）
  CpuMesh baseMeshAt(int index) const;
  /// @brief 在指定位置插回网格并保持层级归属与局部变换（供撤销）
  bool insertMeshAt(int index, const CpuMesh& baseMesh, const QString& name,
                    int node, const QMatrix4x4& localTransform, bool visible);

  BoundingBox sceneBoundingBox() const { return m_sceneBbox; }
  QString sourceLabel() const { return m_sourceLabel; }
  QVector<CpuMesh> cpuMeshes() const;

  // ── 场景层级（按加载时的节点路径重建）──────────────────
  struct SceneNode {
    QString name;
    int parent = -1;
    QVector<int> children;
  };
  int sceneNodeCount() const { return m_sceneNodes.size(); }
  QString sceneNodeName(int node) const;
  int sceneNodeParent(int node) const;
  QVector<int> sceneNodeChildren(int node) const;
  /// @brief 网格直接所属的叶节点
  int meshLeafNode(int index) const;
  /// @brief 直接挂在该节点上的网格
  QVector<int> sceneNodeDirectMeshes(int node) const;
  /// @brief 该节点及其所有后代节点上的网格
  QVector<int> sceneNodeMeshes(int node) const;
  /// @brief 0 全隐 / 1 全显 / 2 混合（空节点按全显处理）
  int sceneNodeVisibleState(int node) const;
  void setSceneNodeVisible(int node, bool visible);
  /// @brief 节点局部变换（与网格局部变换相乘得到最终变换）
  QMatrix4x4 sceneNodeTransform(int node) const;
  void setSceneNodeTransform(int node, const QMatrix4x4& transform);
  void resetSceneNodeTransform(int node);
  /// @brief 节点世界变换（祖先链乘积，含自身局部变换）
  QMatrix4x4 sceneNodeWorldTransform(int node) const;
  /// @brief 以世界变换写回节点（自动换算为父节点局部空间），失败返回 false
  bool setSceneNodeWorldTransform(int node, const QMatrix4x4& transform);

  float fps() const { return m_fps; }
  QString renderModeName() const;
  QString displayStyleName() const;

  /// @brief 单帧渲染统计摘要（绘制调用/剔除/LOD/缓冲池）
  QString renderStatsText() const;

  /// @brief 视锥剔除与距离 LOD 开关
  void setCullingEnabled(bool enabled);
  bool isCullingEnabled() const { return m_cullEnabled; }
  void setLodEnabled(bool enabled);
  bool isLodEnabled() const { return m_lodEnabled; }

  /// @brief MSAA 采样数（1 关闭，常用 2/4）
  void setMsaaSampleCount(int samples);
  int msaaSampleCount() const { return sampleCount(); }

  /// @brief 后处理开关（FXAA / 深度 AO），与 MSAA 互斥
  void setPostProcessing(bool fxaa, bool ao);
  bool isFxaaEnabled() const { return m_fxaaEnabled; }
  bool isAoEnabled() const { return m_aoEnabled; }

  /// @brief 色调映射（ACES + sRGB 编码），开启后走离屏路径，与 MSAA 互斥
  void setToneMapping(bool enabled);
  bool isToneMappingEnabled() const { return m_tonemapEnabled; }
  /// @brief 曝光倍率（仅色调映射路径生效）
  void setExposure(float exposure);
  float exposure() const { return m_exposure; }

  // ── 动画（节点关键帧）────────────────────────────────────
  void setAnimationClips(const QVector<AnimationClip>& clips);
  int animationCount() const { return m_animationClips.size(); }
  QString animationName(int index) const;
  float animationDuration(int index) const;
  void playAnimation(int index);
  void pauseAnimation();
  void stopAnimation();
  bool isAnimationPlaying() const { return m_animPlaying; }
  int currentAnimation() const { return m_animClip; }
  float animationTime() const { return m_animTime; }
  void setAnimationTime(float seconds);
  void setAnimationSpeed(float speed) { m_animSpeed = speed; }

  Camera& getCamera() { return m_camera; }
  const Camera& getCamera() const { return m_camera; }

  /// @brief 视图历史 / 过渡动画
  struct ViewState {
    QVector3D eye;
    QVector3D target;
    QVector3D up;
  };
  void recordViewState();
  bool canGoBack() const { return m_viewHistoryIndex > 0; }
  bool canGoForward() const {
    return m_viewHistoryIndex >= 0 &&
           m_viewHistoryIndex + 1 < m_viewHistory.size();
  }
  void goBack();
  void goForward();
  int viewHistorySize() const { return m_viewHistory.size(); }

  // ── 运行时着色器覆盖 ─────────────────────────────────────
  void applyShaderOverride(const QString& resourcePath, const QString& filePath);
  void clearShaderOverride(const QString& resourcePath);
  void reloadShaders();

 signals:
  void projectionChanged(bool orthographic);
  void meshesChanged();
  void selectionChanged();
  void gizmoDragStarted();
  void gizmoDragFinished();
  void annotationPicked(const QVector3D& anchor);
  void measurementsChanged();
  void viewHistoryChanged();

 protected:
  void initialize(QRhiCommandBuffer* cb) override;
  void render(QRhiCommandBuffer* cb) override;
  void releaseResources() override;

  void resizeEvent(QResizeEvent*) override;
  void mousePressEvent(QMouseEvent*) override;
  void mouseMoveEvent(QMouseEvent*) override;
  void mouseReleaseEvent(QMouseEvent*) override;
  void wheelEvent(QWheelEvent*) override;

 private:
  int pickMesh(const QPoint& pos) const;
  /// @brief 框选：返回屏幕矩形内（包围盒投影相交）的可见对象
  QVector<int> pickMeshesInRect(const QRect& rect) const;
  /// @brief 处理单击选中（含 Ctrl 切换 / Shift 区间）
  void applyClickSelection(int index, Qt::KeyboardModifiers modifiers);
  /// @brief 规范化并应用选中集合，同步渲染器并发出 selectionChanged
  void setSelectionInternal(const QVector<int>& indices);
  void updateRubberBand();
  /// @brief 按节点路径重建层级树（加载与编辑后调用）
  void rebuildSceneHierarchy();  /// @brief 根到指定节点的局部变换乘积
  QMatrix4x4 accumulateNodeTransform(int node) const;
  bool isNodeAncestor(int ancestor, int node) const;
  /// @brief 用“祖先节点变换 × 网格局部变换”刷新单个网格
  void applyMeshEffectiveTransform(int index);
  void refreshSubtreeTransforms(int node);
  void rebuildSceneBounds();

  // ── gizmo 内部 ───────────────────────────────────────────
  int gizmoTargetNode() const;
  int gizmoTargetMesh() const;
  bool gizmoActive() const;
  QVector3D gizmoPivot() const;
  QVector3D gizmoAxisDirection(int axis, bool local) const;
  float gizmoWorldLength() const;
  QMatrix4x4 gizmoParentTransform() const;
  QMatrix4x4 gizmoTargetTransform() const;
  void setGizmoTargetTransform(const QMatrix4x4& transform);
  QPoint projectToScreen(const QVector3D& world, bool* ok = nullptr) const;
  int gizmoHitTest(const QPoint& pos) const;
  void beginGizmoDrag(int axis, const QPoint& pos, bool localSpace);
  void updateGizmoDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers);
  void endGizmoDrag();
  /// @brief 多选网格组 gizmo（无节点选中且至少 2 个可见网格）
  bool gizmoGroupActive() const;
  /// @brief 多选拖拽时直接写回世界矩阵（不逐次发 meshesChanged）
  void setMeshWorldTransformSilent(int index, const QMatrix4x4& transform);
  /// @brief 手柄遮挡缓存：按相机/枢轴/模式签名惰性重算
  void updateGizmoOcclusion(bool local) const;
  quint64 gizmoOcclusionSignature(bool local) const;

  // ── 测量/标注内部 ────────────────────────────────────────
  bool pickWorldPoint(const QPoint& pos, QVector3D* point) const;
  void addMeasurePoint(const QVector3D& point);
  float measureUnitScale() const;
  QString measureUnitName() const;
  QString formatLength(float worldLength) const;
  void refreshMeasurementTexts();
  bool hasSceneOverlay() const;
  QImage composeOverlay(const QImage& image) const;
  QVector3D unproject(const QPoint& pos, float ndcZ) const;
  void updateCursorForTool();
  void updateFps();
  void applyAnimationTime(float time);
  void advanceAnimation();
  void resetAnimationDeltas();
  ViewState currentViewState() const;
  void animateToViewState(const ViewState& state);
  bool viewStateNear(const ViewState& a, const ViewState& b) const;

  RhiRenderer* m_renderer = nullptr;
  Camera m_camera;
  Material m_material;
  Light m_light;
  QVector<Light> m_lights = {Light()};
  int m_shadowResolution = 2048;
  float m_shadowSoftness = 1.0f;
  bool m_shadowDebug = false;
  bool m_bloomEnabled = false;
  float m_bloomIntensity = 0.6f;
  bool m_vignetteEnabled = false;
  float m_vignetteStrength = 0.35f;
  bool m_outlineEnabled = false;
  QVector<RhiMesh*> m_meshes;
  BoundingBox m_sceneBbox;
  QString m_sourceLabel;
  int m_textureMaxSize = 0;        ///< 贴图最大边长（0 不限制），加载时生效
  QString m_textureStatsText;      ///< 最近一次加载的贴图统计
  bool m_transparentBackground = false;  ///< 透明背景导出（截图 PNG alpha）

  // ── 场景层级与层级变换 ───────────────────────────────────
  QVector<SceneNode> m_sceneNodes;
  QVector<int> m_meshNode;                    ///< 网格 → 叶节点
  QVector<QMatrix4x4> m_nodeTransforms;       ///< 节点局部变换
  QVector<QMatrix4x4> m_meshLocalTransforms;  ///< 网格局部变换（相对父节点）

  QPoint m_lastMousePos;
  QPoint m_pressPos;
  Qt::MouseButton m_activeButton = Qt::NoButton;
  bool m_dragged = false;

  QVector<int> m_selectedMeshes;
  int m_selectionAnchor = -1;   ///< Shift 区间选择的锚点
  bool m_boxSelecting = false;  ///< 选择工具下正在拖拽框选
  QWidget* m_rubberBand = nullptr;

  // ── gizmo 状态 ───────────────────────────────────────────
  GizmoMode m_gizmoMode = GizmoMode::Translate;
  int m_gizmoNode = -1;
  bool m_gizmoLocalSpace = false;
  QWidget* m_gizmoOverlay = nullptr;
  int m_gizmoHoverAxis = -1;
  bool m_gizmoDragging = false;
  int m_gizmoDragAxis = 0;
  bool m_gizmoDragLocal = false;
  QPoint m_gizmoStartPos;
  QVector3D m_gizmoPivotStart;
  QVector3D m_gizmoAxisStart;
  QMatrix4x4 m_gizmoStartTransform;
  QMatrix4x4 m_gizmoParentStart;
  float m_gizmoPixelsPerUnit = 1.0f;
  float m_gizmoStartAngle = 0.0f;
  float m_gizmoValue = 0.0f;
  QString m_gizmoHint;

  // ── 多选 gizmo 与遮挡缓存 ────────────────────────────────
  QVector<int> m_gizmoMeshGroup;          ///< 多选 gizmo 作用的网格
  QVector<QMatrix4x4> m_gizmoGroupStart;  ///< 各自拖拽起始世界矩阵
  mutable bool m_gizmoAxisOccluded[3] = {false, false, false};
  mutable bool m_gizmoOcclusionValid = false;
  mutable quint64 m_gizmoOcclusionSignature = 0;

  // ── 测量/标注状态 ────────────────────────────────────────
  int m_measureMode = 0;
  QVector<QVector3D> m_pendingMeasurePoints;
  QVector<Measurement> m_measurements;
  QVector<Annotation> m_annotations;
  int m_measureUnit = 2;  ///< 默认米
  bool m_annotationsVisible = true;

  // ── 性能诊断状态 ─────────────────────────────────────────
  QVector<FrameSample> m_frameSamples;
  QVector<DiagnosticEvent> m_diagnosticEvents;
  QElapsedTimer m_frameClock;
  QElapsedTimer m_diagClock;
  float m_lastFrameMs = 0.0f;
  float m_lastUpdateMs = 0.0f;
  float m_lastRecordMs = 0.0f;
  int m_renderMode = 0;
  int m_displayStyle = 0;
  bool m_multiView = false;
  QVector4D m_clipPlane{-1.0f, 0.0f, 0.0f, 0.0f};
  bool m_axisVisible = false;
  bool m_gridVisible = false;
  bool m_cullEnabled = true;
  bool m_lodEnabled = true;
  bool m_fxaaEnabled = false;
  bool m_aoEnabled = false;
  bool m_tonemapEnabled = false;
  float m_exposure = 0.45f;
  ToolMode m_toolMode = ToolMode::Rotate;
  QVector3D m_bgTopColor{0.2f, 0.2f, 0.3f};
  QVector3D m_bgBotColor{0.1f, 0.1f, 0.15f};
  QImage m_pendingDiffuseTexture;
  QHash<QString, QString> m_shaderOverrides;

  // ── 环境贴图（HDRI）状态 ─────────────────────────────────
  QVector<float> m_envPixels;
  EnvironmentIbl m_envIbl;
  int m_envWidth = 0;
  int m_envHeight = 0;
  float m_envIntensity = 1.0f;
  float m_envRotationDeg = 0.0f;
  bool m_hasEnvironment = false;
  QString m_envSource;

  QWidget* m_hud = nullptr;
  QElapsedTimer m_fpsTimer;
  int m_frameCounter = 0;
  float m_fps = 0.0f;

  // ── 动画状态 ─────────────────────────────────────────────
  QVector<AnimationClip> m_animationClips;
  QTimer* m_animTimer = nullptr;
  QElapsedTimer m_animClock;
  int m_animClip = -1;
  float m_animTime = 0.0f;
  float m_animSpeed = 1.0f;
  bool m_animPlaying = false;

  // ── 视图历史状态 ─────────────────────────────────────────
  QVector<ViewState> m_viewHistory;
  int m_viewHistoryIndex = -1;
  QTimer* m_viewAnimTimer = nullptr;
  QTimer* m_viewRecordTimer = nullptr;
  QElapsedTimer m_viewAnimClock;
  ViewState m_viewAnimFrom;
  ViewState m_viewAnimTo;
  bool m_viewAnimating = false;
};

#endif  // MODELVIEWER_SRC_UI_RHIWIDGET_H_
