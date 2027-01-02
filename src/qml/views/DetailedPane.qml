import QtQuick
import HyprFM

FileDetailedView {
    property bool zoomReady: false
    visible: paneHost.viewMode === "detailed"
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
    Component.onCompleted: {
        if (sessionState.rowHeightDetailed > 0)
            rowHeight = paneHost.clamp(sessionState.rowHeightDetailed, minRowHeight, maxRowHeight)
        sessionState.rowHeightDetailed = rowHeight
        zoomReady = true
    }
}
