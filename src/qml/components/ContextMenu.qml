import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import HyprFM

// Custom context menu — Hyprland compositor handles blur via windowrule
Item {
    id: root
    anchors.fill: parent
    visible: false
    z: 9999
    Accessible.role: Accessible.PopupMenu
    Accessible.name: "Context menu"

    property string targetPath: ""
    property bool targetIsDir: false
    property bool isEmptySpace: false
    property var selectedPaths: []
    property var selectedFolderPaths: []
    property var customItems: []
    property var contextData: ({})
    property int menuWidth: 260
    property bool splitViewEnabled: false
    property bool isTrashView: false
    property bool isSearchResult: false

    signal openRequested(string path, bool isDir)
    signal openContainingFolderRequested(string path)
    signal openWithRequested(string path, string desktopFile)
    signal setDefaultAppRequested(string mimeType, string desktopFile)
    signal chooseAppRequested(string path, string mimeType)
    signal openInNewTabRequested(string path)
    signal cutRequested(var paths)
    signal copyRequested(var paths)
    signal pasteRequested(string destPath)
    signal copyPathRequested(string path)
    signal renameRequested(string path)
    signal bulkRenameRequested(var paths)
    signal trashRequested(var paths)
    signal restoreRequested(var paths)
    signal deleteRequested(var paths)
    signal openInTerminalRequested(string path)
    signal openInOtherTerminalRequested(string path)
    signal newFolderRequested(string parentPath)
    signal newFileRequested(string parentPath)
    signal selectAllRequested()
    signal propertiesRequested(string path)
    signal splitViewRequested(string path)
    signal viewModeRequested(string mode)
    signal sortRequested(string column, bool ascending)
    signal emptyTrashRequested()
    signal saveSplitRequested(var paths)
    signal customActionRequested(string action)
    signal customActionRunRequested(string name, string command, var paths)

    // Menus grow to fit their widest row instead of clipping it (issue #13).
    // The measurements mirror the row layouts below: margins, icon slots,
    // spacing, text, shortcut, chevron/check.
    FontMetrics { id: itemFont; font.pointSize: Theme.fontNormal }
    FontMetrics { id: smallFont; font.pointSize: Theme.fontSmall }
    FontMetrics { id: subShortcutFont; font.pixelSize: 11 }

    // The key an item's action is bound to, so a remapped shortcut shows.
    function keys(action) { return config.shortcutMap[action] || "" }

    // With the built-in terminal compiled in, menus offer the kind of
    // terminal Open in Terminal does not use (see builtin_terminal).
    // F4 opens the built-in panel at the current folder, so its key only
    // fits the menu for the current folder.
    function otherTerminalItems(currentFolder) {
        if (typeof hyprfmBuiltinTerminal === "undefined" || !hyprfmBuiltinTerminal)
            return []
        return [{ text: config.builtinTerminal ? "Open in External Terminal" : "Open in Built-in Terminal",
                  shortcut: currentFolder && !config.builtinTerminal ? keys("toggle_terminal") : "",
                  action: "terminal_other", icon: "Terminal" }]
    }

    function itemRowWidth(item) {
        var w = 24 + 16 + 8 + itemFont.advanceWidth(item.text || "")
        if (item.shortcut) w += 8 + smallFont.advanceWidth(item.shortcut)
        if (item.isSubmenu) w += 8 + 14
        return w
    }
    function subItemRowWidth(item) {
        var w = 36 + (item.iconName ? 18 + 8 : 0) + 14 + 8 + smallFont.advanceWidth(item.text || "")
        if (item.shortcut) w += 8 + subShortcutFont.advanceWidth(item.shortcut)
        if (item.checked) w += 8 + 14
        return w
    }
    function widestRow(items, measure) {
        var w = 0
        for (var i = 0; i < items.length; ++i)
            if (!items[i].separator) w = Math.max(w, measure(items[i]))
        return Math.ceil(w) + 4
    }
    readonly property var menuModel: root.visible ? buildModel() : []
    readonly property int effectiveMenuWidth: Math.max(menuWidth, widestRow(menuModel, itemRowWidth))
    readonly property int effectiveSubmenuWidth: Math.max(menuWidth, widestRow(submenuItems, subItemRowWidth))

    property string currentViewMode: "grid"
    property string currentSortBy: "name"
    property bool currentSortAscending: true
    readonly property bool hasCustomItems: customItems && customItems.length > 0
    readonly property bool remoteContext: fileOps.isRemotePath(targetPath) || fileOps.isRemotePath(effectiveDir)

    property var effectivePaths: (selectedPaths.length > 0) ? selectedPaths : (targetPath !== "" ? [targetPath] : [])
    property string effectiveDir: {
        if (isEmptySpace) return targetPath
        if (targetIsDir) return targetPath
        var p = targetPath
        var idx = p.lastIndexOf("/")
        return idx > 0 ? p.substring(0, idx) : "/"
    }

    property Item blurSource: null
    property var fileModel: null

    // Pending popup coordinates — repositioned after layout completes
    property real _pendingX: 0
    property real _pendingY: 0
    property bool _pendingPopup: false
    property var submenuItems: []
    property string activeSubmenuKey: ""
    property Item activeSubmenuSource: null
    property bool submenuVisible: false
    property bool _pendingSubmenuPopup: false
    property bool _animateSubmenuOnShow: false
    property real _submenuStartOffset: -10
    property real _submenuGap: 10
    property real _submenuPointerDepth: 8
    property real _submenuPointerBase: 12
    property bool _submenuOpensRight: true
    property real _submenuPointerCenterY: 24

    // [[context_menu.actions]] entries whose `types` match the target; the
    // matching itself lives in ConfigManager so the keyboard shortcuts in
    // Main.qml apply the same rules.
    function customActionItems(mime) {
        var actions = config.customContextActions || []
        var items = []
        for (var i = 0; i < actions.length; ++i) {
            var a = actions[i]
            if (!a.name || !a.command) continue
            if (config.customActionMatches(i, targetPath, mime, targetIsDir))
                items.push({ text: a.name, shortcut: a.shortcut || "", action: "custom:" + i, icon: "Terminal" })
        }
        return items
    }

    function submenuKeyForItem(item) {
        return item ? (item.action || item.text || "") : ""
    }

    function openWithSubmenuItems(apps, mime) {
        var items = []
        for (var i = 0; i < apps.length; ++i) {
            items.push({
                text: apps[i].name,
                shortcut: "",
                action: apps[i].isDefault ? "openwith" : "openwith",
                desktopFile: apps[i].desktopFile || "",
                iconName: apps[i].iconName || "",
                checked: !!apps[i].isDefault
            })
        }
        // "Other Application..."
        items.push({ separator: true })
        items.push({
            text: "Other Application\u2026",
            shortcut: "",
            action: "chooseapp",
            icon: "Search",
            mimeType: mime
        })
        return items
    }

    // What the menu is open on: the same file/folder, the same empty space or
    // the same sidebar row gives the same key.
    function _targetKey() {
        var d = contextData || {}
        return [isEmptySpace, targetPath, d.kind || "", d.index !== undefined ? d.index : ""].join("|")
    }
    property string _openKey: ""
    // Keyboard navigation state. Only menus opened from the keyboard (Menu
    // key / context_menu shortcut) take over the arrow keys; mouse-opened
    // menus keep leaving focus (and arrows) to the view below.
    property bool keyboardMode: false
    property int highlightedIndex: -1
    property int highlightedSubmenuIndex: -1
    property bool _inSubmenu: false
    // When a right-press outside the open menu closed it. The press goes on
    // to the view, which asks for the menu on release; that popup() must not
    // reopen the same target.
    // ponytail: 1 s window covers a normal click; a longer hold reopens it.
    property double _rightPressCloseTime: 0

    // Next non-separator index from `current` stepping by `delta`, wrapping.
    function _navigateIndex(items, current, delta) {
        if (!items || items.length === 0)
            return -1
        var i = current
        for (var step = 0; step < items.length; step++) {
            i += delta
            if (i >= items.length)
                i = 0
            if (i < 0)
                i = items.length - 1
            if (!items[i].separator)
                return i
        }
        return -1
    }

    function popup(x, y) {
        showAt(x, y, false)
    }

    function showAt(x, y, fromKeyboard) {
        var key = _targetKey()
        var closedByPress = Date.now() - _rightPressCloseTime < 1000
        _rightPressCloseTime = 0
        if (closedByPress) {
            if (key === _openKey)
                return // second right-click on the same target: let it close
        }
        _openKey = key
        closeSubmenu(true)
        keyboardMode = !!fromKeyboard
        _inSubmenu = false
        highlightedSubmenuIndex = -1
        closeAnim.stop()
        // Drop an in-flight open animation: the manual opacity/scale reset
        // below would otherwise keep being overwritten until it finishes.
        openAnim.stop()
        _pendingX = x
        _pendingY = y
        _pendingPopup = true

        // Make visible so model builds and layout happens, but keep container invisible
        menuContainer.opacity = 0
        menuContainer.scale = 0.88
        root.visible = true
        highlightedIndex = keyboardMode ? _navigateIndex(menuModel, -1, 1) : -1

        // Fallback for re-opening while the column is already laid out (e.g.
        // another right-click elsewhere): if the height does not change,
        // onHeightChanged below would never fire and the menu would stay
        // invisible, eating clicks, while items only appear on hover.
        Qt.callLater(root._showPendingPopup)
    }

    function _showPendingPopup() {
        if (!root._pendingPopup) return
        // Not laid out yet — onHeightChanged below will take over.
        if (menuColumn.height <= 0) return
        root._pendingPopup = false
        root._reposition()
    }

    // Once menuColumn has its real height, position and animate
    Connections {
        target: menuColumn
        function onHeightChanged() {
            // A re-popup can have the Qt.callLater fallback run first with a
            // stale (non-zero) height and clear _pendingPopup, then the model's
            // relayout arrives here. Reposition on any height change while the
            // open animation is running, not only while a popup is pending, so
            // the fresh geometry wins over the stale one.
            if (!root._pendingPopup && !openAnim.running)
                return
            root._pendingPopup = false
            root._reposition()
        }
    }

    function _reposition() {
        var menuW = menuColumn.width + 12
        var menuH = menuColumn.height + 12
        var winW = Window.width
        var winH = Window.height

        var posX = _pendingX
        if (posX + menuW + 8 > winW)
            posX = winW - menuW - 8
        posX = Math.max(8, posX)

        var posY = _pendingY
        if (posY + menuH + 8 > winH)
            posY = _pendingY - menuH
        posY = Math.max(8, Math.min(posY, winH - menuH - 8))

        menuContainer.x = posX
        menuContainer.y = posY
        menuContainer.transformOrigin = (_pendingY === posY) ? Item.TopLeft : Item.BottomLeft

        // restart(), not start(): if the menu is re-opened while the previous
        // open animation is still running, start() is a no-op and the menu
        // stays invisible.
        openAnim.restart()
    }

    function _positionSubmenu() {
        if (!activeSubmenuSource)
            return

        var submenuBodyW = submenuColumn.width + 12
        var submenuW = submenuBodyW + root._submenuPointerDepth
        var submenuH = submenuColumn.height + 12
        var winW = root.width > 0 ? root.width : Window.width
        var winH = root.height > 0 ? root.height : Window.height
        var viewportMargin = 8
        var sourcePos = activeSubmenuSource.mapToItem(root, 0, 0)
        var sourceCenterY = sourcePos.y + activeSubmenuSource.height / 2
        var gap = _submenuGap
        var preferRight = sourcePos.x + activeSubmenuSource.width + gap + submenuBodyW + viewportMargin <= winW

        var posX = preferRight
            ? sourcePos.x + activeSubmenuSource.width + gap - root._submenuPointerDepth
            : sourcePos.x - submenuBodyW - gap
        posX = Math.max(viewportMargin, Math.min(posX, winW - submenuW - viewportMargin))

        var bubbleRadius = Math.min(Theme.radiusLarge, (submenuH / 2) - 1)
        var pointerHalf = root._submenuPointerBase / 2
        var pointerInset = bubbleRadius + pointerHalf + 2
        var pointerMin = Math.max(pointerHalf + 2, pointerInset)
        var pointerMax = Math.max(pointerMin, submenuH - pointerInset)
        var preferredPointerCenter = Math.max(pointerMin,
                                              Math.min(activeSubmenuSource.height / 2 + 6,
                                                       pointerMax))
        var posY = sourceCenterY - preferredPointerCenter
        posY = Math.max(viewportMargin,
                        Math.min(posY, winH - submenuH - viewportMargin))

        _submenuOpensRight = preferRight
        _submenuStartOffset = preferRight ? -10 : 10
        _submenuPointerCenterY = Math.max(pointerMin,
                                          Math.min(sourceCenterY - posY,
                                                   pointerMax))
        submenuContainer.transformOrigin = preferRight ? Item.TopLeft : Item.TopRight
        submenuContainer.x = posX
        submenuContainer.y = posY
    }

    function _showPendingSubmenu() {
        if (!_pendingSubmenuPopup || !submenuVisible)
            return

        _pendingSubmenuPopup = false
        _positionSubmenu()

        if (_animateSubmenuOnShow) {
            submenuContainer.opacity = 0
            submenuContainer.scale = 0.98
            submenuContainer.xOffset = _submenuStartOffset
            submenuOpenAnim.restart()
        } else {
            submenuContainer.opacity = 1
            submenuContainer.scale = 1
            submenuContainer.xOffset = 0
        }
    }

    function openSubmenu(item, sourceItem) {
        if (!item || !item.submenuItems || item.submenuItems.length === 0 || !sourceItem) {
            closeSubmenu(true)
            return
        }

        submenuCloseAnim.stop()
        submenuOpenAnim.stop()

        activeSubmenuKey = submenuKeyForItem(item)
        activeSubmenuSource = sourceItem
        submenuItems = item.submenuItems
        submenuVisible = true
        _inSubmenu = true
        highlightedSubmenuIndex = _navigateIndex(item.submenuItems, -1, 1)
        _pendingSubmenuPopup = true
        _animateSubmenuOnShow = submenuContainer.opacity <= 0.001
        Qt.callLater(_showPendingSubmenu)
    }

    function toggleSubmenu(item, sourceItem) {
        var key = submenuKeyForItem(item)
        if (submenuVisible && activeSubmenuKey === key) {
            closeSubmenu(true)
            return
        }

        openSubmenu(item, sourceItem)
    }

    function closeSubmenu(immediate) {
        if (immediate === undefined)
            immediate = false

        _pendingSubmenuPopup = false
        activeSubmenuKey = ""
        activeSubmenuSource = null
        _inSubmenu = false
        highlightedSubmenuIndex = -1

        if (immediate) {
            submenuOpenAnim.stop()
            submenuCloseAnim.stop()
            submenuVisible = false
            submenuItems = []
            submenuContainer.opacity = 0
            submenuContainer.scale = 0.98
            submenuContainer.xOffset = 0
            return
        }

        if (!submenuVisible && !submenuOpenAnim.running)
            return

        submenuVisible = false
        submenuOpenAnim.stop()
        submenuCloseAnim.restart()
    }

    // The menu never takes keyboard focus (the view keeps it), so Esc has to
    // be a window shortcut. Main's own Esc shortcut stands down while open.
    Shortcut {
        sequence: "Escape"
        enabled: root.visible
        onActivated: root.close()
    }

    // Arrow/Enter navigation for keyboard-opened menus. Window shortcuts
    // (like Esc above) so the focused view's own arrow handling stands down
    // while the menu is up, instead of moving the file selection behind it.
    Shortcut {
        sequence: "Up"
        enabled: root.visible && root.keyboardMode
        onActivated: root.moveHighlight(-1)
    }
    Shortcut {
        sequence: "Down"
        enabled: root.visible && root.keyboardMode
        onActivated: root.moveHighlight(1)
    }
    Shortcut {
        sequence: "Return"
        enabled: root.visible && root.keyboardMode
        onActivated: root.activateHighlighted()
    }
    Shortcut {
        sequence: "Enter"
        enabled: root.visible && root.keyboardMode
        onActivated: root.activateHighlighted()
    }
    Shortcut {
        sequence: "Right"
        enabled: root.visible && root.keyboardMode
        onActivated: root.handleRightKey()
    }
    Shortcut {
        sequence: "Left"
        enabled: root.visible && root.keyboardMode
        onActivated: root.handleLeftKey()
    }

    function moveHighlight(delta) {
        if (_inSubmenu)
            highlightedSubmenuIndex = _navigateIndex(submenuItems, highlightedSubmenuIndex, delta)
        else
            highlightedIndex = _navigateIndex(menuModel, highlightedIndex, delta)
    }

    function activateHighlighted() {
        if (_inSubmenu) {
            var sub = submenuItems[highlightedSubmenuIndex]
            if (sub && !sub.separator && sub.action)
                executeAction(sub.action, sub.desktopFile || "", sub.mimeType || "")
            return
        }
        var item = menuModel[highlightedIndex]
        if (!item || item.separator)
            return
        if (item.isSubmenu) {
            handleRightKey()
            return
        }
        if (item.action)
            executeAction(item.action, item.desktopFile || "", item.mimeType || "")
    }

    function handleRightKey() {
        if (_inSubmenu)
            return
        var item = menuModel[highlightedIndex]
        if (!item || !item.isSubmenu)
            return
        var loader = menuRepeater.itemAt(highlightedIndex)
        var source = loader ? loader.item : null
        if (source)
            openSubmenu(item, source)
    }

    function handleLeftKey() {
        if (_inSubmenu)
            closeSubmenu(true)
    }

    function close() {
        _pendingPopup = false
        keyboardMode = false
        highlightedIndex = -1
        openAnim.stop()
        closeSubmenu(true)
        closeAnim.start()
    }

    // ── Open animation ────────────────────────────────────────────────────
    ParallelAnimation {
        id: openAnim
        NumberAnimation {
            target: menuContainer; property: "opacity"
            from: 0; to: 1; duration: Theme.animDurationFast
            easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
        }
        NumberAnimation {
            target: menuContainer; property: "scale"
            from: 0.88; to: 1; duration: Theme.animDurationSlow
            easing.type: Easing.OutBack
            easing.overshoot: 0.8
        }
        NumberAnimation {
            target: menuContainer; property: "yOffset"
            from: -8; to: 0; duration: Theme.animDuration
            easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
        }
    }

    // ── Close animation ───────────────────────────────────────────────────
    SequentialAnimation {
        id: closeAnim
        ParallelAnimation {
            NumberAnimation {
                target: menuContainer; property: "opacity"
                to: 0; duration: Theme.animDurationFast
                easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
            }
            NumberAnimation {
                target: menuContainer; property: "scale"
                to: 0.92; duration: Theme.animDurationFast
                easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
            }
            NumberAnimation {
                target: menuContainer; property: "yOffset"
                to: -4; duration: Theme.animDurationFast
                easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
            }
        }
        ScriptAction { script: root.visible = false }
    }

    ParallelAnimation {
        id: submenuOpenAnim
        NumberAnimation {
            target: submenuContainer; property: "opacity"
            from: 0; to: 1; duration: Theme.animDurationFast
            easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
        }
        NumberAnimation {
            target: submenuContainer; property: "scale"
            from: 0.98; to: 1; duration: Theme.animDuration
            easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
        }
        NumberAnimation {
            target: submenuContainer; property: "xOffset"
            from: root._submenuStartOffset; to: 0; duration: Theme.animDuration
            easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve
        }
    }

    ParallelAnimation {
        id: submenuCloseAnim
        onFinished: {
            if (!root.submenuVisible)
                root.submenuItems = []
        }
        NumberAnimation {
            target: submenuContainer; property: "opacity"
            to: 0; duration: Theme.animDurationFast
            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
        }
        NumberAnimation {
            target: submenuContainer; property: "scale"
            to: 0.98; duration: Theme.animDurationFast
            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
        }
        NumberAnimation {
            target: submenuContainer; property: "xOffset"
            to: root._submenuStartOffset; duration: Theme.animDurationFast
            easing.type: Theme.animEasingExit; easing.bezierCurve: Theme.animBezierCurve
        }
    }

    // Click outside to close. A right-press closes too, but is passed on to
    // the view below: a different target reopens the menu there (popup()),
    // the same target leaves it closed.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onPressed: (mouse) => {
            if (mouse.button !== Qt.RightButton)
                return
            mouse.accepted = false
            if (root.visible && !closeAnim.running) {
                root.close()
                root._rightPressCloseTime = Date.now()
            }
        }
        onClicked: root.close()
        onWheel: (wheel) => { wheel.accepted = true }
    }

    // ── Menu container ────────────────────────────────────────────────────
    Item {
            id: menuContainer
            objectName: "contextMenuContainer"
            x: 0
            y: 0
            width: menuColumn.width + 12
        height: menuColumn.height + 12

        opacity: 0
        scale: 0.88
        transformOrigin: Item.TopLeft

        // Vertical slide offset driven by animation
        property real yOffset: 0
        transform: Translate { y: menuContainer.yOffset }

        // Background
        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusLarge
            color: Theme.crust
            border.color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
            border.width: 1
        }

        // ── Menu items with staggered entrance ──────────────────────────
        Column {
            id: menuColumn
            anchors.centerIn: parent
            width: root.effectiveMenuWidth
            spacing: 2

            Repeater {
                id: menuRepeater
                model: root.menuModel
                delegate: Loader {
                    id: delegateLoader
                    width: menuColumn.width
                    sourceComponent: modelData.separator ? separatorComponent
                                   : modelData.isSubmenu ? submenuTriggerComponent
                                   : itemComponent
                    property var itemData: modelData
                    property int itemIndex: index
                }
            }
        }
    }

    Item {
        id: submenuContainer
        x: 0
        y: 0
        property real bodyWidth: submenuColumn.width + 12
        property real bodyHeight: submenuColumn.height + 12
        property real bodyX: root._submenuOpensRight ? root._submenuPointerDepth : 0
        property real bodyRight: bodyX + bodyWidth
        property real bubbleRadius: Math.min(Theme.radiusLarge, (height / 2) - 1)
        property real pointerHalf: root._submenuPointerBase / 2
        property real pointerTop: root._submenuPointerCenterY - pointerHalf
        property real pointerBottom: root._submenuPointerCenterY + pointerHalf
        width: bodyWidth + root._submenuPointerDepth
        height: bodyHeight
        visible: root.submenuVisible || submenuOpenAnim.running || submenuCloseAnim.running
        opacity: 0
        scale: 0.98
        transformOrigin: Item.TopLeft
        property real xOffset: 0
        transform: Translate { x: submenuContainer.xOffset }

        Behavior on x {
            NumberAnimation { duration: 140; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve }
        }
        Behavior on y {
            NumberAnimation { duration: 140; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve }
        }

        Shape {
            anchors.fill: parent
            visible: root._submenuOpensRight

            ShapePath {
                fillColor: Theme.crust
                strokeColor: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                strokeWidth: 1
                joinStyle: ShapePath.MiterJoin
                capStyle: ShapePath.FlatCap
                startX: submenuContainer.bodyX + submenuContainer.bubbleRadius
                startY: 0.5

                PathLine { x: submenuContainer.bodyRight - submenuContainer.bubbleRadius; y: 0.5 }
                PathQuad {
                    x: submenuContainer.bodyRight - 0.5
                    y: submenuContainer.bubbleRadius + 0.5
                    controlX: submenuContainer.bodyRight - 0.5
                    controlY: 0.5
                }
                PathLine { x: submenuContainer.bodyRight - 0.5; y: submenuContainer.height - submenuContainer.bubbleRadius - 0.5 }
                PathQuad {
                    x: submenuContainer.bodyRight - submenuContainer.bubbleRadius
                    y: submenuContainer.height - 0.5
                    controlX: submenuContainer.bodyRight - 0.5
                    controlY: submenuContainer.height - 0.5
                }
                PathLine { x: submenuContainer.bodyX + submenuContainer.bubbleRadius; y: submenuContainer.height - 0.5 }
                PathQuad {
                    x: submenuContainer.bodyX + 0.5
                    y: submenuContainer.height - submenuContainer.bubbleRadius - 0.5
                    controlX: submenuContainer.bodyX + 0.5
                    controlY: submenuContainer.height - 0.5
                }
                PathLine { x: submenuContainer.bodyX + 0.5; y: submenuContainer.pointerBottom }
                PathLine { x: 0.5; y: root._submenuPointerCenterY }
                PathLine { x: submenuContainer.bodyX + 0.5; y: submenuContainer.pointerTop }
                PathLine { x: submenuContainer.bodyX + 0.5; y: submenuContainer.bubbleRadius + 0.5 }
                PathQuad {
                    x: submenuContainer.bodyX + submenuContainer.bubbleRadius
                    y: 0.5
                    controlX: submenuContainer.bodyX + 0.5
                    controlY: 0.5
                }
            }
        }

        Shape {
            anchors.fill: parent
            visible: !root._submenuOpensRight

            ShapePath {
                fillColor: Theme.crust
                strokeColor: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.08)
                strokeWidth: 1
                joinStyle: ShapePath.MiterJoin
                capStyle: ShapePath.FlatCap
                startX: submenuContainer.bubbleRadius
                startY: 0.5

                PathLine { x: submenuContainer.bodyRight - submenuContainer.bubbleRadius; y: 0.5 }
                PathQuad {
                    x: submenuContainer.bodyRight - 0.5
                    y: submenuContainer.bubbleRadius + 0.5
                    controlX: submenuContainer.bodyRight - 0.5
                    controlY: 0.5
                }
                PathLine { x: submenuContainer.bodyRight - 0.5; y: submenuContainer.pointerTop }
                PathLine { x: submenuContainer.width - 0.5; y: root._submenuPointerCenterY }
                PathLine { x: submenuContainer.bodyRight - 0.5; y: submenuContainer.pointerBottom }
                PathLine { x: submenuContainer.bodyRight - 0.5; y: submenuContainer.height - submenuContainer.bubbleRadius - 0.5 }
                PathQuad {
                    x: submenuContainer.bodyRight - submenuContainer.bubbleRadius
                    y: submenuContainer.height - 0.5
                    controlX: submenuContainer.bodyRight - 0.5
                    controlY: submenuContainer.height - 0.5
                }
                PathLine { x: submenuContainer.bubbleRadius; y: submenuContainer.height - 0.5 }
                PathQuad {
                    x: 0.5
                    y: submenuContainer.height - submenuContainer.bubbleRadius - 0.5
                    controlX: 0.5
                    controlY: submenuContainer.height - 0.5
                }
                PathLine { x: 0.5; y: submenuContainer.bubbleRadius + 0.5 }
                PathQuad {
                    x: submenuContainer.bubbleRadius
                    y: 0.5
                    controlX: 0.5
                    controlY: 0.5
                }
            }
        }

        Column {
            id: submenuColumn
            x: submenuContainer.bodyX + 6
            y: 6
            width: root.effectiveSubmenuWidth
            spacing: 2

            Repeater {
                model: submenuContainer.visible ? root.submenuItems : []
                delegate: Loader {
                    width: submenuColumn.width
                    sourceComponent: modelData.separator ? submenuSeparatorComponent : submenuItemComponent
                    property var subItemData: modelData
                    property int subItemIndex: index
                }
            }
        }
    }

    Connections {
        target: submenuColumn
        function onHeightChanged() {
            if (root._pendingSubmenuPopup)
                root._showPendingSubmenu()
            else if (root.submenuVisible)
                root._positionSubmenu()
        }
    }

    function buildModel() {
        var items = []
        if (hasCustomItems) {
            return customItems
        }
        const canBookmark = typeof activePluginIds === "undefined" || activePluginIds.indexOf("bookmarks") >= 0
        if (canBookmark && selectedFolderPaths.length === 2
                && !isTrashView
                && !fileOps.isRemotePath(selectedFolderPaths[0])
                && !fileOps.isRemotePath(selectedFolderPaths[1])) {
            items.push({ text: "Save as Split View", shortcut: "", action: "save_split", icon: "SquareSplitHorizontal" })
            items.push({ separator: true })
        }
        if (!isEmptySpace && targetPath !== "") {
            items.push({ text: "Open", shortcut: keys("open"), action: "open", icon: "ExternalLink" })
            if (isSearchResult)
                items.push({ text: "Open Containing Folder", action: "open_containing_folder", icon: "Folder" })
            if (targetIsDir)
                items.push({ text: "Open in New Tab", shortcut: keys("open_in_new_tab"), action: "opennewtab", icon: "Folder" })
            if (!splitViewEnabled && !isTrashView) {
                items.push({
                    text: targetIsDir ? "Open in Split View" : "Split View Here",
                    shortcut: keys(targetIsDir ? "open_in_split" : "split_view"),
                    action: targetIsDir ? "split_open" : "split_here",
                    icon: "SquareSplitHorizontal"
                })
            } else if (splitViewEnabled) {
                items.push({ text: "Close Split View", shortcut: keys("split_view"), action: "close_split", icon: "SquareSplitHorizontal" })
            }
            var mime = ""
            if (!targetIsDir && fileModel) {
                var props = fileModel.fileProperties(targetPath)
                mime = props["mimeType"] || ""
                if (mime !== "") {
                    var apps = fileModel.availableApps(mime)
                    if (apps.length > 0)
                        items.push({ text: "Open With", shortcut: "", action: "openwith_toggle", isSubmenu: true, icon: "ExternalLink", submenuItems: openWithSubmenuItems(apps, mime) })
                    else
                        items.push({ text: "Open With\u2026", shortcut: "", action: "chooseapp_direct", icon: "ExternalLink", mimeType: mime })
                }
            }
            if (targetIsDir && !isTrashView && !remoteContext) {
                items.push({ text: "Open in Terminal", shortcut: keys("open_terminal"), action: "terminal", icon: "Terminal" })
                items.push(...otherTerminalItems(false))
            }
            if (!targetIsDir && !isTrashView && !remoteContext && fileOps.isExecutable(targetPath)) {
                items.push({ text: "Run", shortcut: "", action: "run", icon: "Play" })
                items.push({ text: "Run in Terminal", shortcut: "", action: "run_terminal", icon: "Terminal" })
            }
            if (!isTrashView && !remoteContext) {
                var custom = customActionItems(typeof mime === "string" ? mime : "")
                if (typeof pluginReport !== "undefined") {
                    for (const entry of pluginReport.plugins) {
                        if (entry.community && entry.enabled)
                            custom.push({ text: "Plugin: " + entry.name, shortcut: "",
                                          action: "community:" + entry.id, icon: "CopyPath" })
                    }
                }
                if (custom.length > 0) {
                    items.push({ separator: true })
                    items = items.concat(custom)
                }
            }
            items.push({ separator: true })
            if (isTrashView) {
                items.push({ text: "Restore", shortcut: "", action: "restore", icon: "Undo" })
                items.push({ text: "Delete Permanently", shortcut: keys("trash"), action: "delete", icon: "Trash", destructive: true })
            } else {
                items.push({ text: "Cut", shortcut: keys("cut"), action: "cut", icon: "Scissors" })
                items.push({ text: "Copy", shortcut: keys("copy"), action: "copy", icon: "Copy" })
                items.push({ text: "Copy Path", shortcut: "", action: "copypath", icon: "CopyPath" })
                items.push({ separator: true })

                if (fileOps.archiveEnabled && !remoteContext) {
                    items.push({ text: "Compress", shortcut: "", action: "compress_toggle", isSubmenu: true, icon: "FolderArchive",
                        submenuItems: [
                            { text: "ZIP", shortcut: "", action: "compress_zip" },
                            { text: "7z", shortcut: "", action: "compress_7z" },
                            { text: "tar.gz", shortcut: "", action: "compress_targz" },
                            { text: "tar.xz", shortcut: "", action: "compress_tarxz" },
                            { text: "tar.bz2", shortcut: "", action: "compress_tarbz2" },
                            { text: "tar.zst", shortcut: "", action: "compress_tarzst" },
                            { text: "tar", shortcut: "", action: "compress_tar" }
                        ]
                    })
                }

                // Extract option for archives
                if (fileOps.archiveEnabled && !remoteContext && !targetIsDir && fileOps.isArchive(targetPath)) {
                    items.push({ text: "Extract Here", shortcut: "", action: "extract", icon: "PackageOpen" })
                    items.push({ text: "Extract to New Folder", shortcut: "", action: "extract_folder", icon: "FolderArchive" })
                    items.push({ text: "Extract To\u2026", shortcut: "", action: "extract_to", icon: "Folder" })
                }

                // Set as wallpaper for image files
                if (!remoteContext && !targetIsDir && fileOps.isHyprland() && typeof mime === "string" && mime.startsWith("image/"))
                    items.push({ text: "Set as Wallpaper", shortcut: "", action: "setwallpaper", icon: "Image" })

                items.push({ separator: true })
                if (effectivePaths.length <= 1 || typeof activePluginIds === "undefined" ||
                    activePluginIds.indexOf("bulk-rename") >= 0) items.push({
                    text: effectivePaths.length > 1 ? "Bulk Rename..." : "Rename...",
                    shortcut: keys("rename"),
                    action: effectivePaths.length > 1 ? "bulkrename" : "rename",
                    icon: "FolderPen"
                })
                items.push({ text: "Move to Trash", shortcut: keys("trash"), action: "trash", icon: "Trash", destructive: true })
            }
            items.push({ separator: true })
            items.push({ text: "Properties", shortcut: keys("properties"), action: "properties", icon: "Info" })
        } else {
            items.push({ text: "Select All", shortcut: keys("select_all"), action: "selectall", icon: "Check" })
            items.push({ separator: true })
            items.push({ text: "View", shortcut: "", action: "view_toggle", isSubmenu: true, icon: "Eye",
                submenuItems: [
                    { text: "Grid", shortcut: keys("grid_view"), action: "view_grid", checked: currentViewMode === "grid", icon: "Grid" },
                    { text: "Miller", shortcut: keys("miller_view"), action: "view_miller", checked: currentViewMode === "miller", icon: "Columns3" },
                    { text: "Detailed", shortcut: keys("detailed_view"), action: "view_detailed", checked: currentViewMode === "detailed", icon: "AlignJustify" }
                ].filter(item => typeof availableViews === "undefined" ||
                                 availableViews.indexOf(item.action.substring(5)) >= 0)
            })
            items.push({ text: "Sort By", shortcut: "", action: "sort_toggle", isSubmenu: true, icon: "SlidersH",
                submenuItems: [
                    { text: "Name", shortcut: "", action: "sort_name", checked: currentSortBy === "name" },
                    { text: "Size", shortcut: "", action: "sort_size", checked: currentSortBy === "size" },
                    { text: "Date Modified", shortcut: "", action: "sort_modified", checked: currentSortBy === "modified" },
                    { text: "Type", shortcut: "", action: "sort_type", checked: currentSortBy === "type" },
                    { separator: true },
                    { text: "Ascending", shortcut: "", action: "sort_asc", checked: currentSortAscending, icon: "ChevronUp" },
                    { text: "Descending", shortcut: "", action: "sort_desc", checked: !currentSortAscending, icon: "ChevronDown" }
                ]
            })
            if (!isTrashView) {
                items.push({ separator: true })
                items.push({ text: "New Folder...", shortcut: keys("new_folder"), action: "newfolder", icon: "Folder" })
                items.push({ text: "New File...", shortcut: keys("new_file"), action: "newfile", icon: "FileText" })
                items.push({ separator: true })
                if (clipboard.hasContent || (!remoteContext && fileOps.hasClipboardImage())) {
                    items.push({
                        text: clipboard.hasContent ? "Paste" : "Paste Image",
                        shortcut: keys("paste"),
                        action: "paste",
                        icon: clipboard.hasContent ? "Clipboard" : "Image"
                    })
                }
                if (!splitViewEnabled)
                    items.push({ text: "Split View Here", shortcut: keys("split_view"), action: "split_here", icon: "SquareSplitHorizontal" })
                else {
                    items.push({ text: "Close Split View", shortcut: keys("split_view"), action: "close_split", icon: "SquareSplitHorizontal" })
                    if (canBookmark)
                        items.push({ text: "Save Split to Bookmarks", shortcut: "", action: "save_current_split", icon: "Bookmark" })
                }
                items.push({ separator: true })
                if (!remoteContext) {
                    items.push({ text: "Open in Terminal", shortcut: keys("open_terminal"), action: "terminal", icon: "Terminal" })
                    items.push(...otherTerminalItems(true))
                }
                items.push({ text: "Properties", shortcut: keys("properties"), action: "properties", icon: "Info" })
            } else {
                items.push({ separator: true })
                items.push({ text: "Empty Trash", shortcut: "", action: "emptytrash", icon: "Trash", destructive: true })
            }
        }
        return items
    }

    function executeAction(action, extraData, mimeType) {
        root.close()
        switch (action) {
        case "open": openRequested(targetPath, targetIsDir || isEmptySpace); break
        case "open_containing_folder": openContainingFolderRequested(targetPath); break
        case "opennewtab": openInNewTabRequested(targetPath); break
        case "openwith": openWithRequested(targetPath, extraData); break
        case "setdefault": if (mimeType && extraData) setDefaultAppRequested(mimeType, extraData); break
        case "chooseapp": chooseAppRequested(targetPath, mimeType || ""); break
        case "chooseapp_direct": chooseAppRequested(targetPath, mimeType || ""); break
        case "cut": cutRequested(effectivePaths); break
        case "copy": copyRequested(effectivePaths); break
        case "copypath": copyPathRequested(targetPath); break
        case "rename": renameRequested(targetPath); break
        case "bulkrename": bulkRenameRequested(effectivePaths); break
        case "trash": trashRequested(effectivePaths); break
        case "restore": restoreRequested(effectivePaths); break
        case "delete": deleteRequested(effectivePaths); break
        case "paste": pasteRequested(effectiveDir); break
        case "selectall": selectAllRequested(); break
        case "terminal": openInTerminalRequested(effectiveDir); break
        case "terminal_other": openInOtherTerminalRequested(effectiveDir); break
        case "run": fileOps.runExecutable(targetPath, false); break
        case "run_terminal": fileOps.runExecutable(targetPath, true); break
        case "newfolder": newFolderRequested(effectiveDir); break
        case "newfile": newFileRequested(effectiveDir); break
        case "properties": propertiesRequested(targetPath); break
        case "split_open": splitViewRequested(targetPath); break
        case "split_here": splitViewRequested(effectiveDir); break
        case "close_split": customActionRequested("close_split"); break
        case "save_current_split": customActionRequested("save_current_split"); break
        case "view_grid": viewModeRequested("grid"); break
        case "view_miller": viewModeRequested("miller"); break
        case "view_detailed": viewModeRequested("detailed"); break
        case "sort_name": sortRequested("name", currentSortAscending); break
        case "sort_size": sortRequested("size", currentSortAscending); break
        case "sort_modified": sortRequested("modified", currentSortAscending); break
        case "sort_type": sortRequested("type", currentSortAscending); break
        case "sort_asc": sortRequested(currentSortBy, true); break
        case "sort_desc": sortRequested(currentSortBy, false); break
        case "compress_zip": fileOps.compressFiles(effectivePaths, "zip"); break
        case "compress_7z": fileOps.compressFiles(effectivePaths, "7z"); break
        case "compress_targz": fileOps.compressFiles(effectivePaths, "tar.gz"); break
        case "compress_tarxz": fileOps.compressFiles(effectivePaths, "tar.xz"); break
        case "compress_tarbz2": fileOps.compressFiles(effectivePaths, "tar.bz2"); break
        case "compress_tarzst": fileOps.compressFiles(effectivePaths, "tar.zst"); break
        case "compress_tar": fileOps.compressFiles(effectivePaths, "tar"); break
        case "extract": fileOps.extractArchive(targetPath, effectiveDir, fileOps.archivePassword(targetPath)); break
        case "extract_folder": {
            // Same folder Enter on an archive unpacks into, without navigating.
            var dest = fileOps.newExtractionFolder(targetPath)
            if (dest)
                fileOps.extractArchive(targetPath, dest, fileOps.archivePassword(targetPath))
            break
        }
        case "extract_to": fileOps.extractArchiveTo(targetPath); break
        case "setwallpaper": fileOps.setWallpaper(targetPath); break
        case "emptytrash": emptyTrashRequested(); break
        case "save_split": saveSplitRequested(selectedFolderPaths); break
        default:
            if (action.startsWith("community:") && typeof pluginReport !== "undefined") {
                const entry = pluginReport.plugins.find(p => p.community && p.enabled &&
                                                        "community:" + p.id === action)
                if (entry && entry.format && typeof pluginFormatter !== "undefined")
                    pluginFormatter.request(entry.id, effectivePaths)
                else if (entry && entry.copy)
                    fileOps.copySelectionText(effectivePaths, entry.copy)
            } else if (action.startsWith("custom:")) {
                var custom = config.customContextActions[parseInt(action.slice(7))]
                if (custom && custom.command)
                    customActionRunRequested(custom.name || "", custom.command, effectivePaths)
            } else {
                customActionRequested(action)
            }
            break
        }
    }

    Component {
        id: itemComponent
        Rectangle {
            height: 32
            width: parent ? parent.width : 260
            radius: Theme.radiusMedium
            color: ((!root.keyboardMode && itemMa.containsMouse)
                    || (root.keyboardMode && !root._inSubmenu && root.highlightedIndex === itemIndex))
                ? Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
                : "transparent"
            Behavior on color {
                ColorAnimation { duration: 100; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve }
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                Loader {
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16
                    Layout.alignment: Qt.AlignVCenter
                    active: !!(itemData && itemData.icon)
                    source: (itemData && itemData.icon) ? "../icons/Icon" + itemData.icon + ".qml" : ""
                    onLoaded: {
                        item.size = 16
                        item.color = Qt.binding(() => itemData && itemData.destructive ? Theme.error : Theme.muted)
                    }
                }
                Text {
                    text: itemData ? itemData.text : ""
                    font.pointSize: Theme.fontNormal
                    color: itemData && itemData.destructive ? Theme.error : Theme.text
                    Layout.fillWidth: true
                    verticalAlignment: Text.AlignVCenter
                }
                Text {
                    text: itemData ? (itemData.shortcut || "") : ""
                    font.pointSize: Theme.fontSmall
                    color: Theme.muted
                    visible: text !== ""
                    verticalAlignment: Text.AlignVCenter
                }
            }
            MouseArea {
                id: itemMa
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered: {
                    // Opening under a stationary pointer must not change
                    // which action the next Enter key will run.
                    if (!root.keyboardMode)
                        root.closeSubmenu(true)
                }
                onClicked: {
                    if (itemData && itemData.action)
                        root.executeAction(itemData.action, itemData.desktopFile || "", itemData.mimeType || "")
                }
            }
        }
    }

    // ── Side submenu trigger row ───────────────────────────────────────────
    Component {
        id: submenuTriggerComponent
        Rectangle {
            id: submenuTrigger
            height: 32
            width: parent ? parent.width : 260
            radius: Theme.radiusMedium
            readonly property bool isActive: root.submenuVisible && root.activeSubmenuKey === root.submenuKeyForItem(itemData)
            color: ((!root.keyboardMode && submenuMa.containsMouse) || isActive
                    || (root.keyboardMode && !root._inSubmenu && root.highlightedIndex === itemIndex))
                ? Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
                : "transparent"
            Behavior on color {
                ColorAnimation { duration: 100; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve }
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 8
                Loader {
                    Layout.preferredWidth: 16
                    Layout.preferredHeight: 16
                    Layout.alignment: Qt.AlignVCenter
                    active: !!(itemData && itemData.icon)
                    source: (itemData && itemData.icon) ? "../icons/Icon" + itemData.icon + ".qml" : ""
                    onLoaded: {
                        item.size = 16
                        item.color = Qt.binding(() => submenuTrigger.isActive ? Theme.text : Theme.muted)
                    }
                }
                Text {
                    text: itemData ? itemData.text : ""
                    font.pointSize: Theme.fontNormal
                    color: Theme.text
                    Layout.fillWidth: true
                    verticalAlignment: Text.AlignVCenter
                }
                Text {
                    text: itemData ? (itemData.shortcut || "") : ""
                    font.pointSize: Theme.fontSmall
                    color: Theme.muted
                    visible: text !== ""
                    verticalAlignment: Text.AlignVCenter
                }
                IconChevronRight {
                    size: 14
                    color: submenuTrigger.isActive ? Theme.text : Theme.muted
                    Layout.alignment: Qt.AlignVCenter
                }
            }
            MouseArea {
                id: submenuMa
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onEntered: {
                    if (!root.keyboardMode)
                        root.openSubmenu(itemData, submenuTrigger)
                }
                onClicked: root.openSubmenu(itemData, submenuTrigger)
            }
        }
    }

    Component {
        id: submenuItemComponent
        Rectangle {
            width: parent ? parent.width : 260
            height: 30
            radius: Theme.radiusMedium
            opacity: 1
            color: ((!root.keyboardMode && subItemMa.containsMouse)
                    || (root.keyboardMode && root._inSubmenu && root.highlightedSubmenuIndex === subItemIndex))
                ? Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.1)
                : "transparent"
            Behavior on color {
                ColorAnimation { duration: 100; easing.type: Theme.animEasingEnter; easing.bezierCurve: Theme.animBezierCurve }
            }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 24
                anchors.rightMargin: 12
                spacing: 8
                Image {
                    source: subItemData && subItemData.iconName
                        ? ("image://icon/" + subItemData.iconName + "?theme=" + config.iconTheme + "&r=" + config.iconRevision)
                        : ""
                    sourceSize: Qt.size(18, 18)
                    Layout.preferredWidth: visible ? 18 : 0
                    Layout.preferredHeight: 18
                    Layout.alignment: Qt.AlignVCenter
                    visible: !!(subItemData && subItemData.iconName) && status === Image.Ready
                }
                Loader {
                    Layout.preferredWidth: active ? 14 : 0
                    Layout.preferredHeight: 14
                    Layout.alignment: Qt.AlignVCenter
                    active: !!(subItemData && subItemData.icon)
                    source: (subItemData && subItemData.icon) ? "../icons/Icon" + subItemData.icon + ".qml" : ""
                    onLoaded: {
                        item.size = 14
                        item.color = Qt.binding(() => Theme.muted)
                    }
                }
                Text {
                    text: subItemData ? subItemData.text : ""
                    font.pointSize: Theme.fontSmall
                    color: Theme.text
                    Layout.fillWidth: true
                    verticalAlignment: Text.AlignVCenter
                }
                Text {
                    text: subItemData ? (subItemData.shortcut || "") : ""
                    font.pixelSize: 11
                    color: Theme.muted
                    visible: text !== ""
                    verticalAlignment: Text.AlignVCenter
                }
                IconCheck {
                    visible: subItemData ? !!subItemData.checked : false
                    size: 14
                    color: Theme.accent
                    Layout.alignment: Qt.AlignVCenter
                }
            }
            MouseArea {
                id: subItemMa
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    if (subItemData && subItemData.action)
                        root.executeAction(subItemData.action, subItemData.desktopFile || "", subItemData.mimeType || "")
                }
            }
        }
    }

    Component {
        id: submenuSeparatorComponent
        Item {
            height: 9
            width: parent ? parent.width : 260
            Rectangle {
                anchors.centerIn: parent
                width: parent.width - 32
                height: 1
                color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.06)
            }
        }
    }

    Component {
        id: separatorComponent
        Item {
            height: 9
            width: parent ? parent.width : 260
            Rectangle {
                anchors.centerIn: parent
                width: parent.width - 16
                height: 1
                color: Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, 0.06)
            }
        }
    }
}
