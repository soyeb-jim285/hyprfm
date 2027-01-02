#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlComponent>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QDir>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QSurfaceFormat>
#include <QFont>
#include <QFontMetrics>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTimer>
#include <QFontDatabase>
#include <QDBusArgument>
#include <QDBusMessage>
#include <QDBusInterface>
#include <QDBusReply>
#include <QStyleHints>
#include <QFileInfo>
#include "services/networkmounts.h"
#include <QLocalServer>
#include <QLocalSocket>
#include <unistd.h>
#ifdef HYPRFM_HAS_KWINDOWSYSTEM
#include <KWindowEffects>
#include <KWindowSystem>
#endif

#include "services/configmanager.h"
#include "services/desktopcolorscheme.h"
#include "services/filepicker.h"
#include "services/filemanagerservice.h"
#include "services/themeloader.h"
#include "services/fileoperations.h"
#include "services/clipboardmanager.h"
#include "services/draghelper.h"
#include "models/filesystemmodel.h"
#include "models/tablistmodel.h"
#include "models/bookmarkmodel.h"
#include "models/devicemodel.h"
#include "models/recentfilesmodel.h"
#include "models/searchresultsmodel.h"
#include "models/searchproxymodel.h"
#include "services/searchservice.h"
#include "services/undomanager.h"
#include "services/previewservice.h"
#include "services/metadataextractor.h"
#include "services/diskusageservice.h"
#include "services/remoteaccessservice.h"
#include "services/rcloneservice.h"
#include "services/runtimefeaturesservice.h"
#include "services/dependencychecker.h"
#include "plugins/pluginregistry.h"
#include "plugins/community.h"
#include "plugins/formatter.h"
#ifdef HYPRFM_GIT
#include "gitstatusservice.h"
#endif
#include "services/sessionstate.h"
#include "providers/thumbnailprovider.h"
#include "providers/iconprovider.h"
#include "providers/pdfpreviewprovider.h"
#ifdef HYPRFM_TERMINAL
#include "terminalview.h"
#endif
#include <QIcon>
#include <QEvent>
#include <functional>
#include <QUrl>
#include <dlfcn.h>
#include <thread>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <signal.h>
#include <QCryptographicHash>
#include <QThreadPool>
#include <QProcess>
#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(QuillPlugin)

namespace {

// Renderer choice: Vulkan when the machine has a hardware Vulkan device,
// OpenGL otherwise. On Mesa the OpenGL driver maps libLLVM for its shader
// compiler while RADV/ANV do not: ~47 MB less PSS and a slightly faster
// first frame on a Radeon iGPU. QSG_RHI_BACKEND / QT_QUICK_BACKEND still win.
//
// Qt has no fallback of its own -- a window asked for Vulkan on a machine
// without it never appears -- so it has to be probed, and the probe costs
// ~50 ms (it loads every installed Vulkan driver, which Qt then does again).
// So it never runs on the startup path: the answer is cached in
// ~/.cache/hyprfm/renderer, keyed on the installed Vulkan driver manifests,
// and a launch without a valid answer uses OpenGL and probes on a worker
// thread after its first frame. Each Vulkan launch leaves a per-pid marker
// until it paints; a marker whose process is gone means Vulkan launched and
// never drew, and every later launch stays on OpenGL until the drivers change.

// The loader is reached through dlopen with hand-declared structs rather than
// <vulkan/vulkan.h>, so building HyprFM needs neither the Vulkan headers nor
// libvulkan; the Vulkan ABI is frozen. A CPU-only device (lavapipe) does not
// count: OpenGL on the real GPU beats Vulkan on the CPU.
bool hasHardwareVulkanDevice()
{
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return false;

    struct AppInfo { int sType; const void *next; const char *app; uint32_t appVer;
                     const char *engine; uint32_t engineVer; uint32_t apiVersion; };
    struct CreateInfo { int sType; const void *next; uint32_t flags; const AppInfo *app;
                        uint32_t layers; const char *const *layerNames;
                        uint32_t exts; const char *const *extNames; };
    using Instance = void *;
    using Device = void *;
    using GetProc = void *(*)(Instance, const char *);
    using Create = int (*)(const CreateInfo *, const void *, Instance *);
    using Destroy = void (*)(Instance, const void *);
    using Enumerate = int (*)(Instance, uint32_t *, Device *);
    using GetProps = void (*)(Device, void *);

    bool found = false;
    auto getProc = reinterpret_cast<GetProc>(dlsym(lib, "vkGetInstanceProcAddr"));
    auto create = getProc ? reinterpret_cast<Create>(getProc(nullptr, "vkCreateInstance")) : nullptr;
    const AppInfo app{0 /* APPLICATION_INFO */, nullptr, "hyprfm", 0, nullptr, 0,
                      (1u << 22) | (1u << 12) /* 1.1 */};
    const CreateInfo info{1 /* INSTANCE_CREATE_INFO */, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    Instance instance = nullptr;
    if (create && create(&info, nullptr, &instance) == 0) {
        auto destroy = reinterpret_cast<Destroy>(getProc(instance, "vkDestroyInstance"));
        auto enumerate = reinterpret_cast<Enumerate>(getProc(instance, "vkEnumeratePhysicalDevices"));
        auto props = reinterpret_cast<GetProps>(getProc(instance, "vkGetPhysicalDeviceProperties"));
        uint32_t count = 0;
        if (enumerate && props && enumerate(instance, &count, nullptr) == 0 && count > 0) {
            QList<Device> devices(count);
            enumerate(instance, &count, devices.data());
            for (Device device : std::as_const(devices)) {
                // VkPhysicalDeviceProperties is ~830 bytes; deviceType is the
                // fifth uint32 (after apiVersion, driverVersion, vendorID,
                // deviceID). 4 = VK_PHYSICAL_DEVICE_TYPE_CPU.
                alignas(8) unsigned char buffer[2048] = {};
                props(device, buffer);
                uint32_t deviceType = 0;
                memcpy(&deviceType, buffer + 16, sizeof deviceType);
                if (deviceType != 4) {
                    found = true;
                    break;
                }
            }
        }
        if (destroy)
            destroy(instance, nullptr);
    }
    dlclose(lib);
    return found;
}

// The driver manifests in every place the Vulkan loader looks for them.
QFileInfoList vulkanDriverManifests()
{
    const auto dirsFrom = [](const char *var, const QString &fallback) {
        const QString value = qEnvironmentVariable(var);
        return (value.isEmpty() ? fallback : value).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    };
    QStringList roots = dirsFrom("XDG_CONFIG_DIRS", QStringLiteral("/etc/xdg"));
    roots << QStringLiteral("/etc");
    roots << dirsFrom("XDG_DATA_HOME", QDir::homePath() + QStringLiteral("/.local/share"));
    roots << dirsFrom("XDG_DATA_DIRS", QStringLiteral("/usr/local/share:/usr/share"));
    QFileInfoList manifests;
    for (const QString &root : std::as_const(roots))
        manifests += QDir(root + QStringLiteral("/vulkan/icd.d")).entryInfoList(QDir::Files, QDir::Name);
    return manifests;
}

// Variables through which the user already chose the Vulkan drivers.
constexpr const char *kVulkanDriverVars[] = {
    "VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LOADER_DRIVERS_SELECT"};

// Each manifest with its mtime: installing, removing or upgrading a driver
// changes it.
QByteArray vulkanDriverFingerprint()
{
    QByteArray data;
    for (const char *var : kVulkanDriverVars)
        data += qgetenv(var) + '|';
    for (const QFileInfo &manifest : vulkanDriverManifests())
        data += manifest.absoluteFilePath().toUtf8() + ':'
            + QByteArray::number(manifest.lastModified().toMSecsSinceEpoch()) + '|';
    return QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex();
}

// The Vulkan loader opens every installed driver when an instance is
// created, whether or not it has hardware to drive: with the NVIDIA driver
// installed beside RADV and no NVIDIA card active, instance creation took
// 46 ms against 19 ms for RADV alone. When exactly one manifest drives real
// hardware, launches name it in VK_DRIVER_FILES. Each manifest is tried in a
// child process (hyprfm --vulkan-probe with only that driver visible), so
// this process never changes its environment while threads are running.
QString soleHardwareVulkanDriver()
{
    for (const char *var : kVulkanDriverVars)
        if (!qEnvironmentVariableIsEmpty(var))
            return {};
    QString sole;
    for (const QFileInfo &manifest : vulkanDriverManifests()) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("VK_DRIVER_FILES"), manifest.absoluteFilePath());
        QProcess probe;
        probe.setProcessEnvironment(env);
        probe.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--vulkan-probe")});
        if (!probe.waitForFinished(5000)) {
            probe.kill();
            probe.waitForFinished();
            return {};
        }
        if (probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
            continue;
        if (!sole.isEmpty())
            return {}; // several drivers with hardware: leave the choice to the loader
        sole = manifest.absoluteFilePath();
    }
    return sole;
}

// A GPU driver (Mesa, NVIDIA's DRM module, virtio-gpu) exposes a render node.
// Without one there is no hardware to render with: Qt's OpenGL path would
// fall to llvmpipe, Mesa's software rasteriser, which measured 332 ms to the
// window, 320 MB PSS and 2.0 s of CPU at startup, against 194 ms, 73 MB and
// 0.3 s for Qt Quick's own software renderer. HyprFM uses no shader effects,
// so it renders the same.
bool hasGpuRenderNode()
{
    return !QDir(QStringLiteral("/dev/dri"))
                .entryList({QStringLiteral("renderD*")}, QDir::System)
                .isEmpty();
}

class RendererChoice
{
public:
    RendererChoice()
        : m_dir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
                + QStringLiteral("/hyprfm"))
    {
        if (!qEnvironmentVariableIsEmpty("QSG_RHI_BACKEND")
            || !qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND"))
            return;
        if (!hasGpuRenderNode()) {
            QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
            return;
        }
#if QT_CONFIG(vulkan)
        m_fingerprint = vulkanDriverFingerprint();
        if (previousVulkanLaunchNeverPainted()) {
            store(false);
            return;
        }

        // "<fingerprint> vulkan|opengl [driver manifest]"
        QFile cache(m_dir + QStringLiteral("/renderer"));
        const QList<QByteArray> fields = cache.open(QIODevice::ReadOnly)
            ? cache.readAll().trimmed().split(' ') : QList<QByteArray>();
        if (fields.size() < 2 || fields.first() != m_fingerprint) {
            m_probeAfterFirstFrame = true;
            return;
        }
        if (fields.at(1) != "vulkan")
            return;
        // The cache is shared by every HyprFM build on the machine: a Nix or
        // Flatpak copy brings its own Vulkan loader, while an AppImage on a
        // host without libvulkan would ask Qt for Vulkan and crash. Left open:
        // Qt loads the same library next.
        if (!dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL))
            return;

        QDir().mkpath(m_dir);
        QFile marker(markerPath(QCoreApplication::applicationPid()));
        if (!marker.open(QIODevice::WriteOnly))
            return; // without the safety net, stay on OpenGL
        marker.close();
        m_vulkan = true;
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
        // Safe here: the renderer is chosen before QGuiApplication exists,
        // while this is the only thread. Taken back after the first frame so
        // that nothing launched from the file manager inherits it.
        if (fields.size() == 3 && QFileInfo::exists(QString::fromUtf8(fields.at(2)))) {
            qputenv("VK_DRIVER_FILES", fields.at(2));
            m_pinnedDriver = true;
        }
#endif
    }

    // Only a launch that dies (a driver crash) or never paints and gets
    // killed should count against Vulkan. Anything that returns from main
    // without a frame -- a QML load error, say -- is not Vulkan's fault.
    ~RendererChoice()
    {
        if (m_vulkan)
            QFile::remove(markerPath(QCoreApplication::applicationPid()));
    }

    void firstFramePainted()
    {
        if (m_vulkan)
            QFile::remove(markerPath(QCoreApplication::applicationPid()));
        if (m_pinnedDriver) {
            // The instance exists by now, and later windows share it.
            qunsetenv("VK_DRIVER_FILES");
            m_pinnedDriver = false;
        }
        if (m_probeAfterFirstFrame) {
            m_probeAfterFirstFrame = false;
            QThreadPool::globalInstance()->start([dir = m_dir, fingerprint = m_fingerprint] {
                const bool vulkan = hasHardwareVulkanDevice();
                store(dir, fingerprint, vulkan, vulkan ? soleHardwareVulkanDriver() : QString());
            });
        }
    }

private:
    QString markerPath(qint64 pid) const
    {
        return m_dir + QStringLiteral("/renderer.pending.") + QString::number(pid);
    }

    // A marker left by a process that no longer exists: that launch asked for
    // Vulkan and died before its first frame.
    bool previousVulkanLaunchNeverPainted() const
    {
        bool failed = false;
        const QStringList markers = QDir(m_dir).entryList({QStringLiteral("renderer.pending.*")},
                                                          QDir::Files);
        for (const QString &name : markers) {
            const pid_t pid = name.section(QLatin1Char('.'), -1).toInt();
            if (pid > 0 && kill(pid, 0) == 0)
                continue; // still starting up
            QFile::remove(m_dir + QLatin1Char('/') + name);
            failed = true;
        }
        return failed;
    }

    void store(bool vulkan) const { store(m_dir, m_fingerprint, vulkan, {}); }

    static void store(const QString &dir, const QByteArray &fingerprint, bool vulkan,
                      const QString &driver)
    {
        QDir().mkpath(dir);
        QSaveFile file(dir + QStringLiteral("/renderer"));
        if (!file.open(QIODevice::WriteOnly))
            return;
        QByteArray line = fingerprint + (vulkan ? " vulkan" : " opengl");
        if (!driver.isEmpty() && !driver.contains(QLatin1Char(' ')))
            line += ' ' + driver.toUtf8();
        file.write(line + '\n');
        file.commit();
    }

    QString m_dir;
    QByteArray m_fingerprint;
    bool m_vulkan = false;
    bool m_pinnedDriver = false;
    bool m_probeAfterFirstFrame = false;
};

// What one main window owns. Everything the windows share (config, file
// operations, clipboard, devices, ...) lives on the engine's root context.
struct AppWindow : public QObject
{
    using QObject::QObject;
    // The window goes first: children are deleted in creation order, so the
    // models made before it would vanish under its live bindings ("Cannot
    // read property 'activeTab' of null" on every close).
    ~AppWindow() override { delete window; }
    TabListModel *tabModel = nullptr;
    SessionState *sessionState = nullptr;
    QQuickWindow *window = nullptr;
};

// Printed by --help. Qt's QCommandLineParser would need a constructed
// QCoreApplication, and both --help and --version have to answer before the
// Wayland check below — `hyprfm --help` over SSH should still work.
void printUsage()
{
    printf(
        "HyprFM %s — a Qt6/QML file manager for Wayland\n"
        "\n"
        "Usage:\n"
        "  hyprfm [options] [path [second-folder]]\n"
        "\n"
        "With no path, launching HyprFM while it is already running opens\n"
        "another window. With a path, the running window gains a tab instead,\n"
        "unless --new-window is given. Two folders open in a split view.\n"
        "\n"
        "Options:\n"
        "  -n, --new-window   Open a separate window even when a path is given.\n"
        "  --file-picker FILE Open the portal file chooser from a JSON request.\n"
        "  --list-plugins     Print the plugin startup plan as JSON and exit.\n"
        "  --install-plugin FILE   Install a local data-only manifest.\n"
        "  --update-plugin FILE    Replace a manifest and retain the previous version.\n"
        "  --rollback-plugin ID    Restore the previous manifest.\n"
        "  --remove-plugin ID      Remove a local community plugin.\n"
        "  --safe-mode        Start a separate window without optional plugins.\n"
        "  -h, --help         Show this help and exit.\n"
        "  -v, --version      Show the version and exit.\n"
        "\n"
        "Environment:\n"
        "  HYPRFM_TIMING=1    Print startup timings to stderr.\n"
        "  HYPRFM_MSAA=2|4    Enable full-window multisampling (costly).\n"
        "\n"
        "Qt options such as -style are accepted and passed through.\n",
        HYPRFM_VERSION);
}

// What the desktop itself is set to, read the way every Wayland toolkit reads
// it: the XDG portal's Settings interface. Used only for what the user has not
// configured - an absent portal simply leaves the built-in defaults in place.
struct DesktopSettings
{
    QString iconTheme;
    QString fontFamily;
    qreal fontPointSize = 0;
    QString monospaceFamily;
    qreal monospacePointSize = 0;
    QString fontHinting;   // none / slight / medium / full, as the desktop sets it
};

DesktopSettings readDesktopSettings()
{
    DesktopSettings settings;
    if (!QDBusConnection::sessionBus().isConnected())
        return settings;

    QDBusInterface portal(QStringLiteral("org.freedesktop.portal.Desktop"),
                          QStringLiteral("/org/freedesktop/portal/desktop"),
                          QStringLiteral("org.freedesktop.portal.Settings"),
                          QDBusConnection::sessionBus());
    if (!portal.isValid())
        return settings;
    // A desktop that is slow to answer must not hold up the window.
    portal.setTimeout(200);

    const QString ns = QStringLiteral("org.gnome.desktop.interface");

    // One ReadAll instead of a round trip per key: each call is ~1.5 ms and
    // this sits on the way to the first frame.
    QVariantMap values;
    QDBusMessage all = portal.call(QStringLiteral("ReadAll"), QStringList{ns});
    if (all.type() == QDBusMessage::ReplyMessage && !all.arguments().isEmpty()) {
        const QDBusArgument arg = all.arguments().constFirst().value<QDBusArgument>();
        QMap<QString, QVariantMap> namespaces;
        arg >> namespaces;
        values = namespaces.value(ns);
    }

    const auto readKey = [&](const QString &key) -> QString {
        const auto it = values.constFind(key);
        if (it != values.constEnd()) {
            const QVariant value = it.value();
            return value.canConvert<QDBusVariant>() ? value.value<QDBusVariant>().variant().toString()
                                                    : value.toString();
        }
        // Portals without ReadAll (or namespaces they do not carry).
        QDBusReply<QDBusVariant> one = portal.call(QStringLiteral("ReadOne"), ns, key);
        if (one.isValid())
            return one.value().variant().toString();
        return {};
    };

    settings.iconTheme = readKey(QStringLiteral("icon-theme")).trimmed();
    settings.fontHinting = readKey(QStringLiteral("font-hinting")).trimmed();

    // Font names are Pango's format: family, optional style words, then the
    // size ("Adwaita Sans 11", "Cantarell Bold 12").
    const auto readFont = [&](const QString &key, QString &family, qreal &pointSize) {
        const QString fontName = readKey(key).trimmed();
        if (fontName.isEmpty())
            return;
        const qsizetype lastSpace = fontName.lastIndexOf(QLatin1Char(' '));
        bool isNumber = false;
        const qreal size = lastSpace > 0 ? fontName.mid(lastSpace + 1).toDouble(&isNumber) : 0;
        if (isNumber && size > 0) {
            family = fontName.left(lastSpace).trimmed();
            pointSize = size;
        } else {
            family = fontName;
        }
    };
    readFont(QStringLiteral("font-name"), settings.fontFamily, settings.fontPointSize);
    readFont(QStringLiteral("monospace-font-name"), settings.monospaceFamily, settings.monospacePointSize);
    return settings;
}

// The platform theme publishes its own UI font once the QPA plugin has
// settled, which happens *after* the first window is created and silently
// overwrites the font set at startup. Anything built before that keeps the
// configured family while everything created later (view delegates, recycled
// rows) gets the platform one, so the window ends up in two fonts. Re-apply
// ours whenever the platform pushes a replacement.
class UiFontGuard : public QObject
{
public:
    UiFontGuard(QGuiApplication *app, std::function<QFont()> desiredFont)
        : QObject(app)
        , m_app(app)
        , m_desiredFont(std::move(desiredFont))
    {
        m_app->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event->type() == QEvent::ApplicationFontChange && !m_applying) {
            const QFont wanted = m_desiredFont();
            const QFont current = m_app->font();
            if (current.family() != wanted.family()
                || !qFuzzyCompare(current.pointSizeF(), wanted.pointSizeF())) {
                m_applying = true;
                m_app->setFont(wanted);
                m_applying = false;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QGuiApplication *m_app;
    std::function<QFont()> m_desiredFont;
    bool m_applying = false;
};

const char kExampleTheme[] = R"(# HyprFM theme sample.
#
# Copy this file to "mytheme.toml" in this directory, edit the colours, then put
#     [general]
#     theme = "mytheme"
# in ~/.config/hyprfm/config.toml, or pick it in Settings. Every *.toml here is
# listed there, and a file here shadows the bundled theme of the same name.
#
# Any key you leave out keeps its built-in default.

[colors]
base    = "#1e1e2e"  # file view background
mantle  = "#181825"  # toolbar, dialogs, breadcrumb
crust   = "#11111b"  # deepest layer: title bar, sidebar
surface = "#313244"  # cards, inputs, hovered rows
overlay = "#45475a"  # borders, separators, inactive marks
text    = "#cdd6f4"  # primary text
subtext = "#bac2de"  # secondary text
muted   = "#6c7086"  # icons, disabled text
accent  = "#89b4fa"  # selection, focus ring, links
success = "#a6e3a1"  # completed operations
warning = "#f9e2af"  # warnings
error   = "#f38ba8"  # errors, destructive actions

# ANSI colours 0-15 of the built-in terminal: black, red, green, yellow, blue,
# magenta, cyan, white, then the bright versions. All 16 or none; without
# them the terminal uses its default palette.
[terminal]
palette = [
    "#45475a", "#f38ba8", "#a6e3a1", "#f9e2af", "#89b4fa", "#f5c2e7", "#94e2d5", "#a6adc8",
    "#585b70", "#f37799", "#89d88b", "#ebd391", "#74a8fc", "#f2aede", "#6bd7ca", "#bac2de",
]
)";

} // namespace


static QString configDirectory()
{
    // Flatpak installs historically use the host config.
    return (QFile::exists(QStringLiteral("/.flatpak-info"))
            ? QDir::homePath() + QStringLiteral("/.config")
            : QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        + QStringLiteral("/hyprfm");
}

int main(int argc, char *argv[])
{
    bool safeMode = false;
    if (argc == 2 && QLatin1StringView(argv[1]) == "--formatter-worker") {
        QCoreApplication core(argc, argv);
        return Formatter::worker();
    }
    bool listPlugins = false;
    if (argc >= 2) {
        const QString op = QString::fromLocal8Bit(argv[1]);
        if (op == "--install-plugin" || op == "--remove-plugin" ||
            op == "--update-plugin" || op == "--rollback-plugin") {
            if (argc != 3) {
                fprintf(stderr, "Expected one manifest path or plugin ID\n");
                return 2;
            }
            const QString argument = QString::fromLocal8Bit(argv[2]);
            QCoreApplication core(argc, argv);
            const auto error = Community::manage(configDirectory(), op, argument, ConfigManager::revokePlugin);
            if (!error.isEmpty()) {
                fprintf(stderr, "%s\n", qPrintable(error));
                return 1;
            }
            puts("Catalog saved. Review Settings > Plugins and restart HyprFM.");
            return 0;
        }
    }
    for (int i = 1; i < argc; ++i) {
        const QLatin1StringView a(argv[i]);
        if (a == "--safe-mode") safeMode = true;
        if (a == "--list-plugins") listPlugins = true;
        if (a == "-h" || a == "--help") {
            printUsage();
            return 0;
        }
        if (a == "-v" || a == "--version") {
            printf("hyprfm %s\n", HYPRFM_VERSION);
            return 0;
        }
        // Internal: run by soleHardwareVulkanDriver() with one driver visible.
        if (a == "--vulkan-probe")
            return hasHardwareVulkanDevice() ? 0 : 1;
    }

    if (listPlugins) {
        QCoreApplication core(argc, argv);
        const auto registry = PluginRegistry::fromConfig(configDirectory() + "/config.toml", safeMode);
        printf("%s", QJsonDocument(registry.report()).toJson().constData());
        return 0;
    }

    // Suppress noisy warnings:
    //   - qt.qpa.services: harmless portal registration warning on non-sandboxed apps
    //   - qt.svg: Qt's SVG parser complains about unsupported filter elements
    //     (feTurbulence, feColorMatrix, etc.) on every draw when such SVGs
    //     are previewed/thumbnailed, even though the file still renders.
    QLoggingCategory::setFilterRules(
        "qt.qpa.services.warning=false\n"
        "qt.svg.warning=false");

    // Keep the default path fast. Full-window MSAA is expensive on many
    // Wayland/compositor stacks; opt in with HYPRFM_MSAA=2/4 if wanted.
    QSurfaceFormat fmt;
    fmt.setSamples(qMax(0, qEnvironmentVariableIntValue("HYPRFM_MSAA")));
    QSurfaceFormat::setDefaultFormat(fmt);

    // HyprFM runs on Wayland and, through Qt's X11 backend, on X11. With no
    // display at all Qt would abort with a cryptic "could not connect to
    // display" (or "Failed to create wl_display"), so say what is missing.
    // An explicit QT_QPA_PLATFORM (offscreen in tests and the AppImage smoke
    // test, or a user's choice) is left for Qt to judge.
    if (qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") && qEnvironmentVariableIsEmpty("DISPLAY")
        && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        fprintf(stderr,
                "\n"
                "HyprFM: no display found: neither $WAYLAND_DISPLAY nor $DISPLAY is set.\n"
                "\n"
                "Start HyprFM from a graphical session (Wayland or X11).\n"
                "If running via Flatpak, grant display access:\n"
                "  flatpak override --user --socket=wayland --socket=fallback-x11 io.github.soyeb_jim285.HyprFM\n"
                "\n");
        return 1;
    }

    // Extract an optional path argument. We skip flag-style args so Qt's
    // own options (e.g. `-style`, `-qmljsdebugger`) don't get mistaken
    // for a path. Relative paths are resolved against the caller's cwd
    // before the single-instance handoff, so the receiving process sees
    // an absolute path regardless of where the launcher invoked us from.
    //
    // `--new-window` (`-n`) forces a standalone window even when a path is
    // given, i.e. it opts out of the tab handoff described below.
    QString initialOpenPath;
    QString initialSecondaryPath;
    bool newWindow = false;
    QString pickerRequestPath;
    QJsonObject pickerRequest;
    for (int i = 1; i < argc; ++i) {
        QString a = QString::fromLocal8Bit(argv[i]);
        if (a == QLatin1String("--new-window") || a == QLatin1String("-n")) {
            newWindow = true;
            continue;
        }
        if (a == QLatin1String("--file-picker")) {
            if (++i >= argc) { fprintf(stderr, "--file-picker requires a request file\n"); return 2; }
            pickerRequestPath = QString::fromLocal8Bit(argv[i]);
            QFile requestFile(pickerRequestPath);
            QJsonParseError error;
            if (!requestFile.open(QIODevice::ReadOnly)) return 2;
            const auto doc = QJsonDocument::fromJson(requestFile.readAll(), &error);
            if (error.error != QJsonParseError::NoError || !doc.isObject()) return 2;
            pickerRequest = doc.object();
            continue;
        }
        if (a.startsWith('-')) continue;
        if (initialOpenPath.isEmpty())
            initialOpenPath = a;
        else if (initialSecondaryPath.isEmpty())
            initialSecondaryPath = a;
    }
    // A split needs two folders. Anything else in the second slot (another
    // file from the desktop's %F, the value of `-style fusion`, a typo) keeps
    // the plain one-path launch.
    // ponytail: a real folder named like a Qt option value still matches.
    const NetworkMounts mounts;
    const auto isSplitLocation = [&mounts](const QString &path) {
        return path.contains(QLatin1String("://")) || mounts.contains(path) || QFileInfo(path).isDir();
    };
    if (!isSplitLocation(initialOpenPath) || !isSplitLocation(initialSecondaryPath))
        initialSecondaryPath.clear();
    if (!initialOpenPath.isEmpty() && !mounts.contains(initialOpenPath)) {
        QFileInfo fi(initialOpenPath);
        if (fi.exists())
            initialOpenPath = fi.absoluteFilePath();
    }
    if (!initialSecondaryPath.isEmpty() && !mounts.contains(initialSecondaryPath)) {
        QFileInfo fi(initialSecondaryPath);
        if (fi.exists())
            initialSecondaryPath = fi.absoluteFilePath();
    }

    // Before QGuiApplication: it may set VK_DRIVER_FILES, which is only safe
    // while this is the only thread.
    RendererChoice renderer;

    QGuiApplication app(argc, argv);
    app.setApplicationName("HyprFM");
    app.setApplicationVersion(QStringLiteral(HYPRFM_VERSION));
    app.setOrganizationName("hyprfm");
    app.setDesktopFileName("hyprfm");

    // Startup timing: opt-in via HYPRFM_TIMING=1 so normal runs stay quiet.
    // Prints milliseconds from QGuiApplication construction at each phase.
    const bool timingEnabled = qEnvironmentVariableIntValue("HYPRFM_TIMING") != 0;
    QElapsedTimer startupTimer;
    startupTimer.start();
    auto mark = [&](const char *label) {
        if (timingEnabled)
            qDebug().nospace() << "[startup] " << qSetFieldWidth(6) << startupTimer.elapsed()
                               << qSetFieldWidth(0) << " ms  " << label;
    };
    mark("QGuiApplication ready");

    // The first string any Qt process measures costs ~7 ms: fontconfig matches
    // the family, FreeType loads the face, and the shaper initialises. That
    // used to land on whichever Text item QML built first (the status bar's
    // disk label, as it happened). The font database and FreeType are shared
    // across threads under their own locks - only QFontCache is per-thread -
    // so doing it on a worker leaves the GUI thread ~1 ms of engine setup.
    // The worker is joined when main() returns, whatever the path: a
    // detached one still inside FreeType while exit() tears the process down
    // crashed it ("free(): invalid size" when Main.qml failed to load).
    // Declared after app, so it finishes before it goes.
    //
    // There is deliberately no Vulkan warm-up beside it: a throwaway
    // instance created on a worker while the render thread brings up Qt's
    // own crashed the NVIDIA driver (null call inside libvulkan, issue #65),
    // and on an Optimus laptop it made the first frame slower, not faster.
    struct Worker {
        std::thread thread;
        ~Worker()
        {
            if (thread.joinable())
                thread.join();
        }
    } fontWarmUp;
    fontWarmUp.thread = std::thread([] {
        QFontMetricsF(QFont()).horizontalAdvance(QStringLiteral("0123456789 GB free of"));
    });

    // One process serves every window. Launching HyprFM while it runs hands
    // the request to it over a per-uid unix socket: `hyprfm <path>` adds a tab
    // to the window last used (what desktop launchers and `xdg-open` rely on),
    // and a bare launch or `--new-window` opens another window.
    //
    // The process that manages to listen on the socket is the "primary" one:
    // it answers those handoffs and owns the saved session (tabs + geometry)
    // of its first window.
    //
    // The socket lives in the runtime directory ($XDG_RUNTIME_DIR, or Qt's own
    // 0700 fallback), which only this user can write to. It used to be
    // /tmp/hyprfm-<uid>: any local user could create that first, and every
    // launch would then hand its path to their server and quit.
    const QString hyprfmSocketName =
        QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
        + QStringLiteral("/hyprfm.sock");
    QLocalServer *ipcServer = nullptr;
    bool isPrimary = false;
    if (pickerRequestPath.isEmpty() && !safeMode) {
        QLocalSocket probe;
        probe.connectToServer(hyprfmSocketName);
        const bool instanceRunning = probe.waitForConnected(150);

        if (instanceRunning) {
            // A path opens as a tab in the running instance; a bare launch or
            // --new-window asks it for another window. Either way this process
            // is done. If the handoff cannot be written, fall through and run
            // as a window of its own, as every launch used to.
            QJsonObject msg;
            msg.insert(QStringLiteral("path"), initialOpenPath);
            if (!initialSecondaryPath.isEmpty())
                msg.insert(QStringLiteral("secondaryPath"), initialSecondaryPath);
            if (newWindow || initialOpenPath.isEmpty())
                msg.insert(QStringLiteral("newWindow"), true);
            QByteArray payload = QJsonDocument(msg).toJson(QJsonDocument::Compact);
            payload.append('\n');
            probe.write(payload);
            if (probe.waitForBytesWritten(500))
                return 0;
        }

        if (!instanceRunning) {
            // Nobody answered, so any socket file left behind is stale and
            // would block listen(). Two instances starting at the exact same
            // moment can both land here; the second simply wins the socket,
            // which costs nothing but the first one's handoff duty.
            QLocalServer::removeServer(hyprfmSocketName);
            ipcServer = new QLocalServer(&app);
            ipcServer->setSocketOptions(QLocalServer::UserAccessOption);
            if (!ipcServer->listen(hyprfmSocketName))
                qWarning() << "HyprFM: single-instance IPC listen failed:" << ipcServer->errorString();
            isPrimary = ipcServer->isListening();
        }
    }

    QQuickStyle::setStyle("Basic");

    // Use native text rendering (FreeType/fontconfig) for crisp fonts matching GTK apps
    QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);

    const DesktopSettings desktop = readDesktopSettings();

    auto resolveUiFont = [&](const QString &preferredFamily) {
        // Resolve the platform UI font first so the app does not depend on
        // theme-local font defaults that may not exist inside a sandbox.
        QFont font = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
        if (font.family().isEmpty())
            font = app.font();

        if (!preferredFamily.trimmed().isEmpty()) {
            font.setFamily(preferredFamily.trimmed());
        } else if (!desktop.fontFamily.isEmpty()) {
            // Nothing configured: look the same as the rest of the desktop,
            // size included - Theme.qml scales the whole UI from it.
            font.setFamily(desktop.fontFamily);
            if (desktop.fontPointSize > 0)
                font.setPointSizeF(desktop.fontPointSize);
        }

        // Hinting is the desktop's call, not ours: forcing full hinting while
        // the desktop asks for slight snapped stems to the pixel grid and made
        // the same font look heavier here than in every GTK window next to it.
        // fontconfig decides when the desktop says nothing.
        if (desktop.fontHinting == QLatin1String("none"))
            font.setHintingPreference(QFont::PreferNoHinting);
        else if (desktop.fontHinting == QLatin1String("slight"))
            font.setHintingPreference(QFont::PreferVerticalHinting);
        else if (desktop.fontHinting == QLatin1String("medium")
                 || desktop.fontHinting == QLatin1String("full"))
            font.setHintingPreference(QFont::PreferFullHinting);
        else
            font.setHintingPreference(QFont::PreferDefaultHinting);
        return font;
    };

    // $XDG_CONFIG_HOME/hyprfm (~/.config/hyprfm when unset). Not under
    // Flatpak: the runtime points XDG_CONFIG_HOME at a per-app directory, and
    // Flatpak installs have always kept their config in the real
    // ~/.config/hyprfm, so following it there would lose it.
    const QString configDir = configDirectory();
    QDir().mkpath(configDir);
    const QString configPath = configDir + "/config.toml";
    const auto plugins = PluginRegistry::fromConfig(configPath, safeMode);
    const auto pluginReport = plugins.report();
    for (const auto &warning : pluginReport.value("warnings").toArray())
        qWarning().noquote() << warning.toString();

    auto firstExistingDir = [](const QStringList &paths) {
        for (const QString &path : paths) {
            const QString cleanPath = QDir::cleanPath(path);
            if (QDir(cleanPath).exists())
                return cleanPath;
        }
        return QString();
    };

    const QString appDir = QCoreApplication::applicationDirPath();
    const QString dataDir = firstExistingDir({
        QDir(appDir).filePath("../share/hyprfm"),
        QDir(appDir).filePath("../../share/hyprfm"),
        QStringLiteral(HYPRFM_DATA_DIR),
        QStringLiteral(HYPRFM_SOURCE_DIR),
    });

    QStringList themeSearchPaths = {
        QDir(appDir).filePath("../themes"),
        QDir(appDir).filePath("../../themes"),
        QStringLiteral(HYPRFM_DATA_DIR) + "/themes",
        QStringLiteral(HYPRFM_SOURCE_DIR) + "/themes",
    };
    if (!dataDir.isEmpty())
        themeSearchPaths.prepend(QDir(dataDir).filePath("themes"));

    // User themes come first so ~/.config/hyprfm/themes can add to or override
    // the bundled set.
    QStringList themeDirs;
    const QString userThemesDir = configDir + "/themes";
    QDir().mkpath(userThemesDir);
    {
        // Refresh the documented sample on every start, like config.toml.sample,
        // so it always describes the running version's colour keys.
        // The ".sample" suffix keeps it out of the "*.toml" theme picker.
        QFile sample(userThemesDir + "/example.toml.sample");
        if (sample.open(QIODevice::WriteOnly | QIODevice::Text))
            sample.write(kExampleTheme);
    }
    themeDirs.append(QDir::cleanPath(userThemesDir));
    const QString themesDir = firstExistingDir(themeSearchPaths);
    if (!themesDir.isEmpty())
        themeDirs.append(themesDir);
    if (dataDir.isEmpty())
        qWarning() << "HyprFM: unable to locate data directory";
    if (themesDir.isEmpty())
        qWarning() << "HyprFM: unable to locate themes directory";

    // Only matters while config.toml has no "theme": then the light_theme or
    // dark_theme of the pair is used, whichever matches the desktop.
    const bool desktopDark = DesktopColorScheme::prefersDark();

    // Create backend instances
    ConfigManager *config = new ConfigManager(configPath, &app, themeDirs, desktopDark,
                                              plugins.enabled("bookmarks"));
    mark("ConfigManager loaded");
    app.setFont(resolveUiFont(config->fontFamily()));
    new UiFontGuard(&app, [&]() { return resolveUiFont(config->fontFamily()); });
    if (timingEnabled) {
        const QFont uiFont = app.font();
        qDebug().nospace() << "[startup] ui font " << uiFont.family() << ' '
                           << uiFont.pointSizeF() << "pt (desktop: " << desktop.fontFamily
                           << ' ' << desktop.fontPointSize << ", icons: " << config->iconTheme() << ')';
        qDebug().nospace() << "[startup] theme " << config->theme()
                           << " (desktop " << (desktopDark ? "dark" : "light") << ')';
    }
    ThemeLoader *theme = new ThemeLoader(&app);
    theme->loadTheme(config->theme(), themeDirs);
    mark("ThemeLoader loaded");

    // Restore session (tabs + window geometry)
    const QString sessionPath = configDir + "/session.json";
    QJsonObject sessionData;
    if (isPrimary) {
        QFile sf(sessionPath);
        if (sf.open(QIODevice::ReadOnly)) {
            QJsonParseError parseError;
            const QJsonDocument doc = QJsonDocument::fromJson(sf.readAll(), &parseError);
            if (parseError.error == QJsonParseError::NoError && doc.isObject())
                sessionData = doc.object();
        }
    }
    // Without the tabs the first window starts at Home or the launch path. The
    // window geometry and the zoom stay: they are restored from the same data.
    if (!config->restoreTabs()) {
        sessionData.remove(QStringLiteral("tabs"));
        sessionData.remove(QStringLiteral("activeTab"));
    }

    // ── Shared services: one per process, whatever the number of windows ──
    QObject *bookmarks = nullptr;
#ifdef HYPRFM_BOOKMARKS
    if (plugins.enabled("bookmarks")) {
        auto *model = new BookmarkModel(&app);
        const auto reload = [config, model]() {
            model->setBookmarks(config->bookmarks(), config->bookmarkNames(), config->savedSplits());
        };
        reload();
        QObject::connect(config, &ConfigManager::configChanged, model, reload);
        QObject::connect(model, &BookmarkModel::bookmarksChanged, config, [config, model]() {
            config->saveBookmarks(model->paths(), model->names(), model->savedSplits());
        });
        bookmarks = model;
    }
#endif

    FileOperations *fileOps = new FileOperations(&app, plugins.enabled("archive"));
    UndoManager *undoManager = new UndoManager(fileOps, &app);
    ClipboardManager *clipboard = new ClipboardManager(&app);
    // DragHelper created after IconProvider below

    PreviewService *previewService = new PreviewService(&app, plugins.activationOrder());
    QObject *metadataExtractor = nullptr;
    QObject *diskUsageService = nullptr;
#ifdef HYPRFM_DISK_USAGE
    if (plugins.enabled("disk-usage"))
        diskUsageService = new DiskUsageService(&app);
#endif
    QObject *remoteAccessService = nullptr;
    QObject *rcloneService = nullptr;
#ifdef HYPRFM_REMOTE
    if (plugins.enabled("remote"))
        remoteAccessService = new RemoteAccessService(&app);
#endif
#ifdef HYPRFM_CLOUD
    if (plugins.enabled("cloud"))
        rcloneService = new RcloneService(&app);
#endif
    RuntimeFeaturesService *runtimeFeatures = new RuntimeFeaturesService(&app);
    config->setShowWindowControlsDefault(runtimeFeatures->useIntegratedWindowControls());

    // Keep the live UI in sync with persisted config values.
    QObject::connect(config, &ConfigManager::configChanged, [=, &app, &resolveUiFont]() {
        theme->loadTheme(config->theme(), themeDirs);
        app.setFont(resolveUiFont(config->fontFamily()));
    });

    // Connect lastWindowClosed to quit
    QObject::connect(&app, &QGuiApplication::lastWindowClosed, &app, &QGuiApplication::quit);

    QObject *recentFiles = nullptr;
    QObject *devices = nullptr;
#ifdef HYPRFM_RECENTS
    if (plugins.enabled("recents"))
        recentFiles = new RecentFilesModel(configDir + "/recents.json", &app);
#endif
#ifdef HYPRFM_DEVICES
    if (plugins.enabled("devices"))
        devices = new DeviceModel(&app, true);
#endif

    // Aggregate runtime tools + compile-time features + DBus services for the
    // in-app MissingDependenciesDialog. Replaces the older hand-rolled
    // `which` loop that only logged to stderr.
    DependencyChecker *dependencies = new DependencyChecker(&app, plugins.activationOrder());

    // When the user installs a missing tool and clicks "Re-check", propagate
    // the refresh into feature services so their Q_PROPERTY bindings (e.g.
    // pdfPreviewAvailable) re-evaluate without requiring an app restart.
    QObject::connect(dependencies, &DependencyChecker::dependenciesChanged,
                     previewService, &PreviewService::refreshSupport);
#ifdef HYPRFM_METADATA
    if (plugins.enabled("metadata")) {
        auto *provider = new MetadataExtractor(&app);
        previewService->setMetadataExtractor(provider);
        metadataExtractor = provider;
        QObject::connect(dependencies, &DependencyChecker::dependenciesChanged,
                         provider, &MetadataExtractor::refreshSupport);
    }
#endif

    QQmlApplicationEngine engine;

    // HyprFM and Quill are both compiled in. These paths only serve the
    // on-disk fallback copy of the HyprFM module (see below). No source-tree
    // path: an installed binary preferred it over its own install whenever
    // the build tree it was built in still existed.
    if (!dataDir.isEmpty())
        engine.addImportPath(dataDir);
    engine.addImportPath(QStringLiteral(HYPRFM_DATA_DIR));

    // An unset icon theme follows the desktop; Adwaita is the last resort when
    // nothing answers. Resolved inside ConfigManager so QML's config.iconTheme
    // (the ?theme= in every image://icon URL) sees the same answer.
    config->setIconThemeFallback(desktop.iconTheme.isEmpty() ? QStringLiteral("Adwaita")
                                                             : desktop.iconTheme);
    QDBusConnection::sessionBus().connect(QStringLiteral("org.freedesktop.portal.Desktop"),
                                          QStringLiteral("/org/freedesktop/portal/desktop"),
                                          QStringLiteral("org.freedesktop.portal.Settings"),
                                          QStringLiteral("SettingChanged"), config,
                                          SLOT(onDesktopSettingChanged(QString,QString,QDBusVariant)));

    // Set icon theme so QIcon::fromTheme() works (e.g. for drag pixmaps)
    QIcon::setThemeName(config->iconTheme());

    // Register image providers (keep pointer to IconProvider for DragHelper)
    auto *iconProvider = new IconProvider(config->iconTheme());
#ifdef HYPRFM_THUMBNAILS
    if (plugins.enabled("thumbnails"))
        engine.addImageProvider("thumbnail", new ThumbnailProvider(plugins.enabled("preview-video")));
#endif
    engine.addImageProvider("icon", iconProvider);
#ifdef HYPRFM_PREVIEW_PDF
    if (plugins.enabled("preview-pdf"))
        engine.addImageProvider("pdfpreview", new PdfPreviewProvider);
#endif

    DragHelper *dragHelper = new DragHelper(iconProvider, &app);

    QObject::connect(config, &ConfigManager::configChanged, [=]() {
        QIcon::setThemeName(config->iconTheme());
        iconProvider->setPrimaryTheme(config->iconTheme());
    });

    QObject::connect(config, &ConfigManager::iconRevisionChanged, [iconProvider]() {
        iconProvider->clearCache();
    });

    QQmlContext *shared = engine.rootContext();
    shared->setContextProperty("pluginReport", pluginReport.toVariantMap());
    shared->setContextProperty("activePluginIds", plugins.activationOrder());
    QStringList availableViews{"grid"};
    for (const auto &value : pluginReport.value("plugins").toArray()) {
        const auto entry = value.toObject();
        if (entry["enabled"].toBool() && entry.contains("view")
            && (pickerRequestPath.isEmpty() || entry["picker"].toBool()))
            availableViews.append(entry["view"].toString());
    }
    shared->setContextProperty("availableViews", availableViews);
    shared->setContextProperty("config", config);
    shared->setContextProperty("theme", theme);
    shared->setContextProperty("bookmarks", bookmarks);
    shared->setContextProperty("fileOps", fileOps);
    shared->setContextProperty("undoManager", undoManager);
    shared->setContextProperty("clipboard", clipboard);
    shared->setContextProperty("dragHelper", dragHelper);
    shared->setContextProperty("devices", devices);
    shared->setContextProperty("recentFiles", recentFiles);
    shared->setContextProperty("previewService", previewService);
    shared->setContextProperty("metadataExtractor", metadataExtractor);
    shared->setContextProperty("diskUsageService", diskUsageService);
    shared->setContextProperty("remoteAccessService", remoteAccessService);
    shared->setContextProperty("rcloneService", rcloneService);
    shared->setContextProperty("runtimeFeatures", runtimeFeatures);
    shared->setContextProperty("dependencies", dependencies);
#ifdef HYPRFM_TERMINAL
    // Registered here rather than with QML_ELEMENT: the generated type
    // registration does not include the header, so it only compiled when a
    // unity batch happened to.
    if (plugins.enabled("terminal")) {
        qmlRegisterType<TerminalView>("HyprFM", 1, 0, "TerminalView");
        TerminalView::setDesktopFont(desktop.monospaceFamily, desktop.monospacePointSize);
        shared->setContextProperty("hyprfmBuiltinTerminal", true);
        shared->setContextProperty("terminalDefaultFontSize", TerminalView::defaultFontPointSize());
    }
#endif

    // The main window, compiled once and instantiated per window. The qrc
    // module is qmlcachegen-compiled; the installed on-disk copy is only the
    // fallback for a qrc payload that turns out incomplete (Qt 6.7.3 built
    // with NO_CACHEGEN dropped SettingsPanel.qml from it in v0.4.14).
    mark("engine.load start");
    QQmlComponent mainComponent(&engine);
    // Qt 6.7 can resolve the installed module without exposing every root type.
    mainComponent.loadUrl(QUrl(pickerRequestPath.isEmpty()
        ? QStringLiteral("qrc:/HyprFM/qml/Main.qml")
        : QStringLiteral("qrc:/HyprFM/qml/FilePicker.qml")));
    const QString installedMainQml = dataDir.isEmpty()
        ? QString()
        : QDir(dataDir).filePath(pickerRequestPath.isEmpty() ? QStringLiteral("HyprFM/qml/Main.qml") : QStringLiteral("HyprFM/qml/FilePicker.qml"));
    if (mainComponent.isError() && !installedMainQml.isEmpty() && QFile::exists(installedMainQml)) {
        qWarning() << "HyprFM: embedded QML module failed to load, falling back to" << installedMainQml
                   << mainComponent.errorString();
        mainComponent.loadUrl(QUrl::fromLocalFile(installedMainQml));
    }
    if (mainComponent.isError()) {
        qWarning().noquote() << mainComponent.errorString();
        return -1;
    }

    auto applyWindowEffects = [config](QQuickWindow *window) {
        if (!window)
            return;

#ifdef HYPRFM_HAS_KWINDOWSYSTEM
        // KWin blur only shows through translucent content. Hyprland blurs the
        // window through its own rules, and since 0.57 it also advertises
        // ext-background-effect, so KWindowEffects reports blur as available;
        // requesting it there replaced Hyprland's blur with none after the
        // first config change (a sidebar resize, a theme switch). Leave it be.
        if (!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE"))
            return;
        const bool blurRequested = config->transparencyEnabled();
        const bool blurAvailable = KWindowEffects::isEffectAvailable(KWindowEffects::BlurBehind);
        KWindowEffects::enableBlurBehind(window, blurRequested && blurAvailable);

        const bool contrastAvailable = KWindowEffects::isEffectAvailable(KWindowEffects::BackgroundContrast);
        KWindowEffects::enableBackgroundContrast(window, blurRequested && contrastAvailable);
#else
        Q_UNUSED(window)
#endif
    };

    // ── Windows ───────────────────────────────────────────────────────────
    // Every window runs in this one process. Launching HyprFM again while it
    // runs asks it for another window over the socket instead of starting a
    // second process: the compiled QML, the shared services, the GPU device
    // and the libraries are already there, which made a second window
    // measurably cheaper to open (see the commit). What each window owns --
    // its tabs, its listings, its searches, its zoom -- lives in a child
    // context, so Main.qml sees the same names it always did.
    QList<AppWindow *> windows;
    AppWindow *sessionWindow = nullptr;   // the one whose state is session.json
    AppWindow *lastActiveWindow = nullptr;

    auto createWindow = [&](const QJsonObject &session, const QString &openPath, const QString &secondaryPath = QString()) -> AppWindow * {
        auto *w = new AppWindow(&app);

        w->tabModel = new TabListModel(w);
        w->tabModel->setDefaultViewMode(config->defaultView());
        QObject::connect(config, &ConfigManager::configChanged, w->tabModel, [config, tabModel = w->tabModel]() {
            tabModel->setDefaultViewMode(config->defaultView());
        });
        if (session.contains("tabs")) {
            w->tabModel->restoreSession(session.value("tabs").toArray(), session.value("activeTab").toInt(0));
        } else if (!openPath.isEmpty()) {
            // A window with no session starts on the requested path in its
            // one tab rather than opening a second tab for it later.
            if (auto *tab = w->tabModel->activeTab()) {
                tab->navigateTo(openPath);
                if (!secondaryPath.isEmpty()) {
                    tab->setSplitViewEnabled(true);
                    tab->resetSecondaryTo(secondaryPath);
                }
            }
        }

        // Session-scoped view state (zoom per view). 0 keeps built-in defaults.
        w->sessionState = new SessionState(w);
        w->sessionState->setGridColumns(session.value("gridColumns").toInt());
        w->sessionState->setRowHeightDetailed(session.value("rowHeightDetailed").toInt());
        w->sessionState->setRowHeightMiller(session.value("rowHeightMiller").toInt());

        const QString homePath = QStandardPaths::writableLocation(QStandardPaths::HomeLocation);
        TabModel *activeTab = w->tabModel->activeTab();
        const QString initialPrimaryPath = activeTab && !activeTab->currentPath().isEmpty()
            ? activeTab->currentPath() : homePath;
        const QString initialSecondaryPath = activeTab && !activeTab->secondaryCurrentPath().isEmpty()
            ? activeTab->secondaryCurrentPath() : initialPrimaryPath;

        auto *fsModel = new FileSystemModel(w);
        fsModel->setShowHidden(config->showHidden());
        fsModel->setHiddenLast(config->hiddenLast());
        fsModel->setRootPath(initialPrimaryPath);
        auto *splitFsModel = new FileSystemModel(w);
        splitFsModel->setShowHidden(config->showHidden());
        splitFsModel->setHiddenLast(config->hiddenLast());
        if (activeTab && activeTab->splitViewEnabled())
            splitFsModel->setRootPath(initialSecondaryPath);
        auto millerModel = [&]() -> FileSystemModel * {
            if (!availableViews.contains("miller"))
                return nullptr;
            auto *model = new FileSystemModel(w);
            model->setShowHidden(config->showHidden());
            model->setHiddenLast(config->hiddenLast());
            return model;
        };
        auto *millerParentModel = millerModel();
        auto *millerPreviewModel = millerModel();
        auto *splitMillerParentModel = millerModel();
        auto *splitMillerPreviewModel = millerModel();
        mark("fsModels populated");
        QObject::connect(config, &ConfigManager::configChanged, w,
                         [=]() {
            for (FileSystemModel *model : {fsModel, splitFsModel, millerParentModel, millerPreviewModel,
                                          splitMillerParentModel, splitMillerPreviewModel}) {
                if (!model) continue;
                model->setHiddenLast(config->hiddenLast());
                model->setShowHidden(config->showHidden());
            }
        });

        struct SearchPane {
            QObject *results = nullptr;
            QObject *proxy = nullptr;
            QObject *service = nullptr;
        };
        auto makeSearch = [&](const QString &name) -> SearchPane {
#ifdef HYPRFM_SEARCH
            if (plugins.enabled("search") && pickerRequestPath.isEmpty()) {
                auto *results = new SearchResultsModel(w);
                auto *proxy = new SearchProxyModel(w);
                proxy->setSourceModel(results);
                auto *service = new SearchService(w);
                service->setObjectName(name);
                service->setResultsModel(results);
                return {results, proxy, service};
            }
#else
            Q_UNUSED(name);
#endif
            return {};
        };
        const auto search = makeSearch("primary");
        const auto splitSearch = makeSearch("secondary");

#ifdef HYPRFM_GIT
        if (plugins.enabled("git")) {
            fsModel->setStatusProvider(new GitStatusService(fsModel));
            splitFsModel->setStatusProvider(new GitStatusService(splitFsModel));
        }
#endif

        auto *context = new QQmlContext(shared, w);
        context->setContextProperty("tabModel", w->tabModel);
        context->setContextProperty("sessionState", w->sessionState);
        context->setContextProperty("fsModel", fsModel);
        context->setContextProperty("splitFsModel", splitFsModel);
        context->setContextProperty("millerParentModel", millerParentModel);
        context->setContextProperty("millerPreviewModel", millerPreviewModel);
        context->setContextProperty("splitMillerParentModel", splitMillerParentModel);
        context->setContextProperty("splitMillerPreviewModel", splitMillerPreviewModel);
        context->setContextProperty("folderFilter", new SearchProxyModel(w, false));
        context->setContextProperty("splitFolderFilter", new SearchProxyModel(w, false));
        context->setContextProperty("searchProxy", search.proxy);
        auto *formatter = new Formatter(pluginReport.value("plugins").toArray(), w,
            [configPath](const QString &id, const QString &digest) {
                const auto current = PluginRegistry::fromConfig(configPath, false);
                if (!current.enabled(id) || digest.isEmpty()) return false;
                for (const auto &value : current.report().value("plugins").toArray()) {
                    const auto entry = value.toObject();
                    if (entry["id"].toString() == id)
                        return entry["digest"].toString() == digest;
                }
                return false;
            });
        QObject::connect(config, &ConfigManager::pluginPreferencesChanged, formatter, &Formatter::checkPermission);
        context->setContextProperty("pluginFormatter", formatter);
        context->setContextProperty("searchResults", search.results);
        context->setContextProperty("searchService", search.service);
        context->setContextProperty("splitSearchProxy", splitSearch.proxy);
        context->setContextProperty("splitSearchResults", splitSearch.results);
        context->setContextProperty("splitSearchService", splitSearch.service);

        if (!pickerRequestPath.isEmpty()) {
            auto *picker = new FilePicker(pickerRequest, w);
            picker->setSourceModel(fsModel);
            fsModel->setRootPath(picker->initialFolder());
            context->setContextProperty("picker", picker);
            QObject::connect(picker, &FilePicker::completed, &app, [&app](const QJsonObject &result) {
                const QByteArray json = QJsonDocument(result).toJson(QJsonDocument::Compact);
                fwrite(json.constData(), 1, json.size(), stdout);
                fflush(stdout);
                app.quit();
            });
        }
        QObject *root = mainComponent.create(context);
        w->window = qobject_cast<QQuickWindow *>(root);
        if (!w->window) {
            qWarning().noquote() << "HyprFM: could not create a window:" << mainComponent.errorString();
            delete root;
            delete w;
            return nullptr;
        }
        root->setParent(w);

        if (!pickerRequestPath.isEmpty()) {
            w->window->setModality(pickerRequest.value("modal").toBool(true)
                                       ? Qt::WindowModal : Qt::NonModal);
#ifdef HYPRFM_HAS_KWINDOWSYSTEM
            // Import the browser's parent before mapping the dialog, as other
            // portal backends do. This preserves stacking and dialog placement.
            const QString parent = pickerRequest.value("parent_window").toString();
            if (parent.startsWith(QLatin1String("wayland:"))) {
                w->window->create();
                KWindowSystem::setMainWindow(w->window, parent.mid(8));
            } else if (parent.startsWith(QLatin1String("x11:"))) {
                bool valid = false;
                const auto id = parent.mid(4).toULongLong(&valid, 16);
                if (valid) KWindowSystem::setMainWindow(w->window, WId(id));
            }
#endif
            if (!qEnvironmentVariableIsEmpty("HYPRLAND_INSTANCE_SIGNATURE")) {
                // Hyprland tiles unparented Qt dialogs. Advertise their initial
                // size at mapping time, then restore resizing once the dialog
                // receives focus; no compositor rules or changes to other windows.
                auto *window = w->window;
                const QSize minimum = window->minimumSize();
                const QSize maximum = window->maximumSize();
                window->setMinimumSize(window->size());
                window->setMaximumSize(window->size());
                QObject::connect(window, &QWindow::activeChanged, window, [window, minimum, maximum]() {
                    if (!window->isActive()) return;
                    window->setMinimumSize(minimum);
                    window->setMaximumSize(maximum);
                }, Qt::QueuedConnection);   // not single-shot: a queued check can see focus already gone
            }
            w->window->show();
        }
        applyWindowEffects(w->window);
        QObject::connect(config, &ConfigManager::configChanged, w->window, [=]() {
            applyWindowEffects(w->window);
        });

        windows.append(w);
        QObject::connect(w, &QObject::destroyed, &app, [&windows, &sessionWindow, &lastActiveWindow, w, &app, &engine]() {
            windows.removeAll(w);
            // A closed window frees a whole window's worth of objects at once,
            // but the JS heap only shrinks on the engine's next collection and
            // glibc keeps what is freed: each open/close cycle left ~13 MB
            // behind, 112 -> 202 MB after eight. Collecting and trimming once
            // things settle keeps it at ~1.5 MB (the collection costs ~30 ms,
            // so not during the close itself).
            QTimer::singleShot(1000, &app, [&engine]() {
                engine.collectGarbage();
#ifdef __GLIBC__
                malloc_trim(0);
#endif
            });
            if (sessionWindow == w) sessionWindow = nullptr;
            if (lastActiveWindow == w) lastActiveWindow = nullptr;
        });
        return w;
    };

    QObject::connect(&app, &QGuiApplication::focusWindowChanged, &app, [&](QWindow *focused) {
        for (AppWindow *w : std::as_const(windows))
            if (w->window == focused)
                lastActiveWindow = w;
    });

    // With tabs to restore, the launch path is added on top of them once the
    // window exists (below). With nothing to restore there is no reason to
    // start on $HOME and navigate afterwards: that listed a directory nobody
    // asked for, reset the model, rebuilt every delegate, and flashed the
    // home folder on screen before the requested one.
    const bool restoringSession = sessionData.contains(QStringLiteral("tabs"));
    AppWindow *first = createWindow(sessionData,
                                    (isPrimary && restoringSession) ? QString() : initialOpenPath,
                                    (isPrimary && restoringSession) ? QString() : initialSecondaryPath);
    mark("engine.load done");
    if (!first)
        return -1;
    if (isPrimary)
        sessionWindow = first;

    // First-frame checkpoint: one-shot hook on the first window's
    // frameSwapped signal, for the timing log and the renderer choice.
    // SingleShotConnection disconnects at the first emission, on the render
    // thread. Disconnecting from inside the queued slot instead was too late:
    // frames swapped before the first delivery each queued another call,
    // which then ran against the deleted connection.
    QObject::connect(first->window, &QQuickWindow::sceneGraphInitialized, first->window,
                     [mark] { mark("scenegraph initialized"); },
                     static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::SingleShotConnection));
    QObject::connect(first->window, &QQuickWindow::beforeRendering, first->window,
                     [mark] { mark("first render begins"); },
                     static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::SingleShotConnection));
    QObject::connect(first->window, &QQuickWindow::afterRendering, first->window,
                     [mark] { mark("first render done"); },
                     static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::SingleShotConnection));
    QObject::connect(first->window, &QQuickWindow::frameSwapped, first->window, [mark, &renderer]() {
        mark("first frame swapped");
        renderer.firstFramePainted();
    }, static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::SingleShotConnection));

    QTimer sessionSaveTimer;
    sessionSaveTimer.setSingleShot(true);
    sessionSaveTimer.setInterval(250);

    // Only the session window is saved: the others are extra views, as the
    // extra processes they replace were, and must not overwrite its tabs.
    auto saveSession = [&]() {
        if (!sessionWindow)
            return;

        // Preserve namespaced state from plugins absent in this build.
        QJsonObject session = sessionData;
        session["tabs"] = sessionWindow->tabModel->saveSession();
        session["activeTab"] = sessionWindow->tabModel->activeIndex();
        session["gridColumns"] = sessionWindow->sessionState->gridColumns();
        session["rowHeightDetailed"] = sessionWindow->sessionState->rowHeightDetailed();
        session["rowHeightMiller"] = sessionWindow->sessionState->rowHeightMiller();

        QQuickWindow *win = sessionWindow->window;
        session["windowX"] = win->x();
        session["windowY"] = win->y();
        session["windowWidth"] = win->width();
        session["windowHeight"] = win->height();

        QWindow::Visibility savedVisibility = win->visibility();
        if (savedVisibility == QWindow::Hidden
                || savedVisibility == QWindow::AutomaticVisibility
                || savedVisibility == QWindow::Minimized) {
            savedVisibility = QWindow::Windowed;
        }
        session["windowVisibility"] = static_cast<int>(savedVisibility);

        QSaveFile sf(sessionPath);
        if (sf.open(QIODevice::WriteOnly)) {
            sf.write(QJsonDocument(session).toJson(QJsonDocument::Compact));
            sf.commit();
        }
    };

    auto scheduleSessionSave = [&]() {
        sessionSaveTimer.start();
    };
    QObject::connect(&sessionSaveTimer, &QTimer::timeout, &app, saveSession);

    if (sessionWindow) {
        QObject::connect(sessionWindow->tabModel, &TabListModel::sessionChanged, &app, scheduleSessionSave);
        // Zoom changes are session state too, so persist them the same way.
        QObject::connect(sessionWindow->sessionState, &SessionState::gridColumnsChanged, &app, scheduleSessionSave);
        QObject::connect(sessionWindow->sessionState, &SessionState::rowHeightDetailedChanged, &app, scheduleSessionSave);
        QObject::connect(sessionWindow->sessionState, &SessionState::rowHeightMillerChanged, &app, scheduleSessionSave);
        QQuickWindow *win = sessionWindow->window;
        QObject::connect(win, &QQuickWindow::xChanged, &app, scheduleSessionSave);
        QObject::connect(win, &QQuickWindow::yChanged, &app, scheduleSessionSave);
        QObject::connect(win, &QQuickWindow::widthChanged, &app, scheduleSessionSave);
        QObject::connect(win, &QQuickWindow::heightChanged, &app, scheduleSessionSave);
        QObject::connect(win, &QQuickWindow::visibilityChanged, &app, scheduleSessionSave);
    }

    // A window's models go with it when it closes. The session window saves
    // first; closing it while others are open leaves them running unsaved,
    // like the extra processes did.
    auto releaseOnClose = [&](AppWindow *w) {
        QObject::connect(w->window, &QQuickWindow::closing, w, [&, w]() {
            if (w == sessionWindow) {
                sessionSaveTimer.stop();
                saveSession();
                sessionWindow = nullptr;
            }
            w->deleteLater();
        });
    };
    releaseOnClose(first);

    // Save session on quit
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&]() {
        sessionSaveTimer.stop();
        saveSession();
    });

    // Restore window geometry
    if (sessionWindow && sessionData.contains("windowWidth")) {
        QQuickWindow *win = sessionWindow->window;
        win->setX(sessionData.value("windowX").toInt());
        win->setY(sessionData.value("windowY").toInt());
        win->setWidth(sessionData.value("windowWidth").toInt());
        win->setHeight(sessionData.value("windowHeight").toInt());

        QWindow::Visibility restoredVisibility = QWindow::Windowed;
        if (sessionData.contains("windowVisibility")) {
            restoredVisibility = static_cast<QWindow::Visibility>(
                sessionData.value("windowVisibility").toInt());
        }

        if (restoredVisibility == QWindow::Maximized
                || restoredVisibility == QWindow::FullScreen
                || restoredVisibility == QWindow::Windowed) {
            win->setVisibility(restoredVisibility);
        } else {
            win->showNormal();
        }
    }

    // Raise, focus, and open a path as a tab in the window last used -- for
    // the initial argv path and for paths handed over by a later invocation.
    // Empty path just raises the window.
    // The window new tabs, and requests to show a file, go to.
    auto targetWindow = [&]() -> AppWindow * {
        return lastActiveWindow ? lastActiveWindow
            : sessionWindow ? sessionWindow
            : windows.isEmpty() ? nullptr : windows.constLast();
    };

    auto openPathInNewTab = [&](const QString &path, const QString &secondaryPath = QString()) {
        AppWindow *target = targetWindow();
        if (!target)
            return;
        if (!path.isEmpty()) {
            if (!secondaryPath.isEmpty())
                target->tabModel->openSplit(path, secondaryPath);
            else
                target->tabModel->openPath(path);
        }
        QQuickWindow *win = target->window;
        if (win->visibility() == QWindow::Minimized || win->visibility() == QWindow::Hidden)
            win->showNormal();
        win->raise();
        win->requestActivate();
    };

    auto openNewWindow = [&](const QString &path, const QString &secondaryPath = QString()) {
        if (AppWindow *w = createWindow(QJsonObject(), path, secondaryPath)) {
            releaseOnClose(w);
            w->window->raise();
            w->window->requestActivate();
        }
    };

    // The socket was opened before the session load; now that the windows and
    // the navigation helpers exist, start answering handoffs on it.
    if (isPrimary) {
        QObject::connect(ipcServer, &QLocalServer::newConnection, &app, [&]() {
            while (QLocalSocket *conn = ipcServer->nextPendingConnection()) {
                QObject::connect(conn, &QLocalSocket::readyRead, conn, [&, conn]() {
                    const QByteArray data = conn->readAll();
                    for (const QByteArray &line : data.split('\n')) {
                        const QByteArray trimmed = line.trimmed();
                        if (trimmed.isEmpty()) continue;
                        QJsonParseError err;
                        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
                        if (err.error != QJsonParseError::NoError || !doc.isObject()) continue;
                        const QString path = doc.object().value(QStringLiteral("path")).toString();
                        const QString secondary = doc.object().value(QStringLiteral("secondaryPath")).toString();
                        if (doc.object().value(QStringLiteral("newWindow")).toBool())
                            openNewWindow(path, secondary);
                        else
                            openPathInNewTab(path, secondary);
                    }
                });
                QObject::connect(conn, &QLocalSocket::disconnected, conn, &QObject::deleteLater);
            }
        });
    }

    // org.freedesktop.FileManager1: "Show in folder" and friends, as other
    // applications call them. Every folder is opened as a tab (an open one is
    // reused); the last request's item is then selected in the tab that ends up
    // active, and the view keeps that request until the folder has loaded.
    // Only the primary instance answers, like the handoff socket above.
    if (isPrimary) {
        auto *fileManager = new FileManagerService(&app);
        // The request handlers below are copied into the connections: they go
        // out of scope with this block, long before a request arrives. The
        // lambdas they refer to live as long as main() does.
        const auto openFolder = [&](const QString &path) {
            openPathInNewTab(path);
            if (AppWindow *target = targetWindow())
                QMetaObject::invokeMethod(target->window, "showActivePaneFolder");
        };
        const auto showItems = [&, openFolder](const QStringList &items) {
            if (items.isEmpty())
                return;
            // A folder named twice reuses its tab, so the tab left active is the
            // one of the last item, which is the one that gets the request.
            for (const QString &item : items) {
                const QString folder = FileManagerService::parentOf(item);
                openFolder(folder.isEmpty() ? item : folder);   // "/" has no folder above it
            }
            AppWindow *target = targetWindow();
            if (target && !FileManagerService::parentOf(items.constLast()).isEmpty())
                QMetaObject::invokeMethod(target->window, "revealPath", Q_ARG(QVariant, items.constLast()));
        };
        const auto showProperties = [&](const QStringList &items) {
            if (items.isEmpty())
                return;
            // The dialog goes over whatever the window shows; there is no folder
            // to open for it (and in the column view a folder that loads behind
            // it would take the keyboard back).
            openPathInNewTab(QString());   // raises the window
            if (AppWindow *target = targetWindow())
                QMetaObject::invokeMethod(target->window, "showPropertiesFor", Q_ARG(QVariant, items.constLast()));
        };
        const auto showFolders = [openFolder](const QStringList &paths) {
            for (const QString &path : paths)
                openFolder(path);
        };
        QObject::connect(fileManager, &FileManagerService::foldersRequested, &app, showFolders);
        QObject::connect(fileManager, &FileManagerService::itemsRequested, &app, showItems);
        QObject::connect(fileManager, &FileManagerService::propertiesRequested, &app, showProperties);
        switch (fileManager->registerOnBus()) {
        case FileManagerService::Registration::Owned:
            break;
        case FileManagerService::Registration::Queued:
            qInfo() << "HyprFM: org.freedesktop.FileManager1 belongs to another file manager; HyprFM takes it over when that one quits";
            break;
        case FileManagerService::Registration::Failed:
            // Normal inside a sandbox that may not own the name (Flatpak default).
            qInfo() << "HyprFM: could not register org.freedesktop.FileManager1 on the session bus";
            break;
        }
    }

    // Apply the path this process was launched with (if any) as a new tab on
    // the restored session. A window without a session already opened on it.
    if (!initialOpenPath.isEmpty() && isPrimary && restoringSession)
        QTimer::singleShot(0, &app, [&]() { openPathInNewTab(initialOpenPath, initialSecondaryPath); });

    return app.exec();
}
