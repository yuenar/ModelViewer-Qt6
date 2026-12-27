// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0
//
// 移动端主界面（Android）：RhiView 3D 视图 + 手势层 + 工具栏 +
// 渲染模式侧滑面板 + 底部统计 HUD + 模型列表页（StackView 第二页）。

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import ModelViewer

ApplicationWindow {
    id: root
    visible: true
    title: qsTr("ModelViewer")
    Material.theme: Material.Dark
    color: "#0e0e14"

    StackView {
        id: pageStack
        anchors.fill: parent
        // 从 contentItem 读取 SafeArea，避免在自身上修改 anchors.*Margin 触发绑定循环
        anchors.topMargin: root.contentItem.SafeArea.margins.top
        anchors.bottomMargin: root.contentItem.SafeArea.margins.bottom
        initialItem: mainViewComponent
    }

    // ── 主视图（初始页，StackView push 时保留不销毁）──────────────
    Component {
        id: mainViewComponent

        Item {
            id: mainView

            ViewerToolBar {
                id: toolBar
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                title: ViewerBridge.modelLabel
                onMenuRequested: menuDrawer.open()
            }

            // 3D 渲染区域（MobileRhiItem，渲染线程）
            RhiView {
                id: rhiView
                anchors.top: toolBar.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: hudBar.top
                bridge: ViewerBridge
            }

            // 手势覆盖层（单指旋转 / 双指平移缩放 / 双击适配 / 长按拾取）
            GestureArea {
                id: gestureArea
                anchors.fill: rhiView
                onGestureBegin: (x, y) => ViewerBridge.beginRotateGesture(x, y)
                onRotated: (x, y, vw, vh) => ViewerBridge.rotateAt(x, y, vw, vh)
                onRotationDelta: (dx, dy, vw, vh) =>
                                     ViewerBridge.rotateBy(dx, dy, vw, vh)
                onPanned: (dx, dy) => ViewerBridge.panGesture(dx, dy)
                onZoomed: (delta) => ViewerBridge.zoomGesture(delta)
                onRolled: (degrees) => ViewerBridge.rollCamera(degrees)
                onDoubleTapped: ViewerBridge.resetView()
                onLongPressed: (x, y, vw, vh) =>
                                   ViewerBridge.pickObject(x, y, vw, vh)
            }

            // ── 底部统计 HUD ──────────────────────────────────────
            Rectangle {
                id: hudBar
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 30
                color: "#1a1a24"

                Label {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    verticalAlignment: Text.AlignVCenter
                    font.pixelSize: 11
                    color: "#9aa0b0"
                    elide: Text.ElideMiddle
                    text: ViewerBridge.statsText
                }
            }

            // ── 加载中（异步加载大模型）────────────────────────────
            BusyIndicator {
                anchors.centerIn: parent
                running: visible
                visible: ViewerBridge.loading
                width: 72
                height: 72
            }

            // ── 动画播放控制（有动画剪辑时显示）────────────────────
            RowLayout {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.bottom: hudBar.top
                anchors.bottomMargin: 12
                spacing: 8
                visible: ViewerBridge.animationCount > 0

                RoundButton {
                    text: ViewerBridge.animationPlaying ? "❚❚" : "▶"
                    font.pixelSize: 16
                    onClicked: {
                        if (ViewerBridge.animationPlaying)
                            ViewerBridge.pauseAnimation()
                        else
                            ViewerBridge.playAnimation(0)
                    }
                }
                RoundButton {
                    text: "■"
                    font.pixelSize: 14
                    onClicked: ViewerBridge.stopAnimation()
                }
            }
        }
    }

    // ── 模型列表页（最近打开 + 演示曲面 + 系统文件选择器）──────────
    Component {
        id: modelListComponent

        ModelListPage {
            onDone: pageStack.pop()
        }
    }

    // ── 渲染模式 / 显示风格 / 显示选项侧滑面板 ─────────────────────
    RenderModePanel {
        id: renderPanel
        onRenderModeSelected: (mode) => ViewerBridge.setRenderMode(mode)
        onDisplayStyleSelected: (style) => ViewerBridge.setDisplayStyle(style)
    }

    // ── 左侧功能抽屉（工具栏汉堡按钮打开）───────────────────────────
    Drawer {
        id: menuDrawer

        edge: Qt.LeftEdge
        width: Math.min(root.width * 0.78, 320)
        height: parent ? parent.height : root.height

        // 打开任意一项后收起抽屉。
        // 注意：若动作是打开另一个 Drawer（如渲染面板），必须等本抽屉
        // 的关闭动画结束（onClosed）再执行，否则两个 Popup 同时切换会失败。
        property var pendingAction: null

        function closeAnd(action) {
            close()
            action()
        }

        function runAfterClose(action) {
            pendingAction = action
            close()
        }

        onClosed: {
            if (pendingAction) {
                const action = pendingAction
                pendingAction = null
                action()
            }
        }

        Flickable {
            anchors.fill: parent
            // Material Drawer 自身已通过 topPadding/bottomPadding 避让 SafeArea，
            // 这里不再重复设置 SafeArea margin（也会触发绑定循环警告）。
            contentWidth: width
            contentHeight: menuColumn.implicitHeight
            clip: true

            Column {
                id: menuColumn
                width: parent.width
                spacing: 0

            Label {
                width: parent.width
                height: 52
                leftPadding: 16
                text: qsTr("ModelViewer")
                font.pixelSize: 16
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }

            Rectangle {
                width: parent.width
                height: 1
                color: "#33ffffff"
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("打开模型")
                icon.source: "qrc:/icons/fileopen.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                // 直接弹系统文件选择器（Android SAF 授权弹窗）
                onClicked: {
                    menuDrawer.close()
                    FileHelper.pickModel()
                }
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("模型库")
                icon.source: "qrc:/icons/section.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => pageStack.push(modelListComponent))
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("渲染模式")
                // wireframe.png 是深灰线框，深色抽屉上几乎不可见，改用浅色图标
                icon.source: "qrc:/icons/shaded.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                // 渲染面板也是 Drawer：必须等本抽屉关闭动画结束再打开
                onClicked: menuDrawer.runAfterClose(() => renderPanel.open())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("场景对象")
                icon.source: "qrc:/icons/section.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.runAfterClose(
                               () => sceneDrawer.open())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("适配视图")
                icon.source: "qrc:/icons/fit-all.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(() => ViewerBridge.fitView())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("正交投影")
                icon.source: orthoSwitch.checked ? "qrc:/icons/Ortho.png"
                                                 : "qrc:/icons/Perspective.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: ViewerBridge.setOrthographic(!ViewerBridge.orthographic)

                Switch {
                    id: orthoSwitch
                    anchors.right: parent.right
                    anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    checked: ViewerBridge.orthographic
                    onToggled: ViewerBridge.setOrthographic(checked)
                }
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("截图")
                icon.source: "qrc:/icons/export.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => ViewerBridge.saveScreenshot())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("导出 GLB")
                icon.source: "qrc:/icons/export.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => ViewerBridge.exportGLB())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("导出诊断报告")
                icon.source: "qrc:/icons/section.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => ViewerBridge.saveDiagnosticsReport())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("四视角拼图")
                icon.source: "qrc:/icons/fit-all.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => ViewerBridge.saveFourViewCollage())
            }

            ItemDelegate {
                width: parent.width
                text: qsTr("分享最近导出")
                icon.source: "qrc:/icons/export.png"
                icon.color: "transparent"
                icon.width: 24
                icon.height: 24
                onClicked: menuDrawer.closeAnd(
                               () => ViewerBridge.shareLastExport())
            }
            }
        }
    }

    // ── 场景对象列表（可见性 + 选中对象的平移微调）─────────────────
    Drawer {
        id: sceneDrawer
        edge: Qt.RightEdge
        width: Math.min(root.width * 0.78, 320)
        height: parent ? parent.height : root.height

        Item {
            anchors.fill: parent

            Label {
                id: sceneHeader
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                height: 52
                leftPadding: 16
                text: qsTr("场景对象")
                font.pixelSize: 16
                font.bold: true
                verticalAlignment: Text.AlignVCenter
            }

            Rectangle {
                id: sceneDivider
                anchors.top: sceneHeader.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                height: 1
                color: "#33ffffff"
            }

            ListView {
                anchors.top: sceneDivider.bottom
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: transformPanel.top
                clip: true
                model: {
                    ViewerBridge.meshCount
                    return ViewerBridge.meshNames()
                }

                delegate: ItemDelegate {
                    required property int index
                    required property string modelData
                    width: ListView.view.width
                    text: modelData
                    highlighted: index === ViewerBridge.selectedMesh
                    onClicked: ViewerBridge.selectMesh(index)

                    Switch {
                        anchors.right: parent.right
                        anchors.rightMargin: 8
                        anchors.verticalCenter: parent.verticalCenter
                        checked: ViewerBridge.meshVisible(index)
                        onToggled: ViewerBridge.setMeshVisible(index, checked)
                    }
                }
            }

            Rectangle {
                id: transformPanel
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: ViewerBridge.selectedMesh >= 0 ? 218 : 0
                visible: height > 0
                color: "#15151d"

                Column {
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 2

                    Label {
                        text: qsTr("平移 X")
                        font.pixelSize: 11
                        color: "#9aa0b0"
                    }
                    Slider {
                        id: translateX
                        width: parent.width
                        from: -10
                        to: 10
                        value: ViewerBridge.selectedTranslation.x
                        onMoved: ViewerBridge.setMeshTranslation(
                                     ViewerBridge.selectedMesh, value,
                                     translateY.value, translateZ.value)
                    }

                    Label {
                        text: qsTr("平移 Y")
                        font.pixelSize: 11
                        color: "#9aa0b0"
                    }
                    Slider {
                        id: translateY
                        width: parent.width
                        from: -10
                        to: 10
                        value: ViewerBridge.selectedTranslation.y
                        onMoved: ViewerBridge.setMeshTranslation(
                                     ViewerBridge.selectedMesh, translateX.value,
                                     value, translateZ.value)
                    }

                    Label {
                        text: qsTr("平移 Z")
                        font.pixelSize: 11
                        color: "#9aa0b0"
                    }
                    Slider {
                        id: translateZ
                        width: parent.width
                        from: -10
                        to: 10
                        value: ViewerBridge.selectedTranslation.z
                        onMoved: ViewerBridge.setMeshTranslation(
                                     ViewerBridge.selectedMesh, translateX.value,
                                     translateY.value, value)
                    }

                    RowLayout {
                        width: parent.width
                        spacing: 8

                        Button {
                            Layout.fillWidth: true
                            text: qsTr("聚焦")
                            onClicked: ViewerBridge.focusSelected()
                        }
                        Button {
                            Layout.fillWidth: true
                            text: qsTr("重置变换")
                            onClicked: ViewerBridge.resetSelectedTransform()
                        }
                    }
                }
            }
        }
    }

    // ── 提示横幅（错误 / 截图结果）────────────────────────────────
    Rectangle {
        id: banner
        property string message: ""
        visible: message !== ""
        anchors.left: parent.left
        anchors.right: parent.right
        // 对齐已避让底部手势条的 pageStack，避免重复读取 SafeArea 触发绑定循环
        anchors.bottom: pageStack.bottom
        height: 44
        color: "#f0222230"

        Label {
            anchors.fill: parent
            anchors.leftMargin: 16
            anchors.rightMargin: 16
            verticalAlignment: Text.AlignVCenter
            color: "white"
            font.pixelSize: 13
            elide: Text.ElideMiddle
            text: banner.message
        }

        Timer {
            id: bannerTimer
            interval: 3200
            onTriggered: banner.message = ""
        }

        function show(msg) {
            message = msg
            bannerTimer.restart()
        }
    }

    // ── 文件选择结果（SAF 拷贝完成 → 加载）────────────────────────
    Connections {
        target: FileHelper
        function onFileSelected(path) {
            if (pageStack.depth > 1) {
                pageStack.pop()
            }
            ViewerBridge.loadModel(path)
        }
        function onFilePickCancelled() {
            // 用户取消，无需处理
        }
    }

    // ── 桥接信号反馈 ──────────────────────────────────────────────
    Connections {
        target: ViewerBridge
        function onLoadError(message) {
            banner.show(message)
        }
        function onScreenshotSaved(path) {
            banner.show(qsTr("截图已保存: ") + path)
        }
        function onScreenshotFailed(message) {
            banner.show(message)
        }
        function onExportSaved(path) {
            banner.show(qsTr("已导出: ") + path)
        }
        function onExportFailed(message) {
            banner.show(message)
        }
        function onSelectionChanged(index) {
            if (index >= 0) {
                banner.show(qsTr("已选中: ") + ViewerBridge.meshNames()[index])
            }
        }
    }

    // 首屏空场景时生成一个演示球，避免冷启动黑屏感
    Component.onCompleted: {
        if (ViewerBridge.meshCount === 0) {
            ViewerBridge.createSurface(1)
        }
    }
}
