import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HyprFM
import Quill as Q

FocusScope {
    id: root
    objectName: "previewSourceEditor"
    Accessible.role: Accessible.Pane
    Accessible.name: qsTr("Inline source editor")

    property string requesterId: "previewEdit"
    property string filePath: ""
    property bool active: false
    property bool loading: false
    property bool saving: false
    property bool editableLoaded: false
    property bool wordWrap: true
    property real zoomFactor: 1.0
    property string originalText: ""
    property string encoding: "utf-8"
    property string lineEnding: "lf"
    property real mtimeMs: -1
    property string errorText: ""
    property bool conflictPending: false
    property bool confirmDiscardVisible: false
    property var _pendingAfterClose: null
    property int _saveOpId: -1

    readonly property bool dirty: active && editableLoaded && !loading && editor.text !== originalText
    readonly property bool hasUnsavedChanges: dirty || saving
    readonly property string fileName: {
        if (!filePath) return ""
        const idx = filePath.lastIndexOf("/")
        return idx >= 0 ? filePath.substring(idx + 1) : filePath
    }

    signal saved(string path)
    signal closed()

    visible: active
    focus: active

    Component.onDestruction: {
        if (typeof previewService !== "undefined" && previewService)
            previewService.cancelEditableText(root.requesterId)
    }

    function openForPath(path) {
        if (!path)
            return
        filePath = path
        active = true
        loading = true
        saving = false
        editableLoaded = false
        _saveOpId = -1
        originalText = ""
        encoding = "utf-8"
        lineEnding = "lf"
        mtimeMs = -1
        errorText = ""
        conflictPending = false
        confirmDiscardVisible = false
        _pendingAfterClose = null
        editor.text = ""
        if (typeof previewService !== "undefined" && previewService) {
            previewService.requestEditableText(root.requesterId, path)
        } else {
            loading = false
            errorText = qsTr("Preview service unavailable")
        }
    }

    function save(forceOverwrite) {
        if (!active || !editableLoaded || loading || saving)
            return
        if (!dirty && !conflictPending)
            return
        if (typeof fileOps === "undefined" || !fileOps) {
            errorText = qsTr("File operations unavailable")
            return
        }
        errorText = ""
        conflictPending = false
        saving = true
        const expected = forceOverwrite === true ? -1 : mtimeMs
        _saveOpId = fileOps.saveTextFile(filePath, editor.text, expected, encoding, lineEnding)
    }

    function requestClose(afterCloseCallback) {
        if (!active) {
            if (afterCloseCallback)
                afterCloseCallback()
            return
        }
        if (saving) {
            _pendingAfterClose = afterCloseCallback || null
            return
        }
        if (dirty) {
            _pendingAfterClose = afterCloseCallback || null
            confirmDiscardVisible = true
            return
        }
        closeImmediately(afterCloseCallback)
    }

    function discardAndClose() {
        const cb = _pendingAfterClose
        closeImmediately(cb)
    }

    function closeImmediately(cb) {
        if (typeof previewService !== "undefined" && previewService)
            previewService.cancelEditableText(root.requesterId)
        const wasActive = active
        confirmDiscardVisible = false
        conflictPending = false
        errorText = ""
        loading = false
        saving = false
        editableLoaded = false
        _saveOpId = -1
        _pendingAfterClose = null
        active = false
        editor.text = ""
        originalText = ""
        filePath = ""
        if (cb)
            cb()
        else if (wasActive)
            closed()
    }

    Connections {
        target: typeof previewService !== "undefined" ? previewService : null
        function onEditableTextReady(requester, path, data) {
            if (!root.active || requester !== root.requesterId || path !== root.filePath)
                return
            root.loading = false
            if (!data || !data.editable) {
                root.editableLoaded = false
                root.errorText = (data && data.error) ? data.error : qsTr("Cannot edit this file inline")
                return
            }
            root.editableLoaded = true
            root.encoding = data.encoding || "utf-8"
            root.lineEnding = data.lineEnding || "lf"
            root.mtimeMs = data.mtimeMs !== undefined ? data.mtimeMs : -1
            root.originalText = data.text || ""
            editor.text = root.originalText
            root.errorText = ""
            root.conflictPending = false
            editor.forceActiveFocus()
        }
    }

    Connections {
        target: typeof fileOps !== "undefined" ? fileOps : null
        function onTextFileSaved(operationId, path, success, error, newMtimeMs) {
            if (operationId !== root._saveOpId)
                return
            root._saveOpId = -1
            root.saving = false
            if (!success) {
                root._pendingAfterClose = null
                root.confirmDiscardVisible = false
                if (error && error.indexOf("conflict:") === 0) {
                    root.conflictPending = true
                    root.errorText = error.substring("conflict:".length)
                } else {
                    root.conflictPending = false
                    root.errorText = error || qsTr("Could not save file")
                }
                return
            }
            root.originalText = editor.text
            if (newMtimeMs >= 0)
                root.mtimeMs = newMtimeMs
            root.conflictPending = false
            root.errorText = ""
            root.saved(path)
            if (root._pendingAfterClose) {
                const cb = root._pendingAfterClose
                root.closeImmediately(cb)
            } else if (root.confirmDiscardVisible) {
                root.closeImmediately(null)
            }
        }
    }

    Keys.onEscapePressed: event => {
        event.accepted = true
        if (root.confirmDiscardVisible) {
            root.confirmDiscardVisible = false
            root._pendingAfterClose = null
            editor.forceActiveFocus()
        } else {
            root.requestClose(null)
        }
    }

    Shortcut {
        sequences: [StandardKey.Save]
        enabled: root.active && root.activeFocus && root.editableLoaded && !root.loading && !root.saving
        onActivated: {
            if (root.dirty || root.conflictPending)
                root.save(false)
        }
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.base
        radius: Theme.radiusSmall
    }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onPressed: mouse => {
            mouse.accepted = true
            if (root.editableLoaded)
                editor.forceActiveFocus()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 4
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                Layout.fillWidth: true
                text: root.fileName
                textFormat: Text.PlainText
                color: Theme.text
                font.pointSize: Theme.fontNormal
                font.weight: Font.DemiBold
                elide: Text.ElideMiddle
            }

            Rectangle {
                objectName: "previewEditorModifiedBadge"
                visible: root.dirty
                radius: Theme.radiusSmall
                color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.16)
                border.width: 1
                border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.45)
                implicitWidth: badgeText.implicitWidth + 12
                implicitHeight: badgeText.implicitHeight + 6

                Text {
                    id: badgeText
                    anchors.centerIn: parent
                    text: qsTr("Modified")
                    color: Theme.accent
                    font.pointSize: Theme.fontSmall
                    font.weight: Font.Medium
                }
            }

            Q.Button {
                objectName: "previewEditorWrapToggle"
                text: root.wordWrap ? qsTr("Wrap") : qsTr("No wrap")
                variant: "ghost"
                size: "small"
                onClicked: root.wordWrap = !root.wordWrap
            }

            Q.Button {
                objectName: "previewEditorSave"
                text: root.saving ? qsTr("Saving…") : qsTr("Save")
                variant: "primary"
                size: "small"
                enabled: root.editableLoaded && !root.loading && !root.saving && (root.dirty || root.conflictPending)
                onClicked: root.save(false)
            }

            Q.Button {
                objectName: "previewEditorDone"
                text: qsTr("Done")
                variant: "ghost"
                size: "small"
                onClicked: root.requestClose(null)
            }
        }

        Rectangle {
            objectName: "previewEditorUnsavedBar"
            visible: root.confirmDiscardVisible
            Layout.fillWidth: true
            radius: Theme.radiusSmall
            color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.12)
            border.width: 1
            border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.38)
            implicitHeight: unsavedRow.implicitHeight + 12

            RowLayout {
                id: unsavedRow
                anchors.fill: parent
                anchors.margins: 6
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: qsTr("Unsaved changes to %1").arg(root.fileName || qsTr("this file"))
                    textFormat: Text.PlainText
                    color: Theme.text
                    font.pointSize: Theme.fontSmall
                    elide: Text.ElideRight
                }

                Q.Button {
                    objectName: "previewEditorConfirmSave"
                    text: qsTr("Save")
                    variant: "primary"
                    size: "small"
                    enabled: !root.saving
                    onClicked: {
                        if (!root._pendingAfterClose)
                            root._pendingAfterClose = () => root.closed()
                        root.save(false)
                    }
                }

                Q.Button {
                    objectName: "previewEditorConfirmDiscard"
                    text: qsTr("Discard")
                    variant: "ghost"
                    size: "small"
                    enabled: !root.saving
                    onClicked: root.discardAndClose()
                }

                Q.Button {
                    objectName: "previewEditorConfirmCancel"
                    text: qsTr("Keep editing")
                    variant: "ghost"
                    size: "small"
                    onClicked: {
                        root.confirmDiscardVisible = false
                        root._pendingAfterClose = null
                        editor.forceActiveFocus()
                    }
                }
            }
        }

        Rectangle {
            objectName: "previewEditorConflictBar"
            visible: root.conflictPending
            Layout.fillWidth: true
            radius: Theme.radiusSmall
            color: Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.12)
            border.width: 1
            border.color: Qt.rgba(Theme.error.r, Theme.error.g, Theme.error.b, 0.4)
            implicitHeight: conflictRow.implicitHeight + 12

            RowLayout {
                id: conflictRow
                anchors.fill: parent
                anchors.margins: 6
                spacing: 8

                Text {
                    Layout.fillWidth: true
                    text: root.errorText || qsTr("File changed on disk since you opened it")
                    textFormat: Text.PlainText
                    color: Theme.error
                    font.pointSize: Theme.fontSmall
                    wrapMode: Text.Wrap
                }

                Q.Button {
                    objectName: "previewEditorConflictReload"
                    text: qsTr("Reload")
                    variant: "ghost"
                    size: "small"
                    enabled: !root.saving
                    onClicked: root.openForPath(root.filePath)
                }

                Q.Button {
                    objectName: "previewEditorConflictOverwrite"
                    text: qsTr("Save anyway")
                    variant: "primary"
                    size: "small"
                    enabled: !root.saving
                    onClicked: root.save(true)
                }
            }
        }

        Text {
            visible: root.errorText !== "" && !root.conflictPending
            Layout.fillWidth: true
            text: root.errorText
            textFormat: Text.PlainText
            color: Theme.error
            font.pointSize: Theme.fontSmall
            wrapMode: Text.Wrap
        }

        Text {
            visible: root.loading
            Layout.fillWidth: true
            text: qsTr("Loading file…")
            color: Theme.subtext
            font.pointSize: Theme.fontSmall
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            visible: root.editableLoaded
            contentWidth: root.wordWrap ? availableWidth : -1
            clip: true

            TextArea {
                id: editor
                objectName: "previewEditorText"
                Accessible.name: qsTr("Source text editor")
                readOnly: root.saving || !root.editableLoaded
                selectByMouse: true
                textFormat: TextEdit.PlainText
                wrapMode: root.wordWrap ? TextEdit.Wrap : TextEdit.NoWrap
                font.family: "monospace"
                font.pointSize: Theme.fontSmall * root.zoomFactor
                color: Theme.text
                selectionColor: Theme.accent
                selectedTextColor: Theme.base
                background: Rectangle {
                    color: Theme.mantle
                    radius: Theme.radiusSmall
                    border.width: 1
                    border.color: editor.activeFocus ? Theme.accent : Theme.overlay
                }
                Keys.onEscapePressed: event => {
                    event.accepted = true
                    if (root.confirmDiscardVisible) {
                        root.confirmDiscardVisible = false
                        root._pendingAfterClose = null
                    } else {
                        root.requestClose(null)
                    }
                }
                Keys.onPressed: event => {
                    if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_S) {
                        event.accepted = true
                        if (root.dirty || root.conflictPending)
                            root.save(false)
                    }
                }
            }
        }
    }
}
