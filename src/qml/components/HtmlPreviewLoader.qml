import QtQuick

Loader {
    property string html: ""
    property url baseUrl
    property real zoom: 1
    readonly property bool ready: status === Loader.Ready && !!item && !item.failed
    signal navigationKeyPressed(var event)

    active: typeof hyprfmHtmlWebEngine !== "undefined" && hyprfmHtmlWebEngine && html !== ""
    visible: ready
    source: "qrc:/qml/components/HtmlPreview.qml"
}
