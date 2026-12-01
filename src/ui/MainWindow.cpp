#include "MainWindow.h"
#include "RhiWidget.h"
#include "MaterialDialog.h"
#include "LightDialog.h"
#include "ScriptConsole.h"
#include "ShaderEditor.h"
#include "ToolEditor.h"
#include "../net/CollabSession.h"
#include "../plugin/PluginManager.h"
#include "../renderer/RhiRenderer.h"
#include "../loader/ModelLoader.h"
#include "../loader/ModelExporter.h"
#include "../core/ParametricSurface.h"
#include "../core/Log.h"

#include <QtCore/private/qzipwriter_p.h>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QCloseEvent>
#include <QDir>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHash>
#include <QHBoxLayout>
#include <QIcon>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPolygonF>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStatusBar>
#include <QStringList>
#include <QStyle>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QEventLoop>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QUndoCommand>
#include <QUndoStack>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <QtMath>
#include <algorithm>
#include <functional>

#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#endif

/// @brief 近 120 帧耗时曲线（33ms 以上标记为尖峰）
class FrameGraph : public QWidget {
 public:
  explicit FrameGraph(QWidget* parent = nullptr) : QWidget(parent) {
    setMinimumHeight(120);
  }

  void setSamples(const QVector<RhiWidget::FrameSample>& samples) {
    m_samples = samples;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), QColor(24, 24, 28));

    const int w = width();
    const int h = height();
    painter.setPen(QColor(58, 58, 68));
    for (int i = 1; i < 4; ++i) {
      painter.drawLine(0, h * i / 4, w, h * i / 4);
    }

    if (m_samples.isEmpty()) {
      painter.setPen(QColor(150, 150, 160));
      painter.drawText(rect(), Qt::AlignCenter, "No frame samples");
      return;
    }

    float maxMs = 33.3f;
    for (const RhiWidget::FrameSample& sample : m_samples) {
      maxMs = qMax(maxMs, sample.totalMs);
    }
    maxMs *= 1.08f;

    const int spikeY = h - int(float(h) * 33.3f / maxMs);
    painter.setPen(QColor(220, 90, 80, 170));
    painter.drawLine(0, spikeY, w, spikeY);

    QPolygonF line;
    const int count = m_samples.size();
    for (int i = 0; i < count; ++i) {
      const qreal x = count > 1 ? qreal(w) * i / (count - 1) : 0.0;
      const qreal y = qreal(h) - qreal(h) * m_samples[i].totalMs / maxMs;
      line << QPointF(x, y);
    }
    QPen pen(QColor(110, 200, 255));
    pen.setWidthF(1.5);
    painter.setPen(pen);
    painter.drawPolyline(line);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(255, 120, 100));
    for (int i = 0; i < count; ++i) {
      if (m_samples[i].totalMs > 33.3f) {
        const qreal x = count > 1 ? qreal(w) * i / (count - 1) : 0.0;
        const qreal y = qreal(h) - qreal(h) * m_samples[i].totalMs / maxMs;
        painter.drawEllipse(QPointF(x, y), 3, 3);
      }
    }

    painter.setPen(QColor(190, 190, 200));
    painter.drawText(QRect(4, 2, w - 8, 16), Qt::AlignLeft | Qt::AlignTop,
                     QString("%1 ms").arg(double(maxMs), 0, 'f', 1));
  }

 private:
  QVector<RhiWidget::FrameSample> m_samples;
};

/// @brief 性能诊断面板：帧耗时、事件时间线与报告导出
class DiagnosticsPanel : public QWidget {
  Q_DECLARE_TR_FUNCTIONS(DiagnosticsPanel)

 public:
  explicit DiagnosticsPanel(QWidget* parent = nullptr) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    m_summary = new QLabel(tr("Diagnostics unavailable"), this);
    m_summary->setWordWrap(true);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_summary);

    m_graph = new FrameGraph(this);
    layout->addWidget(m_graph, 1);

    auto* buttonRow = new QHBoxLayout();
    auto* exportButton = new QPushButton(tr("Export Report..."), this);
    auto* clearButton = new QPushButton(tr("Clear"), this);
    buttonRow->addWidget(exportButton);
    buttonRow->addWidget(clearButton);
    buttonRow->addStretch();
    layout->addLayout(buttonRow);

    m_events = new QPlainTextEdit(this);
    m_events->setReadOnly(true);
    m_events->setMaximumBlockCount(200);
    m_events->setMinimumHeight(90);
    layout->addWidget(m_events);

    connect(exportButton, &QPushButton::clicked, this, [this]() {
      if (!m_source) {
        return;
      }
      const QString suggested =
          QString("diagnostics_%1.txt")
              .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
      const QString path = QFileDialog::getSaveFileName(
          this, tr("Export Diagnostics"), suggested,
          "Text (*.txt);;All Files (*)");
      if (path.isEmpty()) {
        return;
      }
      QFile file(path);
      if (!file.open(QIODevice::WriteOnly | QIODevice::Text) ||
          file.write(m_source->diagnosticsReport().toUtf8()) < 0) {
        QMessageBox::warning(this, tr("Export Diagnostics"),
                             tr("Failed to write:\n%1").arg(path));
        return;
      }
      QMessageBox::information(this, tr("Export Diagnostics"),
                               tr("Report saved:\n%1").arg(path));
    });
    connect(clearButton, &QPushButton::clicked, this, [this]() {
      if (m_source) {
        m_source->clearDiagnostics();
      }
      refresh();
    });

    m_timer = new QTimer(this);
    m_timer->setInterval(400);
    connect(m_timer, &QTimer::timeout, this, &DiagnosticsPanel::refresh);
    m_timer->start();
  }

  void setSource(RhiWidget* view) {
    m_source = view;
    refresh();
  }

  void refresh() {
    if (!m_source) {
      m_summary->setText(tr("No active view"));
      m_graph->setSamples({});
      m_events->clear();
      return;
    }

    const QVector<RhiWidget::FrameSample>& samples = m_source->frameSamples();
    float sum = 0.0f;
    float maximum = 0.0f;
    float shadowSum = 0.0f;
    float sceneSum = 0.0f;
    float postSum = 0.0f;
    for (const RhiWidget::FrameSample& sample : samples) {
      sum += sample.totalMs;
      maximum = qMax(maximum, sample.totalMs);
      shadowSum += sample.shadowMs;
      sceneSum += sample.sceneMs;
      postSum += sample.postMs;
    }
    const float average = samples.isEmpty() ? 0.0f : sum / samples.size();
    const float sampleCount = samples.isEmpty() ? 1.0f : float(samples.size());
    const QString backend = m_source->graphicsInfo().section('\n', 0, 0);

    m_summary->setText(
        QString("Frame: %1 ms (update %2 / record %3)\n"
                "Average: %4 ms   Max: %5 ms   FPS: %6   Samples: %7\n"
                "Passes (avg CPU): shadow %8 / scene %9 / post %10 ms\n"
                "%11\n%12")
            .arg(double(m_source->lastFrameMs()), 0, 'f', 2)
            .arg(double(m_source->lastUpdateMs()), 0, 'f', 2)
            .arg(double(m_source->lastRecordMs()), 0, 'f', 2)
            .arg(double(average), 0, 'f', 2)
            .arg(double(maximum), 0, 'f', 2)
            .arg(double(m_source->fps()), 0, 'f', 1)
            .arg(samples.size())
            .arg(double(shadowSum / sampleCount), 0, 'f', 2)
            .arg(double(sceneSum / sampleCount), 0, 'f', 2)
            .arg(double(postSum / sampleCount), 0, 'f', 2)
            .arg(backend)
            .arg(m_source->renderStatsText()));
    m_graph->setSamples(samples);

    const QVector<RhiWidget::DiagnosticEvent>& events =
        m_source->diagnosticEvents();
    QStringList lines;
    for (int i = events.size() - 1; i >= 0 && lines.size() < 20; --i) {
      const RhiWidget::DiagnosticEvent& event = events[i];
      lines << QString("[%1 ms] %2  %3 ms  %4")
                   .arg(event.timeMs)
                   .arg(event.category)
                   .arg(double(event.durationMs), 0, 'f', 2)
                   .arg(event.detail);
    }
    m_events->setPlainText(lines.join('\n'));
  }

 private:
  RhiWidget* m_source = nullptr;
  QLabel* m_summary = nullptr;
  FrameGraph* m_graph = nullptr;
  QPlainTextEdit* m_events = nullptr;
  QTimer* m_timer = nullptr;
};

/// @brief 偏好设置对话框：集中管理全局默认值
class PreferencesDialog : public QDialog {
  Q_DECLARE_TR_FUNCTIONS(PreferencesDialog)

 public:
  PreferencesDialog(const MainWindow::GlobalPreferences& prefs, QWidget* parent,
                    std::function<void()> editMaterial,
                    std::function<void()> editLights)
      : QDialog(parent) {
    setWindowTitle(tr("Preferences"));
    resize(430, 660);

    auto* layout = new QVBoxLayout(this);

    auto* renderGroup = new QGroupBox(tr("Rendering"), this);
    auto* renderForm = new QFormLayout(renderGroup);
    m_renderMode = new QComboBox(renderGroup);
    m_renderMode->addItems(
        {tr("Phong"), tr("Wireframe"), tr("Vertex Normals"),
         tr("Face Normals"), tr("Vertex Normals Visualization"),
         tr("Flat Shading"), tr("PBR"), tr("Shadow Mapping"), tr("Skybox"),
         tr("Selection"), tr("Clipping Plane"), tr("Split Screen")});
    renderForm->addRow(tr("Render mode"), m_renderMode);
    m_displayStyle = new QComboBox(renderGroup);
    m_displayStyle->addItems(
        {tr("Shaded"), tr("Wireframe"), tr("Wire-Shaded"), tr("Realistic")});
    renderForm->addRow(tr("Display style"), m_displayStyle);
    m_msaa = new QComboBox(renderGroup);
    m_msaa->addItem(tr("Off (1)"), 1);
    m_msaa->addItem("2x", 2);
    m_msaa->addItem("4x", 4);
    m_msaa->addItem("8x", 8);
    renderForm->addRow(tr("MSAA"), m_msaa);
    m_exposure = new QDoubleSpinBox(renderGroup);
    m_exposure->setRange(0.05, 8.0);
    m_exposure->setSingleStep(0.05);
    m_exposure->setDecimals(2);
    renderForm->addRow(tr("Exposure"), m_exposure);
    m_textureLimit = new QComboBox(renderGroup);
    m_textureLimit->addItem(tr("Unlimited"), 0);
    m_textureLimit->addItem("4096", 4096);
    m_textureLimit->addItem("2048", 2048);
    m_textureLimit->addItem("1024", 1024);
    m_textureLimit->addItem("512", 512);
    renderForm->addRow(tr("Texture size limit (next load)"), m_textureLimit);
    m_fxaa = new QCheckBox(tr("FXAA"), renderGroup);
    m_ao = new QCheckBox(tr("Depth AO"), renderGroup);
    m_bloom = new QCheckBox(tr("Bloom"), renderGroup);
    m_vignette = new QCheckBox(tr("Vignette"), renderGroup);
    m_outline = new QCheckBox(tr("Depth Outline"), renderGroup);
    m_tonemap = new QCheckBox(tr("Tone Mapping (ACES)"), renderGroup);
    renderForm->addRow(m_fxaa);
    renderForm->addRow(m_ao);
    renderForm->addRow(m_bloom);
    renderForm->addRow(m_vignette);
    renderForm->addRow(m_outline);
    renderForm->addRow(m_tonemap);
    layout->addWidget(renderGroup);

    auto* sceneGroup = new QGroupBox(tr("Scene"), this);
    auto* sceneForm = new QFormLayout(sceneGroup);
    m_axis = new QCheckBox(tr("Show axis"), sceneGroup);
    m_grid = new QCheckBox(tr("Show ground grid"), sceneGroup);
    sceneForm->addRow(m_axis);
    sceneForm->addRow(m_grid);
    m_bgTopButton = new QPushButton(sceneGroup);
    m_bgBottomButton = new QPushButton(sceneGroup);
    sceneForm->addRow(tr("Background top"), m_bgTopButton);
    sceneForm->addRow(tr("Background bottom"), m_bgBottomButton);
    connect(m_bgTopButton, &QPushButton::clicked, this, [this]() {
      const QColor color =
          QColorDialog::getColor(m_bgTopColor, this, tr("Background Top"));
      if (color.isValid()) {
        m_bgTopColor = color;
        updateColorButton(m_bgTopButton, color);
      }
    });
    connect(m_bgBottomButton, &QPushButton::clicked, this, [this]() {
      const QColor color =
          QColorDialog::getColor(m_bgBottomColor, this, tr("Background Bottom"));
      if (color.isValid()) {
        m_bgBottomColor = color;
        updateColorButton(m_bgBottomButton, color);
      }
    });
    layout->addWidget(sceneGroup);

    auto* interactGroup = new QGroupBox(tr("Interaction"), this);
    auto* interactForm = new QFormLayout(interactGroup);
    m_unit = new QComboBox(interactGroup);
    m_unit->addItems(
        {tr("Millimeters"), tr("Centimeters"), tr("Meters"), tr("Inches")});
    interactForm->addRow(tr("Measurement unit"), m_unit);
    m_gizmoMode = new QComboBox(interactGroup);
    m_gizmoMode->addItems({tr("Move"), tr("Rotate"), tr("Scale")});
    interactForm->addRow(tr("Gizmo mode"), m_gizmoMode);
    m_gizmoLocal = new QCheckBox(tr("Local axes"), interactGroup);
    interactForm->addRow(m_gizmoLocal);
    m_language = new QComboBox(interactGroup);
    m_language->addItem(tr("System default"), 0);
    m_language->addItem(tr("English"), 1);
    m_language->addItem(tr("简体中文"), 2);
    interactForm->addRow(tr("Language"), m_language);
    layout->addWidget(interactGroup);

    auto* materialRow = new QHBoxLayout();
    auto* materialButton = new QPushButton(tr("Edit Material..."), this);
    auto* lightButton = new QPushButton(tr("Edit Lights..."), this);
    materialRow->addWidget(materialButton);
    materialRow->addWidget(lightButton);
    materialRow->addStretch();
    layout->addLayout(materialRow);
    connect(materialButton, &QPushButton::clicked, this,
            [editMaterial]() { editMaterial(); });
    connect(lightButton, &QPushButton::clicked, this,
            [editLights]() { editLights(); });

    layout->addStretch();

    auto* bottomRow = new QHBoxLayout();
    auto* resetButton = new QPushButton(tr("Reset Defaults"), this);
    bottomRow->addWidget(resetButton);
    bottomRow->addStretch();
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bottomRow->addWidget(buttons);
    layout->addLayout(bottomRow);
    connect(resetButton, &QPushButton::clicked, this,
            [this]() { setPreferences(MainWindow::GlobalPreferences()); });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    setPreferences(prefs);
  }

  void setPreferences(const MainWindow::GlobalPreferences& prefs) {
    m_renderMode->setCurrentIndex(qBound(0, prefs.renderMode, 11));
    m_displayStyle->setCurrentIndex(qBound(0, prefs.displayStyle, 3));
    const int msaaIndex = m_msaa->findData(prefs.msaa);
    m_msaa->setCurrentIndex(msaaIndex >= 0 ? msaaIndex : 0);
    const int textureLimitIndex = m_textureLimit->findData(prefs.textureMaxSize);
    m_textureLimit->setCurrentIndex(textureLimitIndex >= 0 ? textureLimitIndex : 0);
    m_exposure->setValue(double(prefs.exposure));
    m_fxaa->setChecked(prefs.fxaa);
    m_ao->setChecked(prefs.ao);
    m_bloom->setChecked(prefs.bloom);
    m_vignette->setChecked(prefs.vignette);
    m_outline->setChecked(prefs.outline);
    m_tonemap->setChecked(prefs.tonemap);
    m_axis->setChecked(prefs.axis);
    m_grid->setChecked(prefs.grid);
    m_bgTopColor = QColor::fromRgbF(prefs.bgTop.x(), prefs.bgTop.y(),
                                    prefs.bgTop.z());
    m_bgBottomColor = QColor::fromRgbF(prefs.bgBottom.x(),
                                       prefs.bgBottom.y(),
                                       prefs.bgBottom.z());
    updateColorButton(m_bgTopButton, m_bgTopColor);
    updateColorButton(m_bgBottomButton, m_bgBottomColor);
    m_unit->setCurrentIndex(qBound(0, prefs.measureUnit, 3));
    m_gizmoMode->setCurrentIndex(qBound(0, prefs.gizmoMode, 2));
    m_gizmoLocal->setChecked(prefs.gizmoLocal);
    const int languageIndex = m_language->findData(prefs.language);
    m_language->setCurrentIndex(languageIndex >= 0 ? languageIndex : 0);
  }

  MainWindow::GlobalPreferences preferences() const {
    MainWindow::GlobalPreferences prefs;
    prefs.renderMode = m_renderMode->currentIndex();
    prefs.displayStyle = m_displayStyle->currentIndex();
    prefs.msaa = m_msaa->currentData().toInt();
    prefs.textureMaxSize = m_textureLimit->currentData().toInt();
    prefs.exposure = float(m_exposure->value());
    prefs.fxaa = m_fxaa->isChecked();
    prefs.ao = m_ao->isChecked();
    prefs.bloom = m_bloom->isChecked();
    prefs.vignette = m_vignette->isChecked();
    prefs.outline = m_outline->isChecked();
    prefs.tonemap = m_tonemap->isChecked();
    prefs.axis = m_axis->isChecked();
    prefs.grid = m_grid->isChecked();
    prefs.bgTop = QVector3D(float(m_bgTopColor.redF()),
                            float(m_bgTopColor.greenF()),
                            float(m_bgTopColor.blueF()));
    prefs.bgBottom = QVector3D(float(m_bgBottomColor.redF()),
                               float(m_bgBottomColor.greenF()),
                               float(m_bgBottomColor.blueF()));
    prefs.measureUnit = m_unit->currentIndex();
    prefs.gizmoMode = m_gizmoMode->currentIndex();
    prefs.gizmoLocal = m_gizmoLocal->isChecked();
    prefs.language = m_language->currentData().toInt();
    return prefs;
  }

 private:
  void updateColorButton(QPushButton* button, const QColor& color) {
    button->setText(color.name().toUpper());
    button->setStyleSheet(
        QString("background-color: %1; color: %2;")
            .arg(color.name(),
                 (color.lightnessF() > 0.5 ? "black" : "white")));
  }

  QComboBox* m_renderMode = nullptr;
  QComboBox* m_displayStyle = nullptr;
  QComboBox* m_msaa = nullptr;
  QDoubleSpinBox* m_exposure = nullptr;
  QComboBox* m_textureLimit = nullptr;
  QCheckBox* m_fxaa = nullptr;
  QCheckBox* m_ao = nullptr;
  QCheckBox* m_bloom = nullptr;
  QCheckBox* m_vignette = nullptr;
  QCheckBox* m_outline = nullptr;
  QCheckBox* m_tonemap = nullptr;
  QCheckBox* m_axis = nullptr;
  QCheckBox* m_grid = nullptr;
  QPushButton* m_bgTopButton = nullptr;
  QPushButton* m_bgBottomButton = nullptr;
  QColor m_bgTopColor;
  QColor m_bgBottomColor;
  QComboBox* m_unit = nullptr;
  QComboBox* m_gizmoMode = nullptr;
  QCheckBox* m_gizmoLocal = nullptr;
  QComboBox* m_language = nullptr;
};

namespace {

/// @brief 对象变换撤销命令
class TransformCommand : public QUndoCommand {
 public:
  TransformCommand(MainWindow* window, int index,
                   const MainWindow::MeshParams& oldParams,
                   const MainWindow::MeshParams& newParams)
      : m_window(window), m_index(index),
        m_old(oldParams), m_new(newParams) {
    setText(QCoreApplication::translate("MainWindow", "Transform Object"));
  }

  void undo() override { m_window->applyMeshParams(m_index, m_old); }
  void redo() override { m_window->applyMeshParams(m_index, m_new); }

 private:
  MainWindow* m_window = nullptr;
  int m_index = -1;
  MainWindow::MeshParams m_old;
  MainWindow::MeshParams m_new;
};

/// @brief 场景节点（父级）变换撤销命令
class NodeTransformCommand : public QUndoCommand {
 public:
  NodeTransformCommand(MainWindow* window, int node,
                       const MainWindow::MeshParams& oldParams,
                       const MainWindow::MeshParams& newParams)
      : m_window(window), m_node(node),
        m_old(oldParams), m_new(newParams) {
    setText(QCoreApplication::translate("MainWindow", "Transform Node"));
  }

  void undo() override { m_window->applyNodeParams(m_node, m_old); }
  void redo() override { m_window->applyNodeParams(m_node, m_new); }

 private:
  MainWindow* m_window = nullptr;
  int m_node = -1;
  MainWindow::MeshParams m_old;
  MainWindow::MeshParams m_new;
};

/// @brief 由平移/旋转/缩放参数构建局部变换矩阵（批量变换共用）
QMatrix4x4 matrixFromParams(const MainWindow::MeshParams& params) {
  QMatrix4x4 transform;
  transform.translate(params.translate);
  transform.rotate(params.rotate.x(), 1, 0, 0);
  transform.rotate(params.rotate.y(), 0, 1, 0);
  transform.rotate(params.rotate.z(), 0, 0, 1);
  transform.scale(params.scale);
  return transform;
}

/// @brief 场景节点世界空间变换撤销命令（直接保存局部矩阵）
class NodeMatrixCommand : public QUndoCommand {
 public:
  NodeMatrixCommand(MainWindow* window, int node, const QMatrix4x4& oldTransform,
                    const QMatrix4x4& newTransform)
      : m_window(window), m_node(node), m_old(oldTransform),
        m_new(newTransform) {
    setText(QCoreApplication::translate("MainWindow", "Transform Node (World)"));
  }

  void undo() override { m_window->applyNodeMatrix(m_node, m_old); }
  void redo() override { m_window->applyNodeMatrix(m_node, m_new); }

 private:
  MainWindow* m_window = nullptr;
  int m_node = -1;
  QMatrix4x4 m_old;
  QMatrix4x4 m_new;
};


bool sameMaterial(const Material& a, const Material& b) {
  return a.ambient == b.ambient && a.diffuse == b.diffuse &&
         a.specular == b.specular && a.shininess == b.shininess &&
         a.metallic == b.metallic && a.roughness == b.roughness &&
         a.opacity == b.opacity && a.alphaMode == b.alphaMode &&
         a.alphaCutoff == b.alphaCutoff && a.normalScale == b.normalScale &&
         a.normalFlipY == b.normalFlipY;
}

bool sameMeshState(const MainWindow::MeshEditState& a,
                   const MainWindow::MeshEditState& b) {
  return a.name == b.name && a.visible == b.visible &&
         a.transform == b.transform && sameMaterial(a.material, b.material);
}

/// @brief 统一的对象状态撤销命令（名称/可见性/变换/材质）
class MeshStateCommand : public QUndoCommand {
 public:
  MeshStateCommand(MainWindow* window,
                   const QVector<MainWindow::MeshEditState>& before,
                   const QVector<MainWindow::MeshEditState>& after,
                   const QString& text)
      : m_window(window), m_before(before), m_after(after) {
    setText(text);
  }

  void undo() override { m_window->applyMeshEditStates(m_before); }
  void redo() override { m_window->applyMeshEditStates(m_after); }

 private:
  MainWindow* m_window = nullptr;
  QVector<MainWindow::MeshEditState> m_before;
  QVector<MainWindow::MeshEditState> m_after;
};

/// @brief 删除对象撤销命令
class DeleteMeshesCommand : public QUndoCommand {
 public:
  DeleteMeshesCommand(MainWindow* window,
                      const QVector<MainWindow::MeshSnapshot>& snapshots,
                      const QVector<int>& selection)
      : m_window(window), m_snapshots(snapshots), m_selection(selection) {
    setText(QCoreApplication::translate("MainWindow", "Delete %1 Object(s)")
                .arg(snapshots.size()));
  }

  void undo() override {
    m_window->restoreMeshSnapshots(m_snapshots, m_selection);
  }
  void redo() override {
    QVector<int> indices;
    indices.reserve(m_snapshots.size());
    for (const MainWindow::MeshSnapshot& snapshot : m_snapshots) {
      indices.append(snapshot.index);
    }
    m_window->deleteMeshes(indices);
  }

 private:
  MainWindow* m_window = nullptr;
  QVector<MainWindow::MeshSnapshot> m_snapshots;
  QVector<int> m_selection;
};

/// @brief 复制对象撤销命令
class DuplicateMeshesCommand : public QUndoCommand {
 public:
  DuplicateMeshesCommand(MainWindow* window, const QVector<int>& originals)
      : m_window(window), m_originals(originals) {
    setText(QCoreApplication::translate("MainWindow", "Duplicate %1 Object(s)")
                .arg(originals.size()));
  }

  void undo() override { m_window->deleteMeshes(m_copies); }
  void redo() override { m_copies = m_window->duplicateMeshes(m_originals); }

 private:
  MainWindow* m_window = nullptr;
  QVector<int> m_originals;
  QVector<int> m_copies;
};

/// @brief 树行类型（节点 / 网格叶）
enum TreeItemRole {
  TreeItemTypeRole = Qt::UserRole,
  TreeItemIndexRole = Qt::UserRole + 1,
};

enum TreeItemType {
  TreeItemNode = 0,
  TreeItemMesh = 1,
};

}  // namespace

namespace {

QString modeName(int mode) {
    auto text = [](const char* source) {
        return QCoreApplication::translate("MainWindow", source);
    };
    switch (mode) {
        case 0: return text("Phong");
        case 1: return text("Wireframe");
        case 2: return text("Vertex Normals");
        case 3: return text("Face Normals");
        case 4: return text("Vertex Normals Visualization");
        case 5: return text("Flat Shading");
        case 6: return text("PBR");
        case 7: return text("Shadow Mapping");
        case 8: return text("Skybox");
        case 9: return text("Selection");
        case 10: return text("Clipping Plane");
        case 11: return text("Split Screen");
        default: return text("Unknown");
    }
}

QString displayStyleName(int style) {
    auto text = [](const char* source) {
        return QCoreApplication::translate("MainWindow", source);
    };
    switch (style) {
        case 0: return text("Shaded");
        case 1: return text("Wireframe");
        case 2: return text("Wire-Shaded");
        case 3: return text("Realistic");
        default: return text("Unknown");
    }
}

QString toolName(int tool) {
    auto text = [](const char* source) {
        return QCoreApplication::translate("MainWindow", source);
    };
    switch (tool) {
        case 0: return text("Rotate");
        case 1: return text("Pan");
        case 2: return text("Zoom");
        case 3: return text("Select");
        default: return text("Unknown");
    }
}

}  // namespace

namespace {

/// @brief 从对象变换矩阵反解出平移/旋转/缩放参数
MainWindow::MeshParams decomposeParams(const QMatrix4x4& m) {
    MainWindow::MeshParams params;
    params.translate = QVector3D(m(0, 3), m(1, 3), m(2, 3));

    QVector3D sx(m(0, 0), m(1, 0), m(2, 0));
    QVector3D sy(m(0, 1), m(1, 1), m(2, 1));
    QVector3D sz(m(0, 2), m(1, 2), m(2, 2));
    params.scale = QVector3D(sx.length(), sy.length(), sz.length());
    if (params.scale.x() < 1e-6f) params.scale.setX(1.0f);
    if (params.scale.y() < 1e-6f) params.scale.setY(1.0f);
    if (params.scale.z() < 1e-6f) params.scale.setZ(1.0f);

    // 归一化旋转部分，按 Rx * Ry * Rz 顺序反解欧拉角
    const float r00 = m(0, 0) / params.scale.x();
    const float r01 = m(0, 1) / params.scale.y();
    const float r02 = m(0, 2) / params.scale.z();
    const float r11 = m(1, 1) / params.scale.y();
    const float r12 = m(1, 2) / params.scale.z();
    const float r21 = m(2, 1) / params.scale.y();
    const float r22 = m(2, 2) / params.scale.z();

    const float sinY = qBound(-1.0f, r02, 1.0f);
    const float y = qRadiansToDegrees(qAsin(sinY));
    float x = 0.0f;
    float z = 0.0f;
    if (qAbs(sinY) < 0.9999f) {
        x = qRadiansToDegrees(qAtan2(-r12, r22));
        z = qRadiansToDegrees(qAtan2(-r01, r00));
    } else {
        x = qRadiansToDegrees(qAtan2(r21, r11));
    }

    params.rotate = QVector3D(x, y, z);
    return params;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent) {
    loadGlobalPreferences();
    setupUI();
    setupMenus();
    setupObjectDock();
    setupDiagnosticsDock();
    restoreEnvironmentSettings();

    connect(&m_loadWatcher, &QFutureWatcher<ModelAsset>::finished,
            this, &MainWindow::onLoadFinished);

    // 支持从资源管理器拖放模型文件到窗口
    setAcceptDrops(true);

    syncUiToCurrentDocument();
    statusBar()->showMessage(tr("Ready"));
    setWindowTitle(tr("ModelViewer Qt6 RHI"));
    QSettings windowSettings;
    const QByteArray geometry =
        windowSettings.value("window/geometry").toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    } else {
        resize(1280, 860);
    }
    const QByteArray state = windowSettings.value("window/state").toByteArray();
    if (!state.isEmpty()) {
        restoreState(state);
    }

    loadPlugins();
    loadNativePlugins();
}

MainWindow::~MainWindow() {
    if (m_netTimer) {
        m_netTimer->stop();
    }
    if (m_collab) {
        m_collab->disconnectSession();
    }
}

void MainWindow::closeEvent(QCloseEvent* event) {
    saveGlobalPreferences();
    QSettings settings;
    settings.setValue("window/geometry", saveGeometry());
    settings.setValue("window/state", saveState());
    settings.sync();
    QMainWindow::closeEvent(event);
}

void MainWindow::setupUI() {
    m_tabs = new QTabWidget(this);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setDocumentMode(true);
    setCentralWidget(m_tabs);

    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::activateDocument);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeDocument);

    createDocument("Untitled");
}

int MainWindow::createDocument(const QString& label) {
    if (m_currentDoc >= 0) {
        saveCurrentDocumentState();
    }
    if (m_rhiWidget) {
        saveGlobalPreferences();
    }

    Document doc;
    doc.view = new RhiWidget(m_tabs);
    applyGlobalPreferences(doc.view);
    doc.undoStack = new QUndoStack(this);
    doc.undoStack->setUndoLimit(100);
    m_documents.append(doc);

    const int index = m_documents.size() - 1;
    RhiWidget* view = doc.view;

    m_tabs->blockSignals(true);
    m_tabs->addTab(view, label);
    m_tabs->blockSignals(false);

    connect(view, &RhiWidget::meshesChanged, this, [this, view]() {
        if (view == m_rhiWidget) {
            refreshObjectList();
        }
    });
    connect(view, &RhiWidget::selectionChanged, this, [this, view]() {
        if (view == m_rhiWidget && !m_updatingObjectUi) {
            syncObjectSelectionFromView();
            updateTransformUi();
        }
    });
    connect(view, &RhiWidget::gizmoDragStarted, this, [this, view]() {
        if (view != m_rhiWidget) {
            return;
        }
        m_gizmoTargetNode = view->gizmoNode();
        m_gizmoGroupBefore.clear();
        if (m_gizmoTargetNode >= 0) {
            m_gizmoOldParams =
                decomposeParams(view->sceneNodeTransform(m_gizmoTargetNode));
        } else if (view->selectedMeshCount() > 1) {
            // 多选 gizmo：记录拖拽前的局部状态，结束后生成一条统一撤销记录
            m_gizmoGroupBefore = captureMeshStates(view->selectedMeshes());
        } else {
            const int mesh = view->selectedMesh();
            m_gizmoOldParams =
                (mesh >= 0) ? decomposeParams(view->meshTransform(mesh))
                            : MeshParams();
        }
    });
    connect(view, &RhiWidget::gizmoDragFinished, this, [this, view]() {
        if (view != m_rhiWidget) {
            return;
        }
        // 多选 gizmo：一条命令覆盖全部选中对象
        if (!m_gizmoGroupBefore.isEmpty()) {
            pushMeshStateCommand(
                m_gizmoGroupBefore,
                tr("Transform %1 Object(s)")
                    .arg(m_gizmoGroupBefore.size()));
            m_gizmoGroupBefore.clear();
            m_gizmoTargetNode = -1;
            rebuildMeshParamsFromWidget();
            refreshObjectList();
            updateTransformUi();
            return;
        }
        if (m_gizmoTargetNode >= 0) {
            const MeshParams newParams =
                decomposeParams(view->sceneNodeTransform(m_gizmoTargetNode));
            if (newParams != m_gizmoOldParams) {
                m_nodeCommittedParams[m_gizmoTargetNode] = newParams;
                m_undoStack->push(new NodeTransformCommand(
                    this, m_gizmoTargetNode, m_gizmoOldParams, newParams));
            }
        } else {
            const int mesh = view->selectedMesh();
            if (mesh >= 0 && mesh < view->meshCount()) {
                const MeshParams newParams =
                    decomposeParams(view->meshTransform(mesh));
                if (newParams != m_gizmoOldParams) {
                    if (m_meshParams.size() != view->meshCount()) {
                        m_meshParams.resize(view->meshCount());
                    }
                    if (m_committedParams.size() != view->meshCount()) {
                        m_committedParams.resize(view->meshCount());
                    }
                    m_meshParams[mesh] = newParams;
                    m_committedParams[mesh] = newParams;
                    m_undoStack->push(new TransformCommand(
                        this, mesh, m_gizmoOldParams, newParams));
                }
            }
        }
        m_gizmoTargetNode = -1;
        updateTransformUi();
    });
    connect(view, &RhiWidget::annotationPicked, this,
            [this, view](const QVector3D& anchor) {
                if (view != m_rhiWidget) {
                    return;
                }
                bool ok = false;
                const QString text = QInputDialog::getText(
                    this, tr("Add Annotation"), tr("Text:"), QLineEdit::Normal,
                    QString(), &ok);
                if (ok && !text.trimmed().isEmpty()) {
                    view->addAnnotation(anchor, text);
                    statusBar()->showMessage(tr("Annotation added"), 2000);
                }
            });
    connect(view, &RhiWidget::projectionChanged, this,
            [this, view](bool orthographic) {
                if (view == m_rhiWidget) {
                    onProjectionChanged(orthographic);
                }
            });

    m_tabs->setCurrentIndex(index);
    if (m_currentDoc != index) {
        activateDocument(index);
    }
    return index;
}

void MainWindow::activateDocument(int index) {
    if (index < 0 || index >= m_documents.size()) {
        return;
    }
    if (index == m_currentDoc && m_rhiWidget == m_documents[index].view) {
        return;
    }

    if (m_currentDoc >= 0 && m_currentDoc < m_documents.size()) {
        saveCurrentDocumentState();
    }

    m_currentDoc = index;
    loadDocumentState(index);

    if (m_tabs->currentIndex() != index) {
        const QSignalBlocker blocker(m_tabs);
        m_tabs->setCurrentIndex(index);
    }

    syncUiToCurrentDocument();
    refreshObjectList();
    if (m_diagnosticsPanel) {
        m_diagnosticsPanel->setSource(m_rhiWidget);
    }
    m_rhiWidget->setFocus();
}

void MainWindow::closeDocument(int index) {
    if (index < 0 || index >= m_documents.size()) {
        return;
    }

    Document& closing = m_documents[index];
    if (closing.view && closing.view->meshCount() > 0 &&
        closing.undoStack && !closing.undoStack->isClean()) {
        const QMessageBox::StandardButton answer = QMessageBox::question(
            this, tr("Unsaved Changes"),
            tr("This document has unsaved changes. Save a project before closing?"),
            QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
            QMessageBox::Save);
        if (answer == QMessageBox::Cancel) {
            return;
        }
        if (answer == QMessageBox::Save) {
            if (index != m_currentDoc) {
                activateDocument(index);
            }
            if (!saveProjectInternal(false, false)) {
                return;
            }
        }
    }

    if (m_pendingDoc == index) {
        m_pendingDoc = -1;
    }

    saveCurrentDocumentState();

    if (m_currentDoc == index) {
        m_currentDoc = -1;
    } else if (m_currentDoc > index) {
        --m_currentDoc;
    }

    m_tabs->blockSignals(true);
    m_tabs->removeTab(index);
    m_tabs->blockSignals(false);

    RhiWidget* view = m_documents[index].view;
    QUndoStack* stack = m_documents[index].undoStack;
    m_documents.removeAt(index);

    delete view;
    delete stack;

    if (m_pendingDoc > index) {
        --m_pendingDoc;
    }

    if (m_documents.isEmpty()) {
        m_currentDoc = -1;
        m_rhiWidget = nullptr;
        createDocument("Untitled");
        return;
    }

    const int next = qBound(0, index, m_documents.size() - 1);
    m_currentDoc = -1;
    m_tabs->setCurrentIndex(next);
    activateDocument(next);
}

void MainWindow::saveCurrentDocumentState() {
    if (m_currentDoc < 0 || m_currentDoc >= m_documents.size()) {
        return;
    }
    Document& doc = m_documents[m_currentDoc];
    doc.filePath = m_currentFilePath;
    doc.projectPath = m_currentProjectPath;
    doc.paramsSource = m_paramsSource;
    doc.params = m_meshParams;
    doc.committed = m_committedParams;
}

void MainWindow::loadDocumentState(int index) {
    if (index < 0 || index >= m_documents.size()) {
        return;
    }
    const Document& doc = m_documents[index];
    m_rhiWidget = doc.view;
    m_currentFilePath = doc.filePath;
    m_currentProjectPath = doc.projectPath;
    m_paramsSource = doc.paramsSource;
    m_meshParams = doc.params;
    m_committedParams = doc.committed;
    m_nodeCommittedParams.clear();
    m_selectedNode = -1;
    m_undoStack = doc.undoStack;
}

void MainWindow::syncUiToCurrentDocument() {
    if (!m_rhiWidget) {
        return;
    }

    setRenderModeInternal(m_rhiWidget->renderMode());
    applyDisplayStyle(m_rhiWidget->displayStyle());
    setMultiView(m_rhiWidget->isMultiView());
    setAxisVisible(m_rhiWidget->isAxisVisible());
    setGridVisible(m_rhiWidget->isGridVisible());
    if (m_aaGroup) {
        for (QAction* action : m_aaGroup->actions()) {
            if (action->data().toInt() == m_rhiWidget->msaaSampleCount()) {
                const QSignalBlocker blocker(action);
                action->setChecked(true);
                break;
            }
        }
    }
    auto syncCheck = [this](QAction* action, bool checked) {
        if (!action) {
            return;
        }
        const QSignalBlocker blocker(action);
        action->setChecked(checked);
    };
    syncCheck(m_actionFxaa, m_rhiWidget->isFxaaEnabled());
    syncCheck(m_actionAo, m_rhiWidget->isAoEnabled());
    syncCheck(m_actionBloom, m_rhiWidget->isBloomEnabled());
    syncCheck(m_actionVignette, m_rhiWidget->isVignetteEnabled());
    syncCheck(m_actionOutline, m_rhiWidget->isOutlineEnabled());
    syncCheck(m_actionTonemap, m_rhiWidget->isToneMappingEnabled());
    setToolMode(int(m_rhiWidget->toolMode()));
    onProjectionChanged(m_rhiWidget->isOrthographic());
}

void MainWindow::setupMenus() {
    // ── File ────────────────────────────────────────────────
    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    m_openAction = fileMenu->addAction(tr("&Open Model..."));
    m_openAction->setShortcut(QKeySequence::Open);
    connect(m_openAction, &QAction::triggered, this, &MainWindow::onOpenFile);

    QAction* newTabAction = fileMenu->addAction(tr("New &Tab"));
    newTabAction->setShortcut(QKeySequence("Ctrl+T"));
    connect(newTabAction, &QAction::triggered, this, [this]() {
        createDocument("Untitled");
    });

    QAction* closeTabAction = fileMenu->addAction(tr("&Close Tab"));
    closeTabAction->setShortcut(QKeySequence("Ctrl+W"));
    connect(closeTabAction, &QAction::triggered, this, [this]() {
        closeDocument(m_currentDoc);
    });

    QMenu* surfaceMenu = fileMenu->addMenu(tr("New &Parametric Surface"));
    const QStringList surfaceNames = {tr("Plane"), tr("Sphere"), tr("Torus"),
                                      tr("Cylinder"), tr("Cone")};
    for (int i = 0; i < surfaceNames.size(); ++i) {
        QAction* action = surfaceMenu->addAction(surfaceNames[i]);
        connect(action, &QAction::triggered, this, [this, i]() { onNewSurface(i); });
    }

    fileMenu->addSeparator();

    QAction* saveAction = fileMenu->addAction(tr("&Save"));
    saveAction->setShortcut(QKeySequence::Save);
    connect(saveAction, &QAction::triggered, this, &MainWindow::onSaveModel);

    QAction* exportAction = fileMenu->addAction(tr("Save &As / Export..."));
    exportAction->setShortcut(QKeySequence::SaveAs);
    connect(exportAction, &QAction::triggered, this, &MainWindow::onExportModel);

    // D3 导出扩展：转盘帧序列与四视图截图均先选目录，再调用导出函数并反馈结果
    QAction* turntableAction = fileMenu->addAction(tr("Export &Turntable..."));
    connect(turntableAction, &QAction::triggered, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, tr("Export Turntable"), QString());
        if (dir.isEmpty()) {
            return;
        }
        bool ok = false;
        const int frames = QInputDialog::getInt(
            this, tr("Export Turntable"), tr("Frames:"), 60, 4, 360, 1, &ok);
        if (!ok) {
            return;
        }
        QString error;
        if (exportTurntable(dir, frames, &error)) {
            statusBar()->showMessage(tr("Turntable exported: %1").arg(dir), 3000);
        } else {
            QMessageBox::warning(this, tr("Export Turntable"), error);
        }
    });

    QAction* viewShotsAction =
        fileMenu->addAction(tr("Export &View Screenshots..."));
    connect(viewShotsAction, &QAction::triggered, this, [this]() {
        const QString dir = QFileDialog::getExistingDirectory(
            this, tr("Export View Screenshots"), QString());
        if (dir.isEmpty()) {
            return;
        }
        QString error;
        if (exportViewScreenshots(dir, &error)) {
            statusBar()->showMessage(tr("View screenshots exported: %1").arg(dir), 3000);
        } else {
            QMessageBox::warning(this, tr("Export View Screenshots"), error);
        }
    });

    // 四视图 2x2 拼图（对齐移动端 E5）：输出单张 PNG
    QAction* viewCollageAction =
        fileMenu->addAction(tr("Export View &Collage..."));
    connect(viewCollageAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export View Collage"), QString(), "PNG Image (*.png)");
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (exportViewCollage(path, &error)) {
            statusBar()->showMessage(tr("View collage exported: %1").arg(path), 3000);
        } else {
            QMessageBox::warning(this, tr("Export View Collage"), error);
        }
    });

    // D3：透明背景截图（PNG alpha，跳过背景与天空盒）
    QAction* transparentShotAction =
        fileMenu->addAction(tr("Export &Transparent Screenshot..."));
    connect(transparentShotAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export Transparent Screenshot"), QString(),
            "PNG Image (*.png)");
        if (path.isEmpty()) {
            return;
        }
        if (saveScreenshotTo(path, true)) {
            statusBar()->showMessage(tr("Transparent screenshot exported: %1").arg(path),
                3000);
        } else {
            QMessageBox::warning(this, tr("Export Transparent Screenshot"),
                                 tr("Failed to save screenshot."));
        }
    });

    fileMenu->addSeparator();
    QAction* openProjectAction = fileMenu->addAction(tr("Open &Project..."));
    openProjectAction->setShortcut(QKeySequence("Ctrl+Shift+O"));
    connect(openProjectAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Open Project"), QString(),
            "ModelViewer Project (*.mvproj);;All Files (*)");
        if (!path.isEmpty() && !openProject(path)) {
            QMessageBox::warning(this, tr("Open Project"),
                                 tr("Failed to open project:\n%1").arg(path));
        }
    });
    QAction* saveProjectAction = fileMenu->addAction(tr("Save Pro&ject"));
    saveProjectAction->setShortcut(QKeySequence("Ctrl+Shift+S"));
    connect(saveProjectAction, &QAction::triggered, this,
            [this]() { saveProjectInternal(false, false); });
    QAction* saveProjectAsAction = fileMenu->addAction(tr("Save Project &As..."));
    connect(saveProjectAsAction, &QAction::triggered, this,
            [this]() { saveProjectInternal(true, false); });
    QAction* packProjectAction =
        fileMenu->addAction(tr("Save Project with &Assets..."));
    connect(packProjectAction, &QAction::triggered, this,
            [this]() { saveProjectInternal(true, true); });

    m_recentMenu = fileMenu->addMenu(tr("Recent &Files"));
    QSettings settings;
    m_recentFiles = settings.value("recentFiles").toStringList();
    m_pinnedFiles = settings.value("pinnedFiles").toStringList();
    updateRecentMenu();

    fileMenu->addSeparator();
    QAction* exitAction = fileMenu->addAction(tr("E&xit"));
    exitAction->setShortcut(QKeySequence::Quit);
    connect(exitAction, &QAction::triggered, this, &QWidget::close);

    // ── Edit ────────────────────────────────────────────────
    QMenu* editMenu = menuBar()->addMenu(tr("&Edit"));
    QAction* undoAction = editMenu->addAction(tr("&Undo"));
    undoAction->setShortcut(QKeySequence::Undo);
    connect(undoAction, &QAction::triggered, this, [this]() { m_undoStack->undo(); });
    QAction* redoAction = editMenu->addAction(tr("&Redo"));
    redoAction->setShortcut(QKeySequence::Redo);
    connect(redoAction, &QAction::triggered, this, [this]() { m_undoStack->redo(); });
    QAction* undoInfoAction = editMenu->addAction(tr("Undo &History..."));
    connect(undoInfoAction, &QAction::triggered, this, [this]() {
        QMessageBox::information(
            this, tr("Undo History"),
            QString("Commands: %1\nLimit: %2\n\n"
                    "Deleting objects stores their mesh snapshots in the "
                    "undo stack; very large deletions may use significant "
                    "memory.")
                .arg(m_undoStack->count())
                .arg(m_undoStack->undoLimit()));
    });

    editMenu->addSeparator();
    QAction* duplicateAction = editMenu->addAction(tr("&Duplicate Object"));
    duplicateAction->setShortcut(QKeySequence("Ctrl+D"));
    connect(duplicateAction, &QAction::triggered, this,
            &MainWindow::onDuplicateObject);
    QAction* renameAction = editMenu->addAction(tr("&Rename Object..."));
    renameAction->setShortcut(QKeySequence("F2"));
    connect(renameAction, &QAction::triggered, this, &MainWindow::onRenameObject);
    QAction* deleteAction = editMenu->addAction(tr("De&lete Object"));
    deleteAction->setShortcut(QKeySequence::Delete);
    connect(deleteAction, &QAction::triggered, this, &MainWindow::onDeleteObject);

    // ── View ────────────────────────────────────────────────
    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));

    QAction* fitAction = viewMenu->addAction(tr("&Fit to View"));
    fitAction->setShortcut(QKeySequence("F"));
    connect(fitAction, &QAction::triggered, this, &MainWindow::onFitView);

    QAction* resetAction = viewMenu->addAction(tr("&Reset View"));
    resetAction->setShortcut(QKeySequence("Space"));
    connect(resetAction, &QAction::triggered, this, &MainWindow::onResetView);

    QAction* focusSelectionAction =
        viewMenu->addAction(tr("Focus &Selection"));
    focusSelectionAction->setShortcut(QKeySequence("Shift+F"));
    connect(focusSelectionAction, &QAction::triggered, this, [this]() {
        if (!m_rhiWidget) {
            return;
        }
        if (m_rhiWidget->selectedMeshCount() == 0) {
            statusBar()->showMessage(tr("Select an object first"), 2000);
            return;
        }
        m_rhiWidget->focusSelection();
    });

    viewMenu->addSeparator();

    m_modeGroup = new QActionGroup(this);
    m_modeGroup->setExclusive(true);

    const struct {
        const char* text;
        int mode;
    } modeDefs[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Phong Shading"), 0},
        {QT_TRANSLATE_NOOP("MainWindow", "&Wireframe"), 1},
        {QT_TRANSLATE_NOOP("MainWindow", "&Vertex Normals"), 2},
        {QT_TRANSLATE_NOOP("MainWindow", "&Face Normals"), 3},
        {QT_TRANSLATE_NOOP("MainWindow", "Vertex Normals &Visualization"), 4},
        {QT_TRANSLATE_NOOP("MainWindow", "F&lat Shading"), 5},
        {QT_TRANSLATE_NOOP("MainWindow", "&PBR Rendering"), 6},
        {QT_TRANSLATE_NOOP("MainWindow", "&Shadow Mapping"), 7},
        {QT_TRANSLATE_NOOP("MainWindow", "S&kybox"), 8},
        {QT_TRANSLATE_NOOP("MainWindow", "Se&lection Mode"), 9},
        {QT_TRANSLATE_NOOP("MainWindow", "&Clipping Plane"), 10},
        {QT_TRANSLATE_NOOP("MainWindow", "S&plit Screen"), 11},
    };

    for (const auto& def : modeDefs) {
        QAction* action = viewMenu->addAction(tr(def.text));
        action->setCheckable(true);
        action->setData(def.mode);
        m_modeGroup->addAction(action);
        m_modeActions.append(action);
    }

    connect(m_modeGroup, &QActionGroup::triggered, this, [this](QAction* action) {
        setRenderModeInternal(action->data().toInt());
    });

    viewMenu->addSeparator();

    QMenu* displayMenu = viewMenu->addMenu(tr("&Display Style"));
    m_displayGroup = new QActionGroup(this);
    m_displayGroup->setExclusive(true);
    const char* styleNames[] = {
        QT_TRANSLATE_NOOP("MainWindow", "&Shaded"),
        QT_TRANSLATE_NOOP("MainWindow", "&Wireframe"),
        QT_TRANSLATE_NOOP("MainWindow", "Wire-&Shaded"),
        QT_TRANSLATE_NOOP("MainWindow", "&Realistic"),
    };
    for (int i = 0; i < 4; ++i) {
        QAction* action = displayMenu->addAction(tr(styleNames[i]));
        action->setCheckable(true);
        action->setData(i);
        m_displayGroup->addAction(action);
        if (i == 0) {
            action->setChecked(true);
        }
    }
    connect(m_displayGroup, &QActionGroup::triggered, this, [this](QAction* action) {
        applyDisplayStyle(action->data().toInt());
    });

    m_actionMultiView = viewMenu->addAction(tr("&Multi-View"));
    m_actionMultiView->setCheckable(true);
    m_actionMultiView->setShortcut(QKeySequence("M"));
    connect(m_actionMultiView, &QAction::toggled,
            this, &MainWindow::onToggleMultiView);

    m_actionOrtho = viewMenu->addAction(tr("&Orthographic Projection"));
    m_actionOrtho->setCheckable(true);
    m_actionOrtho->setShortcut(QKeySequence("P"));
    connect(m_actionOrtho, &QAction::toggled, this, &MainWindow::onToggleProjection);

    m_actionAxis = viewMenu->addAction(tr("Show &Axis"));
    m_actionAxis->setCheckable(true);
    m_actionAxis->setShortcut(QKeySequence("A"));
    connect(m_actionAxis, &QAction::toggled, this, &MainWindow::onToggleAxis);

    m_actionGrid = viewMenu->addAction(tr("Show &Grid"));
    m_actionGrid->setCheckable(true);
    m_actionGrid->setShortcut(QKeySequence("G"));
    connect(m_actionGrid, &QAction::toggled, this, &MainWindow::onToggleGrid);

    // ── 抗锯齿（MSAA）──────────────────────────────────────
    QMenu* aaMenu = viewMenu->addMenu(tr("Anti-&Aliasing"));
    auto* aaGroup = new QActionGroup(this);
    m_aaGroup = aaGroup;
    aaGroup->setExclusive(true);
    const struct {
        const char* text;
        int samples;
    } aaDefs[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Off"), 1},
        {QT_TRANSLATE_NOOP("MainWindow", "&2x MSAA"), 2},
        {QT_TRANSLATE_NOOP("MainWindow", "&4x MSAA"), 4},
        {QT_TRANSLATE_NOOP("MainWindow", "&8x MSAA"), 8},
    };
    for (const auto& def : aaDefs) {
        QAction* action = aaMenu->addAction(tr(def.text));
        action->setCheckable(true);
        action->setData(def.samples);
        aaGroup->addAction(action);
        if (def.samples == 1) {
            action->setChecked(true);
        }
    }
    connect(aaGroup, &QActionGroup::triggered, this, [this](QAction* action) {
        setMsaa(action->data().toInt());
    });

    // ── 后处理（FXAA / 深度 AO）────────────────────────────
    QMenu* postMenu = viewMenu->addMenu(tr("&Post-Processing"));
    m_actionFxaa = postMenu->addAction(tr("&FXAA"));
    m_actionFxaa->setCheckable(true);
    connect(m_actionFxaa, &QAction::toggled, this,
            &MainWindow::setFxaaEnabled);
    m_actionAo = postMenu->addAction(tr("Depth &AO (SSAO)"));
    m_actionAo->setCheckable(true);
    connect(m_actionAo, &QAction::toggled, this, &MainWindow::setAoEnabled);

    postMenu->addSeparator();
    m_actionBloom = postMenu->addAction(tr("&Bloom"));
    m_actionBloom->setCheckable(true);
    connect(m_actionBloom, &QAction::toggled, this, [this](bool enabled) {
        m_rhiWidget->setBloomEnabled(enabled);
    });
    m_actionVignette = postMenu->addAction(tr("&Vignette"));
    m_actionVignette->setCheckable(true);
    connect(m_actionVignette, &QAction::toggled, this, [this](bool enabled) {
        m_rhiWidget->setVignetteEnabled(enabled);
    });
    m_actionOutline = postMenu->addAction(tr("Depth &Outline"));
    m_actionOutline->setCheckable(true);
    connect(m_actionOutline, &QAction::toggled, this, [this](bool enabled) {
        m_rhiWidget->setOutlineEnabled(enabled);
    });

    postMenu->addSeparator();
    m_actionTonemap = postMenu->addAction(tr("&Tone Mapping (ACES)"));
    m_actionTonemap->setCheckable(true);
    m_actionTonemap->setStatusTip(
        "ACES tone mapping with linear-to-sRGB output (disables MSAA)");
    connect(m_actionTonemap, &QAction::toggled, this,
            &MainWindow::setToneMappingEnabled);

    QAction* exposureAction = postMenu->addAction(tr("Tone Mapping E&xposure..."));
    exposureAction->setStatusTip(tr("Adjust the exposure used by tone mapping"));
    connect(exposureAction, &QAction::triggered, this, [this]() {
        bool ok = false;
        const double value = QInputDialog::getDouble(
            this, tr("Tone Mapping Exposure"), tr("Exposure multiplier:"),
            m_rhiWidget->exposure(), 0.05, 8.0, 2, &ok);
        if (!ok) {
            return;
        }
        setExposure(float(value));
        if (!isToneMappingEnabled()) {
            setToneMappingEnabled(true);
        }
    });

    viewMenu->addSeparator();

    QMenu* presetMenu = viewMenu->addMenu(tr("View &Presets"));
    const struct {
        const char* text;
        int preset;
        const char* shortcut;
    } presetDefs[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Front"), 0, "1"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Back"), 1, "2"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Left"), 2, "3"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Right"), 3, "4"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Top"), 4, "5"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Bottom"), 5, "6"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Isometric"), 6, "7"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Dimetric"), 7, "8"},
        {QT_TRANSLATE_NOOP("MainWindow", "Tri&metric"), 8, "9"},
    };

    for (const auto& def : presetDefs) {
        QAction* action = presetMenu->addAction(tr(def.text));
        action->setShortcut(QKeySequence(QString::fromLatin1(def.shortcut)));
        const int preset = def.preset;
        connect(action, &QAction::triggered, this, [this, preset]() {
            applyViewPreset(preset);
            statusBar()->showMessage(tr("View preset %1").arg(preset), 2000);
        });
    }

    QMenu* historyMenu = viewMenu->addMenu(tr("View &History"));
    QAction* backAction = historyMenu->addAction(tr("Go &Back"));
    backAction->setShortcut(QKeySequence("Alt+Left"));
    connect(backAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->goBack();
        }
    });
    QAction* forwardAction = historyMenu->addAction(tr("Go &Forward"));
    forwardAction->setShortcut(QKeySequence("Alt+Right"));
    connect(forwardAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->goForward();
        }
    });

    QMenu* toolMenu = viewMenu->addMenu(tr("Interaction &Tool"));
    m_toolGroup = new QActionGroup(this);
    m_toolGroup->setExclusive(true);
    const struct {
        const char* text;
        int tool;
        const char* shortcut;
    } toolDefs[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Rotate"), 0, "R"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Pan"), 1, "T"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Zoom"), 2, "Z"},
        {QT_TRANSLATE_NOOP("MainWindow", "&Select"), 3, "V"},
    };
    for (const auto& def : toolDefs) {
        QAction* action = toolMenu->addAction(tr(def.text));
        action->setCheckable(true);
        action->setData(def.tool);
        action->setShortcut(QKeySequence(QString::fromLatin1(def.shortcut)));
        m_toolGroup->addAction(action);
        if (def.tool == 0) {
            action->setChecked(true);
        }
    }
    connect(m_toolGroup, &QActionGroup::triggered, this, [this](QAction* action) {
        setToolMode(action->data().toInt());
    });

    QAction* fullScreenAction = viewMenu->addAction(tr("&Full Screen"));
    fullScreenAction->setShortcut(QKeySequence("F11"));
    connect(fullScreenAction, &QAction::triggered, this, &MainWindow::onToggleFullScreen);

    QAction* diagnosticsAction = viewMenu->addAction(tr("&Diagnostics Panel"));
    diagnosticsAction->setCheckable(true);
    diagnosticsAction->setShortcut(QKeySequence("F12"));
    connect(diagnosticsAction, &QAction::toggled, this, [this](bool on) {
        if (!m_diagnosticsDock) {
            return;
        }
        m_diagnosticsDock->setVisible(on);
        if (on && m_diagnosticsPanel) {
            m_diagnosticsPanel->setSource(m_rhiWidget);
        }
    });

    // 模式切换快捷键
    auto addToggleShortcut = [this](const QString& key, int mode) {
        auto* shortcut = new QShortcut(QKeySequence(key), this);
        connect(shortcut, &QShortcut::activated, this, [this, mode]() {
            toggleRenderMode(mode);
        });
    };
    addToggleShortcut("W", 1);
    addToggleShortcut("N", 2);
    addToggleShortcut("S", 7);
    addToggleShortcut("L", 1);

    // ── Tools ───────────────────────────────────────────────
    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));

    QAction* materialAction = toolsMenu->addAction(tr("&Material Settings..."));
    connect(materialAction, &QAction::triggered, this, &MainWindow::onMaterialSettings);

    QMenu* materialPresetMenu = toolsMenu->addMenu(tr("Material &Presets"));
    const QStringList presetNames = {
        "Brass", "Bronze", "Chrome", "Copper", "Emerald", "Gold",
        "Jade", "Obsidian", "Pearl", "Ruby", "Silver", "Turquoise",
    };
    for (const QString& name : presetNames) {
        QAction* action = materialPresetMenu->addAction(name);
        connect(action, &QAction::triggered, this, [this, name]() {
            m_rhiWidget->applyMaterialPreset(name);
            statusBar()->showMessage(tr("Material preset: ") + name, 2000);
        });
    }

    QAction* lightAction = toolsMenu->addAction(tr("&Light Settings..."));
    connect(lightAction, &QAction::triggered, this, &MainWindow::onLightSettings);

    // ── 阴影设置（分辨率 / 柔和度 / 调试视图）──────────────
    QMenu* shadowMenu = toolsMenu->addMenu(tr("&Shadow"));
    auto* shadowResGroup = new QActionGroup(this);
    shadowResGroup->setExclusive(true);
    const int shadowResolutions[] = {1024, 2048, 4096};
    for (int resolution : shadowResolutions) {
        QAction* action =
            shadowMenu->addAction(QString("%1 x %1").arg(resolution));
        action->setCheckable(true);
        action->setData(resolution);
        action->setChecked(resolution == 2048);
        shadowResGroup->addAction(action);
    }
    connect(shadowResGroup, &QActionGroup::triggered, this,
            [this](QAction* action) {
                m_rhiWidget->setShadowMapResolution(action->data().toInt());
                statusBar()->showMessage(tr("Shadow map: %1").arg(action->data().toInt()), 2000);
            });

    shadowMenu->addSeparator();
    auto* shadowSoftGroup = new QActionGroup(this);
    shadowSoftGroup->setExclusive(true);
    const struct {
        const char* text;
        float softness;
    } softDefs[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Sharp"), 0.0f},
        {QT_TRANSLATE_NOOP("MainWindow", "&Soft"), 1.0f},
        {QT_TRANSLATE_NOOP("MainWindow", "&Very Soft"), 2.0f},
    };
    for (const auto& def : softDefs) {
        QAction* action = shadowMenu->addAction(tr(def.text));
        action->setCheckable(true);
        action->setData(def.softness);
        action->setChecked(def.softness == 1.0f);
        shadowSoftGroup->addAction(action);
    }
    connect(shadowSoftGroup, &QActionGroup::triggered, this,
            [this](QAction* action) {
                m_rhiWidget->setShadowSoftness(action->data().toFloat());
            });

    shadowMenu->addSeparator();
    QAction* shadowDebugAction = shadowMenu->addAction(tr("Shadow &Debug View"));
    shadowDebugAction->setCheckable(true);
    connect(shadowDebugAction, &QAction::toggled, this,
            [this](bool enabled) {
                m_rhiWidget->setShadowDebugView(enabled);
            });

    QAction* bgAction = toolsMenu->addAction(tr("&Background Settings..."));
    connect(bgAction, &QAction::triggered, this, &MainWindow::onBackgroundSettings);

    // ── 环境贴图（HDRI）────────────────────────────────────
    QMenu* envMenu = toolsMenu->addMenu(tr("&Environment"));
    QAction* loadEnvAction = envMenu->addAction(tr("Load &HDRI..."));
    connect(loadEnvAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Load Environment Map"), QString(),
            "Environment maps (*.hdr *.exr *.png *.jpg *.jpeg *.bmp)");
        if (path.isEmpty()) {
            return;
        }
        QString error;
        if (!m_rhiWidget->loadEnvironment(path, &error)) {
            QMessageBox::warning(this, tr("Load Environment"),
                                 error.isEmpty() ? "Failed to load environment map"
                                                 : error);
            return;
        }
        statusBar()->showMessage(tr("Environment loaded: %1")
                .arg(QFileInfo(path).fileName()),
            2000);
        saveEnvironmentSettings();
    });
    QAction* clearEnvAction = envMenu->addAction(tr("&Clear Environment"));
    connect(clearEnvAction, &QAction::triggered, this, [this]() {
        m_rhiWidget->clearEnvironment();
        statusBar()->showMessage(tr("Environment cleared"), 2000);
        saveEnvironmentSettings();
    });
    envMenu->addSeparator();
    QAction* envIntensityAction = envMenu->addAction(tr("&Intensity..."));
    connect(envIntensityAction, &QAction::triggered, this, [this]() {
        bool ok = false;
        const double value = QInputDialog::getDouble(
            this, tr("Environment Intensity"), tr("Intensity:"),
            m_rhiWidget->environmentIntensity(), 0.0, 16.0, 2, &ok);
        if (ok) {
            m_rhiWidget->setEnvironmentIntensity(float(value));
            saveEnvironmentSettings();
            statusBar()->showMessage(tr("Environment intensity: %1").arg(value, 0, 'f', 2), 2000);
        }
    });
    QAction* envRotationAction = envMenu->addAction(tr("&Rotation (degrees)..."));
    connect(envRotationAction, &QAction::triggered, this, [this]() {
        bool ok = false;
        const double value = QInputDialog::getDouble(
            this, tr("Environment Rotation"), tr("Rotation (degrees):"),
            m_rhiWidget->environmentRotationDegrees(), -360.0, 360.0, 1, &ok);
        if (ok) {
            m_rhiWidget->setEnvironmentRotationDegrees(float(value));
            saveEnvironmentSettings();
            statusBar()->showMessage(tr("Environment rotation: %1 deg").arg(value, 0, 'f', 1),
                2000);
        }
    });

    toolsMenu->addSeparator();

    QAction* clipAction = toolsMenu->addAction(tr("&Clipping Plane Settings..."));
    connect(clipAction, &QAction::triggered, this, &MainWindow::onClippingSettings);

    QAction* normalAction = toolsMenu->addAction(tr("&Normal Length..."));
    connect(normalAction, &QAction::triggered, this, &MainWindow::onNormalLengthSettings);

    // ── 变换 gizmo ──────────────────────────────────────────
    QMenu* gizmoMenu = toolsMenu->addMenu(tr("&Gizmo"));
    QAction* moveGizmoAction = gizmoMenu->addAction(tr("&Move"));
    moveGizmoAction->setShortcut(QKeySequence("W"));
    connect(moveGizmoAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setGizmoMode(RhiWidget::GizmoMode::Translate);
        }
    });
    QAction* rotateGizmoAction = gizmoMenu->addAction(tr("&Rotate"));
    rotateGizmoAction->setShortcut(QKeySequence("E"));
    connect(rotateGizmoAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setGizmoMode(RhiWidget::GizmoMode::Rotate);
        }
    });
    QAction* scaleGizmoAction = gizmoMenu->addAction(tr("&Scale"));
    scaleGizmoAction->setShortcut(QKeySequence("R"));
    connect(scaleGizmoAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setGizmoMode(RhiWidget::GizmoMode::Scale);
        }
    });
    gizmoMenu->addSeparator();
    QAction* localAxesAction = gizmoMenu->addAction(tr("&Local Axes"));
    localAxesAction->setCheckable(true);
    localAxesAction->setShortcut(QKeySequence("L"));
    connect(localAxesAction, &QAction::toggled, this, [this](bool local) {
        if (m_rhiWidget) {
            m_rhiWidget->setGizmoLocalSpace(local);
        }
    });

    // ── 测量与标注 ──────────────────────────────────────────
    QMenu* measureMenu = toolsMenu->addMenu(tr("&Measure"));
    QAction* distanceAction = measureMenu->addAction(tr("&Distance (2 points)"));
    connect(distanceAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setMeasureMode(1);
            statusBar()->showMessage(tr("Click two points to measure distance"), 3000);
        }
    });
    QAction* angleAction = measureMenu->addAction(tr("&Angle (3 points)"));
    connect(angleAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setMeasureMode(2);
            statusBar()->showMessage(tr("Click three points to measure angle"), 3000);
        }
    });
    QAction* bboxAction = measureMenu->addAction(tr("&Bounding Box Size"));
    connect(bboxAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->addBoundingBoxMeasurement();
            statusBar()->showMessage(tr("Bounding box measured"), 2000);
        }
    });
    QAction* annotationAction = measureMenu->addAction(tr("Add &Annotation..."));
    connect(annotationAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->setMeasureMode(3);
            statusBar()->showMessage(tr("Click a point to anchor the annotation"), 3000);
        }
    });
    QAction* showAnnotationsAction =
        measureMenu->addAction(tr("&Show Annotations"));
    showAnnotationsAction->setCheckable(true);
    showAnnotationsAction->setChecked(true);
    connect(showAnnotationsAction, &QAction::toggled, this, [this](bool on) {
        if (m_rhiWidget) {
            m_rhiWidget->setAnnotationsVisible(on);
        }
    });
    measureMenu->addSeparator();
    QAction* clearMeasurementsAction =
        measureMenu->addAction(tr("Clear &Measurements"));
    connect(clearMeasurementsAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->clearMeasurements();
        }
    });
    QAction* clearAnnotationsAction =
        measureMenu->addAction(tr("Clear A&nnotations"));
    connect(clearAnnotationsAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->clearAnnotations();
        }
    });
    QAction* manageMeasurementsAction =
        measureMenu->addAction(tr("&Manage Annotations / Measurements..."));
    connect(manageMeasurementsAction, &QAction::triggered, this,
            &MainWindow::onManageMeasurements);
    QMenu* unitMenu = measureMenu->addMenu(tr("&Units"));
    auto* unitGroup = new QActionGroup(this);
    const QStringList unitNames = {tr("Millimeters"), tr("Centimeters"),
                                   tr("Meters"), tr("Inches")};
    for (int i = 0; i < unitNames.size(); ++i) {
        QAction* unitAction = unitMenu->addAction(unitNames[i]);
        unitAction->setCheckable(true);
        unitAction->setChecked(i == 2);
        unitGroup->addAction(unitAction);
        connect(unitAction, &QAction::triggered, this, [this, i]() {
            if (m_rhiWidget) {
                m_rhiWidget->setMeasureUnit(i);
            }
        });
    }

    // ── 动画 ────────────────────────────────────────────────
    QMenu* animationMenu = toolsMenu->addMenu(tr("&Animation"));
    QAction* playAction = animationMenu->addAction(tr("&Play / Pause"));
    playAction->setShortcut(QKeySequence("Ctrl+P"));
    connect(playAction, &QAction::triggered, this, [this]() {
        if (!m_rhiWidget) {
            return;
        }
        if (m_rhiWidget->animationCount() <= 0) {
            statusBar()->showMessage(tr("No animation in current model"), 3000);
            return;
        }
        if (m_rhiWidget->isAnimationPlaying()) {
            m_rhiWidget->pauseAnimation();
            statusBar()->showMessage(tr("Animation paused"), 2000);
        } else {
            m_rhiWidget->playAnimation(m_rhiWidget->currentAnimation());
            statusBar()->showMessage(tr("Animation playing"), 2000);
        }
    });
    QAction* stopAction = animationMenu->addAction(tr("&Stop"));
    connect(stopAction, &QAction::triggered, this, [this]() {
        if (m_rhiWidget) {
            m_rhiWidget->stopAnimation();
        }
    });
    animationMenu->addSeparator();
    QAction* animInfoAction = animationMenu->addAction(tr("Animation &Info..."));
    connect(animInfoAction, &QAction::triggered, this, [this]() {
        if (!m_rhiWidget || m_rhiWidget->animationCount() <= 0) {
            QMessageBox::information(this, tr("Animation"),
                                     tr("No animation clips in current model."));
            return;
        }
        QStringList lines;
        for (int i = 0; i < m_rhiWidget->animationCount(); ++i) {
            lines << QString("%1. %2  (%3 s)")
                         .arg(i + 1)
                         .arg(m_rhiWidget->animationName(i))
                         .arg(m_rhiWidget->animationDuration(i), 0, 'f', 2);
        }
        QMessageBox::information(this, tr("Animation Clips"), lines.join("\n"));
    });

    toolsMenu->addSeparator();

    QAction* preferencesAction = toolsMenu->addAction(tr("&Preferences..."));
    preferencesAction->setShortcut(QKeySequence("Ctrl+,"));
    connect(preferencesAction, &QAction::triggered, this,
            &MainWindow::onPreferences);

    QMenu* logMenu = toolsMenu->addMenu(tr("&Log Level"));
    auto* logGroup = new QActionGroup(this);
    logGroup->setExclusive(true);
    // D5：日志级别持久化，重启后沿用上次选择（环境变量在 Log::install 时优先）
    Log::Level savedLevel = Log::level();
    if (Log::levelFromString(
            QSettings().value("preferences/logLevel").toString(),
            &savedLevel)) {
      Log::setLevel(savedLevel);
    }
    const struct {
      const char* name;
      Log::Level level;
    } logLevels[] = {
        {QT_TRANSLATE_NOOP("MainWindow", "&Debug"), Log::Level::Debug},
        {QT_TRANSLATE_NOOP("MainWindow", "&Info"), Log::Level::Info},
        {QT_TRANSLATE_NOOP("MainWindow", "&Warning"), Log::Level::Warning},
        {QT_TRANSLATE_NOOP("MainWindow", "&Error"), Log::Level::Error},
    };
    for (const auto& def : logLevels) {
      QAction* action = logMenu->addAction(tr(def.name));
      action->setCheckable(true);
      action->setData(int(def.level));
      action->setChecked(Log::level() == def.level);
      logGroup->addAction(action);
    }
    connect(logGroup, &QActionGroup::triggered, this, [this](QAction* action) {
      const Log::Level level = Log::Level(action->data().toInt());
      Log::setLevel(level);
      QSettings().setValue("preferences/logLevel", Log::levelName(level));
      qInfo().noquote() << "Log level changed to" << Log::levelName(level);
      statusBar()->showMessage(tr("Log level: %1").arg(Log::levelName(level)), 3000);
    });

    QAction* diagnosticPackageAction =
        toolsMenu->addAction(tr("Export Diagnostic &Package..."));
    diagnosticPackageAction->setStatusTip(
        tr("Create a zip with logs, environment snapshot and scene description"));
    connect(diagnosticPackageAction, &QAction::triggered, this,
            &MainWindow::onExportDiagnosticPackage);

    QAction* associationsAction = toolsMenu->addAction(tr("File &Associations..."));
    connect(associationsAction, &QAction::triggered, this,
            &MainWindow::onFileAssociations);

    QMenu* collabMenu = toolsMenu->addMenu(tr("&Collaboration"));
    QAction* exportSceneAction = collabMenu->addAction(tr("&Export Scene State..."));
    connect(exportSceneAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Export Scene State"), "scene_state.json", "JSON (*.json)");
        if (path.isEmpty()) {
            return;
        }
        statusBar()->showMessage(
            exportSceneState(path) ? "Scene state exported"
                                   : "Failed to export scene state",
            3000);
    });
    QAction* importSceneAction = collabMenu->addAction(tr("&Import Scene State..."));
    connect(importSceneAction, &QAction::triggered, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Import Scene State"), QString(), "JSON (*.json)");
        if (path.isEmpty()) {
            return;
        }
        statusBar()->showMessage(
            importSceneState(path) ? "Scene state imported"
                                   : "Failed to import scene state",
            3000);
    });
    QAction* syncAction = collabMenu->addAction(tr("Local &Sync (shared JSON)"));
    syncAction->setCheckable(true);
    connect(syncAction, &QAction::toggled, this,
            &MainWindow::onToggleLocalSync);

    collabMenu->addSeparator();
    QAction* hostAction = collabMenu->addAction(tr("&Host Session..."));
    connect(hostAction, &QAction::triggered, this,
            &MainWindow::onHostSession);
    QAction* joinAction = collabMenu->addAction(tr("&Join Session..."));
    connect(joinAction, &QAction::triggered, this,
            &MainWindow::onJoinSession);
    QAction* disconnectAction = collabMenu->addAction(tr("&Disconnect"));
    connect(disconnectAction, &QAction::triggered, this,
            &MainWindow::disconnectCollabSession);

    QAction* scriptConsoleAction = toolsMenu->addAction(tr("&Script Console..."));
    connect(scriptConsoleAction, &QAction::triggered, this,
            &MainWindow::onScriptConsole);
    QAction* shaderEditorAction = toolsMenu->addAction(tr("Shader &Editor..."));
    connect(shaderEditorAction, &QAction::triggered, this, [this]() {
        auto* dialog = new ShaderEditor(m_rhiWidget, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    QAction* toolEditorAction = toolsMenu->addAction(tr("Custom &Tool Editor..."));
    connect(toolEditorAction, &QAction::triggered, this, [this]() {
        const QString directory =
            QCoreApplication::applicationDirPath() + "/plugins";
        auto* dialog = new ToolEditor(
            directory,
            [this](const QString& path) { return runScriptFile(path); }, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    QAction* reloadPluginsAction = toolsMenu->addAction(tr("Reload Script &Plugins"));
    connect(reloadPluginsAction, &QAction::triggered, this, [this]() {
        loadPlugins();
        statusBar()->showMessage(tr("Script plugins reloaded"), 3000);
    });
    QAction* reloadNativeAction = toolsMenu->addAction(tr("Reload &C++ Plugins"));
    connect(reloadNativeAction, &QAction::triggered, this, [this]() {
        loadNativePlugins();
        statusBar()->showMessage(tr("C++ plugins reloaded"), 3000);
    });

    toolsMenu->addSeparator();

    QAction* screenshotAction = toolsMenu->addAction(tr("&Screenshot..."));
    screenshotAction->setShortcut(QKeySequence("F12"));
    connect(screenshotAction, &QAction::triggered, this, &MainWindow::onScreenshot);

    QAction* modelInfoAction = toolsMenu->addAction(tr("Model &Information..."));
    connect(modelInfoAction, &QAction::triggered, this, &MainWindow::onShowModelInfo);

    // ── Help ────────────────────────────────────────────────
    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    QAction* aboutAction = helpMenu->addAction(tr("&About ModelViewer"));
    connect(aboutAction, &QAction::triggered, this, [this]() {
        QMessageBox::about(this, tr("About ModelViewer"),
                           tr("ModelViewer Qt6 RHI\n"
                              "Cross-platform 3D model viewer based on Qt RHI."));
    });
}

void MainWindow::setupDiagnosticsDock() {
    m_diagnosticsDock = new QDockWidget(tr("Diagnostics"), this);
    m_diagnosticsDock->setObjectName("DiagnosticsDock");
    m_diagnosticsDock->setAllowedAreas(Qt::BottomDockWidgetArea |
                                       Qt::TopDockWidgetArea);
    m_diagnosticsPanel = new DiagnosticsPanel(m_diagnosticsDock);
    m_diagnosticsDock->setWidget(m_diagnosticsPanel);
    addDockWidget(Qt::BottomDockWidgetArea, m_diagnosticsDock);
    m_diagnosticsDock->hide();
}

void MainWindow::setupObjectDock() {
    auto* dock = new QDockWidget(tr("Objects"), this);
    dock->setObjectName("ObjectsDock");
    dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);

    auto* panel = new QWidget(dock);
    auto* layout = new QVBoxLayout(panel);

    m_objectSearch = new QLineEdit(panel);
    m_objectSearch->setPlaceholderText(tr("Filter objects..."));
    m_objectSearch->setClearButtonEnabled(true);
    layout->addWidget(m_objectSearch);

    m_objectTree = new QTreeWidget(panel);
    m_objectTree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_objectTree->setHeaderHidden(true);
    m_objectTree->setUniformRowHeights(true);
    layout->addWidget(m_objectTree, 1);

    auto* buttonRow = new QHBoxLayout();
    auto* showAllButton = new QPushButton(tr("Show All"), panel);
    auto* hideAllButton = new QPushButton(tr("Hide All"), panel);
    auto* swapButton = new QPushButton(tr("Swap"), panel);
    buttonRow->addWidget(showAllButton);
    buttonRow->addWidget(hideAllButton);
    buttonRow->addWidget(swapButton);
    layout->addLayout(buttonRow);

    auto* selectedRow = new QHBoxLayout();
    auto* showSelectedButton = new QPushButton(tr("Show Sel"), panel);
    auto* hideSelectedButton = new QPushButton(tr("Hide Sel"), panel);
    auto* colorButton = new QPushButton(tr("Color"), panel);
    selectedRow->addWidget(showSelectedButton);
    selectedRow->addWidget(hideSelectedButton);
    selectedRow->addWidget(colorButton);
    layout->addLayout(selectedRow);

    auto* isolateRow = new QHBoxLayout();
    auto* isolateButton = new QPushButton(tr("Isolate"), panel);
    auto* chainButton = new QPushButton(tr("Parent Chain"), panel);
    auto* restoreButton = new QPushButton(tr("Restore All"), panel);
    isolateRow->addWidget(isolateButton);
    isolateRow->addWidget(chainButton);
    isolateRow->addWidget(restoreButton);
    layout->addLayout(isolateRow);

    auto* editRow = new QHBoxLayout();
    auto* duplicateButton = new QPushButton(tr("Duplicate"), panel);
    auto* renameButton = new QPushButton(tr("Rename"), panel);
    auto* deleteButton = new QPushButton(tr("Delete"), panel);
    editRow->addWidget(duplicateButton);
    editRow->addWidget(renameButton);
    editRow->addWidget(deleteButton);
    layout->addLayout(editRow);

    m_objectLabel = new QLabel(tr("No selection"), panel);
    layout->addWidget(m_objectLabel);

    auto* transformGroup = new QGroupBox(tr("Transform"), panel);
    auto* grid = new QGridLayout(transformGroup);
    const char* labels[3] = {"X", "Y", "Z"};

    auto createSpin = [this](double minValue, double maxValue, double step,
                             double value) {
        auto* spin = new QDoubleSpinBox(this);
        spin->setRange(minValue, maxValue);
        spin->setSingleStep(step);
        spin->setDecimals(3);
        spin->setValue(value);
        return spin;
    };

    for (int i = 0; i < 3; ++i) {
        m_translateSpin[i] = createSpin(-100000.0, 100000.0, 0.1, 0.0);
        m_rotateSpin[i] = createSpin(-3600.0, 3600.0, 5.0, 0.0);
        m_scaleSpin[i] = createSpin(0.01, 1000.0, 0.1, 1.0);
    }

    grid->addWidget(new QLabel(tr("Translate")), 0, 0);
    grid->addWidget(new QLabel(tr("Rotate (deg)")), 1, 0);
    grid->addWidget(new QLabel(tr("Scale")), 2, 0);
    for (int i = 0; i < 3; ++i) {
        grid->addWidget(new QLabel(QString::fromLatin1(labels[i])), 0, 1 + i * 2);
        grid->addWidget(m_translateSpin[i], 0, 2 + i * 2);
        grid->addWidget(m_rotateSpin[i], 1, 2 + i * 2);
        grid->addWidget(m_scaleSpin[i], 2, 2 + i * 2);
        connect(m_translateSpin[i], &QDoubleSpinBox::valueChanged,
                this, &MainWindow::onTransformChanged);
        connect(m_rotateSpin[i], &QDoubleSpinBox::valueChanged,
                this, &MainWindow::onTransformChanged);
        connect(m_scaleSpin[i], &QDoubleSpinBox::valueChanged,
                this, &MainWindow::onTransformChanged);
        connect(m_translateSpin[i], &QDoubleSpinBox::editingFinished,
                this, &MainWindow::onTransformCommitted);
        connect(m_rotateSpin[i], &QDoubleSpinBox::editingFinished,
                this, &MainWindow::onTransformCommitted);
        connect(m_scaleSpin[i], &QDoubleSpinBox::editingFinished,
                this, &MainWindow::onTransformCommitted);
    }

    // C3：变换面板局部/世界坐标切换（与“Reset Transform”同一行，避免增加最小高度）
    m_worldSpaceCheck = new QCheckBox(tr("World"), panel);
    m_worldSpaceCheck->setChecked(m_transformWorldSpace);
    m_worldSpaceCheck->setToolTip(
        "Show and edit transforms in world space instead of local/parent space");
    connect(m_worldSpaceCheck, &QCheckBox::toggled, this, [this](bool world) {
        m_transformWorldSpace = world;
        m_worldEditBefore.clear();
        m_worldEditBase.clear();
        m_worldNodeEditActive = false;
        QSettings().setValue("preferences/transformWorldSpace", world);
        updateTransformUi();
    });

    layout->addWidget(transformGroup);

    auto* resetRow = new QHBoxLayout();
    auto* resetTransformButton = new QPushButton(tr("Reset Transform"), panel);
    resetRow->addWidget(resetTransformButton);
    resetRow->addWidget(m_worldSpaceCheck);
    resetRow->addStretch();
    layout->addLayout(resetRow);

    connect(m_objectTree, &QTreeWidget::itemSelectionChanged,
            this, &MainWindow::onObjectSelectionChanged);
    connect(m_objectTree, &QTreeWidget::itemChanged,
            this, &MainWindow::onObjectItemChanged);
    connect(m_objectSearch, &QLineEdit::textChanged,
            this, &MainWindow::onObjectSearchChanged);
    connect(showAllButton, &QPushButton::clicked, this, &MainWindow::onShowAllObjects);
    connect(hideAllButton, &QPushButton::clicked, this, &MainWindow::onHideAllObjects);
    connect(swapButton, &QPushButton::clicked, this, &MainWindow::onSwapVisibility);
    connect(showSelectedButton, &QPushButton::clicked, this, [this]() {
        onShowSelectedObjects(true);
    });
    connect(hideSelectedButton, &QPushButton::clicked, this, [this]() {
        onShowSelectedObjects(false);
    });
    connect(colorButton, &QPushButton::clicked, this,
            &MainWindow::onColorSelectedObjects);
    connect(isolateButton, &QPushButton::clicked, this,
            &MainWindow::onIsolateSelection);
    connect(chainButton, &QPushButton::clicked, this,
            &MainWindow::onShowParentChain);
    connect(restoreButton, &QPushButton::clicked, this,
            &MainWindow::onShowAllObjects);
    connect(duplicateButton, &QPushButton::clicked, this,
            &MainWindow::onDuplicateObject);
    connect(renameButton, &QPushButton::clicked, this,
            &MainWindow::onRenameObject);
    connect(deleteButton, &QPushButton::clicked, this,
            &MainWindow::onDeleteObject);
    connect(resetTransformButton, &QPushButton::clicked,
            this, &MainWindow::onResetTransform);

    dock->setWidget(panel);
    addDockWidget(Qt::RightDockWidgetArea, dock);

    refreshObjectList();
}

void MainWindow::refreshObjectList() {
    if (!m_rhiWidget || !m_objectTree || m_updatingObjectUi) {
        return;
    }

    const QString source = m_rhiWidget->sourceLabel();
    const int meshCount = m_rhiWidget->meshCount();
    if (m_paramsSource != source) {
        m_paramsSource = source;
        m_meshParams.clear();
        for (int i = 0; i < meshCount; ++i) {
            m_meshParams.append(MeshParams());
        }
        m_committedParams = m_meshParams;
        m_nodeCommittedParams.clear();
        m_selectedNode = -1;
        m_undoStack->clear();
        m_objectStamps.clear();
        m_lastObjectSnapshots.clear();
    } else if (m_meshParams.size() != meshCount) {
        // 编辑操作（删除/复制/撤销）后按当前对象变换重建参数，保留撤销历史
        m_meshParams.resize(meshCount);
        for (int i = 0; i < meshCount; ++i) {
            m_meshParams[i] = decomposeParams(m_rhiWidget->meshTransform(i));
        }
        m_committedParams = m_meshParams;
    }

    m_updatingObjectUi = true;
    m_objectTree->clear();

    const int nodeCount = m_rhiWidget->sceneNodeCount();
    QVector<QTreeWidgetItem*> nodeItems(nodeCount, nullptr);
    const QIcon nodeIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon meshIcon = style()->standardIcon(QStyle::SP_FileIcon);

    for (int node = 0; node < nodeCount; ++node) {
        auto* item = new QTreeWidgetItem();
        item->setText(0, m_rhiWidget->sceneNodeName(node));
        item->setIcon(0, nodeIcon);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setData(0, TreeItemTypeRole, TreeItemNode);
        item->setData(0, TreeItemIndexRole, node);
        const int state = m_rhiWidget->sceneNodeVisibleState(node);
        item->setCheckState(0, state == 1   ? Qt::Checked
                               : state == 0 ? Qt::Unchecked
                                            : Qt::PartiallyChecked);

        const int parent = m_rhiWidget->sceneNodeParent(node);
        if (parent >= 0 && parent < nodeItems.size() && nodeItems[parent]) {
            nodeItems[parent]->addChild(item);
        } else {
            m_objectTree->addTopLevelItem(item);
        }
        nodeItems[node] = item;
    }

    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        auto* item = new QTreeWidgetItem();
        item->setText(0, m_rhiWidget->meshName(i));
        item->setIcon(0, meshIcon);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setData(0, TreeItemTypeRole, TreeItemMesh);
        item->setData(0, TreeItemIndexRole, i);
        item->setCheckState(0, m_rhiWidget->isMeshVisible(i) ? Qt::Checked
                                                             : Qt::Unchecked);
        const int node = m_rhiWidget->meshLeafNode(i);
        if (node >= 0 && node < nodeItems.size() && nodeItems[node]) {
            nodeItems[node]->addChild(item);
        } else {
            m_objectTree->addTopLevelItem(item);
        }
    }
    m_updatingObjectUi = false;

    m_objectTree->expandAll();
    if (m_objectSearch && !m_objectSearch->text().isEmpty()) {
        applyObjectFilter(m_objectSearch->text());
    }
    syncObjectSelectionFromView();
}

void MainWindow::syncObjectSelectionFromView() {
    if (!m_objectTree || !m_rhiWidget) {
        return;
    }
    const QVector<int> selected = m_rhiWidget->selectedMeshes();

    m_updatingObjectUi = true;

    QVector<bool> covered(m_rhiWidget->meshCount(), false);
    std::function<void(QTreeWidgetItem*)> mark =
        [&](QTreeWidgetItem* item) {
            const int type = item->data(0, TreeItemTypeRole).toInt();
            if (type == TreeItemNode) {
                const int node = item->data(0, TreeItemIndexRole).toInt();
                const QVector<int> meshes = m_rhiWidget->sceneNodeMeshes(node);
                bool allSelected = !meshes.isEmpty();
                for (int index : meshes) {
                    if (!selected.contains(index)) {
                        allSelected = false;
                        break;
                    }
                }
                if (allSelected) {
                    item->setSelected(true);
                    for (int index : meshes) {
                        covered[index] = true;
                    }
                    return;  // 子树已被父节点覆盖，不再下探
                }
                item->setSelected(false);
                for (int child = 0; child < item->childCount(); ++child) {
                    mark(item->child(child));
                }
                return;
            }

            const int index = item->data(0, TreeItemIndexRole).toInt();
            const bool isSelected =
                index >= 0 && index < covered.size() &&
                selected.contains(index) && !covered[index];
            item->setSelected(isSelected);
            if (isSelected) {
                covered[index] = true;
            }
        };

    for (int i = 0; i < m_objectTree->topLevelItemCount(); ++i) {
        mark(m_objectTree->topLevelItem(i));
    }

    const QList<QTreeWidgetItem*> items = m_objectTree->selectedItems();
    m_selectedNode = -1;
    if (items.size() == 1 &&
        items.first()->data(0, TreeItemTypeRole).toInt() == TreeItemNode) {
        m_selectedNode = items.first()->data(0, TreeItemIndexRole).toInt();
    }
    m_updatingObjectUi = false;
    // 选中变化后世界空间编辑的撤销基线失效
    m_worldEditBefore.clear();
    m_worldEditBase.clear();
    m_worldNodeEditActive = false;
    updateTransformUi();
}

QVector<int> MainWindow::treeSelectionMeshIndices() const {
    QVector<int> result;
    if (!m_objectTree || !m_rhiWidget) {
        return result;
    }
    for (QTreeWidgetItem* item : m_objectTree->selectedItems()) {
        const int type = item->data(0, TreeItemTypeRole).toInt();
        const int index = item->data(0, TreeItemIndexRole).toInt();
        if (type == TreeItemNode) {
            for (int mesh : m_rhiWidget->sceneNodeMeshes(index)) {
                if (!result.contains(mesh)) {
                    result.append(mesh);
                }
            }
        } else if (index >= 0 && !result.contains(index)) {
            result.append(index);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

void MainWindow::onObjectSearchChanged(const QString& text) {
    applyObjectFilter(text);
}

void MainWindow::applyObjectFilter(const QString& text) {
    if (!m_objectTree) {
        return;
    }
    const QString needle = text.trimmed();
    std::function<bool(QTreeWidgetItem*)> filter =
        [&](QTreeWidgetItem* item) {
            const bool selfMatch =
                needle.isEmpty() ||
                item->text(0).contains(needle, Qt::CaseInsensitive);
            bool childMatch = false;
            for (int i = 0; i < item->childCount(); ++i) {
                if (filter(item->child(i))) {
                    childMatch = true;
                }
            }
            const bool show = selfMatch || childMatch;
            item->setHidden(!show);
            if (childMatch && !needle.isEmpty()) {
                item->setExpanded(true);
            }
            return show;
        };
    for (int i = 0; i < m_objectTree->topLevelItemCount(); ++i) {
        filter(m_objectTree->topLevelItem(i));
    }
}

QVector<MainWindow::MeshEditState> MainWindow::captureMeshStates(
    const QVector<int>& indices) const {
    QVector<MeshEditState> states;
    if (!m_rhiWidget) {
        return states;
    }
    states.reserve(indices.size());
    for (int index : indices) {
        if (index < 0 || index >= m_rhiWidget->meshCount()) {
            continue;
        }
        MeshEditState state;
        state.index = index;
        state.name = m_rhiWidget->meshName(index);
        state.visible = m_rhiWidget->isMeshVisible(index);
        state.transform = m_rhiWidget->meshTransform(index);
        state.material = m_rhiWidget->meshMaterial(index);
        states.append(state);
    }
    return states;
}

void MainWindow::pushMeshStateCommand(
    const QVector<MeshEditState>& before, const QString& text) {
    if (!m_rhiWidget || before.isEmpty()) {
        return;
    }
    QVector<int> indices;
    indices.reserve(before.size());
    for (const MeshEditState& state : before) {
        indices.append(state.index);
    }
    const QVector<MeshEditState> after = captureMeshStates(indices);
    QVector<MeshEditState> changedBefore;
    QVector<MeshEditState> changedAfter;
    for (int i = 0; i < before.size() && i < after.size(); ++i) {
        if (!sameMeshState(before[i], after[i])) {
            changedBefore.append(before[i]);
            changedAfter.append(after[i]);
        }
    }
    if (changedBefore.isEmpty()) {
        return;
    }
    m_undoStack->push(
        new MeshStateCommand(this, changedBefore, changedAfter, text));
}

void MainWindow::applyMeshEditStates(const QVector<MeshEditState>& states) {
    if (!m_rhiWidget) {
        return;
    }
    // 撤销/重做会直接改写状态，世界空间编辑基线不再有效
    m_worldEditBefore.clear();
    m_worldEditBase.clear();
    m_worldNodeEditActive = false;
    m_updatingObjectUi = true;
    for (const MeshEditState& state : states) {
        if (state.index < 0 || state.index >= m_rhiWidget->meshCount()) {
            continue;
        }
        if (m_rhiWidget->meshName(state.index) != state.name) {
            m_rhiWidget->renameMeshAt(state.index, state.name);
        }
        if (m_rhiWidget->isMeshVisible(state.index) != state.visible) {
            m_rhiWidget->setMeshVisible(state.index, state.visible);
        }
        if (m_rhiWidget->meshTransform(state.index) != state.transform) {
            m_rhiWidget->setMeshTransform(state.index, state.transform);
        }
        if (!sameMaterial(m_rhiWidget->meshMaterial(state.index),
                          state.material)) {
            m_rhiWidget->setMeshMaterial(state.index, state.material);
        }
    }
    m_updatingObjectUi = false;
    rebuildMeshParamsFromWidget();
    refreshObjectList();
    updateTransformUi();
}

void MainWindow::rebuildMeshParamsFromWidget() {
    if (!m_rhiWidget) {
        return;
    }
    const int count = m_rhiWidget->meshCount();
    m_meshParams.resize(count);
    for (int i = 0; i < count; ++i) {
        m_meshParams[i] = decomposeParams(m_rhiWidget->meshTransform(i));
    }
    m_committedParams = m_meshParams;
}

void MainWindow::deleteMeshes(const QVector<int>& indices) {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> sorted;
    for (int index : indices) {
        if (index >= 0 && index < m_rhiWidget->meshCount() &&
            !sorted.contains(index)) {
            sorted.append(index);
        }
    }
    std::sort(sorted.begin(), sorted.end(), [](int a, int b) { return a > b; });

    m_updatingObjectUi = true;
    for (int index : sorted) {
        m_rhiWidget->removeMeshAt(index);
    }
    m_updatingObjectUi = false;
    rebuildMeshParamsFromWidget();
    refreshObjectList();
}

void MainWindow::restoreMeshSnapshots(
    const QVector<MeshSnapshot>& snapshots, const QVector<int>& selection) {
    if (!m_rhiWidget || snapshots.isEmpty()) {
        return;
    }
    m_updatingObjectUi = true;
    for (const MeshSnapshot& snapshot : snapshots) {
        if (!m_rhiWidget->insertMeshAt(snapshot.index, snapshot.base,
                                       snapshot.name, snapshot.node,
                                       snapshot.local, snapshot.visible)) {
            continue;
        }
        m_rhiWidget->setMeshMaterial(snapshot.index, snapshot.material);
    }
    m_rhiWidget->setSelectedMeshes(selection);
    m_updatingObjectUi = false;
    rebuildMeshParamsFromWidget();
    refreshObjectList();
}

QVector<int> MainWindow::duplicateMeshes(const QVector<int>& indices) {
    QVector<int> copies;
    if (!m_rhiWidget) {
        return copies;
    }
    QVector<int> sorted;
    for (int index : indices) {
        if (index >= 0 && index < m_rhiWidget->meshCount() &&
            !sorted.contains(index)) {
            sorted.append(index);
        }
    }
    std::sort(sorted.begin(), sorted.end());

    int offset = 0;
    m_updatingObjectUi = true;
    for (int original : sorted) {
        const int copyIndex = m_rhiWidget->duplicateMeshAt(original + offset);
        if (copyIndex >= 0) {
            copies.append(copyIndex);
            ++offset;
        }
    }
    m_updatingObjectUi = false;
    if (!copies.isEmpty()) {
        m_rhiWidget->setSelectedMeshes(copies);
        rebuildMeshParamsFromWidget();
        refreshObjectList();
    }
    return copies;
}

void MainWindow::updateTransformUi() {
    if (!m_rhiWidget) {
        return;
    }

    m_rhiWidget->setGizmoNode(m_selectedNode);
    m_updatingObjectUi = true;
    if (m_selectedNode >= 0) {
        if (!m_nodeCommittedParams.contains(m_selectedNode)) {
            m_nodeCommittedParams.insert(
                m_selectedNode,
                decomposeParams(m_rhiWidget->sceneNodeTransform(m_selectedNode)));
        }
        const MeshParams params = decomposeParams(
            m_transformWorldSpace
                ? m_rhiWidget->sceneNodeWorldTransform(m_selectedNode)
                : m_rhiWidget->sceneNodeTransform(m_selectedNode));
        for (int i = 0; i < 3; ++i) {
            m_translateSpin[i]->setValue(params.translate[i]);
            m_rotateSpin[i]->setValue(params.rotate[i]);
            m_scaleSpin[i]->setValue(params.scale[i]);
        }
        m_objectLabel->setText(
            tr("Node: %1 (%2 objects)")
                .arg(m_rhiWidget->sceneNodeName(m_selectedNode))
                .arg(m_rhiWidget->sceneNodeMeshes(m_selectedNode).size()));
        m_updatingObjectUi = false;
        return;
    }

    const int row = m_rhiWidget->selectedMesh();
    const bool valid = (row >= 0 && row < m_meshParams.size());
    if (valid) {
        MeshParams params = m_meshParams[row];
        if (m_transformWorldSpace) {
            params = decomposeParams(m_rhiWidget->meshWorldTransform(row));
        }
        for (int i = 0; i < 3; ++i) {
            m_translateSpin[i]->setValue(params.translate[i]);
            m_rotateSpin[i]->setValue(params.rotate[i]);
            m_scaleSpin[i]->setValue(params.scale[i]);
        }
        const int count = m_rhiWidget->selectedMeshCount();
        if (count > 1) {
            m_objectLabel->setText(
                tr("Selected: %1 objects (%2)")
                    .arg(count)
                    .arg(m_rhiWidget->meshName(row)));
        } else {
            m_objectLabel->setText(
                tr("Selected: %1").arg(m_rhiWidget->meshName(row)));
        }
    } else {
        for (int i = 0; i < 3; ++i) {
            m_translateSpin[i]->setValue(0.0);
            m_rotateSpin[i]->setValue(0.0);
            m_scaleSpin[i]->setValue(1.0);
        }
        m_objectLabel->setText(tr("No selection"));
    }
    m_updatingObjectUi = false;
}

void MainWindow::syncMeshParams() {
    if (m_meshParams.size() != m_rhiWidget->meshCount()) {
        m_meshParams.resize(m_rhiWidget->meshCount());
    }
}

void MainWindow::onObjectSelectionChanged() {
    if (m_updatingObjectUi || !m_objectTree || !m_rhiWidget) {
        return;
    }

    const QVector<int> indices = treeSelectionMeshIndices();
    const QList<QTreeWidgetItem*> items = m_objectTree->selectedItems();
    m_selectedNode = -1;
    if (items.size() == 1 &&
        items.first()->data(0, TreeItemTypeRole).toInt() == TreeItemNode) {
        m_selectedNode = items.first()->data(0, TreeItemIndexRole).toInt();
    }

    m_updatingObjectUi = true;
    m_rhiWidget->setSelectedMeshes(indices);
    m_updatingObjectUi = false;
    // 选中变化后世界空间编辑的撤销基线失效
    m_worldEditBefore.clear();
    m_worldEditBase.clear();
    m_worldNodeEditActive = false;
    updateTransformUi();
}

void MainWindow::onObjectItemChanged(QTreeWidgetItem* item, int column) {
    Q_UNUSED(column);
    if (m_updatingObjectUi || !item || !m_rhiWidget) {
        return;
    }
    const int type = item->data(0, TreeItemTypeRole).toInt();
    const int index = item->data(0, TreeItemIndexRole).toInt();
    const bool checked = item->checkState(0) != Qt::Unchecked;

    const QVector<int> affected =
        (type == TreeItemNode)
            ? m_rhiWidget->sceneNodeMeshes(index)
            : QVector<int>{index};
    const QVector<MeshEditState> before = captureMeshStates(affected);

    m_updatingObjectUi = true;
    if (type == TreeItemNode) {
        m_rhiWidget->setSceneNodeVisible(index, checked);
    } else {
        m_rhiWidget->setMeshVisible(index, checked);
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, checked ? tr("Show Objects") : tr("Hide Objects"));
    refreshObjectList();
}

void MainWindow::onTransformChanged() {
    if (m_updatingObjectUi || !m_rhiWidget) {
        return;
    }

    if (m_selectedNode >= 0) {
        MeshParams params;
        for (int i = 0; i < 3; ++i) {
            params.translate[i] = float(m_translateSpin[i]->value());
            params.rotate[i] = float(m_rotateSpin[i]->value());
            params.scale[i] = float(m_scaleSpin[i]->value());
        }
        const QMatrix4x4 transform = matrixFromParams(params);

        if (m_transformWorldSpace && !m_worldNodeEditActive) {
            m_worldNodeEditBefore =
                m_rhiWidget->sceneNodeTransform(m_selectedNode);
            m_worldNodeEditActive = true;
        }
        m_updatingObjectUi = true;
        if (m_transformWorldSpace) {
            m_rhiWidget->setSceneNodeWorldTransform(m_selectedNode, transform);
        } else {
            m_rhiWidget->setSceneNodeTransform(m_selectedNode, transform);
        }
        m_updatingObjectUi = false;
        return;
    }

    const int row = m_rhiWidget->selectedMesh();
    if (row < 0 || row >= m_meshParams.size()) {
        return;
    }

    // C3 世界空间编辑：参数按世界变换解释，撤销基线在首次编辑时快照
    if (m_transformWorldSpace) {
        MeshParams worldParams;
        for (int i = 0; i < 3; ++i) {
            worldParams.translate[i] = float(m_translateSpin[i]->value());
            worldParams.rotate[i] = float(m_rotateSpin[i]->value());
            worldParams.scale[i] = float(m_scaleSpin[i]->value());
        }
        const QVector<int> selection = m_rhiWidget->selectedMeshes();
        if (m_worldEditBefore.isEmpty()) {
            m_worldEditBase.clear();
            for (int index : selection) {
                if (index < 0 || index >= m_rhiWidget->meshCount()) {
                    continue;
                }
                MeshEditState state;
                state.index = index;
                state.name = m_rhiWidget->meshName(index);
                state.visible = m_rhiWidget->isMeshVisible(index);
                state.transform = m_rhiWidget->meshTransform(index);
                state.material = m_rhiWidget->meshMaterial(index);
                m_worldEditBefore.append(state);
                m_worldEditBase.append(
                    decomposeParams(m_rhiWidget->meshWorldTransform(index)));
            }
        }
        if (selection.size() > 1 && !m_worldEditBase.isEmpty()) {
            const MeshParams base = m_worldEditBase.first();
            const QVector3D deltaTranslate =
                worldParams.translate - base.translate;
            const QVector3D deltaRotate = worldParams.rotate - base.rotate;
            QVector3D scaleRatio(1.0f, 1.0f, 1.0f);
            for (int i = 0; i < 3; ++i) {
                if (qAbs(base.scale[i]) > 1e-6f) {
                    scaleRatio[i] = worldParams.scale[i] / base.scale[i];
                }
            }
            m_updatingObjectUi = true;
            for (int i = 0; i < selection.size(); ++i) {
                MeshParams target;
                if (selection[i] == row) {
                    target = worldParams;
                } else if (i < m_worldEditBase.size()) {
                    target = m_worldEditBase[i];
                    target.translate += deltaTranslate;
                    target.rotate += deltaRotate;
                    target.scale = QVector3D(
                        target.scale.x() * scaleRatio.x(),
                        target.scale.y() * scaleRatio.y(),
                        target.scale.z() * scaleRatio.z());
                } else {
                    continue;
                }
                m_rhiWidget->setMeshWorldTransform(selection[i],
                                                   matrixFromParams(target));
            }
            m_updatingObjectUi = false;
        } else {
            m_updatingObjectUi = true;
            m_rhiWidget->setMeshWorldTransform(row,
                                               matrixFromParams(worldParams));
            m_updatingObjectUi = false;
        }
        updateTransformUi();
        return;
    }

    // 记录编辑前状态（首个对象的已提交参数作为批量增量的基准）
    if (m_committedParams.size() != m_meshParams.size()) {
        m_committedParams = m_meshParams;
    }

    MeshParams& params = m_meshParams[row];
    for (int i = 0; i < 3; ++i) {
        params.translate[i] = float(m_translateSpin[i]->value());
        params.rotate[i] = float(m_rotateSpin[i]->value());
        params.scale[i] = float(m_scaleSpin[i]->value());
    }

    // C2 批量变换：以首个对象的增量为基准，同时应用到全部选中对象
    const QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.size() > 1) {
        const MeshParams base = m_committedParams[row];
        const QVector3D deltaTranslate = params.translate - base.translate;
        const QVector3D deltaRotate = params.rotate - base.rotate;
        QVector3D scaleRatio(1.0f, 1.0f, 1.0f);
        for (int i = 0; i < 3; ++i) {
            if (qAbs(base.scale[i]) > 1e-6f) {
                scaleRatio[i] = params.scale[i] / base.scale[i];
            }
        }

        m_updatingObjectUi = true;
        for (int index : selection) {
            if (index < 0 || index >= m_meshParams.size()) {
                continue;
            }
            MeshParams target;
            if (index == row) {
                target = params;
            } else {
                target = m_committedParams[index];
                target.translate += deltaTranslate;
                target.rotate += deltaRotate;
                target.scale = QVector3D(
                    target.scale.x() * scaleRatio.x(),
                    target.scale.y() * scaleRatio.y(),
                    target.scale.z() * scaleRatio.z());
            }
            m_meshParams[index] = target;
            m_rhiWidget->setMeshTransform(index, matrixFromParams(target));
        }
        m_updatingObjectUi = false;
        updateTransformUi();
        return;
    }

    m_updatingObjectUi = true;
    m_rhiWidget->setMeshTransform(row, matrixFromParams(params));
    m_updatingObjectUi = false;
    updateTransformUi();
}

void MainWindow::onTransformCommitted() {
    if (m_updatingObjectUi || !m_rhiWidget) {
        return;
    }

    if (m_selectedNode >= 0) {
        if (m_transformWorldSpace) {
            if (!m_worldNodeEditActive) {
                return;
            }
            const QMatrix4x4 before = m_worldNodeEditBefore;
            const QMatrix4x4 after =
                m_rhiWidget->sceneNodeTransform(m_selectedNode);
            m_worldNodeEditActive = false;
            m_nodeCommittedParams[m_selectedNode] = decomposeParams(after);
            if (before != after) {
                m_undoStack->push(new NodeMatrixCommand(
                    this, m_selectedNode, before, after));
            }
            return;
        }
        const MeshParams newParams =
            decomposeParams(m_rhiWidget->sceneNodeTransform(m_selectedNode));
        if (!m_nodeCommittedParams.contains(m_selectedNode)) {
            m_nodeCommittedParams.insert(m_selectedNode, newParams);
            return;
        }
        const MeshParams oldParams = m_nodeCommittedParams.value(m_selectedNode);
        if (oldParams == newParams) {
            return;
        }
        m_nodeCommittedParams[m_selectedNode] = newParams;
        m_undoStack->push(
            new NodeTransformCommand(this, m_selectedNode, oldParams, newParams));
        return;
    }

    // C3 世界空间：用首次编辑时的快照生成一条统一撤销记录
    if (m_transformWorldSpace) {
        if (m_worldEditBefore.isEmpty()) {
            return;
        }
        pushMeshStateCommand(
            m_worldEditBefore,
            tr("Transform %1 Object(s)").arg(m_worldEditBefore.size()));
        m_worldEditBefore.clear();
        m_worldEditBase.clear();
        rebuildMeshParamsFromWidget();
        return;
    }

    // C2 批量变换：一次编辑只产生一条撤销记录（覆盖全部选中对象）
    const QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.size() > 1) {
        if (m_committedParams.size() != m_meshParams.size()) {
            return;
        }
        QVector<MeshEditState> before;
        before.reserve(selection.size());
        for (int index : selection) {
            if (index < 0 || index >= m_meshParams.size()) {
                continue;
            }
            MeshEditState state;
            state.index = index;
            state.name = m_rhiWidget->meshName(index);
            state.visible = m_rhiWidget->isMeshVisible(index);
            state.transform = matrixFromParams(m_committedParams[index]);
            state.material = m_rhiWidget->meshMaterial(index);
            before.append(state);
        }
        pushMeshStateCommand(
            before, tr("Transform %1 Object(s)").arg(selection.size()));
        for (int index : selection) {
            if (index >= 0 && index < m_committedParams.size()) {
                m_committedParams[index] = m_meshParams[index];
            }
        }
        return;
    }

    const int row = m_rhiWidget->selectedMesh();
    if (row < 0 || row >= m_meshParams.size()) {
        return;
    }
    if (m_committedParams.size() != m_meshParams.size()) {
        m_committedParams = m_meshParams;
    }

    const MeshParams oldParams = m_committedParams[row];
    const MeshParams newParams = m_meshParams[row];
    if (oldParams == newParams) {
        return;
    }
    m_undoStack->push(new TransformCommand(this, row, oldParams, newParams));
}

void MainWindow::applyMeshParams(int index, const MeshParams& params) {
    if (!m_rhiWidget || index < 0 || index >= m_rhiWidget->meshCount()) {
        return;
    }

    if (m_meshParams.size() != m_rhiWidget->meshCount()) {
        m_meshParams.resize(m_rhiWidget->meshCount());
    }
    if (m_committedParams.size() != m_meshParams.size()) {
        m_committedParams = m_meshParams;
    }

    m_meshParams[index] = params;
    m_committedParams[index] = params;

    QMatrix4x4 transform;
    transform.translate(params.translate);
    transform.rotate(params.rotate.x(), 1, 0, 0);
    transform.rotate(params.rotate.y(), 0, 1, 0);
    transform.rotate(params.rotate.z(), 0, 0, 1);
    transform.scale(params.scale);

    m_updatingObjectUi = true;
    m_rhiWidget->selectMesh(index);
    m_rhiWidget->setMeshTransform(index, transform);
    m_updatingObjectUi = false;
    syncObjectSelectionFromView();
}

void MainWindow::applyNodeParams(int node, const MeshParams& params) {
    if (!m_rhiWidget || node < 0 || node >= m_rhiWidget->sceneNodeCount()) {
        return;
    }

    QMatrix4x4 transform;
    transform.translate(params.translate);
    transform.rotate(params.rotate.x(), 1, 0, 0);
    transform.rotate(params.rotate.y(), 0, 1, 0);
    transform.rotate(params.rotate.z(), 0, 0, 1);
    transform.scale(params.scale);

    m_updatingObjectUi = true;
    m_rhiWidget->setSceneNodeTransform(node, transform);
    m_updatingObjectUi = false;
    m_nodeCommittedParams[node] = params;
    updateTransformUi();
}

void MainWindow::applyNodeMatrix(int node, const QMatrix4x4& transform) {
    if (!m_rhiWidget || node < 0 || node >= m_rhiWidget->sceneNodeCount()) {
        return;
    }
    m_updatingObjectUi = true;
    m_rhiWidget->setSceneNodeTransform(node, transform);
    m_updatingObjectUi = false;
    m_nodeCommittedParams[node] = decomposeParams(transform);
    updateTransformUi();
}

void MainWindow::onResetTransform() {
    if (!m_rhiWidget) {
        return;
    }

    if (m_selectedNode >= 0) {
        const QMatrix4x4 beforeLocal =
            m_rhiWidget->sceneNodeTransform(m_selectedNode);
        m_updatingObjectUi = true;
        if (m_transformWorldSpace) {
            m_rhiWidget->setSceneNodeWorldTransform(m_selectedNode,
                                                    QMatrix4x4());
        } else {
            m_rhiWidget->resetSceneNodeTransform(m_selectedNode);
        }
        const QMatrix4x4 afterLocal =
            m_rhiWidget->sceneNodeTransform(m_selectedNode);
        m_updatingObjectUi = false;
        m_nodeCommittedParams[m_selectedNode] = decomposeParams(afterLocal);
        if (beforeLocal != afterLocal) {
            if (m_transformWorldSpace) {
                m_undoStack->push(new NodeMatrixCommand(
                    this, m_selectedNode, beforeLocal, afterLocal));
            } else {
                m_undoStack->push(new NodeTransformCommand(
                    this, m_selectedNode, decomposeParams(beforeLocal),
                    MeshParams()));
            }
        }
        updateTransformUi();
        return;
    }

    const QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.isEmpty()) {
        return;
    }
    const QVector<MeshEditState> before = captureMeshStates(selection);
    m_updatingObjectUi = true;
    for (int index : selection) {
        if (index < 0 || index >= m_rhiWidget->meshCount()) {
            continue;
        }
        if (m_transformWorldSpace) {
            m_rhiWidget->setMeshWorldTransform(index, QMatrix4x4());
        } else {
            m_rhiWidget->setMeshTransform(index, QMatrix4x4());
        }
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Reset Transform"));
    rebuildMeshParamsFromWidget();
    refreshObjectList();
}

void MainWindow::onShowAllObjects() {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> all;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        all.append(i);
    }
    const QVector<MeshEditState> before = captureMeshStates(all);
    m_updatingObjectUi = true;
    m_rhiWidget->showAllMeshes(true);
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Show All Objects"));
    refreshObjectList();
}

void MainWindow::onHideAllObjects() {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> all;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        all.append(i);
    }
    const QVector<MeshEditState> before = captureMeshStates(all);
    m_updatingObjectUi = true;
    m_rhiWidget->showAllMeshes(false);
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Hide All Objects"));
    refreshObjectList();
}

void MainWindow::onSwapVisibility() {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> all;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        all.append(i);
    }
    const QVector<MeshEditState> before = captureMeshStates(all);
    m_updatingObjectUi = true;
    m_rhiWidget->swapMeshVisibility();
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Swap Visibility"));
    refreshObjectList();
}

void MainWindow::onShowSelectedObjects(bool visible) {
    if (!m_rhiWidget) {
        return;
    }
    const QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }
    const QVector<MeshEditState> before = captureMeshStates(selection);
    m_updatingObjectUi = true;
    for (int index : selection) {
        m_rhiWidget->setMeshVisible(index, visible);
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, visible ? tr("Show Objects") : tr("Hide Objects"));
    refreshObjectList();
    statusBar()->showMessage(tr("%1 %2 selected object(s)")
            .arg(visible ? tr("Shown") : tr("Hidden"))
            .arg(selection.size()),
        2000);
}

void MainWindow::onColorSelectedObjects() {
    if (!m_rhiWidget) {
        return;
    }
    const QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }

    const Material current = m_rhiWidget->meshMaterial(selection.first());
    const QColor initial = QColor::fromRgbF(
        qBound(0.0f, current.diffuse.x(), 1.0f),
        qBound(0.0f, current.diffuse.y(), 1.0f),
        qBound(0.0f, current.diffuse.z(), 1.0f));
    const QColor color = QColorDialog::getColor(
        initial, this, tr("Assign Color to Selected"));
    if (!color.isValid()) {
        return;
    }

    const QVector<MeshEditState> before = captureMeshStates(selection);
    const QVector3D rgb(float(color.redF()), float(color.greenF()),
                        float(color.blueF()));
    m_updatingObjectUi = true;
    for (int index : selection) {
        setMeshColor(index, rgb);
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Assign Color"));
    refreshObjectList();
    statusBar()->showMessage(tr("Color applied to %1 object(s)").arg(selection.size()), 2000);
}

void MainWindow::onIsolateSelection() {
    if (!m_rhiWidget) {
        return;
    }
    const QVector<int> keep = m_rhiWidget->selectedMeshes();
    if (keep.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }
    QVector<int> all;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        all.append(i);
    }
    const QVector<MeshEditState> before = captureMeshStates(all);
    m_updatingObjectUi = true;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        m_rhiWidget->setMeshVisible(i, keep.contains(i));
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Isolate Objects"));
    refreshObjectList();
    statusBar()->showMessage(tr("Isolated %1 object(s)").arg(keep.size()), 2000);
}

void MainWindow::onShowParentChain() {
    if (!m_rhiWidget || !m_objectTree) {
        return;
    }

    QVector<int> keep;
    for (QTreeWidgetItem* item : m_objectTree->selectedItems()) {
        const int type = item->data(0, TreeItemTypeRole).toInt();
        const int index = item->data(0, TreeItemIndexRole).toInt();
        const int leaf =
            (type == TreeItemNode) ? index : m_rhiWidget->meshLeafNode(index);
        if (leaf < 0) {
            continue;
        }
        for (int node = leaf; node >= 0;
             node = m_rhiWidget->sceneNodeParent(node)) {
            for (int mesh : m_rhiWidget->sceneNodeDirectMeshes(node)) {
                if (!keep.contains(mesh)) {
                    keep.append(mesh);
                }
            }
        }
    }

    if (keep.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }
    QVector<int> all;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        all.append(i);
    }
    const QVector<MeshEditState> before = captureMeshStates(all);
    m_updatingObjectUi = true;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        m_rhiWidget->setMeshVisible(i, keep.contains(i));
    }
    m_updatingObjectUi = false;
    pushMeshStateCommand(before, tr("Show Parent Chain"));
    refreshObjectList();
    statusBar()->showMessage(tr("Showing parent chain with %1 object(s)").arg(keep.size()), 2000);
}

void MainWindow::onManageMeasurements() {
    if (!m_rhiWidget) {
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Annotations & Measurements"));
    dialog.resize(500, 480);
    auto* layout = new QVBoxLayout(&dialog);

    auto* annotationGroup = new QGroupBox(tr("Annotations"), &dialog);
    auto* annotationLayout = new QVBoxLayout(annotationGroup);
    auto* annotationList = new QListWidget(annotationGroup);
    annotationLayout->addWidget(annotationList);
    auto* annotationButtons = new QHBoxLayout();
    auto* deleteAnnotationButton =
        new QPushButton(tr("Delete Selected"), annotationGroup);
    auto* clearAnnotationButton = new QPushButton(tr("Clear All"), annotationGroup);
    annotationButtons->addWidget(deleteAnnotationButton);
    annotationButtons->addWidget(clearAnnotationButton);
    annotationButtons->addStretch();
    annotationLayout->addLayout(annotationButtons);
    layout->addWidget(annotationGroup, 1);

    auto* measurementGroup = new QGroupBox(tr("Measurements"), &dialog);
    auto* measurementLayout = new QVBoxLayout(measurementGroup);
    auto* measurementList = new QListWidget(measurementGroup);
    measurementLayout->addWidget(measurementList);
    auto* measurementButtons = new QHBoxLayout();
    auto* deleteMeasurementButton =
        new QPushButton(tr("Delete Selected"), measurementGroup);
    auto* clearMeasurementButton =
        new QPushButton(tr("Clear All"), measurementGroup);
    measurementButtons->addWidget(deleteMeasurementButton);
    measurementButtons->addWidget(clearMeasurementButton);
    measurementButtons->addStretch();
    measurementLayout->addLayout(measurementButtons);
    layout->addWidget(measurementGroup, 1);

    auto* closeRow = new QHBoxLayout();
    closeRow->addStretch();
    auto* closeButton = new QPushButton(tr("Close"), &dialog);
    closeRow->addWidget(closeButton);
    layout->addLayout(closeRow);

    auto refresh = [this, annotationList, measurementList]() {
        annotationList->clear();
        for (int i = 0; i < m_rhiWidget->annotationCount(); ++i) {
            const QVector3D anchor = m_rhiWidget->annotationAnchor(i);
            annotationList->addItem(
                QString("%1  @ (%2, %3, %4)")
                    .arg(m_rhiWidget->annotationText(i))
                    .arg(double(anchor.x()), 0, 'f', 3)
                    .arg(double(anchor.y()), 0, 'f', 3)
                    .arg(double(anchor.z()), 0, 'f', 3));
        }
        measurementList->clear();
        for (int i = 0; i < m_rhiWidget->measurementCount(); ++i) {
            measurementList->addItem(m_rhiWidget->measurementText(i));
        }
    };

    connect(deleteAnnotationButton, &QPushButton::clicked, &dialog,
            [this, annotationList, refresh]() {
                const int row = annotationList->currentRow();
                if (row >= 0) {
                    m_rhiWidget->removeAnnotation(row);
                    refresh();
                }
            });
    connect(clearAnnotationButton, &QPushButton::clicked, &dialog,
            [this, annotationList, refresh]() {
                m_rhiWidget->clearAnnotations();
                refresh();
            });
    connect(deleteMeasurementButton, &QPushButton::clicked, &dialog,
            [this, measurementList, refresh]() {
                const int row = measurementList->currentRow();
                if (row >= 0) {
                    m_rhiWidget->removeMeasurement(row);
                    refresh();
                }
            });
    connect(clearMeasurementButton, &QPushButton::clicked, &dialog,
            [this, measurementList, refresh]() {
                m_rhiWidget->clearMeasurements();
                refresh();
            });
    connect(closeButton, &QPushButton::clicked, &dialog, &QDialog::accept);

    refresh();
    dialog.exec();
}

void MainWindow::onDuplicateObject() {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }
    std::sort(selection.begin(), selection.end());
    m_undoStack->push(new DuplicateMeshesCommand(this, selection));
    statusBar()->showMessage(tr("Duplicated %1 object(s)").arg(selection.size()), 2000);
}

void MainWindow::onRenameObject() {
    if (!m_rhiWidget) {
        return;
    }
    const int index = m_rhiWidget->selectedMesh();
    if (index < 0) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }

    bool ok = false;
    const QString name = QInputDialog::getText(
        this, tr("Rename Object"), tr("Name:"), QLineEdit::Normal,
        m_rhiWidget->meshName(index), &ok);
    if (!ok) {
        return;
    }
    const QVector<MeshEditState> before =
        captureMeshStates(QVector<int>{index});
    if (m_rhiWidget->renameMeshAt(index, name)) {
        pushMeshStateCommand(before, tr("Rename Object"));
        refreshObjectList();
        statusBar()->showMessage(tr("Object renamed"), 2000);
    }
}

void MainWindow::onDeleteObject() {
    if (!m_rhiWidget) {
        return;
    }
    QVector<int> selection = m_rhiWidget->selectedMeshes();
    if (selection.isEmpty()) {
        statusBar()->showMessage(tr("Select an object first"), 2000);
        return;
    }

    std::sort(selection.begin(), selection.end(),
              [](int a, int b) { return a < b; });
    QVector<MeshSnapshot> snapshots;
    snapshots.reserve(selection.size());
    for (int index : selection) {
        if (index < 0 || index >= m_rhiWidget->meshCount()) {
            continue;
        }
        MeshSnapshot snapshot;
        snapshot.index = index;
        snapshot.base = m_rhiWidget->baseMeshAt(index);
        snapshot.name = m_rhiWidget->meshName(index);
        snapshot.node = m_rhiWidget->meshLeafNode(index);
        snapshot.local = m_rhiWidget->meshTransform(index);
        snapshot.visible = m_rhiWidget->isMeshVisible(index);
        snapshot.material = m_rhiWidget->meshMaterial(index);
        snapshots.append(snapshot);
    }
    if (snapshots.isEmpty()) {
        return;
    }
    m_undoStack->push(new DeleteMeshesCommand(this, snapshots, selection));
    statusBar()->showMessage(tr("Deleted %1 object(s)").arg(snapshots.size()), 2000);
}

#ifdef Q_OS_WIN
namespace {

bool writeHkcuString(const QString& subKey, const QString& valueName,
                     const QString& data) {
    HKEY key = nullptr;
    const std::wstring sub = subKey.toStdWString();
    if (RegCreateKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, nullptr, 0,
                        KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring value = data.toStdWString();
    const LONG result = RegSetValueExW(
        key,
        valueName.isEmpty()
            ? nullptr
            : reinterpret_cast<const wchar_t*>(valueName.utf16()),
        0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return result == ERROR_SUCCESS;
}

}  // namespace
#endif

void MainWindow::onFileAssociations() {
#ifndef Q_OS_WIN
    QMessageBox::information(
        this, tr("File Associations"),
        tr("File associations are provided by the platform installer on this OS."));
    return;
#else
    QMessageBox box(this);
    box.setWindowTitle(tr("File Associations"));
    box.setIcon(QMessageBox::Question);
    box.setText(
        "Add ModelViewer to the Windows \"Open with\" list for common 3D "
        "model formats?\n\n"
        "This writes only to HKEY_CURRENT_USER and does not change your "
        "default applications.");
    QPushButton* registerButton =
        box.addButton("Register", QMessageBox::AcceptRole);
    QPushButton* unregisterButton =
        box.addButton("Unregister", QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();

    QAbstractButton* clicked = box.clickedButton();
    if (clicked != registerButton && clicked != unregisterButton) {
        return;
    }
    const bool enable = (clicked == registerButton);
    QString error;
    if (!applyFileAssociations(enable, &error)) {
        QMessageBox::warning(this, tr("File Associations"), error);
        return;
    }
    statusBar()->showMessage(
        enable ? tr("Added to the Windows Open with list")
               : tr("File associations removed"),
        3000);
#endif
}

bool MainWindow::applyFileAssociations(bool enable, QString* error) {
#ifdef Q_OS_WIN
    const QStringList extensions = {
        ".obj", ".stl", ".gltf", ".glb", ".fbx", ".ply", ".dae",
        ".3ds", ".md5mesh", ".pmx", ".x", ".off"};
    const QString appKey = "Software\\Classes\\Applications\\ModelViewer.exe";
    const QString progId = "ModelViewer.Model";
    const QString progKey = "Software\\Classes\\" + progId;

    if (!enable) {
        QSettings settings("HKEY_CURRENT_USER\\Software\\Classes",
                           QSettings::NativeFormat);
        settings.remove("Applications/ModelViewer.exe");
        settings.remove("ModelViewer.Model");
        for (const QString& ext : extensions) {
            settings.remove(ext + "/OpenWithProgids/" + progId);
        }
        settings.sync();
        if (settings.status() != QSettings::NoError) {
            if (error) {
                *error =
                    "Failed to remove HKEY_CURRENT_USER file associations.";
            }
            return false;
        }
        return true;
    }

    const QString exe =
        QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const QString command = "\"" + exe + "\" \"%1\"";
    bool ok = true;

    ok = writeHkcuString(appKey, QString(), "ModelViewer") && ok;
    ok = writeHkcuString(appKey, "FriendlyAppName", "ModelViewer") && ok;
    ok = writeHkcuString(appKey + "\\DefaultIcon", QString(), exe + ",0") && ok;
    ok = writeHkcuString(appKey + "\\shell\\open\\command", QString(),
                         command) && ok;
    for (const QString& ext : extensions) {
        ok = writeHkcuString(appKey + "\\SupportedTypes", ext, QString()) && ok;
    }

    ok = writeHkcuString(progKey, QString(), "ModelViewer 3D Model") && ok;
    ok = writeHkcuString(progKey + "\\DefaultIcon", QString(), exe + ",0") && ok;
    ok = writeHkcuString(progKey + "\\shell\\open\\command", QString(),
                         command) && ok;

    for (const QString& ext : extensions) {
        ok = writeHkcuString(
                 "Software\\Classes\\" + ext + "\\OpenWithProgids", progId,
                 QString()) &&
             ok;
    }

    if (!ok && error) {
        *error = "Failed to write HKEY_CURRENT_USER file associations.";
    }
    return ok;
#else
    Q_UNUSED(enable);
    if (error) {
        *error = "File associations are provided by the platform installer.";
    }
    return false;
#endif
}

void MainWindow::loadGlobalPreferences() {
    QSettings settings;
    const Material defaultMaterial;
    const Light defaultLight;

    auto colorFrom = [](const QVector3D& v) {
        return QColor::fromRgbF(v.x(), v.y(), v.z());
    };
    auto toVector = [](const QColor& c) {
        return QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF()));
    };
    auto readColor = [&settings, &colorFrom, &toVector](
                         const QString& key, const QVector3D& fallback) {
        return toVector(settings.value(key, colorFrom(fallback)).value<QColor>());
    };

    m_prefs = GlobalPreferences();
    m_prefs.renderMode = settings.value("preferences/renderMode", 0).toInt();
    m_prefs.displayStyle =
        settings.value("preferences/displayStyle", 0).toInt();
    m_prefs.msaa = settings.value("preferences/msaa", 1).toInt();
    m_prefs.fxaa = settings.value("preferences/fxaa", false).toBool();
    m_prefs.ao = settings.value("preferences/ao", false).toBool();
    m_prefs.tonemap = settings.value("preferences/tonemap", false).toBool();
    m_prefs.exposure =
        settings.value("preferences/exposure", 0.45).toFloat();
    m_prefs.bloom = settings.value("preferences/bloom", false).toBool();
    m_prefs.vignette = settings.value("preferences/vignette", false).toBool();
    m_prefs.outline = settings.value("preferences/outline", false).toBool();
    m_prefs.bgTop = readColor("preferences/bgTop", m_prefs.bgTop);
    m_prefs.bgBottom = readColor("preferences/bgBottom", m_prefs.bgBottom);
    m_prefs.axis = settings.value("preferences/axis", false).toBool();
    m_prefs.grid = settings.value("preferences/grid", false).toBool();

    m_prefs.material.ambient =
        readColor("preferences/material/ambient", defaultMaterial.ambient);
    m_prefs.material.diffuse =
        readColor("preferences/material/diffuse", defaultMaterial.diffuse);
    m_prefs.material.specular =
        readColor("preferences/material/specular", defaultMaterial.specular);
    m_prefs.material.shininess =
        settings.value("preferences/material/shininess",
                       defaultMaterial.shininess).toFloat();
    m_prefs.material.metallic =
        settings.value("preferences/material/metallic",
                       defaultMaterial.metallic).toFloat();
    m_prefs.material.roughness =
        settings.value("preferences/material/roughness",
                       defaultMaterial.roughness).toFloat();
    m_prefs.material.opacity =
        settings.value("preferences/material/opacity",
                       defaultMaterial.opacity).toFloat();
    m_prefs.material.alphaMode =
        settings.value("preferences/material/alphaMode",
                       defaultMaterial.alphaMode).toInt();
    m_prefs.material.alphaCutoff =
        settings.value("preferences/material/alphaCutoff",
                       defaultMaterial.alphaCutoff).toFloat();
    m_prefs.material.normalScale =
        settings.value("preferences/material/normalScale",
                       defaultMaterial.normalScale).toFloat();
    m_prefs.material.normalFlipY =
        settings.value("preferences/material/normalFlipY",
                       defaultMaterial.normalFlipY).toBool();

    const int lightCount =
        settings.value("preferences/lightCount", 1).toInt();
    m_prefs.lights.clear();
    for (int i = 0; i < lightCount; ++i) {
        const QString prefix = QString("preferences/light%1/").arg(i);
        Light light;
        light.type = LightType(
            settings.value(prefix + "type", int(defaultLight.type)).toInt());
        light.position = QVector3D(
            settings.value(prefix + "px", defaultLight.position.x()).toFloat(),
            settings.value(prefix + "py", defaultLight.position.y()).toFloat(),
            settings.value(prefix + "pz", defaultLight.position.z()).toFloat());
        light.direction = QVector3D(
            settings.value(prefix + "dx", defaultLight.direction.x()).toFloat(),
            settings.value(prefix + "dy", defaultLight.direction.y()).toFloat(),
            settings.value(prefix + "dz", defaultLight.direction.z()).toFloat());
        light.color = QVector3D(
            settings.value(prefix + "cr", defaultLight.color.x()).toFloat(),
            settings.value(prefix + "cg", defaultLight.color.y()).toFloat(),
            settings.value(prefix + "cb", defaultLight.color.z()).toFloat());
        light.intensity =
            settings.value(prefix + "intensity",
                           defaultLight.intensity).toFloat();
        light.range =
            settings.value(prefix + "range", defaultLight.range).toFloat();
        light.innerConeDegrees =
            settings.value(prefix + "inner",
                           defaultLight.innerConeDegrees).toFloat();
        light.outerConeDegrees =
            settings.value(prefix + "outer",
                           defaultLight.outerConeDegrees).toFloat();
        light.enabled =
            settings.value(prefix + "enabled", defaultLight.enabled).toBool();
        light.castShadow =
            settings.value(prefix + "castShadow",
                           defaultLight.castShadow).toBool();
        m_prefs.lights.append(light);
    }
    if (m_prefs.lights.isEmpty()) {
        m_prefs.lights.append(Light());
    }

    const QVariantList clip =
        settings.value("preferences/clipPlane").toList();
    if (clip.size() == 4) {
        m_prefs.clipPlane = QVector4D(clip[0].toFloat(), clip[1].toFloat(),
                                      clip[2].toFloat(), clip[3].toFloat());
    }

    m_prefs.measureUnit =
        settings.value("preferences/measureUnit", 2).toInt();
    m_prefs.gizmoMode = settings.value("preferences/gizmoMode", 0).toInt();
    m_prefs.gizmoLocal =
        settings.value("preferences/gizmoLocal", false).toBool();
    m_prefs.language = settings.value("preferences/language", 0).toInt();
    m_prefs.textureMaxSize =
        settings.value("preferences/textureMaxSize", 0).toInt();
    m_transformWorldSpace =
        settings.value("preferences/transformWorldSpace", false).toBool();
}

MainWindow::GlobalPreferences MainWindow::currentPreferences() const {
    GlobalPreferences prefs = m_prefs;
    if (!m_rhiWidget) {
        return prefs;
    }
    prefs.renderMode = m_rhiWidget->renderMode();
    prefs.displayStyle = m_rhiWidget->displayStyle();
    prefs.msaa = m_rhiWidget->msaaSampleCount();
    prefs.fxaa = m_rhiWidget->isFxaaEnabled();
    prefs.ao = m_rhiWidget->isAoEnabled();
    prefs.tonemap = m_rhiWidget->isToneMappingEnabled();
    prefs.exposure = m_rhiWidget->exposure();
    prefs.bloom = m_rhiWidget->isBloomEnabled();
    prefs.vignette = m_rhiWidget->isVignetteEnabled();
    prefs.outline = m_rhiWidget->isOutlineEnabled();
    prefs.bgTop = m_rhiWidget->backgroundTopColor();
    prefs.bgBottom = m_rhiWidget->backgroundBottomColor();
    prefs.axis = m_rhiWidget->isAxisVisible();
    prefs.grid = m_rhiWidget->isGridVisible();
    prefs.clipPlane = m_rhiWidget->clippingPlane();
    prefs.material = m_rhiWidget->getMaterial();
    prefs.lights = m_rhiWidget->lights();
    prefs.measureUnit = m_rhiWidget->measureUnit();
    prefs.gizmoMode = int(m_rhiWidget->gizmoMode());
    prefs.gizmoLocal = m_rhiWidget->isGizmoLocalSpace();
    prefs.textureMaxSize = m_rhiWidget->textureMaxSize();
    return prefs;
}

void MainWindow::saveGlobalPreferences() {
    m_prefs = currentPreferences();
    QSettings settings;
    auto colorOf = [](const QVector3D& v) {
        return QColor::fromRgbF(v.x(), v.y(), v.z());
    };
    settings.setValue("preferences/renderMode", m_prefs.renderMode);
    settings.setValue("preferences/displayStyle", m_prefs.displayStyle);
    settings.setValue("preferences/msaa", m_prefs.msaa);
    settings.setValue("preferences/fxaa", m_prefs.fxaa);
    settings.setValue("preferences/ao", m_prefs.ao);
    settings.setValue("preferences/tonemap", m_prefs.tonemap);
    settings.setValue("preferences/exposure", double(m_prefs.exposure));
    settings.setValue("preferences/bloom", m_prefs.bloom);
    settings.setValue("preferences/vignette", m_prefs.vignette);
    settings.setValue("preferences/outline", m_prefs.outline);
    settings.setValue("preferences/bgTop", colorOf(m_prefs.bgTop));
    settings.setValue("preferences/bgBottom", colorOf(m_prefs.bgBottom));
    settings.setValue("preferences/axis", m_prefs.axis);
    settings.setValue("preferences/grid", m_prefs.grid);
    settings.setValue("preferences/clipPlane",
                      QVariantList{double(m_prefs.clipPlane.x()),
                                   double(m_prefs.clipPlane.y()),
                                   double(m_prefs.clipPlane.z()),
                                   double(m_prefs.clipPlane.w())});

    settings.setValue("preferences/material/ambient", colorOf(m_prefs.material.ambient));
    settings.setValue("preferences/material/diffuse", colorOf(m_prefs.material.diffuse));
    settings.setValue("preferences/material/specular", colorOf(m_prefs.material.specular));
    settings.setValue("preferences/material/shininess", double(m_prefs.material.shininess));
    settings.setValue("preferences/material/metallic", double(m_prefs.material.metallic));
    settings.setValue("preferences/material/roughness", double(m_prefs.material.roughness));
    settings.setValue("preferences/material/opacity", double(m_prefs.material.opacity));
    settings.setValue("preferences/material/alphaMode", m_prefs.material.alphaMode);
    settings.setValue("preferences/material/alphaCutoff", double(m_prefs.material.alphaCutoff));
    settings.setValue("preferences/material/normalScale", double(m_prefs.material.normalScale));
    settings.setValue("preferences/material/normalFlipY", m_prefs.material.normalFlipY);

    settings.setValue("preferences/lightCount", m_prefs.lights.size());
    for (int i = 0; i < m_prefs.lights.size(); ++i) {
        const Light& light = m_prefs.lights[i];
        const QString prefix = QString("preferences/light%1/").arg(i);
        settings.setValue(prefix + "type", int(light.type));
        settings.setValue(prefix + "px", double(light.position.x()));
        settings.setValue(prefix + "py", double(light.position.y()));
        settings.setValue(prefix + "pz", double(light.position.z()));
        settings.setValue(prefix + "dx", double(light.direction.x()));
        settings.setValue(prefix + "dy", double(light.direction.y()));
        settings.setValue(prefix + "dz", double(light.direction.z()));
        settings.setValue(prefix + "cr", double(light.color.x()));
        settings.setValue(prefix + "cg", double(light.color.y()));
        settings.setValue(prefix + "cb", double(light.color.z()));
        settings.setValue(prefix + "intensity", double(light.intensity));
        settings.setValue(prefix + "range", double(light.range));
        settings.setValue(prefix + "inner", double(light.innerConeDegrees));
        settings.setValue(prefix + "outer", double(light.outerConeDegrees));
        settings.setValue(prefix + "enabled", light.enabled);
        settings.setValue(prefix + "castShadow", light.castShadow);
    }

    settings.setValue("preferences/measureUnit", m_prefs.measureUnit);
    settings.setValue("preferences/gizmoMode", m_prefs.gizmoMode);
    settings.setValue("preferences/gizmoLocal", m_prefs.gizmoLocal);
    settings.setValue("preferences/language", m_prefs.language);
    settings.setValue("preferences/textureMaxSize", m_prefs.textureMaxSize);
    settings.setValue("preferences/transformWorldSpace", m_transformWorldSpace);
    settings.sync();
}

void MainWindow::applyGlobalPreferences(RhiWidget* view) {
    if (!view) {
        return;
    }
    view->setRenderMode(m_prefs.renderMode);
    view->setDisplayStyle(m_prefs.displayStyle);
    view->setMsaaSampleCount(m_prefs.msaa);
    view->setTextureMaxSize(m_prefs.textureMaxSize);
    view->setPostProcessing(m_prefs.fxaa, m_prefs.ao);
    view->setToneMapping(m_prefs.tonemap);
    view->setExposure(m_prefs.exposure);
    view->setBloomEnabled(m_prefs.bloom);
    view->setVignetteEnabled(m_prefs.vignette);
    view->setOutlineEnabled(m_prefs.outline);
    view->setBackgroundColors(m_prefs.bgTop, m_prefs.bgBottom);
    view->setAxisVisible(m_prefs.axis);
    view->setGridVisible(m_prefs.grid);
    view->setClippingPlane(m_prefs.clipPlane);
    view->setMaterial(m_prefs.material);
    view->setLights(m_prefs.lights);
    view->setMeasureUnit(m_prefs.measureUnit);
    view->setGizmoMode(
        RhiWidget::GizmoMode(qBound(0, m_prefs.gizmoMode, 2)));
    view->setGizmoLocalSpace(m_prefs.gizmoLocal);
}

void MainWindow::onPreferences() {
    if (!m_rhiWidget) {
        return;
    }
    const GlobalPreferences current = currentPreferences();
    PreferencesDialog dialog(
        current, this, [this]() { onMaterialSettings(); },
        [this]() { onLightSettings(); });
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    GlobalPreferences prefs = dialog.preferences();
    m_rhiWidget->setRenderMode(prefs.renderMode);
    m_rhiWidget->setDisplayStyle(prefs.displayStyle);
    m_rhiWidget->setMsaaSampleCount(prefs.msaa);
    m_rhiWidget->setPostProcessing(prefs.fxaa, prefs.ao);
    m_rhiWidget->setToneMapping(prefs.tonemap);
    m_rhiWidget->setExposure(prefs.exposure);
    m_rhiWidget->setBloomEnabled(prefs.bloom);
    m_rhiWidget->setVignetteEnabled(prefs.vignette);
    m_rhiWidget->setOutlineEnabled(prefs.outline);
    m_rhiWidget->setBackgroundColors(prefs.bgTop, prefs.bgBottom);
    m_rhiWidget->setAxisVisible(prefs.axis);
    m_rhiWidget->setGridVisible(prefs.grid);
    m_rhiWidget->setMeasureUnit(prefs.measureUnit);
    m_rhiWidget->setGizmoMode(
        RhiWidget::GizmoMode(qBound(0, prefs.gizmoMode, 2)));
    m_rhiWidget->setGizmoLocalSpace(prefs.gizmoLocal);

    prefs.material = m_rhiWidget->getMaterial();
    prefs.lights = m_rhiWidget->lights();
    prefs.clipPlane = m_rhiWidget->clippingPlane();
    m_prefs = prefs;
    saveGlobalPreferences();
    syncUiToCurrentDocument();

    if (prefs.language != current.language) {
        QMessageBox::information(
            this, tr("Language"),
            tr("The language change takes effect after restarting ModelViewer."));
    }
}

void MainWindow::onExportDiagnosticPackage() {
    const QString suggested =
        QString("ModelViewer_diagnostics_%1.zip")
            .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Export Diagnostic Package"), suggested,
        "Zip Archives (*.zip);;All Files (*)");
    if (path.isEmpty()) {
        return;
    }
    if (saveDiagnosticPackage(path)) {
        QMessageBox::information(
            this, tr("Export Diagnostic Package"),
            tr("Package saved:\n%1\n\nLog file:\n%2")
                .arg(path, Log::logFilePath()));
    } else {
        QMessageBox::warning(this, tr("Export Diagnostic Package"),
                             tr("Failed to write package:\n%1").arg(path));
    }
}

QAction* MainWindow::modeAction(int mode) const {
    for (QAction* action : m_modeActions) {
        if (action->data().toInt() == mode) {
            return action;
        }
    }
    return nullptr;
}

void MainWindow::setRenderMode(int mode) {
    setRenderModeInternal(mode);
}

void MainWindow::setRenderModeInternal(int mode) {
    if (QAction* action = modeAction(mode)) {
        if (!action->isChecked()) {
            const QSignalBlocker blocker(action);
            action->setChecked(true);
        }
    }

    m_rhiWidget->setRenderMode(mode);
    statusBar()->showMessage(tr("Render mode: ") + modeName(mode));
}

void MainWindow::toggleRenderMode(int mode) {
    if (!m_rhiWidget) {
        return;
    }
    QAction* action = modeAction(mode);
    if (action && action->isChecked()) {
        setRenderModeInternal(0);
    } else {
        setRenderModeInternal(mode);
    }
}

void MainWindow::applyDisplayStyle(int style) {
    if (m_displayGroup) {
        for (QAction* action : m_displayGroup->actions()) {
            if (action->data().toInt() == style) {
                const QSignalBlocker blocker(action);
                action->setChecked(true);
                break;
            }
        }
    }
    m_rhiWidget->setDisplayStyle(style);
    statusBar()->showMessage(tr("Display style: ") + displayStyleName(style), 2000);
}

void MainWindow::setMultiView(bool enabled) {
    if (m_actionMultiView) {
        const QSignalBlocker blocker(m_actionMultiView);
        m_actionMultiView->setChecked(enabled);
    }
    m_rhiWidget->setMultiView(enabled);
}

void MainWindow::setAxisVisible(bool visible) {
    if (m_actionAxis) {
        const QSignalBlocker blocker(m_actionAxis);
        m_actionAxis->setChecked(visible);
    }
    m_rhiWidget->setAxisVisible(visible);
}

void MainWindow::setGridVisible(bool visible) {
    if (m_actionGrid) {
        const QSignalBlocker blocker(m_actionGrid);
        m_actionGrid->setChecked(visible);
    }
    m_rhiWidget->setGridVisible(visible);
}

void MainWindow::setMsaa(int samples) {
    m_rhiWidget->setMsaaSampleCount(samples);
    statusBar()->showMessage(
        samples <= 1 ? QString("MSAA: off")
                     : QString("MSAA: %1x").arg(samples),
        2000);
}

void MainWindow::setFxaaEnabled(bool enabled) {
    if (m_actionFxaa) {
        const QSignalBlocker blocker(m_actionFxaa);
        m_actionFxaa->setChecked(enabled);
    }
    m_rhiWidget->setPostProcessing(enabled, m_rhiWidget->isAoEnabled());
    statusBar()->showMessage(enabled ? tr("FXAA: on") : tr("FXAA: off"), 2000);
}

void MainWindow::setAoEnabled(bool enabled) {
    if (m_actionAo) {
        const QSignalBlocker blocker(m_actionAo);
        m_actionAo->setChecked(enabled);
    }
    m_rhiWidget->setPostProcessing(m_rhiWidget->isFxaaEnabled(), enabled);
    statusBar()->showMessage(enabled ? tr("Depth AO: on") : tr("Depth AO: off"), 2000);
}

void MainWindow::setToneMappingEnabled(bool enabled) {
    if (m_actionTonemap) {
        const QSignalBlocker blocker(m_actionTonemap);
        m_actionTonemap->setChecked(enabled);
    }
    m_rhiWidget->setToneMapping(enabled);

    // 色调映射开启后会强制关闭 MSAA，这里同步一下 MSAA 菜单的显示状态
    if (enabled && m_rhiWidget->msaaSampleCount() != 1) {
        m_rhiWidget->setMsaaSampleCount(1);
    }

    statusBar()->showMessage(enabled ? tr("Tone mapping (ACES): on")
                                     : tr("Tone mapping (ACES): off"),
                             2000);
}

bool MainWindow::isToneMappingEnabled() const {
    return m_rhiWidget && m_rhiWidget->isToneMappingEnabled();
}

void MainWindow::setExposure(float exposure) {
    if (m_rhiWidget) {
        m_rhiWidget->setExposure(exposure);
    }
}

QString MainWindow::renderStatsText() const {
    return m_rhiWidget ? m_rhiWidget->renderStatsText() : QString();
}

bool MainWindow::hasAnimation() const {
    return m_rhiWidget && m_rhiWidget->animationCount() > 0;
}

int MainWindow::animationCount() const {
    return m_rhiWidget ? m_rhiWidget->animationCount() : 0;
}

void MainWindow::playAnimation(int index) {
    if (m_rhiWidget && m_rhiWidget->animationCount() > 0) {
        m_rhiWidget->playAnimation(
            index < 0 ? qMax(0, m_rhiWidget->currentAnimation()) : index);
    }
}

void MainWindow::pauseAnimation() {
    if (m_rhiWidget) {
        m_rhiWidget->pauseAnimation();
    }
}

void MainWindow::stopAnimation() {
    if (m_rhiWidget) {
        m_rhiWidget->stopAnimation();
    }
}

void MainWindow::setAnimationTime(float seconds) {
    if (m_rhiWidget) {
        m_rhiWidget->setAnimationTime(seconds);
    }
}

QString MainWindow::animationName(int index) const {
    return m_rhiWidget ? m_rhiWidget->animationName(index) : QString();
}

QJsonObject MainWindow::captureSceneState() const {
    QJsonObject root;
    root.insert("version", 1);

    if (!m_rhiWidget) {
        return root;
    }

    root.insert("source", m_rhiWidget->sourceLabel());
    root.insert("renderMode", m_rhiWidget->renderMode());
    root.insert("displayStyle", m_rhiWidget->displayStyle());
    root.insert("multiView", m_rhiWidget->isMultiView());
    root.insert("axis", m_rhiWidget->isAxisVisible());
    root.insert("grid", m_rhiWidget->isGridVisible());
    root.insert("msaa", m_rhiWidget->msaaSampleCount());
    root.insert("fxaa", m_rhiWidget->isFxaaEnabled());
    root.insert("ao", m_rhiWidget->isAoEnabled());

    QJsonArray bgTop;
    const QVector3D topColor = m_rhiWidget->backgroundTopColor();
    bgTop.append(topColor.x());
    bgTop.append(topColor.y());
    bgTop.append(topColor.z());
    QJsonArray bgBottom;
    const QVector3D bottomColor = m_rhiWidget->backgroundBottomColor();
    bgBottom.append(bottomColor.x());
    bgBottom.append(bottomColor.y());
    bgBottom.append(bottomColor.z());
    QJsonObject background;
    background.insert("top", bgTop);
    background.insert("bottom", bgBottom);
    root.insert("background", background);

    QJsonArray clipArray;
    const QVector4D clip = m_rhiWidget->clippingPlane();
    clipArray.append(clip.x());
    clipArray.append(clip.y());
    clipArray.append(clip.z());
    clipArray.append(clip.w());
    root.insert("clipPlane", clipArray);

    QJsonObject environment;
    environment.insert("source", m_rhiWidget->environmentSource());
    environment.insert("intensity", double(m_rhiWidget->environmentIntensity()));
    environment.insert("rotation",
                       double(m_rhiWidget->environmentRotationDegrees()));
    root.insert("environment", environment);

    const Camera& camera = m_rhiWidget->getCamera();
    QJsonObject cameraObject;
    auto vecToArray = [](const QVector3D& v) {
        QJsonArray array;
        array.append(v.x());
        array.append(v.y());
        array.append(v.z());
        return array;
    };
    cameraObject.insert("eye", vecToArray(camera.position()));
    cameraObject.insert("target", vecToArray(camera.target()));
    cameraObject.insert("up", vecToArray(camera.upDirection()));
    cameraObject.insert("orthographic", m_rhiWidget->isOrthographic());
    root.insert("camera", cameraObject);

    QJsonObject animation;
    animation.insert("clip", m_rhiWidget->currentAnimation());
    animation.insert("time", m_rhiWidget->animationTime());
    root.insert("animation", animation);

    QJsonArray objects;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        QJsonObject object;
        object.insert("name", m_rhiWidget->meshName(i));
        object.insert("visible", m_rhiWidget->isMeshVisible(i));

        const QMatrix4x4 transform = m_rhiWidget->meshTransform(i);
        QJsonArray matrix;
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                matrix.append(transform(row, column));
            }
        }
        object.insert("transform", matrix);

        const Material material = m_rhiWidget->meshMaterial(i);
        QJsonArray color;
        color.append(material.diffuse.x());
        color.append(material.diffuse.y());
        color.append(material.diffuse.z());
        object.insert("color", color);
        // 透明度随场景状态一起保存，否则重开/协作后透明效果会丢失
        object.insert("opacity", double(material.opacity));
        object.insert("alphaMode", material.alphaMode);
        object.insert("alphaCutoff", double(material.alphaCutoff));
        object.insert("normalScale", double(material.normalScale));
        object.insert("normalFlipY", material.normalFlipY);
        object.insert("stamp",
                      double(m_objectStamps.value(object.value("name").toString(),
                                                 0)));

        objects.append(object);
    }
    root.insert("objects", objects);

    // 场景层级节点局部变换（旧文件缺省时按单位阵处理）
    QJsonArray nodeTransforms;
    for (int node = 0; node < m_rhiWidget->sceneNodeCount(); ++node) {
        const QMatrix4x4 transform = m_rhiWidget->sceneNodeTransform(node);
        QJsonArray matrix;
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                matrix.append(transform(row, column));
            }
        }
        nodeTransforms.append(matrix);
    }
    root.insert("nodeTransforms", nodeTransforms);

    // 后期、阴影、灯光与测量/标注状态
    root.insert("tonemapping", m_rhiWidget->isToneMappingEnabled());
    root.insert("exposure", double(m_rhiWidget->exposure()));
    root.insert("bloom", m_rhiWidget->isBloomEnabled());
    root.insert("bloomIntensity", double(m_rhiWidget->bloomIntensity()));
    root.insert("vignette", m_rhiWidget->isVignetteEnabled());
    root.insert("outline", m_rhiWidget->isOutlineEnabled());
    root.insert("shadowResolution", m_rhiWidget->shadowMapResolution());
    root.insert("shadowSoftness", double(m_rhiWidget->shadowSoftness()));
    root.insert("shadowDebug", m_rhiWidget->isShadowDebugView());

    QJsonArray lights;
    for (const Light& light : m_rhiWidget->lights()) {
        QJsonObject entry;
        entry.insert("type", int(light.type));
        entry.insert("position", vecToArray(light.position));
        entry.insert("direction", vecToArray(light.direction));
        entry.insert("color", vecToArray(light.color));
        entry.insert("intensity", double(light.intensity));
        entry.insert("range", double(light.range));
        entry.insert("innerCone", double(light.innerConeDegrees));
        entry.insert("outerCone", double(light.outerConeDegrees));
        entry.insert("enabled", light.enabled);
        entry.insert("castShadow", light.castShadow);
        lights.append(entry);
    }
    root.insert("lights", lights);

    root.insert("measureUnit", m_rhiWidget->measureUnit());
    root.insert("annotationsVisible", m_rhiWidget->annotationsVisible());
    QJsonArray measurements;
    for (const RhiWidget::Measurement& measurement :
         m_rhiWidget->measurements()) {
        QJsonObject entry;
        entry.insert("type", measurement.type);
        QJsonArray points;
        for (const QVector3D& point : measurement.points) {
            points.append(vecToArray(point));
        }
        entry.insert("points", points);
        entry.insert("text", measurement.text);
        measurements.append(entry);
    }
    root.insert("measurements", measurements);

    QJsonArray annotations;
    for (const RhiWidget::Annotation& annotation :
         m_rhiWidget->annotations()) {
        QJsonObject entry;
        entry.insert("anchor", vecToArray(annotation.anchor));
        entry.insert("text", annotation.text);
        entry.insert("visible", annotation.visible);
        annotations.append(entry);
    }
    root.insert("annotations", annotations);

    return root;
}

bool MainWindow::applySceneState(const QJsonObject& root, QString* errorMessage) {
    if (!m_rhiWidget) {
        if (errorMessage) *errorMessage = "No active document";
        return false;
    }
    if (!root.contains("objects")) {
        if (errorMessage) *errorMessage = "Invalid scene state (missing objects)";
        return false;
    }

    auto readVec3 = [](const QJsonValue& value, const QVector3D& fallback) {
        const QJsonArray array = value.toArray();
        if (array.size() != 3) {
            return fallback;
        }
        return QVector3D(float(array[0].toDouble()), float(array[1].toDouble()),
                         float(array[2].toDouble()));
    };

    if (root.contains("renderMode")) {
        m_rhiWidget->setRenderMode(root.value("renderMode").toInt());
    }
    if (root.contains("displayStyle")) {
        m_rhiWidget->setDisplayStyle(root.value("displayStyle").toInt());
    }
    if (root.contains("multiView")) {
        m_rhiWidget->setMultiView(root.value("multiView").toBool());
    }
    if (root.contains("axis")) {
        m_rhiWidget->setAxisVisible(root.value("axis").toBool());
    }
    if (root.contains("grid")) {
        m_rhiWidget->setGridVisible(root.value("grid").toBool());
    }
    if (root.contains("msaa")) {
        m_rhiWidget->setMsaaSampleCount(root.value("msaa").toInt());
    }
    if (root.contains("fxaa") || root.contains("ao")) {
        m_rhiWidget->setPostProcessing(root.value("fxaa").toBool(),
                                       root.value("ao").toBool());
    }
    if (root.contains("tonemapping")) {
        m_rhiWidget->setToneMapping(root.value("tonemapping").toBool());
    }
    if (root.contains("exposure")) {
        m_rhiWidget->setExposure(
            float(root.value("exposure").toDouble(m_rhiWidget->exposure())));
    }
    if (root.contains("bloom")) {
        m_rhiWidget->setBloomEnabled(root.value("bloom").toBool());
    }
    if (root.contains("bloomIntensity")) {
        m_rhiWidget->setBloomIntensity(float(
            root.value("bloomIntensity").toDouble(
                m_rhiWidget->bloomIntensity())));
    }
    if (root.contains("vignette")) {
        m_rhiWidget->setVignetteEnabled(root.value("vignette").toBool());
    }
    if (root.contains("outline")) {
        m_rhiWidget->setOutlineEnabled(root.value("outline").toBool());
    }
    if (root.contains("shadowResolution")) {
        m_rhiWidget->setShadowMapResolution(
            root.value("shadowResolution").toInt());
    }
    if (root.contains("shadowSoftness")) {
        m_rhiWidget->setShadowSoftness(
            float(root.value("shadowSoftness").toDouble()));
    }
    if (root.contains("shadowDebug")) {
        m_rhiWidget->setShadowDebugView(root.value("shadowDebug").toBool());
    }

    const QJsonArray lights = root.value("lights").toArray();
    if (!lights.isEmpty()) {
        QVector<Light> parsedLights;
        for (const QJsonValue& value : lights) {
            const QJsonObject entry = value.toObject();
            Light light;
            light.type = LightType(entry.value("type").toInt(0));
            light.position =
                readVec3(entry.value("position"), light.position);
            light.direction =
                readVec3(entry.value("direction"), light.direction);
            light.color = readVec3(entry.value("color"), light.color);
            light.intensity =
                float(entry.value("intensity").toDouble(light.intensity));
            light.range = float(entry.value("range").toDouble(light.range));
            light.innerConeDegrees = float(
                entry.value("innerCone").toDouble(light.innerConeDegrees));
            light.outerConeDegrees = float(
                entry.value("outerCone").toDouble(light.outerConeDegrees));
            light.enabled = entry.value("enabled").toBool(light.enabled);
            light.castShadow =
                entry.value("castShadow").toBool(light.castShadow);
            parsedLights.append(light);
        }
        if (!parsedLights.isEmpty()) {
            m_rhiWidget->setLights(parsedLights);
        }
    }

    if (root.contains("measureUnit")) {
        m_rhiWidget->setMeasureUnit(root.value("measureUnit").toInt());
    }
    if (root.contains("annotationsVisible")) {
        m_rhiWidget->setAnnotationsVisible(
            root.value("annotationsVisible").toBool());
    }
    const QJsonArray measurements = root.value("measurements").toArray();
    if (!measurements.isEmpty()) {
        QVector<RhiWidget::Measurement> parsed;
        for (const QJsonValue& value : measurements) {
            const QJsonObject entry = value.toObject();
            RhiWidget::Measurement measurement;
            measurement.type = entry.value("type").toInt(0);
            for (const QJsonValue& point : entry.value("points").toArray()) {
                measurement.points.append(
                    readVec3(point, QVector3D()));
            }
            measurement.text = entry.value("text").toString();
            parsed.append(measurement);
        }
        m_rhiWidget->setMeasurements(parsed);
    }
    const QJsonArray annotations = root.value("annotations").toArray();
    if (!annotations.isEmpty()) {
        QVector<RhiWidget::Annotation> parsed;
        for (const QJsonValue& value : annotations) {
            const QJsonObject entry = value.toObject();
            RhiWidget::Annotation annotation;
            annotation.anchor =
                readVec3(entry.value("anchor"), QVector3D());
            annotation.text = entry.value("text").toString();
            annotation.visible = entry.value("visible").toBool(true);
            parsed.append(annotation);
        }
        m_rhiWidget->setAnnotations(parsed);
    }

    const QJsonObject background = root.value("background").toObject();
    if (!background.isEmpty()) {
        m_rhiWidget->setBackgroundColors(
            readVec3(background.value("top"),
                     m_rhiWidget->backgroundTopColor()),
            readVec3(background.value("bottom"),
                     m_rhiWidget->backgroundBottomColor()));
    }

    const QJsonArray clip = root.value("clipPlane").toArray();
    if (clip.size() == 4) {
        m_rhiWidget->setClippingPlane(
            QVector4D(float(clip[0].toDouble()), float(clip[1].toDouble()),
                      float(clip[2].toDouble()), float(clip[3].toDouble())));
    }

    const QJsonObject environment = root.value("environment").toObject();
    if (!environment.isEmpty()) {
        const QString source = environment.value("source").toString();
        QString error;
        if (!source.isEmpty() && QFileInfo::exists(source)) {
            m_rhiWidget->loadEnvironment(source, &error);
        }
        m_rhiWidget->setEnvironmentIntensity(float(
            environment.value("intensity")
                .toDouble(m_rhiWidget->environmentIntensity())));
        m_rhiWidget->setEnvironmentRotationDegrees(float(
            environment.value("rotation")
                .toDouble(m_rhiWidget->environmentRotationDegrees())));
        saveEnvironmentSettings();
    }

    const QJsonObject cameraObject = root.value("camera").toObject();
    if (!cameraObject.isEmpty()) {
        Camera& camera = m_rhiWidget->getCamera();
        camera.setPosition(readVec3(cameraObject.value("eye"),
                                    camera.position()));
        camera.setTarget(readVec3(cameraObject.value("target"),
                                  camera.target()));
        camera.setUp(readVec3(cameraObject.value("up"), camera.upDirection()));
        if (cameraObject.contains("orthographic")) {
            m_rhiWidget->setProjectionType(
                cameraObject.value("orthographic").toBool()
                    ? ProjectionType::Orthographic
                    : ProjectionType::Perspective);
        }
    }

    const QJsonArray objects = root.value("objects").toArray();

    const QJsonArray nodeTransforms = root.value("nodeTransforms").toArray();
    if (nodeTransforms.size() == m_rhiWidget->sceneNodeCount()) {
        for (int node = 0; node < nodeTransforms.size(); ++node) {
            const QJsonArray matrix = nodeTransforms[node].toArray();
            if (matrix.size() != 16) {
                continue;
            }
            QMatrix4x4 transform;
            for (int row = 0; row < 4; ++row) {
                for (int column = 0; column < 4; ++column) {
                    transform(row, column) =
                        float(matrix[row * 4 + column].toDouble());
                }
            }
            m_rhiWidget->setSceneNodeTransform(node, transform);
        }
        m_nodeCommittedParams.clear();
    }

    // 优先按对象名匹配，找不到时退回索引（便于不同文档间同步）
    QHash<QString, int> nameToIndex;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        const QString name = m_rhiWidget->meshName(i);
        if (!name.isEmpty() && !nameToIndex.contains(name)) {
            nameToIndex.insert(name, i);
        }
    }

    for (int i = 0; i < objects.size(); ++i) {
        const QJsonObject object = objects[i].toObject();
        const QString objectName = object.value("name").toString();
        int target = nameToIndex.value(objectName, -1);
        if (target < 0 && i < m_rhiWidget->meshCount()) {
            target = i;
        }
        if (target < 0) {
            continue;
        }

        // 按对象时间戳做后写者优先的冲突合并
        const qint64 remoteStamp =
            qint64(object.value("stamp").toDouble());
        const qint64 localStamp =
            objectName.isEmpty() ? 0 : m_objectStamps.value(objectName, 0);
        if (remoteStamp > 0 && localStamp > remoteStamp) {
            continue;
        }

        if (object.contains("visible")) {
            m_rhiWidget->setMeshVisible(target,
                                        object.value("visible").toBool());
        }

        const QJsonArray matrix = object.value("transform").toArray();
        if (matrix.size() == 16) {
            QMatrix4x4 transform;
            for (int row = 0; row < 4; ++row) {
                for (int column = 0; column < 4; ++column) {
                    transform(row, column) =
                        float(matrix[row * 4 + column].toDouble());
                }
            }
            m_rhiWidget->setMeshTransform(target, transform);
        }

        const QJsonArray color = object.value("color").toArray();
        const bool hasAlpha = object.contains("opacity") ||
                              object.contains("alphaMode") ||
                              object.contains("alphaCutoff") ||
                              object.contains("normalScale") ||
                              object.contains("normalFlipY");
        if (color.size() == 3 || hasAlpha) {
            Material material = m_rhiWidget->meshMaterial(target);
            if (color.size() == 3) {
                material.diffuse = QVector3D(float(color[0].toDouble()),
                                             float(color[1].toDouble()),
                                             float(color[2].toDouble()));
            }
            material.opacity = float(object.value("opacity")
                                         .toDouble(material.opacity));
            material.alphaMode = object.value("alphaMode")
                                     .toInt(material.alphaMode);
            material.alphaCutoff = float(object.value("alphaCutoff")
                                             .toDouble(material.alphaCutoff));
            material.normalScale = float(object.value("normalScale")
                                             .toDouble(material.normalScale));
            material.normalFlipY = object.value("normalFlipY")
                                       .toBool(material.normalFlipY);
            m_rhiWidget->setMeshMaterial(target, material);
        }

        if (!objectName.isEmpty() && remoteStamp > 0) {
            m_objectStamps[objectName] = remoteStamp;
        }
    }

    const QJsonObject animation = root.value("animation").toObject();
    if (!animation.isEmpty() && m_rhiWidget->animationCount() > 0) {
        const int clipIndex = animation.value("clip").toInt(0);
        if (clipIndex >= 0 && clipIndex < m_rhiWidget->animationCount()) {
            m_rhiWidget->playAnimation(clipIndex);
            m_rhiWidget->pauseAnimation();
            m_rhiWidget->setAnimationTime(
                float(animation.value("time").toDouble(0.0)));
        }
    }

    // 同步对象面板参数，避免与已应用变换不一致
    m_meshParams.resize(m_rhiWidget->meshCount());
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        m_meshParams[i] = decomposeParams(m_rhiWidget->meshTransform(i));
    }
    m_committedParams = m_meshParams;
    m_nodeCommittedParams.clear();
    m_selectedNode = -1;
    m_undoStack->clear();
    m_rhiWidget->recordViewState();

    // 以应用后的实际状态重建快照，避免产生“本地新改动”时间戳
    m_lastObjectSnapshots.clear();
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        m_lastObjectSnapshots.insert(m_rhiWidget->meshName(i),
                                     meshSnapshot(i));
    }

    refreshObjectList();
    return true;
}

bool MainWindow::exportSceneState(const QString& path) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    const QJsonDocument document(captureSceneState());
    file.write(document.toJson(QJsonDocument::Indented));
    return file.commit();
}

bool MainWindow::importSceneState(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }

    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }

    QString error;
    const bool applied = applySceneState(document.object(), &error);
    if (!applied) {
        statusBar()->showMessage(error, 4000);
    }
    return applied;
}

bool MainWindow::saveProjectTo(const QString& path, bool packAssets) {
    if (!m_rhiWidget || path.isEmpty()) {
        return false;
    }

    QJsonObject root = captureSceneState();
    root.insert("version", 2);
    root.insert("project", true);

    const QString modelPath = m_rhiWidget->sourceLabel();
    const QFileInfo modelInfo(modelPath);
    const QFileInfo projectInfo(path);
    QDir projectDir = projectInfo.absoluteDir();
    QString storedPath = modelPath;

    if (packAssets && modelInfo.exists()) {
        const QString assetsName = projectInfo.completeBaseName() + "_assets";
        if (!projectDir.exists(assetsName)) {
            projectDir.mkdir(assetsName);
        }
        const QDir modelDir = modelInfo.absoluteDir();
        const QStringList files = modelDir.entryList(QDir::Files);
        for (const QString& name : files) {
            if (name.endsWith(".mvproj", Qt::CaseInsensitive)) {
                continue;
            }
            const QString source = modelDir.filePath(name);
            const QString target = projectDir.filePath(assetsName + "/" + name);
            if (QFileInfo(source) == QFileInfo(target)) {
                continue;
            }
            if (QFile::exists(target)) {
                QFile::remove(target);
            }
            QFile::copy(source, target);
        }
        const QString packed = assetsName + "/" + modelInfo.fileName();
        if (QFile::exists(projectDir.filePath(packed))) {
            storedPath = packed;
        }
    }

    root.insert("modelPath", storedPath);
    root.insert("modelRelative",
                modelInfo.exists()
                    ? projectDir.relativeFilePath(modelInfo.absoluteFilePath())
                    : QString());

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(QJsonDocument(root).toJson(QJsonDocument::Indented)) < 0 ||
        !file.commit()) {
        return false;
    }

    m_currentProjectPath = path;
    if (m_currentDoc >= 0 && m_currentDoc < m_documents.size()) {
        m_documents[m_currentDoc].projectPath = path;
    }
    if (m_undoStack) {
        m_undoStack->setClean();
    }
    if (m_currentDoc >= 0) {
        m_tabs->setTabText(m_currentDoc, QFileInfo(path).fileName());
    }
    addRecentFile(path);
    statusBar()->showMessage(tr("Project saved: ") + path, 3000);
    return true;
}

bool MainWindow::saveProjectInternal(bool saveAs, bool packAssets) {
    if (!m_rhiWidget) {
        return false;
    }
    QString path = m_currentProjectPath;
    if (saveAs || path.isEmpty()) {
        path = QFileDialog::getSaveFileName(
            this, packAssets ? tr("Save Project with Assets") : tr("Save Project"),
            path, "ModelViewer Project (*.mvproj)");
        if (path.isEmpty()) {
            return false;
        }
        if (QFileInfo(path).suffix().isEmpty()) {
            path += ".mvproj";
        }
    }
    return saveProjectTo(path, packAssets);
}

bool MainWindow::openProject(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        return false;
    }
    const QJsonObject root = document.object();

    const QDir projectDir = QFileInfo(path).absoluteDir();
    QString resolved;
    const QString storedPath = root.value("modelPath").toString();
    if (!storedPath.isEmpty()) {
        const QFileInfo info(storedPath);
        resolved = info.isAbsolute() ? storedPath
                                     : projectDir.filePath(storedPath);
    }
    if ((resolved.isEmpty() || !QFileInfo::exists(resolved))) {
        const QString relative = root.value("modelRelative").toString();
        if (!relative.isEmpty()) {
            const QString candidate = projectDir.filePath(relative);
            if (QFileInfo::exists(candidate)) {
                resolved = candidate;
            }
        }
    }

    auto applyProject = [this, &path, &root]() {
        QString error;
        if (!applySceneState(root, &error)) {
            statusBar()->showMessage(error, 4000);
            return false;
        }
        m_currentProjectPath = path;
        if (m_currentDoc >= 0 && m_currentDoc < m_documents.size()) {
            m_documents[m_currentDoc].projectPath = path;
            m_tabs->setTabText(m_currentDoc, QFileInfo(path).fileName());
        }
        if (m_undoStack) {
            m_undoStack->setClean();
        }
        addRecentFile(path);
        return true;
    };

    if (!resolved.isEmpty() && QFileInfo::exists(resolved)) {
        const QFileInfo current(m_rhiWidget ? m_rhiWidget->sourceLabel()
                                            : QString());
        if (m_rhiWidget && m_rhiWidget->meshCount() > 0 && current.exists() &&
            current.absoluteFilePath() == QFileInfo(resolved).absoluteFilePath()) {
            return applyProject();
        }
        if (m_loadWatcher.isRunning()) {
            QMessageBox::information(
                this, tr("Open Project"),
                tr("A model is currently loading. Try again when it finishes."));
            return false;
        }
        m_pendingProjectState = root;
        m_pendingProjectPath = path;
        m_hasPendingProject = true;
        openModel(resolved);
        return true;
    }

    if (m_rhiWidget && m_rhiWidget->meshCount() > 0) {
        return applyProject();
    }
    statusBar()->showMessage(tr("Project references a model that could not be found"), 4000);
    return false;
}

void MainWindow::openModels(const QStringList& paths) {
    if (paths.isEmpty()) {
        return;
    }
    m_pendingOpenQueue.append(paths);
    openNextQueuedModel();
}

void MainWindow::onToggleLocalSync(bool enabled) {
    if (!m_syncTimer) {
        m_syncTimer = new QTimer(this);
        m_syncTimer->setInterval(700);
        connect(m_syncTimer, &QTimer::timeout, this, &MainWindow::onSyncTick);
    }

    if (!enabled) {
        m_syncTimer->stop();
        statusBar()->showMessage(tr("Local sync stopped"), 2000);
        return;
    }

    m_syncPath = QDir::temp().filePath("modelviewer_scene_sync.json");
    m_lastSyncHash.clear();
    m_syncTimer->start();
    statusBar()->showMessage(tr("Local sync: ") + m_syncPath, 5000);
}

void MainWindow::onSyncTick() {
    if (!m_rhiWidget || m_syncPath.isEmpty()) {
        return;
    }

    QFile file(m_syncPath);
    if (file.exists() && file.open(QIODevice::ReadOnly)) {
        const QByteArray data = file.readAll();
        file.close();
        const QByteArray hash =
            QCryptographicHash::hash(data, QCryptographicHash::Sha1);
        if (hash != m_lastSyncHash) {
            m_lastSyncHash = hash;
            QJsonParseError parseError;
            const QJsonDocument document =
                QJsonDocument::fromJson(data, &parseError);
            if (parseError.error == QJsonParseError::NoError &&
                document.isObject()) {
                QString error;
                if (applySceneState(document.object(), &error)) {
                    statusBar()->showMessage(tr("Scene synced from shared file"),
                                             2000);
                }
            }
        }
    }

    // 将当前场景写回共享文件（哈希未变化时避免重复写入）
    const QJsonDocument local(captureSceneState());
    const QByteArray data = local.toJson(QJsonDocument::Compact);
    const QByteArray hash =
        QCryptographicHash::hash(data, QCryptographicHash::Sha1);
    if (hash != m_lastSyncHash) {
        QFile out(m_syncPath);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            out.write(data);
            out.close();
            m_lastSyncHash = hash;
        }
    }
}

void MainWindow::ensureCollabSession() {
    if (m_collab) {
        return;
    }

    m_collab = new CollabSession(this);
    connect(m_collab, &CollabSession::sceneStateReceived, this,
            &MainWindow::handleRemoteSceneState);
    connect(m_collab, &CollabSession::statusChanged, this,
            [this](const QString& text) {
                statusBar()->showMessage(text, 5000);
            });
    // 新成员加入时强制广播一次完整场景
    connect(m_collab, &CollabSession::peerChanged, this, [this]() {
        m_lastNetHash.clear();
    });

    m_netTimer = new QTimer(this);
    m_netTimer->setInterval(300);
    connect(m_netTimer, &QTimer::timeout, this, &MainWindow::onNetTick);
}

bool MainWindow::hostCollabSession(quint16 port, const QString& token) {
    ensureCollabSession();
    m_lastNetHash.clear();
    m_objectStamps.clear();
    m_lastObjectSnapshots.clear();
    const bool ok = m_collab->host(port, token);
    if (ok) {
        m_netTimer->start();
    }
    return ok;
}

bool MainWindow::joinCollabSession(const QString& host, quint16 port,
                                   const QString& token) {
    ensureCollabSession();
    m_lastNetHash.clear();
    m_objectStamps.clear();
    m_lastObjectSnapshots.clear();
    const bool ok = m_collab->join(host, port, token);
    if (ok) {
        m_netTimer->start();
    }
    return ok;
}

void MainWindow::disconnectCollabSession() {
    if (m_netTimer) {
        m_netTimer->stop();
    }
    if (m_collab) {
        m_collab->disconnectSession();
    }
    m_lastNetHash.clear();
    statusBar()->showMessage(tr("Collaboration disconnected"), 3000);
}

void MainWindow::onHostSession() {
    bool ok = false;
    const int port = QInputDialog::getInt(this, tr("Host Collaboration"),
                                          tr("Listen port:"), 45454, 1, 65535, 1,
                                          &ok);
    if (!ok) {
        return;
    }
    bool tokenOk = false;
    const QString token = QInputDialog::getText(
        this, tr("Host Collaboration"), tr("Session token (optional):"),
        QLineEdit::Password, QString(), &tokenOk);
    if (!tokenOk) {
        return;
    }
    if (hostCollabSession(quint16(port), token)) {
        statusBar()->showMessage(tr("Hosting collaboration on port %1").arg(port), 5000);
    } else {
        QMessageBox::warning(this, tr("Collaboration"),
                             tr("Failed to listen on the selected port."));
    }
}

void MainWindow::onJoinSession() {
    bool ok = false;
    const QString address = QInputDialog::getText(
        this, tr("Join Collaboration"), tr("Host:port"), QLineEdit::Normal,
        "127.0.0.1:45454", &ok);
    if (!ok || address.trimmed().isEmpty()) {
        return;
    }

    const int separator = address.lastIndexOf(':');
    if (separator <= 0 || separator + 1 >= address.size()) {
        QMessageBox::warning(this, tr("Collaboration"),
                             tr("Use the form host:port."));
        return;
    }

    const QString host = address.left(separator).trimmed();
    const quint16 port = quint16(address.mid(separator + 1).toUInt());
    if (port == 0) {
        QMessageBox::warning(this, tr("Collaboration"), tr("Invalid port."));
        return;
    }

    bool tokenOk = false;
    const QString token = QInputDialog::getText(
        this, tr("Join Collaboration"), tr("Session token (optional):"),
        QLineEdit::Password, QString(), &tokenOk);
    if (!tokenOk) {
        return;
    }

    if (joinCollabSession(host, port, token)) {
        statusBar()->showMessage(tr("Joining collaboration at %1:%2").arg(host).arg(port),
            5000);
    }
}

QByteArray MainWindow::meshSnapshot(int index) const {
    QByteArray snapshot;
    if (!m_rhiWidget || index < 0 || index >= m_rhiWidget->meshCount()) {
        return snapshot;
    }

    snapshot.append(char(m_rhiWidget->isMeshVisible(index) ? 1 : 0));
    const QMatrix4x4 transform = m_rhiWidget->meshTransform(index);
    snapshot.append(reinterpret_cast<const char*>(transform.constData()),
                    sizeof(float) * 16);
    const Material material = m_rhiWidget->meshMaterial(index);
    const float color[3] = {material.diffuse.x(), material.diffuse.y(),
                            material.diffuse.z()};
    snapshot.append(reinterpret_cast<const char*>(color), sizeof(color));
    return snapshot;
}

void MainWindow::updateObjectStamps() {
    if (!m_rhiWidget || m_remoteApplying) {
        return;
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QHash<QString, QByteArray> current;
    for (int i = 0; i < m_rhiWidget->meshCount(); ++i) {
        const QString name = m_rhiWidget->meshName(i);
        const QByteArray snapshot = meshSnapshot(i);
        current.insert(name, snapshot);
        if (!m_lastObjectSnapshots.contains(name) ||
            m_lastObjectSnapshots.value(name) != snapshot) {
            m_objectStamps[name] = now;
        }
    }
    m_lastObjectSnapshots = current;
}

void MainWindow::onNetTick() {
    if (!m_collab || !m_collab->isActive() || !m_rhiWidget) {
        return;
    }

    updateObjectStamps();

    const QJsonObject state = captureSceneState();
    const QByteArray data =
        QJsonDocument(state).toJson(QJsonDocument::Compact);
    const QByteArray hash =
        QCryptographicHash::hash(data, QCryptographicHash::Sha1);
    if (hash == m_lastNetHash) {
        return;
    }

    m_lastNetHash = hash;
    m_collab->sendState(state);
}

void MainWindow::handleRemoteSceneState(const QJsonObject& state) {
    if (!m_rhiWidget) {
        return;
    }

    const QByteArray data =
        QJsonDocument(state).toJson(QJsonDocument::Compact);
    const QByteArray hash =
        QCryptographicHash::hash(data, QCryptographicHash::Sha1);
    if (hash == m_lastNetHash) {
        return;   // 自己广播的循环回包
    }

    QString error;
    m_remoteApplying = true;
    const bool applied = applySceneState(state, &error);
    m_remoteApplying = false;
    if (!applied) {
        statusBar()->showMessage(
            error.isEmpty() ? tr("Invalid remote scene state") : error, 4000);
        return;
    }

    // 以应用后的本地状态为基准，避免回传造成乒乓
    m_lastNetHash = QCryptographicHash::hash(
        QJsonDocument(captureSceneState()).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha1);
    statusBar()->showMessage(tr("Remote scene applied"), 2000);
}

void MainWindow::onScriptConsole() {
    ensureScriptConsole()->show();
    m_scriptConsole->raise();
    m_scriptConsole->activateWindow();
}

ScriptConsole* MainWindow::ensureScriptConsole() {
    if (!m_scriptConsole) {
        m_scriptConsole = new ScriptConsole(m_rhiWidget, this);
    }
    m_scriptConsole->setView(m_rhiWidget);
    return m_scriptConsole;
}

bool MainWindow::runScriptFile(const QString& path) {
    return ensureScriptConsole()->runFile(path);
}

bool MainWindow::applyShaderFile(const QString& path, QString* error) {
    return ShaderEditor::compileAndApply(m_rhiWidget, path, error);
}

void MainWindow::loadNativePlugins() {
    if (!m_nativePlugins) {
        m_nativePlugins = new PluginManager(this);
    }
    ScriptConsole* console = ensureScriptConsole();
    const int count = m_nativePlugins->loadAll(console->api());
    if (count > 0 || !m_nativePlugins->failedPlugins().isEmpty()) {
        statusBar()->showMessage(m_nativePlugins->statusText(), 4000);
    }
}

void MainWindow::loadPlugins() {
    const QDir pluginDir(QCoreApplication::applicationDirPath() + "/plugins");
    if (!pluginDir.exists()) {
        return;
    }
    const QStringList files =
        pluginDir.entryList({"*.js"}, QDir::Files, QDir::Name);
    for (const QString& name : files) {
        runScriptFile(pluginDir.filePath(name));
    }
}

void MainWindow::setToolMode(int mode) {
    if (m_toolGroup) {
        for (QAction* action : m_toolGroup->actions()) {
            if (action->data().toInt() == mode) {
                const QSignalBlocker blocker(action);
                action->setChecked(true);
                break;
            }
        }
    }
    m_rhiWidget->setToolMode(static_cast<ToolMode>(mode));
    statusBar()->showMessage(tr("Tool: ") + toolName(mode), 2000);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (!event->mimeData() || !event->mimeData()->hasUrls()) {
        return;
    }
    for (const QUrl& url : event->mimeData()->urls()) {
        if (url.isLocalFile()) {
            event->acceptProposedAction();
            return;
        }
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    if (!event->mimeData() || !event->mimeData()->hasUrls()) {
        return;
    }

    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls()) {
        if (!url.isLocalFile()) {
            continue;
        }
        const QString path = url.toLocalFile();
        if (!paths.contains(path)) {
            paths.append(path);
        }
    }
    if (paths.isEmpty()) {
        return;
    }

    event->acceptProposedAction();
    // 一次拖入多个文件时按顺序排队加载：当前加载完成后自动继续下一个
    m_pendingOpenQueue.append(paths);
    openNextQueuedModel();
}

void MainWindow::openNextQueuedModel() {
    if (m_loadWatcher.isRunning() || m_pendingOpenQueue.isEmpty()) {
        return;
    }
    openModel(m_pendingOpenQueue.takeFirst());
}

void MainWindow::openModel(const QString& path) {
    if (path.isEmpty()) {
        return;
    }
    if (m_loadWatcher.isRunning()) {
        QMessageBox::information(this, tr("Loading"), tr("A model is already being loaded."));
        return;
    }

    int target = m_currentDoc;
    if (target < 0 || target >= m_documents.size() ||
        !m_documents[target].view ||
        m_documents[target].view->meshCount() > 0 ||
        !m_documents[target].filePath.isEmpty()) {
        target = createDocument("Loading...");
    }

    m_pendingDoc = target;
    m_pendingPath = path;
    m_loadClock.start();
    if (m_openAction) {
        m_openAction->setEnabled(false);
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    statusBar()->showMessage(tr("Loading: ") + QFileInfo(path).fileName());

    m_loadWatcher.setFuture(QtConcurrent::run([path]() {
        ModelLoader loader;
        return loader.loadCPU(path);
    }));
}

void MainWindow::onLoadFinished() {
    QApplication::restoreOverrideCursor();
    if (m_openAction) {
        m_openAction->setEnabled(true);
    }

    const int target = m_pendingDoc;
    const QString path = m_pendingPath;
    m_pendingDoc = -1;

    const ModelAsset asset = m_loadWatcher.result();
    if (target < 0 || target >= m_documents.size()) {
        return;
    }

    if (asset.meshes.isEmpty()) {
        const QString reason =
            asset.errorMessage.isEmpty()
                ? QString("Failed to load model:\n%1").arg(path)
                : asset.errorMessage;
        qCritical().noquote() << reason;
        QMessageBox::warning(this, tr("Load Model"), reason);
        statusBar()->showMessage(tr("Load failed"), 3000);
        m_tabs->setTabText(target, "Untitled");
        m_hasPendingProject = false;
        m_pendingProjectState = QJsonObject();
        m_pendingProjectPath.clear();
        if (!m_pendingOpenQueue.isEmpty()) {
            QTimer::singleShot(0, this, &MainWindow::openNextQueuedModel);
        }
        return;
    }

    Document& doc = m_documents[target];
    doc.filePath = path;
    doc.projectPath.clear();
    doc.paramsSource.clear();
    doc.params.clear();
    doc.committed.clear();
    doc.undoStack->clear();
    doc.view->setCPUMeshes(asset.meshes, path);
    doc.view->setAnimationClips(asset.animations);

    m_tabs->setTabText(target, QFileInfo(path).fileName());
    m_currentDoc = -1;
    m_tabs->setCurrentIndex(target);
    activateDocument(target);
    addRecentFile(path);

    if (m_hasPendingProject) {
        const QJsonObject state = m_pendingProjectState;
        const QString projectPath = m_pendingProjectPath;
        QString error;
        const bool applied = applySceneState(state, &error);
        Document& loaded = m_documents[target];
        loaded.projectPath = applied ? projectPath : QString();
        if (applied && m_currentDoc == target) {
            m_currentProjectPath = projectPath;
            m_tabs->setTabText(target, QFileInfo(projectPath).fileName());
            if (m_undoStack) {
                m_undoStack->setClean();
            }
            addRecentFile(projectPath);
            statusBar()->showMessage(tr("Project opened: ") + projectPath, 3000);
        } else if (!applied) {
            statusBar()->showMessage(error, 4000);
        }
        m_hasPendingProject = false;
        m_pendingProjectState = QJsonObject();
        m_pendingProjectPath.clear();
    }

    if (m_loadClock.isValid()) {
        m_rhiWidget->recordDiagnosticEvent(
            "Load", QFileInfo(path).fileName(),
            float(m_loadClock.nsecsElapsed()) / 1.0e6f);
    }

    statusBar()->showMessage(
        asset.animations.isEmpty()
            ? QString("Loaded: %1").arg(QFileInfo(path).fileName())
            : QString("Loaded: %1 (%2 animation)")
                  .arg(QFileInfo(path).fileName())
                  .arg(asset.animations.size()));
    if (m_rhiWidget) {
        m_rhiWidget->setFocus();
    }
    emit modelLoaded();

    // 继续处理拖放队列中的下一个文件
    if (!m_pendingOpenQueue.isEmpty()) {
        QTimer::singleShot(0, this, &MainWindow::openNextQueuedModel);
    }
}

void MainWindow::onOpenFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open Model File"), QString(),
        "Model Files (*.obj *.stl *.fbx *.dae *.ply *.gltf *.glb *.3ds *.x *.off *.dxf);;"
        "All Files (*)");

    openModel(path);
}

void MainWindow::loadRecentFile(const QString& path) {
    if (!QFileInfo::exists(path)) {
        QMessageBox::warning(this, tr("Recent File"),
                             tr("File no longer exists:\n%1").arg(path));
        m_recentFiles.removeAll(path);
        QSettings settings;
        settings.setValue("recentFiles", m_recentFiles);
        updateRecentMenu();
        return;
    }
    if (QFileInfo(path).suffix().compare("mvproj", Qt::CaseInsensitive) == 0) {
        if (!openProject(path)) {
            statusBar()->showMessage(tr("Failed to open project: ") + path, 4000);
        }
        return;
    }
    openModel(path);
}

void MainWindow::addRecentFile(const QString& path) {
    m_recentFiles.removeAll(path);
    m_recentFiles.prepend(path);
    while (m_recentFiles.size() > 10) {
        m_recentFiles.removeLast();
    }

    QSettings settings;
    settings.setValue("recentFiles", m_recentFiles);
    settings.setValue("pinnedFiles", m_pinnedFiles);
    updateRecentMenu();
}

void MainWindow::updateRecentMenu() {
    if (!m_recentMenu) {
        return;
    }
    m_recentMenu->clear();

    QStringList ordered = m_pinnedFiles;
    for (const QString& path : m_recentFiles) {
        if (!ordered.contains(path)) {
            ordered.append(path);
        }
    }
    if (ordered.isEmpty()) {
        QAction* emptyAction = m_recentMenu->addAction("(No recent files)");
        emptyAction->setEnabled(false);
        return;
    }

    for (const QString& path : ordered) {
        const bool pinned = m_pinnedFiles.contains(path);
        QMenu* entry =
            m_recentMenu->addMenu((pinned ? "★ " : "") + QFileInfo(path).fileName());
        entry->setToolTip(path);

        QAction* openAction = entry->addAction("Open");
        connect(openAction, &QAction::triggered, this, [this, path]() {
            loadRecentFile(path);
        });
        QAction* revealAction = entry->addAction("Show in Folder");
        connect(revealAction, &QAction::triggered, this, [this, path]() {
#ifdef Q_OS_WIN
            QProcess::startDetached(
                "explorer.exe",
                {"/select,", QDir::toNativeSeparators(path)});
#else
            QDesktopServices::openUrl(
                QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
#endif
        });
        QAction* pinAction = entry->addAction(pinned ? tr("Unpin") : tr("Pin to Top"));
        connect(pinAction, &QAction::triggered, this, [this, path, pinned]() {
            if (pinned) {
                m_pinnedFiles.removeAll(path);
            } else if (!m_pinnedFiles.contains(path)) {
                m_pinnedFiles.append(path);
            }
            QSettings settings;
            settings.setValue("pinnedFiles", m_pinnedFiles);
            updateRecentMenu();
        });
        QAction* removeAction = entry->addAction("Remove from List");
        connect(removeAction, &QAction::triggered, this, [this, path]() {
            m_recentFiles.removeAll(path);
            m_pinnedFiles.removeAll(path);
            QSettings settings;
            settings.setValue("recentFiles", m_recentFiles);
            settings.setValue("pinnedFiles", m_pinnedFiles);
            updateRecentMenu();
        });
    }
}

void MainWindow::onFitView() {
    m_rhiWidget->fitToView();
}

void MainWindow::onResetView() {
    m_rhiWidget->getCamera().reset();
    m_rhiWidget->fitToView();
    m_rhiWidget->update();
}

void MainWindow::onToggleFullScreen() {
    if (window()->isFullScreen()) {
        window()->showNormal();
    } else {
        window()->showFullScreen();
    }
}

void MainWindow::onToggleProjection(bool orthographic) {
    m_rhiWidget->setProjectionType(orthographic ? ProjectionType::Orthographic
                                                : ProjectionType::Perspective);
}

void MainWindow::onProjectionChanged(bool orthographic) {
    if (!m_actionOrtho) {
        return;
    }
    const QSignalBlocker blocker(m_actionOrtho);
    m_actionOrtho->setChecked(orthographic);
}

void MainWindow::onToggleMultiView(bool enabled) {
    m_rhiWidget->setMultiView(enabled);
    statusBar()->showMessage(enabled ? tr("Multi-view enabled")
                                     : tr("Multi-view disabled"), 2000);
}

void MainWindow::onToggleAxis(bool visible) {
    m_rhiWidget->setAxisVisible(visible);
}

void MainWindow::onToggleGrid(bool visible) {
    m_rhiWidget->setGridVisible(visible);
}

void MainWindow::onMaterialSettings() {
    const int selected = m_rhiWidget->selectedMesh();
    const Material current = (selected >= 0)
        ? m_rhiWidget->meshMaterial(selected)
        : m_rhiWidget->getMaterial();

    MaterialDialog dialog(current, this);
    if (dialog.exec() == QDialog::Accepted) {
        if (selected >= 0) {
            const QVector<int> selection = m_rhiWidget->selectedMeshes();
            const QVector<MeshEditState> before =
                captureMeshStates(selection);
            m_updatingObjectUi = true;
            for (int index : selection) {
                m_rhiWidget->setMeshMaterial(index, dialog.getMaterial());
            }
            m_updatingObjectUi = false;
            pushMeshStateCommand(before, tr("Update Material"));
            refreshObjectList();
            statusBar()->showMessage(
                selection.size() > 1
                    ? QString("Material updated for %1 objects")
                          .arg(selection.size())
                    : QString("Material updated: %1")
                          .arg(m_rhiWidget->meshName(selected)),
                2000);
        } else {
            m_rhiWidget->setMaterial(dialog.getMaterial());
            statusBar()->showMessage(tr("Material updated for all objects"), 2000);
        }
    }
}

void MainWindow::onLightSettings() {
    LightDialog dialog(m_rhiWidget->lights(), this);
    if (dialog.exec() == QDialog::Accepted) {
        m_rhiWidget->setLights(dialog.getLights());
    }
}

void MainWindow::saveEnvironmentSettings() {
    QSettings settings;
    if (m_rhiWidget) {
        settings.setValue("environment/source",
                          m_rhiWidget->environmentSource());
        settings.setValue("environment/intensity",
                          double(m_rhiWidget->environmentIntensity()));
        settings.setValue(
            "environment/rotation",
            double(m_rhiWidget->environmentRotationDegrees()));
    } else {
        settings.remove("environment/source");
    }
}

void MainWindow::restoreEnvironmentSettings() {
    if (!m_rhiWidget) {
        return;
    }
    QSettings settings;
    m_rhiWidget->setEnvironmentIntensity(
        settings.value("environment/intensity", 1.0).toFloat());
    m_rhiWidget->setEnvironmentRotationDegrees(
        settings.value("environment/rotation", 0.0).toFloat());
    const QString source = settings.value("environment/source").toString();
    if (!source.isEmpty() && QFileInfo::exists(source)) {
        m_rhiWidget->loadEnvironment(source);
    }
}

void MainWindow::onBackgroundSettings() {
    const QColor topColor = QColorDialog::getColor(
        QColor::fromRgbF(0.2f, 0.2f, 0.3f), this, "Select Top Background Color");
    if (!topColor.isValid()) {
        return;
    }
    const QColor botColor = QColorDialog::getColor(
        QColor::fromRgbF(0.1f, 0.1f, 0.15f), this, "Select Bottom Background Color");
    if (!botColor.isValid()) {
        return;
    }

    m_rhiWidget->setBackgroundColors(
        QVector3D(topColor.redF(), topColor.greenF(), topColor.blueF()),
        QVector3D(botColor.redF(), botColor.greenF(), botColor.blueF()));
}

void MainWindow::onClippingSettings() {
    const BoundingBox bbox = m_rhiWidget->sceneBoundingBox();
    if (bbox.isEmpty()) {
        QMessageBox::information(this, tr("Clipping Plane"), tr("Please load a model first."));
        return;
    }

    const QStringList axes = {"X", "Y", "Z"};
    bool ok = false;
    const QString axis = QInputDialog::getItem(
        this, "Clipping Plane", "Clip axis:", axes, 0, false, &ok);
    if (!ok || axis.isEmpty()) {
        return;
    }

    const double offset = QInputDialog::getDouble(
        this, tr("Clipping Plane"), tr("Offset (-1 .. 1):"), 0.0, -1.0, 1.0, 2, &ok);
    if (!ok) {
        return;
    }

    const QVector3D center = bbox.center();
    const float radius = qMax(bbox.radius(), 0.001f);
    QVector4D plane(-1.0f, 0.0f, 0.0f, 0.0f);

    if (axis == "X") {
        plane = QVector4D(-1.0f, 0.0f, 0.0f, center.x() + float(offset) * radius);
    } else if (axis == "Y") {
        plane = QVector4D(0.0f, -1.0f, 0.0f, center.y() + float(offset) * radius);
    } else {
        plane = QVector4D(0.0f, 0.0f, -1.0f, center.z() + float(offset) * radius);
    }

    m_rhiWidget->setClippingPlane(plane);
    statusBar()->showMessage(tr("Clipping plane updated"), 2000);
}

void MainWindow::onNormalLengthSettings() {
    const BoundingBox bbox = m_rhiWidget->sceneBoundingBox();
    const float radius = bbox.isEmpty() ? 1.0f : qMax(bbox.radius(), 0.001f);

    bool ok = false;
    const double length = QInputDialog::getDouble(
        this, tr("Normal Length"), tr("Normal line length:"), radius * 0.15,
        0.001, radius * 10.0, 3, &ok);
    if (!ok) {
        return;
    }
    m_rhiWidget->setNormalLength(float(length));
}

void MainWindow::onScreenshot() {
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save Screenshot"), QString(),
        "PNG Files (*.png);;JPEG Files (*.jpg);;BMP Files (*.bmp);;All Files (*)");
    if (path.isEmpty()) {
        return;
    }

    bool ok = false;
    const QString resolution = QInputDialog::getText(
        this, tr("Screenshot"), tr("Resolution (WxH, empty = current):"),
        QLineEdit::Normal, QString(), &ok);
    if (!ok) {
        return;
    }

    const QRegularExpression regex("(\\d+)\\s*[xX*]\\s*(\\d+)");
    const QRegularExpressionMatch match = regex.match(resolution.trimmed());

    bool success = false;
    if (match.hasMatch()) {
        success = m_rhiWidget->saveScreenshotScaled(
            path, match.captured(1).toInt(), match.captured(2).toInt());
    } else {
        QString format = QFileInfo(path).suffix().toLower();
        if (format.isEmpty()) {
            format = "png";
        }
        int quality = 95;
        if (format == "jpg" || format == "jpeg") {
            quality = QInputDialog::getInt(
                this, tr("JPEG Quality"), tr("Select quality (0-100):"), 95, 0, 100, 1, &ok);
            if (!ok) {
                return;
            }
        }
        success = m_rhiWidget->saveScreenshotEx(path, format, quality);
    }

    if (success) {
        statusBar()->showMessage(tr("Screenshot saved: ") + path, 3000);
    } else {
        QMessageBox::warning(this, tr("Screenshot"), tr("Failed to save screenshot."));
    }
}

bool MainWindow::exportMeshesTo(const QString& path, QString* errorMessage) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QVector<CpuMesh> meshes = m_rhiWidget->cpuMeshes();
    if (meshes.isEmpty()) {
        if (errorMessage) {
            *errorMessage = "No model to export.";
        }
        return false;
    }

    if (suffix == "stl") {
        return ModelExporter::exportSTL(meshes, path, errorMessage);
    }
    // GLB：收集节点层级、逐网格材质与局部变换后交给导出器；
    // 没有显式节点时为每个网格建一个根节点，避免导出空场景
    if (suffix == "glb" || suffix == "gltf") {
        ModelExporter::GltfScene scene;
        scene.meshes = meshes;
        for (int i = 0; i < meshes.size(); ++i) {
            const QString name = m_rhiWidget->meshName(i);
            if (!name.isEmpty()) {
                scene.meshes[i].name = name;
            }
            scene.materials.append(m_rhiWidget->meshMaterial(i));
            scene.meshTransforms.append(m_rhiWidget->meshTransform(i));
        }
        for (int node = 0; node < m_rhiWidget->sceneNodeCount(); ++node) {
            ModelExporter::GltfNode gltfNode;
            gltfNode.name = m_rhiWidget->sceneNodeName(node);
            gltfNode.parent = m_rhiWidget->sceneNodeParent(node);
            gltfNode.localTransform = m_rhiWidget->sceneNodeTransform(node);
            gltfNode.meshes = m_rhiWidget->sceneNodeDirectMeshes(node);
            scene.nodes.append(gltfNode);
        }
        if (scene.nodes.isEmpty()) {
            for (int i = 0; i < scene.meshes.size(); ++i) {
                ModelExporter::GltfNode gltfNode;
                gltfNode.name = scene.meshes[i].name;
                gltfNode.meshes = {i};
                scene.nodes.append(gltfNode);
            }
        }
        return ModelExporter::exportGLB(scene, path, errorMessage);
    }
    return ModelExporter::exportOBJ(meshes, path, errorMessage);
}

void MainWindow::onExportModel() {
    QString path = QFileDialog::getSaveFileName(
        this, tr("Export Model"), m_currentFilePath,
        "glTF Binary (*.glb);;Wavefront OBJ (*.obj);;STL (*.stl)");
    if (path.isEmpty()) {
        return;
    }
    if (QFileInfo(path).suffix().isEmpty()) {
        path += ".obj";
    }

    QString error;
    if (exportMeshesTo(path, &error)) {
        statusBar()->showMessage(tr("Exported: ") + path, 3000);
    } else {
        QMessageBox::warning(this, tr("Export Model"),
                             tr("Export failed:\n%1").arg(error));
    }
}

void MainWindow::onSaveModel() {
    const QString suffix = QFileInfo(m_currentFilePath).suffix().toLower();
    if (!m_currentFilePath.isEmpty() &&
        (suffix == "obj" || suffix == "stl" || suffix == "glb" ||
         suffix == "gltf")) {
        QString error;
        if (exportMeshesTo(m_currentFilePath, &error)) {
            statusBar()->showMessage(tr("Saved: ") + m_currentFilePath, 3000);
            return;
        }
        QMessageBox::warning(this, tr("Save Model"),
                             tr("Save failed:\n%1").arg(error));
        return;
    }
    onExportModel();
}

void MainWindow::onNewSurface(int type) {
    CpuMesh mesh;
    switch (type) {
        case 0: mesh = ParametricSurface::plane(); break;
        case 1: mesh = ParametricSurface::sphere(); break;
        case 2: mesh = ParametricSurface::torus(); break;
        case 3: mesh = ParametricSurface::cylinder(); break;
        case 4: mesh = ParametricSurface::cone(); break;
        default: return;
    }

    int target = m_currentDoc;
    if (target < 0 || target >= m_documents.size() ||
        !m_documents[target].view ||
        m_documents[target].view->meshCount() > 0 ||
        !m_documents[target].filePath.isEmpty()) {
        target = createDocument(mesh.name);
    }

    Document& doc = m_documents[target];
    doc.filePath.clear();
    doc.paramsSource.clear();
    doc.params.clear();
    doc.committed.clear();
    doc.undoStack->clear();
    doc.view->setCPUMeshes({mesh}, mesh.name);

    m_tabs->setTabText(target, mesh.name);
    m_currentDoc = -1;
    m_tabs->setCurrentIndex(target);
    activateDocument(target);
    statusBar()->showMessage(tr("Created parametric surface: ") + mesh.name, 3000);
    emit modelLoaded();
}

void MainWindow::createSurface(int type) {
    onNewSurface(type);
}

bool MainWindow::exportModelTo(const QString& path) {
    QString error;
    if (exportMeshesTo(path, &error)) {
        return true;
    }
    statusBar()->showMessage(tr("Export failed: ") + error, 4000);
    return false;
}

void MainWindow::setMeshTransformValues(int index, const QVector3D& translate,
                                        const QVector3D& rotate,
                                        const QVector3D& scale) {
    if (index < 0 || index >= m_rhiWidget->meshCount()) {
        return;
    }

    if (m_meshParams.size() != m_rhiWidget->meshCount()) {
        m_meshParams.resize(m_rhiWidget->meshCount());
    }
    MeshParams& params = m_meshParams[index];
    params.translate = translate;
    params.rotate = rotate;
    params.scale = scale;
    if (m_committedParams.size() != m_meshParams.size()) {
        m_committedParams = m_meshParams;
    }
    m_committedParams[index] = params;

    QMatrix4x4 transform;
    transform.translate(translate);
    transform.rotate(rotate.x(), 1, 0, 0);
    transform.rotate(rotate.y(), 0, 1, 0);
    transform.rotate(rotate.z(), 0, 0, 1);
    transform.scale(scale);

    m_rhiWidget->setMeshTransform(index, transform);
    updateTransformUi();
}

void MainWindow::setMeshColor(int index, const QVector3D& color) {
    if (index < 0 || index >= m_rhiWidget->meshCount()) {
        return;
    }
    Material material = m_rhiWidget->meshMaterial(index);
    material.diffuse = color;
    material.ambient = color * 0.25f;
    m_rhiWidget->setMeshMaterial(index, material);
}

void MainWindow::onShowModelInfo() {
    QMessageBox::information(this, tr("Model Information"), m_rhiWidget->getModelStatistics());
}

void MainWindow::selectMesh(int index) {
    m_updatingObjectUi = true;
    m_rhiWidget->selectMesh(index);
    m_updatingObjectUi = false;
    refreshObjectList();
    updateTransformUi();
}

void MainWindow::applyViewPreset(int preset) {
    m_rhiWidget->applyViewPreset(preset);
}

bool MainWindow::saveScreenshotTo(const QString& path, bool transparent) {
    if (!m_rhiWidget || path.isEmpty()) {
        return false;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QString format = suffix.isEmpty() ? QString("png") : suffix;
    // 透明背景只临时切换渲染器清屏/背景策略，抓帧后立即恢复
    const bool previous = m_rhiWidget->isTransparentBackground();
    if (transparent) {
        m_rhiWidget->setTransparentBackground(true);
    }
    const bool ok = m_rhiWidget->saveScreenshotEx(path, format, 95);
    if (transparent) {
        m_rhiWidget->setTransparentBackground(previous);
    }
    return ok;
}

/// @brief 导出转盘序列：每帧绕 Y 轴旋转 360/frames 度并保存为 frame_NNN.png
/// 用 processEvents 让渲染控件刷新，帧间短暂 sleep 避免截图早于画面更新
bool MainWindow::exportTurntable(const QString& dir, int frames,
                                 QString* errorMessage) {
    if (!m_rhiWidget || dir.isEmpty() || frames <= 0) {
        if (errorMessage) {
            *errorMessage = "No active view or invalid frame count.";
        }
        return false;
    }
    QDir outputDir(dir);
    if (!QDir().mkpath(dir)) {
        if (errorMessage) {
            *errorMessage = "Cannot create directory: " + dir;
        }
        return false;
    }

    const float stepDegrees = 360.0f / float(frames);
    for (int frame = 0; frame < frames; ++frame) {
        const QString path = outputDir.filePath(
            QString("frame_%1.png").arg(frame, 3, 10, QChar('0')));
        if (!m_rhiWidget->saveScreenshotEx(path, "png", 95)) {
            if (errorMessage) {
                *errorMessage = "Failed to save " + path;
            }
            return false;
        }
        m_rhiWidget->orbitCamera(stepDegrees);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QThread::msleep(40);
    }
    qInfo().noquote() << "Turntable exported:" << dir
                      << QString("(%1 frames)").arg(frames);
    return true;
}

/// @brief 导出前/侧/顶/等轴测四张视图截图（视图预设 0/2/4/6）
/// 每张截图前等待一帧完成，文件名固定为 front/side/top/iso.png
bool MainWindow::exportViewScreenshots(const QString& dir,
                                       QString* errorMessage) {
    if (!m_rhiWidget || dir.isEmpty()) {
        if (errorMessage) {
            *errorMessage = "No active view.";
        }
        return false;
    }
    if (!QDir().mkpath(dir)) {
        if (errorMessage) {
            *errorMessage = "Cannot create directory: " + dir;
        }
        return false;
    }
    struct ViewShot {
        int preset;
        const char* name;
    };
    const ViewShot shots[] = {
        {0, "front"}, {2, "side"}, {4, "top"}, {6, "iso"}};
    for (const ViewShot& shot : shots) {
        m_rhiWidget->applyViewPreset(shot.preset);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QThread::msleep(80);
        const QString path = QDir(dir).filePath(
            QString("%1.png").arg(QString::fromLatin1(shot.name)));
        if (!m_rhiWidget->saveScreenshotEx(path, "png", 95)) {
            if (errorMessage) {
                *errorMessage = "Failed to save " + path;
            }
            return false;
        }
    }
    qInfo().noquote() << "View screenshots exported:" << dir;
    return true;
}

/// @brief 导出四视图 2x2 拼图：前/左/顶/等轴测各抓一帧后内存合成单张 PNG
/// 与 exportViewScreenshots 一致，导出后相机停留在最后一个预设
bool MainWindow::exportViewCollage(const QString& path,
                                   QString* errorMessage) {
    if (!m_rhiWidget || path.isEmpty()) {
        if (errorMessage) {
            *errorMessage = "No active view.";
        }
        return false;
    }

    const int presets[] = {0, 2, 4, 6};
    QVector<QImage> frames;
    frames.reserve(4);
    for (int preset : presets) {
        m_rhiWidget->applyViewPreset(preset);
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QThread::msleep(80);
        const QImage frame = m_rhiWidget->grabScreenshot();
        if (frame.isNull()) {
            if (errorMessage) {
                *errorMessage = "Failed to grab view screenshot.";
            }
            return false;
        }
        frames.append(frame);
    }

    const int width = frames.first().width();
    const int height = frames.first().height();
    QImage collage(width * 2, height * 2, QImage::Format_RGB32);
    collage.fill(Qt::black);
    QPainter painter(&collage);
    for (int i = 0; i < frames.size(); ++i) {
        painter.drawImage(QPoint((i % 2) * width, (i / 2) * height), frames[i]);
    }
    painter.end();

    if (!collage.save(path, "png")) {
        if (errorMessage) {
            *errorMessage = "Failed to save " + path;
        }
        return false;
    }
    qInfo().noquote() << "View collage exported:" << path;
    return true;
}

bool MainWindow::saveDiagnosticsReport(const QString& path) {
    if (!m_rhiWidget || path.isEmpty()) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        return false;
    }
    return file.write(m_rhiWidget->diagnosticsReport().toUtf8()) >= 0;
}

bool MainWindow::saveDiagnosticPackage(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }

    QString environment = Log::environmentSnapshot();
    if (m_rhiWidget) {
        environment += "\n\n[Renderer]\n" + m_rhiWidget->graphicsInfo();
        environment += "\n\n[Render statistics]\n" +
                       m_rhiWidget->renderStatsText();
    }
    const GlobalPreferences prefs = currentPreferences();
    environment +=
        QString("\n\n[Preferences]\n"
                "renderMode=%1\ndisplayStyle=%2\nmsaa=%3\nfxaa=%4\nao=%5\n"
                "tonemap=%6\nexposure=%7\nmeasureUnit=%8\ngizmoMode=%9\n"
                "gizmoLocal=%10\n")
            .arg(prefs.renderMode)
            .arg(prefs.displayStyle)
            .arg(prefs.msaa)
            .arg(prefs.fxaa)
            .arg(prefs.ao)
            .arg(prefs.tonemap)
            .arg(double(prefs.exposure), 0, 'f', 3)
            .arg(prefs.measureUnit)
            .arg(prefs.gizmoMode)
            .arg(prefs.gizmoLocal);

    const QByteArray logData = Log::recentLines(1000).join('\n').toUtf8();
    const QByteArray sceneData =
        QJsonDocument(captureSceneState()).toJson(QJsonDocument::Indented);

    QZipWriter zip(path);
    if (!zip.isWritable()) {
        qWarning() << "Diagnostic package is not writable:" << path;
        return false;
    }
    zip.addFile("environment.txt", environment.toUtf8());
    zip.addFile("log.txt", logData);
    zip.addFile("scene.json", sceneData);
    zip.close();

    const bool ok = zip.status() == QZipWriter::NoError;
    if (ok) {
        qInfo().noquote() << "Diagnostic package exported:" << path;
    } else {
        qWarning() << "Diagnostic package failed:" << path;
    }
    return ok;
}
