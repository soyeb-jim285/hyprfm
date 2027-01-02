import QtQuick
import HyprFM

FileMillerView {
    secondaryPane: paneHost.secondaryPane
    editingFolderFilter: paneHost.editingFolderFilter
    property bool zoomReady: false
    visible: paneHost.viewMode === "miller"
    fileModel: visible ? paneHost.displayedModel : null
    literalHighlight: paneHost.folderFilterActive
    currentPath: paneHost.currentPath
    onFileActivated: (fp, isDir) => paneHost.fileActivated(fp, isDir)
    onOpenInNewTabRequested: path => paneHost.openInNewTabRequested(path)
    onFilterKeyPressed: event => paneHost.handleFilterKey(event)
    onContextMenuRequested: (fp, isDir, pos) => paneHost.contextMenuRequested(fp, isDir, pos)
    onSelectionChanged: paneHost.selectionChanged()
    onInteractionStarted: paneHost.interactionStarted()
    onTransferRequested: (paths, destinationPath, moveOperation) =>
        paneHost.transferRequested(paths, destinationPath, moveOperation)
    onRowHeightChanged: if (zoomReady) sessionState.rowHeightMiller = rowHeight
    Component.onCompleted: {
        if (sessionState.rowHeightMiller > 0)
            rowHeight = paneHost.clamp(sessionState.rowHeightMiller, minRowHeight, maxRowHeight)
        sessionState.rowHeightMiller = rowHeight
        zoomReady = true
    }
}
