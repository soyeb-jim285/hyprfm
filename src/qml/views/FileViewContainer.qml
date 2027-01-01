import QtQuick
import HyprFM

Item {
    id: root

    // "grid" | "detailed" | "miller"
    property string viewMode: "grid"
    property var fileModel: null
    property var folderFilterModel: null
    property bool folderFilterEnabled: true
    property bool folderFilterOpen: false
    readonly property bool folderFilterActive: folderFilterOpen && !!folderFilterModel && folderFilterModel.searchQuery !== ""
    readonly property bool editingFolderFilter: folderFilterOpen && filterInput.activeFocus
    readonly property var displayedModel: folderFilterActive ? folderFilterModel : fileModel
    property string currentPath: ""
    // Why the folder could not be listed; shown instead of an empty view (#74).
    property string loadError: ""
    // The sort applied to the model, which the host owns (a tab, or the file
    // picker). The detailed view's header shows it; a click on the header
    // comes back out through sortRequested.
    property string sortBy: "name"
    property bool sortAscending: true
    // How much wider this view will be once a running pane animation ends
    // (negative when it is shrinking). The grid is laid out at that width
    // and clipped by the pane, so its columns do not reflow every frame.
    property real settledWidthOffset: 0

    signal fileActivated(string filePath, bool isDirectory)
    signal openInNewTabRequested(string path)
    signal contextMenuRequested(string filePath, bool isDirectory, point position)
    signal selectionChanged()
    signal interactionStarted()
    signal transferRequested(var paths, string destinationPath, bool moveOperation)
    signal sortRequested(string column, bool ascending)

    // Each view is built the first time it is shown and kept after that, so
    // switching back is instant. Building all three at startup cost the time
    // of two views nobody was looking at. Null until built.
    readonly property var gridViewItem: gridLoader.item
    readonly property var detailedViewItem: detailedLoader.item
    readonly property var millerViewItem: millerLoader.item
    property bool secondaryPane: false

    function clamp(value, lo, hi) {
        return Math.max(lo, Math.min(hi, value))
    }

    // Zoom is persisted in sessionState. A view takes the saved value when it
    // is built and writes back what it actually accepted, since views clamp:
    // an out-of-range or negative value in session.json would otherwise be
    // shown corrected but never fixed on disk. Values of 0 mean "nothing
    // saved", so the view keeps its own default. After that the views follow
    // sessionState (the settings panel writes it directly) and feed it; this
    // cannot ping-pong, because assigning a value a view already holds emits
    // nothing and the clamp is idempotent. It also keeps both split panes at
    // the same zoom, which is what the single saved value always meant.
    function applyZoom() {
        const grid = root.gridViewItem
        const detailed = root.detailedViewItem
        const miller = root.millerViewItem
        if (grid && sessionState.gridColumns > 0)
            grid.columnCount = clamp(sessionState.gridColumns, grid.minColumns, grid.maxColumns)
        if (detailed && sessionState.rowHeightDetailed > 0)
            detailed.rowHeight = clamp(sessionState.rowHeightDetailed,
                                       detailed.minRowHeight, detailed.maxRowHeight)
        if (miller && sessionState.rowHeightMiller > 0)
            miller.rowHeight = clamp(sessionState.rowHeightMiller,
                                     miller.minRowHeight, miller.maxRowHeight)
    }

    Connections {
        target: sessionState
        function onGridColumnsChanged() { root.applyZoom() }
        function onRowHeightDetailedChanged() { root.applyZoom() }
        function onRowHeightMillerChanged() { root.applyZoom() }
    }

    function activeView() {
        if (viewMode === "grid") return gridViewItem
        if (viewMode === "miller") return millerViewItem
        return detailedViewItem
    }

    property var pendingSelection: null
    onCurrentPathChanged: {
        closeFolderFilter()
        if (pendingSelection && pendingSelection.destination !== currentPath)
            pendingSelection = null
    }
    function restoreSelection(paths, cursorPath, destination) {
        pendingSelection = {paths: paths, cursor: cursorPath, destination: destination}
        Qt.callLater(applyPendingSelection)
    }
    function applyPendingSelection() {
        const pending = pendingSelection
        const view = activeView()
        if (!pending || !view || !fileModel || fileModel.isLoading) return
        if (fileModel.rootPath !== undefined && fileModel.rootPath !== pending.destination) return
        if (view.rowForPath && view.restoreSelection) {
            var indices = []
            for (var i = 0; i < pending.paths.length; ++i) {
                const row = view.rowForPath(pending.paths[i])
                if (row >= 0) indices.push(row)
            }
            view.restoreSelection(indices, view.rowForPath(pending.cursor))
        }
        pendingSelection = null
    }
    Connections {
        target: root.fileModel
        ignoreUnknownSignals: true
        function onModelReset() { Qt.callLater(root.applyPendingSelection) }
        function onIsLoadingChanged() { Qt.callLater(root.applyPendingSelection) }
    }

    function selectAll() {
        const view = activeView()
        if (view)
            view.selectAll()
    }

    // Only a shown view has a model, and focusPath ignores a view without
    // one, so this only ever reaches the view on screen.
    function focusPath(path, reveal) {
        const view = activeView()
        if (view)
            view.focusPath(path, reveal)
    }

    onFileModelChanged: closeFolderFilter()
    onFolderFilterEnabledChanged: if (!folderFilterEnabled) closeFolderFilter()

    function handleFilterKey(event) {
        if (!folderFilterEnabled || !folderFilterModel || !fileModel)
            return
        if (event.key === Qt.Key_Escape && folderFilterOpen) {
            closeFolderFilter(true)
            event.accepted = true
            return
        }
        if ((event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier))
                || !event.text || /[\x00-\x1f\x7f]/.test(event.text)
                || (event.key === Qt.Key_Space && !folderFilterOpen))
            return
        if (!folderFilterOpen) {
            folderFilterModel.switchSourceModel(fileModel)
            folderFilterOpen = true
        }
        filterInput.forceActiveFocus()
        filterInput.insert(filterInput.length, event.text)
        filterInput.cursorPosition = filterInput.length
        event.accepted = true
    }

    function updateFolderFilter(query) {
        if (!folderFilterModel || folderFilterModel.searchQuery === query)
            return
        // The row indices refer to a different model at either end of the filter.
        const view = activeView()
        if (view && view.clearSelection && (query === "" || folderFilterModel.searchQuery === ""))
            view.clearSelection()
        folderFilterModel.searchQuery = query
        selectionChanged()
    }

    function closeFolderFilter(refocus) {
        if (!folderFilterOpen)
            return
        filterInput.clear()
        folderFilterOpen = false
        const view = refocus ? activeView() : null
        if (view)
            view.forceActiveFocus()
    }

    function focusFirstFilteredFile() {
        if (displayedModel && displayedModel.rowCount() > 0) {
            const firstPath = displayedModel.filePath
                ? displayedModel.filePath(0)
                : (displayedModel.data(displayedModel.index(0, 0), 258) || "")
            focusPath(firstPath, true)
        }
    }

    Rectangle {
        id: folderFilterBar
        anchors.top: parent.top
        anchors.right: parent.right
        width: Math.min(parent.width, 380)
        height: visible ? Math.max(34, Math.ceil(Theme.fontNormal * 4 / 3) + 14) : 0
        visible: root.folderFilterOpen
        color: Theme.surface
        radius: Theme.radiusSmall
        border.color: filterInput.activeFocus ? Theme.accent : Theme.overlay

        IconSearch {
            id: filterIcon
            anchors.left: parent.left
            anchors.leftMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            size: 16
            color: Theme.accent
        }
        TextInput {
            id: filterInput
            objectName: "folderFilterInput"
            Accessible.name: qsTr("Filter filenames")
            anchors.left: filterIcon.right
            anchors.right: clearFilter.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.leftMargin: 8
            anchors.rightMargin: 3
            verticalAlignment: TextInput.AlignVCenter
            font.pointSize: Theme.fontNormal
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.base
            clip: true
            onTextChanged: root.updateFolderFilter(text)
            onActiveFocusChanged: if (activeFocus) root.interactionStarted()
            Keys.onEscapePressed: root.closeFolderFilter(true)
            Keys.onDownPressed: root.focusFirstFilteredFile()
            Keys.onReturnPressed: root.focusFirstFilteredFile()
            Keys.onEnterPressed: root.focusFirstFilteredFile()

            Text {
                anchors.fill: parent
                visible: filterInput.text === ""
                text: qsTr("Filter filenames…")
                color: Theme.muted
                font: filterInput.font
                verticalAlignment: Text.AlignVCenter
            }
        }
        HoverRect {
            id: clearFilter
            anchors.right: parent.right
            anchors.rightMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            width: 26
            height: 26
            tooltip: qsTr("Clear filter (Esc)")
            onClicked: root.closeFolderFilter(true)
            IconX {
                anchors.centerIn: parent
                size: 14
                color: Theme.subtext
            }
        }
    }

    Loader {
        id: gridLoader
        anchors.left: parent.left
        anchors.top: folderFilterBar.bottom
        anchors.bottom: parent.bottom
        width: Math.max(0, parent.width + root.settledWidthOffset)
        active: root.viewMode === "grid" || item !== null
        sourceComponent: Component {
            FileGridView {
                property bool zoomReady: false
                visible: root.viewMode === "grid"
                model: visible ? root.displayedModel : null
                literalHighlight: root.folderFilterActive
                currentPath: root.currentPath

                onFileActivated: (fp, isDir) => root.fileActivated(fp, isDir)
                onOpenInNewTabRequested: path => root.openInNewTabRequested(path)
                onFilterKeyPressed: event => root.handleFilterKey(event)
                onContextMenuRequested: (fp, isDir, pos) => root.contextMenuRequested(fp, isDir, pos)
                onSelectedIndicesChanged: root.selectionChanged()
                onInteractionStarted: root.interactionStarted()
                onTransferRequested: (paths, destinationPath, moveOperation) => root.transferRequested(paths, destinationPath, moveOperation)
                onColumnCountChanged: if (zoomReady) sessionState.gridColumns = columnCount

                Component.onCompleted: {
                    if (sessionState.gridColumns > 0)
                        columnCount = root.clamp(sessionState.gridColumns, minColumns, maxColumns)
                    sessionState.gridColumns = columnCount
                    zoomReady = true
                }
            }
        }
    }

    Loader {
        id: detailedLoader
        anchors.fill: parent
        anchors.topMargin: folderFilterBar.height
        active: root.viewMode === "detailed" || item !== null
        sourceComponent: Component {
            FileDetailedView {
                property bool zoomReady: false
                visible: root.viewMode === "detailed"
                viewModel: visible ? root.displayedModel : null
                folderCountModel: visible ? root.fileModel : null
                literalHighlight: root.folderFilterActive
                currentPath: root.currentPath

                sortColumn: root.sortBy
                sortAscending: root.sortAscending

                onFileActivated: (fp, isDir) => root.fileActivated(fp, isDir)
                onOpenInNewTabRequested: path => root.openInNewTabRequested(path)
                onFilterKeyPressed: event => root.handleFilterKey(event)
                onContextMenuRequested: (fp, isDir, pos) => root.contextMenuRequested(fp, isDir, pos)
                onSortRequested: (col, asc) => root.sortRequested(col, asc)
                onSelectedIndicesChanged: root.selectionChanged()
                onInteractionStarted: root.interactionStarted()
                onTransferRequested: (paths, destinationPath, moveOperation) => root.transferRequested(paths, destinationPath, moveOperation)
                onRowHeightChanged: if (zoomReady) sessionState.rowHeightDetailed = rowHeight

                Component.onCompleted: {
                    if (sessionState.rowHeightDetailed > 0)
                        rowHeight = root.clamp(sessionState.rowHeightDetailed, minRowHeight, maxRowHeight)
                    sessionState.rowHeightDetailed = rowHeight
                    zoomReady = true
                }
            }
        }
    }

    Loader {
        id: millerLoader
        anchors.fill: parent
        anchors.topMargin: folderFilterBar.height
        active: root.viewMode === "miller" || item !== null
        sourceComponent: Component {
            FileMillerView {
                secondaryPane: root.secondaryPane
                editingFolderFilter: root.editingFolderFilter
                property bool zoomReady: false
                visible: root.viewMode === "miller"
                fileModel: visible ? root.displayedModel : null
                literalHighlight: root.folderFilterActive
                currentPath: root.currentPath

                onFileActivated: (fp, isDir) => root.fileActivated(fp, isDir)
                onOpenInNewTabRequested: path => root.openInNewTabRequested(path)
                onFilterKeyPressed: event => root.handleFilterKey(event)
                onContextMenuRequested: (fp, isDir, pos) => root.contextMenuRequested(fp, isDir, pos)
                onSelectionChanged: root.selectionChanged()
                onInteractionStarted: root.interactionStarted()
                onTransferRequested: (paths, destinationPath, moveOperation) => root.transferRequested(paths, destinationPath, moveOperation)
                onRowHeightChanged: if (zoomReady) sessionState.rowHeightMiller = rowHeight

                Component.onCompleted: {
                    if (sessionState.rowHeightMiller > 0)
                        rowHeight = root.clamp(sessionState.rowHeightMiller, minRowHeight, maxRowHeight)
                    sessionState.rowHeightMiller = rowHeight
                    zoomReady = true
                }
            }
        }
    }

    Text {
        objectName: "loadErrorText"
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 420)
        visible: root.loadError !== ""
        text: root.loadError
        color: Theme.subtext
        font.pointSize: Theme.fontNormal
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
    }
}
