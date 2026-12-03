import QtQuick

Item {
    id: root

    required property TextEdit editor
    required property string html
    property real zoom: 1
    required property real availableWidth
    property var placements: []
    readonly property var prepared: previewService.prepareMarkdownGraphics(editor.textDocument, html)
    readonly property real rightEdge: placements.reduce(
        (extent, graphic) => graphic && graphic.rect
            ? Math.max(extent, graphic.rect.x + graphic.rect.width) : extent, 0)
    readonly property string preparedHtml: prepared.html.replace(
        /<img\b(?![^>]*#hyprfm-\d+")(?![^>]*\bstyle\s*=)/gi,
        '<img style="max-width:' + Math.max(64, Math.floor(availableWidth)) + 'px"')

    // VectorImage is available starting with Qt 6.8. Keep older builds
    // usable and re-render the SVG at the requested size in their Image.
    property Component vectorImage
    function refresh() {
        if (!vectorImage && prepared.images?.length)
            vectorImage = Qt.createComponent("MarkdownVectorImage.qml")
        placements = []
        layoutTimer.restart()
    }

    Component.onCompleted: refresh()
    onPreparedChanged: refresh()
    onZoomChanged: layoutTimer.restart()
    onAvailableWidthChanged: layoutTimer.restart()

    Connections {
        target: root.editor
        function onTextChanged() { layoutTimer.restart() }
        function onContentHeightChanged() { layoutTimer.restart() }
        function onFontChanged() { layoutTimer.restart() }
    }

    anchors.fill: editor

    WheelHandler {
        target: null
        enabled: root.html !== ""
        acceptedModifiers: Qt.ControlModifier
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        onWheel: event => {
            const steps = event.pixelDelta.y !== 0 ? event.pixelDelta.y / 10 : event.angleDelta.y / 120
            root.zoom = Math.max(0.25, Math.min(4, root.zoom * Math.exp(steps * 0.14)))
            event.accepted = true
        }
    }

    Timer {
        id: layoutTimer
        interval: 0
        onTriggered: root.placements = previewService.layoutMarkdownGraphics(
            root.editor.textDocument, root.prepared.images || [], root.zoom, root.availableWidth)
    }

    Repeater {
        model: root.placements
        delegate: Loader {
            required property var modelData
            readonly property var graphic: modelData
            readonly property url svgSource: graphic && graphic.url ? graphic.url : ""
            x: (graphic && graphic.rect ? graphic.rect.x : 0) + root.editor.leftPadding
            y: (graphic && graphic.rect ? graphic.rect.y : 0) + root.editor.topPadding
            width: graphic && graphic.rect ? graphic.rect.width : 0
            height: graphic && graphic.rect ? graphic.rect.height : 0
            sourceComponent: root.vectorImage && root.vectorImage.status === Component.Ready
                ? root.vectorImage : rasterImage
        }
    }

    Component {
        id: rasterImage
        Image {
            source: parent ? parent.svgSource : ""
            sourceSize: Qt.size(Math.min(4096, Math.max(1, Math.ceil(width * Screen.devicePixelRatio))),
                                Math.min(4096, Math.max(1, Math.ceil(height * Screen.devicePixelRatio))))
        }
    }
}
