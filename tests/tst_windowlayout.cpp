#include <QJsonArray>
#include <QJsonObject>
#include <QTest>
#include "services/sessionstate.h"

class TestWindowLayout : public QObject
{
    Q_OBJECT

    static QJsonObject tab(const QString &path, const QString &viewMode)
    {
        return QJsonObject{{"path", path}, {"viewMode", viewMode}};
    }

private slots:
    // The layout is the active tab's view and the saved zoom: not the first
    // tab's, and not anything about where the tabs were.
    void testTakesTheActiveTabsViewAndTheSavedZoom()
    {
        const QJsonObject session{
            {"tabs", QJsonArray{tab("/a", "grid"), tab("/b", "detailed"), tab("/c", "miller")}},
            {"activeTab", 1},
            {"gridColumns", 12},
            {"rowHeightDetailed", 28},
            {"rowHeightMiller", 30},
        };
        const WindowLayout layout = WindowLayout::fromSession(session);
        QCOMPARE(layout.viewMode, QStringLiteral("detailed"));
        QCOMPARE(layout.gridColumns, 12);
        QCOMPARE(layout.rowHeightDetailed, 28);
        QCOMPARE(layout.rowHeightMiller, 30);
    }

    // Nothing saved means nothing to start from, so the window keeps its own
    // defaults: no view mode, zeros for the zoom.
    void testNothingSavedLeavesTheDefaults()
    {
        for (const QJsonObject &session : {QJsonObject(),
                                           QJsonObject{{"tabs", QJsonArray()}},
                                           QJsonObject{{"tabs", QJsonArray{tab("/a", "grid")}}, {"activeTab", 5}},
                                           QJsonObject{{"tabs", QJsonArray{tab("/a", "grid")}}, {"activeTab", -1}}}) {
            const WindowLayout layout = WindowLayout::fromSession(session);
            QVERIFY(layout.viewMode.isEmpty());
            QCOMPARE(layout.gridColumns, 0);
            QCOMPARE(layout.rowHeightDetailed, 0);
            QCOMPARE(layout.rowHeightMiller, 0);
        }
    }

    // The zoom stands on its own: it was saved by the session before any tab
    // had a view of its own.
    void testZoomWithoutTabs()
    {
        const WindowLayout layout = WindowLayout::fromSession(QJsonObject{{"gridColumns", 9}});
        QVERIFY(layout.viewMode.isEmpty());
        QCOMPARE(layout.gridColumns, 9);
    }

    // A tab without a view mode (an old session file) says nothing about it.
    void testTabWithoutAViewMode()
    {
        const WindowLayout layout = WindowLayout::fromSession(
            QJsonObject{{"tabs", QJsonArray{QJsonObject{{"path", "/a"}}}}, {"activeTab", 0}});
        QVERIFY(layout.viewMode.isEmpty());
    }
};

QTEST_MAIN(TestWindowLayout)
#include "tst_windowlayout.moc"
