pragma Singleton
import "../strataicons/IconMapping.js" as StrataMapping
import QtQuick

QtObject {
    id: root

    property color base: theme.base
    // Whether the loaded theme reads as dark (relative luminance of its base).
    readonly property bool isDark: 0.2126 * base.r + 0.7152 * base.g + 0.0722 * base.b < 0.5
    property color mantle: theme.mantle
    property color crust: theme.crust
    property color surface: theme.surface
    property color overlay: theme.overlay
    property color text: theme.text
    property color subtext: theme.subtext
    property color muted: theme.muted
    function iconComponentSource(type) {
        return Qt.resolvedUrl((StrataMapping.types[type] ? "../strataicons/" : "../icons/") + type + ".qml")
    }

    function fileIconSource(iconName, fileName, logicalSize, grid) {
        return "image://icon/" + encodeURIComponent(iconName || "text-x-generic")
            + "?theme=" + encodeURIComponent(config.iconTheme)
            + "&r=" + config.iconRevision
            + "&accent=" + encodeURIComponent(theme.accent)
            + "&background=" + encodeURIComponent(theme.base)
            + "&fileColors=" + config.fileIconColors
            + "&name=" + encodeURIComponent(fileName || "")
            + "&logicalSize=" + (logicalSize || 48)
            + "&context=" + (grid ? "grid" : "interface")
    }

    property color accent: theme.accent
    property color success: theme.success
    property color warning: theme.warning
    property color error: theme.error
    property var terminalPalette: theme.terminalPalette

    // Disk space bars turn yellow from 75% used and red from 90% in every
    // theme: a theme's warning and error colours where they read as yellow
    // and red, a fixed amber and red where they do not (several themes have
    // a teal, blue or grey warning or error).
    function _hueWithin(c, from, to) {
        const h = c.hslHue * 360
        return c.hslHue >= 0 && c.hslSaturation > 0.35
            && (from <= to ? h >= from && h <= to : h >= from || h <= to)
    }
    readonly property color usageWarning: _hueWithin(warning, 25, 70) ? warning : "#e5a50a"
    readonly property color usageCritical: _hueWithin(error, 330, 20) ? error : "#e01b24"
    function usageColor(percent) {
        return percent >= 90 ? usageCritical : percent >= 75 ? usageWarning : accent
    }

    property int radiusSmall: config.radiusSmall
    property int radiusMedium: config.radiusMedium
    property int radiusLarge: config.radiusLarge
    readonly property real baseFontSize: {
        if (config.fontSize > 0) return config.fontSize
        var pointSize = Qt.application.font.pointSize
        return pointSize > 0 ? pointSize : 10
    }
    // Icons of dotfiles are drawn at this opacity so they stand apart.
    readonly property real hiddenIconOpacity: 0.55
    readonly property real uiScale: Math.max(1.0, baseFontSize / 10.0)
    readonly property int spacing: Math.round(8 * uiScale)
    readonly property int fontSmall: Math.max(7, Math.round(baseFontSize - 1))
    readonly property int fontNormal: Math.max(8, Math.round(baseFontSize))
    readonly property int fontLarge: Math.max(10, Math.round(baseFontSize + 2))
    readonly property int controlSize: Math.round(32 * uiScale)
    readonly property int compactControlSize: Math.round(28 * uiScale)
    readonly property int defaultFileRowHeight: 28
    readonly property int titleBarHeight: Math.round(34 * uiScale)
    readonly property int toolbarRowHeight: Math.round(44 * uiScale)
    property bool transparencyEnabled: config.transparencyEnabled
    property real transparencyLevel: Math.max(0, Math.min(1, config.transparencyLevel))
    // What containerColor() applies. One animated value, so toggling transparency
    // fades the window in and out instead of snapping, and level changes ease too.
    property real transparencyStrength: transparencyEnabled ? transparencyLevel : 0
    property bool animationsEnabled: config.animationsEnabled

    readonly property int animDurationFast: animationsEnabled ? config.animDurationFast : 0
    readonly property int animDuration: animationsEnabled ? config.animDuration : 0
    readonly property int animDurationSlow: animationsEnabled ? config.animDurationSlow : 0
    function _curveToEasing(name) {
        switch (name) {
        case "Linear":       return Easing.Linear
        case "InCubic":      return Easing.InCubic
        case "OutCubic":     return Easing.OutCubic
        case "InOutCubic":   return Easing.InOutCubic
        case "OutBack":      return Easing.OutBack
        case "InOutQuad":    return Easing.InOutQuad
        case "OutQuad":      return Easing.OutQuad
        case "OutExpo":      return Easing.OutExpo
        case "InOutExpo":    return Easing.InOutExpo
        case "Bezier":       return Easing.BezierSpline
        default:             return Easing.OutCubic
        }
    }

    readonly property int animEasingEnter: _curveToEasing(config.animCurveEnter)
    readonly property int animEasingExit: _curveToEasing(config.animCurveExit)
    readonly property int animEasingTransition: _curveToEasing(config.animCurveTransition)
    // Material-design standard easing curve. Used when any of the above
    // resolves to Easing.BezierSpline — every Behavior that consumes one
    // of the animEasing* properties also sets easing.bezierCurve to this.
    readonly property var animBezierCurve: [0.4, 0.0, 0.2, 1.0, 1.0, 1.0]

    Behavior on base {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on mantle {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on crust {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on surface {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on overlay {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on text {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on subtext {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on muted {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on accent {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on success {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on warning {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on error {
        ColorAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on radiusSmall {
        NumberAnimation { duration: root.animDurationFast; easing.type: root.animEasingEnter; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on radiusMedium {
        NumberAnimation { duration: root.animDurationFast; easing.type: root.animEasingEnter; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on radiusLarge {
        NumberAnimation { duration: root.animDurationFast; easing.type: root.animEasingEnter; easing.bezierCurve: root.animBezierCurve }
    }

    Behavior on transparencyStrength {
        NumberAnimation { duration: root.animDurationSlow; easing.type: root.animEasingTransition; easing.bezierCurve: root.animBezierCurve }
    }

    // Mark up a file name for Text.StyledText with every case-insensitive
    // occurrence of query in accent + bold. The name is HTML-escaped, so
    // callers must switch to StyledText only when a query is set.
    // ponytail: glob queries (* ? [ ^ $) get no highlight; matching them
    // against the name needs the proxy's regex, which QML can't reach.
    function highlightMatch(name, query) {
        var esc = function(s) {
            return s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
        }
        if (!query || /[*?\[]/.test(query) || query[0] === "^" || query[query.length - 1] === "$")
            return esc(name)
        var lower = name.toLowerCase()
        var q = query.toLowerCase()
        var out = ""
        var i = 0
        while (true) {
            var j = lower.indexOf(q, i)
            if (j < 0) break
            out += esc(name.substring(i, j))
                + '<font color="' + accent + '"><b>' + esc(name.substring(j, j + q.length)) + '</b></font>'
            i = j + q.length
        }
        return out + esc(name.substring(i))
    }

    function containerColor(color, defaultAlpha) {
        var alpha = 1 - transparencyStrength * (1 - defaultAlpha)
        return Qt.rgba(color.r, color.g, color.b, alpha)
    }
}
