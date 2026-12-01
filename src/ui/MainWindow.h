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

#ifndef MODELVIEWER_SRC_UI_MAINWINDOW_H_
#define MODELVIEWER_SRC_UI_MAINWINDOW_H_

#include <QMainWindow>
#include <QByteArray>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QHash>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QStringList>
#include <QVector>
#include <QVector3D>
#include <QVector4D>
#include "../core/CpuMesh.h"
#include "../core/Animation.h"
#include "../core/Material.h"
#include "../core/Light.h"

class QAction;
class QActionGroup;
class QDockWidget;
class QDragEnterEvent;
class QDropEvent;
class QCheckBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMenu;
class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;
class QUndoStack;
class QTimer;
class QJsonObject;
class QCloseEvent;
class ScriptConsole;
class CollabSession;
class PluginManager;
class RhiWidget;
class DiagnosticsPanel;

/// @brief 应用程序主窗口
class MainWindow : public QMainWindow {
  Q_OBJECT

 public:
  struct MeshParams {
    QVector3D translate{0, 0, 0};
    QVector3D rotate{0, 0, 0};
    QVector3D scale{1, 1, 1};

    bool operator==(const MeshParams& other) const {
      return translate == other.translate && rotate == other.rotate &&
             scale == other.scale;
    }
    bool operator!=(const MeshParams& other) const { return !(*this == other); }
  };

  /// @brief 轻量对象状态，用于统一撤销命令
  struct MeshEditState {
    int index = -1;
    QString name;
    bool visible = true;
    QMatrix4x4 transform;
    Material material;
  };

  /// @brief 删除撤销所需的网格快照
  struct MeshSnapshot {
    int index = -1;
    CpuMesh base;
    QString name;
    int node = -1;
    QMatrix4x4 local;
    bool visible = true;
    Material material;
  };

  /// @brief 全局偏好（新文档默认值，按 QSettings 持久化）
  struct GlobalPreferences {
    int renderMode = 0;
    int displayStyle = 0;
    int msaa = 1;
    bool fxaa = false;
    bool ao = false;
    bool tonemap = false;
    float exposure = 0.45f;
    bool bloom = false;
    bool vignette = false;
    bool outline = false;
    QVector3D bgTop{0.2f, 0.2f, 0.3f};
    QVector3D bgBottom{0.1f, 0.1f, 0.15f};
    bool axis = false;
    bool grid = false;
    QVector4D clipPlane{-1.0f, 0.0f, 0.0f, 0.0f};
    Material material;
    QVector<Light> lights = {Light()};
    int measureUnit = 2;
    int gizmoMode = 0;
    bool gizmoLocal = false;
    /// @brief 语言：0 跟随系统 / 1 English / 2 简体中文（重启后生效）
    int language = 0;
    /// @brief 贴图最大边长（0 不限制），下次加载模型时生效（A3）
    int textureMaxSize = 0;
  };
  explicit MainWindow(QWidget* parent = nullptr);
  ~MainWindow() override;

  void openModel(const QString& path);
  void setRenderMode(int mode);
  bool saveScreenshotTo(const QString& path, bool transparent = false);
  /// @brief 导出转盘序列（frames 张 PNG，绕 Y 轴均匀旋转）
  bool exportTurntable(const QString& dir, int frames,
                       QString* errorMessage = nullptr);
  /// @brief 导出前/侧/顶/等轴测四张视图截图
  bool exportViewScreenshots(const QString& dir,
                             QString* errorMessage = nullptr);
  /// @brief 导出四视图 2x2 拼图为单张 PNG（对齐移动端 E5）
  bool exportViewCollage(const QString& path,
                         QString* errorMessage = nullptr);
  /// @brief 导出当前视口的性能诊断报告
  bool saveDiagnosticsReport(const QString& path);
  /// @brief 导出诊断包（日志 + 环境快照 + 场景描述，压缩为 zip）
  bool saveDiagnosticPackage(const QString& path);
  void selectMesh(int index);
  void applyViewPreset(int preset);
  void applyDisplayStyle(int style);
  void setMultiView(bool enabled);
  void setAxisVisible(bool visible);
  void setGridVisible(bool visible);
  void setToolMode(int mode);
  void createSurface(int type);
  bool exportModelTo(const QString& path);
  void setMeshTransformValues(int index, const QVector3D& translate,
                              const QVector3D& rotate, const QVector3D& scale);
  void setMeshColor(int index, const QVector3D& color);

  /// @brief 抗锯齿 / 后处理
  void setMsaa(int samples);
  void setFxaaEnabled(bool enabled);
  void setAoEnabled(bool enabled);
  /// @brief 色调映射（ACES + sRGB 编码），默认关闭
  void setToneMappingEnabled(bool enabled);
  bool isToneMappingEnabled() const;
  /// @brief 曝光倍率（仅色调映射路径生效）
  void setExposure(float exposure);
  QString renderStatsText() const;

  /// @brief 动画控制
  bool hasAnimation() const;
  int animationCount() const;
  void playAnimation(int index = -1);
  void pauseAnimation();
  void stopAnimation();
  void setAnimationTime(float seconds);
  QString animationName(int index) const;

  /// @brief 场景协作（JSON 导入/导出与本地同步）
  bool exportSceneState(const QString& path);
  bool importSceneState(const QString& path);

  /// @brief 工程文件（含模型引用与完整编辑状态）
  bool openProject(const QString& path);
  bool saveProjectTo(const QString& path, bool packAssets);
  /// @brief 批量打开模型（命令行/拖放队列）
  void openModels(const QStringList& paths);

  /// @brief 脚本/插件
  bool runScriptFile(const QString& path);
  void loadPlugins();
  void loadNativePlugins();

  /// @brief 运行时编译并应用着色器覆盖（供命令行/编辑器使用）
  bool applyShaderFile(const QString& path, QString* error);

  /// @brief 网络实时协作
  bool hostCollabSession(quint16 port, const QString& token = QString());
  bool joinCollabSession(const QString& host, quint16 port,
                         const QString& token = QString());
  void disconnectCollabSession();

  /// @brief 应用对象变换参数（供撤销/重做命令调用）
  void applyMeshParams(int index, const MeshParams& params);
  /// @brief 应用节点局部变换参数（供撤销/重做命令调用）
  void applyNodeParams(int node, const MeshParams& params);
  /// @brief 直接应用节点局部变换矩阵（世界空间编辑的撤销/重做使用）
  void applyNodeMatrix(int node, const QMatrix4x4& transform);

  // ── 统一撤销命令（状态回写）──────────────────────────────
  void applyMeshEditStates(const QVector<MeshEditState>& states);
  QVector<int> duplicateMeshes(const QVector<int>& indices);
  void deleteMeshes(const QVector<int>& indices);
  void restoreMeshSnapshots(const QVector<MeshSnapshot>& snapshots,
                            const QVector<int>& selection);

 signals:
  void modelLoaded();

 protected:
  /// @brief 从资源管理器拖入模型文件
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

 private slots:
  void onOpenFile();
  void onFitView();
  void onResetView();
  void onToggleFullScreen();
  void onToggleProjection(bool orthographic);
  void onProjectionChanged(bool orthographic);
  void onToggleMultiView(bool enabled);
  void onToggleAxis(bool visible);
  void onToggleGrid(bool visible);
  void onMaterialSettings();
  void onLightSettings();
  void onBackgroundSettings();
  void onClippingSettings();
  void onNormalLengthSettings();
  void onScreenshot();
  void onShowModelInfo();
  void onExportModel();
  void onSaveModel();
  void onNewSurface(int type);
  void onLoadFinished();
  void onObjectSelectionChanged();
  void onObjectItemChanged(QTreeWidgetItem* item, int column);
  void onObjectSearchChanged(const QString& text);
  void onTransformChanged();
  void onTransformCommitted();
  void onResetTransform();
  void onShowAllObjects();
  void onHideAllObjects();
  void onSwapVisibility();
  void onShowSelectedObjects(bool visible);
  void onColorSelectedObjects();
  void onIsolateSelection();
  void onShowParentChain();
  void onManageMeasurements();
  void onDuplicateObject();
  void onRenameObject();
  void onDeleteObject();
  void onFileAssociations();
  void onPreferences();
  void onExportDiagnosticPackage();

 private:
  struct Document {
    RhiWidget* view = nullptr;
    QString filePath;
    QString projectPath;
    QString paramsSource;
    QVector<MeshParams> params;
    QVector<MeshParams> committed;
    QUndoStack* undoStack = nullptr;
  };

  void setupUI();
  void setupMenus();
  void setupObjectDock();
  void setupDiagnosticsDock();
  void saveEnvironmentSettings();
  void restoreEnvironmentSettings();
  int createDocument(const QString& label = "Untitled");
  void activateDocument(int index);
  void closeDocument(int index);
  void saveCurrentDocumentState();
  void loadDocumentState(int index);
  void syncUiToCurrentDocument();
  void setRenderModeInternal(int mode);
  void toggleRenderMode(int mode);
  QAction* modeAction(int mode) const;
  void refreshObjectList();
  void syncObjectSelectionFromView();
  void applyObjectFilter(const QString& text);
  QVector<int> treeSelectionMeshIndices() const;
  bool saveProjectInternal(bool saveAs, bool packAssets);
  /// @brief 注册/移除当前用户级的文件关联（Windows Open with 列表）
  bool applyFileAssociations(bool enable, QString* error);
  void loadGlobalPreferences();
  void saveGlobalPreferences();
  GlobalPreferences currentPreferences() const;
  void applyGlobalPreferences(RhiWidget* view);
  QVector<MeshEditState> captureMeshStates(const QVector<int>& indices) const;
  void pushMeshStateCommand(const QVector<MeshEditState>& before,
                            const QString& text);
  void rebuildMeshParamsFromWidget();
  void updateTransformUi();
  void syncMeshParams();
  void addRecentFile(const QString& path);
  void updateRecentMenu();
  void loadRecentFile(const QString& path);
  bool exportMeshesTo(const QString& path, QString* errorMessage);

  /// @brief 从拖放队列取出下一个文件加载（前一次加载结束后调用）
  void openNextQueuedModel();

  QJsonObject captureSceneState() const;
  bool applySceneState(const QJsonObject& root, QString* errorMessage);
  void onToggleLocalSync(bool enabled);
  void onSyncTick();
  void onScriptConsole();
  ScriptConsole* ensureScriptConsole();
  void onHostSession();
  void onJoinSession();
  void onNetTick();
  void ensureCollabSession();
  void handleRemoteSceneState(const QJsonObject& state);
  void updateObjectStamps();
  QByteArray meshSnapshot(int index) const;

  RhiWidget* m_rhiWidget = nullptr;
  QTabWidget* m_tabs = nullptr;
  QVector<Document> m_documents;
  int m_currentDoc = -1;
  int m_pendingDoc = -1;
  QActionGroup* m_modeGroup = nullptr;
  QVector<QAction*> m_modeActions;
  QActionGroup* m_displayGroup = nullptr;
  QActionGroup* m_toolGroup = nullptr;
  QAction* m_actionOrtho = nullptr;
  QAction* m_actionMultiView = nullptr;
  QAction* m_actionAxis = nullptr;
  QAction* m_actionGrid = nullptr;
  QAction* m_actionFxaa = nullptr;
  QAction* m_actionAo = nullptr;
  QAction* m_actionTonemap = nullptr;
  QAction* m_actionBloom = nullptr;
  QAction* m_actionVignette = nullptr;
  QAction* m_actionOutline = nullptr;
  QActionGroup* m_aaGroup = nullptr;
  QAction* m_openAction = nullptr;
  QMenu* m_recentMenu = nullptr;

  QTreeWidget* m_objectTree = nullptr;  QLineEdit* m_objectSearch = nullptr;
  QLabel* m_objectLabel = nullptr;
  QDoubleSpinBox* m_translateSpin[3] = {nullptr, nullptr, nullptr};
  QDoubleSpinBox* m_rotateSpin[3] = {nullptr, nullptr, nullptr};
  QDoubleSpinBox* m_scaleSpin[3] = {nullptr, nullptr, nullptr};

  QVector<MeshParams> m_meshParams;
  QVector<MeshParams> m_committedParams;
  QHash<int, MeshParams> m_nodeCommittedParams;  ///< 节点变换的撤销基线
  int m_selectedNode = -1;                        ///< 当前树选中的单一节点
  int m_gizmoTargetNode = -1;                    ///< 本次 gizmo 拖拽的目标节点
  MeshParams m_gizmoOldParams;                   ///< gizmo 拖拽起始参数
  QVector<MeshEditState> m_gizmoGroupBefore;      ///< 多选 gizmo 拖拽前的对象状态
  QString m_paramsSource;
  bool m_updatingObjectUi = false;

  // ── C3 变换面板坐标空间 ──────────────────────────────────
  QCheckBox* m_worldSpaceCheck = nullptr;
  bool m_transformWorldSpace = false;  ///< false 局部 / true 世界
  /// 世界空间编辑的撤销基线（首次编辑时快照，提交后清空）
  QVector<MeshEditState> m_worldEditBefore;
  QVector<MeshParams> m_worldEditBase;
  QMatrix4x4 m_worldNodeEditBefore;
  bool m_worldNodeEditActive = false;

  QUndoStack* m_undoStack = nullptr;

  QString m_currentFilePath;
  QString m_currentProjectPath;
  QString m_pendingPath;
  QStringList m_pendingOpenQueue;  ///< 拖放/批量打开的文件队列
  QStringList m_recentFiles;
  QStringList m_pinnedFiles;       ///< 固定到最近列表顶部的文件/工程
  QJsonObject m_pendingProjectState;
  QString m_pendingProjectPath;
  bool m_hasPendingProject = false;
  QFutureWatcher<ModelAsset> m_loadWatcher;
  QElapsedTimer m_loadClock;
  QDockWidget* m_diagnosticsDock = nullptr;
  DiagnosticsPanel* m_diagnosticsPanel = nullptr;
  GlobalPreferences m_prefs;

  QTimer* m_syncTimer = nullptr;
  QString m_syncPath;
  QByteArray m_lastSyncHash;
  ScriptConsole* m_scriptConsole = nullptr;

  CollabSession* m_collab = nullptr;
  QTimer* m_netTimer = nullptr;
  QByteArray m_lastNetHash;
  QHash<QString, qint64> m_objectStamps;         ///< 逐对象最后修改时间
  QHash<QString, QByteArray> m_lastObjectSnapshots;
  bool m_remoteApplying = false;

  PluginManager* m_nativePlugins = nullptr;
};

#endif  // MODELVIEWER_SRC_UI_MAINWINDOW_H_
