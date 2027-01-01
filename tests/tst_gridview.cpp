// Headless keyboard test for the grid view, driven with QTest key events
// against the real QML.
#include <QTest>
#include <QQuickItem>
#include "viewharness.h"

class TestGridView : public QObject
{
    Q_OBJECT

private slots:
    // PageUp / PageDown move the cursor one screenful (less a row of overlap),
    // in the same column, and keep it at the same height in the viewport.
    // Shift extends the selection; Ctrl+PageUp/PageDown belong to the tab
    // shortcuts.
    void testPageKeysMoveByAScreenful()
    {
        ViewHarness h;
        QStringList many;
        for (int i = 0; i < 300; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load(QStringLiteral("src/qml/views/FileGridView.qml"), "model"));
        QQuickItem *grid = h.view.rootObject();
        grid->forceActiveFocus();
        h.view.resize(h.view.width(), 1500);   // a page of several rows, not one
        QTRY_VERIFY(grid->height() > 1000);

        const int cols = grid->property("effectiveColumnCount").toInt();
        const int cellH = grid->property("cellHeight").toInt();
        QVERIFY(cols >= 2);
        QVERIFY(int(grid->height() / cellH) - 1 >= 3);
        const int page = qMax(1, int(grid->height() / cellH) - 1) * cols;   // items per page
        const int count = h.model->rowCount();
        QVERIFY(count > 6 * page);
        auto cursor = [&] { return grid->property("cursorIndex").toInt(); };
        auto top = [&] { return grid->property("contentY").toReal(); };
        auto rowOf = [&](int index) { return index / cols; };

        // With no cursor yet, a page is measured from the top visible row.
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), page);
        QCOMPARE(top(), qreal(rowOf(page) * cellH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 2 * page);
        QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), page);

        // The cursor keeps its column and its place on screen across a jump.
        QTest::keyClick(&h.view, Qt::Key_Right);
        QTest::keyClick(&h.view, Qt::Key_Down);
        const int column = cursor() % cols;
        const qreal offset = rowOf(cursor()) * cellH - top();
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor() % cols, column);
        QCOMPARE(rowOf(cursor()) * cellH - top(), offset);

        // Ctrl+PageDown belongs to the tab shortcuts: the grid must not move.
        const int before = cursor();
        const qreal scrolled = top();
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(cursor(), before);
        QCOMPARE(top(), scrolled);

        // Shift extends the selection by a page.
        QTest::keyClick(&h.view, Qt::Key_Home);
        QCOMPARE(cursor(), 0);
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ShiftModifier);
        QCOMPARE(cursor(), page);
        QCOMPARE(grid->property("selectedIndices").toList().size(), page + 1);

        // Clamps at both ends.
        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), count - 1);
        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), 0);

        // With a selection and no cursor (a rubber band on a fresh view), paging
        // goes on from the last selected item, as Up/Down do.
        grid->setProperty("selectedIndices", QVariantList({4}));
        grid->setProperty("cursorIndex", -1);
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 4 + page);

        // With neither a cursor nor a selection, paging starts from the top row
        // on screen, wherever the view is scrolled to.
        grid->setProperty("selectedIndices", QVariantList());
        grid->setProperty("cursorIndex", -1);
        grid->setProperty("contentY", qreal(4 * cellH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 4 * cols + page);
    }

    // Page keys are the arrow keys repeated, also where the last row is only
    // partly filled: Down from a column the last row lacks goes to the last
    // item, and so does a page that runs past the end. Neither leaves the
    // column any other way.
    void testPageKeysMatchRepeatedArrowKeysAtThePartialLastRow()
    {
        ViewHarness h;
        QStringList many;
        for (int i = 0; i < 300; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load(QStringLiteral("src/qml/views/FileGridView.qml"), "model"));
        QQuickItem *grid = h.view.rootObject();
        grid->forceActiveFocus();
        h.view.resize(h.view.width(), 1500);   // a page of several rows, not one
        QTRY_VERIFY(grid->height() > 1000);
        const int cols = grid->property("effectiveColumnCount").toInt();
        const int cellH = grid->property("cellHeight").toInt();
        QVERIFY(cols >= 2);
        const int rows = qMax(1, int(grid->height() / cellH) - 1);
        QVERIFY(rows >= 3);
        if (h.model->rowCount() % cols == 0) {   // make the last row partial
            h.files.createFile(QStringLiteral("zz-extra.txt"));
            const int count = h.model->rowCount();
            QVERIFY(QMetaObject::invokeMethod(h.model, "refresh"));
            QTRY_COMPARE_WITH_TIMEOUT(h.model->rowCount(), count + 1, 5000);
        }
        const int count = h.model->rowCount();
        QVERIFY(count % cols != 0);
        auto cursor = [&] { return grid->property("cursorIndex").toInt(); };
        auto cursorAt = [&](int index) {
            QVERIFY(QMetaObject::invokeMethod(grid, "moveSelectionTo", Q_ARG(QVariant, index), Q_ARG(QVariant, false)));
            QCOMPARE(cursor(), index);
        };

        bool reachedTheLastItem = false;
        for (int start = count - rows * cols - cols; start < count; ++start) {
            cursorAt(start);
            QTest::keyClick(&h.view, Qt::Key_PageDown);
            const int paged = cursor();
            cursorAt(start);
            for (int i = 0; i < rows; ++i)
                QTest::keyClick(&h.view, Qt::Key_Down);
            QVERIFY2(paged == cursor(),
                     qPrintable(QStringLiteral("from %1: PageDown went to %2, %3 x Down to %4")
                                    .arg(start).arg(paged).arg(rows).arg(cursor())));
            reachedTheLastItem = reachedTheLastItem || paged == count - 1;
        }
        QVERIFY(reachedTheLastItem);

        for (int start = 0; start < rows * cols + cols; ++start) {
            cursorAt(start);
            QTest::keyClick(&h.view, Qt::Key_PageUp);
            const int paged = cursor();
            cursorAt(start);
            for (int i = 0; i < rows; ++i)
                QTest::keyClick(&h.view, Qt::Key_Up);
            QVERIFY2(paged == cursor(),
                     qPrintable(QStringLiteral("from %1: PageUp went to %2, %3 x Up to %4")
                                    .arg(start).arg(paged).arg(rows).arg(cursor())));
        }
    }
};

QTEST_MAIN(TestGridView)
#include "tst_gridview.moc"
