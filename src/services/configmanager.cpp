#include "services/configmanager.h"
#include "services/themeloader.h"

#define TOML_HEADER_ONLY 1
#include "third_party/toml.hpp"

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QKeySequence>
#include <QSaveFile>
#include "services/networkmounts.h"
#include <QTimer>
#include <sstream>
#include <climits>

namespace {

QVariantMap pluginPreferencesFrom(const toml::table &doc)
{
    const auto plugins = doc["plugins"];
    QVariantMap prefs;
    prefs[""] = QString::fromStdString(plugins["profile"].value_or(std::string("standard")));
    for (const auto *key : {"enabled", "disabled"}) {
        if (const auto *ids = plugins[key].as_array()) {
            for (const auto &node : *ids)
                if (auto id = node.value<std::string>(); id && !id->empty())
                    prefs[QString::fromStdString(*id)] = QString::fromLatin1(key);
        }
    }
    return prefs;
}

// A failed parse must never turn a partial settings update into a new file.
// Read before detaching the watcher so an external repair is still noticed.
bool readForUpdate(const QString &path, toml::table &config)
{
    if (!QFile::exists(path))
        return true;
    try {
        config = toml::parse_file(path.toStdString());
        return true;
    } catch (const toml::parse_error &) {
        qWarning("config.toml does not parse; settings not saved");
        return false;
    }
}

// Write the document atomically: a crash or full disk mid-write must not
// leave a truncated config.toml behind (the sample writer already does this).
bool writeConfigDocument(const QString &path, const toml::table &config)
{
    std::ostringstream out;
    out << config;
    const std::string text = out.str();

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qWarning() << "Could not open config for writing:" << path << file.errorString();
        return false;
    }
    file.write(text.data(), qint64(text.size()));
    if (!file.commit()) {
        qWarning() << "Could not write config:" << path << file.errorString();
        return false;
    }
    return true;
}

} // namespace
#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace {
// 0 disables auto-hiding; anything narrower than 320 would hide it at sizes the
// window cannot reach, and anything wider than 2000 would hide it always.
int clampedAutoHideWidth(int value)
{
    return value <= 0 ? 0 : qBound(320, value, 2000);
}

bool validSidebarHeader(const QString &header)
{
    return header == QLatin1String("name") || header == QLatin1String("logo")
           || header == QLatin1String("button") || header == QLatin1String("none");
}
}


namespace {

struct ShortcutSpec {
    const char *action;
    const char *label;
};

const ShortcutSpec kShortcutSpecs[] = {
    {"open", "Open"},
    {"back", "Back"},
    {"forward", "Forward"},
    {"parent", "Go to Parent"},
    {"home", "Home"},
    {"refresh", "Refresh"},
    {"new_tab", "New Tab"},
    {"new_window", "New Window"},
    {"close_tab", "Close Tab"},
    {"next_tab", "Next Tab"},
    {"previous_tab", "Previous Tab"},
    {"reopen_tab", "Reopen Closed Tab"},
    {"open_in_new_tab", "Open in New Tab"},
    {"open_in_split", "Open in Split View"},
    {"copy", "Copy"},
    {"cut", "Cut"},
    {"paste", "Paste"},
    {"rename", "Rename"},
    {"new_folder", "New Folder"},
    {"new_file", "New File"},
    {"trash", "Move to Trash"},
    {"permanent_delete", "Permanent Delete"},
    {"toggle_hidden", "Toggle Hidden Files"},
    {"toggle_transparency", "Toggle Transparency"},
    {"quick_preview", "Quick Preview"},
    {"search", "Search"},
    {"context_menu", "Show Context Menu"},
    {"open_terminal", "Open in Terminal"},
    {"properties", "Properties"},
    {"path_bar", "Focus Path Bar"},
    {"toggle_sidebar", "Toggle Sidebar"},
    {"split_view", "Toggle Split View"},
    {"toggle_terminal", "Toggle Terminal Panel"},
    {"focus_next_pane", "Focus Next Pane"},
    {"focus_previous_pane", "Focus Previous Pane"},
    {"focus_left_pane", "Focus Left Pane"},
    {"focus_right_pane", "Focus Right Pane"},
    {"focus_up_pane", "Focus Top Pane"},
    {"focus_down_pane", "Focus Bottom Pane"},
    {"toggle_split_orientation", "Toggle Split Orientation"},
    {"grid_view", "Grid View"},
    {"miller_view", "Miller View"},
    {"detailed_view", "Detailed View"},
    {"select_all", "Select All"},
    {"undo", "Undo"},
    {"redo", "Redo"},
    {"settings", "Open Settings"},
    {"edit_config", "Edit config.toml"},
    {"keyboard_shortcuts", "Open Keyboard Shortcuts"},
};

QStringList iconSearchDirs()
{
    QStringList searchDirs;
    const QString home = QDir::homePath();
    searchDirs.append(home + "/.icons");
    searchDirs.append(home + "/.local/share/icons");
    searchDirs.append("/usr/share/icons");
    searchDirs.append("/usr/local/share/icons");

    const QString xdgDirs = qEnvironmentVariable("XDG_DATA_DIRS", "/usr/share:/usr/local/share");
    for (const QString &dir : xdgDirs.split(':')) {
        const QString iconDir = dir + "/icons";
        if (!searchDirs.contains(iconDir))
            searchDirs.append(iconDir);
    }

    return searchDirs;
}

// Default bookmarks follow the XDG user dirs, so they keep working on systems
// where the folders are localised (Documentos, Imagens, ...). Entries that
// don't resolve to a real directory are dropped instead of shipping a
// bookmark that opens an empty view. Pictures and Downloads are left out:
// the sidebar's quick-access section already lists them.
QStringList defaultBookmarkPaths()
{
    QStringList paths = {
        QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
        QStandardPaths::writableLocation(QStandardPaths::MusicLocation),
        QStandardPaths::writableLocation(QStandardPaths::MoviesLocation),
        QDir::homePath() + QStringLiteral("/Projects"),
    };

    paths.removeAll(QString());
    paths.removeDuplicates();
    paths.removeIf([](const QString &path) { return !QFileInfo(path).isDir(); });
    return paths;
}

} // namespace

QMap<QString, QString> ConfigManager::s_defaultShortcuts = {
    {"open", "Return"},
    {"back", "Alt+Left"},
    {"forward", "Alt+Right"},
    {"parent", "Alt+Up"},
    {"home", "Alt+Home"},
    {"refresh", "F5"},
    {"new_tab", "Ctrl+T"},
    {"new_window", "Ctrl+Alt+N"},
    {"close_tab", "Ctrl+W"},
    {"next_tab", "Ctrl+Tab"},
    {"previous_tab", "Ctrl+Shift+Tab"},
    {"reopen_tab", "Ctrl+Shift+T"},
    {"open_in_new_tab", "Ctrl+Return"},
    {"open_in_split", "Ctrl+Shift+Return"},
    {"copy", "Ctrl+C"},
    {"cut", "Ctrl+X"},
    {"paste", "Ctrl+V"},
    {"rename", "F2"},
    {"new_folder", "Ctrl+Shift+N"},
    {"new_file", "Ctrl+N"},
    {"trash", "Delete"},
    {"permanent_delete", "Shift+Delete"},
    {"toggle_hidden", "Ctrl+H"},
    {"toggle_transparency", "Ctrl+Shift+B"},
    {"quick_preview", "Space"},
    {"search", "Ctrl+F"},
    {"context_menu", "Shift+F10"},
    {"open_terminal", "Ctrl+Alt+T"},
    {"properties", "Alt+Return"},
    {"path_bar", "Ctrl+L"},
    {"toggle_sidebar", "F9"},
    {"split_view", "F3"},
    {"toggle_terminal", "F4"},
    {"focus_next_pane", "F6"},
    {"focus_previous_pane", "Shift+F6"},
    {"focus_left_pane", "Ctrl+Alt+Left"},
    {"focus_right_pane", "Ctrl+Alt+Right"},
    {"focus_up_pane", "Ctrl+Alt+Up"},
    {"focus_down_pane", "Ctrl+Alt+Down"},
    {"toggle_split_orientation", "Ctrl+Shift+O"},
    {"grid_view", "Ctrl+1"},
    {"miller_view", "Ctrl+2"},
    {"detailed_view", "Ctrl+3"},
    {"select_all", "Ctrl+A"},
    {"undo", "Ctrl+Z"},
    {"redo", "Ctrl+Shift+Z"},
    {"settings", "Ctrl+,"},
    {"edit_config", "Ctrl+Shift+,"},
    {"keyboard_shortcuts", "Ctrl+?"},
};

ConfigManager::ConfigManager(const QString &configPath, QObject *parent, const QStringList &themesDirs,
                             bool desktopDark, bool bookmarksEnabled)
    : QObject(parent)
    , m_configPath(configPath)
    , m_themesDirs(themesDirs)
    , m_desktopDark(desktopDark)
    , m_bookmarksEnabled(bookmarksEnabled)
{
    setDefaults();
    seedDocumentedConfig();
    loadConfig();
    loadFolderSort();

    // Editors save by writing a temp file and renaming over the target, which
    // gives config.toml a new inode and silently drops a file-only watch. Watch
    // the directory too — it survives the replacement — and re-arm the file
    // watch from either signal.
    m_configModified = QFileInfo(m_configPath).lastModified();
    // Editors often save in several steps (truncate, then write), and each
    // step fires the watcher. Reading on the first one sees an empty file,
    // which parses fine and resets every setting to its default; if the
    // final write then lands on the same mtime, it is never picked up. Wait
    // for the writes to settle and read once.
    auto *reloadDebounce = new QTimer(this);
    reloadDebounce->setSingleShot(true);
    reloadDebounce->setInterval(150);
    connect(reloadDebounce, &QTimer::timeout, this, [this]() {
        const QFileInfo info(m_configPath);
        if (!info.exists())
            return;
        if (!m_watcher.files().contains(m_configPath))
            m_watcher.addPath(m_configPath);
        // HyprFM never writes an empty config, so an empty file is an editor
        // caught mid-save. Keep the current settings; the real write follows.
        if (info.size() == 0)
            return;
        // The directory also changes when session.json and friends are written,
        // so only reload when config.toml itself moved on.
        if (info.lastModified() == m_configModified)
            return;
        m_configModified = info.lastModified();
        reload();
    });
    const auto scheduleReload = [this, reloadDebounce]() {
        // Re-arm straight away: an atomic save gives the file a new inode and
        // drops the watch, and the debounce must not leave a gap there.
        if (QFileInfo::exists(m_configPath) && !m_watcher.files().contains(m_configPath))
            m_watcher.addPath(m_configPath);
        reloadDebounce->start();
    };
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, scheduleReload);

    if (QFile::exists(m_configPath))
        m_watcher.addPath(m_configPath);
    m_watcher.addPath(QFileInfo(m_configPath).absolutePath());
    // Icon generators update several files in a burst. Publish one revision
    // after the writes settle, keeping partially written themes out of QML.
    m_iconRefreshTimer.setSingleShot(true);
    m_iconRefreshTimer.setInterval(300);
    connect(&m_iconRefreshTimer, &QTimer::timeout, this, [this]() {
        if (!m_autoRefreshIcons) return;
        watchIconTheme();
        ++m_iconRevision;
        emit iconRevisionChanged();
    });
    const auto scheduleIconRefresh = [this]() {
        if (m_autoRefreshIcons) m_iconRefreshTimer.start();
    };
    connect(&m_iconWatcher, &QFileSystemWatcher::fileChanged, this, scheduleIconRefresh);
    connect(&m_iconWatcher, &QFileSystemWatcher::directoryChanged, this, scheduleIconRefresh);
    watchIconTheme();
}

QStringList ConfigManager::availableThemes() const
{
    QStringList themes;
    for (const QString &themesDir : m_themesDirs) {
        if (themesDir.isEmpty())
            continue;
        QDir dir(themesDir);
        const QStringList files =
            dir.entryList({"*.toml"}, QDir::Files, QDir::Name | QDir::IgnoreCase);
        for (const QString &fileName : files) {
            const QString name = QFileInfo(fileName).completeBaseName();
            if (!themes.contains(name))
                themes.append(name);
        }
    }
    if (QFile::exists(ThemeLoader::pywalColorsPath()) && !themes.contains("pywal"))
        themes.append(QStringLiteral("pywal"));
    themes.sort(Qt::CaseInsensitive);
    return themes;
}

QStringList ConfigManager::availableFonts() const
{
    QStringList fonts = QFontDatabase().families();
    fonts.removeDuplicates();
    fonts.sort(Qt::CaseInsensitive);
    return fonts;
}

QStringList ConfigManager::availableMonospaceFonts() const
{
    const QFontDatabase db;
    QStringList fonts;
    for (const QString &family : db.families()) {
        if (db.isFixedPitch(family) && !fonts.contains(family))
            fonts.append(family);
    }
    fonts.sort(Qt::CaseInsensitive);
    return fonts;
}

QStringList ConfigManager::availableIconThemes() const
{
    QStringList themes;
    for (const QString &baseDir : iconSearchDirs()) {
        QDir dir(baseDir);
        const QFileInfoList entries = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &entry : entries) {
            if (!QFile::exists(entry.filePath() + "/index.theme"))
                continue;

            const QString name = entry.fileName();
            if (!themes.contains(name))
                themes.append(name);
        }
    }

    themes.sort(Qt::CaseInsensitive);
    return themes;
}

void ConfigManager::setDefaults()
{
    m_lightTheme = QStringLiteral("catppuccin-latte");
    m_darkTheme = QStringLiteral("catppuccin-mocha");
    m_theme = m_desktopDark ? m_darkTheme : m_lightTheme;
    // Empty means "whatever the desktop is set to": main.cpp asks the XDG
    // portal and hands the answer to setIconThemeFallback(). Adwaita ships 47
    // mimetype icons, so pinning it here made most file types fall through to
    // whichever fallback theme happened to have them - and it stays the
    // built-in answer for a desktop that publishes nothing.
    m_iconTheme.clear();
    m_autoRefreshIcons = true;
    m_iconThemeFallback = QStringLiteral("Adwaita");
    m_fontFamily.clear();
    m_defaultView = "grid";
    m_splitOrientation = QStringLiteral("vertical");
    m_showHidden = false;
    m_hiddenLast = false;
    m_gridFixedColumns = false;
    m_rightClickToEditPath = true;
    m_singleClickOpensFolders = false;
    m_restoreTabs = true;
    m_builtinTerminal = false;
    m_terminalFontFamily.clear();
    m_terminalFontSize = 0;
    m_terminalLigatures = false;
    m_terminalCursorStyle = QStringLiteral("block");
    m_terminalCursorBlink = true;
    m_terminalScrollbackLines = 10000;
    m_sortBy = "name";
    m_sortAscending = true;
    m_rememberSortPerFolder = true;
    m_sidebarPosition = "left";
    m_sidebarWidth = 200;
    m_dependencyStartupCheck = true;
    m_sidebarVisible = true;
    m_sidebarHeader = QStringLiteral("name");
    m_sidebarAutoHideWidth = 700;
    m_hiddenQuickAccess.clear();
    setListColumnsNormalized({}, {});
    setMillerFractionsClamped(0.2, 0.5);
    m_bookmarks = m_bookmarksEnabled ? defaultBookmarkPaths() : QStringList{};
    m_bookmarkNames.clear();
    m_radiusSmall = 4;
    m_radiusMedium = 8;
    m_radiusLarge = 12;
    m_transparencyEnabled = true;
    m_transparencyLevel = 1.0;
    m_animationsEnabled = true;
    m_animDurationFast = 100;
    m_animDuration = 200;
    m_animDurationSlow = 350;
    m_animCurveEnter = QStringLiteral("OutCubic");
    m_animCurveExit = QStringLiteral("InCubic");
    m_animCurveTransition = QStringLiteral("Bezier");
    m_showWindowControls = false;  // overridden by runtime detection
    m_showWindowControlsExplicit = false;
    m_windowButtonLayout = QStringLiteral(":minimize,maximize,close");
    m_shortcuts = s_defaultShortcuts;
}

void ConfigManager::watchIconTheme()
{
    const auto watchedFiles = m_iconWatcher.files();
    const auto watchedDirs = m_iconWatcher.directories();
    if (!watchedFiles.isEmpty()) m_iconWatcher.removePaths(watchedFiles);
    if (!watchedDirs.isEmpty()) m_iconWatcher.removePaths(watchedDirs);
    if (!m_autoRefreshIcons) {
        m_iconRefreshTimer.stop();
        return;
    }
    const QString themeName = m_iconTheme.isEmpty() ? m_iconThemeFallback : m_iconTheme;
    // The user-writable folders IconProvider searches; system themes in
    // /usr/share only change on a package update.
    for (const QString &root : {QDir::homePath() + QStringLiteral("/.icons/"),
                                QDir::homePath() + QStringLiteral("/.local/share/icons/")}) {
        const QString baseDir = root + themeName;
        const QString iconDir = baseDir + QStringLiteral("/scalable/places");
        for (const QString &path : {iconDir, baseDir + QStringLiteral("/index.theme"),
                                    iconDir + QStringLiteral("/folder.svg")}) {
            if (QFileInfo::exists(path))
                m_iconWatcher.addPath(path);
        }
    }
}

void ConfigManager::reload()
{
    m_iconRevision++;
    loadConfig();
    watchIconTheme();
    emit iconRevisionChanged();
    emit configChanged();
}

void ConfigManager::loadConfig()
{
    if (!QFile::exists(m_configPath))
        return;

    try {
        // Parse before touching any member: a broken file (a duplicated table,
        // a typo) must leave the last good configuration in effect.
        auto config = toml::parse_file(m_configPath.toStdString());
        const auto prefs = pluginPreferencesFrom(config);
        if (m_pluginPreferences != prefs) {
            m_pluginPreferences = prefs;
            emit pluginPreferencesChanged();
        }
        // Every key that is not in the file goes back to its default, so
        // deleting a line from config.toml takes effect on reload instead of
        // leaving the old value in memory. The window-controls default comes
        // from the compositor at runtime, not from the file; keep it.
        setDefaults();
        m_showWindowControls = m_showWindowControlsRuntimeDefault;


        if (auto v = config["general"]["light_theme"].value<std::string>())
            m_lightTheme = QString::fromStdString(*v);
        if (auto v = config["general"]["dark_theme"].value<std::string>())
            m_darkTheme = QString::fromStdString(*v);
        // No "theme": the half of the pair that matches the desktop.
        m_theme = m_desktopDark ? m_darkTheme : m_lightTheme;
        if (auto v = config["general"]["theme"].value<std::string>())
            m_theme = QString::fromStdString(*v);
        if (auto v = config["general"]["auto_refresh_icons"].value<bool>())
            m_autoRefreshIcons = *v;
        if (auto v = config["general"]["icon_theme"].value<std::string>())
            m_iconTheme = QString::fromStdString(*v);
        if (auto v = config["general"]["font_family"].value<std::string>())
            m_fontFamily = QString::fromStdString(*v);
        if (auto v = config["general"]["default_view"].value<std::string>())
            m_defaultView = QString::fromStdString(*v);
        if (auto v = config["general"]["split_orientation"].value<std::string>()) {
            QString val = QString::fromStdString(*v).trimmed().toLower();
            if (val == QLatin1String("horizontal") || val == QLatin1String("horiz") || val == QLatin1String("top_bottom"))
                m_splitOrientation = QStringLiteral("horizontal");
            else
                m_splitOrientation = QStringLiteral("vertical");
        }
        if (auto v = config["general"]["show_hidden"].value<bool>())
            m_showHidden = *v;
        if (auto v = config["general"]["hidden_last"].value<bool>())
            m_hiddenLast = *v;
        if (auto v = config["general"]["grid_fixed_columns"].value<bool>())
            m_gridFixedColumns = *v;
        if (auto v = config["general"]["right_click_to_edit_path"].value<bool>())
            m_rightClickToEditPath = *v;
        if (auto v = config["general"]["single_click_opens_folders"].value<bool>())
            m_singleClickOpensFolders = *v;
        if (auto v = config["general"]["restore_tabs"].value<bool>())
            m_restoreTabs = *v;
        if (auto v = config["general"]["builtin_terminal"].value<bool>())
            m_builtinTerminal = *v;
        if (auto v = config["terminal"]["font_family"].value<std::string>())
            m_terminalFontFamily = QString::fromStdString(*v).trimmed();
        if (auto v = config["terminal"]["font_size"].value<double>())
            m_terminalFontSize = qBound(0.0, *v, 72.0);
        else if (auto v = config["terminal"]["font_size"].value<int64_t>())
            m_terminalFontSize = qBound(0.0, double(*v), 72.0);
        if (auto v = config["terminal"]["ligatures"].value<bool>())
            m_terminalLigatures = *v;
        if (auto v = config["terminal"]["cursor_blink"].value<bool>())
            m_terminalCursorBlink = *v;
        // ponytail: capped at a million lines, a few hundred MB at worst.
        if (auto v = config["terminal"]["scrollback_lines"].value<int64_t>())
            m_terminalScrollbackLines = int(std::clamp<int64_t>(*v, 0, 1000000));
        if (auto v = config["terminal"]["cursor_style"].value<std::string>()) {
            const QString style = QString::fromStdString(*v).trimmed().toLower();
            if (style == "block" || style == "bar" || style == "underline")
                m_terminalCursorStyle = style;
        }
        if (auto v = config["general"]["dependency_startup_check"].value<bool>())
            m_dependencyStartupCheck = *v;
        if (auto v = config["general"]["sort_by"].value<std::string>())
            m_sortBy = QString::fromStdString(*v);
        if (auto v = config["general"]["sort_ascending"].value<bool>())
            m_sortAscending = *v;
        if (auto v = config["general"]["remember_sort_per_folder"].value<bool>())
            m_rememberSortPerFolder = *v;

        if (auto v = config["sidebar"]["position"].value<std::string>())
            m_sidebarPosition = QString::fromStdString(*v);
        if (auto v = config["sidebar"]["width"].value<int64_t>())
            m_sidebarWidth = static_cast<int>(*v);
        if (auto v = config["sidebar"]["visible"].value<bool>())
            m_sidebarVisible = *v;
        // show_title = false shipped briefly on main before header did.
        if (auto v = config["sidebar"]["show_title"].value<bool>(); v && !*v)
            m_sidebarHeader = QStringLiteral("none");
        if (auto v = config["sidebar"]["header"].value<std::string>()) {
            const QString header = QString::fromStdString(*v);
            if (validSidebarHeader(header))
                m_sidebarHeader = header;
        }
        if (auto v = config["sidebar"]["auto_hide_width"].value<int64_t>())
            m_sidebarAutoHideWidth = clampedAutoHideWidth(static_cast<int>(*v));

        // Quick-access entries the user removed from the sidebar, by name
        // ("Pictures", "Network", ...). Absent key = show everything.
        m_hiddenQuickAccess.clear();
        if (auto arr = config["sidebar"]["hidden_quick_access"].as_array()) {
            for (const auto &item : *arr) {
                if (auto v = item.value<std::string>())
                    m_hiddenQuickAccess.append(QString::fromStdString(*v));
            }
        }

        // Detailed view columns
        if (auto arr = config["list_view"]["columns"].as_array()) {
            QStringList columns;
            for (const auto &item : *arr) {
                if (auto v = item.value<std::string>())
                    columns.append(QString::fromStdString(*v));
            }
            QVariantMap widths;
            if (auto tbl = config["list_view"]["column_widths"].as_table()) {
                for (const auto &[key, value] : *tbl) {
                    if (auto w = value.value<int64_t>())
                        widths.insert(QString::fromStdString(std::string(key.str())), static_cast<int>(*w));
                }
            }
            setListColumnsNormalized(columns, widths);
        }

        // Miller view column widths
        {
            double parent = m_millerParent, current = m_millerCurrent;
            if (auto v = config["miller_view"]["parent_fraction"].value<double>())
                parent = *v;
            if (auto v = config["miller_view"]["current_fraction"].value<double>())
                current = *v;
            setMillerFractionsClamped(parent, current);
        }

        // Appearance
        if (auto v = config["appearance"]["radius_small"].value<int64_t>())
            m_radiusSmall = static_cast<int>(*v);
        if (auto v = config["appearance"]["radius_medium"].value<int64_t>())
            m_radiusMedium = static_cast<int>(*v);
        if (auto v = config["appearance"]["radius_large"].value<int64_t>())
            m_radiusLarge = static_cast<int>(*v);
        if (auto v = config["appearance"]["transparency_enabled"].value<bool>())
            m_transparencyEnabled = *v;
        if (auto v = config["appearance"]["transparency_level"].value<double>())
            m_transparencyLevel = qBound(0.0, *v, 1.0);
        if (auto v = config["appearance"]["animations_enabled"].value<bool>())
            m_animationsEnabled = *v;
        if (auto v = config["appearance"]["anim_duration_fast"].value<int64_t>())
            m_animDurationFast = qBound(0, static_cast<int>(*v), 1000);
        if (auto v = config["appearance"]["anim_duration"].value<int64_t>())
            m_animDuration = qBound(0, static_cast<int>(*v), 2000);
        if (auto v = config["appearance"]["anim_duration_slow"].value<int64_t>())
            m_animDurationSlow = qBound(0, static_cast<int>(*v), 3000);
        if (auto v = config["appearance"]["anim_curve_enter"].value<std::string>())
            m_animCurveEnter = QString::fromStdString(*v);
        if (auto v = config["appearance"]["anim_curve_exit"].value<std::string>())
            m_animCurveExit = QString::fromStdString(*v);
        if (auto v = config["appearance"]["anim_curve_transition"].value<std::string>())
            m_animCurveTransition = QString::fromStdString(*v);

        // Window controls
        if (auto v = config["window"]["show_controls"].value<bool>()) {
            m_showWindowControls = *v;
            m_showWindowControlsExplicit = true;
        }
        if (auto v = config["window"]["button_layout"].value<std::string>())
            m_windowButtonLayout = QString::fromStdString(*v);

        if (auto arr = config["bookmarks"]["paths"].as_array()) {
            m_bookmarks.clear();
            for (const auto &item : *arr) {
                if (auto v = item.value<std::string>())
                    m_bookmarks.append(QString::fromStdString(*v));
            }
        }
        if (auto names = config["bookmarks"]["names"].as_table()) {
            for (const auto &[key, val] : *names) {
                if (auto v = val.value<std::string>())
                    m_bookmarkNames.insert(QString::fromStdString(std::string(key)),
                                           QString::fromStdString(*v));
            }
        }

        m_savedSplits.clear();
        if (auto arr = config["saved_splits"]["splits"].as_array()) {
            for (const auto &item : *arr) {
                if (auto tbl = item.as_table()) {
                    // Hand-written entries may start with ~/, which the tab
                    // model would treat as a relative path.
                    const auto expand = [](const std::string &path) {
                        const QString p = QString::fromStdString(path);
                        return p.startsWith(QLatin1String("~/")) ? QDir::homePath() + p.mid(1) : p;
                    };
                    QVariantMap split;
                    if (auto v = (*tbl)["name"].value<std::string>())
                        split.insert("name", QString::fromStdString(*v));
                    // Accept the initial saved-splits format too, so local
                    // pre-release configurations keep their pairs and names.
                    auto primary = (*tbl)["primary_path"].value<std::string>();
                    if (!primary) primary = (*tbl)["primaryPath"].value<std::string>();
                    auto secondary = (*tbl)["secondary_path"].value<std::string>();
                    if (!secondary) secondary = (*tbl)["secondaryPath"].value<std::string>();
                    if (primary) split.insert("primaryPath", expand(*primary));
                    if (secondary) split.insert("secondaryPath", expand(*secondary));
                    if (auto v = (*tbl)["orientation"].value<std::string>())
                        split.insert("orientation", QString::fromStdString(*v));
                    if (auto v = (*tbl)["position"].value<int64_t>())
                        split.insert("position", int(qBound(int64_t(0), *v, int64_t(INT_MAX))));
                    if (split.contains("primaryPath") && split.contains("secondaryPath"))
                        m_savedSplits.append(split);
                }
            }
        }

        m_customContextActions.clear();
        if (auto arr = config["context_menu"]["actions"].as_array()) {
            for (const auto &item : *arr) {
                if (auto tbl = item.as_table()) {
                    QVariantMap action;
                    if (auto v = (*tbl)["name"].value<std::string>())
                        action["name"] = QString::fromStdString(*v);
                    if (auto v = (*tbl)["command"].value<std::string>())
                        action["command"] = QString::fromStdString(*v);
                    if (auto v = (*tbl)["shortcut"].value<std::string>())
                        action["shortcut"] = QString::fromStdString(*v);
                    if (auto types = (*tbl)["types"].as_array()) {
                        QStringList typeList;
                        for (const auto &t : *types) {
                            if (auto v = t.value<std::string>())
                                typeList.append(QString::fromStdString(*v));
                        }
                        action["types"] = typeList;
                    }
                    m_customContextActions.append(action);
                }
            }
        }

        if (auto tbl = config["shortcuts"].as_table()) {
            for (const auto &[key, val] : *tbl) {
                if (auto v = val.value<std::string>()) {
                    m_shortcuts[QString::fromStdString(std::string(key))] =
                        QString::fromStdString(*v);
                }
            }

            // Migrate the old default new-file shortcut so existing configs
            // pick up Ctrl+N unless the user chose a different custom binding.
            if (m_shortcuts.value(QStringLiteral("new_file")) == QStringLiteral("Ctrl+Alt+N"))
                m_shortcuts[QStringLiteral("new_file")] = s_defaultShortcuts.value(QStringLiteral("new_file"));
        }

        setConfigError(customActionShortcutProblems());
    } catch (const toml::parse_error &err) {
        qWarning() << "Config parse error:" << err.what();
        const auto desc = err.description();
        const QString message = QStringLiteral("config.toml line %1: %2")
            .arg(err.source().begin.line)
            .arg(QString::fromUtf8(desc.data(), int(desc.size())));
        setConfigError(message);
    }
    emit listColumnsChanged();
    emit millerFractionsChanged();
    emit savedSplitsChanged();
}

// Keeps every Miller column at least kMillerMinFraction wide: parent first,
// then current, then whatever is left must still fit the preview column.
void ConfigManager::setMillerFractionsClamped(double parent, double current)
{
    const double minF = kMillerMinFraction;
    parent = qBound(minF, parent, 1.0 - 2 * minF);
    current = qBound(minF, current, 1.0 - minF - parent);
    m_millerParent = parent;
    m_millerCurrent = current;
}

QVariantMap ConfigManager::millerFractions() const
{
    return {{"parent", m_millerParent}, {"current", m_millerCurrent}};
}

void ConfigManager::saveMillerFractions(double parent, double current)
{
    toml::table config;
    if (!readForUpdate(m_configPath, config))
        return;
    setMillerFractionsClamped(parent, current);

    const bool wasWatchingConfig = m_watcher.files().contains(m_configPath);
    if (wasWatchingConfig)
        m_watcher.removePath(m_configPath);

    toml::table miller;
    if (const auto *existing = config["miller_view"].as_table())
        miller = *existing;
    miller.insert_or_assign("parent_fraction", m_millerParent);
    miller.insert_or_assign("current_fraction", m_millerCurrent);
    config.insert_or_assign("miller_view", std::move(miller));

    writeConfigDocument(m_configPath, config);

    if (QFile::exists(m_configPath)) {
        m_configModified = QFileInfo(m_configPath).lastModified();
        m_watcher.addPath(m_configPath);
    }
    emit millerFractionsChanged();
}

QString ConfigManager::documentedConfigTemplate()
{
    return QStringLiteral(R"(# HyprFM configuration — ~/.config/hyprfm/config.toml
#
# Every key below is at its default; delete or comment out anything you do
# not want to override. Changes are picked up live while HyprFM runs.
#
# NOTE: when you change a setting inside HyprFM (Settings panel, column
# drags, bookmarks…) the app rewrites this file and these comments are lost.
# config.toml.sample next to it is regenerated on every start and always
# has the full documented set of keys for the version you are running.

[general]
# Colour theme: a file name from /usr/share/hyprfm/themes or
# ~/.config/hyprfm/themes without ".toml". Unset = follow the system
# light/dark preference (catppuccin-latte / catppuccin-mocha).
# theme = "catppuccin-mocha"

# The pair the Dark Mode switch in Settings flips between. Point them at any
# two themes; a script can also just rewrite "theme" above and HyprFM reloads.
light_theme = "catppuccin-latte"
dark_theme = "catppuccin-mocha"

# Icon theme for file and folder icons (a directory name under
# /usr/share/icons or ~/.icons). Toolbar and sidebar icons are built in.
# Empty follows the desktop's own icon theme.
icon_theme = ""

# Reload icons when the selected local icon theme is updated.
auto_refresh_icons = true

# UI font family. Empty = the desktop's UI font.
font_family = ""

# View for new tabs: "grid" | "detailed" | "miller"
default_view = "grid"

# Split view orientation when opening a folder in split: "vertical" | "horizontal"
split_orientation = "vertical"

show_hidden = false

# Sort hidden files after the others (folders and files each keep their own
# group) instead of letting the leading dot put them first.
hidden_last = false

# Grid zoom sets a column count and the icons grow and shrink with the
# window, instead of keeping their size and fitting as many columns as the
# window allows.
grid_fixed_columns = false

# Right click anywhere on the address bar enters path edit mode with the
# whole path selected, just like Ctrl+L. Left clicks on breadcrumb segments
# still navigate.
right_click_to_edit_path = true

# Open folders with a single click in the grid and details views. Files still
# open on double-click; Ctrl/Shift+click still selects.
single_click_opens_folders = false

# Reopen the tabs of the last session when HyprFM starts. Set to false to start
# at Home (or the folder given on the command line) instead; the window size
# and zoom are still restored.
restore_tabs = true

# Open in Terminal (menu and shortcut) uses the terminal panel at the bottom
# of the window instead of $TERMINAL. The panel itself toggles with F4.
builtin_terminal = false

# Sort order: "name" | "size" | "modified" | "type"
sort_by = "name"
sort_ascending = true

# Remember a different sort per folder (stored in folder_sort.json).
remember_sort_per_folder = true

# Warn at startup when a tool HyprFM uses (gvfs, ffmpeg, bat, pdftoppm…) is missing.
dependency_startup_check = true

[terminal]
# The built-in terminal (F4). Empty font_family: the desktop's monospace
# font (GNOME's monospace-font-name); font_size 0: its size. Ligatures draw "->", "!=", "=>" as one
# symbol in fonts that have them (Fira Code, JetBrains Mono, Maple Mono).
# Its background follows [appearance] transparency, like the file view.
font_family = ""
font_size = 0
ligatures = false
# block, bar or underline. Programs can still change it (vim's insert mode).
cursor_style = "block"
cursor_blink = true
# Lines of history kept above the screen (up to 1000000).
scrollback_lines = 10000

[sidebar]
# "left" | "right"
position = "left"
width = 200
visible = true
# Top of the sidebar: "name" | "logo" | "button" (collapse button only) |
# "none" (no header; the collapse button moves to the toolbar)
header = "name"
# Fold the sidebar away when the window is narrower than this many pixels.
# It stays toggleable by hand, and comes back when the window grows again.
# 0 turns it off; anything else is clamped to 320-2000.
auto_hide_width = 700
# Quick-access entries to hide. Valid names:
# "Home", "Recents", "Trash", "Network", "Pictures", "Downloads"
hidden_quick_access = []

[appearance]
# Corner radii in pixels.
radius_small = 4
radius_medium = 8
radius_large = 12

# Window transparency (needs compositor blur rules to look good).
# transparency_level: 0.0 (fully transparent) .. 1.0 (opaque)
transparency_enabled = true
transparency_level = 1.0

# Animations. Durations in milliseconds; curves are Qt easing names:
# Linear | InCubic | OutCubic | InOutCubic | OutBack | InOutQuad | OutQuad
# | OutExpo | InOutExpo | Bezier
animations_enabled = true
anim_duration_fast = 100
anim_duration = 200
anim_duration_slow = 350
anim_curve_enter = "OutCubic"
anim_curve_exit = "InCubic"
anim_curve_transition = "Bezier"

[window]
# Draw minimize/maximize/close buttons in HyprFM's own title bar.
# Unset = on only when the compositor provides no decorations.
# show_controls = false
# Button order, ":" separates left from right side.
button_layout = ":minimize,maximize,close"

[list_view]
# Columns of the detailed view, in display order. "name" is always present.
# Available: name, size, modified, type, permissions, owner, group, created,
# accessed, extension, mime, git, symlink
# Right-click the header to toggle columns, drag headers to reorder, drag the
# line after a header to resize it. "name" fills the row unless it has a width.
columns = ["name", "size", "modified", "type"]
column_widths = { size = 110, modified = 140, type = 80 }

[miller_view]
# Column widths as fractions of the view; the preview column takes the rest.
# Each column keeps at least 0.12. Drag the lines between columns to change.
parent_fraction = 0.2
current_fraction = 0.5

[bookmarks]
# Sidebar bookmarks. Unset = the XDG user folders that exist on this machine.
# paths = ["~/Documents", "~/Music", "~/Videos", "~/Projects"]
# Custom display names, keyed by an entry of paths. Right-click a bookmark
# and choose "Rename" to set one in-app.
# names = { "~/Projects" = "Work" }

[saved_splits]
# Split bookmarks. Reopen both panes of a split layout with one click.
# Each entry: name, primary_path, secondary_path, orientation ("vertical"|"horizontal").
# Optional position is the zero-based index among all sidebar bookmarks.
# splits = [
#     { name = "Code + Notes", primary_path = "~/Code", secondary_path = "~/Notes", orientation = "vertical" }
# ]

[context_menu]
# Extra entries at the bottom of a file's or folder's right-click menu.
# `command` takes desktop-entry field codes (%f or %u = the item's path) and runs once
# per selected item, from that item's folder. `types` limits where the entry
# shows: "*" (default), "dir", an extension ("png"), or a MIME pattern
# ("image/*", "text/plain"). `shortcut` is optional: a Qt key sequence that runs
# the action on the current selection without opening the menu.
# [[context_menu.actions]]
# name = "Optimize PNG"
# command = "oxipng -o 4 %f"
# types = ["png"]
# [[context_menu.actions]]
# name = "Open in VS Code"
# command = "code %f"
# types = ["dir", "text/*"]
# shortcut = "Ctrl+E"

[shortcuts]
# Override any shortcut with a Qt key sequence. Defaults:
# open              = "Return"
# back              = "Alt+Left"
# forward           = "Alt+Right"
# parent            = "Alt+Up"
# home              = "Alt+Home"
# refresh           = "F5"
# new_tab           = "Ctrl+T"
# new_window        = "Ctrl+Alt+N"
# close_tab         = "Ctrl+W"
# next_tab          = "Ctrl+Tab"
# previous_tab      = "Ctrl+Shift+Tab"
# reopen_tab        = "Ctrl+Shift+T"
# open_in_new_tab   = "Ctrl+Return"
# open_in_split     = "Ctrl+Shift+Return"
# copy              = "Ctrl+C"
# cut               = "Ctrl+X"
# paste             = "Ctrl+V"
# rename            = "F2"
# new_folder        = "Ctrl+Shift+N"
# new_file          = "Ctrl+N"
# trash             = "Delete"
# permanent_delete  = "Shift+Delete"
# toggle_hidden     = "Ctrl+H"
# toggle_transparency = "Ctrl+Shift+B"
# quick_preview     = "Space"
# search            = "Ctrl+F"
# context_menu      = "Shift+F10"
# open_terminal     = "Ctrl+Alt+T"
# properties        = "Alt+Return"
# path_bar          = "Ctrl+L"
# toggle_sidebar    = "F9"
# split_view        = "F3"
# toggle_terminal   = "F4"
# focus_next_pane   = "F6"
# focus_previous_pane = "Shift+F6"
# focus_left_pane   = "Ctrl+Alt+Left"
# focus_right_pane  = "Ctrl+Alt+Right"
# focus_up_pane     = "Ctrl+Alt+Up"
# focus_down_pane   = "Ctrl+Alt+Down"
# toggle_split_orientation = "Ctrl+Shift+O"
# grid_view         = "Ctrl+1"
# miller_view       = "Ctrl+2"
# detailed_view     = "Ctrl+3"
# select_all        = "Ctrl+A"
# undo              = "Ctrl+Z"
# redo              = "Ctrl+Shift+Z"
# settings          = "Ctrl+,"
# edit_config       = "Ctrl+Shift+,"
# keyboard_shortcuts = "Ctrl+?"
)");
}

// First run: give the user the documented file instead of nothing. Every
// run: refresh the .sample so it documents this version's keys even after
// the app has rewritten config.toml without comments.
void ConfigManager::seedDocumentedConfig()
{
    if (m_configPath.isEmpty())
        return;
    QDir().mkpath(QFileInfo(m_configPath).absolutePath());
    const QByteArray text = documentedConfigTemplate().toUtf8();
    if (!QFile::exists(m_configPath)) {
        QSaveFile config(m_configPath);
        if (config.open(QIODevice::WriteOnly)) {
            config.write(text);
            config.commit();
        }
    }
    QSaveFile sample(m_configPath + ".sample");
    if (sample.open(QIODevice::WriteOnly)) {
        sample.write(text);
        sample.commit();
    }
}

QStringList ConfigManager::knownListColumns()
{
    return {"name", "size", "modified", "type", "permissions", "owner", "group",
            "created", "accessed", "extension", "mime", "git", "symlink"};
}

// Drops unknown/duplicate keys, keeps "name" present, fills every width with
// a default and clamps to the minimum the view can render.
void ConfigManager::setListColumnsNormalized(const QStringList &columns, const QVariantMap &widths)
{
    static const QVariantMap defaultWidths {
        {"size", 110}, {"modified", 140}, {"type", 80}, {"permissions", 90},
        {"owner", 90}, {"group", 90}, {"created", 140}, {"accessed", 140},
        {"extension", 70}, {"mime", 160}, {"git", 70}, {"symlink", 180},
    };
    constexpr int kMinWidth = 40;
    constexpr int kMinNameWidth = 120;
    const QStringList known = knownListColumns();

    QStringList normalized;
    for (const QString &c : columns) {
        if (known.contains(c) && !normalized.contains(c))
            normalized.append(c);
    }
    if (!normalized.contains("name"))
        normalized.prepend("name");
    if (normalized.size() == 1)
        normalized = {"name", "size", "modified", "type"};
    m_listColumns = normalized;

    m_listColumnWidths = defaultWidths;
    for (auto it = widths.constBegin(); it != widths.constEnd(); ++it) {
        if (defaultWidths.contains(it.key()))
            m_listColumnWidths[it.key()] = qMax(kMinWidth, it.value().toInt());
        else if (it.key() == "name") // no default: unset means "fill the row"
            m_listColumnWidths[it.key()] = qMax(kMinNameWidth, it.value().toInt());
    }
}

QStringList ConfigManager::listColumns() const { return m_listColumns; }
QVariantMap ConfigManager::listColumnWidths() const { return m_listColumnWidths; }

void ConfigManager::saveListColumns(const QStringList &columns, const QVariantMap &widths)
{
    toml::table config;
    if (!readForUpdate(m_configPath, config))
        return;
    setListColumnsNormalized(columns, widths);

    const bool wasWatchingConfig = m_watcher.files().contains(m_configPath);
    if (wasWatchingConfig)
        m_watcher.removePath(m_configPath);

    toml::array cols;
    for (const QString &c : m_listColumns)
        cols.push_back(c.toStdString());
    toml::table widthTable;
    for (auto it = m_listColumnWidths.constBegin(); it != m_listColumnWidths.constEnd(); ++it)
        widthTable.insert_or_assign(it.key().toStdString(), static_cast<int64_t>(it.value().toInt()));
    toml::table list;
    if (const auto *existing = config["list_view"].as_table())
        list = *existing;
    list.insert_or_assign("columns", std::move(cols));
    list.insert_or_assign("column_widths", std::move(widthTable));
    config.insert_or_assign("list_view", std::move(list));

    writeConfigDocument(m_configPath, config);

    if (QFile::exists(m_configPath)) {
        m_configModified = QFileInfo(m_configPath).lastModified();
        m_watcher.addPath(m_configPath);
    }
    emit listColumnsChanged();
}

QString ConfigManager::theme() const { return m_theme; }
QString ConfigManager::lightTheme() const { return m_lightTheme; }
QString ConfigManager::darkTheme() const { return m_darkTheme; }
QString ConfigManager::iconTheme() const
{
    return m_iconTheme.isEmpty() ? m_iconThemeFallback : m_iconTheme;
}

void ConfigManager::setIconThemeFallback(const QString &theme)
{
    const QString trimmed = theme.trimmed();
    if (m_iconThemeFallback == trimmed)
        return;
    m_iconThemeFallback = trimmed;
    watchIconTheme();
    if (m_iconTheme.isEmpty())
        emit configChanged();
}
void ConfigManager::onDesktopSettingChanged(const QString &ns, const QString &key, const QDBusVariant &value)
{
    if (ns == QLatin1String("org.gnome.desktop.interface") && key == QLatin1String("icon-theme")) {
        const QString theme = value.variant().toString().trimmed();
        setIconThemeFallback(theme.isEmpty() ? QStringLiteral("Adwaita") : theme);
    }
}

QString ConfigManager::fontFamily() const { return m_fontFamily; }
QString ConfigManager::defaultView() const { return m_defaultView; }
QString ConfigManager::splitOrientation() const { return m_splitOrientation; }
bool ConfigManager::showHidden() const { return m_showHidden; }

bool ConfigManager::hiddenLast() const { return m_hiddenLast; }
bool ConfigManager::gridFixedColumns() const { return m_gridFixedColumns; }
bool ConfigManager::rightClickToEditPath() const { return m_rightClickToEditPath; }
bool ConfigManager::singleClickOpensFolders() const { return m_singleClickOpensFolders; }
bool ConfigManager::restoreTabs() const { return m_restoreTabs; }
bool ConfigManager::builtinTerminal() const { return m_builtinTerminal; }
bool ConfigManager::dependencyStartupCheck() const { return m_dependencyStartupCheck; }
QString ConfigManager::sortBy() const { return m_sortBy; }
bool ConfigManager::sortAscending() const { return m_sortAscending; }
bool ConfigManager::rememberSortPerFolder() const { return m_rememberSortPerFolder; }
QString ConfigManager::sidebarPosition() const { return m_sidebarPosition; }
int ConfigManager::sidebarWidth() const { return m_sidebarWidth; }
bool ConfigManager::sidebarVisible() const { return m_sidebarVisible; }
QString ConfigManager::sidebarHeader() const { return m_sidebarHeader; }
int ConfigManager::sidebarAutoHideWidth() const { return m_sidebarAutoHideWidth; }
QStringList ConfigManager::hiddenQuickAccess() const { return m_hiddenQuickAccess; }
QStringList ConfigManager::bookmarks() const { return m_bookmarks; }
QVariantList ConfigManager::savedSplits() const { return m_savedSplits; }
QVariantMap ConfigManager::bookmarkNames() const { return m_bookmarkNames; }
int ConfigManager::radiusSmall() const { return m_radiusSmall; }
int ConfigManager::radiusMedium() const { return m_radiusMedium; }
int ConfigManager::radiusLarge() const { return m_radiusLarge; }
QString ConfigManager::configPath() const { return m_configPath; }

bool ConfigManager::transparencyEnabled() const { return m_transparencyEnabled; }
double ConfigManager::transparencyLevel() const { return m_transparencyLevel; }
bool ConfigManager::animationsEnabled() const { return m_animationsEnabled; }
int ConfigManager::animDurationFast() const { return m_animDurationFast; }
int ConfigManager::animDuration() const { return m_animDuration; }
int ConfigManager::animDurationSlow() const { return m_animDurationSlow; }
QString ConfigManager::animCurveEnter() const { return m_animCurveEnter; }
QString ConfigManager::animCurveExit() const { return m_animCurveExit; }
QString ConfigManager::animCurveTransition() const { return m_animCurveTransition; }
bool ConfigManager::showWindowControls() const { return m_showWindowControls; }

void ConfigManager::setShowWindowControlsDefault(bool value)
{
    m_showWindowControlsRuntimeDefault = value;
    if (!m_showWindowControlsExplicit)
        m_showWindowControls = value;
}

QString ConfigManager::windowButtonLayout() const { return m_windowButtonLayout; }

QVariantMap ConfigManager::shortcutMap() const
{
    QVariantMap shortcuts;
    for (const auto &spec : kShortcutSpecs) {
        const QString action = QString::fromUtf8(spec.action);
        shortcuts.insert(action, m_shortcuts.value(action, s_defaultShortcuts.value(action)));
    }
    return shortcuts;
}

QVariantList ConfigManager::shortcutDefinitions() const
{
    QVariantList definitions;
    definitions.reserve(static_cast<qsizetype>(sizeof(kShortcutSpecs) / sizeof(kShortcutSpecs[0])));

    for (const auto &spec : kShortcutSpecs) {
        const QString action = QString::fromUtf8(spec.action);
        QVariantMap definition;
        definition.insert("action", action);
        definition.insert("label", QString::fromUtf8(spec.label));
        definition.insert("defaultSequence", s_defaultShortcuts.value(action));
        definition.insert("sequence", m_shortcuts.value(action, s_defaultShortcuts.value(action)));
        definitions.append(definition);
    }

    return definitions;
}

QVariantList ConfigManager::customContextActions() const { return m_customContextActions; }

QString ConfigManager::shortcut(const QString &action) const
{
    return m_shortcuts.value(action, s_defaultShortcuts.value(action));
}

// Lets QML key handlers honour a remapped [shortcuts] entry: true when the
// pressed key + modifiers equal the sequence bound to `action`. Keypad Enter
// counts as Return so the default "Return" works from both keys.
bool ConfigManager::keyEventMatches(const QString &action, int key, int modifiers) const
{
    if (key == Qt::Key_Enter)
        key = Qt::Key_Return;
    const auto mods = Qt::KeyboardModifiers(modifiers) & ~(Qt::KeypadModifier | Qt::GroupSwitchModifier);
    const QKeySequence want(shortcut(action));
    return !want.isEmpty() && want == QKeySequence(QKeyCombination(mods, Qt::Key(key)));
}

bool ConfigManager::customActionMatches(int index, const QString &path,
                                        const QString &mimeType, bool isDir) const
{
    if (index < 0 || index >= m_customContextActions.size())
        return false;

    const QVariantMap action = m_customContextActions.at(index).toMap();
    const QStringList types = action.value(QStringLiteral("types"),
                                           QStringList{QStringLiteral("*")}).toStringList();
    if (types.isEmpty())
        return true;

    const QString ext = isDir ? QString() : QFileInfo(path).suffix().toLower();
    for (const QString &raw : types) {
        const QString type = raw.trimmed().toLower();
        if (type == QLatin1String("*"))
            return true;
        if (type == QLatin1String("dir")) {
            if (isDir)
                return true;
            continue;
        }
        if (isDir)
            continue;
        if (type.contains(QLatin1Char('/'))) {
            if (type.endsWith(QLatin1String("/*"))) {
                if (mimeType.startsWith(type.chopped(1), Qt::CaseInsensitive))
                    return true;
            } else if (mimeType.compare(type, Qt::CaseInsensitive) == 0) {
                return true;
            }
            continue;
        }
        const QStringView bare = type.startsWith(QLatin1Char('.')) ? QStringView(type).sliced(1)
                                                                   : QStringView(type);
        if (!ext.isEmpty() && ext == bare)
            return true;
    }
    return false;
}

void ConfigManager::setConfigError(const QString &message)
{
    if (message == m_configError)
        return;
    m_configError = message;
    emit configErrorChanged();
}

// A custom action whose `shortcut` Qt cannot parse, or that collides with
// another action or a built-in binding, never fires — Qt drops an ambiguous
// shortcut instead of picking a winner. Say so instead of letting the key
// silently do nothing.
QString ConfigManager::customActionShortcutProblems() const
{
    QStringList problems;
    QHash<QString, QString> seen;   // normalized sequence -> what claims it

    for (const auto &spec : kShortcutSpecs) {
        const QString action = QString::fromUtf8(spec.action);
        const QKeySequence seq(m_shortcuts.value(action, s_defaultShortcuts.value(action)));
        if (!seq.isEmpty())
            seen.insert(seq.toString(QKeySequence::PortableText),
                        QString::fromUtf8(spec.label));
    }

    for (const QVariant &entry : m_customContextActions) {
        const QVariantMap action = entry.toMap();
        const QString text = action.value(QStringLiteral("shortcut")).toString().trimmed();
        if (text.isEmpty())
            continue;

        const QString name = action.value(QStringLiteral("name")).toString();
        // Qt keeps an unparseable sequence around as Key_unknown rather than
        // rejecting it, and a shortcut on that key can never be pressed.
        const QKeySequence seq(text);
        bool unknown = seq.isEmpty();
        for (int i = 0; i < seq.count() && !unknown; ++i)
            unknown = seq[i].key() == Qt::Key_unknown;
        if (unknown) {
            problems.append(QStringLiteral("\"%1\" on \"%2\" is not a key sequence")
                                .arg(text, name));
            continue;
        }

        const QString normalized = seq.toString(QKeySequence::PortableText);
        const auto claimed = seen.constFind(normalized);
        if (claimed != seen.constEnd()) {
            problems.append(QStringLiteral("\"%1\" on \"%2\" is already used by %3")
                                .arg(normalized, name, *claimed));
            continue;
        }
        seen.insert(normalized, QStringLiteral("\"%1\"").arg(name));
    }

    if (problems.isEmpty())
        return {};
    return QStringLiteral("config.toml: %1 — that shortcut will not fire")
        .arg(problems.join(QStringLiteral("; ")));
}

bool ConfigManager::revokePlugin(const QString &configPath, const QString &id)
{
    toml::table doc;
    if (!readForUpdate(configPath, doc))
        return false;
    auto *approvals = doc["plugins"]["approved"].as_table();
    const bool removed = approvals && approvals->erase(id.toStdString());
    auto *ids = doc["plugins"]["enabled"].as_array();
    if (!ids)
        return !removed || writeConfigDocument(configPath, doc);
    const auto before = ids->size();
    for (auto it = ids->begin(); it != ids->end();) {
        if (it->value<std::string>() == id.toStdString())
            it = ids->erase(it);
        else
            ++it;
    }
    return (!removed && before == ids->size()) || writeConfigDocument(configPath, doc);
}

bool ConfigManager::savePluginPreference(const QString &id, const QString &value, const QString &digest)
{
    toml::table doc;
    if (!readForUpdate(m_configPath, doc))
        return false;
    doc.insert("plugins", toml::table{});
    auto *plugins = doc["plugins"].as_table();
    if (!plugins)
        return false;
    if (id.isEmpty()) {
        if (value != "minimal" && value != "standard" && value != "full")
            return false;
        plugins->insert_or_assign("profile", value.toStdString());
    } else {
        if (value != "auto" && value != "enabled" && value != "disabled")
            return false;
        if (!digest.isEmpty() && value == "enabled") {
            plugins->insert("approved", toml::table{});
            auto *approvals = (*plugins)["approved"].as_table();
            if (!approvals || digest.size() != 64)
                return false;
            approvals->insert_or_assign(id.toStdString(), digest.toStdString());
        } else if (auto *approvals = (*plugins)["approved"].as_table()) {
            approvals->erase(id.toStdString());
        }
        for (const auto *key : {"enabled", "disabled"}) {
            plugins->insert(key, toml::array{});
            auto *ids = (*plugins)[key].as_array();
            if (!ids)
                return false;
            for (auto it = ids->begin(); it != ids->end();) {
                if (!it->is_string())
                    return false;
                if (it->value<std::string>() == id.toStdString())
                    it = ids->erase(it);
                else
                    ++it;
            }
            if (value == key)
                ids->push_back(id.toStdString());
        }
    }
    if (!writeConfigDocument(m_configPath, doc))
        return false;
    m_pluginPreferences = pluginPreferencesFrom(doc);
    emit pluginPreferencesChanged();
    return true;
}

void ConfigManager::saveSettings(const QVariantMap &settings)
{
    toml::table config;
    if (settings.isEmpty() || !readForUpdate(m_configPath, config))
        return;

    const bool wasWatchingConfig = m_watcher.files().contains(m_configPath);
    if (wasWatchingConfig)
        m_watcher.removePath(m_configPath);

    toml::table general;
    if (auto existingGeneral = config["general"].as_table())
        general = *existingGeneral;

    if (settings.contains("theme")) {
        const QString theme = settings.value("theme").toString().trimmed();
        if (!theme.isEmpty()) {
            m_theme = theme;
            general.insert_or_assign("theme", theme.toStdString());
        }
    }

    for (const auto &[key, tomlKey] : {std::pair{"lightTheme", "light_theme"},
                                       std::pair{"darkTheme", "dark_theme"}}) {
        if (!settings.contains(key))
            continue;
        const QString value = settings.value(key).toString().trimmed();
        if (value.isEmpty())
            continue;
        (QLatin1String(key) == QLatin1String("lightTheme") ? m_lightTheme : m_darkTheme) = value;
        general.insert_or_assign(tomlKey, value.toStdString());
    }

    if (settings.contains("autoRefreshIcons")) {
        m_autoRefreshIcons = settings.value("autoRefreshIcons").toBool();
        general.insert_or_assign("auto_refresh_icons", m_autoRefreshIcons);
    }
    if (settings.contains("iconTheme")) {
        const QString iconTheme = settings.value("iconTheme").toString().trimmed();
        if (!iconTheme.isEmpty()) {
            m_iconTheme = iconTheme;
            general.insert_or_assign("icon_theme", iconTheme.toStdString());
        }
    }

    if (settings.contains("fontFamily")) {
        m_fontFamily = settings.value("fontFamily").toString().trimmed();
        general.insert_or_assign("font_family", m_fontFamily.toStdString());
    }

    if (settings.contains("splitOrientation")) {
        const QString orientation = settings.value("splitOrientation").toString();
        if (orientation == QLatin1String("horizontal") || orientation == QLatin1String("vertical")) {
            m_splitOrientation = orientation;
            general.insert_or_assign("split_orientation", orientation.toStdString());
        }
    }

    if (settings.contains("showHidden")) {
        m_showHidden = settings.value("showHidden").toBool();
        general.insert_or_assign("show_hidden", m_showHidden);
    }

    if (settings.contains("hiddenLast")) {
        m_hiddenLast = settings.value("hiddenLast").toBool();
        general.insert_or_assign("hidden_last", m_hiddenLast);
    }

    if (settings.contains("gridFixedColumns")) {
        m_gridFixedColumns = settings.value("gridFixedColumns").toBool();
        general.insert_or_assign("grid_fixed_columns", m_gridFixedColumns);
    }

    if (settings.contains("rightClickToEditPath")) {
        m_rightClickToEditPath = settings.value("rightClickToEditPath").toBool();
        general.insert_or_assign("right_click_to_edit_path", m_rightClickToEditPath);
    }

    if (settings.contains("singleClickOpensFolders")) {
        m_singleClickOpensFolders = settings.value("singleClickOpensFolders").toBool();
        general.insert_or_assign("single_click_opens_folders", m_singleClickOpensFolders);
    }

    if (settings.contains("restoreTabs")) {
        m_restoreTabs = settings.value("restoreTabs").toBool();
        general.insert_or_assign("restore_tabs", m_restoreTabs);
    }

    if (settings.contains("builtinTerminal")) {
        m_builtinTerminal = settings.value("builtinTerminal").toBool();
        general.insert_or_assign("builtin_terminal", m_builtinTerminal);
    }

    if (settings.contains("dependencyStartupCheck")) {
        m_dependencyStartupCheck = settings.value("dependencyStartupCheck").toBool();
        general.insert_or_assign("dependency_startup_check", m_dependencyStartupCheck);
    }

    if (settings.contains("sortBy")) {
        const QString sortBy = settings.value("sortBy").toString().trimmed();
        if (!sortBy.isEmpty()) {
            m_sortBy = sortBy;
            general.insert_or_assign("sort_by", sortBy.toStdString());
        }
    }

    if (settings.contains("sortAscending")) {
        m_sortAscending = settings.value("sortAscending").toBool();
        general.insert_or_assign("sort_ascending", m_sortAscending);
    }

    if (settings.contains("rememberSortPerFolder")) {
        m_rememberSortPerFolder = settings.value("rememberSortPerFolder").toBool();
        general.insert_or_assign("remember_sort_per_folder", m_rememberSortPerFolder);
    }

    if (!general.empty())
        config.insert_or_assign("general", std::move(general));

    toml::table sidebar;
    if (auto existingSidebar = config["sidebar"].as_table())
        sidebar = *existingSidebar;

    if (settings.contains("sidebarVisible")) {
        m_sidebarVisible = settings.value("sidebarVisible").toBool();
        sidebar.insert_or_assign("visible", m_sidebarVisible);
    }

    if (settings.contains("sidebarHeader")) {
        const QString header = settings.value("sidebarHeader").toString();
        if (validSidebarHeader(header)) {
            m_sidebarHeader = header;
            sidebar.insert_or_assign("header", header.toStdString());
            sidebar.erase("show_title");
        }
    }

    if (settings.contains("sidebarAutoHideWidth")) {
        m_sidebarAutoHideWidth = clampedAutoHideWidth(settings.value("sidebarAutoHideWidth").toInt());
        sidebar.insert_or_assign("auto_hide_width", m_sidebarAutoHideWidth);
    }

    if (settings.contains("sidebarWidth")) {
        m_sidebarWidth = qBound(160, settings.value("sidebarWidth").toInt(), 480);
        sidebar.insert_or_assign("width", m_sidebarWidth);
    }

    if (settings.contains("sidebarPosition")) {
        const QString pos = settings.value("sidebarPosition").toString().trimmed();
        if (pos == "left" || pos == "right") {
            m_sidebarPosition = pos;
            sidebar.insert_or_assign("position", pos.toStdString());
        }
    }

    if (settings.contains("hiddenQuickAccess")) {
        m_hiddenQuickAccess = settings.value("hiddenQuickAccess").toStringList();
        m_hiddenQuickAccess.removeDuplicates();
        toml::array hidden;
        for (const QString &name : m_hiddenQuickAccess)
            hidden.push_back(name.toStdString());
        sidebar.insert_or_assign("hidden_quick_access", std::move(hidden));
    }

    if (!sidebar.empty())
        config.insert_or_assign("sidebar", std::move(sidebar));

    const bool updatesAppearance = settings.contains("radiusSmall")
        || settings.contains("radiusMedium")
        || settings.contains("radiusLarge")
        || settings.contains("transparencyEnabled")
        || settings.contains("transparencyLevel")
        || settings.contains("animationsEnabled")
        || settings.contains("animDurationFast")
        || settings.contains("animDuration")
        || settings.contains("animDurationSlow")
        || settings.contains("animCurveEnter")
        || settings.contains("animCurveExit")
        || settings.contains("animCurveTransition");
    if (updatesAppearance) {
        int radiusSmall = settings.contains("radiusSmall")
            ? qMax(0, settings.value("radiusSmall").toInt())
            : m_radiusSmall;
        int radiusMedium = settings.contains("radiusMedium")
            ? qMax(0, settings.value("radiusMedium").toInt())
            : m_radiusMedium;
        int radiusLarge = settings.contains("radiusLarge")
            ? qMax(0, settings.value("radiusLarge").toInt())
            : m_radiusLarge;

        radiusMedium = qMax(radiusMedium, radiusSmall);
        radiusLarge = qMax(radiusLarge, radiusMedium);

        m_radiusSmall = radiusSmall;
        m_radiusMedium = radiusMedium;
        m_radiusLarge = radiusLarge;
        m_transparencyEnabled = settings.contains("transparencyEnabled")
            ? settings.value("transparencyEnabled").toBool()
            : m_transparencyEnabled;
        m_transparencyLevel = settings.contains("transparencyLevel")
            ? qBound(0.0, settings.value("transparencyLevel").toDouble(), 1.0)
            : m_transparencyLevel;
        m_animationsEnabled = settings.contains("animationsEnabled")
            ? settings.value("animationsEnabled").toBool()
            : m_animationsEnabled;

        toml::table appearance;
        if (auto existingAppearance = config["appearance"].as_table())
            appearance = *existingAppearance;

        appearance.insert_or_assign("radius_small", m_radiusSmall);
        appearance.insert_or_assign("radius_medium", m_radiusMedium);
        appearance.insert_or_assign("radius_large", m_radiusLarge);
        appearance.insert_or_assign("transparency_enabled", m_transparencyEnabled);
        appearance.insert_or_assign("transparency_level", m_transparencyLevel);
        appearance.insert_or_assign("animations_enabled", m_animationsEnabled);

        if (settings.contains("animDurationFast"))
            m_animDurationFast = qBound(0, settings.value("animDurationFast").toInt(), 1000);
        if (settings.contains("animDuration"))
            m_animDuration = qBound(0, settings.value("animDuration").toInt(), 2000);
        if (settings.contains("animDurationSlow"))
            m_animDurationSlow = qBound(0, settings.value("animDurationSlow").toInt(), 3000);
        if (settings.contains("animCurveEnter"))
            m_animCurveEnter = settings.value("animCurveEnter").toString().trimmed();
        if (settings.contains("animCurveExit"))
            m_animCurveExit = settings.value("animCurveExit").toString().trimmed();
        if (settings.contains("animCurveTransition"))
            m_animCurveTransition = settings.value("animCurveTransition").toString().trimmed();

        appearance.insert_or_assign("anim_duration_fast", m_animDurationFast);
        appearance.insert_or_assign("anim_duration", m_animDuration);
        appearance.insert_or_assign("anim_duration_slow", m_animDurationSlow);
        appearance.insert_or_assign("anim_curve_enter", m_animCurveEnter.toStdString());
        appearance.insert_or_assign("anim_curve_exit", m_animCurveExit.toStdString());
        appearance.insert_or_assign("anim_curve_transition", m_animCurveTransition.toStdString());
        config.insert_or_assign("appearance", std::move(appearance));
    }

    if (settings.contains("terminalFontFamily") || settings.contains("terminalFontSize")
        || settings.contains("terminalLigatures") || settings.contains("terminalCursorStyle")
        || settings.contains("terminalCursorBlink") || settings.contains("terminalScrollbackLines")) {
        if (settings.contains("terminalFontFamily"))
            m_terminalFontFamily = settings.value("terminalFontFamily").toString().trimmed();
        if (settings.contains("terminalFontSize"))
            m_terminalFontSize = qBound(0.0, settings.value("terminalFontSize").toDouble(), 72.0);
        if (settings.contains("terminalLigatures"))
            m_terminalLigatures = settings.value("terminalLigatures").toBool();
        if (settings.contains("terminalCursorBlink"))
            m_terminalCursorBlink = settings.value("terminalCursorBlink").toBool();
        if (settings.contains("terminalScrollbackLines"))
            m_terminalScrollbackLines = qBound(0, settings.value("terminalScrollbackLines").toInt(), 1000000);
        const QString cursorStyle = settings.value("terminalCursorStyle").toString();
        if (cursorStyle == "block" || cursorStyle == "bar" || cursorStyle == "underline")
            m_terminalCursorStyle = cursorStyle;
        toml::table terminal;
        if (auto existing = config["terminal"].as_table())
            terminal = *existing;
        terminal.insert_or_assign("font_family", m_terminalFontFamily.toStdString());
        terminal.insert_or_assign("font_size", m_terminalFontSize);
        terminal.insert_or_assign("ligatures", m_terminalLigatures);
        terminal.insert_or_assign("cursor_style", m_terminalCursorStyle.toStdString());
        terminal.insert_or_assign("cursor_blink", m_terminalCursorBlink);
        terminal.insert_or_assign("scrollback_lines", int64_t(m_terminalScrollbackLines));
        config.insert_or_assign("terminal", std::move(terminal));
    }

    // Window controls
    const bool updatesWindow = settings.contains("showWindowControls")
        || settings.contains("windowButtonLayout");
    if (updatesWindow) {
        toml::table windowTbl;
        if (auto existingWindow = config["window"].as_table())
            windowTbl = *existingWindow;

        if (settings.contains("showWindowControls")) {
            m_showWindowControls = settings.value("showWindowControls").toBool();
            m_showWindowControlsExplicit = true;
            windowTbl.insert_or_assign("show_controls", m_showWindowControls);
        }

        if (settings.contains("windowButtonLayout")) {
            m_windowButtonLayout = settings.value("windowButtonLayout").toString().trimmed();
            windowTbl.insert_or_assign("button_layout", m_windowButtonLayout.toStdString());
        }

        if (!windowTbl.empty())
            config.insert_or_assign("window", std::move(windowTbl));
    }

    writeConfigDocument(m_configPath, config);

    if (QFile::exists(m_configPath)) {
        // Our own write, not an external edit — keep the stamp in sync so the
        // watcher does not reload what we just saved.
        m_configModified = QFileInfo(m_configPath).lastModified();
        m_watcher.addPath(m_configPath);
    }

    watchIconTheme();
    emit configChanged();
}

static QString folderSortKey(const QString &path)
{
    // Strip only trailing separators on local paths. Keep / and remote URIs intact.
    if (!path.startsWith(QLatin1Char('/')))
        return path;

    qsizetype end = path.size();
    while (end > 1 && path.at(end - 1) == QLatin1Char('/'))
        --end;
    return path.left(end);
}

QString ConfigManager::folderSortStorePath() const
{
    return QFileInfo(m_configPath).dir().filePath(QStringLiteral("folder_sort.json"));
}

void ConfigManager::loadFolderSort()
{
    m_folderSort.clear();

    QFile f(folderSortStorePath());
    if (!f.open(QIODevice::ReadOnly))
        return;

    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    if (!doc.isObject())
        return;

    bool pruned = false;
    const NetworkMounts network;
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString path = folderSortKey(it.key());
        // Older stores can contain both spellings. Prefer the key without a slash.
        if (path != it.key() && obj.contains(path))
            continue;

        // Prune stale local paths that no longer exist. Non-local locations
        // (trash:/, sftp://, …) are kept since they can't be stat'd.
        if (path.startsWith(QLatin1Char('/')) && !network.contains(path) && !QFileInfo::exists(path)) {
            pruned = true;
            continue;
        }
        const QJsonObject entry = it.value().toObject();
        m_folderSort.insert(path, QVariantMap{
            {QStringLiteral("by"), entry.value(QStringLiteral("by")).toString(QStringLiteral("name"))},
            {QStringLiteral("ascending"), entry.value(QStringLiteral("ascending")).toBool(true)},
        });
    }

    if (pruned)
        saveFolderSort();
}

void ConfigManager::saveFolderSort() const
{
    QJsonObject obj;
    for (auto it = m_folderSort.constBegin(); it != m_folderSort.constEnd(); ++it) {
        obj.insert(it.key(), QJsonObject{
            {QStringLiteral("by"), it.value().value(QStringLiteral("by")).toString()},
            {QStringLiteral("ascending"), it.value().value(QStringLiteral("ascending")).toBool()},
        });
    }

    QSaveFile f(folderSortStorePath());
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        f.commit();
    }
}

QString ConfigManager::folderSortBy(const QString &path) const
{
    if (m_rememberSortPerFolder) {
        const auto it = m_folderSort.constFind(folderSortKey(path));
        if (it != m_folderSort.cend())
            return it->value(QStringLiteral("by")).toString();
    }
    return m_sortBy;
}

bool ConfigManager::folderSortAscending(const QString &path) const
{
    if (m_rememberSortPerFolder) {
        const auto it = m_folderSort.constFind(folderSortKey(path));
        if (it != m_folderSort.cend())
            return it->value(QStringLiteral("ascending")).toBool();
    }
    return m_sortAscending;
}

void ConfigManager::setFolderSort(const QString &path, const QString &sortBy,
                                  bool ascending)
{
    if (path.isEmpty())
        return;

    m_folderSort.insert(folderSortKey(path), QVariantMap{
        {QStringLiteral("by"), sortBy},
        {QStringLiteral("ascending"), ascending},
    });
    saveFolderSort();
}

void ConfigManager::saveShortcuts(const QVariantMap &shortcuts)
{
    toml::table config;
    if (!readForUpdate(m_configPath, config))
        return;
    const bool wasWatchingConfig = m_watcher.files().contains(m_configPath);
    if (wasWatchingConfig)
        m_watcher.removePath(m_configPath);

    m_shortcuts = s_defaultShortcuts;

    toml::table shortcutTable;
    if (const auto *existing = config["shortcuts"].as_table())
        shortcutTable = *existing;
    for (const auto &spec : kShortcutSpecs) {
        const QString action = QString::fromUtf8(spec.action);
        shortcutTable.erase(action.toStdString());
        const QString defaultSequence = s_defaultShortcuts.value(action);
        const QString sequence = shortcuts.value(action, defaultSequence).toString().trimmed();

        if (sequence.isEmpty())
            continue;

        m_shortcuts[action] = sequence;
        if (sequence != defaultSequence)
            shortcutTable.insert_or_assign(action.toStdString(), sequence.toStdString());
    }

    config.insert_or_assign("shortcuts", std::move(shortcutTable));

    writeConfigDocument(m_configPath, config);

    if (QFile::exists(m_configPath)) {
        // Our own write, not an external edit — keep the stamp in sync so the
        // watcher does not reload what we just saved.
        m_configModified = QFileInfo(m_configPath).lastModified();
        m_watcher.addPath(m_configPath);
    }

    emit configChanged();
}

void ConfigManager::saveBookmarks(const QStringList &paths, const QVariantMap &names,
                                  const QVariantList &splits)
{
    m_bookmarks = paths;
    m_bookmarkNames = names;
    m_savedSplits = splits;
    emit savedSplitsChanged();

    const bool wasWatchingConfig = m_watcher.files().contains(m_configPath);
    if (wasWatchingConfig)
        m_watcher.removePath(m_configPath);

    // Read existing config or create new. One that does not parse is left
    // alone: writing would replace the user's whole file with these tables.
    toml::table config;
    if (QFile::exists(m_configPath)) {
        try {
            config = toml::parse_file(m_configPath.toStdString());
        } catch (...) {
            qWarning("config.toml does not parse; bookmarks not saved");
            if (wasWatchingConfig)
                m_watcher.addPath(m_configPath);
            return;
        }
    }

    toml::array pathArray;
    for (const auto &p : m_bookmarks)
        pathArray.push_back(p.toStdString());
    toml::table bookmarksTable{{"paths", std::move(pathArray)}};
    if (!m_bookmarkNames.isEmpty()) {
        toml::table nameTable;
        for (auto it = m_bookmarkNames.cbegin(); it != m_bookmarkNames.cend(); ++it)
            nameTable.insert_or_assign(it.key().toStdString(), it.value().toString().toStdString());
        bookmarksTable.insert_or_assign("names", std::move(nameTable));
    }
    config.insert_or_assign("bookmarks", std::move(bookmarksTable));

    toml::array splitArray;
    for (const auto &splitVar : m_savedSplits) {
        const QVariantMap split = splitVar.toMap();
        toml::table entry;
        if (const auto name = split.value("name").toString(); !name.isEmpty())
            entry.insert_or_assign("name", name.toStdString());
        if (const auto primary = split.value("primaryPath").toString(); !primary.isEmpty())
            entry.insert_or_assign("primary_path", primary.toStdString());
        if (const auto secondary = split.value("secondaryPath").toString(); !secondary.isEmpty())
            entry.insert_or_assign("secondary_path", secondary.toStdString());
        if (const auto orientation = split.value("orientation").toString(); !orientation.isEmpty())
            entry.insert_or_assign("orientation", orientation.toStdString());
        if (split.contains("position"))
            entry.insert_or_assign("position", split.value("position").toInt());
        splitArray.push_back(std::move(entry));
    }
    config.insert_or_assign("saved_splits", toml::table{{"splits", std::move(splitArray)}});

    writeConfigDocument(m_configPath, config);

    if (QFile::exists(m_configPath)) {
        // Our own write, not an external edit — keep the stamp in sync so the
        // watcher does not reload what we just saved.
        m_configModified = QFileInfo(m_configPath).lastModified();
        m_watcher.addPath(m_configPath);
    }
}

void ConfigManager::saveSidebarWidth(int width)
{
    saveSettings(QVariantMap{{"sidebarWidth", width}});
}
