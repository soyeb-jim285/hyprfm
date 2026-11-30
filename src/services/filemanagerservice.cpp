#include "services/filemanagerservice.h"
#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDir>
#include <QUrl>

namespace {

// The usable paths, in request order.
QStringList pathsFrom(const QStringList &uris)
{
    QStringList paths;
    for (const QString &uri : uris) {
        const QString path = FileManagerService::pathFromUri(uri);
        if (!path.isEmpty())
            paths << path;
    }
    return paths;
}

} // namespace

FileManagerService::FileManagerService(QObject *parent)
    : QObject(parent)
{
}

FileManagerService::Registration FileManagerService::registerOnBus(const QDBusConnection &bus,
                                                                   const QString &serviceName)
{
    QDBusConnection connection = bus;
    const QString objectPath = QStringLiteral("/org/freedesktop/FileManager1");
    if (!connection.isConnected() || !connection.interface())
        return Registration::Failed;
    if (!connection.registerObject(objectPath, this, QDBusConnection::ExportAllSlots))
        return Registration::Failed;

    // Queue behind another owner rather than giving up: when it quits, the
    // bus passes the name on to us.
    const QDBusReply<QDBusConnectionInterface::RegisterServiceReply> reply
        = connection.interface()->registerService(serviceName, QDBusConnectionInterface::QueueService,
                                                  QDBusConnectionInterface::DontAllowReplacement);
    if (reply.isValid()) {
        if (reply.value() == QDBusConnectionInterface::ServiceRegistered)
            return Registration::Owned;
        if (reply.value() == QDBusConnectionInterface::ServiceQueued)
            return Registration::Queued;
    }
    connection.unregisterObject(objectPath);
    return Registration::Failed;
}

QString FileManagerService::pathFromUri(const QString &uri)
{
    QString path;
    if (uri.startsWith(QLatin1Char('/'))) {
        // Callers are meant to send URIs, but a plain absolute path is harmless.
        path = uri;
    } else {
        const QUrl url(uri);
        if (!url.isValid() || !url.isLocalFile())
            return {};
        // file://host/... is not on this machine, except for localhost.
        if (!url.host().isEmpty() && url.host() != QLatin1String("localhost"))
            return {};
        path = url.path();
    }
    // "file:relative.txt" would resolve against our working directory, and
    // "%00" decodes to a NUL, which cuts a path short in the system calls.
    if (!path.startsWith(QLatin1Char('/')) || path.contains(QChar(0)))
        return {};
    // The same normalisation navigation and the file model apply, so the item
    // to select is spelled the way the folder lists it.
    return QDir::cleanPath(path);
}

QString FileManagerService::parentOf(const QString &path)
{
    const QString clean = QDir::cleanPath(path);
    if (!clean.startsWith(QLatin1Char('/')) || clean == QLatin1String("/"))
        return {};
    const int slash = clean.lastIndexOf(QLatin1Char('/'));
    return slash == 0 ? QStringLiteral("/") : clean.left(slash);
}

void FileManagerService::ShowFolders(const QStringList &uris, const QString &)
{
    const QStringList paths = pathsFrom(uris);
    if (!paths.isEmpty())
        emit foldersRequested(paths);
}

void FileManagerService::ShowItems(const QStringList &uris, const QString &)
{
    const QStringList paths = pathsFrom(uris);
    if (!paths.isEmpty())
        emit itemsRequested(paths);
}

void FileManagerService::ShowItemProperties(const QStringList &uris, const QString &)
{
    const QStringList paths = pathsFrom(uris);
    if (!paths.isEmpty())
        emit propertiesRequested(paths);
}
