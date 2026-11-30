#pragma once
#include <QDialog>
#include <QVector>
#include <QDoubleSpinBox>
#include "../core/Light.h"

class QListWidget;
class QComboBox;
class QCheckBox;
class QLabel;
class QPushButton;

/// @brief 多光源管理对话框
///
/// 左侧为灯光列表（最多 8 盏，阴影只由第一盏产生），右侧编辑当前灯光
/// 的类型、颜色、位置/方向、强度、衰减半径与聚光锥角。编辑实时写回，
/// 点击 OK 后通过 getLights() 取回整个列表。
class LightDialog : public QDialog {
    Q_OBJECT
public:
    explicit LightDialog(const QVector<Light>& lights, QWidget* parent = nullptr);

    QVector<Light> getLights() const { return m_lights; }

private slots:
    void onSelectionChanged();
    void onAddLight();
    void onRemoveLight();
    void onDuplicateLight();
    void onLightColor();

private:
    void setupUI();
    void refreshList();
    void writeLightToForm(int index);
    void readFormIntoLight();
    Light makeDefaultLight() const;

    QVector<Light> m_lights;
    int m_current = -1;
    bool m_updating = false;

    QListWidget* m_list = nullptr;
    QComboBox* m_typeCombo = nullptr;
    QLabel* m_colorLabel = nullptr;
    QDoubleSpinBox* m_posXSpin = nullptr;
    QDoubleSpinBox* m_posYSpin = nullptr;
    QDoubleSpinBox* m_posZSpin = nullptr;
    QDoubleSpinBox* m_dirXSpin = nullptr;
    QDoubleSpinBox* m_dirYSpin = nullptr;
    QDoubleSpinBox* m_dirZSpin = nullptr;
    QDoubleSpinBox* m_intensitySpin = nullptr;
    QDoubleSpinBox* m_rangeSpin = nullptr;
    QDoubleSpinBox* m_innerSpin = nullptr;
    QDoubleSpinBox* m_outerSpin = nullptr;
    QCheckBox* m_enabledCheck = nullptr;
};
