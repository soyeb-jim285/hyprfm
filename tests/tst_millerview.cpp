// Headless interaction test for the Miller view's draggable column dividers.
#include <QTest>
#include <QQmlComponent>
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
    // Opening a folder in the column view selects its first item once it has
    // loaded. A request for a particular file replaces that: the selection has
    // to stay on the file through the reloads that follow, not jump back to the
    // top (that is what "Show in folder" from another application relies on).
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
};

QTEST_MAIN(TestMillerView)
#include "tst_millerview.moc"
