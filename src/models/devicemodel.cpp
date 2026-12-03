#include "models/devicemodel.h"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QDebug>
#include <QLocale>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>
#undef signals
#include <gio/gio.h>
#define signals Q_SIGNALS
#include <algorithm>
#include <memory>
#include <thread>

static const QStringList kVirtualTypes = {
    "tmpfs", "devtmpfs", "proc", "sysfs",
    "cgroup", "cgroup2", "overlay", "squashfs",
    "devpts", "hugetlbfs", "mqueue", "pstore",
    "securityfs", "fusectl", "debugfs", "tracefs",
    "bpf", "autofs", "ramfs", "efivarfs",
};

DeviceModel::DeviceModel(QObject *parent, bool deferInitialRefresh)
    : QAbstractListModel(parent)
{
    m_fuseProbeContext->model = this;
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(600);
    connect(&m_refreshTimer, &QTimer::timeout, this, &DeviceModel::refreshAsync);

    // g_volume_monitor_get() is a round of synchronous D-Bus calls to the
    // gvfs monitors (7 ms warm, far more when they have to be started, as on
    // the first launch after login), and this model is built before the
    // window. When deferred, connect on the first event-loop turn instead:
    // the GUI thread is idle then, waiting on the render thread's first
    // frame, and the monitor's initial events still land before the
    // scheduled refresh rather than triggering a second one.
    if (deferInitialRefresh) {
        QTimer::singleShot(0, this, [this]() {
            setupGioMonitor();
            setupUDisks2();
            setupMtpWatcher();
        });
        scheduleRefresh();
    } else {
        setupGioMonitor();
        setupUDisks2();
        setupMtpWatcher();
        refresh();
    }
}

DeviceModel::~DeviceModel()
{
    {
        QMutexLocker locker(&m_fuseProbeContext->mutex);
        m_fuseProbeContext->model = nullptr;
    }
    clearDevices();
    if (m_volumeMonitor) {
        g_signal_handlers_disconnect_by_data(m_volumeMonitor, this);
        g_object_unref(m_volumeMonitor);
        m_volumeMonitor = nullptr;
    }
}

void DeviceModel::clearDevices()
{
    for (const DeviceEntry &device : std::as_const(m_devices)) {
        if (device.gioVolume)
            g_object_unref(device.gioVolume);
        if (device.gioMount)
            g_object_unref(device.gioMount);
    }
    m_devices.clear();
}

bool DeviceModel::isVirtual(const QString &fsType)
{
    return kVirtualTypes.contains(fsType.toLower());
}

void DeviceModel::setupUDisks2()
{
    QDBusConnection sys = QDBusConnection::systemBus();
    if (!sys.isConnected()) {
        qWarning() << "DeviceModel: cannot connect to system D-Bus; auto-refresh disabled";
        return;
    }

    sys.connect(
        "org.freedesktop.UDisks2",
        "/org/freedesktop/UDisks2",
        "org.freedesktop.DBus.ObjectManager",
        "InterfacesAdded",
        this, SLOT(scheduleRefresh())
    );

    sys.connect(
        "org.freedesktop.UDisks2",
        "/org/freedesktop/UDisks2",
        "org.freedesktop.DBus.ObjectManager",
        "InterfacesRemoved",
        this, SLOT(scheduleRefresh())
    );
}

namespace {

void onGioMonitorChanged(GVolumeMonitor *, gpointer, gpointer userData)
{
    auto *model = static_cast<DeviceModel *>(userData);
    if (!model)
        return;
    QMetaObject::invokeMethod(model, &DeviceModel::scheduleRefresh, Qt::QueuedConnection);
}

} // namespace

void DeviceModel::setupGioMonitor()
{
    m_volumeMonitor = g_volume_monitor_get();
    if (!m_volumeMonitor)
        return;

    g_signal_connect(m_volumeMonitor, "drive-connected",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "drive-disconnected",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "drive-changed",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "volume-added",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "volume-removed",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "volume-changed",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "mount-added",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "mount-removed",
                     G_CALLBACK(onGioMonitorChanged), this);
    g_signal_connect(m_volumeMonitor, "mount-changed",
                     G_CALLBACK(onGioMonitorChanged), this);
}

namespace {

// Strip the trailing NUL that UDisks2 includes in `ay` byte arrays
// (Device, Symlinks, MountPoints elements).
QString cstrFromBytes(const QByteArray &bytes)
{
    QByteArray copy = bytes;
    if (copy.endsWith('\0'))
        copy.chop(1);
    return QString::fromUtf8(copy);
}

QStringList parseMountPoints(const QVariant &value)
{
    QStringList out;
    // MountPoints is `aay` — a list of NUL-terminated byte arrays.
    const QDBusArgument arg = value.value<QDBusArgument>();
    if (arg.currentType() == QDBusArgument::ArrayType) {
        arg.beginArray();
        while (!arg.atEnd()) {
            QByteArray mp;
            arg >> mp;
            out << cstrFromBytes(mp);
        }
        arg.endArray();
    }
    return out;
}

QString qStringFromGChar(gchar *value)
{
    const QString out = value ? QString::fromUtf8(value) : QString();
    g_free(value);
    return out;
}

QString uriFromGFile(GFile *file)
{
    if (!file)
        return {};
    return qStringFromGChar(g_file_get_uri(file));
}

QString schemeFromUri(const QString &uri)
{
    return QUrl(uri).scheme().toLower();
}

QString authorityFromUri(const QString &uri)
{
    const int schemeSep = uri.indexOf(QStringLiteral("://"));
    if (schemeSep < 0)
        return {};

    const int authorityStart = schemeSep + 3;
    int authorityEnd = uri.size();
    const int pathStart = uri.indexOf(QLatin1Char('/'), authorityStart);
    const int queryStart = uri.indexOf(QLatin1Char('?'), authorityStart);
    const int fragmentStart = uri.indexOf(QLatin1Char('#'), authorityStart);
    for (const int marker : {pathStart, queryStart, fragmentStart}) {
        if (marker >= 0)
            authorityEnd = std::min(authorityEnd, marker);
    }

    return uri.mid(authorityStart, authorityEnd - authorityStart);
}

QString hostFromAuthority(const QString &authority)
{
    const int atIndex = authority.lastIndexOf(QLatin1Char('@'));
    const QString hostAndPort = atIndex >= 0 ? authority.mid(atIndex + 1) : authority;
    const int colonIndex = hostAndPort.indexOf(QLatin1Char(':'));
    return colonIndex >= 0 ? hostAndPort.left(colonIndex) : hostAndPort;
}

QString buildAfcUri(const QString &udid, int port = -1)
{
    if (udid.isEmpty())
        return {};
    return port > 0
        ? QStringLiteral("afc://%1:%2/").arg(udid, QString::number(port))
        : QStringLiteral("afc://%1/").arg(udid);
}

QString hyphenateUdid(const QString &condensed)
{
    if (condensed.size() <= 8)
        return condensed;
    return condensed.left(8) + QLatin1Char('-') + condensed.mid(8);
}

bool afcBackendAvailable()
{
    return QFileInfo::exists(QStringLiteral("/usr/share/gvfs/mounts/afc.mount"))
        || QFileInfo::exists(QStringLiteral("/usr/lib/gvfs/gvfsd-afc"))
        || QFileInfo::exists(QStringLiteral("/usr/libexec/gvfsd-afc"))
        || QFileInfo::exists(QStringLiteral("/run/host/usr/share/gvfs/mounts/afc.mount"))
        || QFileInfo::exists(QStringLiteral("/run/host/usr/lib/gvfs/gvfsd-afc"))
        || QFileInfo::exists(QStringLiteral("/run/host/usr/libexec/gvfsd-afc"));
}

// Checked once: GIO loads its remote volume monitors once per process, so
// gvfs-mtp installed while HyprFM runs only works after a restart. Until
// then keep showing the phone with the hint.
bool mtpBackendAvailable()
{
    static const bool available =
        QFileInfo::exists(QStringLiteral("/usr/share/gvfs/remote-volume-monitors/mtp.monitor"))
        || QFileInfo::exists(QStringLiteral("/run/host/usr/share/gvfs/remote-volume-monitors/mtp.monitor"));
    return available;
}

const QString kUdevDataDir = QStringLiteral("/run/udev/data");

// c189 = USB device char nodes; one file per whole device, not per interface.
QStringList udevUsbDeviceFiles()
{
    return QDir(kUdevDataDir).entryList({QStringLiteral("c189:*")}, QDir::Files, QDir::Name);
}

QString mobileUdidFromUri(const QString &uri)
{
    const QString scheme = schemeFromUri(uri);
    if (scheme == QLatin1String("afc"))
        return hostFromAuthority(authorityFromUri(uri));

    if (scheme != QLatin1String("gphoto2"))
        return {};

    static const QRegularExpression suffixRe(QStringLiteral("([0-9A-Fa-f]{12,})$"));
    const auto match = suffixRe.match(authorityFromUri(uri));
    if (!match.hasMatch())
        return {};
    return hyphenateUdid(match.captured(1).toUpper());
}

// Mount point -> filesystem type of the user's FUSE mounts in their home, read
// from /proc/self/mountinfo: a file read, never a call into a FUSE daemon.
QHash<QString, QString> userFuseMountTypes()
{
    QHash<QString, QString> types;
    QFile file(QStringLiteral("/proc/self/mountinfo"));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return types;
    const auto unescape = [](const QString &field) {
        QString out;
        out.reserve(field.size());
        for (int i = 0; i < field.size(); ++i) {
            if (field.at(i) == QLatin1Char('\\') && i + 3 < field.size()) {
                bool ok = false;
                const int code = field.mid(i + 1, 3).toInt(&ok, 8);
                if (ok) {
                    out.append(QChar(code));
                    i += 3;
                    continue;
                }
            }
            out.append(field.at(i));
        }
        return out;
    };
    const QString home = QDir::homePath();
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const int sep = line.indexOf(QStringLiteral(" - "));
        if (sep < 0)
            continue;
        const QStringList pre = line.left(sep).split(QLatin1Char(' '));
        const QStringList post = line.mid(sep + 3).split(QLatin1Char(' '));
        if (pre.size() < 5 || post.isEmpty())
            continue;
        const QString path = unescape(pre.at(4));
        if (DeviceModel::isUserFuseMount(post.at(0), path, home))
            types.insert(path, post.at(0));
    }
    return types;
}

bool isMobileDeviceScheme(const QString &scheme)
{
    static const QSet<QString> schemes = {
        QStringLiteral("afc"),
        QStringLiteral("gphoto2"),
        QStringLiteral("mtp"),   // Android in file-transfer mode (gvfs-mtp)
    };
    return schemes.contains(scheme);
}

bool isRemovableDrive(GDrive *drive)
{
    return drive && (g_drive_is_removable(drive) || g_drive_is_media_removable(drive));
}

QString fallbackGioDeviceKey(const QString &prefix, const QString &name,
                             const QString &uuid, quintptr pointerValue)
{
    QString key = prefix;
    if (!uuid.isEmpty())
        key += QStringLiteral(":") + uuid;
    else if (!name.isEmpty())
        key += QStringLiteral(":") + name;
    else
        key += QStringLiteral(":0x") + QString::number(pointerValue, 16);
    return key;
}

QString friendlyGioActionError(const QString &action, const QString &label,
                               const QString &err)
{
    const QString lower = err.toLower();
    if (action == QLatin1String("mount")
        && (lower.contains(QStringLiteral("pair"))
            || lower.contains(QStringLiteral("trust"))
            || lower.contains(QStringLiteral("lockdown")))) {
        return DeviceModel::tr(
            "Could not mount %1: unlock the iPhone or iPad, tap Trust on the device, and try again.")
            .arg(label);
    }
    return DeviceModel::tr("Could not %1 %2: %3").arg(action, label, err);
}

struct GioOperationContext {
    QPointer<DeviceModel> model;
    QString label;
};

struct DriveInfo {
    bool removable = false;
    QString connectionBus;
};

struct BlockInfo {
    QString device;          // /dev/sdXY
    QString idLabel;
    QString idType;          // filesystem type, e.g. "ext4"
    bool hintIgnore = false;
    QString drivePath;       // object path of parent drive
    qint64 size = 0;
    bool hasFilesystem = false;
    QStringList mountPoints;
    QString partitionType;   // GPT GUID / MBR type, lowercased
    bool hasEncrypted = false;   // a LUKS / BitLocker container
    QString cleartextDevice;     // object path of its opened filesystem, "/" while locked
};

void onGioVolumeMounted(GObject *sourceObject, GAsyncResult *result, gpointer userData)
{
    std::unique_ptr<GioOperationContext> context(
        static_cast<GioOperationContext *>(userData));
    if (!context || !context->model)
        return;

    auto *model = context->model.data();
    GError *error = nullptr;
    if (!g_volume_mount_finish(G_VOLUME(sourceObject), result, &error)) {
        const QString err = error ? QString::fromUtf8(error->message).trimmed()
                                  : DeviceModel::tr("Unknown error");
        if (error)
            g_error_free(error);
        emit model->mountError(friendlyGioActionError(QStringLiteral("mount"),
                                                      context->label, err));
        return;
    }

    QString mountPoint;
    GMount *mount = g_volume_get_mount(G_VOLUME(sourceObject));
    if (mount) {
        GFile *location = g_mount_get_default_location(mount);
        if (!location)
            location = g_mount_get_root(mount);
        mountPoint = uriFromGFile(location);
        if (location)
            g_object_unref(location);
        g_object_unref(mount);
    }

    if (mountPoint.isEmpty()) {
        GFile *activationRoot = g_volume_get_activation_root(G_VOLUME(sourceObject));
        mountPoint = uriFromGFile(activationRoot);
        if (activationRoot)
            g_object_unref(activationRoot);
    }

    model->refresh();
    emit model->deviceMounted(mountPoint);
}

void onGioMountUnmounted(GObject *sourceObject, GAsyncResult *result, gpointer userData)
{
    std::unique_ptr<GioOperationContext> context(
        static_cast<GioOperationContext *>(userData));
    if (!context || !context->model)
        return;

    auto *model = context->model.data();
    GError *error = nullptr;
    if (!g_mount_unmount_with_operation_finish(G_MOUNT(sourceObject), result, &error)) {
        const QString err = error ? QString::fromUtf8(error->message).trimmed()
                                  : DeviceModel::tr("Unknown error");
        if (error)
            g_error_free(error);
        emit model->mountError(friendlyGioActionError(QStringLiteral("unmount"),
                                                      context->label, err));
        return;
    }

    model->refresh();
}

} // namespace

// Without gvfs-mtp nothing on the GIO side reports an Android phone, so it
// would just be missing from the sidebar. libmtp's udev rules tag the phone
// with ID_MTP_DEVICE=1 regardless, so list it from the udev database as an
// entry that only explains what to install.
void DeviceModel::appendUnbrowsableMtpDevices()
{
    if (mtpBackendAvailable())
        return;

    const QDir udevData(kUdevDataDir);
    for (const QString &fileName : udevUsbDeviceFiles()) {
        QFile file(udevData.filePath(fileName));
        if (!file.open(QIODevice::ReadOnly))
            continue;
        QHash<QString, QString> props;
        for (const QByteArray &line : file.readAll().split('\n')) {
            if (!line.startsWith("E:"))
                continue;
            const int eq = line.indexOf('=');
            if (eq > 2)
                props.insert(QString::fromUtf8(line.mid(2, eq - 2)),
                             QString::fromUtf8(line.mid(eq + 1)));
        }
        if (props.value(QStringLiteral("ID_MTP_DEVICE")) != QLatin1String("1"))
            continue;

        QString name = props.value(QStringLiteral("ID_MODEL")).replace(u'_', u' ').trimmed();
        const QString vendor = props.value(QStringLiteral("ID_VENDOR")).replace(u'_', u' ').trimmed();
        if (!vendor.isEmpty() && !name.startsWith(vendor, Qt::CaseInsensitive))
            name = vendor + u' ' + name;
        if (name.isEmpty())
            name = QStringLiteral("Android Phone");

        m_devices.append({name, QStringLiteral("mtp-missing:") + fileName, QString(),
                          QStringLiteral("mtp"), 0, 0, 0, true, false,
                          QString(), DeviceBackend::MtpMissing, nullptr, nullptr});
    }
}

// Hotplug for the entries above: udisks and the GIO monitors stay silent
// for an MTP phone. udev writes a device's db file atomically once its rules
// (ID_MTP_DEVICE included) have run and deletes it on removal, so the db
// directory is race-free where /dev/bus/usb is not. It also churns on every
// unrelated uevent, so only a change in the set of USB devices refreshes.
void DeviceModel::setupMtpWatcher()
{
    if (mtpBackendAvailable() || !m_usbWatcher.addPath(kUdevDataDir))
        return;
    m_usbDeviceFiles = udevUsbDeviceFiles();
    connect(&m_usbWatcher, &QFileSystemWatcher::directoryChanged, this, [this]() {
        QStringList files = udevUsbDeviceFiles();
        if (files == m_usbDeviceFiles)
            return;
        m_usbDeviceFiles = std::move(files);
        scheduleRefresh();
    });
}

void DeviceModel::scheduleRefresh()
{
    m_refreshTimer.start();
}

// Ask UDisks2 for everything it knows about. Returns a{oa{sa{sv}}}:
//   { object_path → { interface_name → { property_name → value } } }
static QDBusMessage managedObjectsCall()
{
    return QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.UDisks2"),
        QStringLiteral("/org/freedesktop/UDisks2"),
        QStringLiteral("org.freedesktop.DBus.ObjectManager"),
        QStringLiteral("GetManagedObjects"));
}

void DeviceModel::refresh()
{
    m_refreshTimer.stop();
    ++m_refreshGeneration;
    applyUDisksReply(QDBusConnection::systemBus().call(managedObjectsCall(), QDBus::Block, 3000));
}

// The scheduled refresh (the first one after startup, and every device
// event) does not wait on UDisks: a slow or restarting udisksd used to hold
// the GUI thread for up to the 3 s timeout. A reply that arrives after a
// newer refresh started is dropped.
void DeviceModel::refreshAsync()
{
    m_refreshTimer.stop();
    const quint64 generation = ++m_refreshGeneration;
    auto *watcher = new QDBusPendingCallWatcher(
        QDBusConnection::systemBus().asyncCall(managedObjectsCall(), 3000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, generation]() {
        watcher->deleteLater();
        if (generation == m_refreshGeneration)
            applyUDisksReply(watcher->reply());
    });
}

void DeviceModel::applyUDisksReply(const QDBusMessage &reply)
{
    beginResetModel();
    clearDevices();

    QHash<QString, DriveInfo> drives;
    QHash<QString, BlockInfo> blocks;

    if (reply.type() != QDBusMessage::ReplyMessage) {
        qWarning() << "DeviceModel: UDisks2 GetManagedObjects failed:"
                   << reply.errorMessage();
    } else {
        const QDBusArgument outer = reply.arguments().constFirst().value<QDBusArgument>();
        outer.beginMap();
        while (!outer.atEnd()) {
            outer.beginMapEntry();
            QDBusObjectPath objectPath;
            outer >> objectPath;

            // Inner map: { interface_name → { property_name → value } }
            outer.beginMap();
            while (!outer.atEnd()) {
                outer.beginMapEntry();
                QString interfaceName;
                QVariantMap properties;
                outer >> interfaceName >> properties;
                outer.endMapEntry();

                const QString path = objectPath.path();

                if (interfaceName == QLatin1String("org.freedesktop.UDisks2.Drive")) {
                    DriveInfo &d = drives[path];
                    d.removable = properties.value(QStringLiteral("Removable")).toBool();
                    d.connectionBus = properties.value(QStringLiteral("ConnectionBus")).toString();
                } else if (interfaceName == QLatin1String("org.freedesktop.UDisks2.Block")) {
                    BlockInfo &b = blocks[path];
                    b.device = cstrFromBytes(properties.value(QStringLiteral("Device")).toByteArray());
                    b.idLabel = properties.value(QStringLiteral("IdLabel")).toString();
                    b.idType = properties.value(QStringLiteral("IdType")).toString();
                    b.hintIgnore = properties.value(QStringLiteral("HintIgnore")).toBool();
                    b.size = properties.value(QStringLiteral("Size")).toLongLong();
                    b.drivePath = properties.value(QStringLiteral("Drive"))
                                      .value<QDBusObjectPath>().path();
                } else if (interfaceName == QLatin1String("org.freedesktop.UDisks2.Filesystem")) {
                    BlockInfo &b = blocks[path];
                    b.hasFilesystem = true;
                    b.mountPoints = parseMountPoints(
                        properties.value(QStringLiteral("MountPoints")));
                } else if (interfaceName == QLatin1String("org.freedesktop.UDisks2.Partition")) {
                    BlockInfo &b = blocks[path];
                    b.partitionType = properties.value(QStringLiteral("Type"))
                                          .toString().toLower();
                } else if (interfaceName == QLatin1String("org.freedesktop.UDisks2.Encrypted")) {
                    BlockInfo &b = blocks[path];
                    b.hasEncrypted = true;
                    b.cleartextDevice = properties.value(QStringLiteral("CleartextDevice"))
                                            .value<QDBusObjectPath>().path();
                }
            }
            outer.endMap();
            outer.endMapEntry();
        }
        outer.endMap();
    }

    static const QString kEfiGuid = QStringLiteral("c12a7328-f81f-11d2-ba4b-00a098cb80e7");

    for (auto it = blocks.constBegin(); it != blocks.constEnd(); ++it) {
        const BlockInfo &b = it.value();

        if (b.hintIgnore)
            continue;
        if (b.idType.isEmpty() || b.idType == QLatin1String("swap"))
            continue;
        if (isVirtual(b.idType))
            continue;
        if (b.device.startsWith(QLatin1String("/dev/loop")) ||
            b.device.startsWith(QLatin1String("/dev/zram")))
            continue;
        if (b.partitionType == kEfiGuid)
            continue;
        // An unlocked container: its opened filesystem is listed in its place.
        const bool locked = b.hasEncrypted
            && (b.cleartextDevice.isEmpty() || b.cleartextDevice == QLatin1String("/"));
        if (b.hasEncrypted && !locked)
            continue;

        const bool mounted = !b.mountPoints.isEmpty();
        const QString mountPoint = mounted ? b.mountPoints.constFirst() : QString();

        if (mounted && (mountPoint.startsWith(QLatin1String("/boot")) ||
                        mountPoint.startsWith(QLatin1String("/snap")) ||
                        mountPoint.startsWith(QLatin1String("/nix")) ||
                        mountPoint.startsWith(QLatin1String("/efi"))))
            continue;

        const DriveInfo drive = drives.value(b.drivePath);
        const bool removable = drive.removable
            || drive.connectionBus == QLatin1String("usb")
            || drive.connectionBus == QLatin1String("sdio");

        // Without a label, an automatic mount point is named after the UUID
        // ("E79B-1256"), and an unmounted device only has its kernel name
        // ("nvme1n1p3"): say what it is instead.
        QString name;
        const QString mountName = mountPoint.section(QLatin1Char('/'), -1);
        if (!b.idLabel.isEmpty())
            name = b.idLabel;
        else if (mounted && mountPoint == QLatin1String("/"))
            name = QStringLiteral("/");
        else if (mounted && !looksLikeVolumeId(mountName))
            name = mountName;
        else
            name = fallbackName(b.size, b.idType);

        qint64 total = 0;
        qint64 free = 0;
        int usage = 0;
        if (mounted) {
            // Inside a Flatpak the sandbox's `/` is a tmpfs runtime
            // overlay, not the host root. With --filesystem=host the host
            // file system is exposed under /run/host as individual bind
            // mounts (/run/host/usr, /run/host/etc, /run/host/var, etc.).
            // Note: /run/host itself is the tmpfs, so we cannot just stat
            // it — we have to stat one of the sub-mounts that lives on
            // the host root partition.
            //
            // Strategy: try the mount point directly first (works for
            // /home, /tmp, /opt, /media, /mnt, /run/media which are bind
            // mounted at the same path). If that fails or gives bogus
            // numbers and we're in Flatpak, fall back to a host-side
            // probe. For "/" specifically, /run/host/usr is the safest
            // bet — every distro has /usr on the root partition.
            const bool inFlatpak = QFile::exists(QStringLiteral("/.flatpak-info"));
            QStorageInfo storage(mountPoint);
            if (inFlatpak && (!storage.isValid() || storage.bytesTotal() == 0
                              || storage.device() == QByteArrayLiteral("tmpfs"))) {
                QStringList probes;
                if (mountPoint == QLatin1String("/")) {
                    probes << QStringLiteral("/run/host/usr")
                           << QStringLiteral("/run/host/etc");
                } else {
                    probes << QStringLiteral("/run/host") + mountPoint;
                }
                for (const QString &probe : std::as_const(probes)) {
                    if (!QFileInfo(probe).exists())
                        continue;
                    QStorageInfo s(probe);
                    if (s.isValid() && s.bytesTotal() > 0
                        && s.device() != QByteArrayLiteral("tmpfs")) {
                        storage = s;
                        break;
                    }
                }
            }
            if (storage.isValid()) {
                total = storage.bytesTotal();
                free = storage.bytesAvailable();
                usage = usagePercentFor(total, free);
            }
        } else {
            total = b.size;
        }

        m_devices.append({name, b.device, mountPoint, b.idType.toLower(),
                          total, free, usage, removable, mounted,
                          QString(), DeviceBackend::UDisks2, nullptr, nullptr, locked});
    }

    QStringList fuseToProbe;
    const QHash<QString, QString> fuseMountTypes = userFuseMountTypes();
    GVolumeMonitor *volumeMonitor = m_volumeMonitor ? m_volumeMonitor : g_volume_monitor_get();
    if (volumeMonitor) {
        QList<DeviceEntry> gioDevices;
        QSet<QString> seenMobileDevices;
        QSet<QString> afcRootUris;
        QHash<QString, QString> preferredNamesByUdid;
        const bool canUseAfc = afcBackendAvailable();

        GList *mounts = g_volume_monitor_get_mounts(volumeMonitor);
        for (GList *it = mounts; it; it = it->next) {
            GMount *mount = G_MOUNT(it->data);
            if (!mount || g_mount_is_shadowed(mount))
                continue;

            GFile *location = g_mount_get_default_location(mount);
            if (!location)
                location = g_mount_get_root(mount);

            const QString uri = uriFromGFile(location);
            const QString scheme = schemeFromUri(uri);

            // Cloud and network folders mounted with FUSE (rclone, sshfs, ...): no
            // block device, so UDisks2 never reports them; GIO lists them as mounts
            // without a volume.  Their size is what the filesystem reports -- for an
            // rclone remote, the account's storage quota.
            if (scheme == QLatin1String("file") && location) {
                const QString path = qStringFromGChar(g_file_get_path(location));
                GVolume *volume = g_mount_get_volume(mount);
                const bool hasVolume = volume != nullptr;
                if (volume)
                    g_object_unref(volume);
                const QString fsType = fuseMountTypes.value(path);
                if (!hasVolume && isUserFuseMount(fsType, path, QDir::homePath())
                    && !seenMobileDevices.contains(uri)) {
                    seenMobileDevices.insert(uri);
                    // statfs on a FUSE mount waits for its daemon, which can hang
                    // (11-20: a wedged Filen rclone): the size comes from a probe off
                    // this thread; meanwhile the last known one.
                    const FuseUsage known = m_fuseUsage.value(path);
                    const qint64 total = known.total;
                    const qint64 free = known.free;
                    const int usage = usagePercentFor(total, free);
                    fuseToProbe.append(path);
                    QString name = qStringFromGChar(g_mount_get_name(mount));
                    if (name.isEmpty())
                        name = QFileInfo(path).fileName();
                    gioDevices.append({name, uri, path, fsType,
                                       total, free, usage, true, true,
                                       QString(), DeviceBackend::Gio, nullptr,
                                       G_MOUNT(g_object_ref(mount))});
                }
                g_object_unref(location);
                continue;
            }

            if (!isMobileDeviceScheme(scheme)) {
                if (location)
                    g_object_unref(location);
                continue;
            }

            QString name = qStringFromGChar(g_mount_get_name(mount));
            const QString udid = mobileUdidFromUri(uri);
            if (!udid.isEmpty() && !name.isEmpty())
                preferredNamesByUdid.insert(udid, name);

            if (scheme == QLatin1String("afc") && !udid.isEmpty()
                && !authorityFromUri(uri).contains(QLatin1String(":3"))) {
                afcRootUris.insert(buildAfcUri(udid));
            }

            const QString key = !uri.isEmpty()
                ? uri
                : fallbackGioDeviceKey(QStringLiteral("gio-mount"), name,
                                       qStringFromGChar(g_mount_get_uuid(mount)),
                                       reinterpret_cast<quintptr>(mount));
            if (seenMobileDevices.contains(key)) {
                if (location)
                    g_object_unref(location);
                continue;
            }
            seenMobileDevices.insert(key);

            qint64 total = 0;
            qint64 free = 0;
            int usage = 0;

            GDrive *drive = g_mount_get_drive(mount);
            const bool removable = isRemovableDrive(drive) || uri.startsWith(QLatin1String("afc://"))
                || uri.startsWith(QLatin1String("mtp://"));
            if (drive)
                g_object_unref(drive);

            if (location)
                g_object_unref(location);

            if (name.isEmpty())
                name = QStringLiteral("Mobile Device");

            gioDevices.append({name, key, uri, scheme,
                               total, free, usage, removable, true,
                               QString(), DeviceBackend::Gio, nullptr,
                               G_MOUNT(g_object_ref(mount))});
        }
        g_list_free_full(mounts, g_object_unref);

        GList *volumes = g_volume_monitor_get_volumes(volumeMonitor);
        for (GList *it = volumes; it; it = it->next) {
            GVolume *volume = G_VOLUME(it->data);
            if (!volume)
                continue;

            GMount *mounted = g_volume_get_mount(volume);
            if (mounted) {
                g_object_unref(mounted);
                continue;
            }

            GFile *activationRoot = g_volume_get_activation_root(volume);
            const QString uri = uriFromGFile(activationRoot);
            const QString scheme = schemeFromUri(uri);
            const QString udid = mobileUdidFromUri(uri);
            const QString volumeClass = qStringFromGChar(
                g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_CLASS));
            const QString unixDevice = qStringFromGChar(
                g_volume_get_identifier(volume, G_VOLUME_IDENTIFIER_KIND_UNIX_DEVICE));

            const bool looksLikeRemoteMobileDevice = isMobileDeviceScheme(scheme)
                || (unixDevice.isEmpty() && volumeClass == QLatin1String("device"));
            if (!looksLikeRemoteMobileDevice) {
                if (activationRoot)
                    g_object_unref(activationRoot);
                continue;
            }

            QString name = qStringFromGChar(g_volume_get_name(volume));
            if (!udid.isEmpty() && !name.isEmpty())
                preferredNamesByUdid.insert(udid, name);

            const QString key = !uri.isEmpty()
                ? uri
                : fallbackGioDeviceKey(QStringLiteral("gio-volume"), name,
                                       qStringFromGChar(g_volume_get_uuid(volume)),
                                       reinterpret_cast<quintptr>(volume));
            if (seenMobileDevices.contains(key)) {
                if (activationRoot)
                    g_object_unref(activationRoot);
                continue;
            }
            seenMobileDevices.insert(key);

            if (activationRoot)
                g_object_unref(activationRoot);

            if (name.isEmpty())
                name = QStringLiteral("Mobile Device");

            gioDevices.append({name, key, QString(), scheme,
                               0, 0, 0, true, false,
                               QString(), DeviceBackend::Gio,
                               G_VOLUME(g_object_ref(volume)), nullptr});
        }
        g_list_free_full(volumes, g_object_unref);

        for (auto it = preferredNamesByUdid.constBegin(); canUseAfc && it != preferredNamesByUdid.constEnd(); ++it) {
            const QString udid = it.key();
            const QString rootUri = buildAfcUri(udid);
            if (rootUri.isEmpty() || seenMobileDevices.contains(rootUri))
                continue;

            seenMobileDevices.insert(rootUri);
            afcRootUris.insert(rootUri);

            QString name = it.value().trimmed();
            if (name.isEmpty())
                name = QStringLiteral("iPhone");

            gioDevices.append({name, rootUri, QString(), QStringLiteral("afc"),
                               0, 0, 0, true, false,
                               buildAfcUri(udid, 3), DeviceBackend::Gio, nullptr, nullptr});
        }

        for (const DeviceEntry &device : std::as_const(gioDevices)) {
            const QString mobileUri = device.mountPoint.isEmpty() ? device.devicePath : device.mountPoint;
            const QString udid = mobileUdidFromUri(mobileUri);
            if (schemeFromUri(mobileUri) == QLatin1String("afc")
                && authorityFromUri(mobileUri).contains(QLatin1String(":3"))
                && !udid.isEmpty() && afcRootUris.contains(buildAfcUri(udid))) {
                continue;
            }
            if (schemeFromUri(mobileUri) == QLatin1String("gphoto2")
                && canUseAfc && !udid.isEmpty() && afcRootUris.contains(buildAfcUri(udid))) {
                continue;
            }
            m_devices.append(device);
        }

        if (volumeMonitor != m_volumeMonitor)
            g_object_unref(volumeMonitor);
    }

    appendUnbrowsableMtpDevices();

    std::sort(m_devices.begin(), m_devices.end(),
              [](const DeviceEntry &a, const DeviceEntry &b) {
                  if (a.removable != b.removable)
                      return a.removable;
                  return a.devicePath < b.devicePath;
              });

    endResetModel();

    for (const QString &mountPoint : std::as_const(fuseToProbe))
        probeFuseUsage(mountPoint);
}

void DeviceModel::probeFuseUsage(const QString &mountPoint)
{
    if (m_fuseProbesPending.contains(mountPoint))
        return;   // the last one has not answered: this mount may hang
    m_fuseProbesPending.insert(mountPoint);

    // A plain detached thread, not QtConcurrent: Qt waits for its global pool at
    // exit, and a probe stuck in a dead FUSE daemon would then hang the quit.
    const std::shared_ptr<FuseProbeContext> ctx = m_fuseProbeContext;
    std::thread([ctx, mountPoint]() {
        const QStorageInfo storage(mountPoint);
        qint64 total = 0;
        qint64 free = 0;
        if (storage.isValid() && storage.rootPath() == mountPoint) {
            total = storage.bytesTotal();
            free = storage.bytesAvailable();
        }
        QMutexLocker locker(&ctx->mutex);
        if (ctx->model) {
            QMetaObject::invokeMethod(ctx->model, [ctx, mountPoint, total, free]() {
                if (ctx->model)
                    ctx->model->applyFuseUsage(mountPoint, total, free);
            }, Qt::QueuedConnection);
        }
    }).detach();
}

void DeviceModel::applyFuseUsage(const QString &mountPoint, qint64 total, qint64 free)
{
    m_fuseProbesPending.remove(mountPoint);
    m_fuseUsage.insert(mountPoint, {total, free});
    for (int i = 0; i < m_devices.size(); ++i) {
        DeviceEntry &dev = m_devices[i];
        if (dev.backend != DeviceBackend::Gio || dev.mountPoint != mountPoint)
            continue;
        dev.totalSize = total;
        dev.freeSpace = free;
        dev.usagePercent = usagePercentFor(total, free);
        const QModelIndex idx = index(i);
        emit dataChanged(idx, idx, {TotalSizeRole, FreeSpaceRole, UsagePercentRole});
    }
}

int DeviceModel::usagePercentFor(qint64 total, qint64 free)
{
    if (total <= 0)
        return 0;
    const qint64 clampedFree = qBound(qint64(0), free, total);
    return qBound(0, static_cast<int>(100.0 * static_cast<double>(total - clampedFree) / static_cast<double>(total)), 100);
}

// Map a /dev/<basename> path to its UDisks2 object path. D-Bus object paths
// only allow [A-Za-z0-9_], so UDisks2 escapes every other byte as "_xx"
// (lowercase hex, see udisks_safe_append_to_object_path()). Plain partitions
// (sdXY, nvmeXnYpZ, mmcblkXpY) pass through unchanged; device-mapper / LUKS
// nodes need the escaping, e.g. dm-1 -> dm_2d1.
static QString udisksObjectPathFor(const QString &devicePath)
{
    QString path = QStringLiteral("/org/freedesktop/UDisks2/block_devices/");
    const QByteArray name = QFileInfo(devicePath).fileName().toUtf8();
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '_')
            path += QLatin1Char(ch);
        else
            path += QStringLiteral("_%1").arg(c, 2, 16, QLatin1Char('0'));
    }
    return path;
}

// UDisks2 returns "Not authorized to perform operation" when polkit refuses
// the call — in practice this is almost always because no polkit
// authentication agent is running in the user's session (polkitd itself is
// running, but it has no UI to prompt for the password). Fixed / internal
// partitions require admin auth, so mount/unmount on those fails silently.
static bool isPolkitAuthError(const QString &err)
{
    return err.contains(QStringLiteral("Not authorized"), Qt::CaseInsensitive);
}

static QString polkitAgentHint()
{
    return DeviceModel::tr(
        "No polkit authentication agent is running. Start one in your session "
        "(e.g. hyprpolkitagent, polkit-gnome, or polkit-kde-authentication-agent-1) "
        "and try again.");
}

void DeviceModel::unmount(int index)
{
    if (index < 0 || index >= m_devices.size())
        return;

    const DeviceEntry &dev = m_devices.at(index);
    if (!dev.mounted)
        return;

    const QString label = dev.deviceName;

    // A FUSE mount is the user's own: fusermount takes it down without polkit,
    // which GIO's generic unmount (umount) cannot do for it.
    if (dev.backend == DeviceBackend::Gio && isUserFuseMount(dev.fsType, dev.mountPoint, QDir::homePath())) {
        unmountFuse(dev.mountPoint, label);
        return;
    }

    if (dev.backend == DeviceBackend::Gio) {
        if (!dev.gioMount) {
            refresh();
            return;
        }

        auto *context = new GioOperationContext{QPointer<DeviceModel>(this), label};
        g_mount_unmount_with_operation(dev.gioMount,
                                       G_MOUNT_UNMOUNT_NONE,
                                       nullptr,
                                       nullptr,
                                       onGioMountUnmounted,
                                       context);
        return;
    }

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.UDisks2"),
        udisksObjectPathFor(dev.devicePath),
        QStringLiteral("org.freedesktop.UDisks2.Filesystem"),
        QStringLiteral("Unmount"));
    msg << QVariant::fromValue(QVariantMap{});

    QDBusPendingCall pending = QDBusConnection::systemBus().asyncCall(msg);
    auto *watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, label]() {
        QDBusPendingReply<> reply = *watcher;
        if (reply.isError()) {
            const QString err = reply.error().message();
            qWarning() << "UDisks2 Unmount failed:" << err;
            QString friendly = isPolkitAuthError(err)
                ? tr("Could not unmount %1: %2").arg(label, polkitAgentHint())
                : tr("Could not unmount %1: %2").arg(label, err);
            emit mountError(friendly);
        } else {
            refresh();
        }
        watcher->deleteLater();
    });
}

bool DeviceModel::isUserFuseMount(const QString &fsType, const QString &path, const QString &home)
{
    if (fsType != QLatin1String("fuse") && !fsType.startsWith(QLatin1String("fuse.")))
        return false;
    // The desktop's own FUSE helpers live under /run/user anyway; name them so
    // a home-relocated runtime dir cannot turn them into "devices".
    if (fsType == QLatin1String("fuse.portal") || fsType == QLatin1String("fuse.gvfsd-fuse"))
        return false;
    if (home.isEmpty() || home == QLatin1String("/"))
        return false;
    const QString prefix = home.endsWith(QLatin1Char('/')) ? home : home + QLatin1Char('/');
    return path.startsWith(prefix) && path.length() > prefix.length();
}

bool DeviceModel::isUserUnmountable(const QString &mountPoint, bool gioBackend)
{
    if (mountPoint.isEmpty() || mountPoint == QLatin1String("/"))
        return false;
    return gioBackend
        || mountPoint.startsWith(QLatin1String("/run/media/"))
        || mountPoint.startsWith(QLatin1String("/media/"));
}

void DeviceModel::unmountFuse(const QString &mountPoint, const QString &label)
{
    QString tool = QStandardPaths::findExecutable(QStringLiteral("fusermount3"),
                                                  {QStringLiteral("/run/wrappers/bin")});
    if (tool.isEmpty())
        tool = QStandardPaths::findExecutable(QStringLiteral("fusermount3"));
    if (tool.isEmpty())
        tool = QStandardPaths::findExecutable(QStringLiteral("fusermount"));
    if (tool.isEmpty()) {
        emit mountError(tr("Could not unmount %1: fusermount3 is not installed").arg(label));
        return;
    }

    auto *process = new QProcess(this);
    connect(process, &QProcess::errorOccurred, this,
            [this, process, label](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            emit mountError(tr("Could not unmount %1: %2").arg(label, process->errorString()));
            process->deleteLater();
        }
    });
    connect(process, &QProcess::finished, this,
            [this, process, label](int exitCode, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit || exitCode != 0) {
            const QString err = QString::fromLocal8Bit(process->readAllStandardError()).trimmed();
            emit mountError(tr("Could not unmount %1: %2")
                                .arg(label, err.isEmpty() ? tr("fusermount failed") : err));
        }
        refresh();
        process->deleteLater();
    });
    process->start(tool, {QStringLiteral("-u"), mountPoint});
}

void DeviceModel::mount(int index)
{
    if (index < 0 || index >= m_devices.size())
        return;

    const DeviceEntry entry = m_devices.at(index);
    if (entry.backend == DeviceBackend::MtpMissing)
        return; // the sidebar shows the install hint instead
    const QString fsType = entry.fsType;
    const QString label = entry.deviceName;

    if (entry.backend == DeviceBackend::Gio) {
        const QString mountUri = entry.mountPoint.isEmpty() ? entry.devicePath : entry.mountPoint;

        if (!entry.gioVolume) {
            if (QUrl(mountUri).scheme().isEmpty()) {
                refresh();
                return;
            }

            auto *primary = new QProcess(this);
            connect(primary,
                    qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                    this,
                    [this, primary, mountUri, alternateUri = entry.alternateMountPoint, label]
                    (int exitCode, QProcess::ExitStatus) {
                const QString err = QString::fromUtf8(primary->readAllStandardError()).trimmed();
                primary->deleteLater();

                if (exitCode != 0) {
                    emit mountError(friendlyGioActionError(
                        QStringLiteral("mount"), label,
                        err.isEmpty() ? tr("gio mount failed") : err));
                    return;
                }

                if (!alternateUri.isEmpty() && alternateUri != mountUri) {
                    auto *secondary = new QProcess(this);
                    connect(secondary,
                            qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                            this, [this, secondary, mountUri](int, QProcess::ExitStatus) {
                        secondary->deleteLater();
                        refresh();
                        emit deviceMounted(mountUri);
                    });
                    connect(secondary, &QProcess::errorOccurred,
                            this, [this, secondary, mountUri](QProcess::ProcessError) {
                        secondary->deleteLater();
                        refresh();
                        emit deviceMounted(mountUri);
                    });
                    secondary->start(QStringLiteral("gio"),
                                     {QStringLiteral("mount"), alternateUri});
                    return;
                }

                refresh();
                emit deviceMounted(mountUri);
            });
            connect(primary, &QProcess::errorOccurred, this,
                    [this, primary, label](QProcess::ProcessError) {
                const QString err = primary->errorString();
                primary->deleteLater();
                emit mountError(friendlyGioActionError(
                    QStringLiteral("mount"), label,
                    err.isEmpty() ? tr("gio mount failed") : err));
            });
            primary->start(QStringLiteral("gio"),
                           {QStringLiteral("mount"), mountUri});
            return;
        }

        auto *context = new GioOperationContext{QPointer<DeviceModel>(this), label};
        g_volume_mount(entry.gioVolume,
                       G_MOUNT_MOUNT_NONE,
                       nullptr,
                       nullptr,
                       onGioVolumeMounted,
                       context);
        return;
    }

    const QString devicePath = entry.devicePath;

    // A locked LUKS / BitLocker container has no filesystem to mount yet:
    // Filesystem.Mount could only fail.  Ask for its passphrase; unlock()
    // then mounts what it holds.
    if (entry.encrypted) {
        emit unlockRequested(devicePath, label);
        return;
    }

    mountUDisksFilesystem(udisksObjectPathFor(devicePath), fsType, label);
}

void DeviceModel::cancelUnlock(const QString &devicePath)
{
    if (m_unlockingDevices.contains(devicePath))
        m_canceledUnlocks.insert(devicePath);
}

void DeviceModel::unlock(const QString &devicePath, const QString &passphrase)
{
    if (m_unlockingDevices.contains(devicePath))
        return;

    QString label = QFileInfo(devicePath).fileName();
    for (const DeviceEntry &entry : std::as_const(m_devices)) {
        if (entry.devicePath == devicePath) {
            label = entry.deviceName;
            break;
        }
    }

    m_unlockingDevices.insert(devicePath);
    m_canceledUnlocks.remove(devicePath);

    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.UDisks2"),
        udisksObjectPathFor(devicePath),
        QStringLiteral("org.freedesktop.UDisks2.Encrypted"),
        QStringLiteral("Unlock"));
    msg << passphrase << QVariant::fromValue(QVariantMap{});

    QDBusPendingCall pending = QDBusConnection::systemBus().asyncCall(msg, 300000);
    auto *watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, devicePath, label]() {
        watcher->deleteLater();
        m_unlockingDevices.remove(devicePath);
        const bool wasCanceled = m_canceledUnlocks.remove(devicePath);
        QDBusPendingReply<QDBusObjectPath> reply = *watcher;
        if (reply.isError()) {
            if (wasCanceled)
                return;
            const QString err = reply.error().message();
            QString friendly;
            if (isWrongPassphraseError(err))
                friendly = tr("Wrong passphrase. Try again.");
            else if (isPolkitAuthError(err))
                friendly = tr("Could not unlock %1: %2").arg(label, polkitAgentHint());
            else
                friendly = tr("Could not unlock %1: %2").arg(label, err);
            emit unlockFailed(devicePath, friendly);
            return;
        }
        refreshAsync();
        if (wasCanceled)
            return;
        emit deviceUnlocked(devicePath);
        probeAndMountUnlockedObject(reply.value().path(), label);
    });
}

void DeviceModel::probeAndMountUnlockedObject(const QString &objectPath, const QString &fallbackLabel)
{
    QDBusMessage introspectMsg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.UDisks2"),
        objectPath,
        QStringLiteral("org.freedesktop.DBus.Introspectable"),
        QStringLiteral("Introspect"));
    QDBusPendingCall introspectPending = QDBusConnection::systemBus().asyncCall(introspectMsg, 10000);
    auto *introspectWatcher = new QDBusPendingCallWatcher(introspectPending, this);
    connect(introspectWatcher, &QDBusPendingCallWatcher::finished, this,
            [this, introspectWatcher, objectPath, fallbackLabel]() {
        introspectWatcher->deleteLater();
        QDBusPendingReply<QString> xmlReply = *introspectWatcher;
        if (!xmlReply.isError()
            && !xmlReply.value().contains(QStringLiteral("org.freedesktop.UDisks2.Filesystem"))) {
            // Cleartext device holds LVM, partition table, swap, etc. (not directly mountable).
            refreshAsync();
            return;
        }

        QDBusMessage propsMsg = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.UDisks2"),
            objectPath,
            QStringLiteral("org.freedesktop.DBus.Properties"),
            QStringLiteral("GetAll"));
        propsMsg << QStringLiteral("org.freedesktop.UDisks2.Block");
        QDBusPendingCall propsPending = QDBusConnection::systemBus().asyncCall(propsMsg, 10000);
        auto *propsWatcher = new QDBusPendingCallWatcher(propsPending, this);
        connect(propsWatcher, &QDBusPendingCallWatcher::finished, this,
                [this, propsWatcher, objectPath, fallbackLabel]() {
            propsWatcher->deleteLater();
            QString fsType;
            QString label = fallbackLabel;
            QDBusPendingReply<QVariantMap> propsReply = *propsWatcher;
            if (!propsReply.isError()) {
                const QVariantMap props = propsReply.value();
                fsType = props.value(QStringLiteral("IdType")).toString().toLower();
                const QString idLabel = props.value(QStringLiteral("IdLabel")).toString();
                if (!idLabel.isEmpty())
                    label = idLabel;
            }
            mountUDisksFilesystem(objectPath, fsType, label);
        });
    });
}

void DeviceModel::mountUDisksFilesystem(const QString &objectPath, const QString &fsType,
                                        const QString &label)
{
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.UDisks2"),
        objectPath,
        QStringLiteral("org.freedesktop.UDisks2.Filesystem"),
        QStringLiteral("Mount"));
    msg << QVariant::fromValue(QVariantMap{});

    QDBusPendingCall pending = QDBusConnection::systemBus().asyncCall(msg, 300000);
    auto *watcher = new QDBusPendingCallWatcher(pending, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, fsType, label]() {
        QDBusPendingReply<QString> reply = *watcher;
        if (reply.isError()) {
            const QString err = reply.error().message();
            qWarning() << "UDisks2 Mount failed:" << err;

            QString friendly;
            const bool helperMissing = err.contains(
                QStringLiteral("missing codepage or helper"), Qt::CaseInsensitive)
                || err.contains(QStringLiteral("wrong fs type"), Qt::CaseInsensitive);
            const bool dirtyNtfs = err.contains(
                QStringLiteral("unsafe mount"), Qt::CaseInsensitive)
                || err.contains(QStringLiteral("hibernated"), Qt::CaseInsensitive)
                || err.contains(QStringLiteral("fast-restart"), Qt::CaseInsensitive);
            const bool isNtfs = fsType == QLatin1String("ntfs")
                || fsType == QLatin1String("ntfs3");

            if (isPolkitAuthError(err)) {
                friendly = tr("Could not mount %1: %2").arg(label, polkitAgentHint());
            } else if (isNtfs && dirtyNtfs) {
                friendly = tr("Could not mount %1: the NTFS volume is in an unsafe "
                              "state (Windows Fast Startup or hibernation). Boot into "
                              "Windows and fully shut down, or disable Fast Startup.")
                               .arg(label);
            } else if (isNtfs && helperMissing) {
                friendly = tr("Could not mount %1: the NTFS mount helper is missing. "
                              "Install it on the host with 'sudo apt install ntfs-3g' "
                              "(Debian/Ubuntu) or 'sudo pacman -S ntfs-3g' (Arch).")
                               .arg(label);
            } else if (helperMissing) {
                friendly = tr("Could not mount %1: the filesystem type (%2) is not "
                              "supported by the kernel or the mount helper is missing.")
                               .arg(label, fsType.isEmpty() ? tr("unknown") : fsType);
            } else {
                friendly = tr("Could not mount %1: %2").arg(label, err);
            }
            emit mountError(friendly);
        } else {
            const QString mountPath = reply.value();
            refresh();
            emit deviceMounted(mountPath);
        }
        watcher->deleteLater();
    });
}

int DeviceModel::rowCount(const QModelIndex &) const
{
    return m_devices.size();
}

QVariant DeviceModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_devices.size())
        return {};

    const auto &d = m_devices.at(index.row());
    switch (role) {
    case DeviceNameRole:   return d.deviceName;
    case DevicePathRole:   return d.devicePath;
    case MountPointRole:   return d.mountPoint;
    case TotalSizeRole:    return d.totalSize;
    case FreeSpaceRole:    return d.freeSpace;
    case UsagePercentRole: return d.usagePercent;
    case RemovableRole:    return d.removable;
    case MountedRole:      return d.mounted;
    case BackendRole:
        switch (d.backend) {
        case DeviceBackend::Gio:        return QStringLiteral("gio");
        case DeviceBackend::MtpMissing: return QStringLiteral("mtp-missing");
        case DeviceBackend::UDisks2:    break;
        }
        return QStringLiteral("udisks2");
    case UserUnmountableRole:
        return d.mounted && isUserUnmountable(d.mountPoint, d.backend == DeviceBackend::Gio);
    case EncryptedRole:
        return d.encrypted;
    }
    return {};
}

QString DeviceModel::fallbackName(qint64 size, const QString &idType)
{
    static const QHash<QString, QString> kinds = {
        {QStringLiteral("crypto_luks"), QStringLiteral("encrypted")},
        {QStringLiteral("bitlocker"),   QStringLiteral("BitLocker")},
        {QStringLiteral("vfat"),        QStringLiteral("FAT")},
        {QStringLiteral("exfat"),       QStringLiteral("exFAT")},
        {QStringLiteral("ntfs"),        QStringLiteral("NTFS")},
        {QStringLiteral("btrfs"),       QStringLiteral("Btrfs")},
        {QStringLiteral("xfs"),         QStringLiteral("XFS")},
        {QStringLiteral("f2fs"),        QStringLiteral("F2FS")},
        {QStringLiteral("iso9660"),     QStringLiteral("disc")},
    };
    const QString type = idType.toLower();
    const QString kind = kinds.value(type, type);
    QStringList parts;
    if (size > 0)
        parts << QLocale().formattedDataSize(size, 1, QLocale::DataSizeSIFormat);
    if (!kind.isEmpty())
        parts << kind;
    parts << tr("volume");
    QString name = parts.join(QLatin1Char(' '));
    name[0] = name.at(0).toUpper();
    return name;
}

bool DeviceModel::looksLikeVolumeId(const QString &name)
{
    // FAT/exFAT serial, filesystem UUID, NTFS serial.
    static const QRegularExpression id(QStringLiteral(
        "^(?:[0-9a-f]{4}-[0-9a-f]{4}"
        "|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}"
        "|[0-9a-f]{16})$"),
        QRegularExpression::CaseInsensitiveOption);
    return id.match(name).hasMatch();
}

bool DeviceModel::isWrongPassphraseError(const QString &message)
{
    // cryptsetup refuses a wrong LUKS or BitLocker passphrase with EPERM;
    // udisks words it "Incorrect passphrase", "No key available with this
    // passphrase" or "Operation not permitted", depending on the version.
    return message.contains(QStringLiteral("passphrase"), Qt::CaseInsensitive)
        || message.contains(QStringLiteral("No key available"), Qt::CaseInsensitive)
        || message.contains(QStringLiteral("Operation not permitted"), Qt::CaseInsensitive);
}

QHash<int, QByteArray> DeviceModel::roleNames() const
{
    return {
        {DeviceNameRole,   "deviceName"},
        {DevicePathRole,   "devicePath"},
        {MountPointRole,   "mountPoint"},
        {TotalSizeRole,    "totalSize"},
        {FreeSpaceRole,    "freeSpace"},
        {UsagePercentRole, "usagePercent"},
        {RemovableRole,    "removable"},
        {MountedRole,      "mounted"},
        {BackendRole,      "backend"},
        {UserUnmountableRole, "userUnmountable"},
        {EncryptedRole,    "encrypted"},
    };
}
