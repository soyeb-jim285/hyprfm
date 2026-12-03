import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HyprFM
import Quill as Q

Item {
    id: root
    property Item scope: null
    property Item wheelScope: scope
    property bool available: true
    property Item scrollTarget: null
    property var pageWheel: null
    property real factor: 1.0
    readonly property int zoomPercent: Math.round(factor * 100)
    readonly property bool isDefaultZoom: zoomPercent === 100
    readonly property real minimum: 0.25
    readonly property real maximum: 4.0
    signal interacted()
    onFactorChanged: zoomSlider.value = factor
    implicitHeight: Theme.controlSize + 8
    height: available ? implicitHeight : 0
    visible: available

    function setFactor(value) {
        factor = Math.max(minimum, Math.min(maximum, isFinite(value) ? value : 1))
    }
    function reset() { setFactor(1) }
    function focusPreview() {
        interacted()
        Qt.callLater(function() { if (root.scope && root.scope.visible && !root.scope.activeFocus) root.scope.forceActiveFocus() })
    }
    function wheelZoom(wheel) {
        var steps = wheel.pixelDelta.y !== 0 ? wheel.pixelDelta.y / 10 : wheel.angleDelta.y / 120
        if (steps === 0) return false
        setFactor(factor * Math.exp(steps * 0.14 * (wheel.inverted ? -1 : 1)))
        focusPreview()
        return true
    }

    function scrollContent(wheel) {
        if (pageWheel && factor <= 1) { pageWheel(wheel); return true }
        if (!scrollTarget) return false
        var dx = wheel.pixelDelta.x !== 0 ? wheel.pixelDelta.x : wheel.angleDelta.x / 120 * 42
        var dy = wheel.pixelDelta.y !== 0 ? wheel.pixelDelta.y : wheel.angleDelta.y / 120 * 42
        if (wheel.modifiers & Qt.ShiftModifier) { dx = dx || dy; dy = 0 }
        if (wheel.inverted) { dx = -dx; dy = -dy }
        scrollTarget.contentX = Math.max(0, Math.min(scrollTarget.contentWidth - scrollTarget.width, scrollTarget.contentX - dx))
        scrollTarget.contentY = Math.max(0, Math.min(scrollTarget.contentHeight - scrollTarget.height, scrollTarget.contentY - dy))
        return dx !== 0 || dy !== 0
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        spacing: 6
        Q.Slider {
            id: zoomSlider
            objectName: "previewZoomSlider"
            Layout.fillWidth: true
            Layout.minimumWidth: 48
            from: root.minimum
            to: root.maximum
            stepSize: 0.05
            decimals: 2
            activeFocusOnTab: true
            value: root.factor
            Accessible.name: qsTr("Preview zoom")
            onMoved: value => { root.setFactor(value); root.focusPreview() }
            Keys.onLeftPressed: event => { root.setFactor(root.factor - 0.05); event.accepted = true }
            Keys.onRightPressed: event => { root.setFactor(root.factor + 0.05); event.accepted = true }
        }
        HoverRect {
            id: zoomPercentButton
            objectName: "previewZoomPercent"
            Layout.preferredWidth: Math.ceil(48 * Theme.uiScale)
            Layout.preferredHeight: Theme.compactControlSize
            Layout.alignment: Qt.AlignVCenter
            tooltip: qsTr("Reset preview zoom to 100%")
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Preview zoom %1%, reset to 100%").arg(root.zoomPercent)
            onClicked: { root.reset(); root.focusPreview() }
            Text {
                anchors.centerIn: parent
                text: root.zoomPercent + "%"
                color: root.isDefaultZoom ? Theme.subtext : Theme.text
                font.pointSize: Theme.fontSmall
                font.weight: root.isDefaultZoom ? Font.Normal : Font.Medium
            }
        }
        HoverRect {
            id: resetZoomButton
            objectName: "resetPreviewZoom"
            Layout.preferredWidth: Math.max(Theme.controlSize, Math.ceil(46 * Theme.uiScale))
            Layout.preferredHeight: Theme.compactControlSize
            Layout.alignment: Qt.AlignVCenter
            tooltip: qsTr("Reset preview zoom to 100%")
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("Reset preview zoom to 100%")
            color: !root.isDefaultZoom
                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, hovered ? 0.22 : 0.12)
                : (hovered ? Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1) : "transparent")
            border.width: root.isDefaultZoom ? 0 : 1
            border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, hovered ? 0.55 : 0.35)
            onClicked: { root.reset(); root.focusPreview() }
            Text {
                objectName: "resetPreviewZoomLabel"
                anchors.centerIn: parent
                visible: !root.isDefaultZoom
                text: "100%"
                color: Theme.accent
                font.pointSize: Theme.fontSmall
                font.weight: Font.DemiBold
            }
            IconUndo {
                anchors.centerIn: parent
                visible: root.isDefaultZoom
                size: 16
                color: Theme.subtext
                opacity: resetZoomButton.hovered ? 0.9 : 0.5
            }
        }
    }
    Shortcut {
        sequence: "Ctrl+0"
        enabled: root.available && root.scope && root.scope.visible && root.scope.activeFocus
        onActivated: root.reset()
    }
    WheelHandler {
        // Also handle Ctrl+Wheel directly over the zoom bar itself (outside wheelScope).
        enabled: root.available && !!root.wheelScope && root.wheelScope !== root
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ControlModifier
        onWheel: wheel => { blocking = root.wheelZoom(wheel) }
    }
    WheelHandler {
        enabled: root.available && !!root.wheelScope && root.wheelScope !== root
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ControlModifier | Qt.ShiftModifier
        onWheel: wheel => { blocking = root.wheelZoom(wheel) }
    }
    Item {
        // Input stays local to the preview viewport; ordinary scrolling and
        // other modifiers continue to its content instead of changing file-view zoom.
        parent: root.wheelScope ? root.wheelScope : root
        anchors.fill: parent
        z: 100
        enabled: root.available
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.ControlModifier
            onWheel: wheel => { blocking = root.wheelZoom(wheel) }
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.ControlModifier | Qt.ShiftModifier
            onWheel: wheel => { blocking = root.wheelZoom(wheel) }
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.NoModifier
            onWheel: wheel => { blocking = root.scrollContent(wheel) }
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.NoModifier
            orientation: Qt.Horizontal
            onWheel: wheel => { blocking = root.scrollContent(wheel) }
        }
        WheelHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            acceptedModifiers: Qt.ShiftModifier
            onWheel: wheel => { blocking = root.scrollContent(wheel) }
        }
    }
}
