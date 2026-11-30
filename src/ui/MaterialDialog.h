#pragma once
#include <QDialog>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QPushButton>
#include <QColorDialog>
#include <QComboBox>
#include <QCheckBox>
#include "../core/Material.h"

class MaterialDialog : public QDialog {
    Q_OBJECT
public:
    explicit MaterialDialog(const Material& material, QWidget* parent = nullptr);
    Material getMaterial() const;
    
private slots:
    void onAmbientColor();
    void onDiffuseColor();
    void onSpecularColor();
    
private:
    void setupUI();
    
    Material m_material;
    
    QLabel* m_ambientLabel = nullptr;
    QLabel* m_diffuseLabel = nullptr;
    QLabel* m_specularLabel = nullptr;
    QDoubleSpinBox* m_shininessSpin = nullptr;
    QDoubleSpinBox* m_metallicSpin = nullptr;
    QDoubleSpinBox* m_roughnessSpin = nullptr;
    QDoubleSpinBox* m_opacitySpin = nullptr;
    QDoubleSpinBox* m_alphaCutoffSpin = nullptr;
    QComboBox* m_alphaModeCombo = nullptr;
    QDoubleSpinBox* m_normalScaleSpin = nullptr;
    QCheckBox* m_normalFlipYCheck = nullptr;
    
    QPushButton* m_okButton = nullptr;
    QPushButton* m_cancelButton = nullptr;
};
