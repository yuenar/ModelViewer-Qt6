#include "LightDialog.h"

#include <QBrush>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

LightDialog::LightDialog(const QVector<Light>& lights, QWidget* parent)
    : QDialog(parent), m_lights(lights) {
    if (m_lights.isEmpty()) {
        m_lights.append(makeDefaultLight());
    }
    setupUI();
    setWindowTitle(tr("Light Settings"));
    setModal(true);
    refreshList();
    if (m_list->count() > 0) {
        m_list->setCurrentRow(0);
    }
}

Light LightDialog::makeDefaultLight() const {
    Light light;
    light.type = LightType::Point;
    light.position = QVector3D(5.0f, 5.0f, 5.0f);
    light.direction = QVector3D(0.0f, -1.0f, 0.0f);
    light.intensity = 1.0f;
    light.range = 0.0f;
    return light;
}

static QString lightTypeName(LightType type) {
    switch (type) {
        case LightType::Directional:
            return QCoreApplication::translate("LightDialog", "Directional");
        case LightType::Spot:
            return QCoreApplication::translate("LightDialog", "Spot");
        case LightType::Point:
            break;
    }
    return QCoreApplication::translate("LightDialog", "Point");
}

void LightDialog::setupUI() {
    auto* layout = new QVBoxLayout(this);
    auto* content = new QHBoxLayout();

    // ── 左侧：灯光列表与增删按钮 ────────────────────────────
    auto* listLayout = new QVBoxLayout();
    m_list = new QListWidget(this);
    m_list->setMinimumWidth(180);
    listLayout->addWidget(m_list);

    auto* listButtons = new QHBoxLayout();
    auto* addButton = new QPushButton(tr("Add"), this);
    auto* removeButton = new QPushButton(tr("Remove"), this);
    auto* duplicateButton = new QPushButton(tr("Duplicate"), this);
    listButtons->addWidget(addButton);
    listButtons->addWidget(removeButton);
    listButtons->addWidget(duplicateButton);
    listLayout->addLayout(listButtons);

    auto* listHint = new QLabel(tr("Light 1 casts shadows (max 8)"), this);
    listLayout->addWidget(listHint);

    content->addLayout(listLayout, 1);

    // ── 右侧：当前灯光参数 ──────────────────────────────────
    auto* form = new QFormLayout();

    m_typeCombo = new QComboBox(this);
    m_typeCombo->addItems({tr("Directional"), tr("Point"), tr("Spot")});
    form->addRow(tr("Type:"), m_typeCombo);

    auto* colorRow = new QHBoxLayout();
    m_colorLabel = new QLabel(this);
    m_colorLabel->setMinimumSize(60, 24);
    m_colorLabel->setFrameStyle(QFrame::Box);
    auto* colorButton = new QPushButton(tr("Color..."), this);
    colorRow->addWidget(m_colorLabel);
    colorRow->addWidget(colorButton);
    colorRow->addStretch();
    form->addRow(tr("Color:"), colorRow);

    m_posXSpin = new QDoubleSpinBox(this);
    m_posYSpin = new QDoubleSpinBox(this);
    m_posZSpin = new QDoubleSpinBox(this);
    for (QDoubleSpinBox* spin : {m_posXSpin, m_posYSpin, m_posZSpin}) {
        spin->setRange(-10000.0, 10000.0);
        spin->setSingleStep(0.1);
    }
    auto* posRow = new QHBoxLayout();
    posRow->addWidget(new QLabel("X", this));
    posRow->addWidget(m_posXSpin);
    posRow->addWidget(new QLabel("Y", this));
    posRow->addWidget(m_posYSpin);
    posRow->addWidget(new QLabel("Z", this));
    posRow->addWidget(m_posZSpin);
    form->addRow(tr("Position:"), posRow);

    m_dirXSpin = new QDoubleSpinBox(this);
    m_dirYSpin = new QDoubleSpinBox(this);
    m_dirZSpin = new QDoubleSpinBox(this);
    for (QDoubleSpinBox* spin : {m_dirXSpin, m_dirYSpin, m_dirZSpin}) {
        spin->setRange(-1.0, 1.0);
        spin->setSingleStep(0.05);
        spin->setDecimals(3);
    }
    auto* dirRow = new QHBoxLayout();
    dirRow->addWidget(new QLabel("X", this));
    dirRow->addWidget(m_dirXSpin);
    dirRow->addWidget(new QLabel("Y", this));
    dirRow->addWidget(m_dirYSpin);
    dirRow->addWidget(new QLabel("Z", this));
    dirRow->addWidget(m_dirZSpin);
    form->addRow(tr("Direction:"), dirRow);

    m_intensitySpin = new QDoubleSpinBox(this);
    m_intensitySpin->setRange(0.0, 20.0);
    m_intensitySpin->setSingleStep(0.1);
    form->addRow(tr("Intensity:"), m_intensitySpin);

    m_rangeSpin = new QDoubleSpinBox(this);
    m_rangeSpin->setRange(0.0, 10000.0);
    m_rangeSpin->setSingleStep(1.0);
    m_rangeSpin->setToolTip(
        tr("Point/spot attenuation radius; 0 = no attenuation"));
    form->addRow(tr("Range:"), m_rangeSpin);

    m_innerSpin = new QDoubleSpinBox(this);
    m_innerSpin->setRange(0.0, 89.0);
    m_innerSpin->setSingleStep(1.0);
    form->addRow(tr("Spot Inner (deg):"), m_innerSpin);

    m_outerSpin = new QDoubleSpinBox(this);
    m_outerSpin->setRange(1.0, 89.9);
    m_outerSpin->setSingleStep(1.0);
    form->addRow(tr("Spot Outer (deg):"), m_outerSpin);

    m_enabledCheck = new QCheckBox(tr("Enabled"), this);
    form->addRow(QString(), m_enabledCheck);

    content->addLayout(form, 2);
    layout->addLayout(content);

    // ── 底部按钮 ────────────────────────────────────────────
    auto* buttonLayout = new QHBoxLayout();
    buttonLayout->addStretch();
    auto* okButton = new QPushButton(tr("OK"), this);
    auto* cancelButton = new QPushButton(tr("Cancel"), this);
    buttonLayout->addWidget(okButton);
    buttonLayout->addWidget(cancelButton);
    layout->addLayout(buttonLayout);

    connect(okButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(colorButton, &QPushButton::clicked, this, &LightDialog::onLightColor);
    connect(addButton, &QPushButton::clicked, this, &LightDialog::onAddLight);
    connect(removeButton, &QPushButton::clicked, this,
            &LightDialog::onRemoveLight);
    connect(duplicateButton, &QPushButton::clicked, this,
            &LightDialog::onDuplicateLight);
    connect(m_list, &QListWidget::currentRowChanged, this,
            &LightDialog::onSelectionChanged);

    const QVector<QDoubleSpinBox*> spins = {
        m_posXSpin, m_posYSpin, m_posZSpin, m_dirXSpin,
        m_dirYSpin, m_dirZSpin, m_intensitySpin, m_rangeSpin,
        m_innerSpin, m_outerSpin};
    for (QDoubleSpinBox* spin : spins) {
        connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                [this](double) { readFormIntoLight(); });
    }
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { readFormIntoLight(); });
    connect(m_enabledCheck, &QCheckBox::toggled, this,
            [this](bool) { readFormIntoLight(); });

    m_updating = true;
    adjustSize();
    m_updating = false;
}

void LightDialog::refreshList() {
    const int previous = m_current;
    m_updating = true;
    m_list->clear();
    for (int i = 0; i < m_lights.size(); ++i) {
        const Light& light = m_lights[i];
        const QString name =
            QString("%1  %2").arg(i + 1).arg(lightTypeName(light.type));
        auto* item = new QListWidgetItem(name, m_list);
        if (!light.enabled) {
            item->setForeground(Qt::gray);
        }
    }
    if (previous >= 0 && previous < m_list->count()) {
        m_list->setCurrentRow(previous);
    }
    m_updating = false;
}

void LightDialog::onSelectionChanged() {
    if (m_updating) {
        return;
    }
    const int row = m_list->currentRow();
    if (row < 0 || row >= m_lights.size()) {
        return;
    }
    m_current = row;
    writeLightToForm(row);
}

void LightDialog::writeLightToForm(int index) {
    if (index < 0 || index >= m_lights.size()) {
        return;
    }
    const Light& light = m_lights[index];
    m_updating = true;
    m_typeCombo->setCurrentIndex(int(light.type));
    m_colorLabel->setStyleSheet("background-color: " + QColor::fromRgbF(
        light.color.x(), light.color.y(), light.color.z()).name());
    m_posXSpin->setValue(light.position.x());
    m_posYSpin->setValue(light.position.y());
    m_posZSpin->setValue(light.position.z());
    m_dirXSpin->setValue(light.direction.x());
    m_dirYSpin->setValue(light.direction.y());
    m_dirZSpin->setValue(light.direction.z());
    m_intensitySpin->setValue(light.intensity);
    m_rangeSpin->setValue(light.range);
    m_innerSpin->setValue(light.innerConeDegrees);
    m_outerSpin->setValue(light.outerConeDegrees);
    m_enabledCheck->setChecked(light.enabled);
    m_updating = false;
}

void LightDialog::readFormIntoLight() {
    if (m_updating || m_current < 0 || m_current >= m_lights.size()) {
        return;
    }
    Light& light = m_lights[m_current];
    light.type = LightType(m_typeCombo->currentIndex());
    light.position = QVector3D(float(m_posXSpin->value()),
                               float(m_posYSpin->value()),
                               float(m_posZSpin->value()));
    light.direction = QVector3D(float(m_dirXSpin->value()),
                                float(m_dirYSpin->value()),
                                float(m_dirZSpin->value()));
    light.intensity = float(m_intensitySpin->value());
    light.range = float(m_rangeSpin->value());
    light.innerConeDegrees = float(m_innerSpin->value());
    light.outerConeDegrees = float(m_outerSpin->value());
    light.enabled = m_enabledCheck->isChecked();
    light.castShadow = (m_current == 0);

    // 刷新列表项文本
    m_updating = true;
    if (QListWidgetItem* item = m_list->item(m_current)) {
        item->setText(QString("%1  %2")
                          .arg(m_current + 1)
                          .arg(lightTypeName(light.type)));
        item->setForeground(light.enabled ? QBrush(Qt::black)
                                         : QBrush(Qt::gray));
    }
    m_updating = false;
}

void LightDialog::onAddLight() {
    if (m_lights.size() >= 8) {
        return;
    }
    Light light = makeDefaultLight();
    light.position = QVector3D(float(m_lights.size() * 3.0f), 5.0f, 5.0f);
    m_lights.append(light);
    refreshList();
    m_list->setCurrentRow(m_lights.size() - 1);
}

void LightDialog::onRemoveLight() {
    if (m_lights.size() <= 1 || m_current < 0) {
        return;
    }
    m_lights.removeAt(m_current);
    m_current = qMin(m_current, m_lights.size() - 1);
    refreshList();
    m_list->setCurrentRow(m_current);
}

void LightDialog::onDuplicateLight() {
    if (m_current < 0 || m_lights.size() >= 8) {
        return;
    }
    Light copy = m_lights[m_current];
    copy.position += QVector3D(0.5f, 0.0f, 0.5f);
    m_lights.append(copy);
    refreshList();
    m_list->setCurrentRow(m_lights.size() - 1);
}

void LightDialog::onLightColor() {
    if (m_current < 0 || m_current >= m_lights.size()) {
        return;
    }
    const Light& light = m_lights[m_current];
    const QColor color = QColorDialog::getColor(
        QColor::fromRgbF(light.color.x(), light.color.y(), light.color.z()),
        this, tr("Light Color"));
    if (!color.isValid()) {
        return;
    }
    m_lights[m_current].color =
        QVector3D(color.redF(), color.greenF(), color.blueF());
    m_colorLabel->setStyleSheet("background-color: " + color.name());
}
