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

#include "MobileViewerBridge.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPixmapCache>
#include <QSettings>
#include <QStandardPaths>
#include <QtConcurrent/QtConcurrentRun>
#include <limits>

#include "../core/Log.h"
#include "../core/ParametricSurface.h"
#include "../loader/ModelExporter.h"
#include "../loader/ModelLoader.h"
#include "../renderer/RhiMesh.h"
#include "MobileShare.h"

namespace {

/// @brief 统计三角形总数（供 modelLoaded 信号）
int totalTriangles(const QVector<CpuMesh>& meshes) {
  int tris = 0;
  for (const CpuMesh& mesh : meshes) {
    tris += mesh.indices.size() / 3;
  }
  return tris;
}

bool isDirectoryWritable(const QString& dir) {
  if (dir.isEmpty() || !QDir().mkpath(dir)) {
    return false;
  }
  const QString probePath =
      dir + QStringLiteral("/.mv_write_probe_%1")
                .arg(QDateTime::currentMSecsSinceEpoch());
  QFile probe(probePath);
  if (!probe.open(QIODevice::WriteOnly)) {
    return false;
  }
  probe.close();
  probe.remove();
  return true;
}

QString resolveOutputPath(const QString& subdirName, const QString& fileName,
                          QStandardPaths::StandardLocation publicLocation) {
  const QString appPrivateDir =
      QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) +
      QLatin1Char('/') + subdirName;
  const QString publicDir = QStandardPaths::writableLocation(publicLocation);
#if defined(Q_OS_ANDROID)
  // Android 10-17 分区存储下直接写公共目录常因权限失败；
  // 优先写应用私有目录，对外分享经 MobileShare 写入 MediaStore。
  const QStringList candidates = {appPrivateDir, publicDir};
#else
  const QStringList candidates = {publicDir, appPrivateDir};
#endif
  for (const QString& dir : candidates) {
    if (isDirectoryWritable(dir)) {
      return dir + QLatin1Char('/') + fileName;
    }
  }
  return QString();
}

QString resolveScreenshotPath() {
  const QString stamp =
      QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
  const QString fileName = QStringLiteral("modelviewer_%1.png").arg(stamp);
  return resolveOutputPath(QStringLiteral("Pictures"), fileName,
                           QStandardPaths::PicturesLocation);
}

/// @brief 读取系统总物理内存（MB），失败返回 0
int detectDeviceTotalRamMB() {
  QFile meminfo(QStringLiteral("/proc/meminfo"));
  if (!meminfo.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return 0;
  }
  // /proc/meminfo 为虚拟文件，size() 恒为 0，不能依赖 atEnd()
  const QList<QByteArray> lines = meminfo.readAll().split('\n');
  for (const QByteArray& line : lines) {
    if (line.startsWith("MemTotal:")) {
      const QList<QByteArray> parts = line.simplified().split(' ');
      if (parts.size() >= 2) {
        bool ok = false;
        const qint64 kb = parts[1].toLongLong(&ok);
        if (ok && kb > 0) {
          return int(kb / 1024);
        }
      }
      break;
    }
  }
  return 0;
}

/// @brief 贴图按最长边限制缩放（不放大）
QImage downscaleTexture(const QImage& image, int maxDimension) {
  if (image.isNull() || maxDimension <= 0) {
    return image;
  }
  if (image.width() <= maxDimension && image.height() <= maxDimension) {
    return image;
  }
  return image.scaled(maxDimension, maxDimension, Qt::KeepAspectRatio,
                      Qt::SmoothTransformation);
}

/// @brief 估算按 maxDimension 缩放后的贴图字节数（RGBA8）
qint64 projectedTextureBytes(const QVector<CpuMesh>& meshes, int maxDimension) {
  qint64 bytes = 0;
  auto addImage = [&bytes, maxDimension](const QImage& image) {
    if (image.isNull()) {
      return;
    }
    qint64 w = image.width();
    qint64 h = image.height();
    if (w > maxDimension || h > maxDimension) {
      const qreal scale = qreal(maxDimension) / qMax(w, h);
      w = qMax<qint64>(1, qint64(w * scale));
      h = qMax<qint64>(1, qint64(h * scale));
    }
    bytes += w * h * 4;
  };
  for (const CpuMesh& mesh : meshes) {
    addImage(mesh.diffuseTexture);
    addImage(mesh.normalTexture);
    addImage(mesh.metallicRoughnessTexture);
  }
  return bytes;
}

/// @brief 导出文件路径：Android 优先应用私有目录，桌面优先公共 Documents
QString resolveExportPath(const QString& prefix, const QString& suffix) {
  const QString stamp =
      QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
  const QString fileName =
      QStringLiteral("%1_%2.%3").arg(prefix, stamp, suffix);
  return resolveOutputPath(QStringLiteral("Documents"), fileName,
                           QStandardPaths::DocumentsLocation);
}

}  // namespace

MobileViewerBridge::MobileViewerBridge(QObject* parent) : QObject(parent) {
  // ── 动画推进定时器（仅播放时运行；空闲时场景不重绘 = 省电）────
  m_animTimer = new QTimer(this);
  m_animTimer->setInterval(16);  // ~60fps；低端机可调 33（30fps）
  connect(m_animTimer, &QTimer::timeout, this,
          &MobileViewerBridge::advanceAnimation);

  // ── 后台暂停：应用失活时停渲染（对应扩展文档 §7.4，实现方式为
  //    暂停动画定时器 + 渲染线程 render() 早退）
  connect(qGuiApp, &QGuiApplication::applicationStateChanged, this,
          &MobileViewerBridge::onApplicationStateChanged);

  // ── 设置持久化：变更后 250ms 合并写入，退出时强制落盘 ──────────
  m_settingsTimer = new QTimer(this);
  m_settingsTimer->setSingleShot(true);
  m_settingsTimer->setInterval(250);
  connect(m_settingsTimer, &QTimer::timeout, this,
          &MobileViewerBridge::saveSettingsNow);
  loadSettings();
}

MobileViewerBridge::~MobileViewerBridge() {
  saveSettingsNow();
  stopAnimationInternal();
  // 与桌面 ~RhiWidget 相同的释放序列（进程退出路径）
  for (RhiMesh* mesh : m_meshes) {
    if (mesh) {
      mesh->setBufferPool(nullptr);
      mesh->releaseGpu();
    }
  }
  qDeleteAll(m_meshes);
  qDeleteAll(m_retired);
  m_meshes.clear();
  m_retired.clear();
}

void MobileViewerBridge::loadSettings() {
  QSettings settings;
  m_renderMode = qBound(0, settings.value("mobile/renderMode", 0).toInt(), 11);
  m_displayStyle =
      qBound(0, settings.value("mobile/displayStyle", 0).toInt(), 3);
  m_multiView = settings.value("mobile/multiView", false).toBool();
  m_axisVisible = settings.value("mobile/axis", false).toBool();
  m_gridVisible = settings.value("mobile/grid", false).toBool();
  m_cullEnabled = settings.value("mobile/culling", true).toBool();
  m_lodEnabled = settings.value("mobile/lod", true).toBool();
  m_normalLength =
      float(settings.value("mobile/normalLength", 0.15).toDouble());
  m_clipPlane = QVector4D(
      float(settings.value("mobile/clipX", -1.0).toDouble()),
      float(settings.value("mobile/clipY", 0.0).toDouble()),
      float(settings.value("mobile/clipZ", 0.0).toDouble()),
      float(settings.value("mobile/clipW", 0.0).toDouble()));
  m_bgTopColor = QVector3D(
      float(settings.value("mobile/bgTopR", 0.2).toDouble()),
      float(settings.value("mobile/bgTopG", 0.2).toDouble()),
      float(settings.value("mobile/bgTopB", 0.3).toDouble()));
  m_bgBotColor = QVector3D(
      float(settings.value("mobile/bgBotR", 0.1).toDouble()),
      float(settings.value("mobile/bgBotG", 0.1).toDouble()),
      float(settings.value("mobile/bgBotB", 0.15).toDouble()));
  m_fxaa = settings.value("mobile/fxaa", false).toBool();
  m_ao = settings.value("mobile/ao", false).toBool();
  m_tonemap = settings.value("mobile/tonemap", false).toBool();
  m_exposure = float(settings.value("mobile/exposure", 0.45).toDouble());
  m_bloom = settings.value("mobile/bloom", false).toBool();
  m_vignette = settings.value("mobile/vignette", false).toBool();
  m_outline = settings.value("mobile/outline", false).toBool();
  m_material.diffuse = QVector3D(
      float(settings.value("mobile/matR", 0.8).toDouble()),
      float(settings.value("mobile/matG", 0.8).toDouble()),
      float(settings.value("mobile/matB", 0.8).toDouble()));
  m_material.metallic =
      float(settings.value("mobile/metallic", 0.0).toDouble());
  m_material.roughness =
      float(settings.value("mobile/roughness", 0.5).toDouble());
  m_material.opacity = float(settings.value("mobile/opacity", 1.0).toDouble());
  m_light.intensity =
      float(settings.value("mobile/lightIntensity", 1.0).toDouble());
  m_deviceTotalRamMB = detectDeviceTotalRamMB();
  int defaultTexQuality = 1;
  if (m_deviceTotalRamMB > 0 && m_deviceTotalRamMB <= 4096) {
    m_textureBudgetBytes = 40LL * 1024 * 1024;
    defaultTexQuality = 2;  // 512px
  } else if (m_deviceTotalRamMB > 0 && m_deviceTotalRamMB <= 8192) {
    m_textureBudgetBytes = 64LL * 1024 * 1024;
    defaultTexQuality = 1;  // 1024px
  } else {
    m_textureBudgetBytes = 96LL * 1024 * 1024;
    defaultTexQuality = 1;
  }
  m_textureQuality = qBound(
      0, settings.value("mobile/textureQuality", defaultTexQuality).toInt(), 2);
  qInfo().noquote() << QStringLiteral(
                           "Device RAM: %1 MB, texture budget: %2 MB, quality: %3")
                           .arg(m_deviceTotalRamMB)
                           .arg(m_textureBudgetBytes / (1024 * 1024))
                           .arg(m_textureQuality);
  const bool ortho = settings.value("mobile/orthographic", false).toBool();
  if (ortho) {
    m_camera.setProjectionType(ProjectionType::Orthographic);
  }
}

void MobileViewerBridge::scheduleSaveSettings() {
  if (m_settingsTimer) {
    m_settingsTimer->start();
  }
}

void MobileViewerBridge::saveSettingsNow() {
  QSettings settings;
  settings.setValue("mobile/renderMode", m_renderMode);
  settings.setValue("mobile/displayStyle", m_displayStyle);
  settings.setValue("mobile/multiView", m_multiView);
  settings.setValue("mobile/axis", m_axisVisible);
  settings.setValue("mobile/grid", m_gridVisible);
  settings.setValue("mobile/culling", m_cullEnabled);
  settings.setValue("mobile/lod", m_lodEnabled);
  settings.setValue("mobile/normalLength", double(m_normalLength));
  settings.setValue("mobile/clipX", double(m_clipPlane.x()));
  settings.setValue("mobile/clipY", double(m_clipPlane.y()));
  settings.setValue("mobile/clipZ", double(m_clipPlane.z()));
  settings.setValue("mobile/clipW", double(m_clipPlane.w()));
  settings.setValue("mobile/bgTopR", double(m_bgTopColor.x()));
  settings.setValue("mobile/bgTopG", double(m_bgTopColor.y()));
  settings.setValue("mobile/bgTopB", double(m_bgTopColor.z()));
  settings.setValue("mobile/bgBotR", double(m_bgBotColor.x()));
  settings.setValue("mobile/bgBotG", double(m_bgBotColor.y()));
  settings.setValue("mobile/bgBotB", double(m_bgBotColor.z()));
  settings.setValue("mobile/fxaa", m_fxaa);
  settings.setValue("mobile/ao", m_ao);
  settings.setValue("mobile/tonemap", m_tonemap);
  settings.setValue("mobile/exposure", double(m_exposure));
  settings.setValue("mobile/bloom", m_bloom);
  settings.setValue("mobile/vignette", m_vignette);
  settings.setValue("mobile/outline", m_outline);
  settings.setValue("mobile/matR", double(m_material.diffuse.x()));
  settings.setValue("mobile/matG", double(m_material.diffuse.y()));
  settings.setValue("mobile/matB", double(m_material.diffuse.z()));
  settings.setValue("mobile/metallic", double(m_material.metallic));
  settings.setValue("mobile/roughness", double(m_material.roughness));
  settings.setValue("mobile/opacity", double(m_material.opacity));
  settings.setValue("mobile/lightIntensity", double(m_light.intensity));
  settings.setValue("mobile/textureQuality", m_textureQuality);
  settings.setValue("mobile/orthographic", orthographic());
  settings.sync();
}

// ── 模型加载 ───────────────────────────────────────────────────────

void MobileViewerBridge::loadModel(const QString& path) {
  if (m_loading || path.isEmpty()) {
    return;
  }
  if (!QFile::exists(path)) {
    emit loadError(QStringLiteral("文件不存在: %1").arg(path));
    return;
  }

  m_loading = true;
  emit loadingChanged();
  emit loadStarted();
  emit loadProgress(0.05);

  // Android 上大模型加载在后台线程，避免阻塞 UI（BusyIndicator）
  auto* watcher = new QFutureWatcher<ModelAsset>(this);
  connect(watcher, &QFutureWatcher<ModelAsset>::finished, this,
          [this, watcher, path]() {
            watcher->deleteLater();
            const ModelAsset asset = watcher->result();

            m_loading = false;
            emit loadingChanged();

            if (asset.meshes.isEmpty()) {
              const QString reason =
                  asset.errorMessage.isEmpty()
                      ? QStringLiteral("无法加载模型: %1").arg(path)
                      : asset.errorMessage;
              qCritical().noquote() << reason;
              emit loadError(reason);
              return;
            }
            emit loadProgress(0.9);
            setMeshesInternal(asset.meshes, path, asset.animations);
            emit loadProgress(1.0);
          });
  watcher->setFuture(QtConcurrent::run(
      [](const QString& file) {
        ModelLoader loader;
        return loader.loadCPU(file);
      },
      path));
}

void MobileViewerBridge::createSurface(int type) {
  CpuMesh mesh;
  switch (type) {
    case 0: mesh = ParametricSurface::plane();  break;
    case 1: mesh = ParametricSurface::sphere(); break;
    case 2: mesh = ParametricSurface::torus();  break;
    case 3: mesh = ParametricSurface::cylinder(); break;
    case 4: mesh = ParametricSurface::cone();   break;
    default: return;
  }
  QVector<CpuMesh> meshes;
  meshes.append(mesh);
  static const QStringList kSurfaceNames = {
      QStringLiteral("平面"), QStringLiteral("球体"),
      QStringLiteral("圆环"), QStringLiteral("圆柱"),
      QStringLiteral("圆锥")};
  const QString label =
      QStringLiteral("曲面/") + kSurfaceNames.value(type);
  emit loadStarted();
  setMeshesInternal(meshes, label, {});
}

void MobileViewerBridge::setMeshesInternal(QVector<CpuMesh> meshes,
                                            const QString& label,
                                            QVector<AnimationClip> animations) {
  // 旧网格交给渲染线程在下一次 synchronize 释放 GPU 资源后删除
  m_retired += m_meshes;
  m_meshes.clear();

  stopAnimationInternal();
  m_animationClips = animations;
  resetAnimationDeltas();
  emit animationChanged();

  // ── 贴图预算：按设备总内存上限逐级缩小最长边 ──────────────────
  int maxDimension = m_textureQuality == 0 ? 2048
                     : (m_textureQuality == 1 ? 1024 : 512);
  const qint64 kTextureBudget = m_textureBudgetBytes;
  while (maxDimension > 256 &&
         projectedTextureBytes(meshes, maxDimension) > kTextureBudget) {
    maxDimension /= 2;
  }
  int textureCount = 0;
  for (CpuMesh& mesh : meshes) {
    auto shrink = [maxDimension, &textureCount](QImage& image) {
      if (image.isNull()) {
        return;
      }
      ++textureCount;
      image = downscaleTexture(image, maxDimension);
    };
    shrink(mesh.diffuseTexture);
    shrink(mesh.normalTexture);
    shrink(mesh.metallicRoughnessTexture);
  }
  qint64 textureBytes = 0;
  for (const CpuMesh& mesh : meshes) {
    for (const QImage* image : {&mesh.diffuseTexture, &mesh.normalTexture,
                                &mesh.metallicRoughnessTexture}) {
      if (!image->isNull()) {
        textureBytes += qint64(image->width()) * image->height() * 4;
      }
    }
  }
  m_textureBudgetText =
      QStringLiteral("%1 张 / %2 MB / 最长边 %3px")
          .arg(textureCount)
          .arg(double(textureBytes) / (1024.0 * 1024.0), 0, 'f', 1)
          .arg(maxDimension);
  emit textureBudgetChanged();
  qInfo().noquote() << "Mobile texture budget:" << m_textureBudgetText;

  m_sceneBbox = BoundingBox();
  m_selectedMesh = -1;
  m_meshTransforms.clear();

  int index = 0;
  for (const CpuMesh& cpuMesh : meshes) {
    auto* mesh = new RhiMesh(nullptr, cpuMesh);  // 仅 CPU 数据，线程安全
    mesh->setName(cpuMesh.name.isEmpty()
                      ? QString("Mesh %1").arg(index)
                      : cpuMesh.name);
    ++index;
    m_meshes.append(mesh);
    m_meshTransforms.append(QMatrix4x4());
    m_sceneBbox.expand(cpuMesh.bbox);
    if (!cpuMesh.diffuseTexture.isNull() && m_pendingDiffuse.isNull()) {
      m_pendingDiffuse = cpuMesh.diffuseTexture;
    }
  }

  QFileInfo info(label);
  m_modelLabel = info.isFile() ? info.fileName() : label;
  emit modelLabelChanged();

  m_camera.fitToView(m_sceneBbox);
  m_normalLength = qMax(m_sceneBbox.radius() * 0.15f, 0.05f);
  m_clipPlane = QVector4D(-1.0f, 0.0f, 0.0f, 0.0f);

  m_uploadResetRequested = true;
  emit meshesChanged();
  emit modelLoaded(m_modelLabel, m_meshes.size(),
                   totalTriangles(meshes));
  requestFrame();
}

// ── 渲染参数 ───────────────────────────────────────────────────────

void MobileViewerBridge::setRenderMode(int mode) {
  if (mode < 0 || mode > 11 || mode == m_renderMode) {
    return;
  }
  m_renderMode = mode;
  scheduleSaveSettings();
  emit renderModeChanged(mode);
  requestFrame();
}

void MobileViewerBridge::setDisplayStyle(int style) {
  if (style < 0 || style > 3 || style == m_displayStyle) {
    return;
  }
  m_displayStyle = style;
  scheduleSaveSettings();
  emit displayStyleChanged(style);
  requestFrame();
}

void MobileViewerBridge::setMultiView(bool enabled) {
  m_multiView = enabled;
  scheduleSaveSettings();
  requestFrame();
}

void MobileViewerBridge::setOrthographic(bool ortho) {
  m_camera.setProjectionType(ortho ? ProjectionType::Orthographic
                                   : ProjectionType::Perspective);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

// ── 视图控制 ───────────────────────────────────────────────────────

void MobileViewerBridge::resetView() {
  m_camera.reset();
  m_camera.fitToView(m_sceneBbox);
  requestFrame();
}

void MobileViewerBridge::fitView() {
  if (!m_sceneBbox.isEmpty()) {
    m_camera.fitToView(m_sceneBbox);
    requestFrame();
  }
}

void MobileViewerBridge::applyViewPreset(int preset) {
  if (preset < 0 || preset > 8) {
    return;
  }
  m_camera.setViewPreset(preset, m_sceneBbox);
  requestFrame();
}

// ── 手势（语义对齐桌面 RhiWidget 的鼠标处理）────────────────────────

void MobileViewerBridge::beginRotateGesture(qreal x, qreal y) {
  m_lastRotatePoint = QPoint(int(x), int(y));
  m_camera.beginRotate(m_lastRotatePoint);
  m_rotating = true;
}

void MobileViewerBridge::rotateAt(qreal x, qreal y, qreal viewportW,
                                  qreal viewportH) {
  if (!m_rotating || viewportW <= 0 || viewportH <= 0) {
    return;
  }
  // 注意：必须用花括号初始化，圆括号会被解析成函数声明
  const QPoint current{int(x), int(y)};
  m_camera.rotate(m_lastRotatePoint, current,
                  QSize(int(viewportW), int(viewportH)));
  m_lastRotatePoint = current;
  requestFrame();
}

void MobileViewerBridge::rotateBy(qreal dx, qreal dy, qreal viewportW,
                                  qreal viewportH) {
  if (viewportW <= 0 || viewportH <= 0) {
    return;
  }
  m_camera.rotate(QPoint(0, 0), QPoint(int(dx), int(dy)),
                  QSize(int(viewportW), int(viewportH)));
  requestFrame();
}

void MobileViewerBridge::rollCamera(qreal degrees) {
  m_camera.rollDegrees(float(degrees));
  requestFrame();
}

void MobileViewerBridge::panGesture(qreal dx, qreal dy) {
  m_camera.pan(QPoint(int(dx), int(dy)));
  requestFrame();
}

void MobileViewerBridge::zoomGesture(qreal scaleDelta) {
  m_camera.zoom(float(scaleDelta));
  requestFrame();
}

// ── 拾取（逻辑移植自 RhiWidget::pickMesh / unproject）──────────────

QVector3D MobileViewerBridge::unproject(const QPoint& pos, float ndcZ,
                                        qreal viewportW,
                                        qreal viewportH) const {
  if (viewportW <= 0 || viewportH <= 0) {
    return QVector3D();
  }
  const float ndcX = 2.0f * float(pos.x()) / float(viewportW) - 1.0f;
  const float ndcY = 1.0f - 2.0f * float(pos.y()) / float(viewportH);

  const QMatrix4x4 proj = m_camera.projectionMatrix();
  const QMatrix4x4 view = m_camera.viewMatrix();
  const QMatrix4x4 inv = (proj * view).inverted();

  QVector4D p = inv * QVector4D(ndcX, ndcY, ndcZ, 1.0f);
  if (qAbs(p.w()) < 1e-6f) {
    return QVector3D();
  }
  return p.toVector3D() / p.w();
}

int MobileViewerBridge::pickMesh(const QPoint& pos, qreal viewportW,
                                 qreal viewportH) const {
  if (m_meshes.isEmpty()) {
    return -1;
  }

  const QVector3D nearPoint = unproject(pos, -1.0f, viewportW, viewportH);
  const QVector3D farPoint = unproject(pos, 1.0f, viewportW, viewportH);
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

    // BVH 加速的最近命中查询（结构与桌面端共用）
    const float t = mesh->intersectRay(nearPoint, direction, bestT);
    if (t < bestT) {
      bestT = t;
      bestIndex = meshIndex;
    }
  }

  return bestIndex;
}

void MobileViewerBridge::pickObject(qreal x, qreal y, qreal viewportW,
                                    qreal viewportH) {
  // 拾取依赖投影矩阵，先按当前视口刷新宽高比
  if (viewportW > 0 && viewportH > 0) {
    m_camera.setAspectRatio(float(viewportW / viewportH));
  }
  const int index = pickMesh(QPoint(int(x), int(y)), viewportW, viewportH);
  selectMesh(index);
}

void MobileViewerBridge::selectMesh(int index) {
  if (index < 0 || index >= m_meshes.size()) {
    index = -1;
  }
  if (index == m_selectedMesh) {
    return;
  }
  m_selectedMesh = index;
  emit selectionChanged(index);
  emit selectionUpdated();
  emit selectedTranslationChanged();
  requestFrame();
}

bool MobileViewerBridge::meshVisible(int index) const {
  return index >= 0 && index < m_meshes.size() && m_meshes[index] &&
         m_meshes[index]->isVisible();
}

void MobileViewerBridge::setMeshVisible(int index, bool visible) {
  if (index < 0 || index >= m_meshes.size() || !m_meshes[index]) {
    return;
  }
  m_meshes[index]->setVisible(visible);
  rebuildSceneBoundingBox();
  requestFrame();
}

QVector3D MobileViewerBridge::meshTranslation(int index) const {
  if (index < 0 || index >= m_meshTransforms.size()) {
    return QVector3D();
  }
  const float* data = m_meshTransforms[index].constData();
  return QVector3D(data[12], data[13], data[14]);
}

QVector3D MobileViewerBridge::selectedTranslation() const {
  return meshTranslation(m_selectedMesh);
}

void MobileViewerBridge::setMeshTranslation(int index, qreal x, qreal y,
                                            qreal z) {
  if (index < 0 || index >= m_meshes.size() || !m_meshes[index] ||
      index >= m_meshTransforms.size()) {
    return;
  }
  QMatrix4x4 transform;
  transform.translate(float(x), float(y), float(z));
  m_meshTransforms[index] = transform;
  m_meshes[index]->setTransform(transform);
  rebuildSceneBoundingBox();
  if (index == m_selectedMesh) {
    emit selectedTranslationChanged();
  }
  requestFrame();
}

void MobileViewerBridge::nudgeSelected(qreal dx, qreal dy, qreal dz) {
  if (m_selectedMesh < 0 || m_selectedMesh >= m_meshTransforms.size()) {
    return;
  }
  const QVector3D current = meshTranslation(m_selectedMesh);
  setMeshTranslation(m_selectedMesh, current.x() + dx, current.y() + dy,
                     current.z() + dz);
}

void MobileViewerBridge::resetSelectedTransform() {
  if (m_selectedMesh < 0 || m_selectedMesh >= m_meshes.size() ||
      !m_meshes[m_selectedMesh]) {
    return;
  }
  m_meshTransforms[m_selectedMesh] = QMatrix4x4();
  m_meshes[m_selectedMesh]->resetTransform();
  rebuildSceneBoundingBox();
  emit selectedTranslationChanged();
  requestFrame();
}

void MobileViewerBridge::focusSelected() {
  if (m_selectedMesh < 0 || m_selectedMesh >= m_meshes.size() ||
      !m_meshes[m_selectedMesh]) {
    return;
  }
  const BoundingBox bbox = m_meshes[m_selectedMesh]->cpuMesh().bbox;
  if (bbox.isEmpty()) {
    return;
  }
  m_camera.fitToView(bbox);
  requestFrame();
}

void MobileViewerBridge::rebuildSceneBoundingBox() {
  m_sceneBbox = BoundingBox();
  for (const RhiMesh* mesh : m_meshes) {
    if (mesh && mesh->isVisible()) {
      m_sceneBbox.expand(mesh->cpuMesh().bbox);
    }
  }
}

// ── 显示选项 ───────────────────────────────────────────────────────

void MobileViewerBridge::setAxisVisible(bool visible) {
  m_axisVisible = visible;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setGridVisible(bool visible) {
  m_gridVisible = visible;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setCullingEnabled(bool enabled) {
  m_cullEnabled = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setLodEnabled(bool enabled) {
  m_lodEnabled = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setNormalLength(qreal length) {
  m_normalLength = qMax(0.0f, float(length));
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setClipPlane(qreal x, qreal y, qreal z, qreal w) {
  m_clipPlane = QVector4D(float(x), float(y), float(z), float(w));
  scheduleSaveSettings();
  requestFrame();
}

void MobileViewerBridge::setBackgroundColors(qreal topR, qreal topG,
                                             qreal topB, qreal botR,
                                             qreal botG, qreal botB) {
  m_bgTopColor = QVector3D(float(topR), float(topG), float(topB));
  m_bgBotColor = QVector3D(float(botR), float(botG), float(botB));
  scheduleSaveSettings();
  requestFrame();
}

void MobileViewerBridge::setFxaaEnabled(bool enabled) {
  m_fxaa = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setAoEnabled(bool enabled) {
  m_ao = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setToneMappingEnabled(bool enabled) {
  m_tonemap = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setExposure(qreal exposure) {
  m_exposure = qBound(0.05f, float(exposure), 8.0f);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setBloomEnabled(bool enabled) {
  m_bloom = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setVignetteEnabled(bool enabled) {
  m_vignette = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setOutlineEnabled(bool enabled) {
  m_outline = enabled;
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setMaterialColor(const QColor& color) {
  if (!color.isValid()) {
    return;
  }
  m_material.diffuse = QVector3D(float(color.redF()), float(color.greenF()),
                                 float(color.blueF()));
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setMetallic(qreal metallic) {
  m_material.metallic = qBound(0.0f, float(metallic), 1.0f);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setRoughness(qreal roughness) {
  m_material.roughness = qBound(0.0f, float(roughness), 1.0f);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setOpacity(qreal opacity) {
  m_material.opacity = qBound(0.05f, float(opacity), 1.0f);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

void MobileViewerBridge::setTextureQuality(int quality) {
  quality = qBound(0, quality, 2);
  if (quality == m_textureQuality) {
    return;
  }
  m_textureQuality = quality;
  scheduleSaveSettings();
  emit settingsChanged();
  qInfo() << "Mobile texture quality set to" << quality
          << "(applies on next model load)";
}

void MobileViewerBridge::setLightIntensity(qreal intensity) {
  m_light.intensity = qBound(0.0f, float(intensity), 4.0f);
  scheduleSaveSettings();
  emit settingsChanged();
  requestFrame();
}

// ── 对象列表 ───────────────────────────────────────────────────────

QStringList MobileViewerBridge::meshNames() const {
  QStringList names;
  names.reserve(m_meshes.size());
  for (const RhiMesh* mesh : m_meshes) {
    names.append(mesh ? mesh->name() : QString());
  }
  return names;
}

// ── 动画（逻辑与 RhiWidget 一致）───────────────────────────────────

QString MobileViewerBridge::animationName(int index) const {
  if (index < 0 || index >= m_animationClips.size()) {
    return QString();
  }
  return m_animationClips[index].name;
}

float MobileViewerBridge::animationDuration(int index) const {
  if (index < 0 || index >= m_animationClips.size()) {
    return 0.0f;
  }
  return m_animationClips[index].duration;
}

void MobileViewerBridge::playAnimation(int index) {
  if (m_meshes.isEmpty() || m_animationClips.isEmpty()) {
    return;
  }
  m_animClip = (index >= 0 && index < m_animationClips.size())
                   ? index
                   : 0;
  m_animTime = 0.0f;
  m_animClock.restart();
  m_animPlaying = true;
  applyAnimationTime(m_animTime);
  m_animTimer->start();
  emit animationChanged();
}

void MobileViewerBridge::pauseAnimation() {
  m_animTimer->stop();
  m_animPlaying = false;
  emit animationChanged();
}

void MobileViewerBridge::stopAnimation() {
  stopAnimationInternal();
  emit animationChanged();
  requestFrame();
}

void MobileViewerBridge::stopAnimationInternal() {
  m_animTimer->stop();
  m_animPlaying = false;
  m_animClip = -1;
  m_animTime = 0.0f;
}

void MobileViewerBridge::setAnimationSpeed(qreal speed) {
  m_animSpeed = qBound(0.1f, float(speed), 8.0f);
}

void MobileViewerBridge::advanceAnimation() {
  if (!m_animPlaying || m_animClip < 0 ||
      m_animClip >= m_animationClips.size()) {
    return;
  }
  const float dt = float(m_animClock.restart()) / 1000.0f * m_animSpeed;
  m_animTime += dt;

  const float duration = m_animationClips[m_animClip].duration;
  if (duration > 1e-5f) {
    while (m_animTime >= duration) {
      m_animTime -= duration;
    }
    if (m_animTime < 0.0f) {
      m_animTime += duration;
    }
  } else {
    m_animTime = 0.0f;
  }

  applyAnimationTime(m_animTime);
}

void MobileViewerBridge::applyAnimationTime(float time) {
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
      for (auto it = channels.constBegin(); it != channels.constEnd(); ++it) {
        poses.insert(it.key(), it.value()->sample(time));
      }
      mesh->applyBonePoses(poses);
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
      const QMatrix4x4 rest = (i < base.nodeRestLocals.size())
                                  ? base.nodeRestLocals[i]
                                  : QMatrix4x4();
      auto it = channels.constFind(base.nodePath[i]);
      world *= (it != channels.constEnd()) ? it.value()->sample(time) : rest;
    }

    mesh->setAnimationDelta(world * base.restWorld.inverted());
    changed = true;
  }

  if (changed) {
    m_uploadResetRequested = true;
  }
  requestFrame();
}

void MobileViewerBridge::resetAnimationDeltas() {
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
  if (changed) {
    m_uploadResetRequested = true;
  }
}

// ── 截图 ───────────────────────────────────────────────────────────

void MobileViewerBridge::saveScreenshot() {
  if (m_meshes.isEmpty()) {
    emit screenshotFailed(QStringLiteral("当前没有可截图的场景"));
    return;
  }
  m_screenshotRequested = true;
  requestFrame();
}

void MobileViewerBridge::saveScreenshotToFile(QImage image) {
  if (image.isNull()) {
    emit screenshotFailed(QStringLiteral("帧抓取失败"));
    m_collageActive = false;
    m_collageFrames.clear();
    return;
  }

  // ── 四视图拼图：逐张收集，最后合成 2x2 ──────────────────────
  if (m_collageActive) {
    static const int kPresets[] = {0, 2, 4, 6};
    m_collageFrames.append(image);
    ++m_collageIndex;
    if (m_collageIndex < 4) {
      applyViewPreset(kPresets[m_collageIndex]);
      m_screenshotRequested = true;
      requestFrame();
      return;
    }

    const QImage& first = m_collageFrames.first();
    const int w = first.width();
    const int h = first.height();
    QImage collage(w * 2, h * 2, QImage::Format_RGB32);
    collage.fill(Qt::black);
    QPainter painter(&collage);
    for (int i = 0; i < m_collageFrames.size() && i < 4; ++i) {
      painter.drawImage(QPoint((i % 2) * w, (i / 2) * h), m_collageFrames[i]);
    }
    painter.end();

    m_collageActive = false;
    m_collageFrames.clear();
    m_collageIndex = 0;

    const QString path = resolveScreenshotPath();
    if (path.isEmpty() || !collage.save(path, "png")) {
      emit screenshotFailed(QStringLiteral("无法写入拼图文件"));
      return;
    }
    m_lastExportPath = path;
    m_lastExportMime = QStringLiteral("image/png");
    emit screenshotSaved(path);
    return;
  }

  const QString path = resolveScreenshotPath();
  if (path.isEmpty() || !image.save(path, "png")) {
    emit screenshotFailed(QStringLiteral("无法写入截图文件"));
    return;
  }
  m_lastExportPath = path;
  m_lastExportMime = QStringLiteral("image/png");
  emit screenshotSaved(path);
}

void MobileViewerBridge::saveFourViewCollage() {
  if (m_meshes.isEmpty()) {
    emit screenshotFailed(QStringLiteral("当前没有可截图的场景"));
    return;
  }
  if (m_collageActive) {
    return;
  }
  m_collageActive = true;
  m_collageIndex = 0;
  m_collageFrames.clear();
  applyViewPreset(0);
  m_screenshotRequested = true;
  requestFrame();
}

bool MobileViewerBridge::shareLastExport() {
  if (m_lastExportPath.isEmpty() ||
      !QFileInfo::exists(m_lastExportPath)) {
    emit exportFailed(QStringLiteral("没有可分享的文件，请先导出"));
    return false;
  }
  QString error;
  const QString mime = m_lastExportMime.isEmpty()
                           ? QStringLiteral("application/octet-stream")
                           : m_lastExportMime;
  if (!MobileShare::shareFile(m_lastExportPath, mime, &error)) {
    emit exportFailed(error.isEmpty() ? QStringLiteral("分享失败") : error);
    return false;
  }
  qInfo().noquote() << "Shared file:" << m_lastExportPath;
  return true;
}

// ── [SG-sync] 渲染线程接口（GUI 线程在 synchronize 时阻塞）──────────

bool MobileViewerBridge::takeUploadResetRequest() {
  const bool requested = m_uploadResetRequested;
  m_uploadResetRequested = false;
  return requested;
}

bool MobileViewerBridge::takeScreenshotRequest() {
  const bool requested = m_screenshotRequested;
  m_screenshotRequested = false;
  return requested;
}

bool MobileViewerBridge::takeTrimMemoryRequest() {
  const bool requested = m_trimMemoryRequested;
  m_trimMemoryRequested = false;
  return requested;
}

QImage MobileViewerBridge::takePendingDiffuseTexture() {
  QImage image = m_pendingDiffuse;
  m_pendingDiffuse = QImage();
  return image;
}

void MobileViewerBridge::reclaimRetiredMeshes() {
  for (RhiMesh* mesh : m_retired) {
    if (mesh) {
      mesh->setBufferPool(nullptr);
      mesh->releaseGpu();  // GPU 资源在渲染线程释放（此刻 GUI 阻塞）
      delete mesh;
    }
  }
  m_retired.clear();
}

bool MobileViewerBridge::exportGLB() {
  if (m_meshes.isEmpty()) {
    emit exportFailed(QStringLiteral("当前没有可导出的场景"));
    return false;
  }
  const QString path = resolveExportPath(QStringLiteral("modelviewer"),
                                         QStringLiteral("glb"));
  if (path.isEmpty()) {
    emit exportFailed(QStringLiteral("无法创建导出目录"));
    return false;
  }

  ModelExporter::GltfScene scene;
  for (int i = 0; i < m_meshes.size(); ++i) {
    const RhiMesh* mesh = m_meshes[i];
    if (!mesh) {
      continue;
    }
    CpuMesh cpu = mesh->cpuMesh();
    if (cpu.name.isEmpty()) {
      cpu.name = mesh->name();
    }
    scene.meshes.append(cpu);
    scene.materials.append(mesh->material());
    scene.meshTransforms.append(QMatrix4x4());
    ModelExporter::GltfNode node;
    node.name = mesh->name();
    node.meshes = {int(scene.meshes.size() - 1)};
    scene.nodes.append(node);
  }

  QString error;
  if (!ModelExporter::exportGLB(scene, path, &error)) {
    qWarning().noquote() << "Mobile GLB export failed:" << error;
    emit exportFailed(error.isEmpty() ? QStringLiteral("GLB 导出失败") : error);
    return false;
  }
  qInfo().noquote() << "Mobile GLB exported:" << path;
  m_lastExportPath = path;
  m_lastExportMime = QStringLiteral("model/gltf-binary");
  emit exportSaved(path);
  return true;
}

bool MobileViewerBridge::saveDiagnosticsReport() {
  const QString path = resolveExportPath(QStringLiteral("diagnostics"),
                                         QStringLiteral("txt"));
  if (path.isEmpty()) {
    emit exportFailed(QStringLiteral("无法创建导出目录"));
    return false;
  }
  QStringList lines;
  lines << "ModelViewer Mobile Diagnostics";
  lines << QString("Generated: %1")
               .arg(QDateTime::currentDateTime().toString(Qt::ISODate));
  lines << "";
  lines << Log::environmentSnapshot();
  lines << "";
  lines << QString("Model: %1").arg(m_modelLabel);
  lines << QString("Meshes: %1").arg(m_meshes.size());
  lines << QString("Textures: %1").arg(m_textureBudgetText);
  lines << statsText();
  lines << "";
  lines << QString(
      "renderMode=%1 displayStyle=%2 multiView=%3 orthographic=%4\n"
      "axis=%5 grid=%6 culling=%7 lod=%8 normalLength=%9\n"
      "fxaa=%10 ao=%11 tonemap=%12 exposure=%13 bloom=%14 vignette=%15 "
      "outline=%16")
               .arg(m_renderMode)
               .arg(m_displayStyle)
               .arg(m_multiView)
               .arg(orthographic())
               .arg(m_axisVisible)
               .arg(m_gridVisible)
               .arg(m_cullEnabled)
               .arg(m_lodEnabled)
               .arg(double(m_normalLength), 0, 'f', 3)
               .arg(m_fxaa)
               .arg(m_ao)
               .arg(m_tonemap)
               .arg(double(m_exposure), 0, 'f', 3)
               .arg(m_bloom)
               .arg(m_vignette)
               .arg(m_outline);

  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
      file.write(lines.join('\n').toUtf8()) < 0) {
    emit exportFailed(QStringLiteral("无法写入诊断报告"));
    return false;
  }
  file.close();
  qInfo().noquote() << "Mobile diagnostics exported:" << path;
  m_lastExportPath = path;
  m_lastExportMime = QStringLiteral("text/plain");
  emit exportSaved(path);
  return true;
}

void MobileViewerBridge::deliverScreenshot(const QImage& image) {
  // 从渲染线程投递到 GUI 线程保存（文件 IO 不占用渲染线程）
  QMetaObject::invokeMethod(this, "saveScreenshotToFile",
                            Qt::QueuedConnection, Q_ARG(QImage, image));
}

void MobileViewerBridge::setStatsSnapshot(int objects, int drawn, int culled,
                                           int drawCalls, int triangles,
                                           int lod0, int lod1, int lod2,
                                           float fps) {
  const QString text = QStringLiteral(
                           "对象 %1 · 绘制 %2 · 剔除 %3 · DC %4 · 三角 %5 · "
                           "LOD %6/%7/%8 · %9 FPS")
                           .arg(objects)
                           .arg(drawn)
                           .arg(culled)
                           .arg(drawCalls)
                           .arg(triangles)
                           .arg(lod0)
                           .arg(lod1)
                           .arg(lod2)
                           .arg(int(fps + 0.5f));
  if (text != m_statsText) {  // queued 信号；文本不变则不触发 QML 重绑
    m_statsText = text;
    emit statsTextChanged();
  }
}

// ── 其他 ───────────────────────────────────────────────────────────

void MobileViewerBridge::requestFrame() {
  if (!m_renderPaused) {
    emit frameUpdateRequested();
  }
}

void MobileViewerBridge::setRenderPaused(bool paused) {
  if (paused == m_renderPaused) {
    return;
  }
  m_renderPaused = paused;
  emit renderPausedChanged();
  if (paused) {
    m_animTimer->stop();
  } else if (m_animPlaying) {
    m_animClock.restart();
    m_animTimer->start();
    requestFrame();
  }
}

void MobileViewerBridge::onApplicationStateChanged(
    Qt::ApplicationState state) {
  setRenderPaused(state != Qt::ApplicationActive);
  // 退到后台时立即落盘并回收可重建缓存，避免 250ms 合并窗口内被系统回收
  if (state != Qt::ApplicationActive) {
    saveSettingsNow();
    QPixmapCache::clear();
    m_trimMemoryRequested = true;
  }
}
