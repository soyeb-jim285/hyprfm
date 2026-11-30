#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusReply>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QSignalSpy>
#include <QTest>
#include "services/filemanagerservice.h"

class TestFileManagerService : public QObject
{
    Q_OBJECT

private slots:
    void testPathFromUri_data()
    {
        QTest::addColumn<QString>("uri");
        QTest::addColumn<QString>("path");
        QTest::newRow("file uri") << "file:///home/me/a.txt" << "/home/me/a.txt";
        QTest::newRow("escapes") << "file:///home/me/a%20b%23.txt" << "/home/me/a b#.txt";
        QTest::newRow("escaped letter") << "file:///home/me/%61.txt" << "/home/me/a.txt";
        QTest::newRow("trailing slash") << "file:///home/me/dir/" << "/home/me/dir";
        QTest::newRow("repeated slashes") << "file:///home//me///a.txt" << "/home/me/a.txt";
        QTest::newRow("root") << "file:///" << "/";
        QTest::newRow("localhost") << "file://localhost/tmp/a" << "/tmp/a";
        QTest::newRow("plain path") << "/home/me/x" << "/home/me/x";
        // Dots collapse as they do when the app navigates there, so the item
        // is spelled the way its folder lists it.
        QTest::newRow("dots collapsed") << "file:///tmp/./link/../a" << "/tmp/a";
        QTest::newRow("NUL") << "file:///usr%00/missing" << "";
        QTest::newRow("another host") << "file://otherhost/tmp/a" << "";
        QTest::newRow("relative file uri") << "file:relative.txt" << "";
        QTest::newRow("relative path") << "a/b.txt" << "";
        QTest::newRow("remote") << "smb://host/share/f.txt" << "";
        QTest::newRow("trash") << "trash:///x" << "";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("not a uri") << "not a uri" << "";
    }
    void testPathFromUri()
    {
        QFETCH(QString, uri);
        QFETCH(QString, path);
        QCOMPARE(FileManagerService::pathFromUri(uri), path);
    }

    void testParentOf_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("parent");
        QTest::newRow("file") << "/home/me/a.txt" << "/home/me";
        QTest::newRow("folder") << "/home/me/dir" << "/home/me";
        QTest::newRow("trailing slash") << "/home/me/dir/" << "/home/me";
        QTest::newRow("top level") << "/a" << "/";
        QTest::newRow("root") << "/" << "";
        QTest::newRow("relative") << "a/b" << "";
    }
    void testParentOf()
    {
        QFETCH(QString, path);
        QFETCH(QString, parent);
        QCOMPARE(FileManagerService::parentOf(path), parent);
    }

    // Each call becomes one signal with the parsed paths, in order; a call with
    // nothing usable in it says nothing.
    void testRequestsBecomeSignals()
    {
        FileManagerService service;
        QSignalSpy folders(&service, &FileManagerService::foldersRequested);
        QSignalSpy items(&service, &FileManagerService::itemsRequested);
        QSignalSpy properties(&service, &FileManagerService::propertiesRequested);

        service.ShowFolders({"file:///tmp/a", "", "file:///tmp/b/"}, QString());
        QCOMPARE(folders.count(), 1);
        QCOMPARE(folders.at(0).at(0).toStringList(), QStringList({"/tmp/a", "/tmp/b"}));

        service.ShowItems({"file:///tmp/a/x%20y.txt"}, QStringLiteral("startup-id"));
        QCOMPARE(items.count(), 1);
        QCOMPARE(items.at(0).at(0).toStringList(), QStringList({"/tmp/a/x y.txt"}));

        service.ShowItemProperties({"file:///tmp/a/x.txt"}, QString());
        QCOMPARE(properties.count(), 1);
        QCOMPARE(properties.at(0).at(0).toStringList(), QStringList({"/tmp/a/x.txt"}));

        service.ShowItems({"", "garbage"}, QString());
        QCOMPARE(items.count(), 1);
    }

    // A real call through the bus, from a second connection, to a test-only
    // name so a running file manager is left alone.
    void testCallsReachTheServiceOverDBus()
    {
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QSKIP("no D-Bus session bus");
        const QString name = QStringLiteral("org.hyprfm.Test.FileManager1.p%1").arg(QCoreApplication::applicationPid());

        FileManagerService service;
        QCOMPARE(service.registerOnBus(bus, name), FileManagerService::Registration::Owned);
        QSignalSpy items(&service, &FileManagerService::itemsRequested);

        QDBusConnection caller = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fm1-caller"));
        // A plain message, sent asynchronously: a QDBusInterface would
        // introspect the object first, and blocking here starves the service,
        // which lives in this thread.
        QDBusMessage message = QDBusMessage::createMethodCall(
            name, QStringLiteral("/org/freedesktop/FileManager1"),
            QStringLiteral("org.freedesktop.FileManager1"), QStringLiteral("ShowItems"));
        message << QStringList{"file:///tmp/dbus%20test.txt"} << QString();
        QDBusPendingCall call = caller.asyncCall(message);
        QTRY_VERIFY(call.isFinished());
        QVERIFY(!call.isError());
        QTRY_COMPARE(items.count(), 1);
        QCOMPARE(items.at(0).at(0).toStringList(), QStringList({"/tmp/dbus test.txt"}));

        QDBusConnection::disconnectFromBus(QStringLiteral("fm1-caller"));
    }

    // Another file manager owning the name is not fatal: HyprFM queues behind
    // it and answers once it has gone. A connection that does not exist
    // exports nothing.
    void testQueuesBehindAnotherOwnerAndTakesOver()
    {
        QDBusConnection first = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fm1-first"));
        if (!first.isConnected())
            QSKIP("no D-Bus session bus");
        QDBusConnection second = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fm1-second"));
        QDBusConnection caller = QDBusConnection::connectToBus(QDBusConnection::SessionBus, QStringLiteral("fm1-caller2"));
        const QString name = QStringLiteral("org.hyprfm.Test.FileManager1.q%1").arg(QCoreApplication::applicationPid());

        FileManagerService owner;
        FileManagerService waiting;
        QCOMPARE(owner.registerOnBus(first, name), FileManagerService::Registration::Owned);
        QCOMPARE(waiting.registerOnBus(second, name), FileManagerService::Registration::Queued);

        QSignalSpy ownerItems(&owner, &FileManagerService::itemsRequested);
        QSignalSpy waitingItems(&waiting, &FileManagerService::itemsRequested);
        auto showItems = [&] {
            QDBusMessage message = QDBusMessage::createMethodCall(
                name, QStringLiteral("/org/freedesktop/FileManager1"),
                QStringLiteral("org.freedesktop.FileManager1"), QStringLiteral("ShowItems"));
            message << QStringList{"file:///tmp/queued.txt"} << QString();
            QDBusPendingCall call = caller.asyncCall(message);
            QTRY_VERIFY(call.isFinished());
            QVERIFY(!call.isError());
        };
        showItems();
        QTRY_COMPARE(ownerItems.count(), 1);
        QCOMPARE(waitingItems.count(), 0);

        QVERIFY(first.interface()->unregisterService(name).value());
        showItems();
        QTRY_COMPARE(waitingItems.count(), 1);
        QCOMPARE(ownerItems.count(), 1);

        FileManagerService nowhere;
        QCOMPARE(nowhere.registerOnBus(QDBusConnection(QStringLiteral("fm1-never-connected")), name),
                 FileManagerService::Registration::Failed);

        QDBusConnection::disconnectFromBus(QStringLiteral("fm1-first"));
        QDBusConnection::disconnectFromBus(QStringLiteral("fm1-second"));
        QDBusConnection::disconnectFromBus(QStringLiteral("fm1-caller2"));
    }
};

QTEST_MAIN(TestFileManagerService)
#include "tst_filemanagerservice.moc"
