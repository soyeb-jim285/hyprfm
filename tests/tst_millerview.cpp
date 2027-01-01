// Headless interaction test for the Miller view's draggable column dividers.
#include <QTest>
#include <QWheelEvent>
#include <QQmlComponent>
#include <QSignalSpy>
#include <memory>
#include "viewharness.h"
#include "services/metadataextractor.h"
#include "services/previewservice.h"
#include "services/runtimefeaturesservice.h"

class TestMillerView : public QObject
{
    Q_OBJECT

    struct MillerHarness : ViewHarness {
        FileSystemModel parentModel;
        FileSystemModel previewModel;
        PreviewService previewService;
        MetadataExtractor metadataExtractor;
        RuntimeFeaturesService runtimeFeatures;

        bool loadMiller()
        {
            parentModel.setSynchronousReload(true);
            previewModel.setSynchronousReload(true);
            extraContext = [this](QQmlContext *ctx) {
                ctx->setContextProperty("millerParentModel", &parentModel);
                ctx->setContextProperty("millerPreviewModel", &previewModel);
                ctx->setContextProperty("previewService", &previewService);
                ctx->setContextProperty("metadataExtractor", &metadataExtractor);
                ctx->setContextProperty("runtimeFeatures", &runtimeFeatures);
            };
            return load(QStringLiteral("src/qml/views/FileMillerView.qml"), "fileModel");
        }
    };

private slots:
    // PageUp / PageDown move the cursor of the current column one screenful
    // (less a row of overlap) and keep it at the same height in the viewport.
    // Shift extends the selection; Ctrl+PageUp/PageDown belong to the tab
    // shortcuts.
    void testPageKeysMoveTheCurrentColumnByAScreenful()
    {
        MillerHarness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.loadMiller());
        QQuickItem *column = h.item("millerCurrentColumn");
        QVERIFY(column);
        column->forceActiveFocus();

        const int rowH = h.view.rootObject()->property("rowHeight").toInt();
        const int page = qMax(1, int(column->height() / rowH) - 1);
        const int count = h.model->rowCount();
        QVERIFY(count > 6 * page);
        auto cursor = [&] { return column->property("cursorIndex").toInt(); };
        auto top = [&] { return column->property("contentY").toReal(); };

        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), page);
        QCOMPARE(top(), qreal(page * rowH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 2 * page);
        QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), page);

        for (int i = 0; i < 5; ++i)
            QTest::keyClick(&h.view, Qt::Key_Down);
        const qreal offset = cursor() * rowH - top();
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor() * rowH - top(), offset);

        const int before = cursor();
        const qreal scrolled = top();
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ControlModifier);
        QCOMPARE(cursor(), before);
        QCOMPARE(top(), scrolled);

        QTest::keyClick(&h.view, Qt::Key_Home);
        QCOMPARE(cursor(), 0);
        QTest::keyClick(&h.view, Qt::Key_PageDown, Qt::ShiftModifier);
        QCOMPARE(cursor(), page);
        QCOMPARE(column->property("selectedIndices").toList().size(), page + 1);

        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), count - 1);
        for (int i = 0; i < count / page + 2; ++i)
            QTest::keyClick(&h.view, Qt::Key_PageUp);
        QCOMPARE(cursor(), 0);

        // With a selection and no cursor (a rubber band on a fresh view), paging
        // goes on from the last selected item, as Up/Down do.
        column->setProperty("selectedIndices", QVariantList({3}));
        column->setProperty("cursorIndex", -1);
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 3 + page);

        // With neither a cursor nor a selection, paging starts from the top row
        // on screen, wherever the view is scrolled to.
        column->setProperty("selectedIndices", QVariantList());
        column->setProperty("cursorIndex", -1);
        column->setProperty("contentY", qreal(10 * rowH));
        QTest::keyClick(&h.view, Qt::Key_PageDown);
        QCOMPARE(cursor(), 10 + page);
    }

    // A page key during a touchpad glide takes over: the glide must not carry
    // on afterwards and move the view away from the cursor it just placed.
    void testPageKeyDuringAWheelGlideTakesOver()
    {
        MillerHarness h;
        QStringList many;
        for (int i = 0; i < 200; ++i)
            many << QString("f%1.txt").arg(i, 3, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.loadMiller());
        QQuickItem *column = h.item("millerCurrentColumn");
        QVERIFY(column);
        column->forceActiveFocus();
        const int rowH = h.view.rootObject()->property("rowHeight").toInt();
        auto top = [&] { return column->property("contentY").toReal(); };

        const QPoint pos = column->mapToScene(QPointF(column->width() / 2, column->height() / 2)).toPoint();
        for (int i = 0; i < 5; ++i) {
            QWheelEvent ev(pos, h.view.mapToGlobal(pos), QPoint(0, -12), QPoint(0, -140),
                           Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
            QCoreApplication::sendEvent(&h.view, &ev);
            QTest::qWait(16);
        }
        // The swipe is over and the glide is running: wait for it to get going
        // rather than for a fixed time, which a loaded machine can overshoot.
        QTRY_VERIFY_WITH_TIMEOUT(top() > 100, 3000);

        QTest::keyClick(&h.view, Qt::Key_PageDown);
        const qreal placed = top();
        const int cursor = column->property("cursorIndex").toInt();
        QTest::qWait(1500);
        QCOMPARE(top(), placed);   // the glide did not carry on
        QVERIFY(cursor * rowH >= top() && cursor * rowH < top() + column->height());
    }

    // "Show in folder" must override the automatic first selection.
    void testFocusPathReplacesTheAutoSelectedFirstItem()
    {
        MillerHarness h;
        QStringList many;
        for (int i = 0; i < 30; ++i)
            many << QString("f%1.txt").arg(i, 2, 10, QLatin1Char('0'));
        h.files.createFiles(many);
        QVERIFY(h.loadMiller());
        QQuickItem *column = h.item("millerCurrentColumn");
        QVERIFY(column);

        column->setProperty("autoSelectFirst", true);   // what a path change leaves behind
        QVERIFY(QMetaObject::invokeMethod(column, "focusPath",
                                          Q_ARG(QVariant, h.files.filePath("f20.txt")), Q_ARG(QVariant, true)));
        const int row = column->property("cursorIndex").toInt();
        QVERIFY(row > 0);

        h.files.createFile("zz-new.txt");   // the folder changes under the view
        const int before = h.model->rowCount();
        QVERIFY(QMetaObject::invokeMethod(h.model, "refresh"));
        QTRY_COMPARE_WITH_TIMEOUT(h.model->rowCount(), before + 1, 5000);
        QTest::qWait(300);
        QCOMPARE(column->property("cursorIndex").toInt(), row);
    }

    void testLeftDividerDragChangesParentFraction()
    {
        MillerHarness h;
        QVERIFY(h.loadMiller());
        QQuickItem *divider = h.item("millerDivider_left");
        QQuickItem *parentColumn = h.item("millerParentColumn");
        QVERIFY(divider && parentColumn);
        QCOMPARE(int(parentColumn->width()), int(900 * 0.2));

        const QPoint start = h.center(divider);
        h.drag(start, start + QPoint(90, 0));   // +10% of a 900 px view

        QTRY_COMPARE(int(parentColumn->width()), int(900 * 0.3));
        QVERIFY(qAbs(h.config->millerFractions().value("parent").toDouble() - 0.3) < 0.005);
        QVERIFY(qAbs(h.config->millerFractions().value("current").toDouble() - 0.4) < 0.005);
    }

    void testRightDividerDragChangesCurrentFraction()
    {
        MillerHarness h;
        QVERIFY(h.loadMiller());
        QQuickItem *divider = h.item("millerDivider_right");
        QQuickItem *preview = h.item("millerPreviewColumn");
        QVERIFY(divider && preview);
        const int previewBefore = int(preview->width());

        const QPoint start = h.center(divider);
        h.drag(start, start + QPoint(-90, 0));

        QTRY_COMPARE(int(preview->width()), previewBefore + 90);
        QVERIFY(qAbs(h.config->millerFractions().value("current").toDouble() - 0.4) < 0.005);
        QVERIFY(qAbs(h.config->millerFractions().value("parent").toDouble() - 0.2) < 0.005);
    }

    void testDividersRespectMinimumWidth()
    {
        MillerHarness h;
        QVERIFY(h.loadMiller());
        QQuickItem *divider = h.item("millerDivider_left");
        QVERIFY(divider);
        h.drag(h.center(divider), h.center(divider) + QPoint(-400, 0));
        QVERIFY(h.config->millerFractions().value("parent").toDouble() >= ConfigManager::kMillerMinFraction - 1e-9);
    }

    // The owner calls reload() while PreviewLoader.path still holds the
    // previous value (the binding updates after the owner's handler). Going
    // from no selection to a file -- entering a folder auto-selects its first
    // item -- used to bail out on that stale "" and never load the file.
    void testPreviewLoaderLoadsWhenReloadSeesStaleEmptyPath()
    {
        TestDir files;
        files.createFiles({"a.txt"});
        QFile f(files.path() + "/a.txt");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hello preview\n");
        f.close();

        QQmlEngine engine;
        PreviewService previewService;
        engine.rootContext()->setContextProperty("previewService", &previewService);
        QQmlComponent component(&engine, QUrl::fromLocalFile(
            QStringLiteral(TEST_SOURCE_DIR "/src/qml/components/PreviewLoader.qml")));
        std::unique_ptr<QObject> loader(component.create());
        QVERIFY2(loader, qPrintable(component.errorString()));
        loader->setProperty("requester", "test");
        loader->setProperty("kind", "text");

        QMetaObject::invokeMethod(loader.get(), "reload");   // path still ""
        loader->setProperty("path", files.path() + "/a.txt");

        QTRY_VERIFY(loader->property("textPreview").toMap()
                        .value("content").toString().contains("hello preview"));
    }

    void testFileNameWithLineBreaksStaysOnOneLine()
    {
        MillerHarness h;
        const QString file = h.files.createFile(QStringLiteral("Optics\r\nreference\nnotes\u2028v2.txt"));
        QVERIFY(h.loadMiller());
        auto *current = h.item("millerCurrentColumn");
        QVERIFY(current);
        QVERIFY(QMetaObject::invokeMethod(h.view.rootObject(), "focusPath",
                                          Q_ARG(QVariant, file), Q_ARG(QVariant, true)));
        QTRY_VERIFY(current->hasActiveFocus());
        const int row = current->property("cursorIndex").toInt();
        QCOMPARE(h.model->filePath(row), file);
        QQuickItem *entry = nullptr;
        QVERIFY(QMetaObject::invokeMethod(current, "itemAtIndex",
                                          Q_RETURN_ARG(QQuickItem *, entry), Q_ARG(int, row)));
        QVERIFY(entry);
        auto *label = ViewHarness::findItem(entry, "millerCurrentName");
        QVERIFY(label);
        QCOMPARE(label->property("lineCount").toInt(), 1);
        QCOMPARE(label->property("text").toString(), QStringLiteral("Optics reference notes v2.txt"));
        QVERIFY(label->height() <= entry->height());

        QSignalSpy activation(h.view.rootObject(), SIGNAL(fileActivated(QString,bool)));
        QVERIFY(activation.isValid());
        QTest::keyClick(&h.view, Qt::Key_Return);
        QCOMPARE(activation.size(), 1);
        QCOMPARE(activation.takeFirst(), QVariantList({file, false}));
    }
};

QTEST_MAIN(TestMillerView)
#include "tst_millerview.moc"
