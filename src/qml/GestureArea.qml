// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0
//
// 触控手势捕获覆盖层（E3 手势体验）：
// - 单指拖动 → 旋转；松手后按速度做惯性衰减
// - 双指拖动 → 平移（松手后惯性）；双指捏合 → 缩放
// - 双指旋转 → 绕视线轴滚转
// - 双击 → 复位视图；长按 → 拾取（移动超过阈值则取消）
// - 桌面调试：鼠标拖动/滚轮同样生效
//
// 说明：PinchArea（外层）+ MouseArea（内层）。两指时 PinchArea 通过
// childMouseEventFilter 拦截触摸，单指仍由 MouseArea 处理。

import QtQuick

Item {
    id: root

    // x/y 为覆盖层内坐标；vw/vh 为视口（RhiView）尺寸
    signal gestureBegin(real x, real y)
    signal rotated(real x, real y, real vw, real vh)
    signal panned(real dx, real dy)
    signal zoomed(real delta)
    signal rolled(real degrees)
    signal rotationDelta(real dx, real dy, real vw, real vh)
    signal doubleTapped()
    signal longPressed(real x, real y, real vw, real vh)

    // ── 惯性状态 ─────────────────────────────────────────────────
    property real rotVelocityX: 0
    property real rotVelocityY: 0
    property real panVelocityX: 0
    property real panVelocityY: 0
    readonly property real inertiaDecay: 0.9
    readonly property real inertiaStop: 0.25

    // 手指标记 / 节流
    property real lastX: 0
    property real lastY: 0
    property real pressX: 0
    property real pressY: 0
    property bool pressed: false
    property bool suppressRotate: false
    property real lastGestureTime: 0
    property real pinchLastRotation: 0

    function stopInertia() {
        inertiaTimer.stop()
        rotVelocityX = 0
        rotVelocityY = 0
        panVelocityX = 0
        panVelocityY = 0
    }

    Timer {
        id: inertiaTimer
        interval: 16
        repeat: true
        running: false
        onTriggered: {
            if (Math.abs(root.rotVelocityX) > root.inertiaStop
                    || Math.abs(root.rotVelocityY) > root.inertiaStop) {
                // 用相对增量驱动旋转，避免伪造绝对坐标
                root.rotationDelta(root.rotVelocityX, root.rotVelocityY,
                                   root.width, root.height)
                root.rotVelocityX *= root.inertiaDecay
                root.rotVelocityY *= root.inertiaDecay
            } else {
                root.rotVelocityX = 0
                root.rotVelocityY = 0
            }

            if (Math.abs(root.panVelocityX) > root.inertiaStop
                    || Math.abs(root.panVelocityY) > root.inertiaStop) {
                root.panned(root.panVelocityX, root.panVelocityY)
                root.panVelocityX *= root.inertiaDecay
                root.panVelocityY *= root.inertiaDecay
            } else {
                root.panVelocityX = 0
                root.panVelocityY = 0
            }

            if (root.rotVelocityX === 0 && root.rotVelocityY === 0
                    && root.panVelocityX === 0 && root.panVelocityY === 0) {
                inertiaTimer.stop()
            }
        }
    }

    // ── 双指捏合缩放 / 平移 / 旋转 ──────────────────────────────
    PinchArea {
        id: pinchArea
        anchors.fill: parent
        pinch.minimumScale: 0.05
        pinch.maximumScale: 20.0

        onPinchStarted: (pinch) => {
            root.stopInertia()
            root.pinchLastRotation = pinch.rotation
        }

        onPinchUpdated: (pinch) => {
            if (pinch.previousScale > 0.0001) {
                root.zoomed(1.0 - pinch.scale / pinch.previousScale)
            }
            const dx = pinch.center.x - pinch.previousCenter.x
            const dy = pinch.center.y - pinch.previousCenter.y
            root.panned(dx, dy)
            root.panVelocityX = dx
            root.panVelocityY = dy

            let delta = pinch.rotation - root.pinchLastRotation
            if (delta > 180) {
                delta -= 360
            } else if (delta < -180) {
                delta += 360
            }
            if (Math.abs(delta) > 0.05) {
                root.rolled(delta)
            }
            root.pinchLastRotation = pinch.rotation
        }

        onPinchFinished: {
            if (Math.abs(root.panVelocityX) > 0.5
                    || Math.abs(root.panVelocityY) > 0.5) {
                inertiaTimer.start()
            }
        }

        MouseArea {
            id: touchArea
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton
            hoverEnabled: false

            // ── 单指旋转（桌面: 左键拖动）─────────────────────────
            onPressed: (mouse) => {
                root.stopInertia()
                root.pressed = true
                root.suppressRotate = false
                root.lastX = mouse.x
                root.lastY = mouse.y
                root.pressX = mouse.x
                root.pressY = mouse.y
                root.gestureBegin(mouse.x, mouse.y)
            }

            onPositionChanged: (mouse) => {
                if (pinchArea.pinch.active || !root.pressed) {
                    return
                }
                if (root.suppressRotate) {
                    root.lastX = mouse.x
                    root.lastY = mouse.y
                    return
                }
                // 低帧率下节流到约 120Hz，减少无效相机更新
                const now = Date.now()
                const dx = mouse.x - root.lastX
                const dy = mouse.y - root.lastY
                if (now - root.lastGestureTime < 8) {
                    return
                }
                root.lastGestureTime = now
                root.rotated(mouse.x, mouse.y, root.width, root.height)
                root.rotVelocityX = dx
                root.rotVelocityY = dy
                root.lastX = mouse.x
                root.lastY = mouse.y
            }

            onReleased: {
                root.pressed = false
                if (Math.abs(root.rotVelocityX) > 0.5
                        || Math.abs(root.rotVelocityY) > 0.5) {
                    inertiaTimer.start()
                }
            }

            onCanceled: {
                root.pressed = false
                root.stopInertia()
            }

            // ── 双击复位 / 长按拾取 ─────────────────────────────
            onDoubleClicked: root.doubleTapped()
            onPressAndHold: (mouse) => {
                if (pinchArea.pinch.active) {
                    return
                }
                const movedX = mouse.x - root.pressX
                const movedY = mouse.y - root.pressY
                if (movedX * movedX + movedY * movedY > 12 * 12) {
                    return
                }
                root.suppressRotate = true
                root.stopInertia()
                root.longPressed(mouse.x, mouse.y, root.width, root.height)
            }

            // ── 桌面调试：滚轮缩放 ───────────────────────────────
            onWheel: (wheel) => root.zoomed(wheel.angleDelta.y / 120.0)
        }
    }
}
