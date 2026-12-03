import QtQuick
import QtQml
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import QtQuick.Window
import HyprFM
import "components" as Components
import Quill as Q

ApplicationWindow {
    id: root
    width: 1024
    height: 768
    minimumWidth: 760
    minimumHeight: 520
    visibility: Window.Windowed
    title: "HyprFM"
    color: "transparent"
    flags: Qt.platform.os === "linux" && runtimeFeatures.useIntegratedWindowControls
        ? (Qt.Window | Qt.FramelessWindowHint) : Qt.Window

    readonly property bool useIntegratedWindowControls: Qt.platform.os === "linux"
        && config.showWindowControls

    property bool primaryPaneIsRecents: false
    property bool secondaryPaneIsRecents: false
    property bool primaryPaneSearchMode: false
    property bool secondaryPaneSearchMode: false
    property bool primaryPaneFilterPanelOpen: false
    property bool secondaryPaneFilterPanelOpen: false
    readonly property bool isRecentsView: activePane === "secondary"
        ? secondaryPaneIsRecents
        : primaryPaneIsRecents
    property var deleteConfirmPaths: []
    // A custom action waiting on the "that is a lot of processes" confirmation.
    property var pendingCustomAction: ({ name: "", command: "", paths: [] })
    property string runCandidatePath: ""
    property var pendingCloudCallbacks: []
    property var transferConflictItems: []
    property var transferResolvedItems: []
    property int transferConflictIndex: -1
    property bool transferMoveOperation: false
    property bool transferClearClipboardOnSuccess: false
    property string transferDestinationPath: ""
    property var transferReservedTargets: ({})
    property bool paneFocusScheduled: false
    // Archive being unlocked right now; {path, dest}. dest is empty when the
    // password only feeds the preview (QuickPreview refresh).
    property var passwordDialogContext: null
    readonly property string unifiedTrashPath: "trash:///"
    readonly property bool isTrashView: fileOps.isTrashPath(panePath(activePane))
    readonly property bool isRemoteView: fileOps.isRemotePath(panePath(activePane))

    // ── Sync fsModel when active tab changes; quit on last tab closed ───────
    Connections {
        target: tabModel
        function onActiveIndexChanged() {
            if (tabModel.activeTab) {
                root.activePane = "primary"
                root.primaryPaneIsRecents = false
                root.secondaryPaneIsRecents = false
                root.clearPaneSearch("primary")
                root.clearPaneSearch("secondary")
                fsModel.setRootPath(tabModel.activeTab.currentPath)
                root.syncMillerParentModel(tabModel.activeTab.currentPath)
                if (tabModel.activeTab.splitViewEnabled)
                    splitFsModel.setRootPath(tabModel.activeTab.secondaryCurrentPath)
                root.applyFolderSort(tabModel.activeTab.currentPath)
                root.applyActiveTabSort()
                root.scheduleActivePaneFocus()
            }
        }
        function onLastTabClosed() {
            Qt.quit()
        }
    }

    Connections {
        target: tabModel.activeTab ?? null
        ignoreUnknownSignals: true
        function onCurrentPathChanged() {
            if (tabModel.activeTab) {
                fsModel.setRootPath(tabModel.activeTab.currentPath)
                root.syncMillerParentModel(tabModel.activeTab.currentPath)
                root.setPaneRecents("primary", false)
                root.clearPaneSearch("primary")
                root.applyFolderSort(tabModel.activeTab.currentPath)
                root.scheduleActivePaneFocus()
            }
        }
        function onSecondaryCurrentPathChanged() {
            if (tabModel.activeTab) {
                splitFsModel.setRootPath(tabModel.activeTab.secondaryCurrentPath)
                root.setPaneRecents("secondary", false)
                root.clearPaneSearch("secondary")
                root.scheduleActivePaneFocus()
            }
        }
        function onSortChanged() {
            root.applyActiveTabSort()
        }
        function onViewModeChanged() {
            if (tabModel.activeTab)
                root.syncMillerParentModel(tabModel.activeTab.currentPath)
            root.scheduleActivePaneFocus()
        }
        function onSplitViewEnabledChanged() {
            if (!tabModel.activeTab)
                return

            if (tabModel.activeTab.splitViewEnabled) {
                splitFsModel.setRootPath(tabModel.activeTab.secondaryCurrentPath)
                root.applyActiveTabSort()
                root.scheduleActivePaneFocus()
                return
            }

            if (root.activePane === "secondary")
                root.activePane = "primary"
            root.updateSelectionStatus()
        }
    }

    Connections {
        target: config

        // A config.toml that fails to parse used to be a silent qWarning;
        // show it, since every key silently keeps its previous value.
        function onConfigErrorChanged() {
            if (config.configError)
                toast.show(config.configError, "error")
        }

        function onConfigChanged() {
            root.sidebarVisible = config.sidebarVisible && !root.windowTooNarrowForSidebar
            root.sidebarWaitingForWidth = config.sidebarVisible && root.windowTooNarrowForSidebar
            root.sidebarWidth = config.sidebarWidth
            // Re-resolve sort in case the default or remember toggle changed.
            if (tabModel.activeTab) {
                root.applyFolderSort(tabModel.activeTab.currentPath)
                root.applyActiveTabSort()
            }
        }
    }

    // Force initial load after QML is fully set up
    Component.onCompleted: {
        if (config.configError)
            toast.show(config.configError, "error")
        if (tabModel.activeTab) {
            fsModel.setRootPath(tabModel.activeTab.currentPath)
            if (tabModel.activeTab.splitViewEnabled)
                splitFsModel.setRootPath(tabModel.activeTab.secondaryCurrentPath)
            root.syncMillerParentModel(tabModel.activeTab.currentPath)
            root.applyFolderSort(tabModel.activeTab.currentPath)
            root.applyActiveTabSort()
        }

        root.scheduleActivePaneFocus()
        missingDepsStartupTimer.start()
    }

    Components.QuillThemeBinding {}

    onActiveChanged: {
        if (active)
            root.scheduleActivePaneFocus()
    }

    // ── Sidebar visibility (local property; config.sidebarVisible is read-only) ─
    property bool sidebarVisible: config.sidebarVisible
    property int sidebarWidth: config.sidebarWidth

    // Below sidebar_auto_hide_width the sidebar folds away by itself, and comes
    // back when the window grows again - unless the user has since decided for
    // themselves, which toggleSidebar() records.
    //
    // The comparison is the only thing that runs while a window is being
    // dragged; it is a binding on one boolean, so the handler below only fires
    // on the two frames where the window actually crosses the threshold.
    readonly property bool windowTooNarrowForSidebar:
        config.sidebarAutoHideWidth > 0 && width > 0 && width < config.sidebarAutoHideWidth
    property bool sidebarWaitingForWidth: false

    onWindowTooNarrowForSidebarChanged: {
        if (windowTooNarrowForSidebar) {
            if (root.sidebarVisible) {
                root.sidebarVisible = false
                root.sidebarWaitingForWidth = true
            }
        } else if (root.sidebarWaitingForWidth) {
            root.sidebarVisible = true
            root.sidebarWaitingForWidth = false
        }
    }

    // Every toggle goes through here: a deliberate choice outranks the width
    // rule, so the sidebar stays as the user left it until they cross the
    // threshold again.
    function toggleSidebar() {
        root.sidebarVisible = !root.sidebarVisible
        root.sidebarWaitingForWidth = false
    }

    // ── Built-in terminal panels: one per pane ─────────────────────────────
    // Each pane has its own panel under its file view (PaneTerminal), so split
    // panes in different folders each get a shell in their own folder. F4 and
    // Open in Terminal act on the active pane; clicking into a pane's terminal
    // makes that pane active.
    // Set by main.cpp in builds with HYPRFM_TERMINAL; tests leave it unset.
    readonly property bool builtinTerminalAvailable:
        typeof hyprfmBuiltinTerminal !== "undefined" && hyprfmBuiltinTerminal

    function paneTerminal(pane) {
        if (pane === "secondary")
            return secondaryPaneLoader.item ? secondaryPaneLoader.item.paneTerminal : null
        return primaryPaneTerminal
    }

    // The pane whose terminal has keyboard focus, or "".
    function terminalFocusPane() {
        for (const pane of ["primary", "secondary"]) {
            const holder = root.paneTerminal(pane)
            if (holder && holder.terminal && holder.terminal.activeFocus)
                return pane
        }
        return ""
    }

    function toggleTerminalPanel() {
        const pane = root.activePane
        const holder = root.paneTerminal(pane)
        if (holder && holder.open)
            root.closeTerminalPanel(pane)
        else
            root.openTerminalPanel(root.isLocalPath(root.panePath(pane)) ? root.panePath(pane) : fsModel.homePath(), pane)
    }

    // Shows a pane's panel (the active pane's by default). A new shell starts
    // in `path` (or that pane's folder); a running one is taken to `path` if
    // it is at its prompt.
    function openTerminalPanel(path, pane) {
        if (!root.builtinTerminalAvailable)
            return
        pane = pane || root.activePane
        if (pane === "secondary" && !root.splitViewEnabled())
            pane = "primary"
        const holder = root.paneTerminal(pane)
        if (!holder)
            return
        holder.created = true
        holder.open = true
        var view = holder.terminal
        if (!view.running) {
            var dir = path || root.panePath(pane)
            view.workingDirectory = root.isLocalPath(dir) ? dir : ""
            view.start()
        } else if (path) {
            view.changeDirectory(path)
        }
        root.activatePaneKeepingFocus(pane)
        view.forceActiveFocus()
    }

    function closeTerminalPanel(pane) {
        const holder = root.paneTerminal(pane || root.activePane)
        if (holder)
            holder.open = false
        root.scheduleActivePaneFocus()
    }

    // The last shell of a pane's panel exited: the panel goes (and a later
    // F4 starts a fresh one).
    function paneTerminalFinished(pane) {
        root.closeTerminalPanel(pane)
        // Not from inside the shell's own signal.
        Qt.callLater(() => {
            const holder = root.paneTerminal(pane)
            if (holder)
                holder.created = false
        })
    }

    function confirmTerminalPaste(view, text) {
        root.pendingTerminalPasteView = view
        root.pendingTerminalPaste = text
        root.openDialog(terminalPasteConfirmDialogLoader)
    }

    // Focus moving into a pane's terminal makes that pane the active one,
    // without handing focus back to its file view.
    function activatePaneKeepingFocus(pane) {
        if (pane === "secondary" && !root.splitViewEnabled())
            return
        if (root.activePane === pane)
            return
        root.activePane = pane
        root.updateSelectionStatus()
    }
    onActiveFocusItemChanged: {
        const pane = root.terminalFocusPane()
        if (pane)
            root.activatePaneKeepingFocus(pane)
    }

    function otherTerminalItems() {
        if (!root.builtinTerminalAvailable)
            return []
        return [{ text: config.builtinTerminal ? "Open in External Terminal" : "Open in Built-in Terminal",
                  shortcut: "", action: "terminal_other" }]
    }

    // Open in Terminal, from every menu and the shortcut. `other` picks the
    // kind the setting does not, for the second menu entry.
    function openTerminalAt(path, other) {
        if (root.isComputerPath(path)) return
        if (root.builtinTerminalAvailable && config.builtinTerminal !== !!other)
            root.openTerminalPanel(path)
        else
            fileOps.openInTerminal(path)
    }

    readonly property int minSidebarWidth: 160
    readonly property int maxSidebarWidth: 480
    property bool sidebarResizeActive: false
    property real sidebarResizeStartGlobalX: 0
    property int sidebarResizeStartWidth: 0

    // ── Search state ──────────────────────────────────────────────────────────
    property string debouncePane: "primary"
    property string debounceQuery: ""

    // One declared timer for the recursive-search debounce. It used to be a
    // Timer compiled from a string with Qt.createQmlObject on every keystroke,
    // and the last one of each search was never destroyed.
    Timer {
        id: searchDebounce
        interval: 500
        onTriggered: root.triggerRecursiveSearch(root.debouncePane, root.debounceQuery)
    }
    property string activePane: "primary"
    readonly property bool searchMode: paneSearchMode(activePane)
    property real splitTransitionProgress: splitViewEnabled() ? 1 : 0
    readonly property bool splitViewPresented: splitViewEnabled() || splitTransitionProgress > 0.001

    Behavior on splitTransitionProgress {
        NumberAnimation {
            duration: Theme.animDurationSlow
            easing.type: Theme.animEasingTransition; easing.bezierCurve: Theme.animBezierCurve
        }
    }

    // ── Selection state for StatusBar ────────────────────────────────────────
    property int currentSelectedCount: 0
    property string currentSelectedSize: ""
    property bool currentSelectedSizePending: false
    property int currentSelectedSizeRequestId: -1

    function splitViewEnabled() {
        return tabModel.activeTab ? tabModel.activeTab.splitViewEnabled : false
    }

    // Focus requests are held off while the path bar is open; hand focus
    // back to the pane once it closes (Esc, Enter, or a click elsewhere).
    Connections {
        target: toolbar
        function onPathEditingChanged() {
            if (!toolbar.pathEditing)
                root.scheduleActivePaneFocus()
        }
    }

    // Bumped on every bookmark change, including a config reload that swaps
    // one split for another without changing the count.
    property int bookmarksRevision: 0
    Connections {
        target: bookmarks
        function onBookmarksChanged() { root.bookmarksRevision++ }
        function onModelReset() { root.bookmarksRevision++ }
    }
    readonly property bool activeSplitUnsaved: {
        var tab = tabModel.activeTab
        root.bookmarksRevision
        if (!tab || !tab.splitViewEnabled || tab.currentPath === tab.secondaryCurrentPath)
            return false
        return !bookmarks.containsSplit(tab.currentPath, tab.secondaryCurrentPath,
                                        root.isSplitHorizontal ? "horizontal" : "vertical")
    }

    readonly property bool isSplitHorizontal: {
        var orient = (tabModel.activeTab && tabModel.activeTab.splitOrientation)
            ? tabModel.activeTab.splitOrientation
            : (config.splitOrientation || "vertical")
        return orient.toLowerCase() === "horizontal"
    }

    function toggleSplitOrientation() {
        if (!tabModel.activeTab) return
        // From the effective orientation: a tab with none set follows the
        // config default, which may already be horizontal.
        tabModel.activeTab.splitOrientation = root.isSplitHorizontal ? "vertical" : "horizontal"
    }

    function toggleSplitInOrientation(orientation) {
        if (!tabModel.activeTab)
            return
        if (tabModel.activeTab.splitViewEnabled &&
                (root.isSplitHorizontal ? "horizontal" : "vertical") === orientation) {
            root.toggleSplitView()
            return
        }
        tabModel.activeTab.splitOrientation = orientation
        if (!tabModel.activeTab.splitViewEnabled)
            root.toggleSplitView()
    }

    function paneBaseModel(pane) {
        return pane === "secondary" ? splitFsModel : fsModel
    }

    function clampedSidebarWidth(width) {
        return Math.max(minSidebarWidth, Math.min(maxSidebarWidth, Math.round(width)))
    }

    function panePath(pane) {
        if (!tabModel.activeTab)
            return fsModel.homePath()

        return pane === "secondary"
            ? tabModel.activeTab.secondaryCurrentPath
            : tabModel.activeTab.currentPath
    }

    function isComputerPath(path) {
        return /^computer:\/*$/i.test(path || "")
    }

    function paneIsComputer(pane) {
        return !paneIsRecents(pane) && !paneShowsSearchResults(pane) && isComputerPath(panePath(pane))
    }

    function pathDisplayName(path) {
        if (!path)
            return ""
        if (isComputerPath(path)) return "Computer"

        if (fileOps.isTrashPath(path)) {
            var trashPath = path.length > 9 && path.endsWith("/") ? path.slice(0, -1) : path
            if (trashPath === unifiedTrashPath || trashPath === unifiedTrashPath.slice(0, -1))
                return "Trash"
            var trashIndex = trashPath.lastIndexOf("/")
            return decodeURIComponent(trashIndex >= 0 ? trashPath.substring(trashIndex + 1) : trashPath)
        }

        if (fileOps.isRemotePath(path)) {
            var remotePath = path.split("?")[0]
            if (remotePath.length > 1 && remotePath.endsWith("/"))
                remotePath = remotePath.slice(0, -1)
            var remoteIndex = remotePath.lastIndexOf("/")
            var remoteName = remoteIndex >= 0 ? remotePath.substring(remoteIndex + 1) : ""
            if (remoteName !== "")
                return decodeURIComponent(remoteName)
            var hostMatch = path.match(/^[^:]+:\/\/([^/]+)/)
            return hostMatch && hostMatch.length > 1 ? hostMatch[1] : path
        }

        if (path === "/")
            return "/"

        var localPath = path.length > 1 && path.endsWith("/") ? path.slice(0, -1) : path
        var slashIndex = localPath.lastIndexOf("/")
        return slashIndex >= 0 ? (localPath.substring(slashIndex + 1) || "/") : localPath
    }

    function paneDisplayName(pane) {
        if (root.paneIsRecents(pane))
            return "Recents"

        return root.pathDisplayName(root.panePath(pane))
    }

    component SplitPaneHeader: Item {
        id: splitPaneHeader

        property string title: ""
        property bool activePaneHeader: false
        // A press on the header bar makes its pane the active one.
        signal activated()

        Layout.fillWidth: true
        Layout.preferredHeight: 34

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
            onPressed: splitPaneHeader.activated()
        }

        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusMedium
            color: Qt.rgba(Theme.mantle.r, Theme.mantle.g, Theme.mantle.b, 0.7)
        }

        Rectangle {
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: Theme.radiusMedium
            color: Qt.rgba(Theme.mantle.r, Theme.mantle.g, Theme.mantle.b, 0.7)
        }

        Text {
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            text: splitPaneHeader.title
            color: splitPaneHeader.activePaneHeader ? Theme.accent : Theme.text
            font.pointSize: Theme.fontNormal
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
    }

    function parentDirForPath(path) {
        var slashIndex = path.lastIndexOf("/")
        return slashIndex > 0 ? path.substring(0, slashIndex) : "/"
    }

    function syncMillerParentModel(path) {
        if (!tabModel.activeTab || tabModel.activeTab.viewMode !== "miller") {
            millerParentModel.setRootPath("")
            return
        }

        var parent = path ? fileOps.parentPath(path) : ""
        millerParentModel.setRootPath(parent && parent !== path ? parent : "")
    }

    function isLocalPath(path) {
        return !!path && !fileOps.isRemotePath(path) && path.indexOf("://") < 0
    }

    function openRemoteConnectDialog() {
        remoteConnectDialogLoader.active = true
        root.remoteConnectDialog.resetForm()
        root.remoteConnectDialog.open()
    }

    function showQuickPreview(path) {
        quickPreviewLoader.active = true
        const preview = root.quickPreview
        preview.fileModel = root.paneBaseModel(activePane)
        preview.filePath = path
        preview.directoryFiles = getDirectoryFiles()
        preview.active = true
        preview.forceActiveFocus()
    }

    // The dialogs below (properties, rename, new folder/file, app chooser,
    // transfer conflict, delete and empty-trash confirmations) are built the
    // first time they open, like the ones above. A never-built one is closed.
    function isShown(dialog) {
        return dialog !== null && dialog.visible
    }

    function openDialog(loader) {
        loader.active = true
        loader.item.open()
    }

    function showPropertiesFor(path) {
        if (!path || root.isComputerPath(path)) return
        propertiesDialogLoader.active = true
        root.propertiesDialog.showProperties(path)
    }

    function openMissingDependenciesDialog() {
        missingDependenciesDialogLoader.active = true
        root.missingDependenciesDialog.openDialog()
    }

    function openSettingsPanel() {
        settingsPanelLoader.active = true
        if (root.settingsPanel.visible)
            root.settingsPanel.closePanel()
        else
            root.settingsPanel.openPanel()
    }

    function openKeyboardShortcutsDialog() {
        shortcutsDialogLoader.active = true
        root.shortcutsDialog.openDialog()
    }

    function paneIsRecents(pane) {
        return pane === "secondary" ? secondaryPaneIsRecents : primaryPaneIsRecents
    }

    function setPaneRecents(pane, enabled) {
        if (pane === "secondary")
            secondaryPaneIsRecents = enabled
        else
            primaryPaneIsRecents = enabled
    }

    function openRecents() {
        root.clearPaneSearch(activePane)
        root.setPaneRecents(activePane, true)
        root.scheduleActivePaneFocus()
    }

    function searchProxyForPane(pane) {
        return pane === "secondary" ? splitSearchProxy : searchProxy
    }

    function searchResultsForPane(pane) {
        return pane === "secondary" ? splitSearchResults : searchResults
    }

    function searchServiceForPane(pane) {
        return pane === "secondary" ? splitSearchService : searchService
    }

    function paneSearchMode(pane) {
        return pane === "secondary" ? secondaryPaneSearchMode : primaryPaneSearchMode
    }

    function setPaneSearchMode(pane, enabled) {
        if (pane === "secondary")
            secondaryPaneSearchMode = enabled
        else
            primaryPaneSearchMode = enabled
    }

    // Search mode with an empty query shows the folder, not the empty results (#72).
    function paneShowsSearchResults(pane) {
        return paneSearchMode(pane) && searchProxyForPane(pane).searchQuery !== ""
    }

    function paneFilterPanelOpen(pane) {
        return pane === "secondary" ? secondaryPaneFilterPanelOpen : primaryPaneFilterPanelOpen
    }

    function setPaneFilterPanelOpen(pane, enabled) {
        if (pane === "secondary")
            secondaryPaneFilterPanelOpen = enabled
        else
            primaryPaneFilterPanelOpen = enabled
    }

    function clearPaneDebounce(pane) {
        if (searchDebounce.running && debouncePane === pane)
            searchDebounce.stop()
    }

    function clearPaneSearch(pane) {
        clearPaneDebounce(pane)
        setPaneSearchMode(pane, false)
        setPaneFilterPanelOpen(pane, false)
        searchServiceForPane(pane).cancelSearch()
        searchResultsForPane(pane).clear()
        searchProxyForPane(pane).clearSearch()
    }

    function paneModel(pane) {
        if (root.paneIsRecents(pane))
            return recentFiles

        if (root.paneShowsSearchResults(pane))
            return searchProxyForPane(pane)

        return paneBaseModel(pane)
    }

    function filePathFromModel(model, row) {
        if (!model || row < 0)
            return ""

        if (model.filePath)
            return model.filePath(row)

        return model.data(model.index(row, 0), 258 /* FilePathRole */) || ""
    }

    function isDirectoryFromModel(model, row) {
        if (!model || row < 0)
            return false

        if (model.isDir)
            return model.isDir(row)

        return model.data(model.index(row, 0), 265 /* IsDirRole */) || false
    }

    function fileViewForPane(pane) {
        if (pane === "secondary")
            return secondaryPaneLoader.item ? secondaryPaneLoader.item.fileView : null

        return primaryFileViewContainer
    }

    function activeFileView() {
        return fileViewForPane(activePane)
    }

    function focusPathInPane(pane, path, reveal) {
        var view = fileViewForPane(pane)
        if (view && view.focusPath)
            view.focusPath(path, reveal)
    }

    function subViewFor(view) {
        if (!view)
            return null

        return view.activeView()
    }

    function activeSubView() {
        return subViewFor(activeFileView())
    }

    function reservedTargetNames() {
        var names = []
        for (var path in transferReservedTargets) {
            if (!transferReservedTargets[path])
                continue
            var slashIndex = path.lastIndexOf("/")
            names.push(slashIndex >= 0 ? path.substring(slashIndex + 1) : path)
        }
        return names
    }

    function shouldFocusActivePane() {
        return root.active
            && !root.searchMode
            && !toolbar.pathEditing
            && !(root.bulkRenameDialog && root.bulkRenameDialog.visible)
            && !(root.remoteConnectDialog && root.remoteConnectDialog.visible)
            && !(root.settingsPanel && root.settingsPanel.visible)
            && !(root.shortcutsDialog && root.shortcutsDialog.visible)
            && !root.isShown(root.renameDialog)
            && sidebarPanel.renamingBookmarkIndex < 0
            && !root.isShown(root.newFolderDialog)
            && !root.isShown(root.newFileDialog)
            && !root.isShown(root.unlockDeviceDialog)
            && !root.inlineEditActive()
            && !root.isShown(root.conflictDialog)
            && !root.isShown(root.deleteConfirmDialog)
            && !root.isShown(root.emptyTrashConfirmDialog)
            && !root.isShown(root.customActionConfirmDialog)
            && !root.isShown(root.terminalPasteConfirmDialog)
            && !root.isShown(root.runExecutableDialog)
            && !(root.quickPreview && root.quickPreview.active)
    }

    function scheduleActivePaneFocus() {
        if (paneFocusScheduled)
            return

        paneFocusScheduled = true
        Qt.callLater(function() {
            paneFocusScheduled = false
            if (!root.shouldFocusActivePane())
                return

            var subView = root.activeSubView()
            if (subView)
                subView.forceActiveFocus()
        })
    }

    function setActivePane(pane) {
        var nextPane = pane
        if (nextPane === "secondary" && !splitViewEnabled())
            nextPane = "primary"

        if (activePane === nextPane)
            return

        activePane = nextPane
        root.updateSelectionStatus()
        root.scheduleActivePaneFocus()
    }

    function focusNextPane() {
        if (!splitViewEnabled())
            return
        if (root.quickPreview && root.quickPreview.active) root.quickPreview.closePreview()
        root.setActivePane(activePane === "primary" ? "secondary" : "primary")
    }

    function previewOwnsFocus() {
        if (root.quickPreview && root.quickPreview.active && root.quickPreview.activeFocus) return true
        const view = root.activeSubView()
        return view && view.previewControls && view.previewControls.scope.activeFocus
    }

    function paneCommandsEnabled() {
        const focus = root.activeFocusItem
        if (focus && focus.text !== undefined && focus.readOnly === false) return false
        if (root.terminalFocusPane() !== "") return false
        if (toolbar.pathEditing || sidebarPanel.renamingBookmarkIndex >= 0) return false
        const dialogs = [root.renameDialog, root.bulkRenameDialog, root.newFolderDialog,
            root.newFileDialog, root.settingsPanel, root.shortcutsDialog, root.propertiesDialog,
            root.unlockDeviceDialog,
            root.deleteConfirmDialog, root.conflictDialog, root.emptyTrashConfirmDialog,
            root.remoteConnectDialog, root.customActionConfirmDialog, root.terminalPasteConfirmDialog,
            root.runExecutableDialog]
        for (var i = 0; i < dialogs.length; ++i) if (root.isShown(dialogs[i])) return false
        return true
    }

    function focusColumn(direction) {
        if (root.quickPreview && root.quickPreview.active) {
            if (direction < 0) { root.quickPreview.closePreview(); root.scheduleActivePaneFocus() }
            return
        }
        const view = root.activeSubView()
        if (!view) return
        if (direction < 0 && view.focusPreviousColumn) view.focusPreviousColumn()
        else if (direction > 0 && view.focusNextColumn) view.focusNextColumn()
    }

    function transferToOtherPane(move, paths) {
        if (!root.splitViewEnabled() || !root.paneCommandsEnabled()) return
        const targetPane = activePane === "primary" ? "secondary" : "primary"
        if (root.paneIsRecents(targetPane) || root.paneIsComputer(targetPane)) return
        root.beginTransfer(paths || root.getSelectedPaths(), root.panePath(targetPane), move, false)
    }
    function resizeGridIcons(steps) {
        const view = root.activeSubView()
        if (!view || !tabModel.activeTab || tabModel.activeTab.viewMode !== "grid" || root.paneIsComputer(activePane)) return
        if (steps === 0) view.resetZoom()
        else view.zoomByWheel(-steps * 42)
    }

    function ensureMountedAndRun(path, callback) {
        if (rcloneService.isRclonePath(path)) {
            var remote = rcloneService.getRemoteNameFromPath(path)
            if (!rcloneService.isMounted(remote)) {
                pendingCloudCallbacks.push({ remote: remote, callback: callback })
                if (!rcloneService.isMounting(remote)) {
                    toast.show("Mounting cloud storage '" + remote + "'...", "info")
                    rcloneService.mountRemote(remote)
                }
                return
            }
        }
        callback()
    }

    function navigatePaneTo(pane, path) {
        if (!tabModel.activeTab || !path)
            return

        ensureMountedAndRun(path, function() {
            root.setPaneRecents(pane, false)
            root.clearPaneSearch(pane)
            if (pane === "secondary" && splitViewEnabled())
                tabModel.activeTab.navigateSecondaryTo(path)
            else
                tabModel.activeTab.navigateTo(path)
            root.scheduleActivePaneFocus()
        })
    }

    function navigateActivePaneTo(path) {
        navigatePaneTo(activePane, path)
    }

    // The toolbar/keyboard Home action shows Home across the whole window.
    // Sidebar destinations use ordinary navigation within the active pane.
    function goHome() {
        if (tabModel.activeTab && splitViewEnabled())
            root.toggleSplitView()
        navigatePaneTo(activePane, fsModel.homePath())
    }

    function openPathInNewTab(path) {
        if (!path)
            return

        ensureMountedAndRun(path, function() {
            root.setPaneRecents(root.activePane, false)
            tabModel.addTab()
            if (tabModel.activeTab)
                tabModel.activeTab.navigateTo(path)
            root.scheduleActivePaneFocus()
        })
    }

    function resetTransferConflictState() {
        transferConflictItems = []
        transferResolvedItems = []
        transferConflictIndex = -1
        transferMoveOperation = false
        transferClearClipboardOnSuccess = false
        transferDestinationPath = ""
        transferReservedTargets = ({})
    }

    function executeTransferOperation(items, moveOperation, clearClipboardOnSuccess) {
        if (!items || items.length === 0)
            return

        var usesRemotePath = false
        for (var i = 0; i < items.length; ++i) {
            if (fileOps.isRemotePath(items[i].sourcePath) || fileOps.isRemotePath(items[i].targetPath)) {
                usesRemotePath = true
                break
            }
        }

        // Wait for this operation's id, not for whichever transfer finishes
        // next; several can run at once.
        var opId = -1
        if (usesRemotePath)
            opId = moveOperation ? fileOps.moveResolvedItems(items) : fileOps.copyResolvedItems(items)
        else
            opId = moveOperation ? undoManager.moveResolvedItems(items) : undoManager.copyResolvedItems(items)

        if (clearClipboardOnSuccess) {
            root.whenOperationFinishes(opId, function(success, error) {
                if (success)
                    clipboard.clear()
            })
        }
    }

    function openTransferConflict(index) {
        if (index < 0 || index >= transferConflictItems.length) {
            var items = transferResolvedItems.slice()
            var moveOperation = transferMoveOperation
            var clearClipboard = transferClearClipboardOnSuccess
            resetTransferConflictState()
            if (root.conflictDialog)
                root.conflictDialog.close()
            executeTransferOperation(items, moveOperation, clearClipboard)
            return
        }

        transferConflictIndex = index
        var item = transferConflictItems[index]
        conflictDialogLoader.active = true
        root.conflictDialog.renameField.text = fileOps.uniqueNameForDestination(
            transferDestinationPath,
            item.sourceName,
            reservedTargetNames()
        )
        root.conflictDialog.errorText.text = ""
        root.conflictDialog.currentItem = item
        root.conflictDialog.open()
    }

    function beginTransfer(paths, destinationPath, moveOperation, clearClipboardOnSuccess) {
        if (!paths || paths.length === 0 || !destinationPath || root.isComputerPath(destinationPath))
            return

        var plan = fileOps.transferPlan(paths, destinationPath)
        if (!plan || plan.length === 0)
            return

        var resolved = []
        var conflicts = []
        var reserved = ({})

        for (var i = 0; i < plan.length; ++i) {
            var item = plan[i]
            var targetPath = item.targetPath
            var hasReservedConflict = reserved[targetPath] === true
            if (item.targetExists || item.samePath || hasReservedConflict) {
                conflicts.push(item)
                continue
            }

            reserved[targetPath] = true
            resolved.push({
                sourcePath: item.sourcePath,
                targetPath: item.targetPath,
                overwrite: false
            })
        }

        if (conflicts.length === 0) {
            executeTransferOperation(resolved, moveOperation, clearClipboardOnSuccess)
            return
        }

        transferResolvedItems = resolved
        transferConflictItems = conflicts
        transferConflictIndex = -1
        transferMoveOperation = moveOperation
        transferClearClipboardOnSuccess = clearClipboardOnSuccess
        transferDestinationPath = destinationPath
        transferReservedTargets = reserved
        openTransferConflict(0)
    }

    function resolveTransferConflict(action) {
        if (transferConflictIndex < 0 || transferConflictIndex >= transferConflictItems.length)
            return

        var item = transferConflictItems[transferConflictIndex]
        if (action === "overwrite") {
            if (item.samePath) {
                root.conflictDialog.errorText.text = "Cannot overwrite an item with itself"
                return
            }

            transferReservedTargets[item.targetPath] = true
            transferResolvedItems = transferResolvedItems.concat([{ sourcePath: item.sourcePath, targetPath: item.targetPath, overwrite: true }])
        } else if (action === "rename") {
            var name = root.conflictDialog.renameField.text.trim()
            if (name === "" || name === "." || name === ".." || name.indexOf("/") >= 0) {
                root.conflictDialog.errorText.text = "Enter a valid file name"
                return
            }

            var targetPath = transferDestinationPath + "/" + name
            if (transferReservedTargets[targetPath] || fileOps.pathExists(targetPath) || targetPath === item.sourcePath) {
                root.conflictDialog.errorText.text = "That name already exists"
                return
            }

            transferReservedTargets[targetPath] = true
            transferResolvedItems = transferResolvedItems.concat([{ sourcePath: item.sourcePath, targetPath: targetPath, overwrite: false }])
        }

        var nextIndex = transferConflictIndex + 1
        if (nextIndex >= transferConflictItems.length) {
            openTransferConflict(nextIndex)
            return
        }

        transferConflictIndex = nextIndex
        var nextItem = transferConflictItems[nextIndex]
        root.conflictDialog.currentItem = nextItem
        root.conflictDialog.renameField.text = fileOps.uniqueNameForDestination(
            transferDestinationPath,
            nextItem.sourceName,
            reservedTargetNames()
        )
        root.conflictDialog.errorText.text = ""
        root.conflictDialog.renameField.forceActiveFocus()
    }

    function cancelTransferConflicts() {
        if (root.isShown(root.conflictDialog))
            root.conflictDialog.close()
        else {
            resetTransferConflictState()
            scheduleActivePaneFocus()
        }
    }

    function goActivePaneBack() {
        if (!tabModel.activeTab)
            return

        if (activePane === "secondary" && splitViewEnabled())
            tabModel.activeTab.secondaryGoBack()
        else
            tabModel.activeTab.goBack()
    }

    function goActivePaneForward() {
        if (!tabModel.activeTab)
            return

        if (activePane === "secondary" && splitViewEnabled())
            tabModel.activeTab.secondaryGoForward()
        else
            tabModel.activeTab.goForward()
    }

    function goActivePaneUp() {
        if (!tabModel.activeTab || root.paneIsRecents(activePane))
            return

        var currentPath = panePath(activePane)
        if (isComputerPath(currentPath)) return
        if (fileOps.isRemotePath(currentPath)) {
            var parentRemotePath = fileOps.parentPath(currentPath)
            if (parentRemotePath && parentRemotePath !== currentPath)
                root.navigateActivePaneTo(parentRemotePath)
            return
        }

        if (currentPath.startsWith("trash:///")) {
            var normalized = currentPath.length > 9 && currentPath.endsWith("/")
                ? currentPath.slice(0, -1)
                : currentPath
            if (normalized === unifiedTrashPath.slice(0, -1) || normalized === unifiedTrashPath)
                return

            var slashIndex = normalized.lastIndexOf("/")
            var parentPath = slashIndex <= 8 ? unifiedTrashPath : normalized.substring(0, slashIndex)
            root.navigateActivePaneTo(parentPath)
            return
        }

        if (activePane === "secondary" && splitViewEnabled())
            tabModel.activeTab.secondaryGoUp()
        else
            tabModel.activeTab.goUp()
    }

    function toggleSplitView() {
        if (!tabModel.activeTab)
            return

        var enable = !tabModel.activeTab.splitViewEnabled
        if (enable) {
            root.clearPaneSearch("secondary")
            root.setPaneRecents("secondary", false)
            tabModel.activeTab.resetSecondaryTo(tabModel.activeTab.currentPath)
        }

        if (!enable) {
            const secTerm = root.paneTerminal("secondary")
            if (secTerm && secTerm.open)
                secTerm.open = false
            if (activePane === "secondary") {
                const fromComputer = root.paneIsComputer("secondary")
                const selected = fromComputer ? [] : root.getSelectedPaths("secondary")
                const view = root.activeSubView()
                const cursorPath = (!fromComputer && view)
                    ? root.filePathFromModel(root.paneModel("secondary"), view.cursorIndex) : ""
                // The primary pane takes over the secondary's folder; its own
                // search or filter belonged to the folder it is leaving.
                root.clearPaneSearch("primary")
                tabModel.activeTab.navigateTo(tabModel.activeTab.secondaryCurrentPath)
                root.setPaneRecents("primary", root.paneIsRecents("secondary"))
                if (!fromComputer)
                    primaryFileViewContainer.restoreSelection(selected, cursorPath, tabModel.activeTab.currentPath)
            }
            root.clearPaneSearch("secondary")
            root.setPaneRecents("secondary", false)
            if (activePane === "secondary")
                activePane = "primary"
            root.scheduleActivePaneFocus()
        }

        tabModel.activeTab.splitViewEnabled = enable
        root.updateSelectionStatus()
    }

    function saveCurrentSplit(index) {
        if (!tabModel.activeTab || !tabModel.activeTab.splitViewEnabled)
            return

        var tab = tabModel.activeTab
        root.saveSplitPaths(tab.currentPath, tab.secondaryCurrentPath, undefined, index)
    }

    function saveSplitPaths(primaryPath, secondaryPath, orientation, index) {
        if (!primaryPath || !secondaryPath)
            return
        var orient = orientation || (root.isSplitHorizontal ? "horizontal" : "vertical")
        if (bookmarks.addSplitBookmark(primaryPath, secondaryPath, orient, "", index === undefined ? -1 : index))
            toast.show("Split added to bookmarks", "info")
        else if (bookmarks.containsSplit(primaryPath, secondaryPath, orient))
            toast.show("This split is already in bookmarks", "info")
        else
            toast.show("Both panes show the same folder", "info")
    }

    function saveSelectedFolders(paths) {
        if (!paths || paths.length !== 2)
            return
        root.saveSplitPaths(paths[0], paths[1])
    }

    function restoreSavedSplit(split) {
        if (!tabModel.activeTab || !split)
            return

        var tab = tabModel.activeTab
        root.clearPaneSearch("primary")
        root.clearPaneSearch("secondary")
        root.setPaneRecents("primary", false)
        root.setPaneRecents("secondary", false)
        root.setActivePane("primary")
        tab.splitViewEnabled = true
        tab.splitOrientation = (split.orientation || config.splitOrientation || "vertical").toLowerCase()
        tab.navigateTo(split.primaryPath)
        tab.resetSecondaryTo(split.secondaryPath)
        root.updateSelectionStatus()
        root.scheduleActivePaneFocus()
    }

    function activePaneCanGoBack() {
        if (!tabModel.activeTab)
            return false

        return activePane === "secondary" && splitViewEnabled()
            ? tabModel.activeTab.secondaryCanGoBack
            : tabModel.activeTab.canGoBack
    }

    function activePaneCanGoForward() {
        if (!tabModel.activeTab)
            return false

        return activePane === "secondary" && splitViewEnabled()
            ? tabModel.activeTab.secondaryCanGoForward
            : tabModel.activeTab.canGoForward
    }

    function activeItemCount() {
        if (root.paneIsComputer(activePane)) return computerModel.count
        if (root.paneIsRecents(activePane))
            return recentFiles.count
        if (root.paneShowsSearchResults(activePane))
            return searchProxyForPane(activePane).count

        var model = paneBaseModel(activePane)
        return model.fileCount + model.folderCount
    }

    function activeFolderCount() {
        if (root.paneIsComputer(activePane) || root.paneIsRecents(activePane) || root.paneShowsSearchResults(activePane))
            return 0

        return paneBaseModel(activePane).folderCount
    }

    // Recents lists files from everywhere, so the pane's own directory says
    // nothing about them. Everything else, search included, is one directory
    // and the model reports -1 wherever a disk is meaningless anyway.
    function activeDiskFree() {
        return root.paneIsComputer(activePane) || root.paneIsRecents(activePane) ? -1 : paneBaseModel(activePane).diskFree
    }

    function activeDiskTotal() {
        return root.paneIsComputer(activePane) || root.paneIsRecents(activePane) ? -1 : paneBaseModel(activePane).diskTotal
    }

    function applyActiveTabSort() {
        if (!tabModel.activeTab)
            return

        fsModel.sortByColumn(tabModel.activeTab.sortBy, tabModel.activeTab.sortAscending)
        if (tabModel.activeTab.splitViewEnabled)
            splitFsModel.sortByColumn(tabModel.activeTab.sortBy, tabModel.activeTab.sortAscending)
    }

    // Resolve the sort for a folder from config (per-folder memory when enabled,
    // otherwise the global default) and push it onto the active tab.
    function applyFolderSort(path) {
        if (!tabModel.activeTab || !config)
            return

        tabModel.activeTab.sortBy = config.folderSortBy(path)
        tabModel.activeTab.sortAscending = config.folderSortAscending(path)
    }

    // Single entry point for a user-initiated sort change (context menu or
    // detailed-view column header): update the tab, remember it for the folder,
    // and apply it to both panes.
    function applySortChange(column, ascending) {
        if (tabModel.activeTab) {
            tabModel.activeTab.sortBy = column
            tabModel.activeTab.sortAscending = ascending
            if (config && config.rememberSortPerFolder)
                config.setFolderSort(tabModel.activeTab.currentPath, column, ascending)
        }
        if (fsModel) fsModel.sortByColumn(column, ascending)
        if (splitFsModel) splitFsModel.sortByColumn(column, ascending)
    }

    function updateSelectionStatus() {
        var subView = activeSubView()

        if (paneIsComputer(activePane)) {
            cancelSelectedSizeRequest()
            currentSelectedCount = subView && subView.selectedDevices ? subView.selectedDevices.length : 0
            currentSelectedSize = ""
            currentSelectedSizePending = false
            return
        }

        if (!subView || !subView.selectedIndices) {
            cancelSelectedSizeRequest()
            currentSelectedCount = 0
            currentSelectedSize = ""
            currentSelectedSizePending = false
            return
        }

        var indices = subView.selectedIndices
        currentSelectedCount = indices.length

        if (indices.length === 0) {
            cancelSelectedSizeRequest()
            currentSelectedSize = ""
            currentSelectedSizePending = false
            return
        }

        var paths = []
        var model = paneModel(activePane)
        for (var i = 0; i < indices.length; ++i) {
            var selectedPath = filePathFromModel(model, indices[i])
            if (isLocalPath(selectedPath))
                paths.push(selectedPath)
        }

        if (paths.length === 0) {
            cancelSelectedSizeRequest()
            currentSelectedSize = ""
            currentSelectedSizePending = false
            return
        }

        cancelSelectedSizeRequest()
        currentSelectedSizePending = true
        currentSelectedSize = "Calculating size..."
        currentSelectedSizeRequestId = diskUsageService.requestSize(paths)
    }

    function cancelSelectedSizeRequest() {
        if (currentSelectedSizeRequestId >= 0)
            diskUsageService.cancelRequest(currentSelectedSizeRequestId)
        currentSelectedSizeRequestId = -1
    }

    // ── Helper: collect selected file paths from active view ─────────────────
    function getSelectedPaths(pane) {
        var paths = []
        var targetPane = pane || activePane
        var view = fileViewForPane(targetPane)
        if (!view) return paths

        var subView = subViewFor(view)
        var model = paneModel(targetPane)

        if (!subView || !subView.selectedIndices || !model) return paths

        var indices = subView.selectedIndices
        for (var i = 0; i < indices.length; i++) {
            var fp = filePathFromModel(model, indices[i])
            if (fp !== "") paths.push(fp)
        }
        return paths
    }

    function getSelectedItems(pane) {
        var items = []
        var targetPane = pane || activePane
        var view = fileViewForPane(targetPane)
        if (!view) return items

        var subView = subViewFor(view)
        var model = paneModel(targetPane)

        if (!subView || !subView.selectedIndices || !model) return items

        var indices = subView.selectedIndices
        for (var i = 0; i < indices.length; i++) {
            var row = indices[i]
            var fp = filePathFromModel(model, row)
            if (fp !== "")
                items.push({ path: fp, isDir: isDirectoryFromModel(model, row) })
        }
        return items
    }

    // A folder Favourites can take: not empty, not a virtual place
    // (Computer, Trash) and not already listed. Files never reach here.
    // Dark Mode, shared by the toolbar's sun/moon toggle and Settings: the
    // configured dark theme is dark and the light theme light; any other
    // theme counts by its own background.
    readonly property bool darkModeActive: config.theme === config.darkTheme
        || (config.theme !== config.lightTheme && Theme.isDark)
    function toggleDarkMode() {
        const target = root.darkModeActive ? config.lightTheme : config.darkTheme
        if (target && target !== config.theme)
            config.saveSettings({ theme: target })
    }

    function favouriteCandidate(path) {
        if (!path || root.isComputerPath(path) || fileOps.isTrashPath(path) || bookmarks.containsPath(path))
            return ""
        return path
    }
    function addFavourite(path) {
        if (!path || root.isComputerPath(path) || fileOps.isTrashPath(path))
            return
        const trimmed = path.replace(/\/+$/, "")
        const name = trimmed.substring(trimmed.lastIndexOf("/") + 1) || path
        if (bookmarks.containsPath(path))
            toast.show("\u201c" + name + "\u201d is already in Favourites", "info")
        else if (bookmarks.addBookmark(path))
            toast.show("Added \u201c" + name + "\u201d to Favourites", "success")
        else
            toast.show("Only folders can be added to Favourites", "info")
    }

    function currentOrSelectedDirectoryPath() {
        if (root.paneIsComputer(root.activePane)) {
            var view = root.activeSubView()
            return view && view.selectedDevices && view.selectedDevices.length
                ? view.selectedMountPath() : root.panePath(root.activePane)
        }
        var items = root.getSelectedItems(root.activePane)
        if (items.length === 1 && items[0].isDir)
            return items[0].path

        if (!root.paneIsRecents(root.activePane) && !root.paneShowsSearchResults(root.activePane))
            return root.panePath(root.activePane)

        return ""
    }

    function selectedOrCurrentPropertiesPath() {
        if (root.paneIsComputer(root.activePane)) {
            var view = root.activeSubView()
            return view && view.selectedMountPath ? view.selectedMountPath() : ""
        }
        var items = root.getSelectedItems(root.activePane)
        if (items.length === 1)
            return items[0].path

        if (!root.paneIsRecents(root.activePane) && !root.paneShowsSearchResults(root.activePane))
            return root.panePath(root.activePane)

        return ""
    }

    function selectedOrCurrentTerminalPath() {
        if (root.paneIsComputer(root.activePane)) {
            var view = root.activeSubView()
            return view && view.selectedMountPath ? view.selectedMountPath() : ""
        }
        var items = root.getSelectedItems(root.activePane)
        if (items.length === 1)
            return items[0].isDir ? items[0].path : fileOps.parentPath(items[0].path)

        if (!root.paneIsRecents(root.activePane) && !root.paneShowsSearchResults(root.activePane))
            return root.panePath(root.activePane)

        return ""
    }

    // A custom action runs its command once per selected item, so a big
    // selection means a lot of processes at once. Confirm past this many.
    readonly property int customActionConfirmThreshold: 20

    // Every custom action run goes through here, from the menu entry and from
    // its shortcut alike, so both ask before spawning a swarm of processes.
    function runCustomActionOnPaths(name, command, paths) {
        if (!command || paths.length === 0)
            return

        if (paths.length > root.customActionConfirmThreshold) {
            root.pendingCustomAction = { name: name, command: command, paths: paths }
            root.openDialog(customActionConfirmDialogLoader)
            return
        }
        fileOps.runCustomAction(command, paths)
    }

    // Runs [[context_menu.actions]][index] on the current selection, the way
    // clicking its menu entry would. Same guards as the menu: nothing for the
    // trash or a remote pane, and only when the selection matches `types`.
    function runCustomContextAction(index) {
        var action = config.customContextActions[index]
        if (!action || !action.command || root.isTrashView || root.isRemoteView)
            return

        var items = root.getSelectedItems(root.activePane)
        if (items.length === 0)
            return

        var model = root.paneModel(root.activePane)
        var mime = ""
        if (model && !items[0].isDir) {
            var props = model.fileProperties(items[0].path)
            mime = props["mimeType"] || ""
        }
        if (!config.customActionMatches(index, items[0].path, mime, items[0].isDir))
            return

        root.runCustomActionOnPaths(action.name || "", action.command,
                                    root.getSelectedPaths(root.activePane))
    }

    function showContextMenuForActiveSelection() {
        var positionSource = root.activeFileView() || contentArea
        var mapped = positionSource.mapToItem(null, positionSource.width / 2, positionSource.height / 2)
        var items = root.getSelectedItems(root.activePane)
        if (items.length > 0) {
            root.showContextMenuForPane(root.activePane, items[0].path, items[0].isDir, Qt.point(mapped.x, mapped.y))
            return
        }

        root.showContextMenuForPane(root.activePane, "", true, Qt.point(mapped.x, mapped.y))
    }

    // ── Naming in place ───────────────────────────────────────────────
    // Rename, New Folder and New File edit the name inside the file view
    // (InlineEditState / InlineNameEditor). The dialogs remain for what has
    // no visible row there: another folder's new item, Computer, a path the
    // view is not showing.
    function inlineEditView() {
        if (root.paneIsComputer(root.activePane))
            return null
        const view = root.activeSubView()
        return view && view.inlineEdit ? view : null
    }
    function inlineEditActive() {
        const view = root.activeSubView()
        return !!(view && view.inlineEdit && (view.inlineEdit.active || view.inlineEdit.pending))
    }

    function joinChildPath(parentPath, name) {
        return parentPath === "/" ? "/" + name : parentPath + "/" + name
    }

    // Rename PATH to NAME; "" on success, else the reason to show.
    // keepSelection: the user clicked elsewhere, so the selection stays there.
    function renameEntry(path, name, keepSelection) {
        if (!path || !name)
            return ""
        if (name.indexOf("/") >= 0)
            return "A name cannot contain \u201c/\u201d"
        const targetPath = root.joinChildPath(fileOps.parentPath(path), name)
        if (targetPath === path)
            return ""
        if (fileOps.pathExists(targetPath))
            return "\"" + name + "\" already exists"
        if (fileOps.isRemotePath(path)) {
            const result = fileOps.renameResolvedItems([{ sourcePath: path, targetPath: targetPath }])
            if (!result.success)
                return result.error || "Rename failed"
            fsModel.refresh()
            splitFsModel.refresh()
        } else if (!undoManager.rename(path, name)) {
            return "Rename failed"
        }
        if (!keepSelection)
            root.focusPathInPane(root.activePane, targetPath, true)
        return ""
    }

    function uniqueChildName(parentPath, base) {
        var name = base
        for (var i = 2; fileOps.pathExists(root.joinChildPath(parentPath, name)); ++i)
            name = base + " " + i
        return name
    }

    // New Folder / New File in the folder the active pane shows: create it
    // under a free default name and name it in place. Escape keeps that name.
    function createAndNameInline(parentPath, isFolder) {
        const view = root.inlineEditView()
        if (!view || parentPath !== root.panePath(root.activePane)
                || root.paneIsRecents(root.activePane) || root.paneShowsSearchResults(root.activePane))
            return false
        const name = root.uniqueChildName(parentPath, isFolder ? "New Folder" : "New File")
        const created = root.joinChildPath(parentPath, name)
        if (fileOps.isRemotePath(parentPath)) {
            if (isFolder) fileOps.createFolder(parentPath, name)
            else fileOps.createFile(parentPath, name)
            fsModel.refresh()
            splitFsModel.refresh()
        } else if (isFolder) {
            undoManager.createFolder(parentPath, name)
        } else {
            undoManager.createFile(parentPath, name)
        }
        if (!fileOps.pathExists(created)) {
            toast.show("Could not create \u201c" + name + "\u201d", "error")
            return true
        }
        view.inlineEdit.begin(created, name,
            (path, typed, keepSelection) => {
                if (typed === name) {
                    if (!keepSelection) root.focusPathInPane(root.activePane, path, true)
                    return ""
                }
                return root.renameEntry(path, typed, keepSelection)
            },
            path => root.focusPathInPane(root.activePane, path, true),
            true)
        return true
    }

    function openRenameDialogForPath(path) {
        if (!path)
            return

        const view = root.inlineEditView()
        if (view && view.inlineEdit.begin(path, path.substring(path.lastIndexOf("/") + 1),
                                          (p, name, keepSelection) => root.renameEntry(p, name, keepSelection), null, false))
            return

        root.renameTargetPath = path
        renameDialogLoader.active = true
        root.renameDialog.field.text = path.substring(path.lastIndexOf("/") + 1)
        root.renameDialog.open()
    }

    function openBulkRenameDialog(paths) {
        if (!paths || paths.length < 2)
            return

        bulkRenameDialogLoader.active = true
        root.bulkRenameDialog.openForPaths(paths)
    }

    function toggleRenameWorkflow(paths) {
        const inlineView = root.activeSubView()
        if (inlineView && inlineView.inlineEdit && inlineView.inlineEdit.active) {
            inlineView.inlineEdit.cancel()
            return
        }
        if (root.isShown(root.renameDialog)) {
            root.renameDialog.reject()
            return
        }

        if (root.bulkRenameDialog && root.bulkRenameDialog.visible) {
            root.bulkRenameDialog.reject()
            return
        }

        if (root.isShown(root.newFolderDialog) || root.isShown(root.newFileDialog))
            return

        openRenameWorkflow(paths)
    }

    function showNewFolderDialog(parentPath) {
        if (!parentPath || root.isComputerPath(parentPath))
            return
        if (root.createAndNameInline(parentPath, true))
            return

        root.newItemParentPath = parentPath
        newFolderDialogLoader.active = true
        root.newFolderDialog.field.text = ""
        root.newFolderDialog.open()
    }

    function toggleNewFolderDialog(parentPath) {
        if (root.isShown(root.newFolderDialog)) {
            root.newFolderDialog.reject()
            return
        }

        if (root.isShown(root.renameDialog) || (root.bulkRenameDialog && root.bulkRenameDialog.visible) || root.isShown(root.newFileDialog)
                || root.inlineEditActive())
            return

        showNewFolderDialog(parentPath)
    }

    function showNewFileDialog(parentPath) {
        if (!parentPath || root.isComputerPath(parentPath))
            return
        if (root.createAndNameInline(parentPath, false))
            return

        root.newItemParentPath = parentPath
        newFileDialogLoader.active = true
        root.newFileDialog.field.text = ""
        root.newFileDialog.open()
    }

    function toggleNewFileDialog(parentPath) {
        if (root.isShown(root.newFileDialog)) {
            root.newFileDialog.reject()
            return
        }

        if (root.isShown(root.renameDialog) || (root.bulkRenameDialog && root.bulkRenameDialog.visible) || root.isShown(root.newFolderDialog)
                || root.inlineEditActive())
            return

        showNewFileDialog(parentPath)
    }

    function openRenameWorkflow(paths) {
        if (!paths || paths.length === 0)
            return

        if (paths.length === 1)
            openRenameDialogForPath(paths[0])
        else
            openBulkRenameDialog(paths)
    }

    function handleBulkRenameApplied(paths) {
        if (!paths || paths.length === 0) {
            root.scheduleActivePaneFocus()
            return
        }

        if (!root.paneIsRecents(root.activePane) && !root.paneShowsSearchResults(root.activePane)) {
            var firstPath = paths[0]
            if (root.parentDirForPath(firstPath) === panePath(root.activePane)) {
                Qt.callLater(function() {
                    root.focusPathInPane(root.activePane, firstPath, true)
                })
            }
        }

        root.scheduleActivePaneFocus()
    }

    // ── Helper: list of all file paths in current directory (for preview cycling)
    function getDirectoryFiles() {
        var files = []
        var activeModel = paneModel(activePane)
        var count = activeModel.rowCount()
        for (var i = 0; i < count; i++) {
            var fp = filePathFromModel(activeModel, i)
            if (fp !== "")
                files.push(fp)
        }
        return files
    }

    // ── Search helpers ────────────────────────────────────────────────────────
    function openSearch() {
        if (fileOps.isRemotePath(panePath(activePane)))
            return
        setPaneRecents(activePane, false)
        setPaneSearchMode(activePane, true)
    }

    function closeSearch(pane) {
        clearPaneSearch(pane || activePane)
    }

    function handleSearchQuery(query) {
        var pane = activePane
        var proxy = searchProxyForPane(pane)
        var results = searchResultsForPane(pane)
        var service = searchServiceForPane(pane)

        proxy.searchQuery = query
        searchDebounce.stop()

        if (query === "") {
            service.cancelSearch()
            results.clear()
            return
        }

        debouncePane = pane
        debounceQuery = query
        searchDebounce.restart()
    }

    function triggerRecursiveSearch(pane, query) {
        var targetPane = pane || activePane
        var targetQuery = query !== undefined ? query : searchProxyForPane(targetPane).searchQuery
        if (targetQuery === "") return
        searchServiceForPane(targetPane).startSearch(
            panePath(targetPane),
            targetQuery,
            fsModel.showHidden
        )
    }

    function handleSearchEnter() {
        var query = searchProxyForPane(activePane).searchQuery
        if (query === "") return
        clearPaneDebounce(activePane)
        searchServiceForPane(activePane).startSearch(
            panePath(activePane),
            query,
            fsModel.showHidden
        )
    }

    function selectFirstSearchResult(pane) {
        var targetPane = pane || activePane
        if (!paneSearchMode(targetPane) || searchProxyForPane(targetPane).rowCount() === 0)
            return

        var subView = subViewFor(fileViewForPane(targetPane))
        if (subView && subView.selectedIndices !== undefined) {
            subView.selectedIndices = [0]
            if (targetPane === activePane)
                subView.forceActiveFocus()
        }
    }

    Connections {
        target: searchService
        function onSearchFinished() { root.selectFirstSearchResult("primary") }
    }

    Connections {
        target: splitSearchService
        function onSearchFinished() { root.selectFirstSearchResult("secondary") }
    }

    Connections {
        target: diskUsageService

        function onRequestFinished(requestId, result) {
            if (requestId === root.currentSelectedSizeRequestId) {
                root.currentSelectedSizeRequestId = -1
                root.currentSelectedSizePending = false
                root.currentSelectedSize = result.sizeText || ""
            }

            if (root.propertiesDialog && requestId === root.propertiesDialog.folderDiskUsageRequestId) {
                root.propertiesDialog.folderDiskUsageRequestId = -1
                root.propertiesDialog.folderDiskUsagePending = false
                root.propertiesDialog.folderDiskUsageText = result.sizeTextVerbose || result.sizeText || ""
            }
        }
    }

    // Dialogs and menus below are built the first time they open.
    Loader {
        id: bulkRenameDialogLoader
        objectName: "bulkRenameDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            BulkRenameDialog {
                onRenameApplied: (paths) => root.handleBulkRenameApplied(paths)
            }
        }
    }
    readonly property var bulkRenameDialog: bulkRenameDialogLoader.item

    Loader {
        id: archivePasswordDialogLoader
        objectName: "archivePasswordDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            ArchivePasswordDialog {
                objectName: "archivePasswordDialog"
                onConfirmed: (password) => root.handleArchivePasswordConfirmed(password)
                onRejected: root.passwordDialogContext = null
            }
        }
    }
    readonly property var archivePasswordDialog: archivePasswordDialogLoader.item

    // Mount on a locked LUKS / BitLocker drive asks for its passphrase here
    // (DeviceModel::unlockRequested); the drive is mounted once it opens.
    Loader {
        id: unlockDeviceDialogLoader
        objectName: "unlockDeviceDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            UnlockDeviceDialog {
                objectName: "unlockDeviceDialog"
                onConfirmed: (passphrase) => {
                    if (devices)
                        devices.unlock(devicePath, passphrase)
                }
            }
        }
    }
    readonly property var unlockDeviceDialog: unlockDeviceDialogLoader.item

    Loader {
        id: remoteConnectDialogLoader
        objectName: "remoteConnectDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            RemoteConnectDialog {
                onConnected: (uri) => root.navigateActivePaneTo(uri)
            }
        }
    }
    readonly property var remoteConnectDialog: remoteConnectDialogLoader.item

    // Created the first time it opens: building it (and its dropdowns,
    // sliders and pages) at startup cost more than any other hidden piece of
    // the UI. Theme binds to config on its own, so nothing needs it earlier.
    Loader {
        id: settingsPanelLoader
        active: false
        sourceComponent: Component {
            Components.SettingsPanel {
                objectName: "settingsPanel"
                transientParent: root
                currentShowHidden: fsModel.showHidden
                currentSidebarVisible: root.sidebarVisible
                currentSidebarWidth: root.sidebarWidth
                onRemoteConnectRequested: root.openRemoteConnectDialog()
                onKeyboardShortcutsRequested: root.openKeyboardShortcutsDialog()
                onDependenciesRequested: root.openMissingDependenciesDialog()
                onClosed: root.scheduleActivePaneFocus()
            }
        }
    }
    readonly property var settingsPanel: settingsPanelLoader.item

    Loader {
        id: shortcutsDialogLoader
        objectName: "shortcutsDialogLoader"
        anchors.fill: parent
        z: 1001
        active: false
        sourceComponent: Component {
            Components.KeyboardShortcutsDialog {
                onClosed: root.scheduleActivePaneFocus()
            }
        }
    }
    readonly property var shortcutsDialog: shortcutsDialogLoader.item

    Loader {
        id: missingDependenciesDialogLoader
        objectName: "missingDependenciesDialogLoader"
        anchors.fill: parent
        z: 1002
        active: false
        sourceComponent: Component {
            Components.MissingDependenciesDialog {
                onClosed: root.scheduleActivePaneFocus()
            }
        }
    }
    readonly property var missingDependenciesDialog: missingDependenciesDialogLoader.item

    // Nag on startup only when a *required* tool is missing — those actually
    // break file operations. Optional backends (iPhone/AFC, ffmpeg, ...) stay
    // silent; the full list is reachable from Settings → Tools.
    Timer {
        id: missingDepsStartupTimer
        interval: 400
        repeat: false
        onTriggered: {
            if (config.dependencyStartupCheck && dependencies && dependencies.hasMissingRequired)
                root.openMissingDependenciesDialog()
        }
    }

    // ── Rename dialog ───────────────────────────────────────────────────────
    property string renameTargetPath: ""

    Loader {
        id: renameDialogLoader
        objectName: "renameDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            Item {
                id: renameDialog
                property alias field: renameField
                objectName: "renameDialog"
                anchors.fill: parent
                visible: false
                z: 1000
                Accessible.role: Accessible.Dialog
                Accessible.name: "Rename"

                function open() {
                    renameErrorText.text = ""
                    visible = true
                    renameBox.opacity = 0
                    renameBox.scale = 0.88
                    renameBox.yOffset = -8
                    renameOpenAnim.start()
                    Qt.callLater(function() {
                        renameField.inputItem.forceActiveFocus()
                        renameField.inputItem.selectAll()
                    })
                    renameField.forceActiveFocus()
                }
                function accept() {
                    var name = renameField.text.trim()
                    if (renameTargetPath === "" || name === "") return
                    var parentDir = fileOps.parentPath(renameTargetPath)
                    var targetPath = parentDir + "/" + name
                    if (fileOps.pathExists(targetPath)) {
                        renameErrorText.text = "\"" + name + "\" already exists"
                        return
                    }

                    if (fileOps.isRemotePath(renameTargetPath)) {
                        var result = fileOps.renameResolvedItems([{ sourcePath: renameTargetPath, targetPath: targetPath }])
                        if (!result.success) {
                            renameErrorText.text = result.error || "Rename failed"
                            return
                        }
                        fsModel.refresh()
                        splitFsModel.refresh()
                    } else {
                        undoManager.rename(renameTargetPath, name)
                    }
                    renameCloseAnim.start()
                }
                function reject() { renameCloseAnim.start() }

                ParallelAnimation {
                    id: renameOpenAnim
                    NumberAnimation {
                        target: renameBox; property: "opacity"
                        from: 0; to: 1; duration: Theme.animDurationFast
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        target: renameBox; property: "scale"
                        from: 0.88; to: 1; duration: Theme.animDurationSlow
                        easing.type: Easing.OutBack
                        easing.overshoot: 0.8
                    }
                    NumberAnimation {
                        target: renameBox; property: "yOffset"
                        from: -8; to: 0; duration: Theme.animDuration
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
                SequentialAnimation {
                    id: renameCloseAnim
                    ParallelAnimation {
                        NumberAnimation {
                            target: renameBox; property: "opacity"
                            to: 0; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: renameBox; property: "scale"
                            to: 0.92; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: renameBox; property: "yOffset"
                            to: -4; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                    }
                    ScriptAction { script: { renameDialog.visible = false; root.scheduleActivePaneFocus() } }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: renameDialog.reject()
                }

                Item {
                    id: renameBox
                    width: 340
                    height: renameCard.implicitHeight
                    anchors.centerIn: parent

                    opacity: 0
                    scale: 0.88
                    transformOrigin: Item.Center

                    property real yOffset: 0
                    transform: Translate { y: renameBox.yOffset }

                    Q.Card {
                        id: renameCard
                        anchors.fill: parent
                        title: "Rename"
                        padding: 20
                        color: Theme.mantle
                        border.color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)

                        Q.TextField {
                            id: renameField
                            Layout.fillWidth: true
                            autoFocus: true
                            variant: "filled"
                            placeholder: "Enter new name"
                            onTextChanged: renameErrorText.text = ""
                            Keys.onReturnPressed: renameDialog.accept()
                            Keys.onEscapePressed: renameDialog.reject()
                        }

                        Text {
                            id: renameErrorText
                            Layout.fillWidth: true
                            visible: text !== ""
                            color: Theme.error
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WordWrap
                        }

                        RowLayout {
                            Layout.alignment: Qt.AlignRight
                            spacing: 12

                            Q.Button {
                                id: cancelRenameButton
                                text: "Cancel"
                                variant: "ghost"
                                size: "small"
                                KeyNavigation.left: confirmRenameButton
                                KeyNavigation.right: confirmRenameButton
                                KeyNavigation.tab: confirmRenameButton
                                KeyNavigation.backtab: confirmRenameButton
                                Keys.onLeftPressed: confirmRenameButton.forceActiveFocus()
                                Keys.onRightPressed: confirmRenameButton.forceActiveFocus()
                                Keys.onEscapePressed: renameDialog.reject()
                                onClicked: renameDialog.reject()
                            }

                            Q.Button {
                                id: confirmRenameButton
                                text: "Rename"
                                variant: "primary"
                                size: "small"
                                KeyNavigation.left: cancelRenameButton
                                KeyNavigation.right: cancelRenameButton
                                KeyNavigation.tab: cancelRenameButton
                                KeyNavigation.backtab: cancelRenameButton
                                Keys.onLeftPressed: cancelRenameButton.forceActiveFocus()
                                Keys.onRightPressed: cancelRenameButton.forceActiveFocus()
                                Keys.onEscapePressed: renameDialog.reject()
                                onClicked: renameDialog.accept()
                            }
                        }
                    }
                }
            }
        }
    }
    readonly property var renameDialog: renameDialogLoader.item

    // ── New Folder dialog ───────────────────────────────────────────────────
    property string newItemParentPath: ""

    Loader {
        id: newFolderDialogLoader
        objectName: "newFolderDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            Item {
                id: newFolderDialog
                property alias field: newFolderField
                objectName: "newFolderDialog"
                anchors.fill: parent
                visible: false
                z: 1000
                Accessible.role: Accessible.Dialog
                Accessible.name: "New folder"

                function open() {
                    newFolderErrorText.text = ""
                    visible = true
                    folderBox.opacity = 0
                    folderBox.scale = 0.88
                    folderBox.yOffset = -8
                    folderOpenAnim.start()
                    Qt.callLater(function() { newFolderField.inputItem.forceActiveFocus() })
                    newFolderField.forceActiveFocus()
                }
                function accept() {
                    var name = newFolderField.text.trim()
                    if (newItemParentPath === "" || name === "") return
                    var createdPath = newItemParentPath + "/" + name
                    if (fileOps.pathExists(createdPath)) {
                        newFolderErrorText.text = "\"" + name + "\" already exists"
                        return
                    }
                    if (fileOps.isRemotePath(newItemParentPath)) {
                        fileOps.createFolder(newItemParentPath, name)
                        fsModel.refresh()
                        splitFsModel.refresh()
                    } else {
                        undoManager.createFolder(newItemParentPath, name)
                    }
                    if (fileOps.pathExists(createdPath))
                        root.focusPathInPane(root.activePane, createdPath, true)
                    folderCloseAnim.start()
                }
                function reject() { folderCloseAnim.start() }

                ParallelAnimation {
                    id: folderOpenAnim
                    NumberAnimation {
                        target: folderBox; property: "opacity"
                        from: 0; to: 1; duration: Theme.animDurationFast
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        target: folderBox; property: "scale"
                        from: 0.88; to: 1; duration: Theme.animDurationSlow
                        easing.type: Easing.OutBack
                        easing.overshoot: 0.8
                    }
                    NumberAnimation {
                        target: folderBox; property: "yOffset"
                        from: -8; to: 0; duration: Theme.animDuration
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
                SequentialAnimation {
                    id: folderCloseAnim
                    ParallelAnimation {
                        NumberAnimation {
                            target: folderBox; property: "opacity"
                            to: 0; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: folderBox; property: "scale"
                            to: 0.92; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: folderBox; property: "yOffset"
                            to: -4; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                    }
                    ScriptAction { script: { newFolderDialog.visible = false; root.scheduleActivePaneFocus() } }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: newFolderDialog.reject()
                }

                Item {
                    id: folderBox
                    width: 340
                    height: folderCard.implicitHeight
                    anchors.centerIn: parent

                    opacity: 0
                    scale: 0.88
                    transformOrigin: Item.Center

                    property real yOffset: 0
                    transform: Translate { y: folderBox.yOffset }

                    Q.Card {
                        id: folderCard
                        anchors.fill: parent
                        title: "New Folder"
                        padding: 20
                        color: Theme.mantle
                        border.color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)

                        Q.TextField {
                            id: newFolderField
                            Layout.fillWidth: true
                            autoFocus: true
                            variant: "filled"
                            placeholder: "Folder name"
                            onTextChanged: newFolderErrorText.text = ""
                            Keys.onReturnPressed: newFolderDialog.accept()
                            Keys.onEscapePressed: newFolderDialog.reject()
                        }

                        Text {
                            id: newFolderErrorText
                            Layout.fillWidth: true
                            visible: text !== ""
                            color: Theme.error
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WordWrap
                        }

                        RowLayout {
                            Layout.alignment: Qt.AlignRight
                            spacing: 12

                            Q.Button {
                                id: cancelNewFolderButton
                                text: "Cancel"
                                variant: "ghost"
                                size: "small"
                                KeyNavigation.left: confirmNewFolderButton
                                KeyNavigation.right: confirmNewFolderButton
                                KeyNavigation.tab: confirmNewFolderButton
                                KeyNavigation.backtab: confirmNewFolderButton
                                Keys.onLeftPressed: confirmNewFolderButton.forceActiveFocus()
                                Keys.onRightPressed: confirmNewFolderButton.forceActiveFocus()
                                Keys.onEscapePressed: newFolderDialog.reject()
                                onClicked: newFolderDialog.reject()
                            }

                            Q.Button {
                                id: confirmNewFolderButton
                                text: "Create"
                                variant: "primary"
                                size: "small"
                                KeyNavigation.left: cancelNewFolderButton
                                KeyNavigation.right: cancelNewFolderButton
                                KeyNavigation.tab: cancelNewFolderButton
                                KeyNavigation.backtab: cancelNewFolderButton
                                Keys.onLeftPressed: cancelNewFolderButton.forceActiveFocus()
                                Keys.onRightPressed: cancelNewFolderButton.forceActiveFocus()
                                Keys.onEscapePressed: newFolderDialog.reject()
                                onClicked: newFolderDialog.accept()
                            }
                        }
                    }
                }
            }
        }
    }
    readonly property var newFolderDialog: newFolderDialogLoader.item

    // ── New File dialog ─────────────────────────────────────────────────────
    Loader {
        id: newFileDialogLoader
        objectName: "newFileDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            Item {
                id: newFileDialog
                property alias field: newFileField
                objectName: "newFileDialog"
                anchors.fill: parent
                visible: false
                z: 1000
                Accessible.role: Accessible.Dialog
                Accessible.name: "New file"

                function open() {
                    newFileErrorText.text = ""
                    visible = true
                    fileBox.opacity = 0
                    fileBox.scale = 0.88
                    fileBox.yOffset = -8
                    fileOpenAnim.start()
                    Qt.callLater(function() { newFileField.inputItem.forceActiveFocus() })
                    newFileField.forceActiveFocus()
                }
                function accept() {
                    var name = newFileField.text.trim()
                    if (newItemParentPath === "" || name === "") return
                    var createdPath = newItemParentPath + "/" + name
                    if (fileOps.pathExists(createdPath)) {
                        newFileErrorText.text = "\"" + name + "\" already exists"
                        return
                    }
                    if (fileOps.isRemotePath(newItemParentPath)) {
                        fileOps.createFile(newItemParentPath, name)
                        fsModel.refresh()
                        splitFsModel.refresh()
                    } else {
                        undoManager.createFile(newItemParentPath, name)
                    }
                    if (fileOps.pathExists(createdPath))
                        root.focusPathInPane(root.activePane, createdPath, true)
                    fileCloseAnim.start()
                }
                function reject() { fileCloseAnim.start() }

                ParallelAnimation {
                    id: fileOpenAnim
                    NumberAnimation {
                        target: fileBox; property: "opacity"
                        from: 0; to: 1; duration: Theme.animDurationFast
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        target: fileBox; property: "scale"
                        from: 0.88; to: 1; duration: Theme.animDurationSlow
                        easing.type: Easing.OutBack
                        easing.overshoot: 0.8
                    }
                    NumberAnimation {
                        target: fileBox; property: "yOffset"
                        from: -8; to: 0; duration: Theme.animDuration
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
                SequentialAnimation {
                    id: fileCloseAnim
                    ParallelAnimation {
                        NumberAnimation {
                            target: fileBox; property: "opacity"
                            to: 0; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: fileBox; property: "scale"
                            to: 0.92; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: fileBox; property: "yOffset"
                            to: -4; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                    }
                    ScriptAction { script: { newFileDialog.visible = false; root.scheduleActivePaneFocus() } }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: newFileDialog.reject()
                }

                Item {
                    id: fileBox
                    width: 340
                    height: fileCard.implicitHeight
                    anchors.centerIn: parent

                    opacity: 0
                    scale: 0.88
                    transformOrigin: Item.Center

                    property real yOffset: 0
                    transform: Translate { y: fileBox.yOffset }

                    Q.Card {
                        id: fileCard
                        anchors.fill: parent
                        title: "New File"
                        color: Theme.mantle
                        border.color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
                        padding: 20

                        Q.TextField {
                            id: newFileField
                            Layout.fillWidth: true
                            autoFocus: true
                            variant: "filled"
                            placeholder: "File name"
                            onTextChanged: newFileErrorText.text = ""
                            Keys.onReturnPressed: newFileDialog.accept()
                            Keys.onEscapePressed: newFileDialog.reject()
                        }

                        Text {
                            id: newFileErrorText
                            Layout.fillWidth: true
                            visible: text !== ""
                            color: Theme.error
                            font.pointSize: Theme.fontSmall
                            wrapMode: Text.WordWrap
                        }

                        RowLayout {
                            Layout.alignment: Qt.AlignRight
                            spacing: 12

                            Q.Button {
                                id: cancelNewFileButton
                                text: "Cancel"
                                variant: "ghost"
                                size: "small"
                                KeyNavigation.left: confirmNewFileButton
                                KeyNavigation.right: confirmNewFileButton
                                KeyNavigation.tab: confirmNewFileButton
                                KeyNavigation.backtab: confirmNewFileButton
                                Keys.onLeftPressed: confirmNewFileButton.forceActiveFocus()
                                Keys.onRightPressed: confirmNewFileButton.forceActiveFocus()
                                Keys.onEscapePressed: newFileDialog.reject()
                                onClicked: newFileDialog.reject()
                            }

                            Q.Button {
                                id: confirmNewFileButton
                                text: "Create"
                                variant: "primary"
                                size: "small"
                                KeyNavigation.left: cancelNewFileButton
                                KeyNavigation.right: cancelNewFileButton
                                KeyNavigation.tab: cancelNewFileButton
                                KeyNavigation.backtab: cancelNewFileButton
                                Keys.onLeftPressed: cancelNewFileButton.forceActiveFocus()
                                Keys.onRightPressed: cancelNewFileButton.forceActiveFocus()
                                Keys.onEscapePressed: newFileDialog.reject()
                                onClicked: newFileDialog.accept()
                            }
                        }
                    }
                }
            }
        }
    }
    readonly property var newFileDialog: newFileDialogLoader.item

    // ── App Chooser dialog ──────────────────────────────────────────────────
    Loader {
        id: appChooserDialogLoader
        objectName: "appChooserDialogLoader"
        anchors.fill: parent
        z: 1100
        active: false
        sourceComponent: Component {
            Q.Dialog {
                id: appChooserDialog
                anchors.fill: parent
                title: "Choose Application"
                dialogWidth: 400
                z: 1100

                property string filePath: ""
                property string mimeType: ""
                // Opened because the type has no default yet: the pick becomes it.
                property bool makeDefault: false
                property var allApps: []
                property string searchText: ""

                onOpened: {
                    appSearchField.text = ""
                    appChooserDialog.searchText = ""
                    appChooserDialog.allApps = root.paneBaseModel(root.activePane).allInstalledApps()
                    appSearchField.inputItem.forceActiveFocus()
                }

                onClosed: {
                    appChooserDialog.allApps = []
                    appChooserDialog.makeDefault = false
                    if (root.isShown(root.propertiesDialog) && root.propertiesDialog.props.mimeType)
                        root.propertiesDialog.apps = root.propertiesDialog.fileModelRef.availableApps(root.propertiesDialog.props.mimeType)
                }

                initialFocusItem: appSearchField.inputItem

                Q.TextField {
                    id: appSearchField
                    Layout.fillWidth: true
                    placeholder: "Search applications\u2026"
                    variant: "filled"
                    onTextEdited: (text) => appChooserDialog.searchText = text
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(360, Math.max(36, appListView.contentHeight))
                    color: "transparent"
                    clip: true

                    ListView {
                        id: appListView
                        anchors.fill: parent
                        model: {
                            var query = appChooserDialog.searchText.toLowerCase()
                            if (query === "")
                                return appChooserDialog.allApps
                            return appChooserDialog.allApps.filter(function(app) {
                                return app.name.toLowerCase().indexOf(query) >= 0
                            })
                        }
                        delegate: Rectangle {
                            required property var modelData
                            required property int index
                            width: appListView.width
                            height: 40
                            radius: Theme.radiusSmall
                            color: delegateHover.hovered
                                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1)
                                : "transparent"

                            HoverHandler {
                                id: delegateHover
                            }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                spacing: 10

                                Image {
                                    id: appChooserIcon
                                    source: modelData.iconName
                                        ? Theme.fileIconSource(modelData.iconName, "", 24, false)
                                        : ""
                                    sourceSize: Qt.size(22, 22)
                                    Layout.preferredWidth: 22
                                    Layout.preferredHeight: 22
                                    Layout.alignment: Qt.AlignVCenter
                                    visible: modelData.iconName && status === Image.Ready
                                }

                                Text {
                                    textFormat: Text.PlainText
                                    text: modelData.name
                                    color: Theme.text
                                    font.pointSize: Theme.fontNormal
                                    Layout.fillWidth: true
                                    Layout.alignment: Qt.AlignVCenter
                                    elide: Text.ElideRight

                                    MouseArea {
                                        anchors.fill: parent
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (appChooserDialog.makeDefault && appChooserDialog.mimeType !== "")
                                                root.paneBaseModel(root.activePane).setDefaultApp(appChooserDialog.mimeType, modelData.desktopFile)
                                            fileOps.openFileWith(appChooserDialog.filePath, modelData.desktopFile)
                                            appChooserDialog.close()
                                        }
                                    }
                                }

                                Rectangle {
                                    id: setDefaultBtn
                                    Layout.preferredWidth: setDefaultLabel.implicitWidth + 16
                                    Layout.preferredHeight: 24
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: Theme.radiusSmall
                                    color: setDefaultMa.containsMouse
                                        ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.2)
                                        : Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1)
                                    visible: delegateHover.hovered && appChooserDialog.mimeType !== ""

                                    Text {
                                        id: setDefaultLabel
                                        anchors.centerIn: parent
                                        text: "Set Default"
                                        color: Theme.accent
                                        font.pointSize: Theme.fontSmall
                                        font.weight: Font.DemiBold
                                    }

                                    MouseArea {
                                        id: setDefaultMa
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            root.paneBaseModel(root.activePane).setDefaultApp(appChooserDialog.mimeType, modelData.desktopFile)
                                            appChooserDialog.close()
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                Text {
                    visible: appListView.count === 0
                    text: "No applications found"
                    color: Theme.muted
                    font.pointSize: Theme.fontSmall
                    Layout.alignment: Qt.AlignHCenter
                }
            }
        }
    }
    readonly property var appChooserDialog: appChooserDialogLoader.item

    // ── Properties dialog ──────────────────────────────────────────────────
    Loader {
        id: propertiesDialogLoader
        objectName: "propertiesDialogLoader"
        anchors.fill: parent
        z: 1000
        active: false
        sourceComponent: Component {
            Item {
                id: propertiesDialog
                objectName: "propertiesDialog"
                anchors.fill: parent
                visible: false
                z: 1000
                focus: visible
                Keys.onPressed: (event) => {
                    if (event.key === Qt.Key_Escape) {
                        propertiesDialog.close()
                        event.accepted = true
                    }
                }
                Accessible.role: Accessible.Dialog
                Accessible.name: "File properties"

                property var props: ({})
                property var apps: []
                property var fileModelRef: fsModel
                property int currentTab: 0  // 0=General, 1=Permissions, 2=Open With
                property string folderDiskUsageText: ""
                property bool folderDiskUsagePending: false
                property int folderDiskUsageRequestId: -1
                // One per window: the preview service drops a requester's
                // older work, and windows share the service.
                readonly property string metadataRequester: "properties@" + root

                Connections {
                    target: previewService
                    function onPreviewReady(requester, path, data) {
                        if (requester !== propertiesDialog.metadataRequester
                                || path !== propertiesDialog.props.path)
                            return
                        const md = data.metadata || ({})
                        const result = []
                        for (const key of Object.keys(md)) {
                            if (md[key] !== "")
                                result.push({ label: key, value: String(md[key]) })
                        }
                        propertiesDialog._metadataKeys = result
                    }
                }

                // A remote location outside the current listing is answered
                // with a placeholder first; the rest arrives from gio later.
                Connections {
                    target: propertiesDialog.fileModelRef
                    ignoreUnknownSignals: true
                    function onRemotePropertiesReady(path, properties) {
                        if (propertiesDialog.props.path !== path)
                            return
                        propertiesDialog.props = properties
                        if (!properties.isDir && properties.mimeType)
                            propertiesDialog.apps = propertiesDialog.fileModelRef.availableApps(properties.mimeType)
                    }
                }

                function cancelFolderDiskUsageRequest() {
                    if (folderDiskUsageRequestId >= 0)
                        diskUsageService.cancelRequest(folderDiskUsageRequestId)
                    folderDiskUsageRequestId = -1
                }

                function refreshFolderDiskUsage() {
                    cancelFolderDiskUsageRequest()

                    if (!props.isDir || props.isTrashItem || !root.isLocalPath(props.path)) {
                        folderDiskUsageText = ""
                        folderDiskUsagePending = false
                        return
                    }

                    folderDiskUsagePending = true
                    folderDiskUsageText = "Calculating..."
                    folderDiskUsageRequestId = diskUsageService.requestSize([props.path])
                }

                property var _metadataKeys: []
                property string _metadataHint: ""

                function showProperties(path) {
                    fileModelRef = root.paneBaseModel(root.activePane) || fsModel
                    props = fileModelRef.fileProperties(path)
                    currentTab = 0
                    propsTabs.currentIndex = 0
                    refreshFolderDiskUsage()
                    if (!props.isDir && props.mimeType)
                        apps = fileModelRef.availableApps(props.mimeType)
                    else
                        apps = []

                    // Rich metadata (exiftool/ffprobe, ~120 ms each and up
                    // to a 5 s timeout) comes from the preview service's
                    // worker pool; it used to run here on the GUI thread,
                    // which every window now shares.
                    _metadataKeys = []
                    if (fileOps.isRemotePath(path) || fileOps.isSlowPath(path))
                        previewService.cancelPreview(metadataRequester)
                    else
                        previewService.requestPreview(metadataRequester, path, "")
                    _metadataHint = (fileOps.isRemotePath(path) || fileOps.isSlowPath(path)) ? "" : metadataExtractor.missingDepsHint(props.mimeType || "")

                    visible = true
                    propertiesDialog.forceActiveFocus()
                    propsBox.opacity = 0
                    propsBox.scale = 0.88
                    propsBox.yOffset = -8
                    propsOpenAnim.start()
                }
                function close() {
                    cancelFolderDiskUsageRequest()
                    previewService.cancelPreview(metadataRequester)
                    propsCloseAnim.start()
                }

                ParallelAnimation {
                    id: propsOpenAnim
                    NumberAnimation {
                        target: propsBox; property: "opacity"
                        from: 0; to: 1; duration: Theme.animDurationFast
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                    NumberAnimation {
                        target: propsBox; property: "scale"
                        from: 0.88; to: 1; duration: Theme.animDurationSlow
                        easing.type: Easing.OutBack
                        easing.overshoot: 0.8
                    }
                    NumberAnimation {
                        target: propsBox; property: "yOffset"
                        from: -8; to: 0; duration: Theme.animDuration
                        easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
                    }
                }
                SequentialAnimation {
                    id: propsCloseAnim
                    ParallelAnimation {
                        NumberAnimation {
                            target: propsBox; property: "opacity"
                            to: 0; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: propsBox; property: "scale"
                            to: 0.92; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                        NumberAnimation {
                            target: propsBox; property: "yOffset"
                            to: -4; duration: Theme.animDurationFast
                            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
                        }
                    }
                    ScriptAction { script: { propertiesDialog.visible = false; root.scheduleActivePaneFocus() } }
                }

                MouseArea {
                    anchors.fill: parent
                    onClicked: propertiesDialog.close()
                }

                Item {
                    id: propsBox
                    width: Math.min(Math.round(420 * Theme.uiScale), parent.width - 32)
                    height: propsOuterCol.height
                    anchors.centerIn: parent
                    opacity: 0; scale: 0.88; transformOrigin: Item.Center
                    property real yOffset: 0
                    transform: Translate { y: propsBox.yOffset }

                    // Access dropdown options
                    property var accessOptions: ["None", "Read only", "Read & Write", "Read, Write & Execute"]

                    Rectangle {
                        anchors.fill: parent
                        color: Theme.mantle
                        radius: Theme.radiusMedium
                        border.color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
                        border.width: 1
                    }

                    Column {
                        id: propsOuterCol
                        width: parent.width
                        spacing: 0

                        // ── Hero: icon + name + kind + size ──
                        Item {
                            width: parent.width; height: 88
                            Rectangle {
                                id: propsIconBg; width: 52; height: 52; radius: Theme.radiusMedium
                                color: Theme.surface
                                anchors.left: parent.left; anchors.leftMargin: 24; anchors.verticalCenter: parent.verticalCenter
                                Image {
                                    anchors.centerIn: parent; width: 32; height: 32
                                    source: propertiesDialog.props.iconName
                                        ? Theme.fileIconSource(propertiesDialog.props.iconName, propertiesDialog.props.name, 48, false)
                                        : ""
                                    sourceSize: Qt.size(32, 32); smooth: true
                                }
                            }
                            Column {
                                anchors.left: propsIconBg.right; anchors.leftMargin: 14
                                anchors.right: parent.right; anchors.rightMargin: 24
                                anchors.verticalCenter: parent.verticalCenter; spacing: 2
                                Text {
                                    textFormat: Text.PlainText
                                    text: propertiesDialog.props.name || ""; color: Theme.text
                                    font.pixelSize: 15; font.weight: Font.DemiBold
                                    elide: Text.ElideMiddle; width: parent.width
                                }
                                Text {
                                    text: { var p = propertiesDialog.props; return !p.mimeDescription ? "" : p.isDir ? "Folder" : p.mimeDescription }
                                    color: Theme.subtext; font.pointSize: Theme.fontSmall; elide: Text.ElideRight; width: parent.width
                                }
                            }
                        }

                        // ── Tab bar ──
                        Q.Tabs {
                            id: propsTabs
                            width: parent.width
                            model: propertiesDialog.props.canEditPermissions === false ? ["General"] : ["General", "Permissions"]
                            currentIndex: propertiesDialog.currentTab
                            onTabChanged: (index) => propertiesDialog.currentTab = index
                        }

                        // ── Tab content slider ──
                        Item {
                            id: tabSlider
                            width: parent.width
                            height: propertiesDialog.currentTab === 0 ? generalTab.height : permissionsTab.height
                            clip: true
                            Behavior on height { NumberAnimation { duration: Theme.animDurationSlow; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }

                            Row {
                                id: tabSliderRow
                                x: -propertiesDialog.currentTab * tabSlider.width
                                Behavior on x { NumberAnimation { duration: Theme.animDurationSlow; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve } }

                        // ══════════════════════════════════════════════
                        // TAB 0: General
                        // ══════════════════════════════════════════════
                        Column {
                            id: generalTab
                            width: tabSlider.width; spacing: 0

                            // Label column fits the widest label in the current font (#39)
                            FontMetrics { id: propLabelMetrics; font.pointSize: Theme.fontSmall }
                            property real labelWidth: {
                                var labels = ["Kind", "Location", "Deleted", "Link target", "Created", "Modified",
                                              "Accessed", "Size", "Disk usage", "Content", "Capacity", "Usage"]
                                var keys = propertiesDialog._metadataKeys
                                for (var i = 0; i < keys.length; ++i)
                                    labels.push(keys[i].label)
                                var w = 80
                                for (var j = 0; j < labels.length; ++j)
                                    w = Math.max(w, Math.ceil(propLabelMetrics.advanceWidth(labels[j])))
                                return w
                            }

                            // helper component for a property row
                            component PropRow: Item {
                                property string label
                                property string value
                                property bool show: true
                                width: parent.width; height: show ? Math.max(28, propValue.implicitHeight + 10) : 0; visible: show
                                Text { text: label; color: Theme.subtext; font.pointSize: Theme.fontSmall; anchors.left: parent.left; anchors.baseline: propValue.baseline; width: Math.max(generalTab.labelWidth, implicitWidth) }
                                Text {
                                    id: propValue
                                    text: value; color: Theme.text; font.pointSize: Theme.fontSmall
                                    anchors.left: parent.left; anchors.leftMargin: Math.max(generalTab.labelWidth, propLabelMetrics.advanceWidth(label)) + 8
                                    anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter
                                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere; maximumLineCount: 3; elide: Text.ElideRight
                                }
                            }

                            Item { width: 1; height: 8 }

                            // Info rows
                            Column {
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 24; anchors.rightMargin: 24; spacing: 0

                                PropRow { label: "Kind"; value: { var p = propertiesDialog.props; return p.isDir ? "Folder" : (p.mimeDescription || "") } }
                                PropRow { label: "Location"; value: propertiesDialog.props.parentDir || "" }
                                PropRow { label: "Deleted"; value: propertiesDialog.props.deleted || ""; show: (propertiesDialog.props.deleted || "") !== "" }
                                PropRow { label: "Link target"; value: propertiesDialog.props.symlinkTarget || ""; show: propertiesDialog.props.isSymlink || false }
                            }

                            // Separator
                            Q.Separator { width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter }

                            // Timestamps
                            Column {
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 24; anchors.rightMargin: 24; spacing: 0

                                PropRow { label: "Created"; value: propertiesDialog.props.created || "" }
                                PropRow { label: "Modified"; value: propertiesDialog.props.modified || "" }
                                PropRow { label: "Accessed"; value: propertiesDialog.props.accessed || "" }
                            }

                            Q.Separator { width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter }

                            // Size section
                            Column {
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 24; anchors.rightMargin: 24; spacing: 0

                                PropRow {
                                    label: "Size"
                                    value: propertiesDialog.props.sizeText || ""
                                    show: !(propertiesDialog.props.isDir || false)
                                }
                                PropRow {
                                    label: "Disk usage"
                                    value: propertiesDialog.folderDiskUsageText
                                    show: propertiesDialog.props.isDir || false
                                }
                                PropRow { label: "Content"; value: propertiesDialog.props.contentText || ""; show: propertiesDialog.props.isDir || false }
                            }

                            // Rich metadata (images, audio, video, PDF)
                            Q.Separator {
                                visible: propertiesDialog._metadataKeys.length > 0
                                width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter
                            }
                            Column {
                                visible: propertiesDialog._metadataKeys.length > 0
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 24; anchors.rightMargin: 24; spacing: 0

                                Repeater {
                                    model: propertiesDialog._metadataKeys
                                    delegate: PropRow { label: modelData.label; value: modelData.value }
                                }

                                Text {
                                    visible: propertiesDialog._metadataHint !== ""
                                    width: parent.width
                                    text: propertiesDialog._metadataHint
                                    color: Theme.muted
                                    font.pointSize: Theme.fontSmall
                                    font.italic: true
                                    wrapMode: Text.WordWrap
                                    topPadding: 4; bottomPadding: 4
                                }
                            }

                            Q.Separator { width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter }

                            // Disk usage
                            Column {
                                anchors.left: parent.left; anchors.right: parent.right
                                anchors.leftMargin: 24; anchors.rightMargin: 24; spacing: 4
                                visible: propertiesDialog.props.diskTotal !== undefined

                                Item { width: 1; height: 4 }

                                PropRow { label: "Capacity"; value: propertiesDialog.props.diskTotal || "" }

                                // Usage bar
                                Item {
                                    width: parent.width; height: 28
                                    Text { text: "Usage"; color: Theme.subtext; font.pointSize: Theme.fontSmall; anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter; width: generalTab.labelWidth }
                                    Column {
                                        anchors.left: parent.left; anchors.leftMargin: generalTab.labelWidth + 8
                                        anchors.right: parent.right; anchors.verticalCenter: parent.verticalCenter; spacing: 4

                                        // Bar
                                        Rectangle {
                                            width: parent.width; height: 6; radius: 3
                                            color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                                            Rectangle {
                                                width: parent.width * (propertiesDialog.props.diskUsedPercent || 0)
                                                height: parent.height; radius: 3
                                                color: (propertiesDialog.props.diskUsedPercent || 0) > 0.9 ? "#e74c3c" : Theme.accent
                                            }
                                        }

                                        // Label
                                        Text {
                                            text: (propertiesDialog.props.diskUsed || "") + " used (" + (propertiesDialog.props.diskUsedPctText || "") + ")  |  " +
                                                  (propertiesDialog.props.diskFree || "") + " free (" + (propertiesDialog.props.diskFreePctText || "") + ")"
                                            color: Theme.subtext; font.pixelSize: 10
                                        }
                                    }
                                }

                                Item { width: 1; height: 4 }
                            }

                            // Open With (files only)
                            Q.Collapsible {
                                visible: !(propertiesDialog.props.isDir) && propertiesDialog.apps.length > 0
                                title: {
                                    var apps = propertiesDialog.apps
                                    for (var i = 0; i < apps.length; i++)
                                        if (apps[i].isDefault) return "Open with: " + apps[i].name
                                    return apps.length > 0 ? "Open with: " + apps[0].name : "Open with"
                                }
                                width: parent.width

                                Repeater {
                                    model: propertiesDialog.apps
                                    delegate: Rectangle {
                                        width: parent ? parent.width : 0; height: 30; radius: Theme.radiusSmall
                                        color: owItemMa.containsMouse
                                            ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1)
                                            : "transparent"
                                        Layout.fillWidth: true

                                        Image {
                                            id: owAppIcon
                                            source: modelData.iconName
                                                ? Theme.fileIconSource(modelData.iconName, "", 24, false)
                                                : ""
                                            sourceSize: Qt.size(18, 18)
                                            width: 18; height: 18
                                            anchors.left: parent.left; anchors.leftMargin: 10
                                            anchors.verticalCenter: parent.verticalCenter
                                            visible: modelData.iconName && status === Image.Ready
                                        }

                                        Text {
                                            textFormat: Text.PlainText
                                            text: modelData.name
                                            color: modelData.isDefault ? Theme.accent : Theme.text
                                            font.pointSize: Theme.fontSmall
                                            font.weight: modelData.isDefault ? Font.DemiBold : Font.Normal
                                            anchors.left: owAppIcon.visible ? owAppIcon.right : parent.left
                                            anchors.leftMargin: owAppIcon.visible ? 8 : 10
                                            anchors.verticalCenter: parent.verticalCenter
                                            anchors.right: owItemBadge.left; anchors.rightMargin: 4
                                            elide: Text.ElideRight
                                        }

                                        IconCheck {
                                            id: owItemBadge
                                            visible: modelData.isDefault
                                            size: 14; color: Theme.accent
                                            anchors.right: parent.right; anchors.rightMargin: 10
                                            anchors.verticalCenter: parent.verticalCenter
                                        }

                                        MouseArea {
                                            id: owItemMa; anchors.fill: parent; hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: {
                                                if (!modelData.isDefault) {
                                                    propertiesDialog.fileModelRef.setDefaultApp(propertiesDialog.props.mimeType, modelData.desktopFile)
                                                    propertiesDialog.apps = propertiesDialog.fileModelRef.availableApps(propertiesDialog.props.mimeType)
                                                }
                                            }
                                        }
                                    }
                                }

                                // "Other Application..." button
                                Rectangle {
                                    width: parent ? parent.width : 0; height: 30; radius: Theme.radiusSmall
                                    color: otherAppMa.containsMouse
                                        ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.1)
                                        : "transparent"
                                    Layout.fillWidth: true

                                    Row {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10
                                        spacing: 6

                                        Loader {
                                            source: Theme.iconComponentSource("IconSearch")
                                            width: 14; height: 14
                                            anchors.verticalCenter: parent.verticalCenter
                                            onLoaded: {
                                                item.size = 14
                                                item.color = Qt.binding(() => Theme.muted)
                                            }
                                        }

                                        Text {
                                            text: "Other Application\u2026"
                                            color: Theme.muted
                                            font.pointSize: Theme.fontSmall
                                            anchors.verticalCenter: parent.verticalCenter
                                        }
                                    }

                                    MouseArea {
                                        id: otherAppMa; anchors.fill: parent; hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            appChooserDialogLoader.active = true
                                            root.appChooserDialog.filePath = propertiesDialog.props.path || ""
                                            root.appChooserDialog.mimeType = propertiesDialog.props.mimeType || ""
                                            root.appChooserDialog.open()
                                        }
                                    }
                                }
                            }
                        }

                        // ══════════════════════════════════════════════
                        // TAB 1: Permissions
                        // ══════════════════════════════════════════════
                        Column {
                            id: permissionsTab
                            width: tabSlider.width; spacing: 0

                            Item { width: 1; height: 12 }

                            // Helper component for permission group
                            component PermGroup: Column {
                                property string groupLabel
                                property string userName
                                property int accessIdx: 0
                                signal accessChanged(int newIdx)
                                width: parent.width; spacing: 4

                                // Group header
                                Text {
                                    text: groupLabel
                                    color: Theme.text; font.pointSize: Theme.fontSmall; font.weight: Font.DemiBold
                                    leftPadding: 24
                                }

                                // User name (if any)
                                Text {
                                    text: userName; visible: userName !== ""
                                    color: Theme.subtext; font.pointSize: Theme.fontSmall
                                    leftPadding: 36
                                }

                                // Access selector row
                                Item {
                                    width: parent.width; height: 34
                                    Text {
                                        text: "Access"
                                        color: Theme.subtext; font.pointSize: Theme.fontSmall
                                        anchors.left: parent.left; anchors.leftMargin: 36
                                        anchors.verticalCenter: parent.verticalCenter
                                    }
                                    Q.Dropdown {
                                        model: propsBox.accessOptions
                                        currentIndex: accessIdx
                                        label: ""
                                        anchors.left: parent.left; anchors.leftMargin: 100
                                        anchors.right: parent.right; anchors.rightMargin: 24
                                        onSelected: (index, value) => accessChanged(index)
                                    }
                                }

                                Item { width: 1; height: 4 }
                            }

                            PermGroup {
                                groupLabel: "Owner"
                                userName: propertiesDialog.props.owner || ""
                                accessIdx: propertiesDialog.props.ownerAccess || 0
                                onAccessChanged: (idx) => {
                                    propertiesDialog.fileModelRef.setFilePermissions(propertiesDialog.props.path, idx, propertiesDialog.props.groupAccess || 0, propertiesDialog.props.otherAccess || 0)
                                    propertiesDialog.props = propertiesDialog.fileModelRef.fileProperties(propertiesDialog.props.path)
                                }
                            }

                            Q.Separator { width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter }

                            PermGroup {
                                groupLabel: "Group"
                                userName: propertiesDialog.props.group || ""
                                accessIdx: propertiesDialog.props.groupAccess || 0
                                onAccessChanged: (idx) => {
                                    propertiesDialog.fileModelRef.setFilePermissions(propertiesDialog.props.path, propertiesDialog.props.ownerAccess || 0, idx, propertiesDialog.props.otherAccess || 0)
                                    propertiesDialog.props = propertiesDialog.fileModelRef.fileProperties(propertiesDialog.props.path)
                                }
                            }

                            Q.Separator { width: parent.width - 48; anchors.horizontalCenter: parent.horizontalCenter }

                            PermGroup {
                                groupLabel: "Others"
                                userName: ""
                                accessIdx: propertiesDialog.props.otherAccess || 0
                                onAccessChanged: (idx) => {
                                    propertiesDialog.fileModelRef.setFilePermissions(propertiesDialog.props.path, propertiesDialog.props.ownerAccess || 0, propertiesDialog.props.groupAccess || 0, idx)
                                    propertiesDialog.props = propertiesDialog.fileModelRef.fileProperties(propertiesDialog.props.path)
                                }
                            }

                            Item { width: 1; height: 8 }
                        }

                            } // Row (tabSliderRow)
                        } // Item (tabSlider)

                        // ── Close button ──
                        Item {
                            width: parent.width; height: 48
                            Q.Button {
                                text: "Close"
                                variant: "primary"
                                size: "small"
                                anchors.right: parent.right; anchors.rightMargin: 20
                                anchors.verticalCenter: parent.verticalCenter
                                onClicked: propertiesDialog.close()
                            }
                        }
                    }
                }
            }
        }
    }
    readonly property var propertiesDialog: propertiesDialogLoader.item

    Loader {
        id: conflictDialogLoader
        objectName: "conflictDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            Q.Dialog {
                id: conflictDialog
                property alias errorText: conflictErrorText
                property alias renameField: conflictRenameField
                anchors.fill: parent
                z: 9998
                dialogWidth: 460
                title: root.transferMoveOperation ? "Move Conflict" : "Copy Conflict"
                initialFocusItem: conflictRenameField

                property var currentItem: ({})

                onRejected: {
                    root.resetTransferConflictState()
                    root.scheduleActivePaneFocus()
                }

                Text {
                    Layout.fillWidth: true
                    text: conflictDialog.currentItem.samePath
                        ? "\"" + (conflictDialog.currentItem.sourceName || "") + "\" is already in this folder."
                        : "\"" + (conflictDialog.currentItem.sourceName || "") + "\" already exists in the destination."
                    color: Theme.text
                    font.pointSize: Theme.fontNormal
                    wrapMode: Text.WordWrap
                }

                Text {
                    Layout.fillWidth: true
                    text: root.transferMoveOperation
                        ? "Choose whether to skip it, replace the existing item, or keep both with a new name."
                        : "Choose whether to skip it, overwrite the existing item, or keep both with a new name."
                    color: Theme.subtext
                    font.pointSize: Theme.fontNormal
                    wrapMode: Text.WordWrap
                }

                Q.TextField {
                    id: conflictRenameField
                    Layout.fillWidth: true
                    autoFocus: true
                    variant: "filled"
                    placeholder: "New name"
                    Keys.onReturnPressed: root.resolveTransferConflict("rename")
                    Keys.onEscapePressed: conflictDialog.reject()
                }

                Text {
                    id: conflictErrorText
                    Layout.fillWidth: true
                    visible: text !== ""
                    color: Theme.error
                    font.pointSize: Theme.fontSmall
                    wrapMode: Text.WordWrap
                }

                RowLayout {
                    Layout.alignment: Qt.AlignRight
                    spacing: 12

                    Q.Button {
                        id: cancelConflictButton
                        text: "Cancel"
                        variant: "ghost"
                        size: "small"
                        onClicked: conflictDialog.reject()
                    }

                    Q.Button {
                        id: skipConflictButton
                        text: "Skip"
                        variant: "ghost"
                        size: "small"
                        onClicked: root.resolveTransferConflict("skip")
                    }

                    Q.Button {
                        id: overwriteConflictButton
                        text: root.transferMoveOperation ? "Replace" : "Overwrite"
                        variant: "danger"
                        size: "small"
                        enabled: !(conflictDialog.currentItem.samePath || false)
                        onClicked: root.resolveTransferConflict("overwrite")
                    }

                    Q.Button {
                        id: renameConflictButton
                        text: "Rename"
                        variant: "primary"
                        size: "small"
                        onClicked: root.resolveTransferConflict("rename")
                    }
                }
            }
        }
    }
    readonly property var conflictDialog: conflictDialogLoader.item

    // ── Permanent Delete Confirmation Dialog ───────────────────────────────
    Loader {
        id: deleteConfirmDialogLoader
        objectName: "deleteConfirmDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            ConfirmDialog {
                title: "Permanently Delete?"
                confirmText: "Delete"
                message: root.deleteConfirmPaths.length === 1
                    ? "\"" + root.deleteConfirmPaths[0].substring(root.deleteConfirmPaths[0].lastIndexOf("/") + 1) + "\" will be permanently deleted. This cannot be undone."
                    : root.deleteConfirmPaths.length + " items will be permanently deleted. This cannot be undone."
                onAccepted: fileOps.deleteFiles(root.deleteConfirmPaths)
            }
        }
    }
    readonly property var deleteConfirmDialog: deleteConfirmDialogLoader.item

    // ── Bulk Custom Action Confirmation Dialog ──────────────────────────────
    Loader {
        id: customActionConfirmDialogLoader
        objectName: "customActionConfirmDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            ConfirmDialog {
                title: "Run on every selected item?"
                confirmText: "Run"
                confirmVariant: "primary"
                message: "\"" + root.pendingCustomAction.name + "\" runs once per item, so this starts "
                    + root.pendingCustomAction.paths.length + " processes at once."
                onAccepted: fileOps.runCustomAction(root.pendingCustomAction.command,
                                                    root.pendingCustomAction.paths)
            }
        }
    }
    readonly property var customActionConfirmDialog: customActionConfirmDialogLoader.item

    // ── Terminal paste confirmation ──────────────────────────────────────────
    // The shell has bracketed paste off, so each pasted line would run as
    // soon as it lands.
    property string pendingTerminalPaste: ""
    // The tab's view; null once that tab has closed.
    property var pendingTerminalPasteView: null
    Loader {
        id: terminalPasteConfirmDialogLoader
        objectName: "terminalPasteConfirmDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            ConfirmDialog {
                title: "Paste and run?"
                confirmText: "Paste"
                confirmVariant: "primary"
                message: "The clipboard holds more than one line, and what is running in the terminal "
                    + "gets each line as soon as it is pasted, as if Enter were pressed:\n\n" + root.pendingTerminalPaste.substring(0, 400)
                    + (root.pendingTerminalPaste.length > 400 ? "…" : "")
                onAccepted: {
                    const terminal = root.pendingTerminalPasteView
                    if (terminal) {
                        terminal.pasteText(root.pendingTerminalPaste)
                        terminal.forceActiveFocus()
                    }
                    root.pendingTerminalPaste = ""
                    root.pendingTerminalPasteView = null
                }
                onRejected: {
                    root.pendingTerminalPaste = ""
                    if (root.pendingTerminalPasteView)
                        root.pendingTerminalPasteView.forceActiveFocus()
                    root.pendingTerminalPasteView = null
                }
            }
        }
    }
    readonly property var terminalPasteConfirmDialog: terminalPasteConfirmDialogLoader.item

    // ── Run Executable Dialog ────────────────────────────────────────────────
    // Activating a program asks instead of handing it to xdg-open, which has
    // no idea how to "open" a script or binary (#48).
    Loader {
        id: runExecutableDialogLoader
        objectName: "runExecutableDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            Q.Dialog {
                id: runDialog
                title: "Run \"" + root.runCandidatePath.substring(root.runCandidatePath.lastIndexOf("/") + 1) + "\"?"
                dialogWidth: 400
                initialFocusItem: runButton

                Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: "This file is a program. Run it, run it in a terminal, or open it with an application."
                    color: Theme.subtext
                    font.pointSize: Theme.fontNormal
                    wrapMode: Text.WordWrap
                }

                RowLayout {
                    Layout.alignment: Qt.AlignRight
                    spacing: 12

                    Q.Button {
                        id: openButton
                        text: "Open"
                        variant: "ghost"
                        size: "small"
                        KeyNavigation.right: terminalButton
                        KeyNavigation.tab: terminalButton
                        KeyNavigation.backtab: runButton
                        onClicked: {
                            runDialog.close()
                            fileOps.openFile(root.runCandidatePath)
                            recentFiles.addRecent(root.runCandidatePath)
                        }
                    }
                    Q.Button {
                        id: terminalButton
                        text: "Run in Terminal"
                        variant: "ghost"
                        size: "small"
                        KeyNavigation.left: openButton
                        KeyNavigation.right: runButton
                        KeyNavigation.tab: runButton
                        KeyNavigation.backtab: openButton
                        onClicked: {
                            runDialog.close()
                            fileOps.runExecutable(root.runCandidatePath, true)
                        }
                    }
                    Q.Button {
                        id: runButton
                        text: "Run"
                        variant: "primary"
                        size: "small"
                        KeyNavigation.left: terminalButton
                        KeyNavigation.tab: openButton
                        KeyNavigation.backtab: terminalButton
                        onClicked: {
                            runDialog.close()
                            fileOps.runExecutable(root.runCandidatePath, false)
                        }
                    }
                }
            }
        }
    }
    readonly property var runExecutableDialog: runExecutableDialogLoader.item

    // ── Empty Trash Confirmation Dialog ──────────────────────────────────────
    Loader {
        id: emptyTrashConfirmDialogLoader
        objectName: "emptyTrashConfirmDialogLoader"
        anchors.fill: parent
        z: 9998
        active: false
        sourceComponent: Component {
            ConfirmDialog {
                title: "Empty Trash?"
                confirmText: "Empty Trash"
                message: "All items in the Trash will be permanently deleted. This cannot be undone."
                onAccepted: fileOps.emptyTrash()
            }
        }
    }
    readonly property var emptyTrashConfirmDialog: emptyTrashConfirmDialogLoader.item

    // ── Context Menu ────────────────────────────────────────────────────────
    Loader {
        id: contextMenuLoader
        objectName: "contextMenuLoader"
        anchors.fill: parent
        z: 9999
        active: false
        sourceComponent: Component {
            ContextMenu {
                objectName: "contextMenu"
                blurSource: mainContent

                fileModel: root.paneBaseModel(root.activePane)
                splitViewEnabled: root.splitViewEnabled()
                isTrashView: root.isTrashView
                currentViewMode: tabModel.activeTab ? tabModel.activeTab.viewMode : "grid"
                currentSortBy: tabModel.activeTab ? tabModel.activeTab.sortBy : "name"
                currentSortAscending: tabModel.activeTab ? tabModel.activeTab.sortAscending : true

                onOpenRequested: (path, isDir) => {
                    if (isDir)
                        root.navigateActivePaneTo(path)
                    else
                        fileOps.openFile(path)
                }
                onOpenInNewTabRequested: (path) => root.openPathInNewTab(path)
                onOpenWithRequested: (path, desktopFile) => fileOps.openFileWith(path, desktopFile)
                onSetDefaultAppRequested: (mimeType, desktopFile) => {
                    root.paneBaseModel(root.activePane).setDefaultApp(mimeType, desktopFile)
                }
                onChooseAppRequested: (path, mimeType) => {
                    appChooserDialogLoader.active = true
                    root.appChooserDialog.filePath = path
                    root.appChooserDialog.mimeType = mimeType
                    root.appChooserDialog.open()
                }

                onCustomActionRunRequested: (name, command, paths) => {
                    root.runCustomActionOnPaths(name, command, paths)
                }

                onCutRequested: (paths) => clipboard.cut(paths)

                onCopyRequested: (paths) => clipboard.copy(paths)

                onPasteRequested: (destPath) => {
                    root.pasteIntoDirectory(destPath)
                }

                onCopyPathRequested: (path) => fileOps.copyPathToClipboard(path)

                onRenameRequested: (path) => root.openRenameDialogForPath(path)
                onBulkRenameRequested: (paths) => root.openBulkRenameDialog(paths)

                onTrashRequested: (paths) => {
                    var hasRemotePath = false
                    for (var i = 0; i < paths.length; ++i) {
                        if (fileOps.isRemotePath(paths[i])) {
                            hasRemotePath = true
                            break
                        }
                    }

                    if (hasRemotePath)
                        fileOps.trashFiles(paths)
                    else
                        undoManager.trashFiles(paths)
                }
                onRestoreRequested: (paths) => fileOps.restoreFromTrash(paths)
                onEmptyTrashRequested: root.openDialog(emptyTrashConfirmDialogLoader)
                onSaveSplitRequested: (paths) => root.saveSelectedFolders(paths)

                onDeleteRequested: (paths) => {
                    deleteConfirmPaths = paths
                    root.openDialog(deleteConfirmDialogLoader)
                }

                onOpenInTerminalRequested: (path) => {
                    root.openTerminalAt(path)
                }
                onOpenInOtherTerminalRequested: (path) => root.openTerminalAt(path, true)

                onNewFolderRequested: (parentPath) => {
                    root.showNewFolderDialog(parentPath)
                }

                onNewFileRequested: (parentPath) => {
                    root.showNewFileDialog(parentPath)
                }

                onSelectAllRequested: {
                    var view = root.activeFileView()
                    if (view) view.selectAll()
                }

                onPropertiesRequested: (path) => {
                    root.showPropertiesFor(path)
                }

                onSplitViewRequested: (path) => {
                    root.openPathInSplitView(path)
                }

                onAddFavouriteRequested: (path) => root.addFavourite(path)

                onCustomActionRequested: (action) => {
                    if (action === "close_split")
                        root.toggleSplitView()
                    else if (action === "save_current_split")
                        root.saveCurrentSplit()
                    else if (action === "copy_other_pane" || action === "move_other_pane")
                        root.transferToOtherPane(action === "move_other_pane", root.contextMenu.selectedPaths)
                }

                onViewModeRequested: (mode) => {
                    if (tabModel.activeTab) tabModel.activeTab.viewMode = mode
                }

                onSortRequested: (column, ascending) => root.applySortChange(column, ascending)
            }
        }
    }
    readonly property var contextMenu: contextMenuLoader.item

    Loader {
        id: sidebarContextMenuLoader
        objectName: "sidebarContextMenuLoader"
        anchors.fill: parent
        z: 9999
        active: false
        sourceComponent: Component {
            ContextMenu {
                menuWidth: 220

                property var sidebarItem: ({})

                onEmptyTrashRequested: root.openDialog(emptyTrashConfirmDialogLoader)

                onOpenRequested: (path) => {
                    if (sidebarItem.isRecents) {
                        root.openRecents()
                        return
                    }

                    root.navigateActivePaneTo(path)
                }

                onOpenInNewTabRequested: (path) => {
                    if (path)
                        root.openPathInNewTab(path)
                }

                onSplitViewRequested: (path) => {
                    if (path)
                        root.openPathInSplitView(path)
                }

                onPropertiesRequested: (path) => {
                    if (path)
                        root.showPropertiesFor(path)
                }

                onOpenInTerminalRequested: (path) => {
                    if (path)
                        root.openTerminalAt(path)
                }
                onOpenInOtherTerminalRequested: (path) => {
                    if (path)
                        root.openTerminalAt(path, true)
                }

                onCustomActionRequested: (action) => {
                    if (action === "open_saved_split") {
                        root.restoreSavedSplit(bookmarks.splitAt(sidebarItem.index))
                    } else if (action === "renamebookmark") {
                        if ((sidebarItem.kind === "bookmark" || sidebarItem.kind === "savedSplit") && sidebarItem.index >= 0)
                            sidebarPanel.startBookmarkRename(sidebarItem.index)
                    } else if (action === "removebookmark") {
                        if ((sidebarItem.kind === "bookmark" || sidebarItem.kind === "savedSplit") && sidebarItem.index >= 0)
                            bookmarks.removeBookmark(sidebarItem.index)
                    } else if (action === "hidequickaccess") {
                        if (sidebarItem.kind === "quickAccess" && sidebarItem.name) {
                            var hidden = config.hiddenQuickAccess.slice()
                            if (hidden.indexOf(sidebarItem.name) < 0) {
                                hidden.push(sidebarItem.name)
                                config.saveSettings({ hiddenQuickAccess: hidden })
                                toast.show(sidebarItem.name + " hidden — restore it in Settings → Layout", "info")
                            }
                        }
                    } else if (action === "mountdevice") {
                        if (sidebarItem.backend === "mtp-missing") {
                            toast.show(runtimeFeatures.installHint("mtpDevice"), "info")
                        } else if (sidebarItem.backend === "udisks2" && !runtimeFeatures.udisksctlAvailable) {
                            toast.show(runtimeFeatures.installHint("deviceMount"), "info")
                        } else if (sidebarItem.kind === "device" && sidebarItem.index >= 0) {
                            devices.mount(sidebarItem.index)
                        }
                    } else if (action === "unmountdevice") {
                        if (sidebarItem.backend === "udisks2" && !runtimeFeatures.udisksctlAvailable) {
                            toast.show(runtimeFeatures.installHint("deviceMount"), "info")
                        } else if (sidebarItem.kind === "device" && sidebarItem.index >= 0) {
                            devices.unmount(sidebarItem.index)
                        }
                    }
                }

                onVisibleChanged: {
                    if (!visible)
                        sidebarItem = ({})
                }
            }
        }
    }
    readonly property var sidebarContextMenu: sidebarContextMenuLoader.item

    // ── Keyboard Shortcuts ──────────────────────────────────────────────────

    // Tab management
    Shortcut {
        sequence: config.shortcutMap["new_tab"]
        onActivated: tabModel.addTab()
    }

    Shortcut {
        sequence: config.shortcutMap["new_window"]
        onActivated: fileOps.openNewWindow(root.panePath(root.activePane))
    }

    Shortcut {
        sequence: config.shortcutMap["close_tab"]
        onActivated: {
            if (tabModel.count > 1) tabModel.closeTab(tabModel.activeIndex)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["reopen_tab"]
        onActivated: tabModel.reopenClosedTab()
    }

    // Ctrl+Tab / Ctrl+Shift+Tab, with the PageUp/PageDown pair browsers use.
    Shortcut {
        sequences: [config.shortcutMap["next_tab"], "Ctrl+PgDown"]
        onActivated: tabModel.activeIndex = (tabModel.activeIndex + 1) % tabModel.count
    }

    Shortcut {
        sequences: [config.shortcutMap["previous_tab"], "Ctrl+PgUp"]
        onActivated: tabModel.activeIndex =
            (tabModel.activeIndex - 1 + tabModel.count) % tabModel.count
    }

    // Alt+1..9 jump straight to a tab; Alt+9 is the last one, as in browsers.
    Instantiator {
        model: 9
        delegate: Shortcut {
            required property int index
            sequence: "Alt+" + (index + 1)
            onActivated: tabModel.activeIndex =
                index === 8 ? tabModel.count - 1 : Math.min(index, tabModel.count - 1)
        }
    }

    // Custom actions that declare a `shortcut` get a binding of their own.
    Instantiator {
        model: config.customContextActions
        delegate: Shortcut {
            required property var modelData
            required property int index
            sequence: modelData.shortcut || ""
            onActivated: root.runCustomContextAction(index)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["open_in_new_tab"]
        onActivated: root.openPathInNewTab(root.currentOrSelectedDirectoryPath())
    }

    Shortcut {
        sequence: config.shortcutMap["add_to_favourites"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.addFavourite(root.currentOrSelectedDirectoryPath())
    }

    Shortcut {
        sequence: config.shortcutMap["open_in_split"]
        // No target (e.g. an unmounted or several drives selected in
        // Computer) means nothing to open, as for open_in_new_tab; an empty
        // path would make openPathInSplitView fall back to the pane itself.
        onActivated: {
            const path = root.currentOrSelectedDirectoryPath()
            if (path) root.openPathInSplitView(path)
        }
    }

    // Navigation
    Shortcut {
        sequence: config.shortcutMap["back"]
        onActivated: root.goActivePaneBack()
    }

    Shortcut {
        sequence: "Backspace"
        onActivated: root.goActivePaneBack()
    }

    Shortcut {
        sequence: config.shortcutMap["forward"]
        onActivated: root.goActivePaneForward()
    }

    Shortcut {
        sequence: config.shortcutMap["parent"]
        onActivated: root.goActivePaneUp()
    }

    Shortcut {
        sequence: config.shortcutMap["home"]
        onActivated: root.goHome()
    }

    Shortcut {
        sequence: config.shortcutMap["refresh"]
        onActivated: {
            if (root.paneIsComputer(activePane)) {
                const view = root.activeSubView()
                if (view && view.refresh)
                    view.refresh()
                return
            }
            fsModel.refresh()
            splitFsModel.refresh()
        }
    }

    // Toggle hidden files
    Shortcut {
        sequence: config.shortcutMap["toggle_hidden"]
        onActivated: fsModel.showHidden = !fsModel.showHidden
    }

    // Toggle transparency
    Shortcut {
        sequence: config.shortcutMap["toggle_transparency"]
        onActivated: config.saveSettings({ transparencyEnabled: !config.transparencyEnabled })
    }

    // Open config.toml in the default editor — saves live-reload
    Shortcut {
        sequence: config.shortcutMap["edit_config"]
        onActivated: {
            // The file only exists once something has been saved, so seed it
            // with the current theme/transparency before handing it to $EDITOR.
            if (!fileOps.pathExists(config.configPath)) {
                config.saveSettings({
                    theme: config.theme,
                    transparencyEnabled: config.transparencyEnabled,
                    transparencyLevel: config.transparencyLevel
                })
            }
            fileOps.openInEditor(config.configPath)
        }
    }

    // Toggle path bar focus (Ctrl+L-like)
    Shortcut {
        sequence: config.shortcutMap["path_bar"]
        onActivated: toolbar.startEditing()
    }

    // Toggle sidebar
    Shortcut {
        sequence: config.shortcutMap["toggle_sidebar"]
        onActivated: root.toggleSidebar()
    }

    Shortcut {
        sequence: config.shortcutMap["split_view"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.toggleSplitView()
    }

    Shortcut {
        sequence: config.shortcutMap["focus_left_pane"]
        onActivated: root.setActivePane("primary")
    }

    Shortcut {
        sequence: config.shortcutMap["focus_right_pane"]
        onActivated: root.setActivePane("secondary")
    }

    Shortcut {
        sequence: config.shortcutMap["focus_up_pane"]
        onActivated: {
            if (root.isSplitHorizontal) root.setActivePane("primary")
        }
    }

    Shortcut {
        sequence: config.shortcutMap["focus_down_pane"]
        onActivated: {
            if (root.isSplitHorizontal) root.setActivePane("secondary")
        }
    }

    Shortcut {
        sequence: config.shortcutMap["toggle_split_orientation"]
        onActivated: root.toggleSplitOrientation()
    }

    Shortcut {
        sequence: config.shortcutMap["focus_next_pane"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.focusNextPane()
    }

    Shortcut {
        sequence: config.shortcutMap["focus_previous_pane"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.focusNextPane()
    }

    Shortcut {
        sequence: config.shortcutMap["focus_previous_column"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.focusColumn(-1)
    }
    Shortcut {
        sequence: config.shortcutMap["focus_next_column"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.focusColumn(1)
    }
    Shortcut {
        sequence: config.shortcutMap["copy_to_other_pane"]
        enabled: root.paneCommandsEnabled() && !root.previewOwnsFocus()
        onActivated: root.transferToOtherPane(false)
    }
    Shortcut {
        sequence: config.shortcutMap["move_to_other_pane"]
        enabled: root.paneCommandsEnabled() && !root.previewOwnsFocus()
        onActivated: root.transferToOtherPane(true)
    }
    // Interface text size. A focused preview zooms itself with the same keys
    // (PreviewZoomControls), and editors, the terminal and dialogs keep them.
    Shortcut {
        sequences: [config.shortcutMap["text_larger"], "Ctrl+="]
        enabled: root.paneCommandsEnabled() && !root.previewOwnsFocus()
        onActivated: primaryFileViewContainer.interfaceZoom.adjust(1)
    }
    Shortcut {
        sequence: config.shortcutMap["text_smaller"]
        enabled: root.paneCommandsEnabled() && !root.previewOwnsFocus()
        onActivated: primaryFileViewContainer.interfaceZoom.adjust(-1)
    }
    Shortcut {
        sequence: config.shortcutMap["text_reset"]
        enabled: root.paneCommandsEnabled() && !root.previewOwnsFocus()
        onActivated: primaryFileViewContainer.interfaceZoom.reset()
    }
    Shortcut {
        sequences: [config.shortcutMap["icons_larger"], "Ctrl+Alt+="]
        enabled: root.paneCommandsEnabled()
        onActivated: root.resizeGridIcons(1)
    }
    Shortcut {
        sequence: config.shortcutMap["icons_smaller"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.resizeGridIcons(-1)
    }
    Shortcut {
        sequence: config.shortcutMap["icons_reset"]
        enabled: root.paneCommandsEnabled()
        onActivated: root.resizeGridIcons(0)
    }

    // View mode switching
    Shortcut {
        sequence: config.shortcutMap["grid_view"]
        onActivated: { if (tabModel.activeTab) tabModel.activeTab.viewMode = "grid" }
    }

    Shortcut {
        sequence: config.shortcutMap["miller_view"]
        onActivated: { if (tabModel.activeTab) tabModel.activeTab.viewMode = "miller" }
    }

    Shortcut {
        sequence: config.shortcutMap["compact_view"]
        onActivated: { if (tabModel.activeTab) tabModel.activeTab.viewMode = "compact" }
    }

    Shortcut {
        sequence: config.shortcutMap["detailed_view"]
        onActivated: { if (tabModel.activeTab) tabModel.activeTab.viewMode = "detailed" }
    }

    // File operations
    Shortcut {
        sequence: config.shortcutMap["copy"]
        onActivated: {
            var paths = getSelectedPaths()
            if (paths.length > 0) clipboard.copy(paths)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["cut"]
        onActivated: {
            var paths = getSelectedPaths()
            if (paths.length > 0) clipboard.cut(paths)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["paste"]
        onActivated: {
            if (!clipboard.hasContent && !fileOps.hasClipboardImage()) return
            if (root.paneIsRecents(activePane)) return
            var dest = panePath(activePane)
            if (dest === "") return
            root.pasteIntoDirectory(dest)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["trash"]
        onActivated: {
            var paths = getSelectedPaths()
            if (paths.length === 0) return
            if (root.isTrashView) {
                deleteConfirmPaths = paths
                root.openDialog(deleteConfirmDialogLoader)
            } else {
                var hasRemotePath = false
                for (var i = 0; i < paths.length; ++i) {
                    if (fileOps.isRemotePath(paths[i])) {
                        hasRemotePath = true
                        break
                    }
                }

                if (hasRemotePath)
                    fileOps.trashFiles(paths)
                else
                    undoManager.trashFiles(paths)
            }
        }
    }

    Shortcut {
        sequence: config.shortcutMap["permanent_delete"]
        onActivated: {
            var paths = getSelectedPaths()
            if (paths.length > 0) {
                deleteConfirmPaths = paths
                root.openDialog(deleteConfirmDialogLoader)
            }
        }
    }

    Shortcut {
        sequence: config.shortcutMap["undo"]
        onActivated: { if (undoManager.canUndo) undoManager.undo() }
    }

    Shortcut {
        sequence: config.shortcutMap["redo"]
        onActivated: { if (undoManager.canRedo) undoManager.redo() }
    }

    Shortcut {
        sequence: config.shortcutMap["select_all"]
        onActivated: {
            var view = root.activeFileView()
            if (view) view.selectAll()
        }
    }

    Shortcut {
        sequence: config.shortcutMap["context_menu"]
        onActivated: root.showContextMenuForActiveSelection()
    }

    Shortcut {
        sequence: "Menu"
        onActivated: root.showContextMenuForActiveSelection()
    }

    Shortcut {
        sequence: config.shortcutMap["open_terminal"]
        onActivated: {
            var path = root.selectedOrCurrentTerminalPath()
            if (root.isLocalPath(path))
                root.openTerminalAt(path)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["toggle_terminal"]
        enabled: root.builtinTerminalAvailable
        onActivated: root.toggleTerminalPanel()
    }

    Shortcut {
        sequence: config.shortcutMap["properties"]
        onActivated: {
            var path = root.selectedOrCurrentPropertiesPath()
            if (path)
                root.showPropertiesFor(path)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["rename"]
        onActivated: {
            var paths = getSelectedPaths()
            root.toggleRenameWorkflow(paths)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["new_folder"]
        onActivated: {
            var dest = root.isRecentsView ? "" : panePath(activePane)
            root.toggleNewFolderDialog(dest)
        }
    }

    Shortcut {
        sequence: config.shortcutMap["new_file"]
        onActivated: {
            var dest = root.isRecentsView ? "" : panePath(activePane)
            root.toggleNewFileDialog(dest)
        }
    }

    // Quick preview (spacebar)
    Shortcut {
        sequence: config.shortcutMap["quick_preview"]
        onActivated: {
            if (root.quickPreview && root.quickPreview.active) {
                root.quickPreview.active = false
                return
            }
            var paths = getSelectedPaths()
            if (paths.length === 0) return
            root.showQuickPreview(paths[0])
        }
    }

    // Search
    Shortcut {
        sequence: config.shortcutMap["search"]
        onActivated: {
            if (root.searchMode) root.closeSearch()
            else root.openSearch()
        }
    }

    Shortcut {
        sequence: config.shortcutMap["settings"]
        onActivated: root.openSettingsPanel()
    }

    Shortcut {
        sequence: config.shortcutMap["keyboard_shortcuts"]
        onActivated: root.openKeyboardShortcutsDialog()
    }

    Shortcut {
        sequence: "Escape"
        enabled: root.searchMode
                 && !(contextMenuLoader.item && contextMenuLoader.item.visible)
                 && !(sidebarContextMenuLoader.item && sidebarContextMenuLoader.item.visible)
                 && !(root.quickPreview && root.quickPreview.active)
                 && !(root.bulkRenameDialog && root.bulkRenameDialog.visible)
                 && !(root.settingsPanel && root.settingsPanel.visible)
                 && !(root.shortcutsDialog && root.shortcutsDialog.visible)
                 && !root.isShown(root.renameDialog)
                 && !root.isShown(root.newFolderDialog)
                 && !root.isShown(root.newFileDialog)
                 && !root.isShown(root.unlockDeviceDialog)
                 && !root.isShown(root.deleteConfirmDialog)
                 && !root.isShown(root.emptyTrashConfirmDialog)
        onActivated: root.closeSearch()
    }

    function sidebarMenuItems(item) {
        if (!item)
            return []

        if (item.kind === "quickAccess") {
            const hideEntry = { text: "Hide from Sidebar", shortcut: "", action: "hidequickaccess" }

            if (item.isRecents)
                return [
                    { text: "Open", shortcut: "", action: "open" },
                    { separator: true },
                    hideEntry
                ]

            if (root.isComputerPath(item.path))
                return [
                    { text: "Open", shortcut: config.shortcutMap["open"] || "Return", action: "open" },
                    { text: "Open in New Tab", shortcut: "", action: "opennewtab" },
                    { text: "Open in Split View", shortcut: "", action: "split_open", icon: "SquareSplitHorizontal" },
                    { separator: true },
                    hideEntry
                ]

            if (fileOps.isTrashPath(item.path))
                return [
                    { text: "Open", shortcut: config.shortcutMap["open"] || "Return", action: "open" },
                    { text: "Open in New Tab", shortcut: "", action: "opennewtab" },
                    { text: "Open in Split View", shortcut: "", action: "split_open", icon: "SquareSplitHorizontal" },
                    { separator: true },
                    { text: "Empty Trash", shortcut: "", action: "emptytrash", destructive: true },
                    { separator: true },
                    hideEntry
                ]

            return [
                { text: "Open", shortcut: config.shortcutMap["open"] || "Return", action: "open" },
                { text: "Open in New Tab", shortcut: "", action: "opennewtab" },
                { text: "Open in Split View", shortcut: "", action: "split_open", icon: "SquareSplitHorizontal" },
                { separator: true },
                { text: "Open in Terminal", shortcut: "", action: "terminal" },
                ...root.otherTerminalItems(),
                { text: "Properties", shortcut: "", action: "properties" },
                { separator: true },
                hideEntry
            ]
        }

        if (item.kind === "bookmark") {
            return [
                { text: "Open", shortcut: config.shortcutMap["open"] || "Return", action: "open" },
                { text: "Open in New Tab", shortcut: "", action: "opennewtab" },
                { text: "Open in Split View", shortcut: "", action: "split_open", icon: "SquareSplitHorizontal" },
                { separator: true },
                { text: "Open in Terminal", shortcut: "", action: "terminal" },
                ...root.otherTerminalItems(),
                { text: "Properties", shortcut: "", action: "properties" },
                { separator: true },
                { text: "Rename", shortcut: "", action: "renamebookmark" },
                { text: "Remove from Bookmarks", shortcut: "", action: "removebookmark", destructive: true }
            ]
        }

        if (item.kind === "savedSplit") {
            return [
                { text: "Open", shortcut: "", action: "open_saved_split", icon: "SquareSplitHorizontal" },
                { separator: true },
                { text: "Rename", shortcut: "", action: "renamebookmark" },
                { text: "Remove from Bookmarks", shortcut: "", action: "removebookmark", destructive: true }
            ]
        }

        if (item.kind === "device") {
            if (!item.mounted)
                return [
                    { text: item.backend === "mtp-missing" ? "How to Open…" : "Mount",
                      shortcut: "", action: "mountdevice" }
                ]

            return [
                { text: "Open", shortcut: config.shortcutMap["open"] || "Return", action: "open" },
                { text: "Open in New Tab", shortcut: "", action: "opennewtab" },
                { text: "Open in Split View", shortcut: "", action: "split_open", icon: "SquareSplitHorizontal" },
                { separator: true },
                { text: "Open in Terminal", shortcut: "", action: "terminal" },
                ...root.otherTerminalItems(),
                { text: "Properties", shortcut: "", action: "properties" },
                { separator: true },
                { text: "Unmount", shortcut: "", action: "unmountdevice" }
            ]
        }

        return []
    }

    // Callbacks waiting on one operation's id. A JS
    // fileOps.operationFinished.connect(function(success, error, id)) never
    // receives that third argument — only a Connections handler does — so
    // every such callback compared `undefined` against its id and silently
    // never ran. Everything waiting on a specific operation goes through here.
    property var _operationCallbacks: ({})

    function whenOperationFinishes(opId, callback) {
        if (opId < 0)
            return
        var pending = root._operationCallbacks
        pending[opId] = callback
        root._operationCallbacks = pending
    }

    function handlePaneFileActivated(pane, filePath, isDirectory) {
        root.setActivePane(pane)

        if (isDirectory) {
            root.navigatePaneTo(pane, filePath)
        } else if (fileOps.isExecutable(filePath)) {
            root.runCandidatePath = filePath
            root.openDialog(runExecutableDialogLoader)
        } else if (fileOps.isArchive(filePath)) {
            // Into a fresh folder next to the archive: extracting into the
            // parent directory would silently replace files with the same
            // names ("Extract Here" in the context menu still does that, on
            // purpose).
            var dest = fileOps.newExtractionFolder(filePath)
            if (!dest)
                return
            root.trackArchiveExtraction(pane, filePath, dest, fileOps.archivePassword(filePath))
        } else {
            fileOps.openFile(filePath)
            recentFiles.addRecent(filePath)
        }
    }

    // Runs an extraction and navigates the pane into the destination folder
    // once it succeeds (used by Enter-on-archive and by password retries).
    function trackArchiveExtraction(pane, archivePath, dest, password) {
        var opId = fileOps.extractArchive(archivePath, dest, password)
        if (opId < 0)
            return
        root.whenOperationFinishes(opId, function(success, error) {
            if (success) {
                // Whatever password got us here was the right one, so the
                // prompt (still open while it was being proved) is done.
                if (root.archivePasswordDialog && root.archivePasswordDialog.visible) {
                    root.passwordDialogContext = null
                    root.archivePasswordDialog.succeeded()
                }
                if (pane)
                    root.navigatePaneTo(pane, dest)
                else
                    root.navigateActivePaneTo(dest)
            }
        })
    }

    // Asking may be a first ask (open the dialog) or the answer to one the
    // user just gave (report into the dialog already up, without closing it).
    function askArchivePassword(path, dest, retry) {
        root.passwordDialogContext = { path: path, dest: dest }
        archivePasswordDialogLoader.active = true
        if (retry && root.archivePasswordDialog.visible)
            root.archivePasswordDialog.failed()
        else
            root.archivePasswordDialog.openFor(path)
    }

    function handleArchivePasswordConfirmed(password) {
        // Kept, not cleared: the dialog stays open until the password is
        // proved, and a refusal asks again for this same archive.
        var ctx = root.passwordDialogContext
        if (!ctx || !ctx.path)
            return
        fileOps.cacheArchivePassword(ctx.path, password)
        if (ctx.dest)
            root.trackArchiveExtraction(null, ctx.path, ctx.dest, password)
        // Only when the preview is actually on screen: the dialog also opens
        // from an extraction, where reloading would run a preview nobody asked
        // for, on whatever file the closed overlay was last pointed at.
        if (root.quickPreview && root.quickPreview.active)
            root.quickPreview.reloadAfterUnlock()
    }

    function showContextMenuForPane(pane, filePath, isDirectory, position) {
        root.setActivePane(pane)

        var currentDir = panePath(pane)
        contextMenuLoader.active = true
        const menu = root.contextMenu
        menu.targetPath = filePath !== "" ? filePath : currentDir
        menu.targetIsDir = filePath !== "" ? isDirectory : true
        menu.isEmptySpace = (filePath === "")
        // A folder row offers itself; empty space offers the folder shown,
        // except in Recents and search results, which are not one folder.
        menu.favouritePath = filePath !== ""
            ? (isDirectory ? root.favouriteCandidate(filePath) : "")
            : (root.paneIsRecents(pane) || root.paneSearchMode(pane) ? "" : root.favouriteCandidate(currentDir))
        var sel = getSelectedPaths(pane)
        menu.selectedPaths = (sel.length > 1) ? sel : (filePath !== "" ? [filePath] : [])
        var selectedItems = getSelectedItems(pane)
        menu.selectedFolderPaths = selectedItems.length === 2
                && selectedItems[0].isDir && selectedItems[1].isDir
            ? [selectedItems[0].path, selectedItems[1].path]
            : []
        menu.popup(position.x, position.y)
    }

    function openPathInSplitView(path) {
        if (!tabModel.activeTab)
            return

        var targetPath = path || panePath(activePane)
        if (!targetPath)
            return

        root.clearPaneSearch("secondary")
        root.setPaneRecents("secondary", false)
        tabModel.activeTab.resetSecondaryTo(targetPath)

        if (!tabModel.activeTab.splitViewEnabled)
            tabModel.activeTab.splitViewEnabled = true

        root.setActivePane("secondary")
    }

    function pasteIntoDirectory(destPath) {
        if (!destPath || root.isComputerPath(destPath))
            return

        if (clipboard.hasContent) {
            var wasCut = clipboard.isCut
            var items = clipboard.paths
            if (!items || items.length === 0) return
            beginTransfer(items, destPath, wasCut, wasCut)
            return
        }

        if (fileOps.isRemotePath(destPath))
            return

        if (fileOps.hasClipboardImage())
            fileOps.pasteClipboardImage(destPath)
    }

    // ── Layout ──────────────────────────────────────────────────────────────
    RowLayout {
        id: mainContent
        anchors.fill: parent
        spacing: 0
        LayoutMirroring.enabled: config.sidebarPosition === "right"
        LayoutMirroring.childrenInherit: false

        // Sidebar (full height, animated)
        Item {
                id: sidebarHost
                Layout.preferredWidth: root.sidebarVisible ? root.sidebarWidth : 0
                Layout.fillHeight: true
                clip: true

                Behavior on Layout.preferredWidth {
                    enabled: !root.sidebarResizeActive
                    NumberAnimation { duration: Theme.animDuration; easing.type: Theme.animEasingTransition; easing.bezierCurve: Theme.animBezierCurve }
                }

                Sidebar {
                    id: sidebarPanel
                    objectName: "sidebarPanel"
                    width: root.sidebarWidth
                    height: parent.height
                    tooltipLayer: sidebarTooltipLayer
                    currentPath: panePath(activePane)
                    activeSplitVisible: root.activeSplitUnsaved
                    activeSplitPrimaryPath: tabModel.activeTab ? tabModel.activeTab.currentPath : ""
                    activeSplitSecondaryPath: tabModel.activeTab ? tabModel.activeTab.secondaryCurrentPath : ""
                    activeSplitHorizontal: root.isSplitHorizontal
                    trashPath: root.unifiedTrashPath
                    isRecentsView: root.isRecentsView
                    onBookmarkClicked: path => root.navigateActivePaneTo(path)
                    onSavedSplitClicked: (split) => {
                        root.restoreSavedSplit(split)
                    }
                    onSaveActiveSplitRequested: (index) => root.saveCurrentSplit(index)
                    onRenamingBookmarkIndexChanged: {
                        if (renamingBookmarkIndex < 0)
                            root.scheduleActivePaneFocus()
                    }
                    onSidebarContextMenuRequested: (item, position) => {
                        sidebarContextMenuLoader.active = true
                        const menu = root.sidebarContextMenu
                        menu.sidebarItem = item
                        menu.contextData = item
                        menu.customItems = root.sidebarMenuItems(item)
                        menu.targetPath = item.path || ""
                        menu.targetIsDir = !!item.path
                        menu.isEmptySpace = false
                        menu.selectedPaths = item.path ? [item.path] : []
                        menu.selectedFolderPaths = []
                        menu.popup(position.x, position.y)
                    }
                    onRecentsClicked: root.openRecents()
                    onCollapseClicked: root.toggleSidebar()
                    onFeatureHintRequested: (message) => toast.show(message, "info")
                }

                MouseArea {
                    id: sidebarResizeHandle
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.right: config.sidebarPosition === "right" ? undefined : parent.right
                    anchors.left: config.sidebarPosition === "right" ? parent.left : undefined
                    width: 10
                    hoverEnabled: true
                    enabled: root.sidebarVisible
                    cursorShape: Qt.SizeHorCursor
                    z: 10

                    onPressed: (mouse) => {
                        root.sidebarResizeActive = true
                        root.sidebarResizeStartGlobalX = sidebarResizeHandle.mapToItem(mainContent, mouse.x, mouse.y).x
                        root.sidebarResizeStartWidth = root.sidebarWidth
                        mouse.accepted = true
                    }

                    onPositionChanged: (mouse) => {
                        if (!pressed)
                            return
                        var globalX = sidebarResizeHandle.mapToItem(mainContent, mouse.x, mouse.y).x
                        var delta = globalX - root.sidebarResizeStartGlobalX
                        if (config.sidebarPosition === "right") delta = -delta
                        root.sidebarWidth = root.clampedSidebarWidth(root.sidebarResizeStartWidth + delta)
                        mouse.accepted = true
                    }

                    onReleased: {
                        root.sidebarResizeActive = false
                        config.saveSidebarWidth(root.sidebarWidth)
                    }

                    onCanceled: {
                        root.sidebarResizeActive = false
                        config.saveSidebarWidth(root.sidebarWidth)
                    }

                    preventStealing: true
                }
        }

        // Right panel: toolbar + content
        Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                Rectangle {
                    visible: root.sidebarVisible
                    x: config.sidebarPosition === "right" ? parent.width - 1 : -1
                    y: 0
                    width: 2
                    height: toolbar.height
                    color: Theme.mantle
                    z: 2
                }

                ColumnLayout {
                    anchors.fill: parent
                    spacing: 0

            // Toolbar with integrated tabs
            Toolbar {
                id: toolbar
                z: 5
                Layout.fillWidth: true
                window: root
                activeTab: tabModel.activeTab
                navigationPath: panePath(activePane)
                canGoBack: activePaneCanGoBack()
                canGoForward: activePaneCanGoForward()
                splitViewEnabled: root.splitViewEnabled()
                isSplitHorizontal: root.isSplitHorizontal
                isRecentsView: root.isRecentsView
                isTrashView: root.isTrashView
                isRemoteView: root.isRemoteView
                searchMode: root.searchMode
                sidebarVisible: root.sidebarVisible
                sidebarOnRight: config.sidebarPosition === "right"
                showWindowControls: root.useIntegratedWindowControls
                windowButtonLayout: config.windowButtonLayout
                currentSearchQuery: root.searchProxyForPane(activePane).searchQuery
                searchTypeFilter: root.searchProxyForPane(activePane).fileTypeFilter
                searchDateFilter: root.searchProxyForPane(activePane).dateFilter
                searchSizeFilter: root.searchProxyForPane(activePane).sizeFilter
                filterPanelOpen: root.paneFilterPanelOpen(activePane)
                currentViewMode: tabModel.activeTab ? tabModel.activeTab.viewMode : "grid"
                onViewModeRequested: (mode) => {
                    if (tabModel.activeTab) tabModel.activeTab.viewMode = mode
                }
                onSidebarToggleRequested: root.toggleSidebar()
                onBackRequested: root.goActivePaneBack()
                onForwardRequested: root.goActivePaneForward()
                onUpRequested: root.goActivePaneUp()
                onNavigateRequested: (targetPath) => root.navigateActivePaneTo(targetPath)
                onConnectRemoteRequested: root.openRemoteConnectDialog()
                onSettingsRequested: root.openSettingsPanel()
                onKeyboardShortcutsRequested: root.openKeyboardShortcutsDialog()
                darkMode: root.darkModeActive
                onDarkModeToggleRequested: root.toggleDarkMode()
                onCloseRequested: root.close()
                onMinimizeRequested: root.showMinimized()
                onMaximizeRequested: root.visibility === Window.Maximized ? root.showNormal() : root.showMaximized()
                onRestoreTrashRequested: {
                    var paths = getSelectedPaths()
                    if (paths.length > 0)
                        fileOps.restoreFromTrash(paths)
                }
                onEmptyTrashRequested: root.openDialog(emptyTrashConfirmDialogLoader)
                onSplitRequested: (orientation) => root.toggleSplitInOrientation(orientation)
                onHomeClicked: root.goHome()
                onSearchClicked: root.openSearch()
                onSearchClosed: root.closeSearch()
                onSearchQueryChanged: (query) => root.handleSearchQuery(query)
                onSearchEnterPressed: root.handleSearchEnter()
                onSearchNavigateDown: {
                    var subView = root.activeSubView()
                    if (subView) subView.forceActiveFocus()
                }
                onSearchFilterToggled: root.setPaneFilterPanelOpen(activePane, !root.paneFilterPanelOpen(activePane))
                onTransferRequested: (paths, destinationPath, moveOperation) => root.beginTransfer(paths, destinationPath, moveOperation, false)
                onTypeFilterChanged: (filter) => root.searchProxyForPane(activePane).fileTypeFilter = filter
                onDateFilterChanged: (filter) => root.searchProxyForPane(activePane).dateFilter = filter
                onSizeFilterChanged: (filter) => root.searchProxyForPane(activePane).sizeFilter = filter
                onClearAllFilters: {
                    root.searchProxyForPane(activePane).fileTypeFilter = ""
                    root.searchProxyForPane(activePane).dateFilter = ""
                    root.searchProxyForPane(activePane).sizeFilter = ""
                }
            }

            // File view (semi-transparent — Hyprland compositor blurs behind this)
            Rectangle {
                id: contentArea
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: Theme.containerColor(Theme.base, 0.65)

                // Curved mantle fills for inverse rounded corners
                Shape {
                    z: 1; width: Theme.radiusMedium; height: Theme.radiusMedium
                    anchors.top: parent.top; anchors.left: parent.left
                    ShapePath {
                        fillColor: Theme.mantle; strokeColor: "transparent"
                        startX: 0; startY: 0
                        PathLine { x: Theme.radiusMedium; y: 0 }
                        PathArc {
                            x: 0; y: Theme.radiusMedium
                            radiusX: Theme.radiusMedium; radiusY: Theme.radiusMedium
                            direction: PathArc.Counterclockwise
                        }
                        PathLine { x: 0; y: 0 }
                    }
                }
                Shape {
                    z: 1; width: Theme.radiusMedium; height: Theme.radiusMedium
                    anchors.top: parent.top; anchors.right: parent.right
                    ShapePath {
                        fillColor: Theme.mantle; strokeColor: "transparent"
                        startX: Theme.radiusMedium; startY: 0
                        PathLine { x: 0; y: 0 }
                        PathArc {
                            x: Theme.radiusMedium; y: Theme.radiusMedium
                            radiusX: Theme.radiusMedium; radiusY: Theme.radiusMedium
                            direction: PathArc.Clockwise
                        }
                        PathLine { x: Theme.radiusMedium; y: 0 }
                    }
                }

                Item {
                    id: paneRow
                    anchors.fill: parent
                    anchors.margins: 8 * root.splitTransitionProgress
                    readonly property real spacing: 8 * root.splitTransitionProgress
                    readonly property real dividerWidth: root.splitTransitionProgress
                    readonly property real gap: 2 * spacing + dividerWidth

                    // Pane sizes for each orientation; the secondary pane grows
                    // in from zero while the split opens.
                    readonly property real secondaryWidth: Math.max(
                        0, (width - spacing - dividerWidth) * 0.5 * root.splitTransitionProgress)
                    readonly property real secondaryHeight: Math.max(
                        0, (height - spacing - dividerWidth) * 0.5 * root.splitTransitionProgress)
                    readonly property real primaryWidth: width - gap - secondaryWidth
                    readonly property real primaryHeight: height - gap - secondaryHeight

                    // Pane widths once the running split or fold animation
                    // ends. The grid lays itself out for these so its columns
                    // do not step through every count on the way.
                    readonly property real settledProgress: root.splitViewEnabled() ? 1 : 0
                    readonly property real settledWidth: parent.width - 16 * settledProgress
                    readonly property real settledSecondaryWidth: root.isSplitHorizontal
                        ? settledWidth
                        : (settledWidth - 9 * settledProgress) * 0.5 * settledProgress
                    readonly property real settledPrimaryWidth: root.isSplitHorizontal
                        ? settledWidth
                        : settledWidth - 17 * settledProgress - settledSecondaryWidth

                    // 0 = side by side, 1 = top and bottom. The switch folds in
                    // two steps so the panes never overlap: the secondary pane
                    // drops into the bottom-right quarter, then both panes
                    // stretch to the full width. Going back runs it in reverse.
                    property real orientationProgress: root.isSplitHorizontal ? 1 : 0
                    // Only fold a split that is on screen. Opening a split in the
                    // other orientation sets the orientation first, and animating
                    // that played the side-by-side-to-stacked fold while the new
                    // pane was still growing in.
                    Behavior on orientationProgress {
                        enabled: root.splitViewPresented
                        NumberAnimation {
                            duration: Theme.animDurationSlow
                            easing.type: Theme.animEasingTransition; easing.bezierCurve: Theme.animBezierCurve
                        }
                    }
                    readonly property real foldDown: Math.min(1, orientationProgress * 2)
                    readonly property real foldAcross: Math.max(0, orientationProgress * 2 - 1)
                    function mix(from, to, t) { return from + (to - from) * t }

                    Rectangle {
                        id: primaryPaneFrame
                        objectName: "primaryPaneFrame"
                        width: paneRow.mix(paneRow.primaryWidth, paneRow.width, paneRow.foldAcross)
                        height: paneRow.mix(paneRow.height, paneRow.primaryHeight, paneRow.foldDown)
                        radius: Theme.radiusMedium * root.splitTransitionProgress
                        clip: true
                        // Fill stays opaque the entire time so the pane never
                        // flashes transparent at progress ≈ 0 during close.
                        // Only the split-specific border tint fades.
                        color: Theme.containerColor(Theme.crust, 0.14)

                        ColumnLayout {
                            anchors.fill: parent
                            spacing: 0

                            SplitPaneHeader {
                                Layout.preferredHeight: visible ? 34 : 0
                                visible: root.splitViewPresented
                                objectName: "primaryPaneHeader"
                                onActivated: root.setActivePane("primary")
                                title: root.paneDisplayName("primary")
                                activePaneHeader: root.activePane === "primary"
                            }

                            FileViewContainer {
                                id: primaryFileViewContainer
                                // Rounded like the layout rounds this container,
                                // or the grid width wobbles by a pixel per frame.
                                settledWidthOffset: Math.round(paneRow.settledPrimaryWidth)
                                    - Math.round(primaryPaneFrame.width)
                                objectName: "primaryFileView"
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                fileModel: root.paneModel("primary")
                                loadError: root.paneIsRecents("primary") || root.paneShowsSearchResults("primary")
                                    ? "" : root.paneBaseModel("primary").loadError
                                viewMode: tabModel.activeTab ? tabModel.activeTab.viewMode : "grid"
                                currentPath: root.panePath("primary")
                                showComputer: root.paneIsComputer("primary")

                                onInteractionStarted: root.setActivePane("primary")
                                onFileActivated: (filePath, isDirectory) => root.handlePaneFileActivated("primary", filePath, isDirectory)
                                onOpenInNewTabRequested: path => root.openPathInNewTab(path)
                                onOpenInSplitViewRequested: path => root.openPathInSplitView(path)
                                onFeatureHintRequested: message => toast.show(message, "info")
                                // Model resets also clear selection; only an
                                // interaction should switch the active pane.
                                onSelectionChanged: {
                                    root.updateSelectionStatus()
                                }
                                onTransferRequested: (paths, destinationPath, moveOperation) => {
                                    root.setActivePane("primary")
                                    root.beginTransfer(paths, destinationPath, moveOperation, false)
                                }
                                onContextMenuRequested: (filePath, isDirectory, position) =>
                                    root.showContextMenuForPane("primary", filePath, isDirectory, position)
                                onSortRequested: (column, ascending) => {
                                    root.setActivePane("primary")
                                    root.applySortChange(column, ascending)
                                }
                            }

                            PaneTerminal {
                                id: primaryPaneTerminal
                                pane: "primary"
                                paneHeight: primaryPaneFrame.height
                                windowShortcuts: [config.shortcutMap["toggle_terminal"]]
                                onFinished: root.paneTerminalFinished("primary")
                                onUnsafePaste: (view, text) => root.confirmTerminalPaste(view, text)
                                onFolderActivated: path => root.navigatePaneTo("primary", path)
                            }
                        }

                        Rectangle {
                            anchors.fill: parent
                            z: 10
                            color: "transparent"
                            radius: primaryPaneFrame.radius
                            border.width: root.splitTransitionProgress
                            border.color: root.activePane === "primary"
                                ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.45 * root.splitTransitionProgress)
                                : Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08 * root.splitTransitionProgress)
                            Behavior on border.color { ColorAnimation { duration: Theme.animDuration } }
                        }
                    }

                    Loader {
                        id: dividerLoader
                        active: root.splitViewPresented
                        visible: active
                        readonly property bool across: paneRow.orientationProgress >= 0.5
                        x: across ? 0 : paneRow.primaryWidth + paneRow.spacing
                        y: across ? paneRow.primaryHeight + paneRow.spacing : 0
                        width: across ? paneRow.width : paneRow.dividerWidth
                        height: across ? paneRow.dividerWidth : paneRow.height
                        // Hidden mid-fold, where neither position fits.
                        opacity: paneRow.orientationProgress === 0 || paneRow.orientationProgress === 1
                            ? root.splitTransitionProgress : 0

                        sourceComponent: Rectangle {
                            anchors.fill: parent
                            color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                        }
                    }

                    Loader {
                        id: secondaryPaneLoader
                        objectName: "secondaryPaneLoader"
                        active: root.splitViewPresented
                        visible: active
                        enabled: root.splitViewEnabled()
                        opacity: root.splitTransitionProgress
                        x: paneRow.mix(paneRow.primaryWidth + paneRow.gap, 0, paneRow.foldAcross)
                        y: paneRow.mix(0, paneRow.primaryHeight + paneRow.gap, paneRow.foldDown)
                        width: paneRow.mix(paneRow.secondaryWidth, paneRow.width, paneRow.foldAcross)
                        height: paneRow.mix(paneRow.height, paneRow.secondaryHeight, paneRow.foldDown)

                        sourceComponent: Rectangle {
                            id: secondaryPaneFrame
                            property alias fileView: secondaryFileViewContainer
                            property alias paneTerminal: secondaryPaneTerminal
                            opacity: root.splitTransitionProgress
                            scale: 0.96 + (0.04 * root.splitTransitionProgress)
                            transformOrigin: root.isSplitHorizontal ? Item.Bottom : Item.Right
                            radius: Theme.radiusMedium
                            clip: true
                            color: Theme.containerColor(Theme.crust, 0.14)

                            ColumnLayout {
                                anchors.fill: parent
                                spacing: 0

                                SplitPaneHeader {
                                    objectName: "secondaryPaneHeader"
                                    onActivated: root.setActivePane("secondary")
                                    title: root.paneDisplayName("secondary")
                                    activePaneHeader: root.activePane === "secondary"
                                }

                                FileViewContainer {
                                    id: secondaryFileViewContainer
                                    // A closing pane keeps its layout while it fades out.
                                    settledWidthOffset: root.splitViewEnabled()
                                        ? Math.round(paneRow.settledSecondaryWidth)
                                            - Math.round(secondaryPaneLoader.width)
                                        : 0
                                    Layout.fillWidth: true
                                    Layout.fillHeight: true
                                    fileModel: root.paneModel("secondary")
                                    loadError: root.paneIsRecents("secondary") || root.paneShowsSearchResults("secondary")
                                        ? "" : root.paneBaseModel("secondary").loadError
                                    viewMode: tabModel.activeTab ? tabModel.activeTab.viewMode : "grid"
                                    currentPath: root.panePath("secondary")
                                    showComputer: root.paneIsComputer("secondary")

                                    onInteractionStarted: root.setActivePane("secondary")
                                    onFileActivated: (filePath, isDirectory) => root.handlePaneFileActivated("secondary", filePath, isDirectory)
                                    onOpenInNewTabRequested: path => root.openPathInNewTab(path)
                                    onOpenInSplitViewRequested: path => root.openPathInSplitView(path)
                                    onFeatureHintRequested: message => toast.show(message, "info")
                                    onSelectionChanged: {
                                        root.updateSelectionStatus()
                                    }
                                    onTransferRequested: (paths, destinationPath, moveOperation) => {
                                        root.setActivePane("secondary")
                                        root.beginTransfer(paths, destinationPath, moveOperation, false)
                                    }
                                    onContextMenuRequested: (filePath, isDirectory, position) =>
                                        root.showContextMenuForPane("secondary", filePath, isDirectory, position)
                                    onSortRequested: (column, ascending) => {
                                        root.setActivePane("secondary")
                                        root.applySortChange(column, ascending)
                                    }
                                }

                                // Closing the split closes this pane's shells
                                // with it, as closing a terminal tab does.
                                PaneTerminal {
                                    id: secondaryPaneTerminal
                                    pane: "secondary"
                                    paneHeight: secondaryPaneFrame.height
                                    windowShortcuts: [config.shortcutMap["toggle_terminal"]]
                                    onFinished: root.paneTerminalFinished("secondary")
                                    onUnsafePaste: (view, text) => root.confirmTerminalPaste(view, text)
                                    onFolderActivated: path => root.navigatePaneTo("secondary", path)
                                }
                            }

                            Rectangle {
                                anchors.fill: parent
                                z: 10
                                color: "transparent"
                                radius: secondaryPaneFrame.radius
                                border.width: 1
                                border.color: root.activePane === "secondary"
                                    ? Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.45)
                                    : Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                                Behavior on border.color { ColorAnimation { duration: Theme.animDuration } }
                            }
                        }
                    }
                }
                }

                StatusBar {
                    objectName: "statusBar"
                    Layout.fillWidth: true
                    itemCount: root.activeItemCount()
                    itemSummary: root.paneIsComputer(activePane) ? computerModel.count + (computerModel.count === 1 ? " drive" : " drives") : ""
                    folderCount: root.activeFolderCount()
                    searchStatus: root.searchMode && root.searchServiceForPane(activePane).isSearching
                        ? "Searching... " + root.searchServiceForPane(activePane).resultCount + " results"
                        : (root.paneShowsSearchResults(activePane)
                            ? root.searchProxyForPane(activePane).count + " results"
                            : "")
                    selectedCount: root.currentSelectedCount
                    selectedSize: root.currentSelectedSize
                    selectedSizePending: root.currentSelectedSizePending
                    diskFree: root.activeDiskFree()
                    diskTotal: root.activeDiskTotal()
                    isLoading: (activePane === "secondary" ? splitFsModel : fsModel).isLoading
                }
            }
        }
    }

    Item {
        id: sidebarTooltipLayer
        anchors.fill: parent
        z: 900
    }

    // ── Mouse back/forward button support ────────────────────────────────────
    MouseArea {
        anchors.fill: parent
        z: -100
        acceptedButtons: Qt.BackButton | Qt.ForwardButton
        propagateComposedEvents: true
        onClicked: (mouse) => {
            if (mouse.button === Qt.BackButton)
                root.goActivePaneBack()
            else if (mouse.button === Qt.ForwardButton)
                root.goActivePaneForward()
        }
    }

    // ── Quick Preview overlay (on top of everything) ─────────────────────────
    // Created the first time Space is pressed, not at startup.
    Loader {
        id: quickPreviewLoader
        anchors.fill: parent
        z: 100
        active: false
        sourceComponent: Component {
            QuickPreview {
                id: quickPreviewItem
                objectName: "quickPreview"
                onOpenRequested: (path, isDirectory) => {
                    if (isDirectory) {
                        root.navigateActivePaneTo(path)
                    } else {
                        fileOps.openFile(path)
                        recentFiles.addRecent(path)
                    }
                }
                onUnlockArchiveRequested: (path, retry) => {
                    root.askArchivePassword(path, "", retry)
                }
                onUnlockSucceeded: {
                    root.passwordDialogContext = null
                    if (root.archivePasswordDialog)
                        root.archivePasswordDialog.succeeded()
                }
                onClosed: {
                    quickPreviewItem.active = false
                    root.scheduleActivePaneFocus()
                }
            }
        }
    }
    readonly property var quickPreview: quickPreviewLoader.item

    // ── Toast notifications ──────────────────────────────────────────────────
    Toast {
        id: toast
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 16
    }

    Connections {
        target: fileOps
        function onPathsChanged(paths) {
            diskUsageService.invalidatePaths(paths)
            if (root.isShown(root.propertiesDialog) && root.propertiesDialog.props.path)
                root.propertiesDialog.refreshFolderDiskUsage()
        }

        function onPasswordRequested(archivePath, destination, retry) {
            root.askArchivePassword(archivePath, destination, retry)
        }

        function onAppChoiceNeeded(path, mimeType) {
            appChooserDialogLoader.active = true
            root.appChooserDialog.filePath = path
            root.appChooserDialog.mimeType = mimeType
            root.appChooserDialog.makeDefault = true
            root.appChooserDialog.open()
        }

        function onTrashUnsupported(paths) {
            root.deleteConfirmPaths = paths
            root.openDialog(deleteConfirmDialogLoader)
        }

        function onOperationFinished(success, error, operationId) {
            fsModel.refresh()
            splitFsModel.refresh()
            root.updateSelectionStatus()

            var waiting = root._operationCallbacks[operationId]
            if (waiting !== undefined) {
                var pending = root._operationCallbacks
                delete pending[operationId]
                root._operationCallbacks = pending
                waiting(success, error)
            }
            if (root.isShown(root.propertiesDialog) && root.propertiesDialog.props.path) {
                root.propertiesDialog.props = root.propertiesDialog.fileModelRef.fileProperties(root.propertiesDialog.props.path)
                root.propertiesDialog.refreshFolderDiskUsage()
            }
            if (error === "password required")
                return  // the password dialog handles it
            if (success)
                toast.show("Operation completed successfully", "success")
            else
                toast.show(error || "Operation failed", "error")
        }
    }

    Connections {
        target: devices
        function onMountError(message) {
            toast.show(message, "error")
        }
        function onUnlockRequested(devicePath, name) {
            if (!root.active && !root.isShown(root.unlockDeviceDialog))
                return
            unlockDeviceDialogLoader.active = true
            root.unlockDeviceDialog.openFor(devicePath, name)
        }
        function onUnlockFailed(devicePath, message) {
            var dialog = root.unlockDeviceDialog
            if (dialog && dialog.visible && dialog.devicePath === devicePath)
                dialog.failed(message)
            else if (root.active)
                toast.show(message, "error")
        }
        function onDeviceUnlocked(devicePath) {
            var dialog = root.unlockDeviceDialog
            if (dialog && dialog.visible && dialog.devicePath === devicePath)
                dialog.succeeded()
        }
    }

    Connections {
        target: fsModel
        function onWatchedDirectoryChanged(path) {
            diskUsageService.invalidatePath(path)
        }
    }

    Connections {
        target: splitFsModel
        function onWatchedDirectoryChanged(path) {
            diskUsageService.invalidatePath(path)
        }
    }

    Connections {
        target: rcloneService
        function onMountFinished(remoteName, success, error) {
            var remaining = []
            for (var i = 0; i < pendingCloudCallbacks.length; ++i) {
                var item = pendingCloudCallbacks[i]
                if (item.remote === remoteName) {
                    if (success) {
                        toast.show("Cloud storage mounted successfully", "success")
                        item.callback()
                    } else {
                        toast.show("Failed to mount cloud: " + error, "error")
                    }
                } else {
                    remaining.push(item)
                }
            }
            pendingCloudCallbacks = remaining
        }
    }
}
