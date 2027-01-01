// Headless interaction test for the detailed view's column header: resize
// grips, drag-to-reorder and the column toggle menu, driven with QTest mouse
// events against the real QML.
#include <QTest>
#include <QGuiApplication>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QWheelEvent>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <functional>
#include "viewharness.h"

class TestDetailedView : public QObject
{
    Q_OBJECT

    using Harness = ViewHarness;

private slots:
    // A PDF should draw its first page, not the generic mimetype icon. The
    // delegate reads model roles through `required property`, so referencing
    // hasPdfPreview without declaring it left it undefined, silently falsy,
    // and every PDF fell back to the icon with no error anywhere.
    void testPdfRowsUseThePdfPreviewProvider()
    {
        Harness h;
        h.files.createFile("doc.pdf", "%PDF-1.4\n1 0 obj\n<<>>\nendobj\n");
        h.files.createFile("notes.txt", "plain");
        QVERIFY(h.load());

        std::function<bool(QQuickItem *)> hasPdfSource = [&](QQuickItem *it) -> bool {
            const QVariant src = it->property("source");
            if (src.isValid()
                && src.toString().startsWith(QStringLiteral("image://pdfpreview/")))
                return true;
            for (QQuickItem *child : it->childItems())
                if (hasPdfSource(child))
                    return true;
            return false;
        };
        QTRY_VERIFY(hasPdfSource(h.view.rootObject()));
    }

    void testWheelOverListScrollsAndCtrlWheelPassesThrough()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 80; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);
        auto wheel = [&](Qt::KeyboardModifiers mods) {
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), QPoint(), QPoint(0, -120),
                           Qt::NoButton, mods, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&h.view, &ev);
        };
        wheel(Qt::NoModifier);
        QTRY_VERIFY(list->property("contentY").toReal() > 0);   // scroller drove the list

        const qreal before = list->property("contentY").toReal();
        QTest::qWait(400);
        const qreal settled = list->property("contentY").toReal();
        wheel(Qt::ControlModifier);
        QTest::qWait(200);
        // Ctrl+wheel is not the scroller's; it must fall through untouched by it.
        QVERIFY(list->property("contentY").toReal() >= settled);
        Q_UNUSED(before);
    }

    // Qt's Wayland backend fills pixelDelta for plain wheel clicks too, so a
    // pixelDelta alone must not make a click look like a touchpad flick: a click
    // is one step, the same step with or without the pixels, and no glide.
    void testWheelClickWithPixelDeltaIsOneStepNotAGlide()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);
        auto click = [&](const QPoint &pixelDelta, int settleMs) {
            list->setProperty("contentY", 0);
            QTest::qWait(100);
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), pixelDelta, QPoint(0, -120),
                           Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&h.view, &ev);
            QTest::qWait(settleMs);   // longer than the flick timer plus the longest glide
            return list->property("contentY").toReal();
        };
        const qreal plain = click(QPoint(), 400);
        QVERIFY2(plain > 0 && plain < 100, "a plain wheel click should be one small step");
        const qreal withPixels = click(QPoint(0, -20), 1600);
        QVERIFY2(qFuzzyCompare(withPixels, plain),
                 qPrintable(QStringLiteral("a click with pixels scrolled %1 px, a plain one %2 px")
                                .arg(withPixels).arg(plain)));
    }

    // Touchpad scrolling arrives with a scroll phase and keeps its momentum.
    void testTouchpadScrollPhaseStillGlides()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);
        for (int i = 0; i < 5; ++i) {
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), QPoint(0, -12), QPoint(0, -140),
                           Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
            QCoreApplication::sendEvent(&h.view, &ev);
            QTest::qWait(16);
        }
        // Five updates move the list about 80 px by themselves; the rest is the glide.
        QTRY_VERIFY_WITH_TIMEOUT(list->property("contentY").toReal() > 200, 3000);
    }

    // Only a click with an angle and no phase changed class. The other kinds
    // of event keep behaving as before: pixels with no angle are still a
    // touchpad-style scroll that glides, and a phased update with an angle but
    // no pixels is still a plain wheel step.
    void testOtherWheelEventKindsKeepTheirBehaviour()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);

        QWheelEvent pixelsOnly(pos, h.view.mapToGlobal(pos), QPoint(0, -20), QPoint(),
                               Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&h.view, &pixelsOnly);
        QTRY_VERIFY_WITH_TIMEOUT(list->property("contentY").toReal() > 200, 3000);   // glides
        QTest::qWait(1500);   // let that glide finish, or it keeps driving contentY

        list->setProperty("contentY", 0);
        QTest::qWait(100);
        QWheelEvent phasedAngleOnly(pos, h.view.mapToGlobal(pos), QPoint(), QPoint(0, -140),
                                    Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(&h.view, &phasedAngleOnly);
        QTest::qWait(800);
        const qreal y = list->property("contentY").toReal();
        QVERIFY2(y > 0 && y < 100,
                 qPrintable(QStringLiteral("a phased angle-only update scrolled %1 px, not one step").arg(y)));
    }

    // A phased update that carries both an angle and pixels is a touchpad
    // scroll: it moves the list by the pixels (times the touchpad factor), not
    // by the angle, and by exactly what the same update without an angle does.
    void testPhasedUpdateScrollsByItsPixels()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);
        auto firstUpdate = [&](const QPoint &angleDelta) {
            list->setProperty("contentY", 0);
            QTest::qWait(100);
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), QPoint(0, -12), angleDelta,
                           Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
            QCoreApplication::sendEvent(&h.view, &ev);
            const qreal moved = list->property("contentY").toReal();   // before any glide
            QTest::qWait(1500);                                        // let the glide end
            return moved;
        };
        const qreal pixelsOnly = firstUpdate(QPoint());
        const qreal both = firstUpdate(QPoint(0, -140));
        QVERIFY2(qAbs(pixelsOnly - 12 * 1.35) < 0.01,
                 qPrintable(QStringLiteral("a pixel update moved %1 px").arg(pixelsOnly)));
        QVERIFY2(qFuzzyCompare(both, pixelsOnly),
                 qPrintable(QStringLiteral("with an angle it moved %1 px, without %2 px")
                                .arg(both).arg(pixelsOnly)));
    }

    // A wheel click leaves no gesture behind. A touchpad swipe after it has to
    // glide as far as the same swipe on a view that was never clicked.
    void testWheelClickDoesNotWeakenTheNextTouchpadSwipe()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *list = h.view.rootObject()->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        const QPoint pos(400, 300);
        auto swipe = [&] {
            list->setProperty("contentY", 0);
            QTest::qWait(100);
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), QPoint(0, -3), QPoint(0, -36),
                           Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
            QCoreApplication::sendEvent(&h.view, &ev);
            QTest::qWait(1800);   // the 45 ms flick timer, then the glide
            return list->property("contentY").toReal();
        };
        const qreal fresh = swipe();
        QVERIFY2(fresh > 50, qPrintable(QStringLiteral("the swipe glided %1 px").arg(fresh)));

        list->setProperty("contentY", 0);
        QWheelEvent click(pos, h.view.mapToGlobal(pos), QPoint(0, -20), QPoint(0, -120),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&h.view, &click);
        QTest::qWait(600);

        const qreal afterClick = swipe();
        QVERIFY2(afterClick > fresh * 0.9,
                 qPrintable(QStringLiteral("after a wheel click the same swipe glided %1 px, on a fresh view %2 px")
                                .arg(afterClick).arg(fresh)));
    }

    // Keep a row of overlap; Ctrl+PageUp/PageDown remain tab shortcuts.
    void testPageKeysMoveByAScreenful()
    {
        Harness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.load());
        QQuickItem *root = h.view.rootObject();
        QQuickItem *list = root->findChild<QQuickItem *>("listView");
        QVERIFY(list);
        list->forceActiveFocus();

        const int rowH = root->property("rowHeight").toInt();
        const int page = qMax(1, int(list->height() / rowH) - 1);
        const int count = h.model->rowCount();
        QVERIFY(count > 6 * page);
        auto cursor = [&] { return root->property("cursorIndex").toInt(); };
        auto top = [&] { return list->property("contentY").toReal(); };

        // With no cursor yet, a page is measured from the top visible row.
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), page);
        QCOMPARE(top(), qreal(page * rowH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 2 * page);
        QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), page);

        // The cursor row keeps its place on screen across a page jump.
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(&h.view, Qt::Key_Down);
        const qreal offset = cursor() * rowH - top();
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor() * rowH - top(), offset);

        // Ctrl+PageDown belongs to the tab shortcuts: the list must not move.
        const int before = cursor();
        const qreal scrolled = list->property("contentY").toReal();
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(cursor(), before);
        QCOMPARE(list->property("contentY").toReal(), scrolled);

        // Shift extends the selection by a page.
        QTest::keyClick(&h.view, Qt::Key_Home);
        QCOMPARE(cursor(), 0);
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ShiftModifier);
        QCOMPARE(cursor(), page);
        QCOMPARE(root->property("selectedIndices").toList().size(), page + 1);

        // Clamps at both ends.
        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), count - 1);
        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), 0);

        // With a selection and no cursor (a rubber band on a fresh view), paging
        // goes on from the last selected item, as Up/Down do.
        root->setProperty("selectedIndices", QVariantList({3}));
        root->setProperty("cursorIndex", -1);
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 3 + page);

        // With neither a cursor nor a selection, paging starts from the top row
        // on screen, wherever the view is scrolled to.
        root->setProperty("selectedIndices", QVariantList());
        root->setProperty("cursorIndex", -1);
        list->setProperty("contentY", qreal(10 * rowH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 10 + page);
    }

    void testHoverSetsResizeCursorOnGrip()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *grip = h.item("headerGrip_size");
        QQuickItem *label = h.item("headerColumn_modified");
        QVERIFY(grip && label);

        QTest::mouseMove(&h.view, h.center(label), 20);
        QTRY_COMPARE(h.view.cursor().shape(), Qt::PointingHandCursor);

        QTest::mouseMove(&h.view, h.center(grip), 20);
        QTRY_COMPARE(h.view.cursor().shape(), Qt::SizeHorCursor);

        // Right half of the grip overhangs the next column, must still win.
        QTest::mouseMove(&h.view, h.center(grip) + QPoint(4, 0), 20);
        QTRY_COMPARE(h.view.cursor().shape(), Qt::SizeHorCursor);
    }

    void testGripDragResizesTheColumnOnItsLeft()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *grip = h.item("headerGrip_size");
        QQuickItem *name = h.item("headerColumn_name");
        QQuickItem *size = h.item("headerColumn_size");
        QQuickItem *modified = h.item("headerColumn_modified");
        QVERIFY(grip && name && size && modified);
        const int nameBefore = int(name->width());

        const QPoint start = h.center(grip);
        h.drag(start, start + QPoint(-40, 0));

        // Size shrinks; Name stays put and Modified slides over unchanged.
        QTRY_COMPARE(int(size->width()), 70);
        QCOMPARE(int(name->width()), nameBefore);
        QCOMPARE(int(modified->width()), 140);
        QCOMPARE(h.config->listColumnWidths().value("size").toInt(), 70);
    }

    void testGripLeftOfNameResizesLeftColumn()
    {
        Harness h;
        QVERIFY(h.load());
        h.config->saveListColumns({"size", "modified", "name", "type"}, {});
        QTest::qWait(100);
        QQuickItem *grip = h.item("headerGrip_size");
        QQuickItem *size = h.item("headerColumn_size");
        QVERIFY(grip && size);
        const qreal boundaryBefore = size->x() + size->width();

        const QPoint start = h.center(grip);
        h.drag(start, start + QPoint(-30, 0));

        QTRY_COMPARE(int(size->x() + size->width()), int(boundaryBefore) - 30);
        QCOMPARE(int(size->width()), 80);
        QCOMPARE(h.config->listColumnWidths().value("size").toInt(), 80);
    }

    void testNameGripResizesNameAndKeepsSize()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *grip = h.item("headerGrip_name");
        QQuickItem *name = h.item("headerColumn_name");
        QQuickItem *size = h.item("headerColumn_size");
        QQuickItem *type = h.item("headerColumn_type");
        QVERIFY(grip && name && size && type);
        const int before = int(name->width());

        QPoint start = h.center(grip);
        h.drag(start, start + QPoint(-100, 0));
        QTRY_COMPARE(int(name->width()), before - 100);
        QTRY_COMPARE(int(size->x()), before - 100); // Row repositions on the next frame
        QCOMPARE(int(size->width()), 110);
        QCOMPARE(int(type->width()), 80);
        QCOMPARE(h.config->listColumnWidths().value("name").toInt(), before - 100);

        // Back to a full row: Name fills again instead of staying pinned.
        start = h.center(grip);
        h.drag(start, start + QPoint(100, 0));
        QTRY_COMPARE(int(name->width()), before);
        QVERIFY(!h.config->listColumnWidths().contains("name"));
        h.view.resize(1000, 600);
        QTRY_COMPARE(int(name->width()), before + 100);
    }

    void testNameGripInFullRowTakesRoomFromWidestColumn()
    {
        Harness h;
        QVERIFY(h.load());
        h.config->saveListColumns({"name", "size", "type", "modified"}, {{"type", 400}});
        QQuickItem *grip = h.item("headerGrip_name");
        QQuickItem *name = h.item("headerColumn_name");
        QQuickItem *size = h.item("headerColumn_size");
        QQuickItem *type = h.item("headerColumn_type");
        QQuickItem *modified = h.item("headerColumn_modified");
        QVERIFY(grip && name && size && type && modified);
        QTRY_COMPARE(int(type->width()), 400);
        QTest::qWait(100);
        const int before = int(name->width());

        const QPoint start = h.center(grip);
        h.drag(start, start + QPoint(60, 0));
        QTRY_COMPARE(int(name->width()), before + 60);
        QCOMPARE(int(size->width()), 110);
        QCOMPARE(int(type->width()), 340);
        QCOMPARE(int(modified->width()), 140);
    }

    void testHeaderDragReordersColumnsAndSaves()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *modified = h.item("headerColumn_modified");
        QQuickItem *type = h.item("headerColumn_type");
        QVERIFY(modified && type);

        // Drag "Modified" to the far right, past "Type".
        const QPoint from = h.center(modified);
        const QPoint to = h.center(type) + QPoint(int(type->width() / 2) - 4, 0);
        h.drag(from, to);

        QCOMPARE(h.config->listColumns(), QStringList({"name", "size", "type", "modified"}));
        // Header items survive the move (ListModel.move), only their order changes.
        QTRY_VERIFY(modified->x() > type->x());
    }

    void testNameColumnCanBeMovedAndRowsFollow()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *name = h.item("headerColumn_name");
        QQuickItem *size = h.item("headerColumn_size");
        QVERIFY(name && size);
        // Name fills most of the header; drag from its right end past Size.
        const QPoint from = h.center(name) + QPoint(int(name->width() / 2) - 10, 0);
        h.drag(from, h.center(size) + QPoint(int(size->width() / 2) - 4, 0));
        QCOMPARE(h.config->listColumns(), QStringList({"size", "name", "modified", "type"}));
        QTRY_VERIFY(size->x() < name->x());
    }

    void testRightClickMenuTogglesColumn()
    {
        Harness h;
        QVERIFY(h.load());
        QQuickItem *header = h.item("headerColumn_size");
        QVERIFY(header);
        QTest::mouseClick(&h.view, Qt::RightButton, {}, h.center(header));

        QQuickItem *ownerItem = h.item("columnMenuItem_owner");
        QVERIFY(ownerItem);
        QTRY_VERIFY(ownerItem->isVisible());
        QTest::mouseClick(&h.view, Qt::LeftButton, {}, h.center(ownerItem));

        QCOMPARE(h.config->listColumns(), QStringList({"name", "size", "modified", "type", "owner"}));
        QTRY_VERIFY(h.item("headerColumn_owner") != nullptr);
    }

    void testModelResetDuringRemoveHidesPooledDelegate()
    {
        Harness h;
        QVERIFY(h.load());
        auto *listView = h.item("listView");
        QVERIFY(listView);
        auto *content = listView->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);

        h.files.removeFile(QStringLiteral("b.txt"));
        h.model->refresh();
        QTest::qWait(30);
        h.model->setShowHidden(true);
        QTest::qWait(450);

        int activeCount = 0;
        for (QQuickItem *child : content->childItems()) {
            if (!child->property("fileName").isValid())
                continue;
            const int idx = child->property("index").toInt();
            if (idx < 0) {
                QVERIFY2(!child->isVisible(),
                         qPrintable(QStringLiteral("Pooled delegate still visible: %1")
                                        .arg(child->property("fileName").toString())));
                continue;
            }
            QVERIFY(child->isVisible());
            QVERIFY(qFuzzyCompare(child->opacity(), 1.0));
            QVERIFY(qFuzzyCompare(child->scale(), 1.0));
            ++activeCount;
        }
        QCOMPARE(activeCount, h.model->rowCount());
    }
};

QTEST_MAIN(TestDetailedView)
#include "tst_detailedview.moc"
