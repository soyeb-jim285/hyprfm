#include "plugins/formatter.h"
#include <QCoreApplication>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

class TestFormatter : public QObject
{
    Q_OBJECT
    static bool allow(const QString &, const QString &) { return true; }
    static QJsonArray catalog(const QString &fn) {
        return {QJsonObject{{"community", true}, {"enabled", true},
                            {"id", "community-test"}, {"format", fn}}};
    }
private slots:
    void basenameOnly()
    {
        Formatter formatter(catalog("names => names.slice().sort().join(', ')"), nullptr, allow);
        QSignalSpy ready(&formatter, &Formatter::ready);
        formatter.request("community-test", {"/private/folder/z", "/other/a"});
        QVERIFY(ready.wait(4000));
        QCOMPARE(ready.first().first().toString(), QString("a, z"));
    }
    void retryAndRevoke()
    {
        bool approved = true;
        Formatter formatter(catalog("names => names[0]"), nullptr,
                            [&](const QString &, const QString &) { return approved; });
        QSignalSpy ready(&formatter, &Formatter::ready);
        QSignalSpy failed(&formatter, &Formatter::failed);
        formatter.request("community-test", {QString(161, 'x')});
        QVERIFY(failed.wait(4000));
        formatter.request("community-test", {"/folder/🌷"});
        QVERIFY(ready.wait(4000));
        QCOMPARE(ready.first().first().toString(), QString("🌷"));
        formatter.request("community-test", {"/revoked"});
        approved = false;
        formatter.checkPermission();
        formatter.request("community-test", {"/blocked"});
        QCOMPARE(failed.size(), 2);
        QCOMPARE(ready.size(), 1);
    }
    void rejectAndDisable()
    {
        for (const QString &fn : {"names => 123", "names => 'x'.repeat(161)",
                                  "names => { while (true) {} }", "bad syntax"}) {
            Formatter formatter(catalog(fn), nullptr, allow);
            QSignalSpy failed(&formatter, &Formatter::failed);
            QSignalSpy ready(&formatter, &Formatter::ready);
            formatter.request("community-test", {"/path"});
            QVERIFY(failed.wait(4000));
            formatter.request("community-test", {"/path"});
            if (!fn.contains("while"))
                QVERIFY(failed.wait(4000));
            QCOMPARE(failed.size(), 2);
            QVERIFY(ready.isEmpty());
        }
    }
    void cancel()
    {
        Formatter formatter(catalog("names => names[0]"), nullptr, allow);
        QSignalSpy ready(&formatter, &Formatter::ready);
        formatter.request("community-test", {"/first"});
        formatter.cancel();
        formatter.request("community-test", {"/second"});
        QVERIFY(ready.wait(4000));
        QCOMPARE(ready.size(), 1);
        QCOMPARE(ready.first().first().toString(), QString("second"));
    }
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("--formatter-worker"))
        return Formatter::worker();
    TestFormatter tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "tst_formatter.moc"
