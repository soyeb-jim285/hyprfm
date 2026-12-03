import QtQuick
import QtQuick.Controls
import HyprFM
import Quill as Q

FocusScope {
    id: root
    Accessible.role: Accessible.Pane
    Accessible.name: "Miller columns view"

    property var fileModel: null
    // Only the search proxy has a searchQuery; other models read undefined.
    readonly property string highlightQuery:
        fileModel && fileModel.searchQuery !== undefined ? fileModel.searchQuery : ""
    property string currentPath: ""

    property var selectedIndices: currentColumn.selectedIndices
    property int lastSelectedIndex: currentColumn.lastSelectedIndex
    property int cursorIndex: currentColumn.cursorIndex
    // Naming an entry in place (rename, new folder/file); see InlineEditState.
    property InlineEditState inlineEdit: InlineEditState { view: root }

    signal fileActivated(string filePath, bool isDirectory)
    signal contextMenuRequested(string filePath, bool isDirectory, point position)
    signal selectionChanged()
    signal interactionStarted()
    signal transferRequested(var paths, string destinationPath, bool moveOperation)

    function dropPaths(drop) {
        if (dragHelper.active && dragHelper.activePaths.length > 0)
            return dragHelper.activePaths.slice()

        var paths = []
        var urls = drop.urls || []

        for (var i = 0; i < urls.length; i++) {
            var s = urls[i].toString()
            paths.push(s.startsWith("file://") ? decodeURIComponent(s.substring(7)) : s)
        }

        if (paths.length === 0 && drop.hasText) {
            var lines = drop.text.split("\n")
            for (var j = 0; j < lines.length; j++) {
                var line = lines[j].trim()
                if (line !== "")
                    paths.push(line.startsWith("file://") ? decodeURIComponent(line.substring(7)) : line)
            }
        }

        return paths
    }

    // Track which folder in parent column leads to currentPath
    readonly property string parentPath: {
        if (!currentPath || currentPath === "/") return ""
        var parent = fileOps.parentPath(currentPath)
        return parent === currentPath ? "" : parent
    }

    readonly property string currentDirName: currentPath ? fileOps.displayNameForPath(currentPath) : ""

    property int rowHeight: 28

    // Column widths as fractions of the view (preview takes the rest).
    // Mirrored from config so both panes agree; dividers update them live
    // and save on release.
    property real parentFraction: config.millerFractions.parent
    property real currentFraction: config.millerFractions.current
    readonly property real minFraction: 0.12
    readonly property int parentColumnWidth: Math.floor(width * parentFraction)
    readonly property int currentColumnWidth: Math.floor(width * currentFraction) - 1
    Connections {
        target: config
        function onMillerFractionsChanged() {
            root.parentFraction = config.millerFractions.parent
            root.currentFraction = config.millerFractions.current
        }
    }

    // Draggable divider between two Miller columns.
    component ColumnDivider: Item {
        id: divider
        required property bool movesPreview   // false: parent|current, true: current|preview
        width: 1
        height: root.height
        z: 1   // above the neighbouring ListViews so the handle overhang wins

        Rectangle {
            anchors.fill: parent
            color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
        }

        MouseArea {
            id: handle
            anchors.horizontalCenter: parent.horizontalCenter
            width: 10
            height: parent.height
            hoverEnabled: true
            cursorShape: Qt.SizeHorCursor
            preventStealing: true
            property real startX: 0
            property real startParent: 0
            property real startCurrent: 0

            Rectangle {
                anchors.centerIn: parent
                width: 2
                height: parent.height
                radius: 1
                color: Theme.accent
                opacity: handle.pressed ? 1 : (handle.containsMouse ? 0.7 : 0)
                Behavior on opacity { NumberAnimation { duration: Theme.animDurationFast } }
            }

            onPressed: (mouse) => {
                root.interactionStarted()
                startX = mapToItem(root, mouse.x, 0).x
                startParent = root.parentFraction
                startCurrent = root.currentFraction
            }
            onPositionChanged: (mouse) => {
                if (!pressed || root.width <= 0) return
                var d = (mapToItem(root, mouse.x, 0).x - startX) / root.width
                if (divider.movesPreview) {
                    root.currentFraction = Math.max(root.minFraction,
                        Math.min(startCurrent + d, 1 - root.parentFraction - root.minFraction))
                } else {
                    // parent|current line: preview keeps its width
                    var pair = startParent + startCurrent
                    root.parentFraction = Math.max(root.minFraction,
                        Math.min(startParent + d, pair - root.minFraction))
                    root.currentFraction = pair - root.parentFraction
                }
            }
            onReleased: config.saveMillerFractions(root.parentFraction, root.currentFraction)
        }
    }
    readonly property int minRowHeight: Math.max(22, Math.ceil(Theme.fontNormal * 4 / 3) + 8)
    readonly property int maxRowHeight: 56
    // Row-height zoom: Ctrl+Wheel over the list (the file container's
    // InterfaceZoom, or the list itself where none sits on top). Like FileGridView.zoomByWheel, a
    // negative delta (wheel up) makes rows taller.
    function zoomByWheel(delta) {
        currentWheelScroller.stopAndSettle()
        root.interactionStarted()
        var step = delta < 0 ? 2 : -2
        root.rowHeight = Math.max(root.minRowHeight, Math.min(root.maxRowHeight, root.rowHeight + step))
    }
    readonly property int millerIconSize: Math.round(rowHeight * 0.571)  // 16 at default 28

    function syncParentModel() {
        if (!visible)
            return

        if (parentPath) {
            millerParentModel.setRootPath(parentPath)
        } else {
            millerParentModel.setRootPath("")
        }
    }

    onCurrentPathChanged: {
        syncParentModel()
        // See FileGridView/FileDetailedView: reset sticky drag state so
        // wheel scrolling works immediately after navigation without the
        // user needing to click an item first.
        if (currentColumn) currentColumn.interactive = true
        if (parentColumn) parentColumn.interactive = true
    }

    function selectAll() {
        currentColumn.selectAll()
    }

    function focusPath(path, reveal) {
        currentColumn.focusPath(path, reveal)
    }
    property alias previewControls: zoomControls
    function rowForPath(path) { return currentColumn.rowForPath(path) }
    function restoreSelection(indices, cursor) {
        currentColumn.selectedIndices = indices
        currentColumn.cursorIndex = cursor
        currentColumn.lastSelectedIndex = indices.length ? indices[0] : -1
        if (cursor >= 0) currentColumn.positionViewAtIndex(cursor, ListView.Contain)
        root.updatePreview()
        root.selectionChanged()
    }
    function focusPreviousColumn() {
        if (previewColumn.activeFocus) { currentColumn.forceActiveFocus(); return }
        if (parentColumn.activeFocus) return
        if (root.parentPath) parentColumn.forceActiveFocus()
    }
    function focusNextColumn() {
        if (parentColumn.activeFocus) { root.ensureCurrentColumnFocus(); return }
        if (previewColumn.previewFilePath !== "") previewColumn.forceActiveFocus()
    }

    function clearSelection() {
        currentColumn.clearSelection()
    }

    function ensureCurrentColumnFocus() {
        if (!root.visible || !root.fileModel) return
        currentColumn.forceActiveFocus()
        if (currentColumn.cursorIndex >= 0) {
            currentColumn.positionViewAtIndex(currentColumn.cursorIndex, ListView.Contain)
            return
        }
        if (currentColumn.selectedIndices.length > 0) {
            currentColumn.positionViewAtIndex(
                currentColumn.selectedIndices[currentColumn.selectedIndices.length - 1],
                ListView.Contain
            )
            return
        }
        if (currentColumn.count > 0) {
            currentColumn.selectIndex(0, false, false)
            currentColumn.positionViewAtIndex(0, ListView.Beginning)
        }
    }

    onVisibleChanged: {
        if (!visible)
            return
        syncParentModel()
        Qt.callLater(root.ensureCurrentColumnFocus)
    }

    Component.onCompleted: {
        if (visible)
            Qt.callLater(root.ensureCurrentColumnFocus)
    }

    function enterDirectory(dirPath) {
        root.fileActivated(dirPath, true)
    }

    function goUp() {
        if (parentPath) {
            // Remember current dir so we can highlight it after navigating up
            currentColumn.pendingFocusPath = currentPath
            currentColumn.pendingFocusReveal = true
            root.fileActivated(parentPath, true)
        }
    }

    function updatePreview() {
        if (!visible) {
            millerPreviewModel.setRootPath("")
            previewColumn.previewIsDir = false
            previewColumn.previewFilePath = ""
            return
        }

        var idx = currentColumn.cursorIndex >= 0 ? currentColumn.cursorIndex
            : (currentColumn.selectedIndices.length > 0 ? currentColumn.selectedIndices[currentColumn.selectedIndices.length - 1] : -1)
        if (idx < 0 || !fileModel) {
            millerPreviewModel.setRootPath("")
            previewColumn.previewIsDir = false
            previewColumn.previewFilePath = ""
            return
        }
        var fp = currentColumn.pathForRow(idx)
        var isDir = currentColumn.isDirForRow(idx)
        // previewIsDir first: assigning previewFilePath fires
        // onPreviewFilePathChanged, which reads previewIsDir to decide what
        // kind of preview to load. The other order hands it the previous
        // file's flag.
        previewColumn.previewIsDir = isDir
        previewColumn.previewFilePath = fp
        if (isDir) {
            millerPreviewModel.setRootPath(fp)
        } else {
            millerPreviewModel.setRootPath("")
        }
    }

    Row {
        anchors.fill: parent

        // ── Parent column (20%) ───────────────────────────────────────────
        ListView {
            id: parentColumn
            objectName: "millerParentColumn"
            width: root.parentColumnWidth
            height: root.height
            clip: true
            reuseItems: true
            cacheBuffer: 512
            model: millerParentModel
            focus: false
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: false

            property bool revealScheduled: false

            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            function pathForRow(row) {
                if (!millerParentModel || row < 0)
                    return ""
                if (millerParentModel.filePath)
                    return millerParentModel.filePath(row)
                return millerParentModel.data(millerParentModel.index(row, 0), 258) || ""
            }

            function rowForPath(path) {
                if (!path)
                    return -1
                for (var i = 0; i < count; ++i) {
                    if (pathForRow(i) === path)
                        return i
                }
                return -1
            }

            function revealCurrentDir() {
                if (!root.parentPath || count <= 0)
                    return
                var idx = rowForPath(root.currentPath)
                if (idx >= 0)
                    positionViewAtIndex(idx, ListView.Contain)
            }

            function scheduleRevealCurrentDir() {
                if (revealScheduled)
                    return
                revealScheduled = true
                Qt.callLater(function() {
                    revealScheduled = false
                    revealCurrentDir()
                })
            }

            Connections {
                target: root

                function onCurrentPathChanged() {
                    parentColumn.scheduleRevealCurrentDir()
                }
            }

            Connections {
                target: millerParentModel
                ignoreUnknownSignals: true

                function onModelReset() {
                    parentColumn.scheduleRevealCurrentDir()
                }

                function onRowsInserted() {
                    parentColumn.scheduleRevealCurrentDir()
                }
            }

            // Right arrow from parent → focus middle column
            Keys.onRightPressed: (event) => {
                root.ensureCurrentColumnFocus()
                event.accepted = true
            }

            delegate: Item {
                id: parentDelegate
                width: parentColumn.width
                height: root.rowHeight

                required property int index
                required property string fileName
                required property string filePath
                required property bool isDir
                required property string fileIconName

                readonly property bool isCurrentDir: parentDelegate.fileName === root.currentDirName

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    radius: Theme.radiusSmall
                    color: {
                        if (parentDelegate.isCurrentDir)
                            return parentMa.containsMouse
                                ? Qt.rgba(Theme.surface.r, Theme.surface.g, Theme.surface.b, 0.95)
                                : Qt.rgba(Theme.surface.r, Theme.surface.g, Theme.surface.b, 0.72)
                        if (parentMa.containsMouse)
                            return Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.05)
                        if (parentDelegate.index % 2 === 1)
                            return Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.025)
                        return "transparent"
                    }
                    border.color: "transparent"
                    border.width: 0

                    Rectangle {
                        visible: parentDelegate.isCurrentDir
                        width: 3
                        height: parent.height - 10
                        radius: width / 2
                        anchors.left: parent.left
                        anchors.leftMargin: 4
                        anchors.verticalCenter: parent.verticalCenter
                        color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.9)
                    }

                    Row {
                        anchors.fill: parent
                        anchors.leftMargin: parentDelegate.isCurrentDir ? 12 : 6
                        anchors.rightMargin: 4
                        spacing: 6

                        Image {
                            width: root.millerIconSize; height: root.millerIconSize
                            anchors.verticalCenter: parent.verticalCenter
                            source: Theme.fileIconSource(parentDelegate.fileIconName, parentDelegate.fileName, 24, false)
                            sourceSize: Qt.size(root.millerIconSize * Screen.devicePixelRatio,
                                                root.millerIconSize * Screen.devicePixelRatio)
                            asynchronous: true
                            opacity: (parentDelegate.isCurrentDir ? 0.95 : 0.8)
                                     * (parentDelegate.fileName.startsWith(".") ? Theme.hiddenIconOpacity : 1)
                        }

                        Text {
                            width: parent.width - root.millerIconSize - parent.spacing - (parentDelegate.isDir ? root.millerIconSize : 0) - parent.anchors.leftMargin - parent.anchors.rightMargin
                            anchors.verticalCenter: parent.verticalCenter
                            textFormat: Text.PlainText
                            text: parentDelegate.fileName
                            color: parentDelegate.isCurrentDir ? Theme.text : Theme.subtext
                            font.pointSize: Theme.fontSmall
                            font.bold: parentDelegate.isCurrentDir
                            elide: Text.ElideRight
                        }

                        IconChevronRight {
                            visible: parentDelegate.isDir
                            size: root.millerIconSize
                            anchors.verticalCenter: parent.verticalCenter
                            color: parentDelegate.isCurrentDir
                                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.75)
                                : Theme.subtext
                        }
                    }
                }

                MouseArea {
                    id: parentMa
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        root.interactionStarted()
                        parentColumn.forceActiveFocus()
                        if (parentDelegate.isDir) {
                            root.fileActivated(parentDelegate.filePath, true)
                        }
                    }
                }
            }
        }

        ColumnDivider { objectName: "millerDivider_left"; movesPreview: false }

        // ── Current column (50%) ─────────────────────────────────────────
        ListView {
            id: currentColumn
            objectName: "millerCurrentColumn"
            width: root.currentColumnWidth
            height: root.height
            clip: true
            reuseItems: true
            cacheBuffer: 512
            model: root.fileModel
            focus: root.visible
            boundsBehavior: Flickable.StopAtBounds
            boundsMovement: Flickable.StopAtBounds
            keyNavigationEnabled: false
            add: Transition {
                ParallelAnimation {
                    NumberAnimation {
                        properties: "opacity"
                        from: 0
                        to: 1
                        duration: Theme.animDurationFast
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        properties: "scale"
                        from: 0.98
                        to: 1
                        duration: Theme.animDuration
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
            }
            addDisplaced: Transition {
                NumberAnimation {
                    properties: "x,y"
                    duration: Theme.animDurationSlow
                    easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                }
            }
            remove: Transition {
                ParallelAnimation {
                    NumberAnimation {
                        properties: "opacity"
                        to: 0
                        duration: Theme.animDurationFast
                        easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        properties: "scale"
                        to: 0.98
                        duration: Theme.animDurationFast
                        easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
            }
            removeDisplaced: Transition {
                NumberAnimation {
                    properties: "x,y"
                    duration: Theme.animDurationSlow
                    easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                }
            }

            property var selectedIndices: []
            property int lastSelectedIndex: -1
            property int cursorIndex: -1
            property string typeAheadBuffer: ""

            Connections {
                target: root
                function onCurrentPathChanged() {
                    currentColumn.typeAheadBuffer = ""
                    typeAheadTimer.stop()
                    // If we have a pendingFocusPath (going up), don't clear — let focusPath handle it
                    if (currentColumn.pendingFocusPath === "") {
                        currentColumn.selectedIndices = []
                        currentColumn.lastSelectedIndex = -1
                        currentColumn.cursorIndex = -1
                        // Auto-select first item after model loads
                        currentColumn.autoSelectFirst = true
                    }
                    root.updatePreview()
                }
            }

            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

            Timer {
                id: typeAheadTimer
                interval: 1000
                repeat: false
                onTriggered: currentColumn.typeAheadBuffer = ""
            }

            function pathForRow(row) {
                if (!root.fileModel || row < 0) return ""
                if (root.fileModel.filePath) return root.fileModel.filePath(row)
                return root.fileModel.data(root.fileModel.index(row, 0), 258) || ""
            }

            function fileNameForRow(row) {
                if (!root.fileModel || row < 0) return ""
                if (root.fileModel.fileName) return root.fileModel.fileName(row)
                return root.fileModel.data(root.fileModel.index(row, 0), 257) || ""
            }

            function isDirForRow(row) {
                if (!root.fileModel || row < 0) return false
                if (root.fileModel.isDir) return root.fileModel.isDir(row)
                return root.fileModel.data(root.fileModel.index(row, 0), 265) || false
            }

            function rowForPath(path) {
                if (!path) return -1
                for (var i = 0; i < count; ++i) {
                    if (pathForRow(i) === path) return i
                }
                return -1
            }

            function selectIndex(idx, ctrl, shift) {
                if (shift && lastSelectedIndex >= 0) {
                    var lo = Math.min(idx, lastSelectedIndex)
                    var hi = Math.max(idx, lastSelectedIndex)
                    var newSel = ctrl ? selectedIndices.slice() : []
                    for (var i = lo; i <= hi; i++) {
                        if (newSel.indexOf(i) < 0) newSel.push(i)
                    }
                    selectedIndices = newSel
                } else if (ctrl) {
                    var newSel2 = selectedIndices.slice()
                    var pos = newSel2.indexOf(idx)
                    if (pos >= 0) newSel2.splice(pos, 1)
                    else newSel2.push(idx)
                    selectedIndices = newSel2
                    lastSelectedIndex = idx
                } else {
                    selectedIndices = [idx]
                    lastSelectedIndex = idx
                }
                cursorIndex = idx
                root.updatePreview()
                root.selectionChanged()
            }

            function clearSelection() {
                selectedIndices = []
                lastSelectedIndex = -1
                cursorIndex = -1
                root.updatePreview()
            }

            // Reconcile index-based selection/cursor when the model adds or
            // removes rows, so files moved out of this column stop carrying a
            // stale highlight.
            function reconcileAfterRemove(first, last) {
                var count = last - first + 1
                var newSel = []
                for (var i = 0; i < selectedIndices.length; ++i) {
                    var idx = selectedIndices[i]
                    if (idx < first) newSel.push(idx)
                    else if (idx > last) newSel.push(idx - count)
                }
                selectedIndices = newSel
                if (cursorIndex > last) cursorIndex -= count
                else if (cursorIndex >= first) cursorIndex = -1
                if (lastSelectedIndex > last) lastSelectedIndex -= count
                else if (lastSelectedIndex >= first) lastSelectedIndex = -1
            }

            function reconcileAfterInsert(first, last) {
                var count = last - first + 1
                var newSel = []
                for (var i = 0; i < selectedIndices.length; ++i) {
                    var idx = selectedIndices[i]
                    newSel.push(idx >= first ? idx + count : idx)
                }
                selectedIndices = newSel
                if (cursorIndex >= first) cursorIndex += count
                if (lastSelectedIndex >= first) lastSelectedIndex += count
            }

            function moveSelection(delta, extend) {
                if (count <= 0) return
                var current = cursorIndex >= 0 ? cursorIndex
                    : (selectedIndices.length > 0 ? selectedIndices[selectedIndices.length - 1] : -1)
                var next = Math.max(0, Math.min(count - 1, current + delta))
                if (next === current && current >= 0) return
                if (extend && lastSelectedIndex >= 0) {
                    var lo = Math.min(next, lastSelectedIndex)
                    var hi = Math.max(next, lastSelectedIndex)
                    var newSel = []
                    for (var i = lo; i <= hi; i++) newSel.push(i)
                    selectedIndices = newSel
                } else {
                    selectedIndices = [next]
                    lastSelectedIndex = next
                }
                cursorIndex = next
                positionViewAtIndex(next, ListView.Contain)
                root.updatePreview()
                root.selectionChanged()
            }

            function moveSelectionTo(index, extend) {
                if (count <= 0) return
                var next = Math.max(0, Math.min(count - 1, index))
                if (extend && lastSelectedIndex >= 0) {
                    var lo = Math.min(next, lastSelectedIndex)
                    var hi = Math.max(next, lastSelectedIndex)
                    var newSel = []
                    for (var i = lo; i <= hi; i++) newSel.push(i)
                    selectedIndices = newSel
                } else {
                    selectedIndices = [next]
                    lastSelectedIndex = next
                }
                cursorIndex = next
                positionViewAtIndex(next, ListView.Contain)
                root.updatePreview()
                root.selectionChanged()
            }

            function selectAll() {
                var all = []
                for (var i = 0; i < count; i++) all.push(i)
                selectedIndices = all
                root.selectionChanged()
            }

            function activateCurrentSelection() {
                var idx = cursorIndex >= 0 ? cursorIndex
                    : (selectedIndices.length > 0 ? selectedIndices[selectedIndices.length - 1] : -1)
                if (idx < 0) return
                var fp = pathForRow(idx)
                var isDir = isDirForRow(idx)
                if (isDir) {
                    root.enterDirectory(fp)
                } else {
                    root.fileActivated(fp, false)
                }
            }

            function isPrintableTypeAheadText(text) {
                return typeof text === "string" && text.length === 1 && /[^\x00-\x1f\x7f]/.test(text)
            }

            function findTypeAheadMatch(query, keepCurrentMatch) {
                if (!query || count <= 0) return -1
                var needle = query.toLocaleLowerCase()
                var current = cursorIndex >= 0 ? cursorIndex
                    : (selectedIndices.length > 0 ? selectedIndices[selectedIndices.length - 1] : -1)
                if (keepCurrentMatch && current >= 0 && fileNameForRow(current).toLocaleLowerCase().startsWith(needle))
                    return current
                for (var step = 1; step <= count; ++step) {
                    var idx = current >= 0 ? (current + step) % count : step - 1
                    if (fileNameForRow(idx).toLocaleLowerCase().startsWith(needle))
                        return idx
                }
                return -1
            }

            function handleTypeAhead(event) {
                if (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
                    return
                if (event.key === Qt.Key_Backspace) {
                    if (typeAheadBuffer.length === 0) return
                    typeAheadBuffer = typeAheadBuffer.slice(0, -1)
                    if (typeAheadBuffer.length > 0) {
                        typeAheadTimer.restart()
                        var backspaceMatch = findTypeAheadMatch(typeAheadBuffer, true)
                        if (backspaceMatch >= 0) {
                            selectIndex(backspaceMatch, false, false)
                            positionViewAtIndex(backspaceMatch, ListView.Contain)
                        }
                    } else {
                        typeAheadTimer.stop()
                    }
                    event.accepted = true
                    return
                }
                if (!isPrintableTypeAheadText(event.text)) return
                var nextBuffer = typeAheadBuffer + event.text
                var keepCurrentMatch = typeAheadBuffer.length > 0 && nextBuffer.startsWith(typeAheadBuffer)
                var match = findTypeAheadMatch(nextBuffer, keepCurrentMatch)
                if (match < 0) {
                    nextBuffer = event.text
                    match = findTypeAheadMatch(nextBuffer, false)
                }
                typeAheadBuffer = nextBuffer
                typeAheadTimer.restart()
                if (match >= 0) {
                    selectIndex(match, false, false)
                    positionViewAtIndex(match, ListView.Contain)
                }
                event.accepted = true
            }

            property string pendingFocusPath: ""
            property bool pendingFocusReveal: true
            property bool focusScheduled: false
            property bool autoSelectFirst: false

            function schedulePendingFocus() {
                if (focusScheduled) return
                focusScheduled = true
                Qt.callLater(function() {
                    focusScheduled = false
                    if (pendingFocusPath !== "") {
                        focusPath(pendingFocusPath, pendingFocusReveal)
                    } else if (autoSelectFirst && count > 0) {
                        autoSelectFirst = false
                        selectIndex(0, false, false)
                        positionViewAtIndex(0, ListView.Beginning)
                        forceActiveFocus()
                    }
                })
            }

            function focusPath(path, reveal) {
                if (!path || !root.fileModel) return false
                var idx = rowForPath(path)
                if (idx < 0) {
                    pendingFocusPath = path
                    pendingFocusReveal = (reveal !== false)
                    return false
                }
                pendingFocusPath = ""
                pendingFocusReveal = true
                forceActiveFocus()
                selectIndex(idx, false, false)
                if (reveal !== false)
                    positionViewAtIndex(idx, ListView.Contain)
                return true
            }

            Connections {
                target: root.fileModel
                ignoreUnknownSignals: true
                function onModelReset() {
                    currentColumn.clearSelection()
                    currentColumn.schedulePendingFocus()
                }
                function onRowsInserted(_p, first, last) {
                    currentColumn.reconcileAfterInsert(first, last)
                    currentColumn.schedulePendingFocus()
                }
                function onRowsRemoved(_p, first, last) {
                    currentColumn.reconcileAfterRemove(first, last)
                }
            }

            Keys.onUpPressed: (event) => moveSelection(-1, event.modifiers & Qt.ShiftModifier)
            Keys.onDownPressed: (event) => moveSelection(1, event.modifiers & Qt.ShiftModifier)
            Keys.onRightPressed: (event) => {
                activateCurrentSelection()
                event.accepted = true
            }
            Keys.onLeftPressed: (event) => {
                root.goUp()
                event.accepted = true
            }
            Keys.onPressed: (event) => {
                if (event.key === Qt.Key_Home) {
                    moveSelectionTo(0, event.modifiers & Qt.ShiftModifier)
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_End) {
                    moveSelectionTo(count - 1, event.modifiers & Qt.ShiftModifier)
                    event.accepted = true
                    return
                }
                if (config.keyEventMatches("open", event.key, event.modifiers)) {
                    activateCurrentSelection()
                    event.accepted = true
                    return
                }
                if (event.key === Qt.Key_Escape) {
                    if (typeAheadBuffer.length > 0) {
                        typeAheadBuffer = ""
                        typeAheadTimer.stop()
                    } else if (selectedIndices.length > 0) {
                        clearSelection()
                    }
                    event.accepted = true
                    return
                }
                handleTypeAhead(event)
            }

            delegate: Item {
                id: currentDelegate
                width: currentColumn.width
                height: root.rowHeight
                // The edited entry stacks above its neighbours, so its error label
                // is not drawn under the next row.
                z: root.inlineEdit.active && root.inlineEdit.path === filePath ? 2 : 0

                // The remove transition leaves opacity/scale animated down, and
                // reuseItems recycles that item as-is (view transitions never
                // re-run on reuse) — without this reset the row comes back blank.
                ListView.onReused: { opacity = 1; scale = 1 }

                required property int index
                required property string fileName
                required property string filePath
                required property var fileModified
                required property string fileSizeText
                required property string fileModifiedText
                required property bool isDir
                required property string fileIconName
                required property string gitStatus
                required property string gitStatusIcon
                required property bool hasImagePreview
                required property bool hasVideoPreview

                readonly property bool isSelected: currentColumn.selectedIndices.indexOf(index) >= 0
                readonly property bool isCutPending: clipboard.isCut && clipboard.contains(currentDelegate.filePath)
                readonly property bool isPastePending: fileOps.pendingTargetPaths.indexOf(currentDelegate.filePath) >= 0

                property bool dragStarted: false

                DropArea {
                    id: folderDropArea
                    anchors.fill: parent
                    keys: ["text/uri-list"]
                    enabled: currentDelegate.isDir && !currentDelegate.isSelected

                    onDropped: (drop) => {
                        var paths = root.dropPaths(drop)
                        if (paths.length === 0) return
                        var dominated = paths.some(function(p) {
                            return currentDelegate.filePath === p || currentDelegate.filePath.startsWith(p + "/")
                        })
                        if (dominated) return
                        root.transferRequested(paths, currentDelegate.filePath, drop.proposedAction !== Qt.CopyAction)
                        drop.acceptProposedAction()
                    }
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    radius: Theme.radiusSmall
                    opacity: currentDelegate.dragStarted ? 0.5 : 1.0
                    color: {
                        if (folderDropArea.containsDrag)
                            return Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.3)
                        if (currentDelegate.isSelected)
                            return Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                        if (currentDelegateMa.containsMouse)
                            return Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.05)
                        if (currentDelegate.index % 2 === 1)
                            return Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.025)
                        return "transparent"
                    }
                    border.color: folderDropArea.containsDrag ? Theme.accent : (currentDelegate.isSelected ? Theme.accent : "transparent")
                    border.width: folderDropArea.containsDrag ? 2 : (currentDelegate.isSelected ? 1 : 0)

                    Row {
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 4
                        spacing: 6

                        Item {
                            width: root.millerIconSize + 2; height: root.millerIconSize + 2
                            anchors.verticalCenter: parent.verticalCenter

                            readonly property bool hasThumbnail: !fileOps.isRemotePath(currentDelegate.filePath) && !fileOps.isSlowPath(currentDelegate.filePath)
                                && (currentDelegate.isDir || currentDelegate.hasImagePreview || currentDelegate.hasVideoPreview)

                            Image {
                                anchors.fill: parent
                                visible: !millerThumb.visible
                                opacity: currentDelegate.fileName.startsWith(".") ? Theme.hiddenIconOpacity : 1
                                source: Theme.fileIconSource(currentDelegate.fileIconName, currentDelegate.fileName, 24, false)
                                sourceSize: Qt.size((root.millerIconSize + 2) * Screen.devicePixelRatio,
                                                    (root.millerIconSize + 2) * Screen.devicePixelRatio)
                                asynchronous: true
                            }

                            Image {
                                id: millerThumb
                                opacity: currentDelegate.fileName.startsWith(".") ? Theme.hiddenIconOpacity : 1
                                anchors.fill: parent
                                visible: parent.hasThumbnail && status === Image.Ready
                                         && implicitWidth > 0
                                fillMode: Image.PreserveAspectFit
                                source: parent.hasThumbnail
                                    ? ("image://thumbnail/" + encodeURIComponent(currentDelegate.filePath)
                                       + "?mtime=" + new Date(currentDelegate.fileModified).getTime()
                                       + (currentDelegate.isDir ? "&theme=" + config.iconTheme : ""))
                                    : ""
                                sourceSize: Qt.size(64 * Screen.devicePixelRatio, 64 * Screen.devicePixelRatio)
                                asynchronous: true
                            }

                            Rectangle {
                                anchors.top: parent.top
                                anchors.right: parent.right
                                anchors.topMargin: -3
                                anchors.rightMargin: -3
                                width: 12
                                height: 12
                                radius: 6
                                z: 2
                                color: Qt.rgba(Theme.mantle.r, Theme.mantle.g, Theme.mantle.b, 0.96)
                                border.width: 1
                                border.color: Qt.rgba(Theme.warning.r, Theme.warning.g, Theme.warning.b, 0.9)
                                opacity: currentDelegate.isCutPending ? 1 : 0
                                scale: currentDelegate.isCutPending ? 1 : 0.88
                                visible: opacity > 0

                                Behavior on opacity { NumberAnimation { duration: Theme.animDurationFast; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }
                                Behavior on scale { NumberAnimation { duration: Theme.animDurationFast; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }

                                // Built only while its badge shows; every delegate used to carry one,
                                // and the spinner painted its canvas even while hidden.
                                Loader {
                                    anchors.fill: parent
                                    active: parent.visible
                                    sourceComponent: Component {
                                        IconScissors {
                                            anchors.centerIn: parent
                                            size: 7
                                            color: Theme.warning
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                anchors.centerIn: parent
                                width: 16
                                height: 16
                                radius: 8
                                z: 3
                                color: Qt.rgba(Theme.mantle.r, Theme.mantle.g, Theme.mantle.b, 0.92)
                                border.width: 1
                                border.color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.35)
                                opacity: currentDelegate.isPastePending ? 1 : 0
                                scale: currentDelegate.isPastePending ? 1 : 0.9
                                visible: opacity > 0

                                Behavior on opacity { NumberAnimation { duration: Theme.animDurationFast; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }
                                Behavior on scale { NumberAnimation { duration: Theme.animDurationFast; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }

                                Loader {
                                    anchors.fill: parent
                                    active: parent.visible
                                    sourceComponent: Component {
                                        Q.Spinner {
                                            anchors.centerIn: parent
                                            size: "small"
                                            color: Theme.accent
                                            running: currentDelegate.isPastePending
                                            scale: 0.6
                                        }
                                    }
                                }
                            }

                            Loader {
                                active: currentDelegate.gitStatus !== ""
                                anchors.right: parent.right
                                anchors.bottom: parent.bottom
                                anchors.rightMargin: -3
                                anchors.bottomMargin: -3
                                width: 10; height: 10
                                sourceComponent: {
                                    switch (currentDelegate.gitStatusIcon) {
                                        case "git-modified":   return gitModifiedIcon
                                        case "git-staged":     return gitStagedIcon
                                        case "git-untracked":  return gitUntrackedIcon
                                        case "git-deleted":    return gitDeletedIcon
                                        case "git-renamed":    return gitRenamedIcon
                                        case "git-conflicted": return gitConflictedIcon
                                        case "git-ignored":    return gitIgnoredIcon
                                        case "git-dirty":      return gitDirtyIcon
                                        default: return null
                                    }
                                }
                            }
                        }

                        Text {
                            id: currentNameText
                            width: parent.width - (root.millerIconSize + 2) - (currentDelegate.isDir ? (root.millerIconSize + 2) : 0) - parent.spacing * (currentDelegate.isDir ? 2 : 1) - parent.anchors.leftMargin - parent.anchors.rightMargin
                            visible: !currentNameEditor.editing
                            anchors.verticalCenter: parent.verticalCenter
                            textFormat: root.highlightQuery ? Text.StyledText : Text.PlainText
                            text: root.highlightQuery
                                ? Theme.highlightMatch(currentDelegate.fileName, root.highlightQuery)
                                : currentDelegate.fileName
                            color: Theme.text
                            font.pointSize: Theme.fontNormal
                            elide: Text.ElideRight
                        }

                        InlineNameEditor {
                            id: currentNameEditor
                            state: root.inlineEdit
                            path: currentDelegate.filePath
                            isDir: currentDelegate.isDir
                            width: currentNameText.width
                            height: Math.min(implicitHeight, currentDelegate.height)
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        IconChevronRight {
                            visible: currentDelegate.isDir
                            size: root.millerIconSize + 2
                            anchors.verticalCenter: parent.verticalCenter
                            color: Theme.subtext
                        }
                    }
                }

                MouseArea {
                    id: currentDelegateMa
                    anchors.fill: parent
                    hoverEnabled: true
                    acceptedButtons: Qt.LeftButton | Qt.RightButton

                    property point pressPos
                    property bool dragPending: false

                    onPressed: (mouse) => {
                        currentWheelScroller.stopAndSettle()
                        root.interactionStarted()
                        currentColumn.forceActiveFocus()
                        pressPos = Qt.point(mouse.x, mouse.y)
                        dragPending = (mouse.button === Qt.LeftButton)
                    }

                    onPositionChanged: (mouse) => {
                        if (!dragPending) return
                        var dx = mouse.x - pressPos.x
                        var dy = mouse.y - pressPos.y
                        if (Math.sqrt(dx*dx + dy*dy) > 10) {
                            dragPending = false
                            if (!currentDelegate.isSelected)
                                currentColumn.selectIndex(currentDelegate.index, false, false)
                            var paths = currentColumn.selectedIndices.length > 1
                                ? currentColumn.selectedIndices.map(function(i) { return currentColumn.pathForRow(i) })
                                : [currentDelegate.filePath]
                            currentDelegate.dragStarted = true
                            dragHelper.startDrag(paths, currentDelegate.fileIconName, paths.length)
                        }
                    }

                    onClicked: (mouse) => {
                        if (mouse.button === Qt.RightButton) {
                            var mapped = currentDelegateMa.mapToItem(null, mouse.x, mouse.y)
                            // See FileGridView: an unselected row is selected
                            // first so one right-click reaches the item menu;
                            // an existing multi-selection stays.
                            if (!currentDelegate.isSelected)
                                currentColumn.selectIndex(currentDelegate.index, false, false)
                            root.contextMenuRequested(
                                currentDelegate.filePath,
                                currentDelegate.isDir,
                                Qt.point(mapped.x, mapped.y)
                            )
                            return
                        }
                        currentColumn.selectIndex(
                            currentDelegate.index,
                            mouse.modifiers & Qt.ControlModifier,
                            mouse.modifiers & Qt.ShiftModifier
                        )
                    }

                    onDoubleClicked: (mouse) => {
                        if (mouse.button !== Qt.LeftButton) return
                        currentColumn.activateCurrentSelection()
                    }

                    onReleased: { dragPending = false }
                    onCanceled: { dragPending = false }

                    Connections {
                        target: dragHelper
                        function onDragFinished() { currentDelegate.dragStarted = false }
                    }
                }
            }

            DropArea {
                anchors.fill: parent
                keys: ["text/uri-list"]
                z: -2

                onDropped: (drop) => {
                    if (!root.currentPath) return
                    var paths = root.dropPaths(drop)
                    if (paths.length === 0) return
                    var allSameDir = paths.every(function(p) {
                        var parentDir = p.substring(0, p.lastIndexOf("/"))
                        return parentDir === root.currentPath
                    })
                    if (allSameDir) return
                    root.transferRequested(paths, root.currentPath, drop.proposedAction !== Qt.CopyAction)
                    drop.accept()
                }
            }

            // ── Rubber-band selection + empty space clicks ───────────────
            MouseArea {
                id: currentBgMa
                anchors.fill: parent
                z: 10
                preventStealing: true
                acceptedButtons: Qt.LeftButton | Qt.RightButton

                property point dragStart
                property bool rubberBandActive: false
                property bool rubberBandJustFinished: false

                onWheel: (wheel) => {
                    if (wheel.modifiers & Qt.ControlModifier) {
                        var delta = currentWheelScroller.deltaFor(wheel)
                        if (delta === 0) {
                            wheel.accepted = false
                            return
                        }
                        root.zoomByWheel(delta)
                        wheel.accepted = true
                    } else {
                        wheel.accepted = false
                    }
                }

                onPressed: (mouse) => {
                    var idx = currentColumn.indexAt(mouse.x + currentColumn.contentX, mouse.y + currentColumn.contentY)
                    if (idx >= 0) {
                        mouse.accepted = false
                        return
                    }
                    currentWheelScroller.stopAndSettle()
                    root.interactionStarted()
                    currentColumn.forceActiveFocus()
                    if (mouse.button === Qt.LeftButton) {
                        currentColumn.interactive = false
                        dragStart = Qt.point(mouse.x, mouse.y)
                        currentRubberBand.begin(dragStart)
                        rubberBandActive = true
                    }
                }

                // Double-click on empty space goes up a directory (issue #14).
                onDoubleClicked: (mouse) => {
                    if (mouse.button === Qt.LeftButton)
                        root.goUp()
                }

                onClicked: (mouse) => {
                    if (mouse.button === Qt.RightButton) {
                        var mp = currentBgMa.mapToItem(null, mouse.x, mouse.y)
                        root.contextMenuRequested("", false, Qt.point(mp.x, mp.y))
                        return
                    }
                    if (rubberBandJustFinished) {
                        rubberBandJustFinished = false
                        return
                    }
                    currentColumn.clearSelection()
                }

                onPositionChanged: (mouse) => {
                    if (rubberBandActive) {
                        currentRubberBand.update(Qt.point(mouse.x, mouse.y))
                        selectIntersecting()
                    }
                }

                onReleased: {
                    var wasRubberBand = rubberBandActive && currentRubberBand.visible
                    currentRubberBand.end()
                    rubberBandActive = false
                    rubberBandJustFinished = wasRubberBand
                    currentColumn.interactive = true
                }

                function selectIntersecting() {
                    var rb = currentRubberBand.selectionRect
                    if (rb.width < 4 && rb.height < 4) return

                    var newSel = []
                    var c = currentColumn.count
                    for (var i = 0; i < c; i++) {
                        var item = currentColumn.itemAtIndex(i)
                        if (!item) continue
                        var itemPos = currentColumn.mapFromItem(item, 0, 0)
                        var itemRect = Qt.rect(itemPos.x, itemPos.y, item.width, item.height)
                        if (rectsIntersect(rb, itemRect))
                            newSel.push(i)
                    }
                    currentColumn.selectedIndices = newSel
                }

                function rectsIntersect(a, b) {
                    return a.x < b.x + b.width  &&
                           a.x + a.width  > b.x &&
                           a.y < b.y + b.height &&
                           a.y + a.height > b.y
                }
            }

            RubberBand {
                id: currentRubberBand
                anchors.fill: parent
                z: 11
            }

            KineticWheelScroller {
                id: currentWheelScroller
                anchors.fill: parent
                z: 12
                flickable: currentColumn
                wheelStep: 42
                mouseWheelMultiplier: 0.75
                touchpadMultiplier: 1.35
                minVelocity: 135
                maxVelocity: 3900
                kineticGain: 1.01
                onScrollStarted: root.interactionStarted()
            }
        }

        ColumnDivider { objectName: "millerDivider_right"; movesPreview: true }

        // ── Preview column (30%) ─────────────────────────────────────────
        FocusScope {
            id: previewColumn
            objectName: "millerPreviewColumn"
            width: root.width - root.parentColumnWidth - root.currentColumnWidth - 2
            height: root.height
            clip: true

            property string previewFilePath: ""
            property alias previewZoom: zoomControls.factor
            property bool previewIsDir: false

            // The page we are navigating away from, held on screen until the
            // incoming one is Ready. An Image drops its texture the moment
            // source changes, so without this every page turn flashes empty
            // -- even on a cache hit, which still resolves a frame or two
            // later because the provider is asynchronous.
            property string pdfHoldSource: ""

            // Rich preview data (like QuickPreview)
            property var fileProps: ({})
            Connections {
                target: typeof fsModel !== "undefined" ? fsModel : null
                ignoreUnknownSignals: true
                function onPropertiesReady(path, properties) {
                    if (path !== previewColumn.previewFilePath || path !== previewColumn.fileProps.path)
                        return
                    const typeChanged = properties.mimeType !== previewColumn.fileProps.mimeType
                        || properties.isDir !== previewColumn.fileProps.isDir
                    previewColumn.fileProps = properties
                    if (typeChanged)
                        previewLoader.reload()
                }
            }
            readonly property var textPreview: previewLoader.textPreview
            readonly property var directoryPreview: previewLoader.directoryPreview
            readonly property var pdfPreview: previewLoader.pdfPreview
            readonly property var fileMetadata: previewLoader.fileMetadata
            readonly property bool previewLoading: previewLoader.loading
                    readonly property var fontPreview: previewLoader.fontPreview

            PreviewLoader {
                id: previewLoader
                active: root.visible
                path: previewColumn.isRemoteUri ? "" : previewColumn.previewFilePath
                kind: previewColumn.previewKind
                onPdfPageCountChanged: {
                    if (previewColumn.pdfPageIndex >= (pdfPreview.pageCount || 0))
                        previewColumn.pdfPageIndex = 0
                }
            }

            // Which loader the worker thread should run; "" is metadata only.
            readonly property string previewKind: {
                if (isRemoteUri) return ""
                if (previewIsDir) return "directory"
                if (isPaginatedDoc) return "pdf"
                if (isArchive) return "archive"
                if (isFont) return "font"
                if (isText) return "text"
                return ""
            }
            property string metadataHint: ""
            property int pdfPageIndex: 0
            property real pdfWheelAccumulator: 0

            readonly property string _mime: fileProps.mimeType || ""
            readonly property bool isRemoteUri: previewFilePath !== "" && fileOps.isRemotePath(previewFilePath)
            readonly property bool isTrashUri: previewFilePath.startsWith("trash:///")
            readonly property bool isPdf: !isRemoteUri && !previewIsDir && _mime === "application/pdf"
            readonly property bool isEbook: !isRemoteUri && !previewIsDir && previewFilePath !== ""
                && typeof previewService !== "undefined" && previewService
                && previewService.isEbookPath(previewFilePath, _mime)
            readonly property bool isPaginatedDoc: isPdf || isEbook
            readonly property string docKindLabel: isPaginatedDoc
                && typeof previewService !== "undefined" && previewService
                ? previewService.documentKindLabel(previewFilePath, _mime) : "PDF"
            readonly property bool isArchive: !previewIsDir && !isEbook && fileOps.isArchive(previewFilePath)
            readonly property bool isImage: !isRemoteUri && !previewIsDir && !isEbook && _mime.startsWith("image/")
            readonly property bool isSvg: isImage && _mime === "image/svg+xml"
            readonly property bool isVideo: !isRemoteUri && !previewIsDir && _mime.startsWith("video/")
            readonly property bool isAudio: !isRemoteUri && !previewIsDir && (_mime.startsWith("audio/") || false)
            readonly property bool pdfPreviewAvailable: typeof previewService !== "undefined" && previewService
                ? (isPaginatedDoc ? previewService.isDocumentPreviewAvailable(previewFilePath, _mime) : previewService.pdfPreviewAvailable)
                : false
            readonly property bool videoPreviewAvailable: typeof runtimeFeatures !== "undefined" && runtimeFeatures ? runtimeFeatures.ffmpegAvailable : false
            readonly property bool textHighlightAvailable: typeof runtimeFeatures !== "undefined" && runtimeFeatures ? runtimeFeatures.batAvailable : false
            readonly property bool hasVisualPreview: isImage || (isVideo && videoPreviewAvailable)
            readonly property string visualSource: {
                if (!hasVisualPreview || previewFilePath === "") return ""
                if (isVideo || isTrashUri || isSvg) return "image://thumbnail/" + encodeURIComponent(previewFilePath)
                return "file://" + previewFilePath
            }
            readonly property string pdfImageSource: {
                if (!isPaginatedDoc || !pdfPreview.localPath || pdfPreview.error !== "")
                    return ""
                return "image://pdfpreview/" + encodeURIComponent(pdfPreview.localPath)
                    + "?page=" + pdfPageIndex
            }
            readonly property string pdfPageLabel: {
                if (!isPaginatedDoc || pdfPreview.pageCount <= 0)
                    return ""
                return "Page " + (pdfPageIndex + 1) + " of " + pdfPreview.pageCount
            }
            readonly property bool isFont: {
                if (isRemoteUri || previewIsDir)
                    return false
                if (_mime.startsWith("font/") || _mime === "application/x-font-ttf"
                    || _mime === "application/x-font-otf" || _mime === "application/vnd.ms-fontobject")
                    return true
                var ext = previewFileName.lastIndexOf(".") >= 0
                    ? previewFileName.substring(previewFileName.lastIndexOf(".") + 1).toLowerCase() : ""
                return ["ttf", "otf", "woff", "woff2"].indexOf(ext) >= 0
            }
            readonly property bool isText: {
                if (isRemoteUri || previewIsDir || isPaginatedDoc || isImage || isVideo || isAudio || isArchive || isFont) return false
                if (_mime.startsWith("text/")) return true
                var textMimes = [
                    "application/json", "application/xml", "application/x-yaml",
                    "application/toml", "application/x-shellscript",
                    "application/javascript", "application/typescript",
                    "application/x-tex", "application/x-makefile",
                    "application/x-desktop", "application/x-ruby",
                    "application/x-perl", "application/x-python"
                ]
                if (textMimes.indexOf(_mime) >= 0) return true
                var ext = previewFileName.lastIndexOf(".") >= 0
                    ? previewFileName.substring(previewFileName.lastIndexOf(".") + 1).toLowerCase() : ""
                if (ext === "") return previewFilePath !== ""
                var textExt = ["txt", "md", "json", "yaml", "yml", "toml", "ini", "cfg", "conf",
                               "sh", "bash", "zsh", "fish", "py", "js", "ts", "tsx", "jsx",
                               "css", "html", "htm", "xml", "c", "cpp", "h", "hpp", "rs",
                               "go", "java", "tex", "rb", "lua", "vim", "log", "diff",
                               "patch", "cmake", "qml", "mk", "desktop"]
                return textExt.indexOf(ext) >= 0
            }

            // The service decides what it rendered: md2html failing falls
            // back to bat, and highlighted source must keep the monospace
            // no-wrap treatment rather than be laid out as a document on the
            // strength of an extension alone.
            readonly property bool isMarkdown: previewColumn.textPreview.markdown === true
            readonly property bool isTable: previewColumn.textPreview.table !== undefined
            // A document's own folder, for the relative image paths a README
            // is written against; without it Qt resolves them against the qrc:
            // path this view was loaded from and draws a broken-image glyph
            // for every one. Segments are encoded so spaces and '#' survive.
            // Qt draws a rich-text image at its native size, so a README's
            // screenshots run far outside the column and push the text off
            // with them. A pixel max-width shrinks anything wider than the
            // column and leaves whatever already fits alone.
            function fitMarkdownImages(html, limit) {
                return html.replace(/<img\b/g,
                                    '<img style="max-width:' + Math.max(64, Math.floor(limit)) + 'px"')
            }

            readonly property url markdownBaseUrl: {
                if (!previewColumn.isMarkdown || previewColumn.previewFilePath === "")
                    return ""
                var path = previewColumn.previewFilePath
                var dir = path.substring(0, path.lastIndexOf("/"))
                return "file://" + dir.split("/").map(encodeURIComponent).join("/") + "/"
            }

            readonly property string previewFileName: {
                if (fileProps.name)
                    return fileProps.name
                if (previewFilePath === "") return ""
                var idx = previewFilePath.lastIndexOf("/")
                return idx >= 0 ? previewFilePath.substring(idx + 1) : previewFilePath
            }

            readonly property var metadataEntries: {
                var result = []
                var md = previewColumn.fileMetadata || {}
                var keys = Object.keys(md)
                for (var i = 0; i < keys.length; ++i) {
                    var value = md[keys[i]]
                    if (value !== undefined && value !== null && String(value) !== "")
                        result.push({ label: keys[i], value: String(value) })
                }
                return result
            }

            readonly property string detailKind: {
                if (previewIsDir) return "Folder"
                if (isArchive) return "Archive"
                if (isAudio) return "Audio"
                if (isVideo) return "Video"
                if (fileProps.mimeDescription) return fileProps.mimeDescription
                if (isEbook) return docKindLabel
                var ext = previewFileName.lastIndexOf(".") >= 0
                    ? previewFileName.substring(previewFileName.lastIndexOf(".") + 1).toUpperCase() : ""
                return ext !== "" ? ext + " file" : "File"
            }

            function changePdfPage(delta) {
                if (!isPaginatedDoc || pdfPreview.pageCount <= 0)
                    return
                var next = Math.max(0, Math.min(pdfPreview.pageCount - 1, pdfPageIndex + delta))
                if (next === pdfPageIndex)
                    return
                pdfHoldSource = pdfImageSource
                pdfPageIndex = next
            }

            function handlePdfWheel(wheel) {
                if (!isPaginatedDoc || pdfPreview.pageCount <= 1)
                    return

                var delta = 0
                if (wheel.angleDelta && wheel.angleDelta.y !== 0)
                    delta = wheel.angleDelta.y
                else if (wheel.pixelDelta && wheel.pixelDelta.y !== 0)
                    delta = wheel.pixelDelta.y * 3

                if (delta === 0)
                    return

                pdfWheelAccumulator += delta
                while (pdfWheelAccumulator >= 120) {
                    changePdfPage(-1)
                    pdfWheelAccumulator -= 120
                }
                while (pdfWheelAccumulator <= -120) {
                    changePdfPage(1)
                    pdfWheelAccumulator += 120
                }

                wheel.accepted = true
            }

            function refreshPreview() {
                if (previewFilePath === "") {
                    fileProps = ({})
                    metadataHint = ""
                    previewLoader.stop()
                    return
                }

                // Always go through the canonical fsModel for property
                // lookup. Other models that can feed miller view
                // (RecentFilesModel, SearchProxyModel) don't expose
                // fileProperties(), and fsModel.fileProperties() already
                // handles local / trash:// / remote URIs internally.
                // This is an in-memory lookup, so the info bar updates
                // immediately while the body is still being read.
                if (typeof fsModel !== "undefined" && fsModel && fsModel.fileProperties)
                    fileProps = fsModel.fileProperties(previewFilePath)
                else
                    fileProps = ({})

                metadataHint = isRemoteUri
                    ? "" : metadataExtractor.missingDepsHint(fileProps.mimeType || "")

                previewLoader.reload()
            }

            onPreviewFilePathChanged: {
                pdfHoldSource = ""
                pdfPageIndex = 0
                pdfWheelAccumulator = 0
                refreshPreview()
            }

            // ── Preview content area (top) + info bar (bottom) ───────────
            Column {
                anchors.fill: parent

                PreviewZoomControls {
                    id: zoomControls
                    objectName: "millerPreviewZoom"
                    width: parent.width
                    scope: previewColumn
                    scrollTarget: previewColumn.isImage ? visualPreview : previewColumn.isPaginatedDoc ? pdfPreviewImage
                        : previewColumn.isTable ? previewTable : textPreviewFlick
                    pageWheel: previewColumn.isPaginatedDoc ? previewColumn.handlePdfWheel : null
                    available: root.visible && !previewColumn.previewIsDir
                        && (previewColumn.isImage || previewColumn.isPaginatedDoc || previewColumn.isText)
                    onInteracted: root.interactionStarted()
                }

                // Preview area
                Item {
                    id: previewArea
                    width: parent.width
                    height: parent.height - infoBar.height - zoomControls.height

                    // Directory listing
                    ListView {
                        id: previewDirList
                        anchors.fill: parent
                        visible: previewColumn.previewIsDir
                        model: millerPreviewModel
                        clip: true
                        reuseItems: true
                        cacheBuffer: 256
                        interactive: true
                        boundsBehavior: Flickable.StopAtBounds

                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        delegate: Item {
                            width: previewDirList.width
                            height: 24

                            required property int index
                            required property string fileName
                            required property bool isDir
                            required property string fileIconName

                            Row {
                                anchors.fill: parent
                                anchors.leftMargin: 6
                                anchors.rightMargin: 4
                                spacing: 6

                                Image {
                                    width: 14; height: 14
                                    anchors.verticalCenter: parent.verticalCenter
                                    source: Theme.fileIconSource(fileIconName, fileName, 24, false)
                                    opacity: fileName.startsWith(".") ? Theme.hiddenIconOpacity : 1
                                    sourceSize: Qt.size(14 * Screen.devicePixelRatio,
                                                        14 * Screen.devicePixelRatio)
                                    asynchronous: true
                                }

                                Text {
                                    width: parent.width - 14 - parent.spacing - parent.anchors.leftMargin - parent.anchors.rightMargin
                                    anchors.verticalCenter: parent.verticalCenter
                                    textFormat: Text.PlainText
                                    text: fileName
                                    color: Theme.subtext
                                    font.pointSize: Theme.fontSmall
                                    elide: Text.ElideRight
                                }
                            }
                        }
                    }

                    // Archive contents preview
                    Item {
                        anchors.fill: parent
                        visible: previewColumn.isArchive

                        Text {
                            id: archivePreviewTitle
                            anchors.top: parent.top
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.margins: 8
                            text: "Archive contents"
                            color: Theme.text
                            font.pointSize: Theme.fontSmall
                            font.bold: true
                            elide: Text.ElideRight
                        }

                        Text {
                            anchors.top: archivePreviewTitle.bottom
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.margins: 8
                            visible: previewColumn.directoryPreview.error !== ""
                            textFormat: Text.PlainText
                            text: previewColumn.directoryPreview.error
                            color: Theme.error
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        }

                        ListView {
                            id: archivePreviewList
                            anchors.top: archivePreviewTitle.bottom
                            anchors.topMargin: 8
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            visible: previewColumn.directoryPreview.error === ""
                            model: previewColumn.directoryPreview.entries || []
                            clip: true
                            spacing: 4

                            delegate: Text {
                                width: archivePreviewList.width - 12
                                text: modelData
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall
                                elide: Text.ElideMiddle
                            }

                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                        }
                    }

                    // Image/Video preview
                    ZoomablePreviewImage {
                        id: visualPreview
                        objectName: "millerVisualPreview"
                        zoomFactor: (previewColumn.isImage ? zoomControls.factor : 1)
                        anchors.fill: parent
                        anchors.margins: 8
                        visible: previewColumn.hasVisualPreview && !previewColumn.previewIsDir && !previewColumn.isPaginatedDoc
                        source: previewColumn.visualSource
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        smooth: true
                    }

                    // Outgoing page, drawn underneath while the next one
                    // loads. Cleared as soon as pdfPreviewImage is Ready.
                    ZoomablePreviewImage {
                        id: pdfHoldImage
                        zoomFactor: zoomControls.factor
                        enabled: false
                        anchors.fill: parent
                        anchors.margins: 8
                        visible: previewColumn.pdfHoldSource !== ""
                            && pdfPreviewImage.status !== Image.Ready
                        source: previewColumn.pdfHoldSource
                        sourceSize: pdfPreviewImage.sourceSize
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        smooth: true
                    }

                    // PDF / E-book preview
                    ZoomablePreviewImage {
                        id: pdfPreviewImage
                        objectName: "millerPdfPreviewImage"
                        zoomFactor: zoomControls.factor
                        anchors.fill: parent
                        anchors.margins: 8
                        visible: previewColumn.isPaginatedDoc
                            && previewColumn.pdfPreviewAvailable
                            && previewColumn.pdfPreview.localPath !== ""
                            && previewColumn.pdfPreview.error === ""
                        source: previewColumn.pdfImageSource
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        smooth: true
                        onStatusChanged: {
                            if (status === Image.Ready || status === Image.Error)
                                previewColumn.pdfHoldSource = ""
                        }
                    }

                    // Warm the neighbouring pages into Qt's pixmap cache so
                    // flipping is a cache hit instead of another pdftoppm run.
                    // sourceSize must match pdfPreviewImage exactly -- it is
                    // part of the cache key, and a mismatch silently renders
                    // every page twice instead of caching anything.
                    Repeater {
                        model: pdfPreviewImage.visible ? [1, -1] : []
                        Image {
                            visible: false
                            asynchronous: true
                            sourceSize: pdfPreviewImage.sourceSize
                            source: {
                                var page = previewColumn.pdfPageIndex + modelData
                                if (page < 0 || page >= (previewColumn.pdfPreview.pageCount || 0))
                                    return ""
                                return "image://pdfpreview/"
                                    + encodeURIComponent(previewColumn.pdfPreview.localPath)
                                    + "?page=" + page
                            }
                        }
                    }

                    MouseArea {
                        anchors.fill: parent
                        visible: pdfPreviewImage.visible
                        acceptedButtons: Qt.NoButton
                        enabled: zoomControls.factor <= 1
                        onWheel: (wheel) => previewColumn.handlePdfWheel(wheel)
                    }

                    Row {
                        anchors.top: parent.top
                        anchors.right: parent.right
                        anchors.topMargin: 10
                        anchors.rightMargin: 10
                        spacing: 6
                        visible: pdfPreviewImage.visible && previewColumn.pdfPreview.pageCount > 1

                        Rectangle {
                            width: 26
                            height: 26
                            radius: 13
                            enabled: previewColumn.pdfPageIndex > 0
                            opacity: enabled ? 1 : 0.45
                            color: pdfPrevMouse.containsMouse
                                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.16)
                                : Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)

                            IconChevronUp {
                                anchors.centerIn: parent
                                size: 14
                                color: Theme.text
                            }

                            MouseArea {
                                id: pdfPrevMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                enabled: parent.enabled
                                onClicked: previewColumn.changePdfPage(-1)
                            }
                        }

                        Rectangle {
                            width: 26
                            height: 26
                            radius: 13
                            enabled: previewColumn.pdfPageIndex < previewColumn.pdfPreview.pageCount - 1
                            opacity: enabled ? 1 : 0.45
                            color: pdfNextMouse.containsMouse
                                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.16)
                                : Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)

                            IconChevronDown {
                                anchors.centerIn: parent
                                size: 14
                                color: Theme.text
                            }

                            MouseArea {
                                id: pdfNextMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                enabled: parent.enabled
                                onClicked: previewColumn.changePdfPage(1)
                            }
                        }
                    }

                    Text {
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 10
                        visible: pdfPreviewImage.visible && previewColumn.pdfPageLabel !== ""
                        text: previewColumn.pdfPageLabel
                        color: Theme.subtext
                        font.pointSize: Theme.fontSmall
                    }

                    Rectangle {
                        anchors.centerIn: parent
                        visible: (previewColumn.hasVisualPreview && visualPreview.status === Image.Loading)
                            || (pdfPreviewImage.visible && pdfPreviewImage.status === Image.Loading)
                        color: Qt.rgba(Theme.base.r, Theme.base.g, Theme.base.b, 0.72)
                        radius: Theme.radiusMedium
                        width: 170
                        height: 40

                        Text {
                            anchors.centerIn: parent
                            text: previewColumn.isPaginatedDoc ? ("Rendering " + previewColumn.docKindLabel + "...") : "Loading preview..."
                            color: Theme.text
                            font.pointSize: Theme.fontSmall
                        }
                    }

                    Column {
                        anchors.centerIn: parent
                        spacing: 8
                        visible: (previewColumn.hasVisualPreview && visualPreview.status === Image.Error)
                            || (pdfPreviewImage.visible && pdfPreviewImage.status === Image.Error)

                        Image {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 64; height: 64
                            source: Theme.fileIconSource((previewColumn.fileProps.iconName || (previewColumn.isPdf ? "application-pdf" : "x-office-document")), previewColumn.fileProps.name, 48, false)
                            sourceSize: Qt.size(64, 64)
                            asynchronous: true
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            text: previewColumn.isPaginatedDoc ? (previewColumn.docKindLabel + " preview could not be loaded") : "Preview could not be loaded"
                            color: Theme.subtext
                            font.pointSize: Theme.fontSmall
                        }
                    }

                    // Text preview
                    Flickable {
                        id: textPreviewFlick
                        anchors.fill: parent
                        anchors.margins: 6
                        visible: previewColumn.isText && !previewColumn.isTable && !previewColumn.hasVisualPreview
                            && !previewColumn.previewIsDir && !previewColumn.isPaginatedDoc && !previewColumn.isArchive
                        clip: true
                        interactive: true
                        boundsMovement: Flickable.StopAtBounds
                        boundsBehavior: Flickable.StopAtBounds
                        contentWidth: previewColumn.isMarkdown ? markdownWidth : Math.max(width, textArea.implicitWidth)
                        contentHeight: Math.max(height, textArea.implicitHeight)

                        // The width Markdown is laid out at, caught up once the
                        // panel stops resizing. Opening a split animates this
                        // column every frame, and each new width rebuilt the
                        // HTML (image limits) and re-laid out the whole
                        // document: long READMEs made the animation crawl.
                        property real markdownWidth: width
                        onWidthChanged: markdownSettle.restart()
                        Timer {
                            id: markdownSettle
                            interval: 150
                            onTriggered: textPreviewFlick.markdownWidth = textPreviewFlick.width
                        }

                        TextEdit {
                            id: textArea
                            objectName: "millerPreviewText"
                            Keys.onShortcutOverride: event => {
                                if (config.keyEventMatches("focus_previous_column", event.key, event.modifiers)) event.accepted = true
                            }
                            Keys.onPressed: event => {
                                if (config.keyEventMatches("focus_previous_column", event.key, event.modifiers)) {
                                    root.ensureCurrentColumnFocus()
                                    event.accepted = true
                                }
                            }
                            readOnly: true
                            selectByMouse: true
                            width: previewColumn.isMarkdown ? textPreviewFlick.markdownWidth : Math.max(implicitWidth, textPreviewFlick.width)
                            baseUrl: previewColumn.markdownBaseUrl
                            height: Math.max(implicitHeight, textPreviewFlick.height)
                            textFormat: previewColumn.textPreview.usesBat && previewColumn.textPreview.html !== ""
                                ? TextEdit.RichText
                                : TextEdit.PlainText
                            text: previewColumn.textPreview.error !== ""
                                ? previewColumn.textPreview.error
                                : (previewColumn.textPreview.isBinary
                                    ? "This file looks binary and cannot be previewed as text."
                                    : (previewColumn.textPreview.usesBat && previewColumn.textPreview.html !== ""
                                        ? (previewColumn.isMarkdown
                                            ? previewColumn.fitMarkdownImages(
                                                  previewColumn.textPreview.html,
                                                  textPreviewFlick.markdownWidth - 24)
                                            : previewColumn.textPreview.html)
                                        : previewColumn.textPreview.content))
                            color: Theme.text
                            wrapMode: previewColumn.isMarkdown ? TextEdit.WrapAtWordBoundaryOrAnywhere : TextEdit.NoWrap
                            font.family: previewColumn.isMarkdown ? Qt.application.font.family : "monospace"
                            font.pointSize: (Theme.fontSmall - 1) * zoomControls.factor

                            onCursorRectangleChanged: {
                                var r = cursorRectangle
                                var pad = 4
                                if (r.x - pad < textPreviewFlick.contentX)
                                    textPreviewFlick.contentX = Math.max(0, r.x - pad)
                                else if (r.x + r.width + pad > textPreviewFlick.contentX + textPreviewFlick.width)
                                    textPreviewFlick.contentX = Math.min(
                                        textPreviewFlick.contentWidth - textPreviewFlick.width,
                                        r.x + r.width + pad - textPreviewFlick.width)
                                if (r.y - pad < textPreviewFlick.contentY)
                                    textPreviewFlick.contentY = Math.max(0, r.y - pad)
                                else if (r.y + r.height + pad > textPreviewFlick.contentY + textPreviewFlick.height)
                                    textPreviewFlick.contentY = Math.min(
                                        textPreviewFlick.contentHeight - textPreviewFlick.height,
                                        r.y + r.height + pad - textPreviewFlick.height)
                            }
                        }

                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                        ScrollBar.horizontal: ScrollBar { policy: ScrollBar.AsNeeded }
                    }

                    CsvTable {
                        id: previewTable
                        objectName: "millerPreviewTable"
                        anchors.fill: parent
                        anchors.margins: 6
                        visible: previewColumn.isText && previewColumn.isTable && !previewColumn.hasVisualPreview
                            && !previewColumn.previewIsDir && !previewColumn.isPaginatedDoc && !previewColumn.isArchive
                        table: visible ? previewColumn.textPreview.table : ({})
                        fontSize: (Theme.fontSmall - 1) * zoomControls.factor
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 8
                        visible: textPreviewFlick.visible
                            && previewColumn.textPreview.error === ""
                            && !previewColumn.textPreview.isBinary
                            && !previewColumn.textPreview.usesBat
                            && !previewColumn.textHighlightAvailable
                        text: typeof runtimeFeatures !== "undefined" && runtimeFeatures ? runtimeFeatures.installHint("textHighlight") : ""
                        color: Theme.subtext
                        font.pointSize: Theme.fontSmall
                        wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                        horizontalAlignment: Text.AlignHCenter
                    }

                    Column {
                        anchors.centerIn: parent
                        spacing: 10
                        visible: previewColumn.isPaginatedDoc
                            && (!previewColumn.pdfPreviewAvailable || previewColumn.pdfPreview.error !== "")

                        Image {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 72; height: 72
                            source: Theme.fileIconSource((previewColumn.fileProps.iconName || (previewColumn.isPdf ? "application-pdf" : "x-office-document")), previewColumn.fileProps.name, 48, false)
                            sourceSize: Qt.size(72, 72)
                            asynchronous: true
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 220
                            text: previewColumn.pdfPreviewAvailable
                                ? (previewColumn.docKindLabel + " preview is unavailable for this file")
                                : (previewColumn.docKindLabel + " preview support is unavailable")
                            color: Theme.text
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            horizontalAlignment: Text.AlignHCenter
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 220
                            textFormat: Text.PlainText
                            text: previewColumn.pdfPreview.error !== ""
                                ? previewColumn.pdfPreview.error
                                : (typeof runtimeFeatures !== "undefined" && runtimeFeatures
                                    ? runtimeFeatures.installHint(previewColumn.isPdf ? "pdfPreview" : (previewColumn.docKindLabel === "DjVu" ? "djvuPreview" : "ebookPreview"))
                                    : "")
                            color: Theme.subtext
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            horizontalAlignment: Text.AlignHCenter
                        }
                    }

                    // Font preview
                    Flickable {
                        id: millerFontFlick
                        anchors.fill: parent
                        anchors.margins: 10
                        visible: previewColumn.isFont
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        contentWidth: width
                        contentHeight: millerFontColumn.implicitHeight

                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                        Column {
                            id: millerFontColumn
                            width: millerFontFlick.width
                            spacing: 10

                            Text {
                                width: parent.width
                                visible: !previewLoader.loading && !previewColumn.fontPreview.valid
                                textFormat: Text.PlainText
                                text: previewColumn.fontPreview.error || "Unable to load this font"
                                color: Theme.error
                                font.pointSize: Theme.fontSmall
                            }

                            Text {
                                width: parent.width
                                visible: previewColumn.fontPreview.valid
                                text: previewColumn.fontPreview.styleName && previewColumn.fontPreview.styleName !== ""
                                    ? (previewColumn.fontPreview.family + " — " + previewColumn.fontPreview.styleName)
                                    : (previewColumn.fontPreview.family || "")
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall
                                font.weight: Font.DemiBold
                                elide: Text.ElideRight
                            }

                            Repeater {
                                model: previewColumn.fontPreview.valid ? [12, 16, 22, 30] : []
                                delegate: Text {
                                    width: millerFontColumn.width
                                    text: "The quick brown fox jumps over the lazy dog"
                                    color: Theme.text
                                    font.family: previewColumn.fontPreview.family || ""
                                    font.styleName: previewColumn.fontPreview.styleName || ""
                                    font.weight: previewColumn.fontPreview.weight || Font.Normal
                                    font.italic: previewColumn.fontPreview.italic || false
                                    font.pointSize: modelData
                                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                }
                            }

                            Text {
                                width: parent.width
                                visible: previewColumn.fontPreview.valid
                                text: "ABCDEFGHIJKLMNOPQRSTUVWXYZ\nabcdefghijklmnopqrstuvwxyz\n0123456789"
                                color: Theme.text
                                font.family: previewColumn.fontPreview.family || ""
                                font.styleName: previewColumn.fontPreview.styleName || ""
                                font.weight: previewColumn.fontPreview.weight || Font.Normal
                                font.italic: previewColumn.fontPreview.italic || false
                                font.pointSize: 16
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: previewColumn.fontPreview.valid
                                text: "Glyphs & ligatures"
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall
                                font.weight: Font.DemiBold
                                topPadding: 4
                            }

                            Repeater {
                                model: previewColumn.fontPreview.valid
                                    ? [
                                        "~!@#$%^&* {} [] () I1l O0o",
                                        "!== \\\\ <= #{ -> ~@ |> 0x12",
                                        "|=>==<==>=|======|===|===>",
                                        "<---|--|--------|-<->--<-|",
                                        "[INFO] todo)) fixme))"
                                      ]
                                    : []
                                delegate: Text {
                                    width: millerFontColumn.width
                                    text: modelData
                                    color: Theme.text
                                    font.family: previewColumn.fontPreview.family || ""
                                    font.styleName: previewColumn.fontPreview.styleName || ""
                                    font.weight: previewColumn.fontPreview.weight || Font.Normal
                                    font.italic: previewColumn.fontPreview.italic || false
                                    font.pointSize: 14
                                    wrapMode: Text.NoWrap
                                }
                            }
                        }
                    }

                    // Fallback: icon for non-previewable files
                    Column {
                        anchors.centerIn: parent
                        spacing: 10
                        visible: !previewColumn.previewIsDir && !previewColumn.isArchive
                            && !previewColumn.hasVisualPreview && !previewColumn.isText
                            && !previewColumn.isPaginatedDoc && !previewColumn.isFont
                            && previewColumn.previewFilePath !== ""

                        Image {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 64; height: 64
                            source: previewColumn.fileProps.iconName
                                ? Theme.fileIconSource(previewColumn.fileProps.iconName, previewColumn.fileProps.name, 64, false)
                                : Theme.fileIconSource("text-x-generic", "", 48, false)
                            sourceSize: Qt.size(64, 64)
                            asynchronous: true
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 220
                            text: previewColumn.isAudio
                                ? "Audio preview is not available yet"
                                : (previewColumn.isVideo && !previewColumn.videoPreviewAvailable
                                    ? "Video preview support is unavailable"
                                    : "Preview not available")
                            color: Theme.text
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            horizontalAlignment: Text.AlignHCenter
                        }

                        Text {
                            anchors.horizontalCenter: parent.horizontalCenter
                            width: 220
                            text: previewColumn.isVideo && !previewColumn.videoPreviewAvailable
                                ? runtimeFeatures.installHint("videoPreview")
                                : "Open Quick Preview for a larger preview surface."
                            color: Theme.subtext
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            horizontalAlignment: Text.AlignHCenter
                        }
                    }

                    // Empty state
                    Text {
                        anchors.centerIn: parent
                        visible: previewColumn.previewFilePath === ""
                        text: "No selection"
                        color: Qt.rgba(Theme.subtext.r, Theme.subtext.g, Theme.subtext.b, 0.5)
                        font.pointSize: Theme.fontSmall
                    }
                }

                // Info bar at bottom
                Rectangle {
                    id: infoBar
                    width: parent.width
                    height: previewColumn.previewFilePath !== ""
                        ? Math.min(parent.height * 0.34, Math.max(54, infoBarContent.implicitHeight + 14))
                        : 0
                    visible: previewColumn.previewFilePath !== ""
                    color: Qt.rgba(Theme.base.r, Theme.base.g, Theme.base.b, 0.5)
                    border.width: 0

                    Rectangle {
                        anchors.top: parent.top
                        width: parent.width
                        height: 1
                        color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                    }

                    Flickable {
                        id: infoBarFlick
                        anchors.fill: parent
                        anchors.leftMargin: 6
                        anchors.rightMargin: 6
                        anchors.topMargin: 7
                        anchors.bottomMargin: 7
                        clip: true
                        interactive: contentHeight > height
                        boundsMovement: Flickable.StopAtBounds
                        boundsBehavior: Flickable.StopAtBounds
                        contentWidth: width
                        contentHeight: infoBarContent.implicitHeight

                        Column {
                            id: infoBarContent
                            width: infoBarFlick.width
                            spacing: 4

                            Text {
                                width: parent.width
                                text: previewColumn.previewFileName
                                color: Theme.text
                                font.pointSize: Theme.fontSmall
                                font.bold: true
                                elide: Text.ElideMiddle
                            }

                            Text {
                                width: parent.width
                                text: {
                                    var parts = []
                                    parts.push(previewColumn.detailKind)
                                    if (previewColumn.fileProps.sizeText)
                                        parts.push(previewColumn.fileProps.sizeText)
                                    if (previewColumn.previewIsDir && previewColumn.fileProps.contentText)
                                        parts.push(previewColumn.fileProps.contentText)
                                    if (previewColumn.pdfPageLabel !== "")
                                        parts.push(previewColumn.pdfPageLabel)
                                    if (previewColumn.fileProps.modified)
                                        parts.push(previewColumn.fileProps.modified)
                                    return parts.join(" \u00b7 ")
                                }
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: !!(previewColumn.fileProps.originalPath || previewColumn.fileProps.parentDir)
                                text: (previewColumn.fileProps.originalPath ? "Original Location: " : "Location: ")
                                    + (previewColumn.fileProps.originalPath || previewColumn.fileProps.parentDir || "")
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: !previewColumn.previewIsDir && !!previewColumn.fileProps.contentText
                                text: "Contents: " + previewColumn.fileProps.contentText
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: !!previewColumn.fileProps.deleted
                                text: "Deleted: " + previewColumn.fileProps.deleted
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Repeater {
                                model: previewColumn.metadataEntries

                                delegate: Text {
                                    width: infoBarContent.width
                                    text: modelData.label + ": " + modelData.value
                                    color: Theme.subtext
                                    font.pointSize: Theme.fontSmall - 1
                                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                                }
                            }

                            Text {
                                width: parent.width
                                visible: previewColumn.metadataHint !== ""
                                text: previewColumn.metadataHint
                                color: Theme.muted
                                font.pointSize: Theme.fontSmall - 1
                                font.italic: true
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: previewColumn.isText && previewColumn.textPreview.truncated
                                text: "Showing a shortened text preview for quick browsing."
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }

                            Text {
                                width: parent.width
                                visible: (previewColumn.previewIsDir || previewColumn.isArchive) && previewColumn.directoryPreview.truncated
                                text: "Only the first items are shown here."
                                color: Theme.subtext
                                font.pointSize: Theme.fontSmall - 1
                                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                            }
                        }

                        ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }
                    }
                }
            }
        }
    }

    Component { id: gitModifiedIcon;   IconGitModified   { size: 10 } }
    Component { id: gitStagedIcon;     IconGitStaged     { size: 10 } }
    Component { id: gitUntrackedIcon;  IconGitUntracked  { size: 10 } }
    Component { id: gitDeletedIcon;    IconGitDeleted    { size: 10 } }
    Component { id: gitRenamedIcon;    IconGitRenamed    { size: 10 } }
    Component { id: gitConflictedIcon; IconGitConflicted { size: 10 } }
    Component { id: gitIgnoredIcon;    IconGitIgnored    { size: 10 } }
    Component { id: gitDirtyIcon;      IconGitDirty      { size: 10 } }
}
