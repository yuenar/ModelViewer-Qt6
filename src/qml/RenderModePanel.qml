// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0
//
// 渲染模式 / 显示风格 / 显示选项侧滑面板（右侧 Drawer）。
// 枚举值与 src/renderer/RhiRenderer.h 的 RenderMode(0-11) 和
// DisplayStyle(0-3) 一一对应。

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Dialogs
import QtQuick.Layouts
import ModelViewer

Drawer {
    id: panel

    edge: Qt.RightEdge
    width: Math.min(parent.width * 0.78, 340)
    // Drawer 的隐式高度来自 contentItem；内容用 Flickable 铺满时隐式高度为 0，
    // 必须显式给出窗口高度，否则面板只会展开成顶部一条细条。
    height: parent ? parent.height : 0

    signal renderModeSelected(int mode)
    signal displayStyleSelected(int style)

    // 与 RhiRenderer::RenderMode 对齐（12 项）
    readonly property var renderModes: [
        { name: qsTr("Phong 着色"),    value: 0 },
        { name: qsTr("线框模式"),      value: 1 },
        { name: qsTr("法线着色"),      value: 2 },
        { name: qsTr("面法线"),        value: 3 },
        { name: qsTr("顶点法线"),      value: 4 },
        { name: qsTr("平面着色"),      value: 5 },
        { name: qsTr("PBR 渲染"),      value: 6 },
        { name: qsTr("阴影映射"),      value: 7 },
        { name: qsTr("天空盒"),        value: 8 },
        { name: qsTr("选择高亮"),      value: 9 },
        { name: qsTr("剖面裁剪"),      value: 10 },
        { name: qsTr("分屏对比"),      value: 11 }
    ]

    // 与 RhiRenderer::DisplayStyle 对齐（4 项）
    readonly property var displayStyles: [
        { name: qsTr("着色"),          value: 0 },
        { name: qsTr("线框"),          value: 1 },
        { name: qsTr("线框 + 着色"),   value: 2 },
        { name: qsTr("拟真"),          value: 3 }
    ]

    property int currentRenderMode: 0
    property int currentDisplayStyle: 0

    Flickable {
        anchors.fill: parent
        contentWidth: width
        contentHeight: content.height
        clip: true

        ColumnLayout {
            id: content
            width: panel.width
            spacing: 4

            Label {
                Layout.topMargin: 12
                Layout.leftMargin: 16
                text: qsTr("渲染模式")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            Repeater {
                model: panel.renderModes

                ItemDelegate {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData.name
                    highlighted: modelData.value === panel.currentRenderMode

                    onClicked: {
                        panel.currentRenderMode = modelData.value
                        panel.renderModeSelected(modelData.value)
                    }
                }
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("显示风格")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            Repeater {
                model: panel.displayStyles

                ItemDelegate {
                    required property var modelData
                    Layout.fillWidth: true
                    text: modelData.name
                    highlighted: modelData.value === panel.currentDisplayStyle

                    onClicked: {
                        panel.currentDisplayStyle = modelData.value
                        panel.displayStyleSelected(modelData.value)
                    }
                }
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("显示选项")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("坐标轴")
                checked: ViewerBridge.axisVisible
                onToggled: ViewerBridge.setAxisVisible(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("地面网格")
                checked: ViewerBridge.gridVisible
                onToggled: ViewerBridge.setGridVisible(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("视锥剔除")
                checked: ViewerBridge.cullingEnabled
                onToggled: ViewerBridge.setCullingEnabled(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("距离 LOD")
                checked: ViewerBridge.lodEnabled
                onToggled: ViewerBridge.setLodEnabled(checked)
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("贴图质量（下次加载生效）")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            ComboBox {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                model: [qsTr("高 (2048)"), qsTr("中 (1024)"), qsTr("低 (512)")]
                currentIndex: ViewerBridge.textureQuality
                onActivated: ViewerBridge.setTextureQuality(index)
            }

            Label {
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                text: qsTr("贴图内存: ") + ViewerBridge.textureBudgetText
                font.pixelSize: 11
                color: "#9aa0b0"
                wrapMode: Text.Wrap
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("材质与光照")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                spacing: 12

                Rectangle {
                    width: 36
                    height: 36
                    radius: 6
                    color: ViewerBridge.materialColor
                    border.width: 1
                    border.color: "#66ffffff"
                }

                Button {
                    text: qsTr("选择材质颜色")
                    onClicked: materialColorDialog.open()
                }

                Item { Layout.fillWidth: true }
            }

            Label {
                Layout.leftMargin: 16
                text: qsTr("金属度")
                font.pixelSize: 12
                color: "#9aa0b0"
            }
            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.0
                to: 1.0
                value: ViewerBridge.metallic
                onMoved: ViewerBridge.setMetallic(value)
            }

            Label {
                Layout.leftMargin: 16
                text: qsTr("粗糙度")
                font.pixelSize: 12
                color: "#9aa0b0"
            }
            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.0
                to: 1.0
                value: ViewerBridge.roughness
                onMoved: ViewerBridge.setRoughness(value)
            }

            Label {
                Layout.leftMargin: 16
                text: qsTr("不透明度")
                font.pixelSize: 12
                color: "#9aa0b0"
            }
            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.05
                to: 1.0
                value: ViewerBridge.opacity
                onMoved: ViewerBridge.setOpacity(value)
            }

            Label {
                Layout.leftMargin: 16
                text: qsTr("灯光强度")
                font.pixelSize: 12
                color: "#9aa0b0"
            }
            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.0
                to: 4.0
                value: ViewerBridge.lightIntensity
                onMoved: ViewerBridge.setLightIntensity(value)
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("后处理")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("FXAA")
                checked: ViewerBridge.fxaaEnabled
                onToggled: ViewerBridge.setFxaaEnabled(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("深度 AO")
                checked: ViewerBridge.aoEnabled
                onToggled: ViewerBridge.setAoEnabled(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("色调映射 (ACES)")
                checked: ViewerBridge.toneMappingEnabled
                onToggled: ViewerBridge.setToneMappingEnabled(checked)
            }

            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.05
                to: 8.0
                enabled: ViewerBridge.toneMappingEnabled
                value: ViewerBridge.exposure
                onMoved: ViewerBridge.setExposure(value)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("泛光 Bloom")
                checked: ViewerBridge.bloomEnabled
                onToggled: ViewerBridge.setBloomEnabled(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("暗角 Vignette")
                checked: ViewerBridge.vignetteEnabled
                onToggled: ViewerBridge.setVignetteEnabled(checked)
            }

            SwitchDelegate {
                Layout.fillWidth: true
                text: qsTr("深度描边")
                checked: ViewerBridge.outlineEnabled
                onToggled: ViewerBridge.setOutlineEnabled(checked)
            }

            Label {
                Layout.topMargin: 16
                Layout.leftMargin: 16
                text: qsTr("法线长度（法线模式）")
                font.pixelSize: 12
                font.bold: true
                color: "#9aa0b0"
            }

            Slider {
                Layout.fillWidth: true
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                from: 0.02
                to: 0.6
                value: ViewerBridge.normalLength
                onMoved: ViewerBridge.setNormalLength(value)
            }

            Item {
                Layout.fillWidth: true
                Layout.preferredHeight: 24
            }
        }
    }

    ColorDialog {
        id: materialColorDialog
        title: qsTr("材质颜色")
        selectedColor: ViewerBridge.materialColor
        onAccepted: ViewerBridge.setMaterialColor(selectedColor)
    }
}
