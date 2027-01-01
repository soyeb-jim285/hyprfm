import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HyprFM
import Quill as Q

FocusScope {
    id: root
    objectName: "scratchpadEditor"
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Scratchpad")

    property string directory: ""
    property string defaultName: ""
    property int saveOperation: -1
    property string errorText: ""
    readonly property bool saving: saveOperation >= 0
    readonly property bool hasDraft: note.text !== "" || (fileName.text !== defaultName && fileName.text.trim() !== "")
    readonly property bool canSave: !saving && directory !== "" && fileName.text.trim() !== "" && note.text !== ""
    signal dismissed()
    signal saved(string name)

    function openIn(folder) {
        if (!hasDraft && !saving) {
            directory = folder
            defaultName = qsTr("Scratchpad %1.txt").arg(Qt.formatDateTime(new Date(), "yyyy-MM-dd HHmmss"))
            fileName.text = defaultName
            errorText = ""
        }
        focusEditor()
    }

    function discard() {
        if (saving)
            return
        note.clear()
        fileName.text = ""
        defaultName = ""
        directory = ""
        errorText = ""
        dismissed()
    }

    function focusEditor() { note.forceActiveFocus() }

    function save() {
        if (!canSave)
            return
        errorText = ""
        saveOperation = fileOps.saveScratchpad(directory, fileName.text.trim(), note.text)
    }

    function finishSave(success, error) {
        saveOperation = -1
        if (!success) {
            errorText = error || qsTr("Could not save the scratchpad")
            return
        }

        const name = fileName.text.trim()
        note.clear()
        fileName.text = ""
        defaultName = ""
        directory = ""
        saved(name)
    }

    Keys.onEscapePressed: root.dismissed()
    Shortcut {
        sequences: [StandardKey.Save]
        enabled: root.activeFocus && root.canSave
        onActivated: root.save()
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.mantle
        radius: Theme.radiusMedium
        border.color: Theme.overlay
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => { wheel.accepted = true }
    }

    DropArea {
        anchors.fill: parent
        onDropped: drop => { drop.accepted = false }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.spacing
        spacing: Theme.spacing

        RowLayout {
            Layout.fillWidth: true
            Text {
                Layout.fillWidth: true
                text: qsTr("Scratchpad")
                color: Theme.text
                font.pointSize: Theme.fontNormal
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            HoverRect {
                Layout.preferredWidth: Theme.compactControlSize
                Layout.preferredHeight: Theme.compactControlSize
                activeFocusOnTab: true
                objectName: "scratchpadClose"
                Accessible.role: Accessible.Button
                tooltip: qsTr("Close scratchpad")
                Keys.onReturnPressed: root.dismissed()
                Keys.onSpacePressed: root.dismissed()
                onClicked: root.dismissed()
                IconX {
                    anchors.centerIn: parent
                    size: 16
                    color: Theme.subtext
                }
            }
        }

        Text {
            Layout.fillWidth: true
            text: qsTr("Save in %1").arg(root.directory)
            textFormat: Text.PlainText
            color: Theme.subtext
            font.pointSize: Theme.fontSmall
            elide: Text.ElideMiddle
            HoverHandler { id: folderHover }
            ShortcutTip { text: root.directory; shown: folderHover.hovered && parent.truncated }
        }

        Q.TextField {
            id: fileName
            objectName: "scratchpadFileName"
            placeholder: qsTr("File name")
            enabled: !root.saving
            inputItem.activeFocusOnTab: true
            inputItem.Accessible.name: qsTr("Scratchpad file name")
            onSubmitted: root.save()
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            contentWidth: availableWidth
            clip: true
            TextArea {
                id: note
                objectName: "scratchpadText"
                Accessible.name: qsTr("Scratchpad text")
                placeholderText: qsTr("Write a note…")
                placeholderTextColor: Theme.muted
                readOnly: root.saving
                selectByMouse: true
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
                font.pointSize: Theme.fontNormal
                color: Theme.text
                selectionColor: Theme.accent
                selectedTextColor: Theme.base
                background: Rectangle {
                    color: Theme.base
                    radius: Theme.radiusSmall
                    border.color: Theme.overlay
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: root.errorText !== ""
            text: root.errorText
            textFormat: Text.PlainText
            color: Theme.error
            font.pointSize: Theme.fontSmall
            wrapMode: Text.Wrap
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.spacing
            Q.Button {
                objectName: "scratchpadDiscard"
                visible: root.hasDraft && !root.saving
                text: qsTr("Discard")
                variant: "ghost"
                size: "small"
                onClicked: root.discard()
            }
            Item { Layout.fillWidth: true }
            Q.Button {
                objectName: "scratchpadSave"
                text: root.saving ? qsTr("Saving…") : qsTr("Save")
                enabled: root.canSave
                onClicked: root.save()
            }
        }
    }
}
