#include "MaterialDialog.h"
#include <QGridLayout>

MaterialDialog::MaterialDialog(const Material& material, QWidget* parent)
    : QDialog(parent), m_material(material)
{
    setupUI();
    setWindowTitle(tr("Material Settings"));
    setModal(true);
}

void MaterialDialog::setupUI() {
    auto* layout = new QVBoxLayout(this);
    
    auto* gridLayout = new QGridLayout();
    
    // Ambient color
    m_ambientLabel = new QLabel(this);
    m_ambientLabel->setStyleSheet("background-color: " + QColor::fromRgbF(
        m_material.ambient.x(), m_material.ambient.y(), m_material.ambient.z()).name());
    m_ambientLabel->setMinimumSize(50, 25);
    m_ambientLabel->setFrameStyle(QFrame::Box);
    
    auto* ambientButton = new QPushButton(tr("Ambient Color"), this);
    connect(ambientButton, &QPushButton::clicked, this, &MaterialDialog::onAmbientColor);
    
    gridLayout->addWidget(ambientButton, 0, 0);
    gridLayout->addWidget(m_ambientLabel, 0, 1);
    
    // Diffuse color
    m_diffuseLabel = new QLabel(this);
    m_diffuseLabel->setStyleSheet("background-color: " + QColor::fromRgbF(
        m_material.diffuse.x(), m_material.diffuse.y(), m_material.diffuse.z()).name());
    m_diffuseLabel->setMinimumSize(50, 25);
    m_diffuseLabel->setFrameStyle(QFrame::Box);
    
    auto* diffuseButton = new QPushButton(tr("Diffuse Color"), this);
    connect(diffuseButton, &QPushButton::clicked, this, &MaterialDialog::onDiffuseColor);
    
    gridLayout->addWidget(diffuseButton, 1, 0);
    gridLayout->addWidget(m_diffuseLabel, 1, 1);
    
    // Specular color
    m_specularLabel = new QLabel(this);
    m_specularLabel->setStyleSheet("background-color: " + QColor::fromRgbF(
        m_material.specular.x(), m_material.specular.y(), m_material.specular.z()).name());
    m_specularLabel->setMinimumSize(50, 25);
    m_specularLabel->setFrameStyle(QFrame::Box);
    
    auto* specularButton = new QPushButton(tr("Specular Color"), this);
    connect(specularButton, &QPushButton::clicked, this, &MaterialDialog::onSpecularColor);
    
    gridLayout->addWidget(specularButton, 2, 0);
    gridLayout->addWidget(m_specularLabel, 2, 1);
    
    // Shininess
    auto* shininessLabel = new QLabel(tr("Shininess:"), this);
    m_shininessSpin = new QDoubleSpinBox(this);
    m_shininessSpin->setRange(1.0, 128.0);
    m_shininessSpin->setValue(m_material.shininess);
    
    gridLayout->addWidget(shininessLabel, 3, 0);
    gridLayout->addWidget(m_shininessSpin, 3, 1);
    
    // Metallic（PBR）
    auto* metallicLabel = new QLabel(tr("Metallic:"), this);
    m_metallicSpin = new QDoubleSpinBox(this);
    m_metallicSpin->setRange(0.0, 1.0);
    m_metallicSpin->setSingleStep(0.05);
    m_metallicSpin->setValue(m_material.metallic);
    
    gridLayout->addWidget(metallicLabel, 4, 0);
    gridLayout->addWidget(m_metallicSpin, 4, 1);
    
    // Roughness（PBR）
    auto* roughnessLabel = new QLabel(tr("Roughness:"), this);
    m_roughnessSpin = new QDoubleSpinBox(this);
    m_roughnessSpin->setRange(0.0, 1.0);
    m_roughnessSpin->setSingleStep(0.05);
    m_roughnessSpin->setValue(m_material.roughness);
    
    gridLayout->addWidget(roughnessLabel, 5, 0);
    gridLayout->addWidget(m_roughnessSpin, 5, 1);

    // Opacity（透明度）
    auto* opacityLabel = new QLabel(tr("Opacity:"), this);
    m_opacitySpin = new QDoubleSpinBox(this);
    m_opacitySpin->setRange(0.0, 1.0);
    m_opacitySpin->setSingleStep(0.05);
    m_opacitySpin->setValue(m_material.opacity);

    gridLayout->addWidget(opacityLabel, 6, 0);
    gridLayout->addWidget(m_opacitySpin, 6, 1);

    // Alpha mode（不透明 / 遮罩 / 混合）
    auto* alphaModeLabel = new QLabel(tr("Alpha Mode:"), this);
    m_alphaModeCombo = new QComboBox(this);
    m_alphaModeCombo->addItems({tr("Opaque"), tr("Mask (alpha test)"),
                                tr("Blend")});
    m_alphaModeCombo->setCurrentIndex(qBound(0, m_material.alphaMode, 2));

    gridLayout->addWidget(alphaModeLabel, 7, 0);
    gridLayout->addWidget(m_alphaModeCombo, 7, 1);

    // Alpha cutoff（遮罩阈值）
    auto* cutoffLabel = new QLabel(tr("Alpha Cutoff:"), this);
    m_alphaCutoffSpin = new QDoubleSpinBox(this);
    m_alphaCutoffSpin->setRange(0.0, 1.0);
    m_alphaCutoffSpin->setSingleStep(0.05);
    m_alphaCutoffSpin->setValue(m_material.alphaCutoff);

    gridLayout->addWidget(cutoffLabel, 8, 0);
    gridLayout->addWidget(m_alphaCutoffSpin, 8, 1);

    // 法线贴图强度（仅 PBR + 法线贴图时生效）
    auto* normalScaleLabel = new QLabel(tr("Normal Scale:"), this);
    m_normalScaleSpin = new QDoubleSpinBox(this);
    m_normalScaleSpin->setRange(0.0, 4.0);
    m_normalScaleSpin->setSingleStep(0.1);
    m_normalScaleSpin->setValue(m_material.normalScale);

    gridLayout->addWidget(normalScaleLabel, 9, 0);
    gridLayout->addWidget(m_normalScaleSpin, 9, 1);

    // 法线贴图 Y 方向（DirectX 约定的贴图需勾选）
    m_normalFlipYCheck = new QCheckBox(tr("Flip Normal Y (DirectX)"), this);
    m_normalFlipYCheck->setChecked(m_material.normalFlipY);

    gridLayout->addWidget(m_normalFlipYCheck, 10, 0, 1, 2);

    layout->addLayout(gridLayout);
    
    // Buttons
    auto* buttonLayout = new QHBoxLayout();
    m_okButton = new QPushButton(tr("OK"), this);
    m_cancelButton = new QPushButton(tr("Cancel"), this);
    
    buttonLayout->addWidget(m_okButton);
    buttonLayout->addWidget(m_cancelButton);
    
    connect(m_okButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    
    layout->addLayout(buttonLayout);
}

Material MaterialDialog::getMaterial() const {
    Material mat = m_material;
    mat.shininess = m_shininessSpin->value();
    mat.metallic = m_metallicSpin->value();
    mat.roughness = m_roughnessSpin->value();
    mat.opacity = float(m_opacitySpin->value());
    mat.alphaMode = m_alphaModeCombo->currentIndex();
    // 降低不透明度却仍选“Opaque”时，自动切到混合，否则数值不生效
    if (mat.alphaMode == 0 && mat.opacity < 0.999f) {
        mat.alphaMode = 2;
    }
    mat.alphaCutoff = float(m_alphaCutoffSpin->value());
    mat.normalScale = float(m_normalScaleSpin->value());
    mat.normalFlipY = m_normalFlipYCheck->isChecked();
    return mat;
}

void MaterialDialog::onAmbientColor() {
    QColor color = QColorDialog::getColor(QColor::fromRgbF(
        m_material.ambient.x(), m_material.ambient.y(), m_material.ambient.z()), this);
    if (color.isValid()) {
        m_material.ambient = QVector3D(color.redF(), color.greenF(), color.blueF());
        m_ambientLabel->setStyleSheet("background-color: " + color.name());
    }
}

void MaterialDialog::onDiffuseColor() {
    QColor color = QColorDialog::getColor(QColor::fromRgbF(
        m_material.diffuse.x(), m_material.diffuse.y(), m_material.diffuse.z()), this);
    if (color.isValid()) {
        m_material.diffuse = QVector3D(color.redF(), color.greenF(), color.blueF());
        m_diffuseLabel->setStyleSheet("background-color: " + color.name());
    }
}

void MaterialDialog::onSpecularColor() {
    QColor color = QColorDialog::getColor(QColor::fromRgbF(
        m_material.specular.x(), m_material.specular.y(), m_material.specular.z()), this);
    if (color.isValid()) {
        m_material.specular = QVector3D(color.redF(), color.greenF(), color.blueF());
        m_specularLabel->setStyleSheet("background-color: " + color.name());
    }
}
