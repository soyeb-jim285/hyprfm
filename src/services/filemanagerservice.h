#pragma once
#include <QDBusConnection>
#include <QObject>
#include <QStringList>

// org.freedesktop.FileManager1: what other applications call for "Show in
// folder" / "Reveal in file manager" (Chromium and Electron based apps, ...).
// The service only parses a request and reports it with a signal; opening
// tabs and selecting files is up to main.cpp, which owns the windows.
// Local files only, and startup_id is ignored.
class FileManagerService : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.FileManager1")

public:
    enum class Registration {
        Failed,  // no bus, or the bus refused: nothing is exported
        Queued,  // another file manager owns the name; the bus hands it to us when that one quits
        Owned,
    };

    explicit FileManagerService(QObject *parent = nullptr);

    // Exports the object and claims the well-known name, queueing behind
    // another owner instead of giving up.
    Registration registerOnBus(const QDBusConnection &bus = QDBusConnection::sessionBus(),
                               const QString &serviceName = QStringLiteral("org.freedesktop.FileManager1"));

    // "file:///a%20b" becomes "/a b". Empty for anything that is not an
    // absolute path on this machine: other schemes, another host, a relative
    // file: URI, a path with a NUL in it. Dots are collapsed the way
    // navigation does it.
    static QString pathFromUri(const QString &uri);
    // The folder an item lives in; empty for "/".
    static QString parentOf(const QString &path);

public slots:
    void ShowFolders(const QStringList &uris, const QString &startupId);
    void ShowItems(const QStringList &uris, const QString &startupId);
    void ShowItemProperties(const QStringList &uris, const QString &startupId);

signals:
    void foldersRequested(const QStringList &paths);
    void itemsRequested(const QStringList &paths);
    void propertiesRequested(const QStringList &paths);
};
