import QtQuick
import HyprFM

FileDetailedView {
    id: pane
    property bool zoomReady: false
    visible: paneHost.effectiveMode === "detailed"
    viewModel: visible ? paneHost.displayedModel : null
    folderCountModel: visible ? paneHost.fileModel : null
    literalHighlight: paneHost.folderFilterActive
    currentPath: paneHost.currentPath
    sortColumn: paneHost.sortBy
    sortAscending: paneHost.sortAscending
    onFileActivated: (fp, isDir) => paneHost.fileActivated(fp, isDir)
    onOpenInNewTabRequested: path => paneHost.openInNewTabRequested(path)
    onFilterKeyPressed: event => paneHost.handleFilterKey(event)
    onContextMenuRequested: (fp, isDir, pos) => paneHost.contextMenuRequested(fp, isDir, pos)
    onSortRequested: (col, asc) => paneHost.sortRequested(col, asc)
    onSelectedIndicesChanged: paneHost.selectionChanged()
    onInteractionStarted: paneHost.interactionStarted()
    onTransferRequested: (paths, destinationPath, moveOperation) =>
        paneHost.transferRequested(paths, destinationPath, moveOperation)
    onRowHeightChanged: if (zoomReady) sessionState.rowHeightDetailed = rowHeight
    function applyZoom() {
        if (sessionState.rowHeightDetailed > 0)
            rowHeight = paneHost.clamp(sessionState.rowHeightDetailed, minRowHeight, maxRowHeight)
    }
    Connections {
        target: sessionState
        function onRowHeightDetailedChanged() { pane.applyZoom() }
    }
    Component.onCompleted: {
        applyZoom()
        sessionState.rowHeightDetailed = rowHeight
        zoomReady = true
    }
}
