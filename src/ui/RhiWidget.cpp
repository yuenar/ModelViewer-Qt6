#include "RhiWidget.h"
#include "../renderer/RhiRenderer.h"
#include "../loader/ModelLoader.h"
#include "../loader/EnvironmentMap.h"
#include "../math/BoundingBox.h"

#include <QMouseEvent>
#include <QWheelEvent>
#include <QImage>
#include <QDateTime>
#include <QGuiApplication>
#include <QSysInfo>
#include <QStringList>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QFontMetrics>
#include <QPixmap>
#include <QResizeEvent>
#include <QTimer>
#include <QCursor>
#include <QDebug>
#include <QHash>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

namespace {

/// @brief 按上限缩放网格自带的三张贴图，并累计统计信息（A3 大贴图裁剪）
void limitMeshTextures(CpuMesh* mesh, int maxSize, int* textureCount,
                       qint64* totalBytes, int* maxDimension) {
  if (!mesh) {
    return;
  }
  auto limit = [&](QImage& image) {
    if (image.isNull()) {
      return;
    }
    *maxDimension =
        qMax(*maxDimension, qMax(image.width(), image.height()));
    if (maxSize > 0 && (image.width() > maxSize || image.height() > maxSize)) {
      image = image.scaled(maxSize, maxSize, Qt::KeepAspectRatio,
                           Qt::SmoothTransformation);
    }
    ++*textureCount;
    *totalBytes += qint64(image.width()) * image.height() * 4;
  };
  limit(mesh->diffuseTexture);
  limit(mesh->normalTexture);
  limit(mesh->metallicRoughnessTexture);
}

/// @brief 叠加在渲染控件上的 HUD 文字层（2D 文字渲染）
class HudOverlay : public QWidget {
 public:
  explicit HudOverlay(RhiWidget* owner)
      : QWidget(owner), m_owner(owner) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);

    auto* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this]() { update(); });
    timer->start(500);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (!m_owner) {
      return;
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(0, 0, 0, 120));
    painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 6, 6);

    QFont font = painter.font();
    font.setPointSizeF(9.0);
    painter.setFont(font);
    painter.setPen(QColor(235, 235, 235));

    int y = 16;
    const int lineHeight = 16;
    const QRect area = rect().adjusted(10, 6, -10, -6);

    painter.drawText(area.adjusted(0, y, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                     QString("Mode: %1  |  Style: %2")
                         .arg(m_owner->renderModeName(), m_owner->displayStyleName()));
    y += lineHeight;

    painter.drawText(area.adjusted(0, y, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                     QString("Meshes: %1  |  FPS: %2")
                         .arg(m_owner->meshCount())
                         .arg(QString::number(m_owner->fps(), 'f', 1)));
    y += lineHeight;

    const int selected = m_owner->selectedMesh();
    const int selectedCount = m_owner->selectedMeshCount();
    QString selectedText;
    if (selected >= 0) {
        selectedText =
            selectedCount > 1
                ? QString("Selected: %1 (+%2)")
                      .arg(m_owner->meshName(selected))
                      .arg(selectedCount - 1)
                : QString("Selected: %1").arg(m_owner->meshName(selected));
    } else {
        selectedText = "Selected: -";
    }
    painter.drawText(area.adjusted(0, y, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                     selectedText);
    y += lineHeight;

    painter.drawText(area.adjusted(0, y, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                     QString("Axes: %1  |  Grid: %2  |  Multi-View: %3")
                         .arg(m_owner->isAxisVisible() ? "on" : "off",
                              m_owner->isGridVisible() ? "on" : "off",
                              m_owner->isMultiView() ? "on" : "off"));
    y += lineHeight;

    painter.drawText(area.adjusted(0, y, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                     m_owner->renderStatsText());
  }

 private:
  RhiWidget* m_owner = nullptr;
};

/// @brief 选择工具下拖拽框选的矩形叠加层
class RubberBandOverlay : public QWidget {
 public:
  explicit RubberBandOverlay(QWidget* owner) : QWidget(owner) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    hide();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(64, 160, 255, 40));
    QPen pen(QColor(90, 190, 255, 220));
    pen.setWidth(1);
    painter.setPen(pen);
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
  }
};

/// @brief 变换 gizmo 的 2D 叠加层（鼠标事件穿透到视口）
class GizmoOverlay : public QWidget {
 public:
  explicit GizmoOverlay(RhiWidget* owner) : QWidget(owner), m_owner(owner) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAttribute(Qt::WA_TranslucentBackground);
    hide();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    if (!m_owner) {
      return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    m_owner->paintGizmo(painter);
    m_owner->paintSceneOverlay(painter);
  }

 private:
  RhiWidget* m_owner = nullptr;
};

}  // namespace

RhiWidget::RhiWidget(QWidget* parent)
    : QRhiWidget(parent) {
    setFocusPolicy(Qt::StrongFocus);
    m_fpsTimer.start();
    m_diagClock.start();
    m_frameClock.start();

    m_hud = new HudOverlay(this);
    m_hud->setGeometry(10, 10, 400, 100);
    m_hud->raise();

    m_rubberBand = new RubberBandOverlay(this);
    m_gizmoOverlay = new GizmoOverlay(this);
    m_gizmoOverlay->hide();
    m_hud->raise();

    m_animTimer = new QTimer(this);
    m_animTimer->setInterval(16);
    connect(m_animTimer, &QTimer::timeout, this, &RhiWidget::advanceAnimation);

    m_viewRecordTimer = new QTimer(this);
    m_viewRecordTimer->setSingleShot(true);
    m_viewRecordTimer->setInterval(250);
    connect(m_viewRecordTimer, &QTimer::timeout, this,
            &RhiWidget::recordViewState);

    m_viewAnimTimer = new QTimer(this);
    m_viewAnimTimer->setInterval(16);
    connect(m_viewAnimTimer, &QTimer::timeout, this, [this]() {
        const float t = qBound(
            0.0f, float(m_viewAnimClock.elapsed()) / 320.0f, 1.0f);
        const float s = t * t * (3.0f - 2.0f * t);
        m_camera.setPosition(m_viewAnimFrom.eye * (1.0f - s) +
                             m_viewAnimTo.eye * s);
        m_camera.setTarget(m_viewAnimFrom.target * (1.0f - s) +
                           m_viewAnimTo.target * s);
        m_camera.setUp((m_viewAnimFrom.up * (1.0f - s) +
                        m_viewAnimTo.up * s)
                           .normalized());
        if (t >= 1.0f) {
            m_camera.setPosition(m_viewAnimTo.eye);
            m_camera.setTarget(m_viewAnimTo.target);
            m_camera.setUp(m_viewAnimTo.up);
            m_viewAnimTimer->stop();
            m_viewAnimating = false;
            emit viewHistoryChanged();
        }
        update();
    });

    updateCursorForTool();
}

RhiWidget::~RhiWidget() {
    releaseResources();
    qDeleteAll(m_meshes);
    m_meshes.clear();
}

void RhiWidget::releaseResources() {
    for (RhiMesh* mesh : m_meshes) {
        if (mesh) {
            mesh->setBufferPool(nullptr);
            mesh->releaseGpu();
        }
    }

    delete m_renderer;
    m_renderer = nullptr;
}

void RhiWidget::initialize(QRhiCommandBuffer* cb) {
    if (!m_renderer) {
        m_renderer = new RhiRenderer(rhi(), renderTarget());
        m_renderer->setDiffuseTexture(m_pendingDiffuseTexture);
        m_renderer->setPostProcessing(m_fxaaEnabled, m_aoEnabled);
        m_renderer->setToneMapping(m_tonemapEnabled);
        m_renderer->setExposure(m_exposure);
        m_renderer->setTransparentBackground(m_transparentBackground);
        for (auto it = m_shaderOverrides.constBegin();
             it != m_shaderOverrides.constEnd(); ++it) {
            m_renderer->setShaderOverride(it.key(), it.value());
        }
        m_renderer->initialize(cb);
        qInfo().noquote() << "Renderer initialized\n" + graphicsInfo();
        m_renderer->setBackgroundColors(m_bgTopColor, m_bgBotColor);
        m_renderer->setNormalLength(qMax(m_sceneBbox.radius() * 0.15f, 0.05f));
        m_renderer->setClipPlane(m_clipPlane);
        m_renderer->setSelectedMeshes(m_selectedMeshes);
        m_renderer->setRenderMode(m_renderMode);
        m_renderer->setDisplayStyle(m_displayStyle);
        m_renderer->setMultiView(m_multiView);
        m_renderer->setAxisVisible(m_axisVisible);
        m_renderer->setGridVisible(m_gridVisible);
        m_renderer->setCullingEnabled(m_cullEnabled);
        m_renderer->setLodEnabled(m_lodEnabled);
        m_renderer->setShadowMapResolution(m_shadowResolution);
        m_renderer->setShadowSoftness(m_shadowSoftness);
        m_renderer->setShadowDebugView(m_shadowDebug);
        m_renderer->setBloom(m_bloomEnabled, m_bloomIntensity);
        m_renderer->setVignette(m_vignetteEnabled ? m_vignetteStrength : 0.0f);
        m_renderer->setOutline(m_outlineEnabled);
        m_renderer->setEnvironmentIntensity(m_envIntensity);
        m_renderer->setEnvironmentRotation(qDegreesToRadians(m_envRotationDeg));
        if (m_hasEnvironment) {
            m_renderer->setEnvironmentMap(m_envPixels, m_envWidth, m_envHeight,
                                          m_envSource);
            m_renderer->setEnvironmentIbl(m_envIbl);
        }
    } else {
        m_renderer->setRenderTarget(renderTarget());
        m_renderer->rebuildPipelines();
    }
}

void RhiWidget::render(QRhiCommandBuffer* cb) {
    if (!m_renderer) {
        return;
    }

    const float totalMs = m_frameClock.isValid()
                              ? float(m_frameClock.nsecsElapsed()) / 1.0e6f
                              : 0.0f;
    m_frameClock.restart();
    QElapsedTimer updateClock;
    updateClock.start();

    const QSize pixelSize = renderTarget()->pixelSize();
    if (pixelSize.height() > 0) {
        m_camera.setAspectRatio(float(pixelSize.width()) / float(pixelSize.height()));
    }

    const float updateMs = float(updateClock.nsecsElapsed()) / 1.0e6f;
    QElapsedTimer recordClock;
    recordClock.start();
    m_renderer->render(cb, m_meshes, m_camera, m_lights, m_material);
    const float recordMs = float(recordClock.nsecsElapsed()) / 1.0e6f;

    m_lastFrameMs = totalMs > 0.0f ? totalMs : updateMs + recordMs;
    m_lastUpdateMs = updateMs;
    m_lastRecordMs = recordMs;
    FrameSample sample;
    sample.totalMs = m_lastFrameMs;
    sample.updateMs = updateMs;
    sample.recordMs = recordMs;
    sample.shadowMs = m_renderer->shadowPassMs();
    sample.sceneMs = m_renderer->scenePassMs();
    sample.postMs = m_renderer->postPassMs();
    m_frameSamples.append(sample);
    while (m_frameSamples.size() > 120) {
        m_frameSamples.removeFirst();
    }

    if (m_gizmoOverlay) {
        const bool show = gizmoActive() || hasSceneOverlay();
        if (m_gizmoOverlay->isVisible() != show) {
            m_gizmoOverlay->setVisible(show);
        }
        if (show) {
            m_gizmoOverlay->update();
        }
    }

    ++m_frameCounter;
    if (m_fpsTimer.elapsed() >= 1000) {
        m_fps = float(m_frameCounter) * 1000.0f / float(m_fpsTimer.elapsed());
        m_frameCounter = 0;
        m_fpsTimer.restart();
    }
}

void RhiWidget::recordDiagnosticEvent(const QString& category,
                                      const QString& detail,
                                      float durationMs) {
    DiagnosticEvent event;
    event.timeMs = m_diagClock.isValid() ? m_diagClock.elapsed() : 0;
    event.category = category;
    event.detail = detail;
    event.durationMs = durationMs;
    m_diagnosticEvents.append(event);
    while (m_diagnosticEvents.size() > 200) {
        m_diagnosticEvents.removeFirst();
    }
}

void RhiWidget::clearDiagnostics() {
    m_frameSamples.clear();
    m_diagnosticEvents.clear();
    m_lastFrameMs = 0.0f;
    m_lastUpdateMs = 0.0f;
    m_lastRecordMs = 0.0f;
}

QString RhiWidget::graphicsInfo() const {
    QStringList lines;
    if (rhi()) {
        lines << QString("Backend: %1")
                     .arg(QString::fromUtf8(rhi()->backendName()));
        const QRhiDriverInfo info = rhi()->driverInfo();
        if (!info.deviceName.isEmpty()) {
            lines << QString("Device: %1").arg(QString::fromUtf8(info.deviceName));
        }
        lines << QString("Vendor/Device ID: 0x%1 / 0x%2")
                     .arg(info.vendorId, 0, 16)
                     .arg(info.deviceId, 0, 16);
    } else {
        lines << "Backend: not initialized";
    }
    lines << QString("Platform: %1").arg(QGuiApplication::platformName());
    lines << QString("OS: %1").arg(QSysInfo::prettyProductName());
    lines << QString("Qt: %1").arg(QString::fromLatin1(qVersion()));
    return lines.join('\n');
}

QString RhiWidget::diagnosticsReport() const {
    QStringList lines;
    lines << "ModelViewer Diagnostics Report";
    lines << QString("Generated: %1")
                 .arg(QDateTime::currentDateTime().toString(Qt::ISODate));
    lines << "";
    lines << graphicsInfo();
    lines << "";
    lines << "Render statistics:";
    lines << renderStatsText();
    if (!m_textureStatsText.isEmpty()) {
      lines << m_textureStatsText;
    }
    lines << "";

    float sum = 0.0f;
    float maximum = 0.0f;
    float shadowSum = 0.0f;
    float sceneSum = 0.0f;
    float postSum = 0.0f;
    int spikes = 0;
    for (const FrameSample& sample : m_frameSamples) {
        sum += sample.totalMs;
        maximum = qMax(maximum, sample.totalMs);
        shadowSum += sample.shadowMs;
        sceneSum += sample.sceneMs;
        postSum += sample.postMs;
        if (sample.totalMs > 33.3f) {
            ++spikes;
        }
    }
    const float average =
        m_frameSamples.isEmpty() ? 0.0f : sum / m_frameSamples.size();
    const float sampleCount = m_frameSamples.isEmpty()
                                  ? 1.0f
                                  : float(m_frameSamples.size());
    lines << QString("Frames: %1  Average: %2 ms  Max: %3 ms  Spikes(>33ms): %4")
                 .arg(m_frameSamples.size())
                 .arg(double(average), 0, 'f', 2)
                 .arg(double(maximum), 0, 'f', 2)
                 .arg(spikes);
    lines << QString(
                 "Passes (avg CPU): shadow %1 ms  scene %2 ms  post %3 ms")
                 .arg(double(shadowSum / sampleCount), 0, 'f', 3)
                 .arg(double(sceneSum / sampleCount), 0, 'f', 3)
                 .arg(double(postSum / sampleCount), 0, 'f', 3);
    lines << "index,total_ms,update_ms,record_ms,shadow_ms,scene_ms,post_ms";
    for (int i = 0; i < m_frameSamples.size(); ++i) {
        const FrameSample& sample = m_frameSamples[i];
        lines << QString("%1,%2,%3,%4,%5,%6,%7")
                     .arg(i)
                     .arg(double(sample.totalMs), 0, 'f', 3)
                     .arg(double(sample.updateMs), 0, 'f', 3)
                     .arg(double(sample.recordMs), 0, 'f', 3)
                     .arg(double(sample.shadowMs), 0, 'f', 3)
                     .arg(double(sample.sceneMs), 0, 'f', 3)
                     .arg(double(sample.postMs), 0, 'f', 3);
    }
    lines << "";
    lines << QString("Events (last %1)").arg(m_diagnosticEvents.size());
    lines << "time_ms,category,duration_ms,detail";
    for (const DiagnosticEvent& event : m_diagnosticEvents) {
        lines << QString("%1,%2,%3,%4")
                     .arg(event.timeMs)
                     .arg(event.category)
                     .arg(double(event.durationMs), 0, 'f', 3)
                     .arg(event.detail);
    }
    return lines.join('\n');
}

void RhiWidget::resizeEvent(QResizeEvent* event) {
    QRhiWidget::resizeEvent(event);
    if (m_hud) {
        m_hud->setGeometry(10, 10, qMin(400, width() - 20), 100);
        m_hud->raise();
    }
    if (m_gizmoOverlay) {
        m_gizmoOverlay->setGeometry(rect());
    }
    if (m_rubberBand) {
        m_rubberBand->raise();
        m_hud->raise();
    }
}

void RhiWidget::updateFps() {
    ++m_frameCounter;
    if (m_fpsTimer.elapsed() >= 1000) {
        m_fps = float(m_frameCounter) * 1000.0f / float(m_fpsTimer.elapsed());
        m_frameCounter = 0;
        m_fpsTimer.restart();
    }
}

void RhiWidget::loadModel(const QString& filePath) {
    if (filePath.isEmpty()) {
        return;
    }

    ModelLoader loader;
    const ModelAsset asset = loader.loadCPU(filePath);
    setCPUMeshes(asset.meshes, filePath);
    setAnimationClips(asset.animations);
}

void RhiWidget::setCPUMeshes(const QVector<CpuMesh>& meshes, const QString& label) {
    m_animationClips.clear();
    m_animClip = -1;
    m_animTime = 0.0f;
    m_animPlaying = false;
    if (m_animTimer) {
        m_animTimer->stop();
    }

    for (RhiMesh* mesh : m_meshes) {
        delete mesh;
    }
    m_meshes.clear();
    m_sceneBbox = BoundingBox();
    m_selectedMeshes.clear();
    m_selectionAnchor = -1;
    m_gizmoNode = -1;
    m_gizmoHoverAxis = -1;
    m_gizmoDragging = false;
    m_measurements.clear();
    m_annotations.clear();
    m_pendingMeasurePoints.clear();
    m_sourceLabel = label;

    int index = 0;
    int textureCount = 0;
    qint64 textureBytes = 0;
    int maxTextureDim = 0;
    for (const CpuMesh& cpuMesh : meshes) {
        // A3：大贴图在加载阶段按上限裁剪，避免单张纹理吃满显存
        CpuMesh adjusted = cpuMesh;
        limitMeshTextures(&adjusted, m_textureMaxSize, &textureCount,
                          &textureBytes, &maxTextureDim);
        auto* mesh = new RhiMesh(nullptr, adjusted);
        mesh->setName(cpuMesh.name.isEmpty()
                          ? QString("Mesh %1").arg(index)
                          : cpuMesh.name);
        ++index;
        m_meshes.append(mesh);
        m_sceneBbox.expand(cpuMesh.bbox);
    }

    if (textureCount > 0) {
        const QString limitNote =
            m_textureMaxSize > 0
                ? QString(" / limit %1 px").arg(m_textureMaxSize)
                : QString();
        m_textureStatsText = QString("Textures: %1 / %2 MB / max %3 px%4")
                                 .arg(textureCount)
                                 .arg(double(textureBytes) / (1024.0 * 1024.0),
                                      0, 'f', 1)
                                 .arg(maxTextureDim)
                                 .arg(limitNote);
        qInfo().noquote() << "Texture summary:" << m_textureStatsText;
    } else {
        m_textureStatsText.clear();
    }

    // 每个网格初始局部位移为单位阵，层级变换由节点树提供
    m_meshLocalTransforms.clear();
    m_meshLocalTransforms.resize(m_meshes.size(), QMatrix4x4());
    rebuildSceneHierarchy();

    if (!meshes.isEmpty()) {
        m_material.diffuse = meshes.first().baseColor;
    }

    // 逐对象贴图由渲染器按每个网格自带的漫反射贴图建立独立槽位，
    // 这里只清空全局回退贴图（回退为 1x1 白色），避免首个网格的贴图
    // 被错误地套用到所有对象上。
    m_pendingDiffuseTexture = QImage();
    if (m_renderer) {
        m_renderer->setDiffuseTexture(m_pendingDiffuseTexture);
    }

    m_camera.fitToView(m_sceneBbox);
    m_viewHistory.clear();
    m_viewHistoryIndex = -1;
    recordViewState();

    if (m_renderer) {
        m_renderer->resetMeshUploadFlag();
        m_renderer->setNormalLength(qMax(m_sceneBbox.radius() * 0.15f, 0.05f));
        m_clipPlane = QVector4D(-1.0f, 0.0f, 0.0f, m_sceneBbox.center().x());
        m_renderer->setClipPlane(m_clipPlane);
        m_renderer->setSelectedMeshes(m_selectedMeshes);
    }

    emit meshesChanged();
    emit selectionChanged();
    update();
}

QString RhiWidget::meshName(int index) const {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return QString();
    }
    return m_meshes[index]->name();
}

QVector<CpuMesh> RhiWidget::cpuMeshes() const {
    QVector<CpuMesh> result;
    result.reserve(m_meshes.size());
    for (const RhiMesh* mesh : m_meshes) {
        if (mesh) {
            result.append(mesh->cpuMesh());
        }
    }
    return result;
}

bool RhiWidget::isMeshVisible(int index) const {
    return (index >= 0 && index < m_meshes.size() && m_meshes[index])
               ? m_meshes[index]->isVisible()
               : false;
}

void RhiWidget::setMeshVisible(int index, bool visible) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return;
    }
    m_meshes[index]->setVisible(visible);
    if (!visible && m_selectedMeshes.removeAll(index) > 0) {
        if (m_renderer) {
            m_renderer->setSelectedMeshes(m_selectedMeshes);
        }
        emit selectionChanged();
    }
    emit meshesChanged();
    update();
}

QMatrix4x4 RhiWidget::meshTransform(int index) const {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return QMatrix4x4();
    }
    if (index < m_meshLocalTransforms.size()) {
        return m_meshLocalTransforms[index];
    }
    return QMatrix4x4();
}

void RhiWidget::setMeshTransform(int index, const QMatrix4x4& transform) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return;
    }

    if (m_meshLocalTransforms.size() != m_meshes.size()) {
        m_meshLocalTransforms.resize(m_meshes.size(), QMatrix4x4());
    }
    m_meshLocalTransforms[index] = transform;
    applyMeshEffectiveTransform(index);

    rebuildSceneBounds();

    if (m_renderer) {
        m_renderer->resetMeshUploadFlag();
    }
    emit meshesChanged();
    update();
}

void RhiWidget::resetMeshTransform(int index) {
    setMeshTransform(index, QMatrix4x4());
}

QMatrix4x4 RhiWidget::meshWorldTransform(int index) const {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return QMatrix4x4();
    }
    const int node = (index < m_meshNode.size()) ? m_meshNode[index] : -1;
    const QMatrix4x4 local = (index < m_meshLocalTransforms.size())
                                 ? m_meshLocalTransforms[index]
                                 : QMatrix4x4();
    return accumulateNodeTransform(node) * local;
}

bool RhiWidget::setMeshWorldTransform(int index, const QMatrix4x4& transform) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return false;
    }
    const int node = (index < m_meshNode.size()) ? m_meshNode[index] : -1;
    bool invertible = false;
    const QMatrix4x4 parentWorld = accumulateNodeTransform(node);
    const QMatrix4x4 local = parentWorld.inverted(&invertible) * transform;
    if (!invertible) {
        return false;
    }
    setMeshTransform(index, local);
    return true;
}

/// @brief 多选 gizmo 拖拽用：写回世界矩阵但不逐次发出 meshesChanged
void RhiWidget::setMeshWorldTransformSilent(int index,
                                            const QMatrix4x4& transform) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return;
    }
    const int node = (index < m_meshNode.size()) ? m_meshNode[index] : -1;
    bool invertible = false;
    const QMatrix4x4 parentWorld = accumulateNodeTransform(node);
    const QMatrix4x4 local = parentWorld.inverted(&invertible) * transform;
    if (!invertible) {
        return;
    }
    if (m_meshLocalTransforms.size() != m_meshes.size()) {
        m_meshLocalTransforms.resize(m_meshes.size(), QMatrix4x4());
    }
    m_meshLocalTransforms[index] = local;
    applyMeshEffectiveTransform(index);
}

void RhiWidget::showAllMeshes(bool visible) {
    for (RhiMesh* mesh : m_meshes) {
        if (mesh) {
            mesh->setVisible(visible);
        }
    }
    if (!visible) {
        m_selectedMeshes.clear();
        m_selectionAnchor = -1;
        if (m_renderer) {
            m_renderer->setSelectedMeshes(m_selectedMeshes);
        }
        emit selectionChanged();
    }
    emit meshesChanged();
    update();
}

void RhiWidget::swapMeshVisibility() {
    for (RhiMesh* mesh : m_meshes) {
        if (mesh) {
            mesh->setVisible(!mesh->isVisible());
        }
    }
    emit meshesChanged();
    update();
}

bool RhiWidget::removeMeshAt(int index) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return false;
    }

    RhiMesh* mesh = m_meshes.takeAt(index);
    if (m_renderer) {
        mesh->setBufferPool(nullptr);
    }
    delete mesh;

    if (index < m_meshLocalTransforms.size()) {
        m_meshLocalTransforms.removeAt(index);
    }
    if (index < m_meshNode.size()) {
        m_meshNode.removeAt(index);
    }

    // 选中集合随索引平移：删除项移除，其后索引减一
    m_selectedMeshes.removeAll(index);
    for (int& selected : m_selectedMeshes) {
        if (selected > index) {
            --selected;
        }
    }
    if (m_selectionAnchor == index) {
        m_selectionAnchor = -1;
    } else if (m_selectionAnchor > index) {
        --m_selectionAnchor;
    }

    rebuildSceneBounds();

    if (m_renderer) {
        m_renderer->setSelectedMeshes(m_selectedMeshes);
        m_renderer->resetMeshUploadFlag();
    }
    emit meshesChanged();
    emit selectionChanged();
    update();
    return true;
}

int RhiWidget::duplicateMeshAt(int index) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return -1;
    }

    RhiMesh* copy = m_meshes[index]->clone();
    copy->setName(m_meshes[index]->name() + " Copy");
    m_meshes.insert(index + 1, copy);

    // 新网格沿用原网格的层级归属与局部变换
    const QMatrix4x4 local = (index < m_meshLocalTransforms.size())
                                 ? m_meshLocalTransforms[index]
                                 : QMatrix4x4();
    const int node = (index < m_meshNode.size()) ? m_meshNode[index] : -1;
    m_meshLocalTransforms.insert(index + 1, local);
    m_meshNode.insert(index + 1, node);
    applyMeshEffectiveTransform(index + 1);

    // 插入位置之后的选中索引整体后移
    for (int& selected : m_selectedMeshes) {
        if (selected > index) {
            ++selected;
        }
    }
    if (m_selectionAnchor > index) {
        ++m_selectionAnchor;
    }

    if (m_renderer) {
        m_renderer->resetMeshUploadFlag();
    }
    emit meshesChanged();
    emit selectionChanged();
    update();
    return index + 1;
}

bool RhiWidget::renameMeshAt(int index, const QString& name) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index] ||
        name.trimmed().isEmpty()) {
        return false;
    }
    m_meshes[index]->setName(name.trimmed());
    emit meshesChanged();
    update();
    return true;
}

CpuMesh RhiWidget::baseMeshAt(int index) const {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return CpuMesh();
    }
    return m_meshes[index]->baseMesh();
}

bool RhiWidget::insertMeshAt(int index, const CpuMesh& baseMesh,
                             const QString& name, int node,
                             const QMatrix4x4& localTransform, bool visible) {
    index = qBound(0, index, m_meshes.size());

    auto* mesh = new RhiMesh(nullptr, baseMesh);
    const QString trimmed = name.trimmed();
    if (!trimmed.isEmpty()) {
        mesh->setName(trimmed);
    } else if (!baseMesh.name.isEmpty()) {
        mesh->setName(baseMesh.name);
    } else {
        mesh->setName(QString("Mesh %1").arg(index));
    }
    mesh->setVisible(visible);
    m_meshes.insert(index, mesh);

    const int oldCount = m_meshes.size() - 1;
    if (m_meshLocalTransforms.size() != oldCount) {
        m_meshLocalTransforms.resize(oldCount, QMatrix4x4());
    }
    m_meshLocalTransforms.insert(index, localTransform);
    if (m_meshNode.size() != oldCount) {
        m_meshNode.resize(oldCount);
    }
    m_meshNode.insert(index,
                      (node >= 0 && node < m_sceneNodes.size()) ? node : -1);
    applyMeshEffectiveTransform(index);

    for (int& selected : m_selectedMeshes) {
        if (selected >= index) {
            ++selected;
        }
    }
    if (m_selectionAnchor >= index) {
        ++m_selectionAnchor;
    }

    rebuildSceneBounds();
    if (m_renderer) {
        m_renderer->setSelectedMeshes(m_selectedMeshes);
        m_renderer->resetMeshUploadFlag();
    }
    emit meshesChanged();
    emit selectionChanged();
    update();
    return true;
}

void RhiWidget::rebuildSceneHierarchy() {
    m_sceneNodes.clear();
    m_nodeTransforms.clear();
    m_meshNode.clear();
    m_meshNode.resize(m_meshes.size());

    QHash<QString, int> nodeByPath;
    for (int i = 0; i < m_meshes.size(); ++i) {
        QVector<QString> path;
        if (m_meshes[i]) {
            // nodePath 在 baseMesh 中保留（cpuMesh 是变换后的副本）
            for (const QString& part : m_meshes[i]->baseMesh().nodePath) {
                if (!part.isEmpty()) {
                    path.append(part);
                }
            }
            if (path.isEmpty()) {
                path.append(m_meshes[i]->name());
            }
        } else {
            path.append(QString("Mesh %1").arg(i));
        }

        int parent = -1;
        QString key;
        for (const QString& name : path) {
            key += name;
            key += QChar(0x1F);
            int node = nodeByPath.value(key, -1);
            if (node < 0) {
                SceneNode entry;
                entry.name = name;
                entry.parent = parent;
                node = m_sceneNodes.size();
                m_sceneNodes.append(entry);
                m_nodeTransforms.append(QMatrix4x4());
                if (parent >= 0) {
                    m_sceneNodes[parent].children.append(node);
                }
                nodeByPath.insert(key, node);
            }
            parent = node;
        }
        m_meshNode[i] = parent;
    }
}

QString RhiWidget::sceneNodeName(int node) const {
    if (node < 0 || node >= m_sceneNodes.size()) {
        return QString();
    }
    return m_sceneNodes[node].name;
}

int RhiWidget::sceneNodeParent(int node) const {
    if (node < 0 || node >= m_sceneNodes.size()) {
        return -1;
    }
    return m_sceneNodes[node].parent;
}

QVector<int> RhiWidget::sceneNodeChildren(int node) const {
    if (node < 0 || node >= m_sceneNodes.size()) {
        return QVector<int>();
    }
    return m_sceneNodes[node].children;
}

int RhiWidget::meshLeafNode(int index) const {
    if (index < 0 || index >= m_meshNode.size()) {
        return -1;
    }
    return m_meshNode[index];
}

QVector<int> RhiWidget::sceneNodeDirectMeshes(int node) const {
    QVector<int> meshes;
    if (node < 0 || node >= m_sceneNodes.size()) {
        return meshes;
    }
    for (int i = 0; i < m_meshNode.size(); ++i) {
        if (m_meshNode[i] == node) {
            meshes.append(i);
        }
    }
    return meshes;
}

QVector<int> RhiWidget::sceneNodeMeshes(int node) const {
    QVector<int> meshes;
    if (node < 0 || node >= m_sceneNodes.size()) {
        return meshes;
    }
    QVector<int> pending;
    pending.append(node);
    while (!pending.isEmpty()) {
        const int current = pending.takeLast();
        for (int i = 0; i < m_meshNode.size(); ++i) {
            if (m_meshNode[i] == current) {
                meshes.append(i);
            }
        }
        for (int child : m_sceneNodes[current].children) {
            pending.append(child);
        }
    }
    std::sort(meshes.begin(), meshes.end());
    return meshes;
}

int RhiWidget::sceneNodeVisibleState(int node) const {
    const QVector<int> meshes = sceneNodeMeshes(node);
    if (meshes.isEmpty()) {
        return 1;
    }
    int visibleCount = 0;
    for (int index : meshes) {
        if (isMeshVisible(index)) {
            ++visibleCount;
        }
    }
    if (visibleCount == meshes.size()) {
        return 1;
    }
    if (visibleCount == 0) {
        return 0;
    }
    return 2;
}

void RhiWidget::setSceneNodeVisible(int node, bool visible) {
    const QVector<int> meshes = sceneNodeMeshes(node);
    if (meshes.isEmpty()) {
        return;
    }

    bool selectionRemoved = false;
    for (int index : meshes) {
        if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
            continue;
        }
        m_meshes[index]->setVisible(visible);
        if (!visible && m_selectedMeshes.removeAll(index) > 0) {
            selectionRemoved = true;
        }
    }
    if (selectionRemoved) {
        m_selectionAnchor = m_selectedMeshes.isEmpty()
                                ? -1
                                : m_selectedMeshes.first();
        if (m_renderer) {
            m_renderer->setSelectedMeshes(m_selectedMeshes);
        }
        emit selectionChanged();
    }
    emit meshesChanged();
    update();
}

QMatrix4x4 RhiWidget::sceneNodeTransform(int node) const {
    if (node < 0 || node >= m_nodeTransforms.size()) {
        return QMatrix4x4();
    }
    return m_nodeTransforms[node];
}

void RhiWidget::setSceneNodeTransform(int node, const QMatrix4x4& transform) {
    if (node < 0 || node >= m_nodeTransforms.size()) {
        return;
    }
    m_nodeTransforms[node] = transform;
    refreshSubtreeTransforms(node);
    rebuildSceneBounds();
    if (m_renderer) {
        m_renderer->resetMeshUploadFlag();
    }
    update();
}

void RhiWidget::resetSceneNodeTransform(int node) {
    setSceneNodeTransform(node, QMatrix4x4());
}

QMatrix4x4 RhiWidget::sceneNodeWorldTransform(int node) const {
    if (node < 0 || node >= m_sceneNodes.size()) {
        return QMatrix4x4();
    }
    return accumulateNodeTransform(node);
}

bool RhiWidget::setSceneNodeWorldTransform(int node,
                                           const QMatrix4x4& transform) {
    if (node < 0 || node >= m_sceneNodes.size()) {
        return false;
    }
    const int parent = m_sceneNodes[node].parent;
    const QMatrix4x4 parentWorld =
        (parent >= 0) ? accumulateNodeTransform(parent) : QMatrix4x4();
    bool invertible = false;
    const QMatrix4x4 local = parentWorld.inverted(&invertible) * transform;
    if (!invertible) {
        return false;
    }
    setSceneNodeTransform(node, local);
    return true;
}

QMatrix4x4 RhiWidget::accumulateNodeTransform(int node) const {
    QVector<int> chain;
    int current = node;
    while (current >= 0 && current < m_sceneNodes.size()) {
        chain.prepend(current);
        current = m_sceneNodes[current].parent;
    }
    QMatrix4x4 result;
    for (int item : chain) {
        result = result * m_nodeTransforms[item];
    }
    return result;
}

bool RhiWidget::isNodeAncestor(int ancestor, int node) const {
    int current = node;
    while (current >= 0 && current < m_sceneNodes.size()) {
        if (current == ancestor) {
            return true;
        }
        current = m_sceneNodes[current].parent;
    }
    return false;
}

void RhiWidget::applyMeshEffectiveTransform(int index) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return;
    }
    const int node = (index < m_meshNode.size()) ? m_meshNode[index] : -1;
    const QMatrix4x4 local = (index < m_meshLocalTransforms.size())
                                 ? m_meshLocalTransforms[index]
                                 : QMatrix4x4();
    m_meshes[index]->setTransform(accumulateNodeTransform(node) * local);
}

void RhiWidget::refreshSubtreeTransforms(int node) {
    for (int i = 0; i < m_meshes.size(); ++i) {
        if (i < m_meshNode.size() && isNodeAncestor(node, m_meshNode[i])) {
            applyMeshEffectiveTransform(i);
        }
    }
}

void RhiWidget::rebuildSceneBounds() {
    m_sceneBbox = BoundingBox();
    for (const RhiMesh* mesh : m_meshes) {
        if (mesh) {
            m_sceneBbox.expand(mesh->cpuMesh().bbox);
        }
    }
}

void RhiWidget::setGizmoMode(GizmoMode mode) {
    m_gizmoMode = mode;
    m_gizmoHoverAxis = -1;
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::setGizmoNode(int node) {
    m_gizmoNode = (node >= 0 && node < m_sceneNodes.size()) ? node : -1;
}

void RhiWidget::setGizmoLocalSpace(bool local) {
    m_gizmoLocalSpace = local;
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

int RhiWidget::gizmoTargetNode() const {
    if (m_gizmoNode >= 0 && m_gizmoNode < m_sceneNodes.size()) {
        return m_gizmoNode;
    }
    return -1;
}

int RhiWidget::gizmoTargetMesh() const {
    if (gizmoTargetNode() >= 0) {
        return -1;
    }
    if (m_selectedMeshes.size() != 1) {
        return -1;
    }
    const int index = m_selectedMeshes.first();
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index] ||
        !m_meshes[index]->isVisible()) {
        return -1;
    }
    return index;
}

/// @brief 多选时 gizmo 作用于整个选中集合（无树节点选中）
bool RhiWidget::gizmoGroupActive() const {
    if (gizmoTargetNode() >= 0 || m_selectedMeshes.size() < 2) {
        return false;
    }
    for (int index : m_selectedMeshes) {
        if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
            m_meshes[index]->isVisible() &&
            !m_meshes[index]->cpuMesh().bbox.isEmpty()) {
            return true;
        }
    }
    return false;
}

bool RhiWidget::gizmoActive() const {
    if (m_toolMode != ToolMode::Select || !m_renderer ||
        m_measureMode != 0) {
        return false;
    }
    const int node = gizmoTargetNode();
    if (node >= 0) {
        for (int index : sceneNodeMeshes(node)) {
            if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
                m_meshes[index]->isVisible() &&
                !m_meshes[index]->cpuMesh().bbox.isEmpty()) {
                return true;
            }
        }
        return false;
    }
    return gizmoTargetMesh() >= 0 || gizmoGroupActive();
}

QVector3D RhiWidget::gizmoPivot() const {
    BoundingBox box;
    const int node = gizmoTargetNode();
    if (node >= 0) {
        for (int index : sceneNodeMeshes(node)) {
            if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
                m_meshes[index]->isVisible()) {
                box.expand(m_meshes[index]->cpuMesh().bbox);
            }
        }
    } else if (gizmoGroupActive()) {
        for (int index : m_selectedMeshes) {
            if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
                m_meshes[index]->isVisible()) {
                box.expand(m_meshes[index]->cpuMesh().bbox);
            }
        }
    } else {
        const int mesh = gizmoTargetMesh();
        if (mesh >= 0) {
            box.expand(m_meshes[mesh]->cpuMesh().bbox);
        }
    }
    return box.isEmpty() ? QVector3D() : box.center();
}

QVector3D RhiWidget::gizmoAxisDirection(int axis, bool local) const {
    QVector3D direction = axis == 0   ? QVector3D(1, 0, 0)
                          : axis == 1 ? QVector3D(0, 1, 0)
                                      : QVector3D(0, 0, 1);
    if (local) {
        const QVector3D mapped = gizmoParentTransform().mapVector(direction);
        if (mapped.lengthSquared() > 1e-8f) {
            direction = mapped.normalized();
        }
    }
    return direction;
}

float RhiWidget::gizmoWorldLength() const {
    const QVector3D pivot = gizmoPivot();
    bool ok = false;
    const QPoint base = projectToScreen(pivot, &ok);
    if (!ok) {
        return 1.0f;
    }

    float maxPixels = 0.0f;
    for (int axis = 0; axis < 3; ++axis) {
        bool endOk = false;
        const QPoint end = projectToScreen(
            pivot + gizmoAxisDirection(axis, m_gizmoLocalSpace), &endOk);
        if (endOk) {
            maxPixels = qMax(
                maxPixels,
                float(std::hypot(double(end.x() - base.x()),
                                 double(end.y() - base.y()))));
        }
    }
    if (maxPixels < 1e-3f) {
        return 1.0f;
    }
    return 100.0f / maxPixels;
}

QMatrix4x4 RhiWidget::gizmoParentTransform() const {
    const int node = gizmoTargetNode();
    if (node >= 0) {
        return accumulateNodeTransform(sceneNodeParent(node));
    }
    const int mesh = gizmoTargetMesh();
    if (mesh >= 0) {
        return accumulateNodeTransform(meshLeafNode(mesh));
    }
    return QMatrix4x4();
}

QMatrix4x4 RhiWidget::gizmoTargetTransform() const {
    const int node = gizmoTargetNode();
    if (node >= 0) {
        return sceneNodeTransform(node);
    }
    const int mesh = gizmoTargetMesh();
    return mesh >= 0 ? meshTransform(mesh) : QMatrix4x4();
}

void RhiWidget::setGizmoTargetTransform(const QMatrix4x4& transform) {
    const int node = gizmoTargetNode();
    if (node >= 0) {
        setSceneNodeTransform(node, transform);
        return;
    }
    const int mesh = gizmoTargetMesh();
    if (mesh < 0) {
        return;
    }
    if (m_meshLocalTransforms.size() != m_meshes.size()) {
        m_meshLocalTransforms.resize(m_meshes.size(), QMatrix4x4());
    }
    m_meshLocalTransforms[mesh] = transform;
    applyMeshEffectiveTransform(mesh);
    rebuildSceneBounds();
    update();
}

QPoint RhiWidget::projectToScreen(const QVector3D& world, bool* ok) const {
    const QMatrix4x4 mvp = m_camera.projectionMatrix() * m_camera.viewMatrix();
    const QVector4D clip = mvp * QVector4D(world, 1.0f);
    if (clip.w() <= 1e-5f) {
        if (ok) {
            *ok = false;
        }
        return QPoint();
    }
    const float ndcX = clip.x() / clip.w();
    const float ndcY = clip.y() / clip.w();
    if (ok) {
        *ok = true;
    }
    return QPoint(int((ndcX * 0.5f + 0.5f) * width()),
                  int((1.0f - (ndcY * 0.5f + 0.5f)) * height()));
}

int RhiWidget::gizmoHitTest(const QPoint& pos) const {
    if (!gizmoActive()) {
        return -1;
    }
    const QVector3D pivot = gizmoPivot();
    bool ok = false;
    const QPoint pivotScreen = projectToScreen(pivot, &ok);
    if (!ok) {
        return -1;
    }
    const float worldLen = gizmoWorldLength();
    const QPointF mouse(pos);

    auto distanceToSegment = [](const QPointF& p, const QPointF& a,
                                const QPointF& b) {
        const QPointF ab = b - a;
        const double lengthSq = ab.x() * ab.x() + ab.y() * ab.y();
        if (lengthSq < 1e-9) {
            return std::hypot(p.x() - a.x(), p.y() - a.y());
        }
        double t = ((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) /
                   lengthSq;
        t = qBound(0.0, t, 1.0);
        const QPointF closest = a + ab * t;
        return std::hypot(p.x() - closest.x(), p.y() - closest.y());
    };

    int bestAxis = -1;
    double bestDistance = 1e9;
    for (int axis = 0; axis < 3; ++axis) {
        const QVector3D direction =
            gizmoAxisDirection(axis, m_gizmoLocalSpace);
        if (m_gizmoMode == GizmoMode::Rotate) {
            // 圆环按屏幕折线近似
            const QVector3D up = qAbs(direction.y()) < 0.9f
                                     ? QVector3D(0, 1, 0)
                                     : QVector3D(1, 0, 0);
            const QVector3D u = QVector3D::crossProduct(direction, up).normalized();
            const QVector3D v = QVector3D::crossProduct(direction, u).normalized();
            const float radius = worldLen * 0.8f;
            const int segments = 48;
            QPointF previous;
            bool hasPrevious = false;
            for (int s = 0; s <= segments; ++s) {
                const float angle = 2.0f * 3.14159265358979323846f * s / segments;
                const QVector3D point =
                    pivot + (u * std::cos(angle) + v * std::sin(angle)) * radius;
                bool pointOk = false;
                const QPoint screen = projectToScreen(point, &pointOk);
                if (!pointOk) {
                    hasPrevious = false;
                    continue;
                }
                const QPointF current(screen);
                if (hasPrevious) {
                    const double distance =
                        distanceToSegment(mouse, previous, current);
                    if (distance < 8.0 && distance < bestDistance) {
                        bestDistance = distance;
                        bestAxis = axis;
                    }
                }
                previous = current;
                hasPrevious = true;
            }
            continue;
        }

        const float distanceScale =
            (m_gizmoMode == GizmoMode::Scale) ? 0.72f : 1.0f;
        bool endOk = false;
        const QPoint end = projectToScreen(
            pivot + direction * (worldLen * distanceScale), &endOk);
        if (!endOk) {
            continue;
        }
        if (m_gizmoMode == GizmoMode::Scale) {
            const double distance =
                std::hypot(mouse.x() - end.x(), mouse.y() - end.y());
            if (distance < 10.0 && distance < bestDistance) {
                bestDistance = distance;
                bestAxis = axis;
            }
        } else {
            const double distance = distanceToSegment(
                mouse, QPointF(pivotScreen), QPointF(end));
            if (distance < 9.0 && distance < bestDistance) {
                bestDistance = distance;
                bestAxis = axis;
            }
        }
    }
    return bestAxis;
}

void RhiWidget::beginGizmoDrag(int axis, const QPoint& pos, bool localSpace) {
    m_gizmoDragging = true;
    m_gizmoDragAxis = axis;
    m_gizmoMeshGroup.clear();
    m_gizmoGroupStart.clear();
    const bool group = gizmoGroupActive();
    // 多选组统一使用世界轴，避免各对象父空间不同导致的歧义
    m_gizmoDragLocal = group ? false : (m_gizmoLocalSpace || localSpace);
    m_gizmoStartPos = pos;
    m_gizmoPivotStart = gizmoPivot();
    m_gizmoAxisStart = gizmoAxisDirection(axis, m_gizmoDragLocal);
    m_gizmoStartTransform = gizmoTargetTransform();
    m_gizmoParentStart = gizmoParentTransform();
    m_gizmoValue = 0.0f;
    m_gizmoHint.clear();
    m_gizmoOcclusionValid = false;

    if (group) {
        for (int index : m_selectedMeshes) {
            if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
                m_meshes[index]->isVisible()) {
                m_gizmoMeshGroup.append(index);
                m_gizmoGroupStart.append(meshWorldTransform(index));
            }
        }
    }

    bool baseOk = false;
    const QPoint base = projectToScreen(m_gizmoPivotStart, &baseOk);
    bool endOk = false;
    const QPoint end = projectToScreen(
        m_gizmoPivotStart + m_gizmoAxisStart, &endOk);
    m_gizmoPixelsPerUnit =
        (baseOk && endOk)
            ? qMax(1.0f, float(std::hypot(double(end.x() - base.x()),
                                          double(end.y() - base.y()))))
            : 80.0f;
    if (m_gizmoMode == GizmoMode::Rotate && baseOk) {
        m_gizmoStartAngle = float(std::atan2(double(pos.y() - base.y()),
                                             double(pos.x() - base.x())));
    }
    emit gizmoDragStarted();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
}

void RhiWidget::updateGizmoDrag(const QPoint& pos,
                                Qt::KeyboardModifiers modifiers) {
    if (!m_gizmoDragging) {
        return;
    }
    const bool snap = modifiers.testFlag(Qt::ShiftModifier);
    const int axis = m_gizmoDragAxis;
    const QString axisName = QStringLiteral("XYZ").mid(axis, 1);
    const QMatrix4x4 parent = m_gizmoParentStart;
    const QMatrix4x4 parentInverse = parent.inverted();
    const QVector3D axisWorld = m_gizmoAxisStart;

    bool baseOk = false;
    const QPoint pivotScreen = projectToScreen(m_gizmoPivotStart, &baseOk);
    bool endOk = false;
    const QPoint endScreen = projectToScreen(
        m_gizmoPivotStart + axisWorld, &endOk);

    QPointF axisScreen(1.0, 0.0);
    if (baseOk && endOk) {
        const QPointF deltaScreen(endScreen - pivotScreen);
        const double length = std::hypot(deltaScreen.x(), deltaScreen.y());
        if (length > 1e-3) {
            axisScreen = deltaScreen / length;
        }
    }
    const QPointF mouseDelta = QPointF(pos - m_gizmoStartPos);
    const float pixels =
        float(mouseDelta.x() * axisScreen.x() + mouseDelta.y() * axisScreen.y());

    // 多选组：在世界空间构造增量矩阵，统一作用到每个选中对象的世界变换
    if (!m_gizmoMeshGroup.isEmpty()) {
        QMatrix4x4 delta;
        if (m_gizmoMode == GizmoMode::Translate) {
            float amount = pixels / m_gizmoPixelsPerUnit;
            if (snap) {
                amount = std::round(amount / 0.1f) * 0.1f;
            }
            delta.translate(axisWorld * amount);
            m_gizmoValue = amount;
            m_gizmoHint =
                QString("%1: %2").arg(axisName).arg(amount, 0, 'f', 3);
        } else if (m_gizmoMode == GizmoMode::Rotate) {
            if (!baseOk) {
                return;
            }
            const float angle = float(std::atan2(double(pos.y() - pivotScreen.y()),
                                                 double(pos.x() - pivotScreen.x())));
            float deltaAngle = angle - m_gizmoStartAngle;
            const QVector3D view = m_camera.position() - m_gizmoPivotStart;
            if (QVector3D::dotProduct(axisWorld, view) < 0.0f) {
                deltaAngle = -deltaAngle;
            }
            float degrees = qRadiansToDegrees(deltaAngle);
            if (snap) {
                degrees = std::round(degrees / 15.0f) * 15.0f;
            }
            delta.translate(m_gizmoPivotStart);
            delta.rotate(degrees, axisWorld);
            delta.translate(-m_gizmoPivotStart);
            m_gizmoValue = degrees;
            m_gizmoHint =
                QString("%1: %2°").arg(axisName).arg(degrees, 0, 'f', 1);
        } else {
            float factor = qMax(0.01f, 1.0f + pixels / 120.0f);
            if (snap) {
                factor = qMax(0.1f, std::round(factor * 10.0f) / 10.0f);
            }
            const QVector3D axis = axisWorld.normalized();
            QMatrix4x4 scaleMatrix;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    const float identity = (r == c) ? 1.0f : 0.0f;
                    scaleMatrix(r, c) =
                        identity + (factor - 1.0f) * axis[r] * axis[c];
                }
            }
            delta.translate(m_gizmoPivotStart);
            delta = delta * scaleMatrix;
            delta.translate(-m_gizmoPivotStart);
            m_gizmoValue = factor;
            m_gizmoHint =
                QString("Scale %1: %2").arg(axisName).arg(factor, 0, 'f', 2);
        }

        for (int i = 0; i < m_gizmoMeshGroup.size(); ++i) {
            setMeshWorldTransformSilent(m_gizmoMeshGroup[i],
                                        delta * m_gizmoGroupStart[i]);
        }
        rebuildSceneBounds();
        if (m_gizmoOverlay) {
            m_gizmoOverlay->update();
        }
        update();
        return;
    }

    QMatrix4x4 local = m_gizmoStartTransform;
    if (m_gizmoMode == GizmoMode::Translate) {
        float amount = pixels / m_gizmoPixelsPerUnit;
        if (snap) {
            amount = std::round(amount / 0.1f) * 0.1f;
        }
        QMatrix4x4 translation;
        translation.translate(axisWorld * amount);
        local = parentInverse * translation * parent * m_gizmoStartTransform;
        m_gizmoValue = amount;
        m_gizmoHint = QString("%1: %2").arg(axisName).arg(amount, 0, 'f', 3);
    } else if (m_gizmoMode == GizmoMode::Rotate) {
        if (!baseOk) {
            return;
        }
        const float angle = float(std::atan2(double(pos.y() - pivotScreen.y()),
                                             double(pos.x() - pivotScreen.x())));
        float deltaAngle = angle - m_gizmoStartAngle;
        const QVector3D view = m_camera.position() - m_gizmoPivotStart;
        if (QVector3D::dotProduct(axisWorld, view) < 0.0f) {
            deltaAngle = -deltaAngle;
        }
        float degrees = qRadiansToDegrees(deltaAngle);
        if (snap) {
            degrees = std::round(degrees / 15.0f) * 15.0f;
        }
        QMatrix4x4 rotation;
        rotation.translate(m_gizmoPivotStart);
        rotation.rotate(degrees, axisWorld);
        rotation.translate(-m_gizmoPivotStart);
        local = parentInverse * rotation * parent * m_gizmoStartTransform;
        m_gizmoValue = degrees;
        m_gizmoHint = QString("%1: %2°").arg(axisName).arg(degrees, 0, 'f', 1);
    } else {
        float factor = qMax(0.01f, 1.0f + pixels / 120.0f);
        if (snap) {
            factor = qMax(0.1f, std::round(factor * 10.0f) / 10.0f);
        }
        const QVector3D axisParent =
            parentInverse.mapVector(axisWorld).normalized();
        const QVector3D pivotParent = parentInverse.map(m_gizmoPivotStart);
        QMatrix4x4 scaleMatrix;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                const float identity = (r == c) ? 1.0f : 0.0f;
                scaleMatrix(r, c) =
                    identity + (factor - 1.0f) * axisParent[r] * axisParent[c];
            }
        }
        QMatrix4x4 scaling;
        scaling.translate(pivotParent);
        scaling = scaling * scaleMatrix;
        scaling.translate(-pivotParent);
        local = scaling * m_gizmoStartTransform;
        m_gizmoValue = factor;
        m_gizmoHint =
            QString("Scale %1: %2").arg(axisName).arg(factor, 0, 'f', 2);
    }

    setGizmoTargetTransform(local);
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::endGizmoDrag() {
    if (!m_gizmoDragging) {
        return;
    }
    m_gizmoDragging = false;
    m_gizmoHint.clear();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    emit gizmoDragFinished();
    update();
}

/// @brief 手柄遮挡签名：相机、枢轴、手柄长度、模式与坐标空间共同决定
quint64 RhiWidget::gizmoOcclusionSignature(bool local) const {
    quint64 hash = 1469598103934665603ull;
    auto mix = [&hash](float value) {
        hash ^= quint64(qHash(qRound(value * 1000.0f)));
        hash *= 1099511628211ull;
    };
    const QMatrix4x4 view = m_camera.viewMatrix();
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            mix(view(r, c));
        }
    }
    const QVector3D pivot = gizmoPivot();
    mix(pivot.x());
    mix(pivot.y());
    mix(pivot.z());
    mix(gizmoWorldLength());
    mix(float(int(m_gizmoMode)));
    mix(local ? 1.0f : 0.0f);
    return hash;
}

/// @brief 用 CPU 射线判断手柄采样点是否被几何遮挡（结果按签名缓存）
void RhiWidget::updateGizmoOcclusion(bool local) const {
    const quint64 signature = gizmoOcclusionSignature(local);
    if (m_gizmoOcclusionValid && signature == m_gizmoOcclusionSignature) {
        return;
    }
    m_gizmoOcclusionSignature = signature;
    m_gizmoOcclusionValid = true;

    const QVector3D pivot = gizmoPivot();
    const float worldLen = gizmoWorldLength();
    const QVector3D cameraPos = m_camera.position();
    for (int axis = 0; axis < 3; ++axis) {
        const QVector3D direction = gizmoAxisDirection(axis, local);
        QVector<QVector3D> samples;
        if (m_gizmoMode == GizmoMode::Rotate) {
            const QVector3D up = qAbs(direction.y()) < 0.9f
                                     ? QVector3D(0, 1, 0)
                                     : QVector3D(1, 0, 0);
            const QVector3D u =
                QVector3D::crossProduct(direction, up).normalized();
            const QVector3D v =
                QVector3D::crossProduct(direction, u).normalized();
            const float radius = worldLen * 0.8f;
            samples << pivot + u * radius << pivot + v * radius
                    << pivot - u * radius << pivot - v * radius;
        } else {
            samples << pivot + direction * (worldLen * 0.55f)
                    << pivot + direction * (worldLen * 0.95f);
        }

        int tested = 0;
        int occludedCount = 0;
        for (const QVector3D& sample : samples) {
            bool ok = false;
            const QPoint screen = projectToScreen(sample, &ok);
            if (!ok) {
                continue;
            }
            ++tested;
            QVector3D hit;
            if (!pickWorldPoint(screen, &hit)) {
                continue;
            }
            const float hitDistance = (hit - cameraPos).length();
            const float sampleDistance = (sample - cameraPos).length();
            if (hitDistance + worldLen * 0.02f < sampleDistance) {
                ++occludedCount;
            }
        }
        m_gizmoAxisOccluded[axis] = tested > 0 && occludedCount * 2 >= tested;
    }
}

void RhiWidget::paintGizmo(QPainter& painter) const {
    if (!gizmoActive()) {
        return;
    }
    const QVector3D pivot = gizmoPivot();
    bool baseOk = false;
    const QPoint pivotScreen = projectToScreen(pivot, &baseOk);
    if (!baseOk) {
        return;
    }
    const float worldLen = gizmoWorldLength();
    const bool local =
        gizmoGroupActive()
            ? false
            : (m_gizmoDragging ? m_gizmoDragLocal : m_gizmoLocalSpace);
    updateGizmoOcclusion(local);

    for (int axis = 0; axis < 3; ++axis) {
        const QVector3D direction = gizmoAxisDirection(axis, local);
        const QColor color = axis == 0   ? QColor(235, 80, 80)
                             : axis == 1 ? QColor(80, 210, 90)
                                         : QColor(80, 140, 255);
        const bool active = m_gizmoDragging
                                ? (axis == m_gizmoDragAxis)
                                : (axis == m_gizmoHoverAxis);
        // 被几何遮挡的手柄降透明度并改为虚线，保留可点选性
        const bool occluded = m_gizmoAxisOccluded[axis];
        QColor axisColor = active ? QColor(255, 255, 255) : color;
        if (occluded) {
            axisColor.setAlpha(110);
        }
        QPen pen(axisColor);
        pen.setWidthF(active ? 3.5 : 2.2);
        if (occluded) {
            pen.setStyle(Qt::DashLine);
        }
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);

        if (m_gizmoMode == GizmoMode::Rotate) {
            const QVector3D up = qAbs(direction.y()) < 0.9f
                                     ? QVector3D(0, 1, 0)
                                     : QVector3D(1, 0, 0);
            const QVector3D u = QVector3D::crossProduct(direction, up).normalized();
            const QVector3D v = QVector3D::crossProduct(direction, u).normalized();
            const float radius = worldLen * 0.8f;
            const int segments = 64;
            QPolygonF ring;
            for (int s = 0; s <= segments; ++s) {
                const float angle =
                    2.0f * 3.14159265358979323846f * s / segments;
                const QVector3D point =
                    pivot + (u * std::cos(angle) + v * std::sin(angle)) * radius;
                bool pointOk = false;
                const QPoint screen = projectToScreen(point, &pointOk);
                if (pointOk) {
                    ring << QPointF(screen);
                }
            }
            if (ring.size() > 1) {
                painter.drawPolyline(ring);
            }
            continue;
        }

        const float lengthScale =
            (m_gizmoMode == GizmoMode::Scale) ? 0.72f : 1.0f;
        bool endOk = false;
        const QPoint end = projectToScreen(
            pivot + direction * (worldLen * lengthScale), &endOk);
        if (!endOk) {
            continue;
        }
        painter.drawLine(pivotScreen, end);

        if (m_gizmoMode == GizmoMode::Translate) {
            const QPointF delta(end - pivotScreen);
            const double length = std::hypot(delta.x(), delta.y());
            if (length > 1e-3) {
                const QPointF unit = delta / length;
                const QPointF normal(-unit.y(), unit.x());
                QPolygonF head;
                head << QPointF(end)
                     << QPointF(end) - unit * 10.0 + normal * 4.5
                     << QPointF(end) - unit * 10.0 - normal * 4.5;
                painter.setBrush(axisColor);
                painter.drawPolygon(head);
            }
        } else {
            painter.setBrush(axisColor);
            painter.drawRect(QRectF(end.x() - 4.5, end.y() - 4.5, 9.0, 9.0));
        }
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(240, 240, 240));
    painter.drawEllipse(pivotScreen, 3, 3);

    if (m_gizmoDragging && !m_gizmoHint.isEmpty()) {
        QFont font = painter.font();
        font.setPointSizeF(9.5);
        font.setBold(true);
        painter.setFont(font);
        const QRectF box(pivotScreen.x() + 16, pivotScreen.y() - 34, 120, 22);
        painter.setPen(QPen(QColor(255, 255, 255, 230)));
        painter.setBrush(QColor(255, 255, 255, 225));
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(QColor(30, 30, 30));
        painter.drawText(box, Qt::AlignCenter, m_gizmoHint);
    }
}

void RhiWidget::setMeasureMode(int mode) {
    m_measureMode = qBound(0, mode, 3);
    m_pendingMeasurePoints.clear();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::clearMeasurements() {
    m_measurements.clear();
    m_pendingMeasurePoints.clear();
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::clearAnnotations() {
    m_annotations.clear();
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::setMeasureUnit(int unit) {
    m_measureUnit = qBound(0, unit, 3);
    refreshMeasurementTexts();
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::setAnnotationsVisible(bool visible) {
    m_annotationsVisible = visible;
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

float RhiWidget::measureUnitScale() const {
    static const float scales[] = {1000.0f, 100.0f, 1.0f, 25.4f};
    return scales[qBound(0, m_measureUnit, 3)];
}

QString RhiWidget::measureUnitName() const {
    static const char* names[] = {"mm", "cm", "m", "in"};
    return QString::fromLatin1(names[qBound(0, m_measureUnit, 3)]);
}

QString RhiWidget::formatLength(float worldLength) const {
    return QString("%1 %2")
        .arg(double(worldLength) * double(measureUnitScale()), 0, 'f', 3)
        .arg(measureUnitName());
}

void RhiWidget::refreshMeasurementTexts() {
    for (Measurement& measurement : m_measurements) {
        if (measurement.points.size() < 2) {
            continue;
        }
        if (measurement.type == 0) {
            measurement.text =
                formatLength((measurement.points[1] - measurement.points[0])
                                 .length());
        } else if (measurement.type == 2) {
            const QVector3D size = measurement.points[1] - measurement.points[0];
            const QVector3D scaled = size * measureUnitScale();
            measurement.text =
                QString("%1 × %2 × %3 %4")
                    .arg(qAbs(double(scaled.x())), 0, 'f', 3)
                    .arg(qAbs(double(scaled.y())), 0, 'f', 3)
                    .arg(qAbs(double(scaled.z())), 0, 'f', 3)
                    .arg(measureUnitName());
        }
    }
}

void RhiWidget::addMeasurePoint(const QVector3D& point) {
    if (m_measureMode != 1 && m_measureMode != 2) {
        return;
    }
    m_pendingMeasurePoints.append(point);
    const int needed = (m_measureMode == 2) ? 3 : 2;
    if (m_pendingMeasurePoints.size() >= needed) {
        Measurement measurement;
        if (m_measureMode == 1) {
            measurement.type = 0;
            measurement.points = {m_pendingMeasurePoints[0],
                                  m_pendingMeasurePoints[1]};
            measurement.text = formatLength(
                (measurement.points[1] - measurement.points[0]).length());
        } else {
            measurement.type = 1;
            measurement.points = {m_pendingMeasurePoints[0],
                                  m_pendingMeasurePoints[1],
                                  m_pendingMeasurePoints[2]};
            const QVector3D v1 = measurement.points[0] - measurement.points[1];
            const QVector3D v2 = measurement.points[2] - measurement.points[1];
            const float denominator = v1.length() * v2.length();
            float cosine = 0.0f;
            if (denominator > 1e-8f) {
                cosine = QVector3D::dotProduct(v1, v2) / denominator;
            }
            cosine = qBound(-1.0f, cosine, 1.0f);
            const float degrees = qRadiansToDegrees(std::acos(cosine));
            measurement.text =
                QString("%1°").arg(double(degrees), 0, 'f', 1);
        }
        m_measurements.append(measurement);
        m_pendingMeasurePoints.clear();
        emit measurementsChanged();
    }
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::addBoundingBoxMeasurement() {
    BoundingBox box;
    if (m_selectedMeshes.isEmpty()) {
        box = m_sceneBbox;
    } else {
        for (int index : m_selectedMeshes) {
            if (index >= 0 && index < m_meshes.size() && m_meshes[index]) {
                box.expand(m_meshes[index]->cpuMesh().bbox);
            }
        }
    }
    if (box.isEmpty()) {
        return;
    }
    Measurement measurement;
    measurement.type = 2;
    measurement.points = {box.min(), box.max()};
    const QVector3D size = box.max() - box.min();
    const QVector3D scaled = size * measureUnitScale();
    measurement.text = QString("%1 × %2 × %3 %4")
                           .arg(qAbs(double(scaled.x())), 0, 'f', 3)
                           .arg(qAbs(double(scaled.y())), 0, 'f', 3)
                           .arg(qAbs(double(scaled.z())), 0, 'f', 3)
                           .arg(measureUnitName());
    m_measurements.append(measurement);
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

QString RhiWidget::measurementText(int index) const {
    if (index < 0 || index >= m_measurements.size()) {
        return QString();
    }
    return m_measurements[index].text;
}

void RhiWidget::removeMeasurement(int index) {
    if (index < 0 || index >= m_measurements.size()) {
        return;
    }
    m_measurements.removeAt(index);
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

QString RhiWidget::annotationText(int index) const {
    if (index < 0 || index >= m_annotations.size()) {
        return QString();
    }
    return m_annotations[index].text;
}

QVector3D RhiWidget::annotationAnchor(int index) const {
    if (index < 0 || index >= m_annotations.size()) {
        return QVector3D();
    }
    return m_annotations[index].anchor;
}

void RhiWidget::addAnnotation(const QVector3D& anchor, const QString& text) {
    if (text.trimmed().isEmpty()) {
        return;
    }
    Annotation annotation;
    annotation.anchor = anchor;
    annotation.text = text.trimmed();
    annotation.visible = true;
    m_annotations.append(annotation);
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::removeAnnotation(int index) {
    if (index < 0 || index >= m_annotations.size()) {
        return;
    }
    m_annotations.removeAt(index);
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::setMeasurements(const QVector<Measurement>& values) {
    m_measurements = values;
    refreshMeasurementTexts();
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

void RhiWidget::setAnnotations(const QVector<Annotation>& values) {
    m_annotations = values;
    emit measurementsChanged();
    if (m_gizmoOverlay) {
        m_gizmoOverlay->update();
    }
    update();
}

bool RhiWidget::hasSceneOverlay() const {
    if (!m_pendingMeasurePoints.isEmpty() || !m_measurements.isEmpty()) {
        return true;
    }
    return m_annotationsVisible && !m_annotations.isEmpty();
}

bool RhiWidget::pickWorldPoint(const QPoint& pos, QVector3D* point) const {
    if (!point || m_meshes.isEmpty()) {
        return false;
    }
    const QVector3D nearPoint = unproject(pos, -1.0f);
    const QVector3D farPoint = unproject(pos, 1.0f);
    const QVector3D direction = (farPoint - nearPoint).normalized();
    if (direction.lengthSquared() < 1e-8f) {
        return false;
    }

    float bestT = std::numeric_limits<float>::max();
    bool hit = false;
    for (RhiMesh* mesh : m_meshes) {
        if (!mesh || !mesh->isVisible()) {
            continue;
        }
        if (mesh->isSkinned()) {
            mesh->syncCpuSkinFromBones();
        }
        if (mesh->cpuMesh().bbox.isEmpty()) {
            continue;
        }
        const float t = mesh->intersectRay(nearPoint, direction, bestT);
        if (t < bestT) {
            bestT = t;
            hit = true;
        }
    }
    if (!hit) {
        return false;
    }
    *point = nearPoint + direction * bestT;
    return true;
}

void RhiWidget::paintSceneOverlay(QPainter& painter) const {
    if (!hasSceneOverlay() && m_pendingMeasurePoints.isEmpty()) {
        return;
    }

    auto project = [this](const QVector3D& world, QPoint* screen) {
        bool ok = false;
        const QPoint point = projectToScreen(world, &ok);
        if (ok && screen) {
            *screen = point;
        }
        return ok;
    };

    auto drawLabel = [&painter](const QPoint& anchor, const QString& text,
                                const QColor& color) {
        QFont font = painter.font();
        font.setPointSizeF(9.0);
        font.setBold(true);
        painter.setFont(font);
        const QFontMetrics metrics(font);
        QRect box = metrics.boundingRect(text).translated(anchor);
        box.adjust(-6, -3, 6, 3);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(18, 18, 18, 200));
        painter.drawRoundedRect(box, 4, 4);
        painter.setPen(color);
        painter.drawText(box, Qt::AlignCenter, text);
    };

    painter.setBrush(Qt::NoBrush);
    for (const Measurement& measurement : m_measurements) {
        if (measurement.type == 2 && measurement.points.size() >= 2) {
            const QVector3D mn = measurement.points[0];
            const QVector3D mx = measurement.points[1];
            QVector<QPoint> corners(8);
            bool valid = true;
            for (int c = 0; c < 8; ++c) {
                const QVector3D corner((c & 1) ? mx.x() : mn.x(),
                                       (c & 2) ? mx.y() : mn.y(),
                                       (c & 4) ? mx.z() : mn.z());
                if (!project(corner, &corners[c])) {
                    valid = false;
                    break;
                }
            }
            if (!valid) {
                continue;
            }
            static const int edges[12][2] = {
                {0, 1}, {0, 2}, {0, 4}, {1, 3}, {1, 5}, {2, 3},
                {2, 6}, {3, 7}, {4, 5}, {4, 6}, {5, 7}, {6, 7}};
            QPen pen(QColor(255, 200, 80, 220));
            pen.setWidthF(1.5);
            painter.setPen(pen);
            for (const auto& edge : edges) {
                painter.drawLine(corners[edge[0]], corners[edge[1]]);
            }
            QPoint center;
            if (project((mn + mx) * 0.5f, &center)) {
                drawLabel(center, measurement.text, QColor(255, 220, 130));
            }
            continue;
        }

        QVector<QPoint> screen;
        bool valid = !measurement.points.isEmpty();
        for (const QVector3D& point : measurement.points) {
            QPoint projected;
            if (!project(point, &projected)) {
                valid = false;
                break;
            }
            screen.append(projected);
        }
        if (!valid || screen.isEmpty()) {
            continue;
        }

        QPen pen(QColor(110, 220, 255, 230));
        pen.setWidthF(2.0);
        painter.setPen(pen);
        if (measurement.type == 0 && screen.size() >= 2) {
            painter.drawLine(screen[0], screen[1]);
            painter.setBrush(QColor(110, 220, 255));
            painter.drawEllipse(screen[0], 3, 3);
            painter.drawEllipse(screen[1], 3, 3);
            painter.setBrush(Qt::NoBrush);
            const QPoint midpoint((screen[0].x() + screen[1].x()) / 2,
                                  (screen[0].y() + screen[1].y()) / 2);
            drawLabel(midpoint + QPoint(0, -12),
                      measurement.text, QColor(160, 235, 255));
        } else if (measurement.type == 1 && screen.size() >= 3) {
            painter.drawLine(screen[1], screen[0]);
            painter.drawLine(screen[1], screen[2]);
            painter.setBrush(QColor(110, 220, 255));
            painter.drawEllipse(screen[1], 3, 3);
            painter.setBrush(Qt::NoBrush);
            drawLabel(screen[1] + QPoint(10, -12), measurement.text,
                      QColor(160, 235, 255));
        }
    }

    if (!m_pendingMeasurePoints.isEmpty()) {
        painter.setPen(QPen(QColor(255, 220, 120), 2));
        painter.setBrush(QColor(255, 220, 120));
        for (const QVector3D& point : m_pendingMeasurePoints) {
            QPoint screen;
            if (project(point, &screen)) {
                painter.drawEllipse(screen, 3, 3);
            }
        }
        painter.setBrush(Qt::NoBrush);
    }

    if (m_annotationsVisible) {
        for (const Annotation& annotation : m_annotations) {
            if (!annotation.visible) {
                continue;
            }
            QPoint anchor;
            if (!project(annotation.anchor, &anchor)) {
                continue;
            }
            const QPoint labelPos = anchor + QPoint(22, -34);
            QPen leader(QColor(255, 255, 255, 170));
            leader.setWidthF(1.2);
            painter.setPen(leader);
            painter.drawLine(anchor, labelPos);
            painter.setBrush(QColor(255, 255, 255, 220));
            painter.setPen(Qt::NoPen);
            painter.drawEllipse(anchor, 3, 3);
            painter.setBrush(Qt::NoBrush);
            drawLabel(labelPos, annotation.text, QColor(255, 255, 255));
        }
    }
}

QImage RhiWidget::composeOverlay(const QImage& image) const {
    if (image.isNull() || !hasSceneOverlay()) {
        return image;
    }
    QImage result = image;
    QPainter painter(&result);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal sx = qreal(result.width()) / qreal(qMax(1, width()));
    const qreal sy = qreal(result.height()) / qreal(qMax(1, height()));
    painter.scale(sx, sy);
    paintSceneOverlay(painter);
    return result;
}

void RhiWidget::setRenderMode(int mode) {
    m_renderMode = mode;
    if (m_renderer) {
        m_renderer->setRenderMode(mode);
    }
    update();
}

void RhiWidget::setDisplayStyle(int style) {
    m_displayStyle = style;
    if (m_renderer) {
        m_renderer->setDisplayStyle(style);
    }
    update();
}

void RhiWidget::setMultiView(bool enabled) {
    m_multiView = enabled;
    if (m_renderer) {
        m_renderer->setMultiView(enabled);
    }
    update();
}

void RhiWidget::setMaterial(const Material& mat) {
    m_material = mat;
    for (RhiMesh* mesh : m_meshes) {
        if (!mesh) {
            continue;
        }
        // 逐对象透明度来自模型材质，不能被全局材质设置覆盖
        Material perMesh = mat;
        const Material previous = mesh->material();
        perMesh.opacity = previous.opacity;
        perMesh.alphaMode = previous.alphaMode;
        perMesh.alphaCutoff = previous.alphaCutoff;
        mesh->setMaterial(perMesh);
    }
    update();
}

void RhiWidget::setMeshMaterial(int index, const Material& mat) {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return;
    }
    m_meshes[index]->setMaterial(mat);
    m_material = mat;
    update();
}

Material RhiWidget::meshMaterial(int index) const {
    if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
        return m_material;
    }
    return m_meshes[index]->material();
}

void RhiWidget::applyMaterialPreset(const QString& name) {
    struct Preset {
        const char* name;
        QVector3D ambient;
        QVector3D diffuse;
        QVector3D specular;
        float shininess;
        float metallic;
        float roughness;
    };

    static const Preset presets[] = {
        {"Brass",     {0.33f, 0.22f, 0.03f}, {0.78f, 0.57f, 0.11f}, {0.99f, 0.94f, 0.81f}, 27.9f, 1.0f, 0.25f},
        {"Bronze",    {0.21f, 0.13f, 0.05f}, {0.71f, 0.43f, 0.18f}, {0.39f, 0.27f, 0.17f}, 25.6f, 1.0f, 0.35f},
        {"Chrome",    {0.25f, 0.25f, 0.25f}, {0.55f, 0.55f, 0.55f}, {0.77f, 0.77f, 0.77f}, 76.8f, 1.0f, 0.12f},
        {"Copper",    {0.19f, 0.07f, 0.02f}, {0.70f, 0.27f, 0.08f}, {0.26f, 0.14f, 0.09f}, 12.8f, 1.0f, 0.30f},
        {"Emerald",   {0.02f, 0.17f, 0.07f}, {0.08f, 0.62f, 0.32f}, {0.63f, 0.73f, 0.66f}, 76.8f, 0.0f, 0.20f},
        {"Gold",      {0.25f, 0.20f, 0.04f}, {0.75f, 0.61f, 0.23f}, {0.63f, 0.56f, 0.37f}, 51.2f, 1.0f, 0.18f},
        {"Jade",      {0.05f, 0.13f, 0.09f}, {0.32f, 0.61f, 0.45f}, {0.30f, 0.34f, 0.30f}, 12.8f, 0.0f, 0.35f},
        {"Obsidian",  {0.05f, 0.05f, 0.05f}, {0.19f, 0.19f, 0.19f}, {0.30f, 0.30f, 0.30f}, 38.4f, 0.0f, 0.15f},
        {"Pearl",     {0.25f, 0.23f, 0.21f}, {0.83f, 0.79f, 0.75f}, {0.30f, 0.30f, 0.28f}, 11.3f, 0.0f, 0.40f},
        {"Ruby",      {0.17f, 0.02f, 0.02f}, {0.61f, 0.07f, 0.07f}, {0.73f, 0.63f, 0.63f}, 76.8f, 0.0f, 0.15f},
        {"Silver",    {0.19f, 0.19f, 0.19f}, {0.51f, 0.51f, 0.51f}, {0.75f, 0.75f, 0.75f}, 51.2f, 1.0f, 0.20f},
        {"Turquoise", {0.10f, 0.19f, 0.20f}, {0.25f, 0.76f, 0.75f}, {0.30f, 0.31f, 0.31f}, 12.8f, 0.0f, 0.35f},
    };

    for (const Preset& preset : presets) {
        if (name.compare(QString::fromLatin1(preset.name), Qt::CaseInsensitive) == 0) {
            m_material.ambient = preset.ambient;
            m_material.diffuse = preset.diffuse;
            m_material.specular = preset.specular;
            m_material.shininess = preset.shininess;
            m_material.metallic = preset.metallic;
            m_material.roughness = preset.roughness;
            setMaterial(m_material);
            update();
            return;
        }
    }
}

void RhiWidget::setLight(const Light& light) {
    if (m_lights.isEmpty()) {
        m_lights.append(light);
    } else {
        m_lights[0] = light;
    }
    m_light = light;
    update();
}

Light RhiWidget::getLight() const {
    return m_lights.isEmpty() ? Light() : m_lights.first();
}

void RhiWidget::setLights(const QVector<Light>& lights) {
    m_lights = lights;
    m_light = m_lights.isEmpty() ? Light() : m_lights.first();
    update();
}

void RhiWidget::setShadowMapResolution(int resolution) {
    m_shadowResolution = qBound(256, resolution, 4096);
    if (m_renderer) {
        m_renderer->setShadowMapResolution(m_shadowResolution);
    }
    update();
}

void RhiWidget::setShadowSoftness(float softness) {
    m_shadowSoftness = qBound(0.0f, softness, 2.0f);
    if (m_renderer) {
        m_renderer->setShadowSoftness(m_shadowSoftness);
    }
    update();
}

void RhiWidget::setShadowDebugView(bool enabled) {
    m_shadowDebug = enabled;
    if (m_renderer) {
        m_renderer->setShadowDebugView(enabled);
    }
    update();
}

void RhiWidget::setBloomEnabled(bool enabled) {
    m_bloomEnabled = enabled;
    if (m_renderer) {
        m_renderer->setBloom(enabled, m_bloomIntensity);
    }
    update();
}

void RhiWidget::setBloomIntensity(float intensity) {
    m_bloomIntensity = qBound(0.0f, intensity, 4.0f);
    if (m_renderer) {
        m_renderer->setBloom(m_bloomEnabled, m_bloomIntensity);
    }
    update();
}

void RhiWidget::setVignetteEnabled(bool enabled) {
    m_vignetteEnabled = enabled;
    if (m_renderer) {
        m_renderer->setVignette(enabled ? m_vignetteStrength : 0.0f);
    }
    update();
}

void RhiWidget::setOutlineEnabled(bool enabled) {
    m_outlineEnabled = enabled;
    if (m_renderer) {
        m_renderer->setOutline(enabled);
    }
    update();
}

void RhiWidget::setBackgroundColors(const QVector3D& topColor,
                                    const QVector3D& botColor) {
    m_bgTopColor = topColor;
    m_bgBotColor = botColor;
    if (m_renderer) {
        m_renderer->setBackgroundColors(topColor, botColor);
    }
    update();
}

void RhiWidget::setTransparentBackground(bool enabled) {
    if (m_transparentBackground == enabled) {
        return;
    }
    m_transparentBackground = enabled;
    if (m_renderer) {
        m_renderer->setTransparentBackground(enabled);
    }
    update();
}

bool RhiWidget::loadEnvironment(const QString& path, QString* error) {
    const EnvironmentMap map = EnvironmentMap::load(path, error);
    if (!map.isValid()) {
        return false;
    }
    m_envPixels = map.rgba;
    m_envIbl = EnvironmentMap::loadOrComputeIbl(path, map);
    m_envWidth = map.width;
    m_envHeight = map.height;
    m_envSource = path;
    m_hasEnvironment = true;
    if (m_renderer) {
        m_renderer->setEnvironmentMap(m_envPixels, m_envWidth, m_envHeight,
                                      m_envSource);
        m_renderer->setEnvironmentIbl(m_envIbl);
        m_renderer->setEnvironmentIntensity(m_envIntensity);
        m_renderer->setEnvironmentRotation(
            qDegreesToRadians(m_envRotationDeg));
    }
    update();
    return true;
}

void RhiWidget::clearEnvironment() {
    m_envPixels.clear();
    m_envPixels.squeeze();
    m_envIbl = EnvironmentIbl();
    m_envWidth = 0;
    m_envHeight = 0;
    m_envSource.clear();
    m_hasEnvironment = false;
    if (m_renderer) {
        m_renderer->clearEnvironmentMap();
    }
    update();
}

void RhiWidget::setEnvironmentIntensity(float intensity) {
    m_envIntensity = intensity;
    if (m_renderer) {
        m_renderer->setEnvironmentIntensity(intensity);
    }
    update();
}

void RhiWidget::setEnvironmentRotationDegrees(float degrees) {
    m_envRotationDeg = degrees;
    if (m_renderer) {
        m_renderer->setEnvironmentRotation(qDegreesToRadians(degrees));
    }
    update();
}

void RhiWidget::fitToView() {
    if (!m_sceneBbox.isEmpty()) {
        m_camera.fitToView(m_sceneBbox);
        recordViewState();
        update();
    }
}

/// @brief 聚焦选中对象：按选中网格的包围盒适配相机（对齐移动端 E2）
void RhiWidget::focusSelection() {
    BoundingBox box;
    for (int index : m_selectedMeshes) {
        if (index >= 0 && index < m_meshes.size() && m_meshes[index] &&
            m_meshes[index]->isVisible()) {
            box.expand(m_meshes[index]->cpuMesh().bbox);
        }
    }
    if (box.isEmpty()) {
        return;
    }
    m_camera.fitToView(box);
    recordViewState();
    update();
}

void RhiWidget::applyViewPreset(int preset) {
    if (m_sceneBbox.isEmpty()) {
        return;
    }
    m_camera.setViewPreset(preset, m_sceneBbox);
    recordViewState();
    update();
}

/// @brief 转盘导出用：绕目标点与 Y 轴旋转相机，并记录到视图历史后刷新
void RhiWidget::orbitCamera(float degrees) {
    m_camera.orbitDegrees(degrees);
    recordViewState();
    update();
}

void RhiWidget::setProjectionType(ProjectionType type) {
    m_camera.setProjectionType(type);
    emit projectionChanged(isOrthographic());
    update();
}

void RhiWidget::toggleProjection() {
    m_camera.setProjectionType(m_camera.projectionType() == ProjectionType::Perspective
                                   ? ProjectionType::Orthographic
                                   : ProjectionType::Perspective);
    emit projectionChanged(isOrthographic());
    update();
}

bool RhiWidget::isOrthographic() const {
    return m_camera.projectionType() == ProjectionType::Orthographic;
}

void RhiWidget::setNormalLength(float length) {
    if (m_renderer) {
        m_renderer->setNormalLength(length);
    }
    update();
}

/// @brief 贴图尺寸上限（0 不限制）；仅影响后续加载的模型，不会回溯缩放已有贴图
void RhiWidget::setTextureMaxSize(int maxSize) {
    m_textureMaxSize = qMax(0, maxSize);
}

void RhiWidget::setClippingPlane(const QVector4D& plane) {
    m_clipPlane = plane;
    if (m_renderer) {
        m_renderer->setClipPlane(plane);
    }
    update();
}

void RhiWidget::selectMesh(int index) {
    m_selectionAnchor = index;
    setSelectedMeshes(index >= 0 ? QVector<int>{index} : QVector<int>());
}

void RhiWidget::setSelectedMeshes(const QVector<int>& indices) {
    setSelectionInternal(indices);
    // 外部（对象列表）驱动时同步 Shift 区间锚点
    m_selectionAnchor = selectedMesh();
}

void RhiWidget::toggleMeshSelection(int index) {
    if (index < 0 || index >= m_meshes.size()) {
        return;
    }
    QVector<int> selection = m_selectedMeshes;
    if (selection.contains(index)) {
        selection.removeAll(index);
    } else {
        selection.append(index);
    }
    m_selectionAnchor = index;
    setSelectionInternal(selection);
}

void RhiWidget::setSelectionInternal(const QVector<int>& indices) {
    QVector<int> normalized;
    normalized.reserve(indices.size());
    for (int index : indices) {
        if (index >= 0 && index < m_meshes.size() &&
            !normalized.contains(index)) {
            normalized.append(index);
        }
    }
    std::sort(normalized.begin(), normalized.end());
    if (normalized == m_selectedMeshes) {
        return;
    }
    m_selectedMeshes = normalized;
    if (m_renderer) {
        m_renderer->setSelectedMeshes(m_selectedMeshes);
    }
    emit selectionChanged();
    update();
}

void RhiWidget::setAxisVisible(bool visible) {
    m_axisVisible = visible;
    if (m_renderer) {
        m_renderer->setAxisVisible(visible);
    }
    update();
}

void RhiWidget::setGridVisible(bool visible) {
    m_gridVisible = visible;
    if (m_renderer) {
        m_renderer->setGridVisible(visible);
    }
    update();
}

void RhiWidget::setToolMode(ToolMode mode) {
    m_toolMode = mode;
    updateCursorForTool();
}

void RhiWidget::updateCursorForTool() {
    QString resource;
    Qt::CursorShape fallback = Qt::ArrowCursor;

    switch (m_toolMode) {
        case ToolMode::Rotate:
            resource = ":/res/rotatecursor.png";
            fallback = Qt::OpenHandCursor;
            break;
        case ToolMode::Pan:
            resource = ":/res/pancursor.png";
            fallback = Qt::SizeAllCursor;
            break;
        case ToolMode::Zoom:
            resource = ":/res/zoomcursor.png";
            fallback = Qt::PointingHandCursor;
            break;
        case ToolMode::Select:
            fallback = Qt::ArrowCursor;
            break;
    }

    if (!resource.isEmpty()) {
        const QPixmap pixmap(resource);
        if (!pixmap.isNull()) {
            setCursor(QCursor(pixmap, pixmap.width() / 2, pixmap.height() / 2));
            return;
        }
    }
    setCursor(fallback);
}

QString RhiWidget::renderModeName() const {
    static const char* names[] = {
        "Phong", "Wireframe", "Vertex Normals", "Face Normals",
        "Vertex Normals Visualization", "Flat Shading", "PBR",
        "Shadow Mapping", "Skybox", "Selection", "Clipping Plane",
        "Split Screen",
    };
    if (m_renderMode >= 0 && m_renderMode < 12) {
        return QString::fromLatin1(names[m_renderMode]);
    }
    return "Unknown";
}

QString RhiWidget::displayStyleName() const {
    static const char* names[] = {"Shaded", "Wireframe", "Wire-Shaded", "Realistic"};
    if (m_displayStyle >= 0 && m_displayStyle < 4) {
        return QString::fromLatin1(names[m_displayStyle]);
    }
    return "Unknown";
}

QString RhiWidget::renderStatsText() const {
    if (!m_renderer) {
        return QString();
    }
    const RenderStats& stats = m_renderer->stats();
    return QString("Draw: %1  Cull: %2  LOD: %3/%4/%5  Pool: %6")
        .arg(stats.drawn)
        .arg(stats.culled)
        .arg(stats.lod0)
        .arg(stats.lod1)
        .arg(stats.lod2)
        .arg(stats.pooledBuffers);
}

void RhiWidget::setCullingEnabled(bool enabled) {
    m_cullEnabled = enabled;
    if (m_renderer) {
        m_renderer->setCullingEnabled(enabled);
    }
    update();
}

void RhiWidget::setLodEnabled(bool enabled) {
    m_lodEnabled = enabled;
    if (m_renderer) {
        m_renderer->setLodEnabled(enabled);
    }
    update();
}

void RhiWidget::setMsaaSampleCount(int samples) {
    samples = qBound(1, samples, 8);
    if (sampleCount() == samples) {
        return;
    }

    // MSAA 与后处理互斥：开启 MSAA 时自动关闭离屏后处理
    if (samples > 1 && (m_fxaaEnabled || m_aoEnabled || m_tonemapEnabled)) {
        m_fxaaEnabled = false;
        m_aoEnabled = false;
        m_tonemapEnabled = false;
        if (m_renderer) {
            m_renderer->setPostProcessing(false, false);
            m_renderer->setToneMapping(false);
        }
    }

    QRhiWidget::setSampleCount(samples);
    update();
}

void RhiWidget::setPostProcessing(bool fxaa, bool ao) {
    m_fxaaEnabled = fxaa;
    m_aoEnabled = ao;

    if (fxaa || ao) {
        if (sampleCount() > 1) {
            QRhiWidget::setSampleCount(1);
        }
    }

    if (m_renderer) {
        m_renderer->setPostProcessing(fxaa, ao);
    }
    update();
}

void RhiWidget::setToneMapping(bool enabled) {
    m_tonemapEnabled = enabled;

    // 与后处理一致：色调映射走离屏路径，MSAA 必须先关闭
    if (enabled && sampleCount() > 1) {
        QRhiWidget::setSampleCount(1);
    }

    if (m_renderer) {
        m_renderer->setToneMapping(enabled);
    }
    update();
}

void RhiWidget::setExposure(float exposure) {
    m_exposure = qBound(0.05f, exposure, 8.0f);
    if (m_renderer) {
        m_renderer->setExposure(m_exposure);
    }
    update();
}

void RhiWidget::setAnimationClips(const QVector<AnimationClip>& clips) {
    m_animationClips = clips;
    m_animClip = clips.isEmpty() ? -1 : 0;
    m_animTime = 0.0f;
    m_animPlaying = false;
    if (m_animTimer) {
        m_animTimer->stop();
    }
}

QString RhiWidget::animationName(int index) const {
    if (index < 0 || index >= m_animationClips.size()) {
        return QString();
    }
    return m_animationClips[index].name;
}

float RhiWidget::animationDuration(int index) const {
    if (index < 0 || index >= m_animationClips.size()) {
        return 0.0f;
    }
    return m_animationClips[index].duration;
}

void RhiWidget::playAnimation(int index) {
    if (index < 0 || index >= m_animationClips.size()) {
        return;
    }
    if (index != m_animClip) {
        m_animClip = index;
        m_animTime = 0.0f;
    }
    m_animPlaying = true;
    m_animClock.restart();
    if (m_animTimer) {
        m_animTimer->start();
    }
    applyAnimationTime(m_animTime);
}

void RhiWidget::pauseAnimation() {
    m_animPlaying = false;
    if (m_animTimer) {
        m_animTimer->stop();
    }
}

void RhiWidget::stopAnimation() {
    m_animPlaying = false;
    if (m_animTimer) {
        m_animTimer->stop();
    }
    m_animTime = 0.0f;
    resetAnimationDeltas();
}

void RhiWidget::setAnimationTime(float seconds) {
    if (m_animClip < 0 || m_animClip >= m_animationClips.size()) {
        return;
    }
    const float duration = m_animationClips[m_animClip].duration;
    m_animTime = qBound(0.0f, seconds, qMax(duration, 0.0f));
    applyAnimationTime(m_animTime);
}

void RhiWidget::advanceAnimation() {
    if (!m_animPlaying || m_animClip < 0 ||
        m_animClip >= m_animationClips.size()) {
        return;
    }

    const float deltaSeconds = float(m_animClock.restart()) / 1000.0f;
    const float duration = m_animationClips[m_animClip].duration;
    m_animTime += deltaSeconds * m_animSpeed;
    if (duration > 1e-4f) {
        m_animTime = std::fmod(m_animTime, duration);
        if (m_animTime < 0.0f) {
            m_animTime += duration;
        }
    } else {
        m_animTime = 0.0f;
    }

    applyAnimationTime(m_animTime);
}

void RhiWidget::applyAnimationTime(float time) {
    if (m_animClip < 0 || m_animClip >= m_animationClips.size()) {
        return;
    }

    const AnimationClip& clip = m_animationClips[m_animClip];
    QHash<QString, const AnimationChannel*> channels;
    channels.reserve(clip.channels.size());
    for (const AnimationChannel& channel : clip.channels) {
        channels.insert(channel.nodeName, &channel);
    }

    bool changed = false;
    for (RhiMesh* mesh : m_meshes) {
        if (!mesh) {
            continue;
        }

        if (mesh->isSkinned()) {
            // 骨骼蒙皮：把动画通道转换为骨骼局部姿态
            QHash<QString, QMatrix4x4> poses;
            poses.reserve(channels.size());
            for (auto it = channels.constBegin(); it != channels.constEnd();
                 ++it) {
                poses.insert(it.key(), it.value()->sample(time));
            }
            mesh->applyBonePoses(poses);
            // GPU 蒙皮只需更新骨骼 UBO，无需重传顶点
            if (!mesh->gpuSkinEnabled()) {
                changed = true;
            }
            continue;
        }

        const CpuMesh& base = mesh->baseMesh();
        if (base.nodePath.isEmpty()) {
            continue;
        }

        QMatrix4x4 world;
        for (int i = 0; i < base.nodePath.size(); ++i) {
            const QMatrix4x4 rest =
                (i < base.nodeRestLocals.size()) ? base.nodeRestLocals[i]
                                                 : QMatrix4x4();
            auto it = channels.constFind(base.nodePath[i]);
            world *= (it != channels.constEnd()) ? it.value()->sample(time)
                                                 : rest;
        }

        mesh->setAnimationDelta(world * base.restWorld.inverted());
        changed = true;
    }

    if (changed && m_renderer) {
        m_renderer->resetMeshUploadFlag();
    }
    update();
}

void RhiWidget::resetAnimationDeltas() {
    bool changed = false;
    for (RhiMesh* mesh : m_meshes) {
        if (!mesh) {
            continue;
        }
        if (mesh->isSkinned()) {
            mesh->resetSkinPose();
            changed = true;
        } else if (!mesh->animationDelta().isIdentity()) {
            mesh->setAnimationDelta(QMatrix4x4());
            changed = true;
        }
    }
    if (changed && m_renderer) {
        m_renderer->resetMeshUploadFlag();
    }
    update();
}

void RhiWidget::reloadShaders() {
    if (m_renderer) {
        m_renderer->requestPipelineRebuild();
    }
    update();
}

void RhiWidget::applyShaderOverride(const QString& resourcePath,
                                    const QString& filePath) {
    m_shaderOverrides.insert(resourcePath, filePath);
    if (m_renderer) {
        m_renderer->setShaderOverride(resourcePath, filePath);
        m_renderer->requestPipelineRebuild();
    }
    update();
}

void RhiWidget::clearShaderOverride(const QString& resourcePath) {
    m_shaderOverrides.remove(resourcePath);
    if (m_renderer) {
        m_renderer->clearShaderOverride(resourcePath);
        m_renderer->requestPipelineRebuild();
    }
    update();
}

RhiWidget::ViewState RhiWidget::currentViewState() const {
    ViewState state;
    state.eye = m_camera.position();
    state.target = m_camera.target();
    state.up = m_camera.upDirection();
    return state;
}

bool RhiWidget::viewStateNear(const ViewState& a, const ViewState& b) const {
    const float epsilon = 1e-4f;
    return (a.eye - b.eye).lengthSquared() < epsilon &&
           (a.target - b.target).lengthSquared() < epsilon &&
           (a.up - b.up).lengthSquared() < epsilon;
}

void RhiWidget::recordViewState() {
    if (m_viewAnimating) {
        return;
    }

    const ViewState state = currentViewState();
    if (m_viewHistoryIndex >= 0 &&
        m_viewHistoryIndex < m_viewHistory.size() &&
        viewStateNear(m_viewHistory[m_viewHistoryIndex], state)) {
        return;
    }

    // 丢弃当前位置之后的前进记录
    while (m_viewHistory.size() > m_viewHistoryIndex + 1) {
        m_viewHistory.removeLast();
    }

    m_viewHistory.append(state);
    if (m_viewHistory.size() > 32) {
        m_viewHistory.removeFirst();
    }
    m_viewHistoryIndex = m_viewHistory.size() - 1;
    emit viewHistoryChanged();
}

void RhiWidget::goBack() {
    if (!canGoBack()) {
        return;
    }
    --m_viewHistoryIndex;
    animateToViewState(m_viewHistory[m_viewHistoryIndex]);
    emit viewHistoryChanged();
}

void RhiWidget::goForward() {
    if (!canGoForward()) {
        return;
    }
    ++m_viewHistoryIndex;
    animateToViewState(m_viewHistory[m_viewHistoryIndex]);
    emit viewHistoryChanged();
}

void RhiWidget::animateToViewState(const ViewState& state) {
    m_viewAnimFrom = currentViewState();
    m_viewAnimTo = state;
    m_viewAnimating = true;
    m_viewAnimClock.restart();
    if (m_viewAnimTimer) {
        m_viewAnimTimer->start();
    }
}

QVector3D RhiWidget::unproject(const QPoint& pos, float ndcZ) const {
    const QSize viewport = size();
    if (viewport.width() <= 0 || viewport.height() <= 0) {
        return QVector3D();
    }

    const float ndcX = 2.0f * float(pos.x()) / float(viewport.width()) - 1.0f;
    const float ndcY = 1.0f - 2.0f * float(pos.y()) / float(viewport.height());

    const QMatrix4x4 proj = m_camera.projectionMatrix();
    const QMatrix4x4 view = m_camera.viewMatrix();
    const QMatrix4x4 inv = (proj * view).inverted();

    QVector4D p = inv * QVector4D(ndcX, ndcY, ndcZ, 1.0f);
    if (qAbs(p.w()) < 1e-6f) {
        return QVector3D();
    }
    return p.toVector3D() / p.w();
}

int RhiWidget::pickMesh(const QPoint& pos) const {
    if (m_meshes.isEmpty()) {
        return -1;
    }

    const QVector3D nearPoint = unproject(pos, -1.0f);
    const QVector3D farPoint = unproject(pos, 1.0f);
    const QVector3D direction = (farPoint - nearPoint).normalized();
    if (direction.lengthSquared() < 1e-8f) {
        return -1;
    }

    int bestIndex = -1;
    float bestT = std::numeric_limits<float>::max();

    for (int meshIndex = 0; meshIndex < m_meshes.size(); ++meshIndex) {
        RhiMesh* mesh = m_meshes[meshIndex];
        if (!mesh || !mesh->isVisible()) {
            continue;
        }
        // GPU 蒙皮：拾取前按需回算一次 CPU 顶点
        if (mesh->isSkinned()) {
            mesh->syncCpuSkinFromBones();
        }
        const CpuMesh& cpu = mesh->cpuMesh();
        if (cpu.bbox.isEmpty()) {
            continue;
        }

        // BVH 加速：先粗略判断包围盒，再在树内做三角形精确求交
        const float t = mesh->intersectRay(nearPoint, direction, bestT);
        if (t < bestT) {
            bestT = t;
            bestIndex = meshIndex;
        }
    }

    return bestIndex;
}

QVector<int> RhiWidget::pickMeshesInRect(const QRect& rect) const {
    QVector<int> result;
    const QRect selRect = rect.normalized();
    if (selRect.width() < 2 || selRect.height() < 2) {
        return result;
    }
    if (m_meshes.isEmpty() || width() <= 0 || height() <= 0) {
        return result;
    }

    const QMatrix4x4 mvp = m_camera.projectionMatrix() * m_camera.viewMatrix();
    const float viewW = float(width());
    const float viewH = float(height());

    for (int i = 0; i < m_meshes.size(); ++i) {
        RhiMesh* mesh = m_meshes[i];
        if (!mesh || !mesh->isVisible()) {
            continue;
        }
        if (mesh->isSkinned()) {
            mesh->syncCpuSkinFromBones();
        }
        const CpuMesh& cpu = mesh->cpuMesh();
        if (cpu.bbox.isEmpty()) {
            continue;
        }

        const QMatrix4x4 transform = mesh->transform();
        const QVector3D mn = cpu.bbox.min();
        const QVector3D mx = cpu.bbox.max();

        QRectF projected;
        bool hasPoint = false;
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D local((corner & 1) ? mx.x() : mn.x(),
                                  (corner & 2) ? mx.y() : mn.y(),
                                  (corner & 4) ? mx.z() : mn.z());
            const QVector4D clip =
                mvp * QVector4D(transform.map(local), 1.0f);
            if (clip.w() <= 1e-5f) {
                continue;
            }
            const float ndcX = clip.x() / clip.w();
            const float ndcY = clip.y() / clip.w();
            const float sx = (ndcX * 0.5f + 0.5f) * viewW;
            const float sy = (1.0f - (ndcY * 0.5f + 0.5f)) * viewH;
            const QRectF point(sx - 0.5f, sy - 0.5f, 1.0f, 1.0f);
            projected = hasPoint ? projected.united(point) : point;
            hasPoint = true;
        }

        if (hasPoint && projected.intersects(QRectF(selRect))) {
            result.append(i);
        }
    }
    return result;
}

void RhiWidget::applyClickSelection(int index, Qt::KeyboardModifiers modifiers) {
    const bool ctrl = modifiers.testFlag(Qt::ControlModifier);
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);

    if (shift && index >= 0) {
        int anchor = m_selectionAnchor;
        if (anchor < 0 || anchor >= m_meshes.size()) {
            anchor = selectedMesh();
        }
        if (anchor < 0) {
            anchor = index;
        }
        const int lo = qMin(anchor, index);
        const int hi = qMax(anchor, index);
        if (ctrl) {
            QVector<int> selection = m_selectedMeshes;
            for (int i = lo; i <= hi; ++i) {
                if (!selection.contains(i)) {
                    selection.append(i);
                }
            }
            setSelectionInternal(selection);
        } else {
            QVector<int> range;
            for (int i = lo; i <= hi; ++i) {
                range.append(i);
            }
            setSelectionInternal(range);
        }
        return;
    }

    if (ctrl) {
        if (index >= 0) {
            toggleMeshSelection(index);
        }
        return;
    }

    selectMesh(index);
}

void RhiWidget::updateRubberBand() {
    if (!m_rubberBand) {
        return;
    }
    const QRect band = QRect(m_pressPos, m_lastMousePos).normalized();
    if (!m_boxSelecting || band.width() < 2 || band.height() < 2) {
        m_rubberBand->hide();
        return;
    }
    m_rubberBand->setGeometry(band);
    m_rubberBand->show();
    m_rubberBand->raise();
}

void RhiWidget::mousePressEvent(QMouseEvent* e) {
    m_lastMousePos = e->pos();
    m_pressPos = e->pos();
    m_dragged = false;
    m_activeButton = e->button();
    m_boxSelecting = false;

    // 测量/标注模式优先消费左键点击
    if (e->button() == Qt::LeftButton && m_measureMode > 0) {
        QElapsedTimer pickClock;
        pickClock.start();
        QVector3D point;
        if (pickWorldPoint(e->pos(), &point)) {
            if (m_measureMode == 3) {
                emit annotationPicked(point);
                setMeasureMode(0);
            } else {
                addMeasurePoint(point);
            }
        }
        recordDiagnosticEvent("Picking", "Measure point",
                              float(pickClock.nsecsElapsed()) / 1.0e6f);
        m_activeButton = Qt::NoButton;
        return;
    }

    // gizmo 优先于框选/拾取
    if (e->button() == Qt::LeftButton && m_toolMode == ToolMode::Select) {
        const int hit = gizmoHitTest(e->pos());
        if (hit >= 0) {
            beginGizmoDrag(hit, e->pos(),
                           e->modifiers().testFlag(Qt::AltModifier));
            return;
        }
    }

    m_boxSelecting =
        (e->button() == Qt::LeftButton && m_toolMode == ToolMode::Select);
    if (m_boxSelecting) {
        if (m_rubberBand) {
            m_rubberBand->hide();
        }
    } else if (e->button() == Qt::LeftButton) {
        m_camera.beginRotate(e->pos());
    }
}

void RhiWidget::mouseMoveEvent(QMouseEvent* e) {
    if ((e->pos() - m_pressPos).manhattanLength() > 3) {
        m_dragged = true;
    }

    if (m_gizmoDragging) {
        updateGizmoDrag(e->pos(), e->modifiers());
        m_lastMousePos = e->pos();
        return;
    }

    if (m_toolMode == ToolMode::Select && m_activeButton == Qt::NoButton) {
        const int hover = gizmoHitTest(e->pos());
        if (hover != m_gizmoHoverAxis) {
            m_gizmoHoverAxis = hover;
            if (m_gizmoOverlay) {
                m_gizmoOverlay->update();
            }
        }
    }

    if (m_boxSelecting && m_activeButton == Qt::LeftButton) {
        m_lastMousePos = e->pos();
        updateRubberBand();
        update();
        return;
    }

    const QPoint delta = e->pos() - m_lastMousePos;

    if (m_activeButton == Qt::LeftButton) {
        switch (m_toolMode) {
            case ToolMode::Pan:
                m_camera.pan(delta);
                break;
            case ToolMode::Zoom:
                m_camera.zoom(-float(delta.y()) * 0.01f);
                break;
            case ToolMode::Rotate:
            case ToolMode::Select:
            default:
                m_camera.rotate(m_lastMousePos, e->pos(), size());
                break;
        }
    } else if (m_activeButton == Qt::MiddleButton ||
               m_activeButton == Qt::RightButton) {
        m_camera.pan(delta);
    }

    m_lastMousePos = e->pos();
    update();
}

void RhiWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && m_gizmoDragging) {
        endGizmoDrag();
        m_activeButton = Qt::NoButton;
        m_dragged = false;
        return;
    }

    if (e->button() == Qt::LeftButton && m_boxSelecting) {
        m_boxSelecting = false;
        if (m_rubberBand) {
            m_rubberBand->hide();
        }

        const QRect band = QRect(m_pressPos, e->pos()).normalized();
        if (m_dragged && band.width() > 3 && band.height() > 3) {
            QElapsedTimer pickClock;
            pickClock.start();
            const QVector<int> hits = pickMeshesInRect(band);
            recordDiagnosticEvent(
                "Picking",
                QString("Box select: %1 hit(s)").arg(hits.size()),
                float(pickClock.nsecsElapsed()) / 1.0e6f);
            if (e->modifiers().testFlag(Qt::ControlModifier) ||
                e->modifiers().testFlag(Qt::ShiftModifier)) {
                QVector<int> selection = m_selectedMeshes;
                for (int index : hits) {
                    if (!selection.contains(index)) {
                        selection.append(index);
                    }
                }
                setSelectionInternal(selection);
            } else {
                m_selectionAnchor = hits.isEmpty() ? -1 : hits.first();
                setSelectionInternal(hits);
            }
        } else if (m_renderer) {
            QElapsedTimer pickClock;
            pickClock.start();
            const int picked = pickMesh(e->pos());
            applyClickSelection(picked, e->modifiers());
            recordDiagnosticEvent(
                "Picking", QString("Click pick: %1").arg(picked),
                float(pickClock.nsecsElapsed()) / 1.0e6f);
        }
        m_activeButton = Qt::NoButton;
        m_dragged = false;
        return;
    }

    if (e->button() == Qt::LeftButton && !m_dragged && m_renderer &&
        m_renderMode == static_cast<int>(RenderMode::Selection)) {
        QElapsedTimer pickClock;
        pickClock.start();
        const int picked = pickMesh(e->pos());
        applyClickSelection(picked, e->modifiers());
        recordDiagnosticEvent(
            "Picking", QString("Click pick: %1").arg(picked),
            float(pickClock.nsecsElapsed()) / 1.0e6f);
    }
    if (m_dragged) {
        recordViewState();
    }
    m_activeButton = Qt::NoButton;
    m_dragged = false;
}

void RhiWidget::wheelEvent(QWheelEvent* e) {
    m_camera.zoom(e->angleDelta().y() / 120.0f);
    if (m_viewRecordTimer) {
        m_viewRecordTimer->start();
    }
    update();
}

/// @brief 抓取当前画面并合成测量/标注叠加层（不做文件写入）
QImage RhiWidget::grabScreenshot() {
    return composeOverlay(grabFramebuffer());
}

void RhiWidget::saveScreenshot(const QString& filePath) {
    const QImage image = grabScreenshot();
    if (image.isNull()) {
        qWarning() << "Failed to grab framebuffer";
        return;
    }
    if (!image.save(filePath)) {
        qWarning() << "Failed to save screenshot to" << filePath;
    }
}

bool RhiWidget::saveScreenshotEx(const QString& filePath, const QString& format,
                                 int quality) {
    const QImage image = grabScreenshot();
    if (image.isNull()) {
        qWarning() << "Failed to grab framebuffer";
        return false;
    }

    bool success = false;
    if (format.compare("jpg", Qt::CaseInsensitive) == 0 ||
        format.compare("jpeg", Qt::CaseInsensitive) == 0) {
        success = image.save(filePath, "JPEG", quality);
    } else {
        const QByteArray fmt = format.toUpper().toLatin1();
        success = image.save(filePath, fmt.constData(), quality);
    }

    if (!success) {
        qWarning() << "Failed to save screenshot to" << filePath;
    }
    return success;
}

bool RhiWidget::saveScreenshotScaled(const QString& filePath, int width, int height) {
    const QImage image = grabFramebuffer();
    if (image.isNull()) {
        qWarning() << "Failed to grab framebuffer";
        return false;
    }

    const QImage scaled = image.scaled(qMax(1, width), qMax(1, height),
                                       Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return composeOverlay(scaled).save(filePath);
}

QString RhiWidget::getModelStatistics() const {
    if (m_meshes.isEmpty()) {
        return "No model loaded";
    }

    quint64 totalVertices = 0;
    quint64 totalIndices = 0;
    for (const RhiMesh* mesh : m_meshes) {
        if (mesh) {
            totalVertices += mesh->vertexCount();
            totalIndices += mesh->indexCount();
        }
    }

    const QVector3D minPt = m_sceneBbox.min();
    const QVector3D maxPt = m_sceneBbox.max();
    const QVector3D sizePt = m_sceneBbox.size();

    QString stats = QString(
        "Model Statistics:\n"
        "Source: %1\n"
        "Meshes: %2\n"
        "Vertices: %3\n"
        "Triangles: %4\n"
        "Bounding Box:\n"
        "  Min: (%5, %6, %7)\n"
        "  Max: (%8, %9, %10)\n"
        "  Size: (%11, %12, %13)\n"
        "\n"
        "Material:\n"
        "  Ambient: (%14, %15, %16)\n"
        "  Diffuse: (%17, %18, %19)\n"
        "  Specular: (%20, %21, %22)\n"
        "  Shininess: %23\n"
        "  Metallic: %24\n"
        "  Roughness: %25\n"
        "\n"
        "Light:\n"
        "  Position: (%26, %27, %28)\n"
        "  Color: (%29, %30, %31)")
        .arg(m_sourceLabel)
        .arg(m_meshes.size())
        .arg(totalVertices)
        .arg(totalIndices / 3)
        .arg(minPt.x(), 0, 'f', 2).arg(minPt.y(), 0, 'f', 2).arg(minPt.z(), 0, 'f', 2)
        .arg(maxPt.x(), 0, 'f', 2).arg(maxPt.y(), 0, 'f', 2).arg(maxPt.z(), 0, 'f', 2)
        .arg(sizePt.x(), 0, 'f', 2).arg(sizePt.y(), 0, 'f', 2).arg(sizePt.z(), 0, 'f', 2)
        .arg(m_material.ambient.x(), 0, 'f', 2)
        .arg(m_material.ambient.y(), 0, 'f', 2)
        .arg(m_material.ambient.z(), 0, 'f', 2)
        .arg(m_material.diffuse.x(), 0, 'f', 2)
        .arg(m_material.diffuse.y(), 0, 'f', 2)
        .arg(m_material.diffuse.z(), 0, 'f', 2)
        .arg(m_material.specular.x(), 0, 'f', 2)
        .arg(m_material.specular.y(), 0, 'f', 2)
        .arg(m_material.specular.z(), 0, 'f', 2)
        .arg(m_material.shininess, 0, 'f', 1)
        .arg(m_material.metallic, 0, 'f', 2)
        .arg(m_material.roughness, 0, 'f', 2)
        .arg(m_light.position.x(), 0, 'f', 2)
        .arg(m_light.position.y(), 0, 'f', 2)
        .arg(m_light.position.z(), 0, 'f', 2)
        .arg(m_light.color.x(), 0, 'f', 2)
        .arg(m_light.color.y(), 0, 'f', 2)
        .arg(m_light.color.z(), 0, 'f', 2);

    return stats;
}
