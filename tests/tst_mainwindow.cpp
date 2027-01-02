// Whole-window harness: everything main.cpp wires up, loading the real
// Main.qml headless. Used for behaviour that only shows with the full item
// tree in place (event routing between overlays, toolbar, views).
#include <QTest>
#include <QJsonArray>
#include <QJsonDocument>
#include "services/filepicker.h"
#include <QSignalSpy>
#include <QGuiApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QMimeData>
#include <QStorageInfo>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QStyleHints>
#include <QTextDocument>
#include <algorithm>
#include <functional>
#include <QTemporaryDir>
#include <QWheelEvent>
#include "models/bookmarkmodel.h"
#include "models/devicemodel.h"
#include "models/filesystemmodel.h"
#include "models/recentfilesmodel.h"
#include "models/searchproxymodel.h"
#include "models/searchresultsmodel.h"
#include "models/tablistmodel.h"
#include "providers/iconprovider.h"
#include "providers/pdfpreviewprovider.h"
#include "providers/thumbnailprovider.h"
#include "services/clipboardmanager.h"
#include "services/configmanager.h"
#include "services/dependencychecker.h"
#include "services/diskusageservice.h"
#include "services/draghelper.h"
#include "services/fileoperations.h"
#include "services/metadataextractor.h"
#include "services/previewservice.h"
#include "services/remoteaccessservice.h"
#include "services/rcloneservice.h"
#include "services/runtimefeaturesservice.h"
#include "services/searchservice.h"
#include "services/sessionstate.h"
#include "services/themeloader.h"
#include "services/undomanager.h"

class FormatterStub : public QObject
{
    Q_OBJECT
public:
    Q_INVOKABLE void request(const QString &id, const QStringList &paths)
    {
        if (id == "community-sort" && paths == QStringList{"/tmp/z", "/tmp/a"})
            emit ready("a, z");
    }
signals:
    void ready(const QString &text);
    void failed(const QString &message);
};

class TestMainWindow : public QObject
{
    Q_OBJECT

    struct App {
        QTemporaryDir home;
        QTemporaryDir moduleDir;
        bool omitServices = false;
        bool sidebarOnly = false;
        QObject owner;
        QQmlApplicationEngine engine; // destroy QML before its context services
        TabListModel *tabModel = nullptr;
        SessionState *sessionState = nullptr;
        BookmarkModel *bookmarks = nullptr;
        SearchService *searchService = nullptr;
        SearchProxyModel *searchProxy = nullptr;
        QQuickWindow *window = nullptr;

        FilePicker *picker = nullptr;
        bool load(const QJsonObject &pickerRequest = {})
        {
            QDir().mkpath(moduleDir.path() + "/HyprFM");
            QFile src(QStringLiteral(TEST_MODULE_DIR "/HyprFM/qmldir"));
            QFile dst(moduleDir.path() + "/HyprFM/qmldir");
            if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly))
                return false;
            for (const QByteArray &line : src.readAll().split('\n'))
                if (!line.startsWith("prefer "))
                    dst.write(line + '\n');
            dst.close();
            QFile::link(QStringLiteral(TEST_MODULE_DIR "/HyprFM/qml"), moduleDir.path() + "/HyprFM/qml");

            if (QQuickStyle::name() != QStringLiteral("Basic")) QQuickStyle::setStyle("Basic");
            const QString configDir = home.path() + "/.config/hyprfm";
            QDir().mkpath(configDir);
            const QStringList themeDirs {QStringLiteral(TEST_SOURCE_DIR "/themes")};

            auto *config = new ConfigManager(configDir + "/config.toml", &owner, themeDirs);
            auto *theme = new ThemeLoader(&owner);
            theme->loadTheme(config->theme(), themeDirs);
            tabModel = new TabListModel(&owner);
            bookmarks = new BookmarkModel(&owner);
            QObject::connect(bookmarks, &BookmarkModel::bookmarksChanged, config, [this, config] {
                config->saveBookmarks(bookmarks->paths(), bookmarks->names(), bookmarks->savedSplits());
            });
            auto *fileOps = new FileOperations(&owner);
            auto *undoManager = new UndoManager(fileOps, &owner);
            auto *clipboard = new ClipboardManager(&owner);
            auto *fsModel = new FileSystemModel(&owner);
            fsModel->setRootPath(QStringLiteral(TEST_SOURCE_DIR "/src"));
            auto *splitFsModel = new FileSystemModel(&owner);
            auto *millerParentModel = new FileSystemModel(&owner);
            auto *millerPreviewModel = new FileSystemModel(&owner);
            auto *searchResults = new SearchResultsModel(&owner);
            searchProxy = new SearchProxyModel(&owner);
            searchProxy->setSourceModel(searchResults);
            auto *splitSearchResults = new SearchResultsModel(&owner);
            auto *splitSearchProxy = new SearchProxyModel(&owner);
            splitSearchProxy->setSourceModel(splitSearchResults);
            searchService = new SearchService(&owner);
            searchService->setResultsModel(searchResults);
            auto *splitSearchService = new SearchService(&owner);
            splitSearchService->setResultsModel(splitSearchResults);
            auto *previewService = new PreviewService(&owner);
            auto *metadataExtractor = omitServices ? nullptr : new MetadataExtractor(&owner);
            previewService->setMetadataExtractor(metadataExtractor);   // as main.cpp does
            auto *diskUsageService = omitServices ? nullptr : new DiskUsageService(&owner);
            auto *remoteAccessService = omitServices ? nullptr : new RemoteAccessService(&owner);
            auto *rcloneService = omitServices ? nullptr : new RcloneService(&owner);
            auto *runtimeFeatures = new RuntimeFeaturesService(&owner);
            auto *recentFiles = omitServices ? nullptr : new RecentFilesModel(configDir + "/recents.json", &owner);
            auto *devices = omitServices ? nullptr : new DeviceModel(&owner, true);
            auto *dependencies = new DependencyChecker(&owner);
            sessionState = new SessionState(&owner);
            auto *iconProvider = new IconProvider(config->iconTheme());
            engine.addImageProvider("thumbnail", new ThumbnailProvider);
            engine.addImageProvider("icon", iconProvider);
            engine.addImageProvider("pdfpreview", new PdfPreviewProvider);
            auto *dragHelper = new DragHelper(iconProvider, &owner);

            engine.addImportPath(moduleDir.path());
            engine.addImportPath(QStringLiteral(TEST_SOURCE_DIR "/src/qml"));
            QQmlContext *ctx = engine.rootContext();
            if (omitServices) {
                ctx->setContextProperty("availableViews", QStringList{"grid"});
                ctx->setContextProperty("activePluginIds", sidebarOnly ? QStringList{"sidebar"} : QStringList{});
            }
            ctx->setContextProperty("config", config);
            ctx->setContextProperty("pluginReport", QVariantMap{
                {"profile", "standard"}, {"safeMode", false}, {"warnings", QStringList{}},
                {"plugins", QVariantList{QVariantMap{{"id", "git"}, {"name", "Git status"},
                    {"reason", "active"}, {"preference", "auto"}}}}});
            ctx->setContextProperty("theme", theme);
            ctx->setContextProperty("tabModel", tabModel);
            ctx->setContextProperty("bookmarks", omitServices ? nullptr : bookmarks);
            ctx->setContextProperty("fileOps", fileOps);
            ctx->setContextProperty("undoManager", undoManager);
            ctx->setContextProperty("clipboard", clipboard);
            ctx->setContextProperty("dragHelper", dragHelper);
            ctx->setContextProperty("fsModel", fsModel);
            ctx->setContextProperty("splitFsModel", splitFsModel);
            ctx->setContextProperty("millerParentModel", millerParentModel);
            ctx->setContextProperty("millerPreviewModel", millerPreviewModel);
            ctx->setContextProperty("splitMillerParentModel", new FileSystemModel(&owner));
            ctx->setContextProperty("splitMillerPreviewModel", new FileSystemModel(&owner));
            ctx->setContextProperty("folderFilter", new SearchProxyModel(&owner, false));
            ctx->setContextProperty("splitFolderFilter", new SearchProxyModel(&owner, false));
            ctx->setContextProperty("devices", devices);
            ctx->setContextProperty("recentFiles", recentFiles);
            ctx->setContextProperty("searchProxy", omitServices ? nullptr : searchProxy);
            ctx->setContextProperty("searchResults", omitServices ? nullptr : searchResults);
            ctx->setContextProperty("searchService", omitServices ? nullptr : searchService);
            ctx->setContextProperty("splitSearchProxy", omitServices ? nullptr : splitSearchProxy);
            ctx->setContextProperty("splitSearchResults", omitServices ? nullptr : splitSearchResults);
            ctx->setContextProperty("splitSearchService", omitServices ? nullptr : splitSearchService);
            ctx->setContextProperty("previewService", previewService);
            ctx->setContextProperty("metadataExtractor", metadataExtractor);
            ctx->setContextProperty("diskUsageService", diskUsageService);
            ctx->setContextProperty("remoteAccessService", remoteAccessService);
            ctx->setContextProperty("rcloneService", rcloneService);
            ctx->setContextProperty("runtimeFeatures", runtimeFeatures);
            ctx->setContextProperty("dependencies", dependencies);
            ctx->setContextProperty("sessionState", sessionState);

            if (!pickerRequest.isEmpty()) {
                picker = new FilePicker(pickerRequest, &owner);
                picker->setSourceModel(fsModel);
                fsModel->setRootPath(picker->initialFolder());
                ctx->setContextProperty("picker", picker);
            }
            engine.load(QUrl::fromLocalFile(picker ? QStringLiteral(TEST_SOURCE_DIR "/src/qml/FilePicker.qml")
                                                 : QStringLiteral(TEST_SOURCE_DIR "/src/qml/Main.qml")));
            if (engine.rootObjects().isEmpty())
                return false;
            window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
            if (!window)
                return false;
            if (!picker) window->resize(1100, 700);
            window->show();
            return QTest::qWaitForWindowExposed(window);
        }

        static QQuickItem *findItem(QQuickItem *parent, const QString &name)
        {
            for (QQuickItem *child : parent->childItems()) {
                if (child->objectName() == name)
                    return child;
                if (QQuickItem *hit = findItem(child, name))
                    return hit;
            }
            return nullptr;
        }
        QQuickItem *item(const QString &name) { return findItem(window->contentItem(), name); }
        static QQuickItem *findText(QQuickItem *parent, const QString &text)
        {
            for (QQuickItem *child : parent->childItems()) {
                if (child->property("text").toString() == text)
                    return child;
                if (QQuickItem *hit = findText(child, text))
                    return hit;
            }
            return nullptr;
        }
        static QQuickItem *findTextContaining(QQuickItem *parent, const QString &text)
        {
            for (QQuickItem *child : parent->childItems()) {
                if (child->property("text").toString().contains(text))
                    return child;
                if (QQuickItem *hit = findTextContaining(child, text))
                    return hit;
            }
            return nullptr;
        }
        QPoint center(QQuickItem *it) { return it->mapToScene(QPointF(it->width() / 2, it->height() / 2)).toPoint(); }
        void wheel(const QPoint &pos, const QPoint &angle)
        {
            QWheelEvent ev(pos, window->mapToGlobal(pos), QPoint(), angle,
                           Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(window, &ev);
        }
    };

private slots:
    void testFilePickerSaveAndOverwrite()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QString::fromUtf8("lezione è #1.pdf"));
        QFile existing(path);
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.write("original"); existing.close();
        App app;
        QVERIFY(app.load(QJsonObject{{"mode", "save"}, {"current_folder", dir.path()},
                                     {"current_name", QFileInfo(path).fileName()}}));
        QCOMPARE(app.window->size(), QSize(980, 640));
        QCOMPARE(app.window->type(), Qt::Dialog);
        QVERIFY(app.window->flags().testFlag(Qt::FramelessWindowHint));
        QSignalSpy complete(app.picker, &FilePicker::completed);
        QSignalSpy overwrite(app.picker, &FilePicker::overwriteRequested);
        auto *filename = app.item("pickerFilename");
        QVERIFY(filename);
        QCOMPARE(filename->property("text").toString(), QFileInfo(path).fileName());
        QVERIFY(!app.picker->submit(dir.path(), "../escape", {}));
        QVERIFY(!app.picker->submit(dir.path(), QFileInfo(path).fileName(), {}));
        QCOMPARE(overwrite.size(), 1);
        QCOMPARE(complete.size(), 0);
        QVERIFY(QMetaObject::invokeMethod(app.item("pickerOverwrite"), "accept"));
        QCOMPARE(complete.size(), 1);
        QCOMPARE(complete.first().first().toJsonObject().value("uris").toArray().first().toString(),
                 QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded));
        QVERIFY(existing.open(QIODevice::ReadOnly));
        QCOMPARE(existing.readAll(), QByteArray("original"));
        filename->setProperty("text", "new.pdf");
        QVERIFY(QMetaObject::invokeMethod(app.window, "submit", Q_ARG(QVariant, false)));
        QCOMPARE(complete.size(), 2);
        QVERIFY(!QFileInfo::exists(dir.filePath("new.pdf")));
        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTRY_VERIFY(!app.item("pickerOverwrite")->isVisible());
            app.window->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB"));
        }
    }

    void testFilePickerCompactLayoutAndControls()
    {
        QTemporaryDir dir;
        const QString downloads = dir.filePath("Downloads");
        QVERIFY(QDir().mkpath(downloads));
        for (const auto &name : {"Documents", "Images", "Projects"})
            QVERIFY(QDir(downloads).mkdir(name));
        for (const auto &name : {"Lecture notes.pdf", "Research.pdf", "Report.pdf", "Reading list.txt", "References.csv"}) {
            QFile file(downloads + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly)); file.write("fixture");
        }
        QJsonArray filters{QJsonObject{{"name", "All files"}, {"rules", QJsonArray{QJsonObject{{"type", 0}, {"pattern", "*"}}}}},
                           QJsonObject{{"name", "PDF documents"}, {"rules", QJsonArray{QJsonObject{{"type", 0}, {"pattern", "*.pdf"}}}}}};
        App app;
        QVERIFY(app.load(QJsonObject{{"mode", "save"}, {"current_folder", downloads},
                                    {"current_name", "Lecture notes.pdf"}, {"filters", filters}}));
        QCOMPARE(app.window->size(), QSize(980, 640));
        auto *filename = app.item("pickerFilename");
        auto *accept = app.item("pickerAccept");
        auto *cancel = app.item("pickerCancel");
        auto *toolbar = app.item("pickerToolbar");
        QVERIFY(filename && accept && cancel && toolbar);
        QVERIFY(toolbar->property("filePickerMode").toBool());
        QVERIFY(!app.item("viewModeButton_miller"));
        auto *listButton = app.item("viewModeButton_detailed");
        QVERIFY(listButton);
        QTest::mouseClick(app.window, Qt::LeftButton, Qt::NoModifier,
                          listButton->mapToScene(QPointF(listButton->width()/2, listButton->height()/2)).toPoint());
        QCOMPARE(app.window->property("viewMode").toString(), QStringLiteral("detailed"));
        if (qEnvironmentVariableIsSet("HYPRFM_COMPACT_GRAB")) {
            QTest::qWait(400);
            app.window->grabWindow().save(qEnvironmentVariable("HYPRFM_COMPACT_GRAB"));
        }
        auto *newFolder = app.item("pickerNewFolder");
        QVERIFY(newFolder);
        QVERIFY(QMetaObject::invokeMethod(newFolder, "open"));
        QTRY_VERIFY(newFolder->isVisible());
        app.item("pickerFolderName")->setProperty("text", "New folder");
        QVERIFY(QMetaObject::invokeMethod(newFolder, "createFolder"));
        QVERIFY(QFileInfo(downloads + "/New folder").isDir());
        QTRY_VERIFY(!newFolder->isVisible());
        app.window->resize(620, 400);
        QTest::qWait(100);
        QVERIFY(!app.item("pickerSidebar")->isVisible());
        const QRectF bounds(0, 0, 620, 400);
        for (auto *item : {filename, accept, cancel, toolbar})
            QVERIFY2(bounds.contains(item->mapRectToScene(item->boundingRect())), qPrintable(item->objectName()));
        QVERIFY(filename->width() > 400);
        QSignalSpy complete(app.picker, &FilePicker::completed);
        filename->setProperty("text", "New document.pdf");
        accept->forceActiveFocus();
        QTest::keyClick(app.window, Qt::Key_Return);
        QCOMPARE(complete.size(), 1);
    }

    void testFilePickerBackReturnsToStartFolder()
    {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("sub"));
        App app;
        QVERIFY(app.load(QJsonObject{{"mode", "open"}, {"current_folder", dir.path()}}));
        auto *fs = qobject_cast<FileSystemModel *>(app.picker->sourceModel());
        QVERIFY(fs);
        const QString start = fs->rootPath();

        QVERIFY(QMetaObject::invokeMethod(app.window, "navigate",
                                          Q_ARG(QVariant, dir.filePath("sub")), Q_ARG(QVariant, true)));
        QCOMPARE(fs->rootPath(), dir.filePath("sub"));

        QVERIFY(QMetaObject::invokeMethod(app.window, "goBack"));
        QCOMPARE(fs->rootPath(), start);
    }

    void testFilePickerEscapeClosesOpenDropdownFirst()
    {
        App app;
        QVERIFY(app.load(QJsonObject{{"mode", "open"}}));
        app.window->show();
        auto *filter = app.window->findChild<QObject *>("pickerFilter");
        QVERIFY(filter);
        filter->setProperty("dropdownOpen", true);

        QVERIFY(QMetaObject::invokeMethod(app.window, "handleEscape"));
        QCOMPARE(filter->property("dropdownOpen").toBool(), false);
        QVERIFY(app.window->isVisible());

        QVERIFY(QMetaObject::invokeMethod(app.window, "handleEscape"));
        QVERIFY(!app.window->isVisible());
    }

    void testFilePickerStripsMarkupFromAppLabels()
    {
        const QString markup = QStringLiteral("<img src=\"http://example.invalid/x?leak=1\">");
        const QJsonObject item{{"id", "a"}, {"label", markup}};
        FilePicker picker(QJsonObject{
            {"title", markup}, {"accept_label", markup},
            {"filters", QJsonArray{QJsonObject{{"name", markup}, {"rules", QJsonArray{}}}}},
            {"choices", QJsonArray{QJsonObject{{"id", "c"}, {"label", markup}, {"items", QJsonArray{item}}}}}});

        const QString options = QString::fromUtf8(
            QJsonDocument(QJsonObject::fromVariantMap(picker.options())).toJson());
        QVERIFY2(!options.contains(u'<'), qPrintable(options));
        QVERIFY(options.contains(QStringLiteral("img src"))); // the text itself survives
        QCOMPARE(picker.options().value("choices").toList().first().toMap().value("id").toString(),
                 QStringLiteral("c"));
    }

    void testFilePickerFiltersSelectionAndFolders()
    {
        QTemporaryDir dir;
        for (const auto &name : {"test.pdf", "photo.png", "another.pdf"}) {
            QFile file(dir.filePath(name)); QVERIFY(file.open(QIODevice::WriteOnly));
        }
        QVERIFY(QDir(dir.path()).mkdir("subfolder"));
        FileSystemModel fs;
        QJsonArray filters{QJsonObject{{"name", "PDF"}, {"rules", QJsonArray{QJsonObject{{"type", 0}, {"pattern", "*.pdf"}}}}}};
        FilePicker picker(QJsonObject{{"mode", "open"}, {"filters", filters}});
        picker.setSourceModel(&fs);
        QVERIFY(picker.navigate(dir.path()));
        QTRY_COMPARE(picker.rowCount(), 3); // Two PDFs, plus navigable directories.
        QSignalSpy complete(&picker, &FilePicker::completed);
        QVERIFY(!picker.submit(dir.path(), {}, {dir.filePath("test.pdf"), dir.filePath("another.pdf")}));
        QVERIFY(!picker.submit(dir.path(), {}, {dir.filePath("missing.pdf")}));
        QVERIFY(!picker.submit(dir.path(), {}, {dir.filePath("subfolder")}));
        QVERIFY(picker.submit(dir.path(), {}, {dir.filePath("test.pdf")}));
        QCOMPARE(complete.size(), 1);
        FilePicker multi(QJsonObject{{"mode", "open"}, {"multiple", true}});
        multi.setSourceModel(&fs);
        QVERIFY(multi.submit(dir.path(), {}, {dir.filePath("test.pdf"), dir.filePath("another.pdf")}));
        FilePicker folder(QJsonObject{{"mode", "open"}, {"directory", true}});
        folder.setSourceModel(&fs);
        QTRY_COMPARE(folder.rowCount(), 1);
        QVERIFY(folder.submit(dir.path(), {}, {}));
        QVERIFY(!folder.navigate("network:///"));
        FilePicker batch(QJsonObject{{"mode", "save_files"}, {"directory", true}, {"files", QJsonArray{"test.pdf", "test.pdf"}}});
        batch.setSourceModel(&fs);
        QSignalSpy batchComplete(&batch, &FilePicker::completed);
        QVERIFY(batch.submit(dir.path(), {}, {}));
        auto uris = batchComplete.first().first().toJsonObject().value("uris").toArray();
        QCOMPARE(uris.size(), 2);
        QVERIFY(uris[0] != uris[1]);
        QVERIFY(!QFileInfo::exists(QUrl(uris[0].toString()).toLocalFile()));
    }
    // #74: an unreadable folder shows why in the view, not an empty grid.
    void testUnreadableFolderShowsLoadError()
    {
        App app;
        QVERIFY(app.load());

        QTemporaryDir dir;
        const QString locked = dir.path() + "/locked";
        QVERIFY(QDir().mkpath(locked));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::Permissions()));
        auto restore = qScopeGuard([&] {
            QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        });
        if (QDir(locked).isReadable())
            QSKIP("running as root: permissions are not enforced");

        QQuickItem *view = app.item(QStringLiteral("primaryFileView"));
        QVERIFY(view);
        QQuickItem *errorText = view->findChild<QQuickItem *>(QStringLiteral("loadErrorText"));
        QVERIFY(errorText);

        app.tabModel->activeTab()->navigateTo(locked);
        QTRY_VERIFY(errorText->isVisible());
        QVERIFY(errorText->property("text").toString().contains(QStringLiteral("permission")));

        app.tabModel->activeTab()->navigateTo(dir.path());
        QTRY_VERIFY(!errorText->isVisible());
    }

    // Search results land in the proxy, but the view and the status bar have
    // to show them: the grid is bound to the proxy through paneModel() and
    // the item count reads the proxy's rowCount().
    void testSearchResultsReachTheGridAndStatusBar()
    {
        App app;
        QVERIFY(app.load());

        QTemporaryDir dir;
        QDir().mkpath(dir.path() + "/Final Project");
        for (const char *name : {"final_report.txt", "notfinal.md", "other.txt",
                                 "Final Project/report.pdf", "Final Project/final.txt"}) {
            QFile f(dir.path() + "/" + name);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("x");
        }

        app.tabModel->activeTab()->navigateTo(dir.path());
        QTRY_COMPARE(app.tabModel->activeTab()->currentPath(), dir.path());

        QVERIFY(QMetaObject::invokeMethod(app.window, "openSearch"));
        QTRY_VERIFY(app.window->property("searchMode").toBool());
        QSignalSpy finished(app.searchService, &SearchService::searchFinished);
        QVERIFY(QMetaObject::invokeMethod(app.window, "handleSearchQuery",
                                          Q_ARG(QVariant, QStringLiteral("final"))));
        QTRY_VERIFY_WITH_TIMEOUT(finished.count() > 0, 10000);
        QVERIFY(app.searchProxy->rowCount() > 0);

        QQuickItem *view = app.item(QStringLiteral("primaryFileView"));
        QVERIFY(view);
        QObject *grid = view->property("gridViewItem").value<QObject *>();
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("count").toInt(), app.searchProxy->rowCount());
        // count follows the model even when every delegate fails to build
        // (a required property the model doesn't supply), so look for the
        // label a delegate draws.
        // The matched part of the name is marked up in accent + bold.
        // (The grid also keeps a hidden plain-text copy for measuring, so
        // look for the markup itself.)
        const QString marked = QStringLiteral("<b>final</b></font>_report.txt");
        QTRY_VERIFY(App::findTextContaining(view, marked));
        QQuickItem *label = App::findTextContaining(view, marked);
        QCOMPARE(label->property("textFormat").toInt(), 4 /* Text.StyledText */);

        QQuickItem *statusBar = app.item(QStringLiteral("statusBar"));
        QVERIFY(statusBar);
        QTRY_COMPARE(statusBar->property("itemCount").toInt(), app.searchProxy->rowCount());

        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTest::qWait(800);   // let the add transition finish
            app.window->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB"));
        }

        // #72: emptying the field keeps search open but shows the folder
        // again (4 entries), not the cleared results.
        QVERIFY(QMetaObject::invokeMethod(app.window, "handleSearchQuery",
                                          Q_ARG(QVariant, QString())));
        QVERIFY(app.window->property("searchMode").toBool());
        QTRY_COMPARE(grid->property("count").toInt(), 4);
        QTRY_COMPARE(statusBar->property("itemCount").toInt(), 4);
    }

    // Clicking the current folder or the empty space in the breadcrumb edits
    // the path (#62); the other segments still navigate.
    void testBreadcrumbCurrentFolderClickEditsPath()
    {
        App app;
        QVERIFY(app.load());

        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.path() + "/crumbparent/crumbcurrent"));
        app.tabModel->activeTab()->navigateTo(dir.path() + "/crumbparent/crumbcurrent");
        QTRY_VERIFY(App::findText(app.window->contentItem(), QStringLiteral("crumbcurrent")));
        QTest::qWait(100);   // navigating queues a pane focus; let it land first

        QQuickItem *current = App::findText(app.window->contentItem(), QStringLiteral("crumbcurrent"));
        QQuickItem *breadcrumb = current;
        while (breadcrumb && !breadcrumb->property("editMode").isValid())
            breadcrumb = breadcrumb->parentItem();
        QVERIFY(breadcrumb);
        QVERIFY(!breadcrumb->property("editMode").toBool());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(current));
        QTRY_VERIFY(breadcrumb->property("editMode").toBool());
        QTest::qWait(600);   // the editor closes itself when it loses focus
        QVERIFY(breadcrumb->property("editMode").toBool());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!breadcrumb->property("editMode").toBool());

        QQuickItem *parent = App::findText(breadcrumb, QStringLiteral("crumbparent"));
        QVERIFY(parent);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(parent));
        QTRY_COMPARE(app.tabModel->activeTab()->currentPath(), dir.path() + "/crumbparent");
        QVERIFY(!breadcrumb->property("editMode").toBool());

        // At / the bar has no segments: all of it is empty space.
        app.tabModel->activeTab()->navigateTo(QStringLiteral("/"));
        QTRY_VERIFY(!App::findText(breadcrumb, QStringLiteral("crumbparent")));
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(breadcrumb));
        QTRY_VERIFY(breadcrumb->property("editMode").toBool());
        QTest::qWait(600);
        QVERIFY(breadcrumb->property("editMode").toBool());
    }

    // Hovering a toolbar button names it and its shortcut (#63), and the
    // chip has a real size: Quill's Tooltip once rendered 0x0 with no
    // background.
    void testToolbarTooltipShowsShortcut()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Binding loop")));
        App app;
        QVERIFY(app.load());
        QQuickItem *grid = app.item(QStringLiteral("viewModeButton_grid"));
        QVERIFY(grid);
        QTest::mouseMove(app.window, app.center(grid));
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();
        const QString keys = config->property("shortcutMap").toMap().value("grid_view").toString();
        QVERIFY(!keys.isEmpty());
        const QString text = QStringLiteral("Grid view  (") + keys + ")";
        QTRY_VERIFY_WITH_TIMEOUT(App::findText(app.window->contentItem(), text), 3000);
        QQuickItem *label = App::findText(app.window->contentItem(), text);
        QTRY_VERIFY(label->isVisible() && label->parentItem()->width() > label->implicitWidth());
        QVERIFY(label->parentItem()->height() > label->implicitHeight());

        // Shortcuts are user settings: a remap shows without a restart.
        const QVariantMap remapped{{QStringLiteral("grid_view"), QStringLiteral("Ctrl+9")}};
        QVERIFY(QMetaObject::invokeMethod(config, "saveShortcuts", Q_ARG(QVariantMap, remapped)));
        QTRY_VERIFY(App::findText(app.window->contentItem(), "Grid view  (Ctrl+9)"));

        // Leaving fades the tooltip out and then unloads it.
        QTest::mouseMove(app.window, QPoint(app.window->width() / 2, app.window->height() / 2));
        QTRY_VERIFY(!App::findText(app.window->contentItem(), "Grid view  (Ctrl+9)"));
    }

    // Every dropdown in Settings is fed by a list built in
    // syncFromCurrentState(). Miss one and the control renders empty with no
    // error anywhere, which is exactly how the light/dark theme pickers
    // shipped blank.
    // #60: Settings has an About page with the running version.
    void testOptionalServicesAbsent()
    {
        App app;
        app.omitServices = true;
        QVERIFY(app.load());
        QVERIFY(!app.window->property("currentSelectedSizePending").toBool());
        QVERIFY(!app.engine.rootContext()->contextProperty("diskUsageService").value<QObject *>());
        auto *tab = app.tabModel->activeTab();
        tab->setViewMode("miller");
        QCOMPARE(tab->viewMode(), QString("miller"));
        QCOMPARE(app.window->property("effectiveView").toString(), QString("grid"));
        QVERIFY(!app.item("viewModeButton_miller"));
        QVERIFY(!app.item("viewModeButton_detailed"));
        QVERIFY(!app.window->property("quickPreviewEnabled").toBool());
        QVERIFY(!app.item("sidebarPanel"));
        QVERIFY(!app.window->property("sidebarVisible").toBool());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSearch"));
        QVERIFY(!app.window->property("searchMode").toBool());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openRecents"));
        QVERIFY(!app.window->property("isRecentsView").toBool());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openRemoteConnectDialog"));
        QVERIFY(!app.window->property("remoteConnectDialog").value<QObject *>());
        QTemporaryDir files;
        QFile file(files.filePath("sample.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("sample");
        file.close();
        tab->navigateTo(files.path());
        auto *grid = app.item("primaryFileView")->property("gridViewItem").value<QQuickItem *>();
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("count").toInt(), 1);
        QVERIFY(QMetaObject::invokeMethod(grid, "selectAll"));
        QTRY_VERIFY(app.window->property("currentSelectedSize").toString().startsWith("6"));
    }

    void testSidebarWithoutBookmarks()
    {
        App app;
        app.omitServices = true;
        app.sidebarOnly = true;
        QVERIFY(app.load());
        auto *sidebar = app.item("sidebarPanel");
        QVERIFY(sidebar);
        QVERIFY(!app.window->property("activeSplitUnsaved").toBool());
        auto *separator = app.item("quickAccessSeparator");
        auto *split = app.item("activeSplitRow");
        QVERIFY(separator && !separator->isVisible());
        QVERIFY(split && !split->isVisible());
    }

    void testPluginSettings()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        auto *panel = app.window->findChild<QQuickWindow *>("settingsPanel");
        QVERIFY(panel);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 5)));
        QTRY_VERIFY(App::findText(panel->contentItem(), "Git status (active)"));
        QVERIFY(QMetaObject::invokeMethod(panel, "changePlugin",
            Q_ARG(QVariant, QString("git")), Q_ARG(QVariant, QString("disabled"))));
        QVERIFY(panel->property("pluginMessage").toString().startsWith("Saved."));
    }

    void testSettingsAboutShowsVersion()
    {
        QCoreApplication::setApplicationVersion(QStringLiteral("v9.9.9-test"));
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 4)));
        auto *panelWindow = qobject_cast<QQuickWindow *>(panel);
        QVERIFY(panelWindow);
        QTRY_VERIFY(App::findText(panelWindow->contentItem(), QStringLiteral("v9.9.9-test")));
    }

    // The "restore tabs" setting is in the Layout page, starts on, and a click
    // on it ends up in config.toml.
    void testSettingsRestoreTabsToggleSavesTheSetting()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        auto *panelWindow = qobject_cast<QQuickWindow *>(panel);
        QVERIFY(panelWindow);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 1)));
        QVERIFY(panel->property("draftRestoreTabs").toBool());

        std::function<QQuickItem *(QQuickItem *)> findToggle = [&](QQuickItem *parent) -> QQuickItem * {
            for (QQuickItem *child : parent->childItems()) {
                if (child->property("label").toString() == QStringLiteral("Reopen tabs from the last session"))
                    return child;
                if (QQuickItem *hit = findToggle(child))
                    return hit;
            }
            return nullptr;
        };
        QQuickItem *toggle = nullptr;
        QTRY_VERIFY((toggle = findToggle(panelWindow->contentItem())) != nullptr);
        QVERIFY(toggle->property("checked").toBool());

        QVERIFY(QMetaObject::invokeMethod(toggle, "toggled", Q_ARG(bool, false)));
        auto saved = [&] {
            QFile config(app.home.path() + "/.config/hyprfm/config.toml");
            return config.open(QIODevice::ReadOnly | QIODevice::Text)
                && QString::fromUtf8(config.readAll()).contains(QStringLiteral("restore_tabs = false"));
        };
        QTRY_VERIFY2(saved(), "restore_tabs = false should be in config.toml");
    }

    void testSettingsDropdownsAreAllPopulated()
    {
        App app;
        QVERIFY(app.load());
        // The panel is only created the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);

        for (const char *list : {"themeOptions", "lightThemeOptions", "darkThemeOptions",
                                 "iconThemeOptions", "fontOptions"}) {
            const QVariantList values = panel->property(list).toList();
            QVERIFY2(!values.isEmpty(), list);
        }

        // And the value each picker starts on has to exist in its own list,
        // or the control opens on a blank row.
        for (const auto &[draft, list] : {std::pair{"draftTheme", "themeOptions"},
                                          std::pair{"draftLightTheme", "lightThemeOptions"},
                                          std::pair{"draftDarkTheme", "darkThemeOptions"}}) {
            const QString value = panel->property(draft).toString();
            QVERIFY2(!value.isEmpty(), draft);
            QVERIFY2(panel->property(list).toList().contains(value), draft);
        }
    }

    // minimumHeight used to be bound to the live window height, so once the
    // compositor grew the settings window the minimum grew with it and the
    // window could never be shrunk back down. (The horizontal direction always
    // worked because minimumWidth is a fixed dialogWidth.) Growing the window
    // must leave the minimum untouched.
    void testSettingsWindowCanShrinkBackAfterGrowing()
    {
        App app;
        QVERIFY(app.load());
        // The panel is only created the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);

        const int minHeight = panel->property("minimumHeight").toInt();
        QVERIFY(minHeight > 0);
        panel->setProperty("height", minHeight + 200);
        QTRY_COMPARE(panel->property("minimumHeight").toInt(), minHeight);
    }

    // The Dark Mode switch changes the theme without going through the Theme
    // dropdown, and Quill's Dropdown breaks its own currentIndex binding the
    // first time a row is picked. Together that left the field naming one
    // theme while the app rendered another.
    void testThemeFieldFollowsTheDarkModeSwitch()
    {
        App app;
        QVERIFY(app.load());
        // The panel is only created the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);

        QObject *dropdown = app.window->findChild<QObject *>(QStringLiteral("themeDropdown"));
        QVERIFY(dropdown);
        const QVariantList options = panel->property("themeOptions").toList();
        QVERIFY(options.size() > 1);

        // Pick a theme that is genuinely not the current one, or setDraftTheme
        // is a no-op and the test proves nothing.
        const QString current = panel->property("draftTheme").toString();
        int otherIndex = -1;
        for (int i = 0; i < options.size(); ++i) {
            if (options.at(i).toString() != current) { otherIndex = i; break; }
        }
        QVERIFY(otherIndex >= 0);
        const QString other = options.at(otherIndex).toString();

        // Pick a row the way a user would. The Dropdown reports the choice and
        // the panel moves currentIndex through its binding; the Dropdown must
        // not write to it, or that binding is gone and every later change from
        // elsewhere stops showing up.
        const int pickIndex = otherIndex == 0 ? 1 : 0;
        QVERIFY(QMetaObject::invokeMethod(dropdown, "_commit", Q_ARG(QVariant, pickIndex)));
        QCOMPARE(dropdown->property("currentIndex").toInt(), pickIndex);

        QVERIFY(QMetaObject::invokeMethod(panel, "setDraftTheme", Q_ARG(QVariant, other)));

        QCOMPARE(panel->property("draftTheme").toString(), other);
        QCOMPARE(dropdown->property("currentIndex").toInt(), otherIndex);
    }

    // The list used to be its own native window placed by screen
    // coordinates, which Wayland does not expose: on GNOME it opened far
    // below the field. It now lives in the settings window, right under the
    // field, and opening a second dropdown closes the first.
    void testSettingsDropdownOpensAtItsFieldAndClosesTheOther()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        auto *panel = qobject_cast<QQuickWindow *>(
            app.window->findChild<QObject *>(QStringLiteral("settingsPanel")));
        QVERIFY(panel);
        QTRY_VERIFY(panel->isExposed());

        QList<QQuickItem *> dropdowns;
        for (QQuickItem *item : app.window->findChildren<QQuickItem *>()) {
            if (item->metaObject()->indexOfProperty("dropdownOpen") >= 0
                && item->window() == panel && item->isVisible() && item->width() > 0)
                dropdowns.append(item);
        }
        // Top to bottom.
        std::sort(dropdowns.begin(), dropdowns.end(), [](QQuickItem *a, QQuickItem *b) {
            return a->mapToScene(QPointF()).y() < b->mapToScene(QPointF()).y();
        });
        QVERIFY2(dropdowns.size() >= 2, "the first settings page has two dropdowns");
        // Open the lower one first: its list hangs below it, so the upper
        // field stays clickable.
        QQuickItem *first = dropdowns.at(1);
        QQuickItem *second = dropdowns.at(0);
        auto popupOf = [](QQuickItem *d) { return d->findChild<QObject *>(QStringLiteral("dropdownPopup")); };
        QObject *firstPopup = popupOf(first);
        QObject *secondPopup = popupOf(second);
        QVERIFY(firstPopup && secondPopup);

        // The field is the right-hand part of the row; click near its end.
        auto fieldPoint = [](QQuickItem *d) {
            return d->mapToScene(QPointF(d->width() - 20, 17)).toPoint();
        };

        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTest::qWait(300);
            panel->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB") + QStringLiteral("-dropdown-closed.png"));
        }

        QTest::mouseClick(panel, Qt::LeftButton, {}, fieldPoint(first));
        QTRY_VERIFY(firstPopup->property("opened").toBool());
        // Right under the field: field bottom (34) plus the 6 px gap, or above it.
        const qreal y = firstPopup->property("y").toReal();
        const qreal h = firstPopup->property("height").toReal();
        QVERIFY2(qFuzzyCompare(y, 40.0) || qFuzzyCompare(y, -h - 6),
                 qPrintable(QStringLiteral("popup y %1").arg(y)));

        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTest::qWait(300);
            panel->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB") + QStringLiteral("-dropdown.png"));
        }

        // One click on the other field closes this one and opens that one.
        QTest::mouseClick(panel, Qt::LeftButton, {}, fieldPoint(second));
        QTRY_VERIFY(secondPopup->property("opened").toBool());
        QTRY_VERIFY(!firstPopup->property("visible").toBool());
        QVERIFY(!first->property("dropdownOpen").toBool());

        // Clicking its own field again closes it.
        QTest::mouseClick(panel, Qt::LeftButton, {}, fieldPoint(second));
        QTRY_VERIFY(!secondPopup->property("visible").toBool());
        QVERIFY(!second->property("dropdownOpen").toBool());

        // And it opens again after closing itself.
        QTest::mouseClick(panel, Qt::LeftButton, {}, fieldPoint(second));
        QTRY_VERIFY(secondPopup->property("opened").toBool());
        QTest::keyClick(panel, Qt::Key_Escape);
        QTRY_VERIFY(!secondPopup->property("visible").toBool());
        QVERIFY(!second->property("dropdownOpen").toBool());

        // Clicking a row picks it. A press on the list once counted as
        // outside the field and closed the list before the click landed.
        QTest::mouseClick(panel, Qt::LeftButton, {}, fieldPoint(second));
        QTRY_VERIFY(secondPopup->property("opened").toBool());
        QSignalSpy picked(second, SIGNAL(selected(int,QString)));
        const int before = second->property("currentIndex").toInt();
        const int target = before == 0 ? 1 : 0;
        QQuickItem *list = secondPopup->property("contentItem").value<QQuickItem *>();
        QVERIFY(list);
        QTest::qWait(250);   // let the open animation settle
        // Rows are 32 px under a 5 px margin, scrolled so the current one is
        // centred; find the target row's delegate instead of guessing.
        QQuickItem *row = nullptr;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
            if (item->property("modelData").isValid() && item->property("index").toInt() == target
                && item->isVisible())
                row = item;
            for (QQuickItem *child : item->childItems())
                walk(child);
        };
        walk(list);
        QVERIFY(row);
        QTest::mouseClick(panel, Qt::LeftButton, {},
                          row->mapToScene(QPointF(row->width() / 2, row->height() / 2)).toPoint());
        QTRY_COMPARE(picked.count(), 1);
        QCOMPARE(picked.at(0).at(0).toInt(), target);
        QTRY_VERIFY(!secondPopup->property("visible").toBool());

        // The top dropdown is Theme: the pick has to reach the config.
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();
        QTRY_COMPARE(config->property("theme").toString(), picked.at(0).at(1).toString());
    }

    // "Default sort" sits low on the Layout page. Its list has to open inside
    // the settings window, flipping above the field when there is no room.
    void testLowSettingsDropdownStaysInsideTheWindow()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        auto *panel = qobject_cast<QQuickWindow *>(
            app.window->findChild<QObject *>(QStringLiteral("settingsPanel")));
        QVERIFY(panel);
        QTRY_VERIFY(panel->isExposed());
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 1)));

        QQuickItem *sort = nullptr;
        QTRY_VERIFY([&] {
            for (QQuickItem *item : app.window->findChildren<QQuickItem *>()) {
                if (item->window() == panel && item->property("label").toString() == QLatin1String("Default sort"))
                    sort = item;
            }
            return sort != nullptr;
        }());
        // Bring it to the bottom edge of the page, the worst case.
        QQuickItem *flick = sort->parentItem();
        while (flick && flick->metaObject()->indexOfProperty("contentY") < 0)
            flick = flick->parentItem();
        QVERIFY(flick);
        const qreal sortY = sort->mapToItem(flick->property("contentItem").value<QQuickItem *>(), QPointF()).y();
        flick->setProperty("contentY", qMax<qreal>(0, sortY + sort->height() - flick->height()));
        QTRY_VERIFY(sort->mapToScene(QPointF(0, sort->height())).y() <= panel->height());

        QTest::mouseClick(panel, Qt::LeftButton, {},
                          sort->mapToScene(QPointF(sort->width() - 20, 17)).toPoint());
        auto *popup = sort->findChild<QObject *>(QStringLiteral("dropdownPopup"));
        QVERIFY(popup);
        QTRY_VERIFY(popup->property("opened").toBool());
        QQuickItem *content = popup->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);
        const QRectF inScene = content->mapRectToScene(QRectF(0, 0, content->width(), content->height()));
        QVERIFY2(inScene.top() >= 0 && inScene.bottom() <= panel->height(),
                 qPrintable(QStringLiteral("popup %1..%2 in a %3 tall window")
                                .arg(inScene.top()).arg(inScene.bottom()).arg(panel->height())));
        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTest::qWait(300);
            panel->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB") + QStringLiteral("-sort.png"));
        }
    }

    // Picking the dark half of the pair while in dark mode (or the light half
    // in light mode) is picking the theme on screen, so it applies at once.
    void testPickingTheActiveHalfOfThePairAppliesIt()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();

        QQuickItem *dark = nullptr;
        QQuickItem *light = nullptr;
        for (QQuickItem *item : app.window->findChildren<QQuickItem *>()) {
            if (item->property("label").toString() == QLatin1String("Dark theme")) dark = item;
            if (item->property("label").toString() == QLatin1String("Light theme")) light = item;
        }
        QVERIFY(dark && light);

        const bool darkMode = panel->property("draftDarkMode").toBool();
        QQuickItem *active = darkMode ? dark : light;
        QQuickItem *other = darkMode ? light : dark;
        const QString before = config->property("theme").toString();

        // The other half only changes the pair.
        QVERIFY(QMetaObject::invokeMethod(other, "selected", Q_ARG(int, 0),
                                          Q_ARG(QString, QStringLiteral("nord"))));
        QCOMPARE(config->property("theme").toString(), before);

        QVERIFY(QMetaObject::invokeMethod(active, "selected", Q_ARG(int, 0),
                                          Q_ARG(QString, QStringLiteral("dracula"))));
        QTRY_COMPARE(config->property("theme").toString(), QStringLiteral("dracula"));
    }

    void testCommunityFormatterConfirmation()
    {
        FormatterStub formatter;
        App app;
        app.engine.rootContext()->setContextProperty("pluginFormatter", &formatter);
        QVERIFY(app.load());
        const QString digest(64, 'a');
        app.engine.rootContext()->setContextProperty("pluginReport", QVariantMap{
            {"safeMode", false}, {"warnings", QStringList{}}, {"plugins", QVariantList{QVariantMap{
                {"id", "community-sort"}, {"name", "Sort"}, {"version", "1.0.0"},
                {"reason", "active"}, {"format", "names => names.sort().join(', ')"},
                {"digest", digest}, {"enabled", true}, {"community", true}}}}});
        QGuiApplication::clipboard()->setText("unchanged");
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        auto *menu = app.item("contextMenu");
        QVERIFY(menu);
        menu->setProperty("targetPath", "/tmp/z");
        menu->setProperty("selectedPaths", QStringList{"/tmp/z", "/tmp/a"});
        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
            Q_ARG(QVariant, QString("community:community-sort")),
            Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, QVariant())));
        QTRY_VERIFY(app.item("formatterConfirmation"));
        auto *dialog = app.item("formatterConfirmation");
        QCOMPARE(dialog->property("message").toString(), QString("a, z"));
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("unchanged"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("a, z"));
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        auto *panel = app.window->findChild<QQuickWindow *>("settingsPanel");
        QVERIFY(panel);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 5)));
        QVERIFY(QMetaObject::invokeMethod(panel, "changePlugin",
            Q_ARG(QVariant, QString("community-sort")), Q_ARG(QVariant, QString("enabled"))));
        QFile config(app.home.filePath(".config/hyprfm/config.toml"));
        QVERIFY(config.open(QIODevice::ReadOnly));
        QVERIFY(config.readAll().contains(digest.toUtf8()));
    }

    void testCommunitySelectionAction()
    {
        App app;
        QVERIFY(app.load());
        app.engine.rootContext()->setContextProperty("pluginReport", QVariantMap{
            {"warnings", QStringList{}}, {"plugins", QVariantList{QVariantMap{
                {"id", "community-copy-names"}, {"name", "Copy names as JSON"},
                {"enabled", true}, {"community", true}, {"copy", "json-names"}}}}});
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        auto *menu = app.item("contextMenu");
        QVERIFY(menu);
        menu->setProperty("targetPath", app.home.path());
        menu->setProperty("targetIsDir", true);
        menu->setProperty("isEmptySpace", false);
        menu->setProperty("selectedPaths", QStringList{"/tmp/a b", "/tmp/c\nd"});
        QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 20), Q_ARG(QVariant, 20)));
        QTRY_VERIFY(App::findText(menu, "Plugin: Copy names as JSON"));
        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
            Q_ARG(QVariant, QString("community:community-copy-names")),
            Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, QVariant())));
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), QString("[\"a b\",\"c\\nd\"]"));
    }

    // Issue #13: menus used a fixed width, so long rows overflowed the popup.
    void testContextMenuWidensForLongLabels()
    {
        App app;
        QVERIFY(app.load());
        // Built on first use; switch its Loader on as the app would.
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QQuickItem *menu = app.item("contextMenu");
        QVERIFY(menu);
        const int base = menu->property("menuWidth").toInt();

        const QString label = QStringLiteral("Remove this rather long entry from Bookmarks right now");
        menu->setProperty("customItems", QVariantList{QVariantMap{
            {"text", label}, {"action", "noop"}, {"shortcut", "Ctrl+Shift+Alt+B"}}});
        QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 20), Q_ARG(QVariant, 20)));
        QTRY_VERIFY(menu->property("effectiveMenuWidth").toInt() > base);
        QQuickItem *text = App::findText(menu, label);
        QVERIFY(text);
        QTRY_VERIFY2(text->property("contentWidth").toReal() <= text->width() + 0.5,
                     qPrintable(QStringLiteral("label %1px wide in a %2px slot")
                                    .arg(text->property("contentWidth").toReal()).arg(text->width())));

        // Short rows keep the compact default width.
        menu->setProperty("customItems", QVariantList{QVariantMap{{"text", "Open"}, {"action", "noop"}}});
        QTRY_COMPARE(menu->property("effectiveMenuWidth").toInt(), base);
    }

    void testGvfsServiceInXdgDataDirs()
    {
        QTemporaryDir data;
        QVERIFY(QDir().mkpath(data.filePath("dbus-1/services")));
        QFile service(data.filePath("dbus-1/services/org.gtk.vfs.Daemon.service"));
        QVERIFY(service.open(QIODevice::WriteOnly));
        service.write("[D-BUS Service]\nName=org.gtk.vfs.Daemon\nExec=/bin/true\n");
        service.close();
        const QByteArray previous = qgetenv("XDG_DATA_DIRS");
        const auto restore = qScopeGuard([&] {
            if (previous.isNull())
                qunsetenv("XDG_DATA_DIRS");
            else
                qputenv("XDG_DATA_DIRS", previous);
        });
        qputenv("XDG_DATA_DIRS", data.path().toUtf8());
        DependencyChecker checker;
        for (const auto &entry : checker.dependencies()) {
            const auto dep = entry.toMap();
            if (dep.value("id") == "gvfs") {
                QVERIFY(dep.value("available").toBool());
                return;
            }
        }
        QFAIL("Missing GVFS dependency entry");
    }

    void testMenuKeyNavigatesAndToggles()
    {
        App app;
        QVERIFY(app.load());
        QTest::keyClick(app.window, Qt::Key_Menu);
        QTRY_VERIFY(app.item("contextMenu"));
        auto *menu = app.item("contextMenu");
        QTRY_VERIFY(menu->isVisible() && menu->property("keyboardMode").toBool());
        QTRY_VERIFY(app.item("contextMenuContainer")->opacity() > 0.99);
        const int first = menu->property("highlightedIndex").toInt();
        QVERIFY(first >= 0);
        QTest::keyClick(app.window, Qt::Key_Down);
        QTRY_VERIFY(menu->property("highlightedIndex").toInt() > first);
        QTest::keyClick(app.window, Qt::Key_Up);
        QCOMPARE(menu->property("highlightedIndex").toInt(), first);
        QTest::keyClick(app.window, Qt::Key_Menu);
        QTRY_VERIFY(!menu->isVisible());
    }

    void testLaunchSelectionUsesAllSelectedFiles()
    {
        App app;
        QVERIFY(app.load());
        QTemporaryDir files;
        const QString first = files.filePath("a.mp4");
        const QString second = files.filePath("b.mp4");
        for (const auto &name : {first, second}) {
            QFile f(name);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        app.tabModel->activeTab()->navigateTo(files.path());
        auto *grid = app.item("primaryFileView")->property("gridViewItem").value<QQuickItem *>();
        QVERIFY(grid);
        QTRY_COMPARE(grid->property("count").toInt(), 2);
        QVERIFY(QMetaObject::invokeMethod(grid, "selectAll"));
        QVariant result;
        QVERIFY(QMetaObject::invokeMethod(app.window, "launchSelection", Q_RETURN_ARG(QVariant, result),
                                          Q_ARG(QVariant, second)));
        QCOMPARE(result.toStringList(), QStringList({first, second}));
    }

    void testPaneFallback_data()
    {
        QTest::addColumn<bool>("picker");
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("broken");
        for (bool picker : {false, true}) {
            const QByteArray name = picker ? "picker-" : "split-";
            for (const QString &mode : {QString("detailed"), QString("miller"), QString("unknown")})
                QTest::newRow((name + mode.toLatin1()).constData()) << picker << mode << false;
            QTest::newRow((name + "broken").constData()) << picker << QString("detailed") << true;
        }
    }

    void testPaneFallback()
    {
        QFETCH(bool, picker);
        QFETCH(QString, mode);
        QFETCH(bool, broken);
        App app;
        QTemporaryDir dir;
        QFile file(dir.filePath("select-me.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        QStringList ids{"grid", "detailed"};
        if (!picker) ids.append("miller");
        if (!broken) ids.removeAll(mode);
        app.engine.rootContext()->setContextProperty("availableViews", ids);
        QVERIFY(app.load(picker ? QJsonObject{{"mode", "open"}, {"current_folder", dir.path()}}
                                : QJsonObject{}));
        QStringList panes{"pickerFiles"};
        if (!picker) {
            auto *tab = app.tabModel->activeTab();
            tab->navigateTo(dir.path());
            tab->resetSecondaryTo(dir.path());
            tab->setSplitViewEnabled(true);
            panes = QStringList{"primaryFileView", "secondaryFileView"};
        }
        if (broken) {
            for (const auto &name : panes) {
                QTRY_VERIFY(app.item(name));
                auto *factory = App::findItem(app.item(name), "detailedPaneFactory");
                QVERIFY(factory);
                QVERIFY(factory->setProperty("source", QUrl::fromLocalFile(dir.filePath("missing.qml"))));
            }
        }
        if (picker)
            QVERIFY(app.window->setProperty("viewMode", mode));
        else
            app.tabModel->activeTab()->setViewMode(mode);
        for (const auto &name : panes) {
            QTRY_VERIFY(app.item(name));
            auto *pane = app.item(name);
            QTRY_COMPARE(pane->property("effectiveMode").toString(), QString("grid"));
            auto *grid = pane->property("gridViewItem").value<QQuickItem *>();
            QVERIFY(grid);
            QTRY_VERIFY(grid->isVisible());
            auto model = [grid] { return grid->property("model").value<QAbstractItemModel *>(); };
            QTRY_VERIFY(model() && model()->rowCount() > 0);
            QVERIFY(QMetaObject::invokeMethod(grid, "selectAll"));
            QTRY_COMPARE(grid->property("selectedIndices").toList(), QVariantList{0});
        }
        QCOMPARE(picker ? app.window->property("viewMode").toString()
                        : app.tabModel->activeTab()->requestedViewMode(), mode);
    }

    void testMillerParentFollowsActiveView()
    {
        App app;
        QVERIFY(app.load());
        const auto folder = app.home.filePath("parent/current");
        QVERIFY(QDir().mkpath(folder));
        auto *model = app.engine.rootContext()->contextProperty("millerParentModel").value<QObject *>();
        QVERIFY(model);
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(folder);
        tab->setViewMode("miller");
        QTRY_COMPARE(model->property("rootPath").toString(), app.home.filePath("parent"));
        tab->setViewMode("grid");
        QTRY_COMPARE(model->property("rootPath").toString(), QString());
        tab->setViewMode("miller");
        const auto index = app.tabModel->activeIndex();
        app.tabModel->addTab();
        app.tabModel->activeTab()->setViewMode("grid");
        QTRY_COMPARE(model->property("rootPath").toString(), QString());
        app.tabModel->setActiveIndex(index);
        QTRY_COMPARE(model->property("rootPath").toString(), app.home.filePath("parent"));
    }

    void testMillerSplitUsesIndependentColumns()
    {
        App app;
        QVERIFY(app.load());
        const QString left = app.home.filePath("left/current");
        const QString right = app.home.filePath("right/current");
        QVERIFY(QDir().mkpath(left + "/a"));
        QVERIFY(QDir().mkpath(right + "/b"));
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(left);
        tab->resetSecondaryTo(right);
        tab->setSplitViewEnabled(true);
        tab->setViewMode("miller");
        auto path = [&](const char *key) {
            return app.engine.rootContext()->contextProperty(key).value<QObject *>()->property("rootPath").toString();
        };
        QTRY_COMPARE(path("splitMillerParentModel"), app.home.filePath("right"));
        QTRY_COMPARE(path("millerParentModel"), app.home.filePath("left"));
        for (const auto &pane : {QStringLiteral("primary"), QStringLiteral("secondary")}) {
            auto *container = app.item(pane + "FileView");
            QVERIFY(container);
            auto *view = container->property("millerViewItem").value<QQuickItem *>();
            QVERIFY(view);
            auto *column = App::findItem(view, "millerCurrentColumn");
            QVERIFY(column);
            QTRY_COMPARE(column->property("count").toInt(), 1);
            QVERIFY(QMetaObject::invokeMethod(column, "selectIndex", Q_ARG(QVariant, 0),
                                             Q_ARG(QVariant, false), Q_ARG(QVariant, false)));
        }
        QTRY_COMPARE(path("splitMillerPreviewModel"), right + "/b");
        QTRY_COMPARE(path("millerPreviewModel"), left + "/a");
    }

    // The menu never takes focus, so nothing handled Escape and it stayed
    // open (caught by the Windows showcase run).
    void testEscapeClosesContextMenu()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QQuickItem *menu = app.item("contextMenu");
        QVERIFY(menu);
        menu->setProperty("customItems", QVariantList{QVariantMap{{"text", "Open"}, {"action", "noop"}}});
        QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 20), Q_ARG(QVariant, 20)));
        QTRY_VERIFY(menu->isVisible());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!menu->isVisible());
    }

    // The Properties dialog is a plain Item overlay, not a Popup, so nothing
    // gave it keyboard focus and Escape fell through to the file view behind
    // it. Opening it and pressing Escape must close it again (issue #28).
    void testEscapeClosesThePropertiesDialog()
    {
        App app;
        QVERIFY(app.load());
        // Built the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window->contentItem()->parent(), "showPropertiesFor",
                                          Q_ARG(QVariant, app.home.path())));
        QQuickItem *dialog = app.item("propertiesDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());

        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY2(!dialog->isVisible(), "Escape left the properties dialog open");
    }

    // The label column was a fixed 80px, so with a wide or large UI font
    // "Disk usage" ran into its value (issue #39). Every label must end
    // before its value starts.
    void testPropertiesLabelsDoNotOverlapValues()
    {
        const QFont oldFont = QGuiApplication::font();
        QFont big(QStringLiteral("monospace"), 16);
        QGuiApplication::setFont(big);
        auto restore = qScopeGuard([&] { QGuiApplication::setFont(oldFont); });

        App app;
        QVERIFY(app.load());
        // Built the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window->contentItem()->parent(), "showPropertiesFor",
                                          Q_ARG(QVariant, app.home.path())));
        QQuickItem *dialog = app.item("propertiesDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());

        for (const QString &name : {QStringLiteral("Disk usage"), QStringLiteral("Content"),
                                     QStringLiteral("Location"), QStringLiteral("Modified")}) {
            QQuickItem *label = App::findText(dialog, name);
            QVERIFY2(label, qPrintable(name));
            QQuickItem *value = nullptr;
            for (QQuickItem *sibling : label->parentItem()->childItems())
                if (sibling != label && sibling->property("text").isValid())
                    value = sibling;
            QVERIFY2(value, qPrintable(name));
            const qreal labelEnd = label->x() + label->property("contentWidth").toReal();
            QTRY_VERIFY2(labelEnd <= value->x(),
                         qPrintable(QStringLiteral("%1 label ends at %2, value starts at %3")
                                        .arg(name).arg(labelEnd).arg(value->x())));
        }

        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            QTest::qWait(500);
            app.window->grabWindow().save(qEnvironmentVariable("HYPRFM_TEST_GRAB"));
        }
    }

    // Re-opening the menu while it is already visible and laid out must
    // render it again. popup() used to wait on menuColumn.onHeightChanged,
    // which cannot fire when the new menu has the same height, leaving the
    // menu open but invisible: right-clicks seemed dead and hovering lit up
    // hidden rows.
    void testRepopupRendersAnOpenMenu()
    {
        App app;
        QVERIFY(app.load());
        // Built on first use; switch its Loader on as the app would.
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QQuickItem *menu = app.item("contextMenu");
        QVERIFY(menu);
        QQuickItem *container = app.item("contextMenuContainer");
        QVERIFY(container);

        menu->setProperty("customItems", QVariantList{QVariantMap{
            {"text", "Open"}, {"action", "noop"}}});
        QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 20), Q_ARG(QVariant, 20)));
        QTRY_VERIFY2(container->property("opacity").toReal() > 0.99,
                     qPrintable(QStringLiteral("first popup opacity %1")
                                    .arg(container->property("opacity").toReal())));
        // Wait for the first open animation to finish; otherwise a re-popup
        // could become visible on its own through the still-running animation
        // and mask the regression. Waiting on the final animated values below
        // is deterministic across environments and theme timings.
        QTRY_COMPARE(container->property("opacity").toReal(), 1.0);
        QTRY_COMPARE(container->property("yOffset").toReal(), 0.0);

        // Second popup, same (same-height) menu, menu already visible.
        QVERIFY(QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 60), Q_ARG(QVariant, 60)));
        QTRY_VERIFY2(container->property("opacity").toReal() > 0.99,
                     qPrintable(QStringLiteral("re-opened menu opacity %1")
                                    .arg(container->property("opacity").toReal())));
    }

    // A right-click outside an open menu closes it and passes on to the view,
    // which asks for the menu again. The same target must stay closed (a
    // second right-click toggles the menu off); a different target reopens.
    // Only the press is sent before popup(): the release would let the real
    // view under the cursor open its own menu and muddle the check.
    void testRightClickSameTargetClosesMenu()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QQuickItem *menu = app.item("contextMenu");
        QVERIFY(menu);
        QQuickItem *container = app.item("contextMenuContainer");
        QVERIFY(container);

        auto open = [&](const QString &target) {
            menu->setProperty("targetPath", target);
            menu->setProperty("isEmptySpace", false);
            return QMetaObject::invokeMethod(menu, "popup", Q_ARG(QVariant, 20), Q_ARG(QVariant, 20));
        };
        const QPoint outside(app.window->width() - 40, app.window->height() - 40);

        QVERIFY(open("/tmp/a"));
        QTRY_COMPARE(container->property("opacity").toReal(), 1.0);
        QTest::mousePress(app.window, Qt::RightButton, {}, outside);
        QVERIFY(open("/tmp/a"));
        QTRY_VERIFY(!menu->isVisible());
        QTest::mouseRelease(app.window, Qt::RightButton, {}, outside);

        app.item("contextMenuLoader")->setProperty("active", true);
        QVERIFY(open("/tmp/a"));
        QTRY_COMPARE(container->property("opacity").toReal(), 1.0);
        QTest::mousePress(app.window, Qt::RightButton, {}, outside);
        QVERIFY(open("/tmp/b"));
        QTRY_COMPARE(container->property("opacity").toReal(), 1.0);
        QVERIFY(menu->isVisible());
        QCOMPARE(menu->property("targetPath").toString(), QStringLiteral("/tmp/b"));
        QTest::mouseRelease(app.window, Qt::RightButton, {}, outside);
    }

    // The late-relayout guard in ContextMenu's onHeightChanged only runs once
    // _pendingPopup is already cleared, so it stayed unexercised: `&&`
    // short-circuits while a popup is pending. Growing an open menu takes that
    // branch, and a scripting error there aborts the handler, leaving the menu
    // laid out for its old height and hanging off the bottom of the window.
    void testGrowingAnOpenMenuKeepsItOnScreen()
    {
        App app;
        QVERIFY(app.load());
        // Built on first use; switch its Loader on as the app would.
        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QQuickItem *menu = app.item("contextMenu");
        QVERIFY(menu);
        QQuickItem *container = app.item("contextMenuContainer");
        QVERIFY(container);

        menu->setProperty("customItems", QVariantList{QVariantMap{
            {"text", "Open"}, {"action", "noop"}}});
        const int nearBottom = app.window->height() - 80;
        QVERIFY(QMetaObject::invokeMethod(menu, "popup",
                                          Q_ARG(QVariant, 20), Q_ARG(QVariant, nearBottom)));
        QTRY_COMPARE(container->property("opacity").toReal(), 1.0);

        // Same menu, many more rows: the height change must reposition it.
        QVariantList many;
        for (int i = 0; i < 10; ++i)
            many << QVariantMap{{"text", QStringLiteral("Item %1").arg(i)}, {"action", "noop"}};
        const qreal shortHeight = container->height();
        menu->setProperty("customItems", many);
        // Wait for the taller layout first: asserting straight away passes on
        // the short menu, which still fits, and proves nothing.
        QTRY_VERIFY(container->height() > shortHeight + 100);

        QTRY_VERIFY2(container->y() + container->height() <= app.window->height(),
                     qPrintable(QStringLiteral("menu bottom at %1 in a %2px window")
                                    .arg(container->y() + container->height())
                                    .arg(app.window->height())));
    }

    // A refused password used to close the prompt and reopen it, which read as
    // a flicker and threw away what was typed. The dialog now stays up and
    // reports in place, and only a password that actually worked closes it.
    void testWrongArchivePasswordKeepsThePromptOpen()
    {
        App app;
        QVERIFY(app.load());
        // Built on first use; switch its Loader on as the app would.
        QVERIFY(app.item("archivePasswordDialogLoader")->setProperty("active", true));
        QQuickItem *dialog = app.item("archivePasswordDialog");
        QVERIFY(dialog);

        QVERIFY(QMetaObject::invokeMethod(dialog, "openFor",
                                          Q_ARG(QVariant, QStringLiteral("/tmp/x.7z"))));
        QTRY_VERIFY(dialog->isVisible());
        QVERIFY(dialog->property("errorText").toString().isEmpty());

        QVERIFY(QMetaObject::invokeMethod(dialog, "failed"));
        // Long enough that a close animation would have finished and hidden it.
        QTest::qWait(400);
        QVERIFY2(dialog->isVisible(), "the prompt closed on a wrong password");
        QCOMPARE(dialog->property("errorText").toString(),
                 QStringLiteral("Wrong password. Try again."));
        QCOMPARE(dialog->property("checking").toBool(), false);

        // Only success dismisses it.
        QVERIFY(QMetaObject::invokeMethod(dialog, "succeeded"));
        QTRY_VERIFY(!dialog->isVisible());
    }

    // The whole password flow end to end: activating an encrypted archive
    // fails, the prompt opens, and the password the user types must extract it
    // AND dismiss the prompt. The dialog sat on "Checking..." forever when the
    // success never made it back.
    void testCorrectPasswordExtractsAndDismissesThePrompt()
    {
        if (QStandardPaths::findExecutable(QStringLiteral("7z")).isEmpty())
            QSKIP("7z not found in PATH");

        App app;
        QVERIFY(app.load());

        const QString dir = app.home.path();
        QDir().mkpath(dir + "/payload");
        QFile f(dir + "/payload/inner.txt");
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("secret");
        f.close();
        QProcess zip;
        zip.setWorkingDirectory(dir);
        zip.start("7z", {"a", "-ptest", "-mhe=on", dir + "/locked.7z", "payload"});
        QVERIFY(zip.waitForFinished(20000));
        QCOMPARE(zip.exitCode(), 0);

        // Built on first use; switch its Loader on as the app would.
        QVERIFY(app.item("archivePasswordDialogLoader")->setProperty("active", true));
        QQuickItem *dialog = app.item("archivePasswordDialog");
        QVERIFY(dialog);

        QVERIFY(QMetaObject::invokeMethod(app.window->contentItem()->parent(),
                                          "handlePaneFileActivated",
                                          Q_ARG(QVariant, QStringLiteral("primary")),
                                          Q_ARG(QVariant, dir + "/locked.7z"),
                                          Q_ARG(QVariant, false)));

        QTRY_VERIFY_WITH_TIMEOUT(dialog->isVisible(), 15000);
        QVERIFY(QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, dir + "/locked.7z")));
        QTRY_VERIFY(dialog->isVisible());
        dialog->setProperty("filePath", dir + "/locked.7z");

        // Type the right password and submit, as the user would.
        QQuickItem *field = app.item("archivePasswordField");
        QVERIFY2(field, "password field not found");
        field->setProperty("text", QStringLiteral("test"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "submit"));

        QTRY_VERIFY_WITH_TIMEOUT(!dialog->isVisible(), 20000);
        QCOMPARE(dialog->property("checking").toBool(), false);
    }

    // Closing an overlay has to hand keyboard focus back to the file view, or
    // arrows and Backspace do nothing until you click something (issue #37).
    // Only the properties dialog did; rename, new folder and new file did not.
    void testClosingAnOverlayRestoresPaneFocus_data()
    {
        QTest::addColumn<QString>("opener");
        QTest::addColumn<QString>("dialog");
        QTest::newRow("rename") << "openRenameDialogForPath" << "renameDialog";
        QTest::newRow("new folder") << "showNewFolderDialog" << "newFolderDialog";
        QTest::newRow("new file") << "showNewFileDialog" << "newFileDialog";
    }

    void testClosingAnOverlayRestoresPaneFocus()
    {
        QFETCH(QString, opener);
        QFETCH(QString, dialog);

        App app;
        QVERIFY(app.load());
        QQuickItem *view = app.item(QStringLiteral("primaryFileView"));
        QVERIFY(view);
        QObject *root = app.window->contentItem()->parent();
        QVERIFY(root);

        QVERIFY(QMetaObject::invokeMethod(root, opener.toUtf8().constData(),
                                          Q_ARG(QVariant, app.home.path() + "/x.txt")));
        QTRY_VERIFY(app.window->activeFocusItem() != nullptr);

        // Dismiss it the way Escape does.
        QQuickItem *d = App::findItem(app.window->contentItem(), dialog);
        QVERIFY2(d, qPrintable(dialog));
        QVERIFY(QMetaObject::invokeMethod(d, "reject"));
        QTRY_VERIFY(!d->isVisible());

        // The pane takes focus back on the next event-loop turn
        // (scheduleActivePaneFocus), so wait for it rather than look at once:
        // under a loaded machine the check could run before that turn.
        auto focusInsideView = [&] {
            for (QQuickItem *i = app.window->activeFocusItem(); i; i = i->parentItem())
                if (i == view)
                    return true;
            return false;
        };
        auto focusName = [&] {
            QQuickItem *focused = app.window->activeFocusItem();
            if (!focused)
                return QStringLiteral("nothing");
            return focused->objectName().isEmpty()
                ? QString::fromLatin1(focused->metaObject()->className()) : focused->objectName();
        };
        QTRY_VERIFY2_WITH_TIMEOUT(focusInsideView(), qPrintable(QStringLiteral("focus went to %1, not the file view")
                                                                    .arg(focusName())), 2000);
    }

    void testSidebarNavigationKeepsSplit_data()
    {
        QTest::addColumn<QString>("orientation");
        QTest::addColumn<QString>("pane");
        QTest::addColumn<QString>("viewMode");
        for (const QString &orientation : {QString("vertical"), QString("horizontal")})
            for (const QString &pane : {QString("primary"), QString("secondary")})
                for (const QString &view : {QString("grid"), QString("detailed"), QString("miller")})
                    QTest::newRow(qPrintable(orientation + "-" + pane + "-" + view)) << orientation << pane << view;
    }

    void testSidebarNavigationKeepsSplit()
    {
        QFETCH(QString, orientation);
        QFETCH(QString, pane);
        QFETCH(QString, viewMode);
        App app;
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        QVERIFY(tab);
        const QString primary = app.home.path() + "/primary";
        const QString secondary = app.home.path() + "/secondary";
        const QString bookmark = app.home.path() + "/bookmark";
        const QString mounted = app.home.path() + "/mounted";
        for (const auto &path : {primary, secondary, bookmark, mounted})
            QVERIFY(QDir().mkpath(path));
        tab->navigateTo(primary);
        tab->resetSecondaryTo(secondary);
        tab->setViewMode(viewMode);
        tab->setSplitOrientation(orientation);
        tab->setSplitViewEnabled(true);
        app.bookmarks->setBookmarks({QDir::homePath(), bookmark});
        QObject *root = app.window;
        const QString other = pane == "primary" ? "secondary" : "primary";
        const QString starting = pane == "primary" ? primary : secondary;
        const auto currentPath = [&]() { return pane == "primary" ? tab->currentPath() : tab->secondaryCurrentPath(); };
        auto *sidebar = app.item("sidebarPanel");
        QVERIFY(sidebar);
        for (const QString &action : {QString("Home"), QString("Recents"), QString("Trash"), QString("Network"),
                                      QString("Pictures"), QString("Downloads"), QString("bookmark_0"),
                                      QString("bookmark_1"), QString("mounted")}) {
            QVERIFY(QMetaObject::invokeMethod(root, "setActivePane", Q_ARG(QVariant, pane)));
            QVERIFY(QMetaObject::invokeMethod(root, "navigateActivePaneTo", Q_ARG(QVariant, starting)));
            // Sidebar navigation must leave the other pane's search intact.
            QVERIFY(QMetaObject::invokeMethod(root, "setPaneSearchMode", Q_ARG(QVariant, other), Q_ARG(QVariant, true)));
            QVERIFY(QMetaObject::invokeMethod(root, "openSearch"));
            QString expected = starting;
            if (action == "mounted") {
                expected = mounted;
                auto *devices = app.engine.rootContext()->contextProperty("devices").value<QObject *>();
                QVERIFY(devices);
                // Exercise the sidebar's mount-completion route without mounting a real device.
                QVERIFY(QMetaObject::invokeMethod(devices, "deviceMounted", Q_ARG(QString, mounted)));
            } else {
                auto *item = app.item(action.startsWith("bookmark_") ? action : "quickAccess_" + action);
                QVERIFY2(item, qPrintable(action));
                QTRY_VERIFY(item->isVisible());
                if (action.startsWith("bookmark_"))
                    expected = action == "bookmark_0" ? QDir::homePath() : bookmark;
                else if (action != "Recents")
                    expected = item->property("resolvedPath").toString();
                QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(item));
            }
            QTRY_VERIFY2(tab->splitViewEnabled(), qPrintable(action));
            QTRY_COMPARE(currentPath(), expected);
            QCOMPARE(tab->currentPath(), pane == "primary" ? expected : primary);
            QCOMPARE(tab->secondaryCurrentPath(), pane == "secondary" ? expected : secondary);
            QCOMPARE(root->property("activePane").toString(), pane);
            QCOMPARE(tab->splitOrientation(), orientation);
            QCOMPARE(tab->viewMode(), viewMode);
            const char *searchProperty = pane == "primary" ? "primaryPaneSearchMode" : "secondaryPaneSearchMode";
            const char *otherSearchProperty = pane == "primary" ? "secondaryPaneSearchMode" : "primaryPaneSearchMode";
            const char *recentsProperty = pane == "primary" ? "primaryPaneIsRecents" : "secondaryPaneIsRecents";
            QTRY_VERIFY2(!root->property(searchProperty).toBool(), qPrintable(action));
            QVERIFY2(root->property(otherSearchProperty).toBool(), qPrintable(action));
            QCOMPARE(root->property(recentsProperty).toBool(), action == "Recents");
        }
    }

    // Both panes get about half the space in either orientation. The
    // horizontal-split change once let the secondary pane fill the width
    // too, which squeezed the primary pane to a sliver in a vertical split.
    void testSplitPanesShareTheSpace()
    {
        App app;
        QVERIFY(app.load());
        app.window->resize(1100, 700);
        QObject *root = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(root, "toggleSplitView"));
        auto *primary = app.window->findChild<QQuickItem *>("primaryPaneFrame");
        auto *secondary = app.window->findChild<QQuickItem *>("secondaryPaneLoader");
        QVERIFY(primary && secondary);

        auto halves = [](qreal a, qreal b) { return qAbs(a - b) < 0.1 * (a + b); };
        // Mid-animation the widths cross, so only judge the settled layout.
        QTRY_COMPARE(root->property("splitTransitionProgress").toReal(), 1.0);
        app.window->grabWindow();   // offscreen layouts only polish on a render
        QVERIFY(halves(primary->width(), secondary->width()));
        QVERIFY(primary->x() < secondary->x());

        QVERIFY(QMetaObject::invokeMethod(root, "toggleSplitOrientation"));
        // Equal widths only once the fold animation has finished.
        QTRY_COMPARE(primary->width(), secondary->width());
        QVERIFY(primary->y() < secondary->y());
        QVERIFY(halves(primary->height(), secondary->height()));
    }

    // While a split opens or closes the pane width animates. The grid used
    // to recompute its columns from that width every frame, so icons grew,
    // snapped smaller and jumped rows at every column step. It now lays out
    // at the width it will settle at for the whole animation.
    void testGridKeepsItsColumnsWhileTheSplitCloses()
    {
        App app;
        QDir().mkpath(app.home.path() + "/.config/hyprfm");
        QFile cfg(app.home.path() + "/.config/hyprfm/config.toml");
        QVERIFY(cfg.open(QIODevice::WriteOnly));
        cfg.write("[appearance]\nanim_duration_slow = 1500\n");
        cfg.close();
        const QString dir = app.home.path() + "/many";
        for (int i = 0; i < 20; ++i)
            QVERIFY(QDir().mkpath(dir + QString("/folder%1").arg(i)));
        QVERIFY(app.load());
        app.window->resize(1100, 700);
        QObject *root = app.window->contentItem()->parent();
        TabModel *tab = app.tabModel->activeTab();
        tab->navigateTo(dir);
        QVERIFY(QMetaObject::invokeMethod(root, "toggleSplitView"));
        QTRY_COMPARE_WITH_TIMEOUT(root->property("splitTransitionProgress").toReal(), 1.0, 5000);

        QObject *container = app.window->findChild<QObject *>("primaryFileView");
        QVERIFY(container);
        auto *grid = container->property("gridViewItem").value<QQuickItem *>();
        QVERIFY(grid);

        QVERIFY(QMetaObject::invokeMethod(root, "toggleSplitView"));
        QTest::qWait(50);
        const int columns = grid->property("effectiveColumnCount").toInt();
        const int cell = grid->property("cellWidth").toInt();
        int samples = 0;
        while (root->property("splitTransitionProgress").toReal() > 0.0) {
            QCOMPARE(grid->property("effectiveColumnCount").toInt(), columns);
            QCOMPARE(grid->property("cellWidth").toInt(), cell);
            ++samples;
            QTest::qWait(30);
        }
        QVERIFY2(samples > 10, qPrintable(QString::number(samples)));
        QCOMPARE(grid->property("effectiveColumnCount").toInt(), columns);
    }

    // A tab with no orientation of its own follows split_orientation, so the
    // first toggle has to flip that, not blindly pick "horizontal".
    void testToggleSplitOrientationFromConfigDefault()
    {
        App app;
        QDir().mkpath(app.home.path() + "/.config/hyprfm");
        QFile cfg(app.home.path() + "/.config/hyprfm/config.toml");
        QVERIFY(cfg.open(QIODevice::WriteOnly));
        cfg.write("[general]\nsplit_orientation = \"horizontal\"\n");
        cfg.close();
        QVERIFY(app.load());

        QObject *root = app.window->contentItem()->parent();
        QVERIFY(root);
        QVERIFY(root->property("isSplitHorizontal").toBool());
        QVERIFY(QMetaObject::invokeMethod(root, "toggleSplitOrientation"));
        QVERIFY(!root->property("isSplitHorizontal").toBool());
    }

    void testSavingTwoSelectedFoldersAsSplit()
    {
        App app;
        QVERIFY(app.load());
        const QString first = app.home.path() + "/first";
        const QString second = app.home.path() + "/second";
        QVERIFY(QDir().mkpath(first));
        QVERIFY(QDir().mkpath(second));

        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QObject *menu = app.item("contextMenu");
        QVERIFY(menu);
        menu->setProperty("selectedFolderPaths", QStringList{first, second});

        QVariant modelResult;
        QVERIFY(QMetaObject::invokeMethod(menu, "buildModel", Q_RETURN_ARG(QVariant, modelResult)));
        const QVariantList items = modelResult.toList();
        QVERIFY(std::any_of(items.cbegin(), items.cend(), [](const QVariant &entry) {
            return entry.toMap().value("action").toString() == "save_split";
        }));

        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
                                          Q_ARG(QVariant, QStringLiteral("save_split")),
                                          Q_ARG(QVariant, QVariant()),
                                          Q_ARG(QVariant, QVariant())));
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();
        QVERIFY(config);
        const QVariantList saved = config->property("savedSplits").toList();
        QCOMPARE(saved.size(), 1);
        QCOMPARE(saved.first().toMap().value("primaryPath").toString(), first);
        QCOMPARE(saved.first().toMap().value("secondaryPath").toString(), second);

        // Saving the same pair again does not add a duplicate.
        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
                                          Q_ARG(QVariant, QStringLiteral("save_split")),
                                          Q_ARG(QVariant, QVariant()),
                                          Q_ARG(QVariant, QVariant())));
        QCOMPARE(config->property("savedSplits").toList().size(), 1);
    }

    // With a split open, right-clicking empty space offers to save it.
    void testEmptySpaceMenuSavesTheOpenSplit()
    {
        App app;
        const QString first = app.home.path() + "/first";
        const QString second = app.home.path() + "/second";
        QVERIFY(QDir().mkpath(first));
        QVERIFY(QDir().mkpath(second));
        QVERIFY(app.load());
        TabModel *tab = app.tabModel->activeTab();
        tab->navigateTo(first);
        tab->setSplitViewEnabled(true);
        tab->resetSecondaryTo(second);

        QVERIFY(app.item("contextMenuLoader")->setProperty("active", true));
        QObject *menu = app.item("contextMenu");
        QVERIFY(menu);
        menu->setProperty("isEmptySpace", true);
        QTRY_VERIFY(menu->property("splitViewEnabled").toBool());

        QVariant modelResult;
        QVERIFY(QMetaObject::invokeMethod(menu, "buildModel", Q_RETURN_ARG(QVariant, modelResult)));
        const QVariantList items = modelResult.toList();
        QVERIFY(std::any_of(items.cbegin(), items.cend(), [](const QVariant &entry) {
            return entry.toMap().value("action").toString() == "save_current_split";
        }));

        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
                                          Q_ARG(QVariant, QStringLiteral("save_current_split")),
                                          Q_ARG(QVariant, QVariant()),
                                          Q_ARG(QVariant, QVariant())));
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();
        const QVariantList saved = config->property("savedSplits").toList();
        QCOMPARE(saved.size(), 1);
        QCOMPARE(saved.first().toMap().value("primaryPath").toString(), first);
        QCOMPARE(saved.first().toMap().value("secondaryPath").toString(), second);
    }

    void testSavedSplitIsOneBookmark_data()
    {
        QTest::addColumn<QString>("orientation");
        QTest::newRow("top-bottom") << QString("horizontal");
        QTest::newRow("left-right") << QString("vertical");
    }

    void testSavedSplitIsOneBookmark()
    {
        QFETCH(QString, orientation);
        App app;
        QVERIFY(app.load());
        const QString first = app.home.path() + "/first";
        const QString second = app.home.path() + "/second";
        QVERIFY(QDir().mkpath(first));
        QVERIFY(QDir().mkpath(second));

        QVERIFY(QMetaObject::invokeMethod(app.window, "saveSplitPaths",
                                          Q_ARG(QVariant, first), Q_ARG(QVariant, second),
                                          Q_ARG(QVariant, orientation), Q_ARG(QVariant, -1)));
        QCOMPARE(app.bookmarks->rowCount(), 1);
        QVERIFY(!app.bookmarks->containsPath(first));
        QVERIFY(!app.bookmarks->containsPath(second));

        // Reopen through the real sidebar row, with a search active beforehand.
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSearch"));
        QQuickItem *entry = app.item("bookmark_0");
        QTRY_VERIFY(entry = app.item("bookmark_0"));
        QTest::qWait(300); // bookmark insertion animation
        QTest::mouseClick(app.window, Qt::LeftButton, {},
                         entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2)).toPoint());
        TabModel *tab = app.tabModel->activeTab();
        QTRY_VERIFY(tab->splitViewEnabled());
        QCOMPARE(tab->currentPath(), first);
        QCOMPARE(tab->secondaryCurrentPath(), second);
        QCOMPARE(tab->splitOrientation(), orientation);
        QVERIFY(!app.window->property("searchMode").toBool());
        QCOMPARE(app.window->property("activePane").toString(), QString("primary"));

        if (qEnvironmentVariableIsSet("HYPRFM_SPLIT_GRAB")) {
            QTest::qWait(400);
            app.window->grabWindow().save(qEnvironmentVariable("HYPRFM_SPLIT_GRAB") + "-" + orientation + ".png");
        }

        // The shared bookmark menu renames/removes the pair as one entry.
        QVERIFY(app.item("sidebarContextMenuLoader")->setProperty("active", true));
        QObject *menu = app.item("sidebarContextMenuLoader")->property("item").value<QObject *>();
        QVERIFY(menu);
        const QVariantMap item{{"kind", "savedSplit"}, {"index", 0}};
        QVERIFY(menu->setProperty("sidebarItem", item));
        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
                                          Q_ARG(QVariant, QStringLiteral("removebookmark")),
                                          Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, QVariant())));
        QCOMPARE(app.bookmarks->rowCount(), 0);
        QVERIFY(app.bookmarks->savedSplits().isEmpty());
    }

    // #69: "Empty Trash" in the sidebar's Trash menu did nothing.
    void testSidebarEmptyTrashAsksForConfirmation()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(app.item("sidebarContextMenuLoader")->setProperty("active", true));
        QObject *menu = app.item("sidebarContextMenuLoader")->property("item").value<QObject *>();
        QVERIFY(menu);
        QVERIFY(menu->setProperty("sidebarItem", QVariantMap{{"kind", "quickAccess"}, {"path", "trash:///"}}));
        QVERIFY(QMetaObject::invokeMethod(menu, "executeAction",
                                          Q_ARG(QVariant, QStringLiteral("emptytrash")),
                                          Q_ARG(QVariant, QVariant()), Q_ARG(QVariant, QVariant())));
        QVERIFY(app.item("emptyTrashConfirmDialogLoader")->property("active").toBool());
    }

    void testClickingPathBarEditsAndEscapeCancels()
    {
        App app;
        QVERIFY(app.load());
        QQuickItem *bar = app.item("breadcrumb");
        QVERIFY(bar);
        const QString original = app.tabModel->activeTab()->currentPath();
        QTest::mouseClick(app.window, Qt::LeftButton, {},
                         bar->mapToScene(QPointF(bar->width() - 8, bar->height() / 2)).toPoint());
        QVERIFY(bar->property("editMode").toBool());
        QQuickItem *input = app.item("pathInput");
        QVERIFY(input);
        QVERIFY(input->hasActiveFocus());
        QCOMPARE(input->property("selectedText").toString(), original);
        for (const QChar c : QStringLiteral("/tmp"))
            QTest::keyClick(app.window, c.toLatin1());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QVERIFY(!bar->property("editMode").toBool());
        QCOMPARE(app.tabModel->activeTab()->currentPath(), original);
        // Focus goes back to the files, so the keyboard works straight away.
        auto *grid = app.item("primaryFileView")->property("gridViewItem").value<QQuickItem *>();
        QTRY_VERIFY(grid->hasActiveFocus());
    }

    void testPathBarNavigatesTypedDirectory_data()
    {
        QTest::addColumn<QString>("inputKind");
        for (const char *kind : {"absolute", "relative", "colon", "tilde", "completion", "secondary"})
            QTest::newRow(kind) << QString::fromLatin1(kind);
    }

    void testPathBarNavigatesTypedDirectory()
    {
        QFETCH(QString, inputKind);
        App app;
        QVERIFY(app.load());
        // "v1:old" looks like a URI scheme but is a folder in the current one.
        const QString target = app.home.path() + (inputKind == "colon" ? "/v1:old" : "/Folder with spaces");
        QVERIFY(QDir().mkpath(target + "/child"));
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(app.home.path());
        if (inputKind == "secondary") {
            tab->resetSecondaryTo(app.home.path());
            tab->setSplitViewEnabled(true);
            QVERIFY(QMetaObject::invokeMethod(app.window, "setActivePane",
                                              Q_ARG(QVariant, QStringLiteral("secondary"))));
        }
        QTest::keyClick(app.window, Qt::Key_L, Qt::ControlModifier);
        QQuickItem *bar = app.item("breadcrumb");
        QVERIFY(bar);
        QTRY_VERIFY(bar->property("editMode").toBool());
        QQuickItem *input = app.item("pathInput");
        QVERIFY(input);
        const QString typed = inputKind == "relative" ? "Folder with spaces/"
            : inputKind == "colon" ? "v1:old"
            : inputKind == "tilde" ? "~/"
            : inputKind == "completion" ? target.left(target.size() - 3)
            : target + "/";
        input->setProperty("text", typed);
        if (inputKind == "completion")
            QTest::keyClick(app.window, Qt::Key_Tab);
        QTest::keyClick(app.window, Qt::Key_Return);
        const QString expected = inputKind == "tilde" ? QDir::homePath() : target;
        QTRY_COMPARE(QDir::cleanPath(inputKind == "secondary" ? tab->secondaryCurrentPath() : tab->currentPath()), expected);
        QVERIFY(!bar->property("editMode").toBool());
        if (inputKind == "secondary") {
            QCOMPARE(tab->currentPath(), app.home.path());
            QVERIFY(tab->splitViewEnabled());
        }
    }

    // The explicit toolbar/keyboard Home action closes the split; ordinary
    // navigation to ~, including the sidebar, keeps the other pane.
    void testExplicitHomeActionClosesTheSplit()
    {
        App app;
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        const QString sub = app.home.path() + "/sub";
        QVERIFY(QDir().mkpath(sub));
        tab->navigateTo(app.home.path());
        tab->resetSecondaryTo(sub);
        tab->setSplitViewEnabled(true);
        QVERIFY(QMetaObject::invokeMethod(app.window, "setActivePane",
                                          Q_ARG(QVariant, QStringLiteral("secondary"))));
        QVERIFY(QMetaObject::invokeMethod(app.window, "navigateActivePaneTo",
                                          Q_ARG(QVariant, QDir::homePath())));
        QTRY_COMPARE(tab->secondaryCurrentPath(), QDir::homePath());
        QVERIFY(tab->splitViewEnabled());
        QCOMPARE(tab->currentPath(), app.home.path());

        QVERIFY(QMetaObject::invokeMethod(app.window, "goHome"));
        QTRY_VERIFY(!tab->splitViewEnabled());
        QTRY_COMPARE(tab->currentPath(), QDir::homePath());
    }

    // Tab rebuilds the suggestion list for the completed text; the index of
    // the row picked before must not survive into the new list.
    void testPathBarTabThenReturnOpensCompletedPath()
    {
        App app;
        QVERIFY(app.load());
        for (const char *name : {"Dall", "Dbox", "Dcar"})
            QVERIFY(QDir().mkpath(app.home.path() + "/" + name));
        QTest::keyClick(app.window, Qt::Key_L, Qt::ControlModifier);
        QQuickItem *bar = app.item("breadcrumb");
        QTRY_VERIFY(bar->property("editMode").toBool());
        app.item("pathInput")->setProperty("text", app.home.path() + "/D");
        QCOMPARE(bar->property("suggestionItems").toList().size(), 3);
        QTest::keyClick(app.window, Qt::Key_Down);
        QTest::keyClick(app.window, Qt::Key_Down);
        QTest::keyClick(app.window, Qt::Key_Down);
        const QString picked = bar->property("suggestionItems").toList().at(2).toMap().value("path").toString();
        QTest::keyClick(app.window, Qt::Key_Tab);
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(QDir::cleanPath(app.tabModel->activeTab()->currentPath()), QDir::cleanPath(picked));
    }

    // Completing "~/..." offers and inserts "~" paths, not the expanded home.
    void testPathBarCompletionKeepsTilde()
    {
        App app;
        QVERIFY(app.load());
        QTest::keyClick(app.window, Qt::Key_L, Qt::ControlModifier);
        QQuickItem *bar = app.item("breadcrumb");
        QTRY_VERIFY(bar->property("editMode").toBool());
        app.item("pathInput")->setProperty("text", "~/");
        const QVariantList items = bar->property("suggestionItems").toList();
        if (items.isEmpty())
            QSKIP("home has no folders to suggest");
        for (const QVariant &item : items) {
            const QString shown = item.toMap().value("displayPath").toString();
            QVERIFY2(shown.startsWith("~"), qPrintable(shown));
        }
        // Nothing is picked until the user chooses, so Return opens what was typed.
        QCOMPARE(bar->property("suggestionIndex").toInt(), -1);
    }

    // Quick preview is created the first time Space is pressed rather than at
    // startup; the first press has to build it and show the file.
    void testQuickPreviewIsCreatedOnFirstUse()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(!App::findItem(app.window->contentItem(), QStringLiteral("quickPreview")));

        QFile file(app.home.path() + "/note.txt");
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("hello\n");
        file.close();

        QObject *root = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(root, "showQuickPreview",
                                          Q_ARG(QVariant, file.fileName())));
        QQuickItem *preview = App::findItem(app.window->contentItem(), QStringLiteral("quickPreview"));
        QVERIFY(preview);
        QVERIFY(preview->property("active").toBool());
        QCOMPARE(preview->property("filePath").toString(), file.fileName());
    }

    // The cut and paste badges only build their icon while they show; cutting
    // a file still has to put the scissors on it.
    void testCutFileShowsItsScissorsBadge()
    {
        App app;
        QVERIFY(app.load());
        auto scissors = [&]() {
            QList<QQuickItem *> found;
            std::function<void(QQuickItem *)> walk = [&](QQuickItem *item) {
                if (QByteArray(item->metaObject()->className()).startsWith("IconScissors")
                    && item->isVisible())
                    found.append(item);
                for (QQuickItem *child : item->childItems())
                    walk(child);
            };
            walk(app.window->contentItem());
            return found.size();
        };
        QFile file(app.home.path() + "/cut-me.txt");
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        QObject *root = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(root, "navigateActivePaneTo",
                                          Q_ARG(QVariant, app.home.path())));
        QTRY_VERIFY(App::findText(app.window->contentItem(), QStringLiteral("cut-me.txt")));
        QCOMPARE(scissors(), 0);

        auto *clipboard = qvariant_cast<QObject *>(
            app.engine.rootContext()->contextProperty("clipboard"));
        QVERIFY(clipboard);
        QVERIFY(QMetaObject::invokeMethod(clipboard, "cut",
                                          Q_ARG(QStringList, QStringList{file.fileName()})));
        QTRY_COMPARE(scissors(), 1);
    }

    // The confirmation, conflict and app-chooser dialogs are built the first
    // time they open; each has to come up from a cold start.
    void testLazyDialogsOpen_data()
    {
        QTest::addColumn<QString>("dialog");
        QTest::newRow("delete") << "deleteConfirmDialog";
        QTest::newRow("empty trash") << "emptyTrashConfirmDialog";
        QTest::newRow("bulk custom action") << "customActionConfirmDialog";
        QTest::newRow("run executable") << "runExecutableDialog";
        QTest::newRow("conflict") << "conflictDialog";
        QTest::newRow("app chooser") << "appChooserDialog";
    }

    void testLazyDialogsOpen()
    {
        QFETCH(QString, dialog);
        App app;
        QVERIFY(app.load());
        QObject *root = app.window->contentItem()->parent();
        QQuickItem *loader = app.item(dialog + "Loader");
        QVERIFY(loader);
        QCOMPARE(root->property(dialog.toUtf8()).value<QObject *>(), nullptr);

        QVERIFY(QMetaObject::invokeMethod(root, "openDialog",
                                          Q_ARG(QVariant, QVariant::fromValue<QObject *>(loader))));
        auto *item = root->property(dialog.toUtf8()).value<QQuickItem *>();
        QVERIFY(item);
        QTRY_VERIFY(item->isVisible());
    }

    void testRenameOnFolderEntry_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("highlight");
        QTest::addColumn<bool>("directory");
        QTest::newRow("grid") << "grid" << "notes.txt" << "notes" << false;
        QTest::newRow("detailed") << "detailed" << "notes.v2.txt" << "notes.v2" << false;
        QTest::newRow("miller") << "miller" << "notes.txt" << "notes" << false;
        QTest::newRow("folder") << "grid" << "docs.v2" << "docs.v2" << true;
        QTest::newRow("extensionless") << "detailed" << "README" << "README" << false;
        QTest::newRow("dotfile") << "grid" << ".env" << ".env" << false;
    }

    void testRenameOnFolderEntry()
    {
        QFETCH(QString, mode);
        QFETCH(QString, name);
        QFETCH(QString, highlight);
        QFETCH(bool, directory);
        App app;
        const QString folder = app.home.filePath("rename-test");
        const QString path = folder + "/" + name;
        QVERIFY(QDir().mkpath(folder));
        if (directory)
            QVERIFY(QDir().mkdir(path));
        else
            QVERIFY(QFile(path).open(QIODevice::WriteOnly));
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        tab->setViewMode(mode);
        auto *model = app.engine.rootContext()->contextProperty("fsModel").value<FileSystemModel *>();
        QVERIFY(model);
        if (name.startsWith('.'))
            model->setShowHidden(true);
        tab->navigateTo(folder);
        QTRY_COMPARE(model->filePath(0), path);
        QTRY_VERIFY(!model->isLoading());
        QVariant view;
        QTRY_VERIFY(QMetaObject::invokeMethod(app.window, "activeSubView", Q_RETURN_ARG(QVariant, view))
                    && view.value<QQuickItem *>() && view.value<QQuickItem *>()->hasActiveFocus());
        if (mode != "miller")
            QCOMPARE(app.window->property("currentSelectedCount").toInt(), 0);
        QTest::keyClick(app.window, Qt::Key_F2);
        QTRY_COMPARE(app.window->property("renameTargetPath").toString(), path);
        QCOMPARE(app.window->property("currentSelectedCount").toInt(), 1);
        QTRY_VERIFY(app.window->activeFocusItem()
                    && app.window->activeFocusItem()->property("selectedText").toString() == highlight);
        QCOMPARE(app.window->activeFocusItem()->property("text").toString(), name);
        QTest::keyClick(app.window, Qt::Key_X);
        QCOMPARE(app.window->activeFocusItem()->property("text").toString(), "x" + name.mid(highlight.size()));
    }

    void testRenameRespectsSelectionAndEmptyFolder()
    {
        App app;
        const QString folder = app.home.filePath("empty");
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(app.load());
        auto *model = app.engine.rootContext()->contextProperty("fsModel").value<FileSystemModel *>();
        QVERIFY(model);
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(folder);
        QTRY_COMPARE(model->rootPath(), folder);
        QTRY_VERIFY(!model->isLoading());
        QTest::keyClick(app.window, Qt::Key_F2);
        QVERIFY(app.window->property("renameTargetPath").toString().isEmpty());

        const QString files = app.home.filePath("files");
        QVERIFY(QDir().mkpath(files));
        QVERIFY(QFile(files + "/a.txt").open(QIODevice::WriteOnly));
        QVERIFY(QFile(files + "/b.txt").open(QIODevice::WriteOnly));
        tab->navigateTo(files);
        QTRY_COMPARE(model->rowCount(), 2);
        const QString second = model->filePath(1);
        QVERIFY(QMetaObject::invokeMethod(app.window, "focusPathInPane",
                                          Q_ARG(QVariant, QString("primary")),
                                          Q_ARG(QVariant, second), Q_ARG(QVariant, true)));
        QTRY_COMPARE(app.window->property("currentSelectedCount").toInt(), 1);
        QTest::keyClick(app.window, Qt::Key_F2);
        QTRY_COMPARE(app.window->property("renameTargetPath").toString(), second);
    }

    void testMiddleClickFolder_data()
    {
        QTest::addColumn<QString>("mode");
        for (const QString &mode : {QString("grid"), QString("detailed"), QString("miller")})
            QTest::newRow(qPrintable(mode)) << mode;
    }

    void testMiddleClickFolder()
    {
        QFETCH(QString, mode);
        App app;
        const QString root = app.home.filePath("browse");
        QVERIFY(QDir().mkpath(root + "/target"));
        QVERIFY(QFile(root + "/sample.txt").open(QIODevice::WriteOnly));
        QVERIFY(app.load());
        auto *original = app.tabModel->activeTab();
        original->navigateTo(root);
        original->setViewMode(mode);
        const int count = app.tabModel->rowCount();
        auto row = [&](const QString &name) {
            auto *item = App::findText(app.window->contentItem(), name);
            while (item && item->property("filePath").toString() != root + "/" + name)
                item = item->parentItem();
            return item;
        };
        QTRY_VERIFY(row("sample.txt") && row("sample.txt")->isVisible());
        QTest::mouseClick(app.window, Qt::MiddleButton, {}, app.center(row("sample.txt")));
        QCOMPARE(app.tabModel->rowCount(), count);
        QCOMPARE(app.window->property("currentSelectedCount").toInt(), 0);
        QTRY_VERIFY(row("target") && row("target")->isVisible());
        QTest::mouseClick(app.window, Qt::MiddleButton, {}, app.center(row("target")));
        QTRY_COMPARE(app.tabModel->rowCount(), count + 1);
        QCOMPARE(app.tabModel->activeTab()->currentPath(), root + "/target");
        QCOMPARE(original->currentPath(), root);
    }

    // single_click_opens_folders: a click opens a folder, Ctrl+click only
    // selects it, and a habitual double-click does not carry its second
    // click into the folder it just opened (#51).
    void testSingleClickOpensFolders()
    {
        App app;
        const QString configDir = app.home.path() + "/.config/hyprfm";
        QDir().mkpath(configDir);
        {
            QFile f(configDir + "/config.toml");
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("[general]\nsingle_click_opens_folders = true\n");
        }
        QVERIFY(app.load());
        // "a" holds "b" in the same spot, where a leaked second click lands.
        const QString root = app.home.path() + "/root";
        QVERIFY(QDir().mkpath(root + "/a/b"));
        QObject *main = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(main, "navigateActivePaneTo", Q_ARG(QVariant, root)));
        QTRY_VERIFY(App::findText(app.window->contentItem(), QStringLiteral("a")));
        // findText hits the tile's hidden measuring label; click the tile.
        QQuickItem *tile = App::findText(app.window->contentItem(), QStringLiteral("a"))->parentItem();
        QTRY_VERIFY(tile->isVisible() && tile->width() > 0);
        const QPoint a = app.center(tile);

        QTest::mouseClick(app.window, Qt::LeftButton, Qt::ControlModifier, a);
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
        QCOMPARE(app.tabModel->activeTab()->currentPath(), root);

        QTest::mouseDClick(app.window, Qt::LeftButton, {}, a);
        QTRY_COMPARE(app.tabModel->activeTab()->currentPath(), root + "/a");
        QTest::qWait(300);
        QCOMPARE(app.tabModel->activeTab()->currentPath(), root + "/a");
    }

    // Activating a program asks how to run it instead of handing it to
    // xdg-open, which only knows to open scripts in an editor (#48).
    void testActivatingExecutableAsksToRun()
    {
        App app;
        QVERIFY(app.load());
        const QString script = app.home.path() + "/tool.sh";
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("#!/bin/sh\n");
        }
        QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        QObject *root = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(root, "handlePaneFileActivated",
                                          Q_ARG(QVariant, QStringLiteral("primary")),
                                          Q_ARG(QVariant, script),
                                          Q_ARG(QVariant, false)));
        auto *dialog = root->property("runExecutableDialog").value<QQuickItem *>();
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());
        QCOMPARE(root->property("runCandidatePath").toString(), script);
    }

    void testTypingFiltersDisplayedFiles_data()
    {
        QTest::addColumn<QString>("viewMode");
        QTest::addColumn<bool>("split");
        QTest::newRow("grid") << "grid" << false;
        QTest::newRow("detailed") << "detailed" << false;
        QTest::newRow("miller") << "miller" << false;
        QTest::newRow("secondary") << "detailed" << true;
    }

    void testTypingFiltersDisplayedFiles()
    {
        QFETCH(QString, viewMode);
        QFETCH(bool, split);
        App app;
        const QString directory = app.home.filePath("files");
        QVERIFY(QDir().mkpath(directory + "/archive"));
        const QString match = directory + "/optic-notes [draft].txt";
        for (const QString &path : {match, directory + "/optic-novel.txt", directory + "/beam.csv",
                                    directory + "/archive/optic-notes.txt"}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("test");
        }
        QVERIFY(app.load());
        auto *config = qobject_cast<ConfigManager *>(
            app.engine.rootContext()->contextProperty("config").value<QObject *>());
        QVERIFY(config);
        config->saveSettings({{QStringLiteral("dependencyStartupCheck"), false}});

        auto *tab = app.tabModel->activeTab();
        tab->setViewMode(viewMode);
        tab->navigateTo(split ? app.home.path() : directory);
        const QString pane = split ? QStringLiteral("secondary") : QStringLiteral("primary");
        if (split) {
            QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
            tab->navigateSecondaryTo(directory);
            QTRY_COMPARE(app.window->property("splitTransitionProgress").toReal(), 1.0);
            QVERIFY(QMetaObject::invokeMethod(app.window, "setActivePane", Q_ARG(QVariant, pane)));
        }
        auto *status = app.item("statusBar");
        QVERIFY(status);
        QTRY_COMPARE(status->property("itemCount").toInt(), 4);
        QVariant containerVariant;
        QVERIFY(QMetaObject::invokeMethod(app.window, "fileViewForPane", Q_RETURN_ARG(QVariant, containerVariant),
                                          Q_ARG(QVariant, pane)));
        auto *container = containerVariant.value<QQuickItem *>();
        QVERIFY(container);
        auto *input = App::findItem(container, "folderFilterInput");
        QVERIFY(input && !input->isVisible());
        QVariant subVariant;
        QTRY_VERIFY(QMetaObject::invokeMethod(app.window, "activeSubView", Q_RETURN_ARG(QVariant, subVariant))
                    && subVariant.value<QQuickItem *>()
                    && subVariant.value<QQuickItem *>()->hasActiveFocus());

        QTest::keyClick(app.window, Qt::Key_N);
        QTRY_VERIFY(input->isVisible());
        QTRY_VERIFY(input->hasActiveFocus());
        QCOMPARE(input->property("text").toString(), QStringLiteral("n"));
        QCOMPARE(status->property("itemCount").toInt(), 2);
        QTest::keyClick(app.window, Qt::Key_O);
        QCOMPARE(input->property("text").toString(), QStringLiteral("no"));
        QCOMPARE(status->property("itemCount").toInt(), 2);
        QTest::keyClick(app.window, Qt::Key_T);
        QCOMPARE(input->property("text").toString(), QStringLiteral("not"));
        QCOMPARE(status->property("itemCount").toInt(), 1);
        QTRY_VERIFY(App::findTextContaining(container, QStringLiteral("<b>not</b>")));
        QTest::keyClick(app.window, Qt::Key_X);
        QCOMPARE(status->property("itemCount").toInt(), 0);
        QTest::keyClick(app.window, Qt::Key_Backspace);
        QCOMPARE(input->property("text").toString(), QStringLiteral("not"));
        QCOMPARE(status->property("itemCount").toInt(), 1);

        QTest::keyClick(app.window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(app.window, Qt::Key_BracketLeft);
        QCOMPARE(input->property("text").toString(), QStringLiteral("["));
        QCOMPARE(status->property("itemCount").toInt(), 1);
        QTRY_VERIFY(App::findTextContaining(container, QStringLiteral("<b>[</b>")));
        QTest::keyClick(app.window, Qt::Key_Down);
        QTRY_VERIFY(!input->hasActiveFocus());
        QVariant paths;
        QVERIFY(QMetaObject::invokeMethod(app.window, "getSelectedPaths", Q_RETURN_ARG(QVariant, paths),
                                          Q_ARG(QVariant, pane)));
        QCOMPARE(paths.toStringList(), QStringList{match});

        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!input->isVisible());
        QCOMPARE(status->property("itemCount").toInt(), 4);
        QVERIFY(!app.window->property("searchMode").toBool());
        QTest::keyClick(app.window, Qt::Key_N);
        QTRY_VERIFY(input->isVisible());
        if (split)
            tab->navigateSecondaryTo(directory + "/archive");
        else
            tab->navigateTo(directory + "/archive");
        QTRY_VERIFY(!input->isVisible());
        QTRY_COMPARE(status->property("itemCount").toInt(), 1);
    }

    // Typing debounces the recursive search: a burst of keystrokes starts one
    // search, for the last query, once typing pauses.
    void testSearchTypingStartsOneDebouncedSearch()
    {
        App app;
        QVERIFY(app.load());
        QObject *root = app.window->contentItem()->parent();
        QSignalSpy started(app.searchService, &SearchService::isSearchingChanged);
        QVERIFY(QMetaObject::invokeMethod(root, "handleSearchQuery", Q_ARG(QVariant, QStringLiteral("ma"))));
        QVERIFY(QMetaObject::invokeMethod(root, "handleSearchQuery", Q_ARG(QVariant, QStringLiteral("mai"))));
        QVERIFY(QMetaObject::invokeMethod(root, "handleSearchQuery", Q_ARG(QVariant, QStringLiteral("main"))));
        QTest::qWait(300);
        QCOMPARE(started.count(), 0);   // still inside the debounce
        QTRY_VERIFY(started.count() >= 1);
        QCOMPARE(app.searchProxy->property("searchQuery").toString(), QStringLiteral("main"));
    }

    // Properties metadata comes from the preview service's workers now, not
    // from exiftool/ffprobe run on the GUI thread: it has to arrive.
    void testPropertiesMetadataArrivesAsynchronously()
    {
        App app;
        QVERIFY(app.load());
        const QString png = app.home.path() + "/pixel.png";
        QImage image(3, 2, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(png));

        QObject *root = app.window->contentItem()->parent();
        QVERIFY(QMetaObject::invokeMethod(root, "showPropertiesFor", Q_ARG(QVariant, png)));
        QQuickItem *dialog = app.item("propertiesDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(!dialog->property("_metadataKeys").toList().isEmpty());
    }

    void testWheelOverTabStripScrollsTabsInTheFullWindow()
    {
        App app;
        QVERIFY(app.load());
        while (app.tabModel->rowCount() < 12)
            app.tabModel->addTab();
        QTest::qWait(700);   // tab bar height animation + enter animations
        QQuickItem *strip = app.item("tabStrip");
        QVERIFY(strip);
        app.tabModel->setActiveIndex(0);
        QTRY_COMPARE(strip->property("contentX").toReal(), 0.0);
        QVERIFY(strip->property("contentWidth").toReal() > strip->width());

        app.wheel(app.center(strip), QPoint(0, -120));
        QTRY_VERIFY2(strip->property("contentX").toReal() > 0,
                     qPrintable(QStringLiteral("contentX stayed %1").arg(strip->property("contentX").toReal())));
    }

    void testInlineBookmarkRenameCommitsOnReturnAndCancelsOnEscape()
    {
        App app;
        QVERIFY(app.load());
        app.bookmarks->setBookmarks({"~/Documents"});
        QQuickItem *sidebar = app.item("sidebarPanel");
        QVERIFY(sidebar);

        QVERIFY(QMetaObject::invokeMethod(sidebar, "startBookmarkRename", Q_ARG(QVariant, 0)));
        QQuickItem *input = app.item("bookmarkRenameInput");
        QVERIFY(input);
        QTRY_VERIFY(input->hasActiveFocus());
        for (QChar c : QStringLiteral("Work"))   // replaces the selected auto name
            QTest::keyClick(app.window, c.toLatin1());
        QTest::keyClick(app.window, Qt::Key_Return);
        QTRY_COMPARE(sidebar->property("renamingBookmarkIndex").toInt(), -1);
        QCOMPARE(app.bookmarks->data(app.bookmarks->index(0), BookmarkModel::NameRole).toString(),
                 QString("Work"));

        QVERIFY(QMetaObject::invokeMethod(sidebar, "startBookmarkRename", Q_ARG(QVariant, 0)));
        QTRY_VERIFY(input->hasActiveFocus());
        for (QChar c : QStringLiteral("Nope"))
            QTest::keyClick(app.window, c.toLatin1());
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_COMPARE(sidebar->property("renamingBookmarkIndex").toInt(), -1);
        QCOMPARE(app.bookmarks->data(app.bookmarks->index(0), BookmarkModel::NameRole).toString(),
                 QString("Work"));
    }

    // Settings > Layout > Icon Size writes straight into sessionState, so the
    // views have to follow it live. Before this they only read it once at
    // startup and the sliders moved nothing.
    void testIconSizeFromSessionStateReachesTheViews()
    {
        App app;
        QVERIFY(app.load());
        QQuickItem *container = app.item("primaryFileView");
        QVERIFY(container);
        auto subView = [&](const char *alias) {
            return qvariant_cast<QQuickItem *>(container->property(alias));
        };
        QQuickItem *grid = subView("gridViewItem");
        QVERIFY(grid);
        // The other views are only built the first time they are shown.
        QVERIFY(!subView("detailedViewItem") && !subView("millerViewItem"));

        app.sessionState->setGridColumns(4);
        app.sessionState->setRowHeightDetailed(40);
        app.sessionState->setRowHeightMiller(48);
        QTRY_COMPARE(grid->property("columnCount").toInt(), 4);

        // A view built later has to start at the saved zoom, and must not
        // write its own default back over it.
        app.tabModel->activeTab()->setViewMode(QStringLiteral("detailed"));
        QTRY_VERIFY(subView("detailedViewItem"));
        QQuickItem *detailed = subView("detailedViewItem");
        QTRY_COMPARE(detailed->property("rowHeight").toInt(), 40);
        app.tabModel->activeTab()->setViewMode(QStringLiteral("miller"));
        QTRY_VERIFY(subView("millerViewItem"));
        QQuickItem *miller = subView("millerViewItem");
        QTRY_COMPARE(miller->property("rowHeight").toInt(), 48);
        QCOMPARE(app.sessionState->rowHeightDetailed(), 40);
        QCOMPARE(app.sessionState->rowHeightMiller(), 48);

        // Once built, a hidden view keeps following the saved zoom.
        app.sessionState->setRowHeightDetailed(36);
        QTRY_COMPARE(detailed->property("rowHeight").toInt(), 36);

        // A view clamps what it accepts and the mirror writes the clamped
        // value back, so session.json never keeps something unusable.
        app.sessionState->setGridColumns(99);
        QTRY_COMPARE(grid->property("columnCount").toInt(), 12);
        QTRY_COMPARE(app.sessionState->gridColumns(), 12);
    }

    // The file chooser has no tab, so it keeps the header's sort itself: a click
    // on a column sorts the model and the header shows it, and a second click
    // on the same column flips the direction.
    void testPickerHeaderShowsTheSortItApplied()
    {
        App app;
        QTemporaryDir dir;
        for (const auto &[name, bytes] : {std::pair{"a.txt", 1}, std::pair{"b.txt", 1000}}) {
            QFile f(dir.filePath(QString::fromLatin1(name)));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray(bytes, 'x'));
        }
        QVERIFY(app.load(QJsonObject{{"mode", "open"}, {"current_folder", dir.path()}}));
        auto *fs = qobject_cast<FileSystemModel *>(app.picker->sourceModel());
        QVERIFY(fs);
        auto firstRow = [&] { return fs->data(fs->index(0, 0), FileSystemModel::FileNameRole).toString(); };
        QTRY_COMPARE(fs->rowCount(), 2);
        app.window->setProperty("viewMode", QStringLiteral("detailed"));
        QQuickItem *container = app.item("pickerFiles");
        QVERIFY(container);
        QTRY_VERIFY(qvariant_cast<QQuickItem *>(container->property("detailedViewItem")));
        QQuickItem *detailed = qvariant_cast<QQuickItem *>(container->property("detailedViewItem"));
        QCOMPARE(detailed->property("sortColumn").toString(), QStringLiteral("name"));

        QVERIFY(QMetaObject::invokeMethod(detailed, "clickHeader", Q_ARG(QVariant, QStringLiteral("size"))));
        QCOMPARE(detailed->property("sortColumn").toString(), QStringLiteral("size"));
        QCOMPARE(detailed->property("sortAscending").toBool(), true);
        const QString afterFirstClick = firstRow();
        QVERIFY(QMetaObject::invokeMethod(detailed, "clickHeader", Q_ARG(QVariant, QStringLiteral("size"))));
        QCOMPARE(detailed->property("sortAscending").toBool(), false);
        // The second click sorted the model the other way round.
        QTRY_VERIFY2(firstRow() != afterFirstClick, qPrintable(firstRow()));
    }

    // The list header shows the sort that is applied. It used to keep its own
    // state, changed only by header clicks, so entering a folder with a
    // different sort left a stale arrow and the next click looked like a no-op.
    void testDetailedHeaderFollowsTheTabSort()
    {
        App app;
        QVERIFY(app.load());
        QQuickItem *container = app.item("primaryFileView");
        QVERIFY(container);
        app.tabModel->activeTab()->setViewMode(QStringLiteral("detailed"));
        QTRY_VERIFY(qvariant_cast<QQuickItem *>(container->property("detailedViewItem")));
        QQuickItem *detailed = qvariant_cast<QQuickItem *>(container->property("detailedViewItem"));

        app.tabModel->activeTab()->setSortBy(QStringLiteral("modified"));
        app.tabModel->activeTab()->setSortAscending(false);
        QTRY_COMPARE(detailed->property("sortColumn").toString(), QStringLiteral("modified"));
        QCOMPARE(detailed->property("sortAscending").toBool(), false);

        // A header click goes through the container to the tab and back.
        QVERIFY(QMetaObject::invokeMethod(detailed, "clickHeader", Q_ARG(QVariant, QStringLiteral("modified"))));
        QCOMPARE(app.tabModel->activeTab()->sortBy(), QStringLiteral("modified"));
        QCOMPARE(app.tabModel->activeTab()->sortAscending(), true);
        QCOMPARE(detailed->property("sortAscending").toBool(), true);

        // Clicking another column: the view only asks, and shows the new sort
        // once the tab has it.
        QVERIFY(QMetaObject::invokeMethod(detailed, "clickHeader", Q_ARG(QVariant, QStringLiteral("size"))));
        QCOMPARE(app.tabModel->activeTab()->sortBy(), QStringLiteral("size"));
        QCOMPARE(detailed->property("sortColumn").toString(), QStringLiteral("size"));

        // Entering a folder with another sort (its remembered one, or the
        // default from the settings) changes the tab's sort from elsewhere;
        // the header has to follow it after those clicks.
        app.tabModel->activeTab()->setSortBy(QStringLiteral("modified"));
        app.tabModel->activeTab()->setSortAscending(false);
        QTRY_COMPARE(detailed->property("sortColumn").toString(), QStringLiteral("modified"));
        QTRY_COMPARE(detailed->property("sortAscending").toBool(), false);

        // And the next click acts on what the header shows: it flips the
        // direction and the tab follows.
        QVERIFY(QMetaObject::invokeMethod(detailed, "clickHeader", Q_ARG(QVariant, QStringLiteral("modified"))));
        QCOMPARE(app.tabModel->activeTab()->sortAscending(), true);
        QCOMPARE(detailed->property("sortAscending").toBool(), true);
    }

    // "Show in folder" (org.freedesktop.FileManager1) opens the file's folder as
    // a tab and asks the window to select the file. The request comes straight
    // after the tab opens, before the folder has loaded, so the view has to keep
    // it until it has.
    void testRevealPathSelectsTheFileInItsFolder()
    {
        App app;
        QVERIFY(app.load());
        QTemporaryDir dir;
        for (const char *name : {"a.txt", "b.txt", "target.txt", "z.txt"}) {
            QFile f(dir.filePath(QString::fromLatin1(name)));
            QVERIFY(f.open(QIODevice::WriteOnly));
        }

        app.tabModel->openPath(dir.path());
        QVERIFY(QMetaObject::invokeMethod(app.window, "revealPath",
                                          Q_ARG(QVariant, dir.filePath("target.txt"))));

        auto *container = app.item("primaryFileView");
        QVERIFY(container);
        auto *grid = qvariant_cast<QQuickItem *>(container->property("gridViewItem"));
        QVERIFY(grid);
        QTRY_COMPARE(app.tabModel->activeTab()->currentPath(), dir.path());
        QTRY_COMPARE(grid->property("selectedIndices").toList(), QVariantList({2}));
    }

    // A request from another application normally arrives while HyprFM is not
    // the active window; the compositor then activates it, and activation asks
    // the file view for the keyboard. The Properties dialog open at that moment
    // has to keep it: Escape closes the dialog instead of acting on the view
    // behind it.
    void testPropertiesDialogKeepsTheKeyboardWhenTheWindowIsActivated()
    {
        App app;
        QVERIFY(app.load());
        QTemporaryDir dir;
        QFile f(dir.filePath("target.txt"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();

        QVERIFY(QMetaObject::invokeMethod(app.window, "showPropertiesFor", Q_ARG(QVariant, dir.filePath("target.txt"))));
        QQuickItem *dialog = app.item("propertiesDialog");
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->isVisible());

        // What the window does when it becomes active.
        QVERIFY(QMetaObject::invokeMethod(app.window, "scheduleActivePaneFocus"));
        QTest::qWait(300);

        QQuickItem *focused = app.window->activeFocusItem();
        QVERIFY(focused);
        QVERIFY2(focused == dialog || dialog->isAncestorOf(focused),
                 qPrintable(QStringLiteral("focus is on %1").arg(focused->metaObject()->className())));
        QTest::keyClick(app.window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->isVisible());
    }

    // A tab that already shows the folder is reused, which leaves its pane
    // exactly as it was: in Recents the folder's files are not in the list at
    // all. A request from another application brings the folder back first.
    void testShowActivePaneFolderLeavesRecentsOfAnOpenTab()
    {
        App app;
        QVERIFY(app.load());
        QTemporaryDir dir;
        app.tabModel->openPath(dir.path());
        QTRY_COMPARE(app.tabModel->activeTab()->currentPath(), dir.path());

        app.window->setProperty("primaryPaneIsRecents", true);
        app.tabModel->openPath(dir.path());
        QVERIFY(app.window->property("primaryPaneIsRecents").toBool());
        QVERIFY(QMetaObject::invokeMethod(app.window, "showActivePaneFolder"));
        QVERIFY(!app.window->property("primaryPaneIsRecents").toBool());
    }

    // Resizing the window changes how many grid columns fit, not the icon
    // size (#61). grid_fixed_columns brings back the old column-count zoom,
    // where the icons stretch with the window instead.
    void testGridIconSizeFollowsZoomNotWindow()
    {
        App app;
        QVERIFY(app.load());
        auto *container = app.item("primaryFileView");
        QVERIFY(container);
        auto *grid = qvariant_cast<QQuickItem *>(container->property("gridViewItem"));
        QVERIFY(grid);
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();

        app.window->resize(1100, 700);
        QTRY_VERIFY(grid->width() > 700);
        const int wideIcon = grid->property("iconSize").toInt();
        const int wideColumns = grid->property("effectiveColumnCount").toInt();
        app.window->resize(700, 700);
        QTRY_VERIFY(grid->property("effectiveColumnCount").toInt() < wideColumns);
        QCOMPARE(grid->property("iconSize").toInt(), wideIcon);

        // Zooming in still makes the icons bigger.
        app.sessionState->setGridColumns(4);
        QTRY_VERIFY(grid->property("iconSize").toInt() > wideIcon);

        QVariantMap settings;
        settings.insert(QStringLiteral("gridFixedColumns"), true);
        QMetaObject::invokeMethod(config, "saveSettings", Q_ARG(QVariantMap, settings));
        app.window->resize(1100, 700);
        QTRY_COMPARE(grid->property("effectiveColumnCount").toInt(), 4);
        const int fixedWideIcon = grid->property("iconSize").toInt();
        app.window->resize(900, 700);
        QTRY_VERIFY(grid->property("iconSize").toInt() < fixedWideIcon);
        QCOMPARE(grid->property("effectiveColumnCount").toInt(), 4);
    }

    // The Icon Size sliders sit on the Layout page (section 1), which lives in
    // a Loader. Dragging one has to move the zoom, and coming back to the page
    // has to show whatever the zoom is now — including a Ctrl+wheel made while
    // the panel was on another page.
    void testSettingsIconSizeSlidersReadAndWriteTheZoom()
    {
        App app;
        QVERIFY(app.load());
        // The panel is only created the first time it opens.
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSettingsPanel"));
        QObject *panel = app.window->findChild<QObject *>(QStringLiteral("settingsPanel"));
        QVERIFY(panel);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 1)));

        auto slider = [&](const char *name) {
            return panel->findChild<QObject *>(QLatin1String(name));
        };
        QObject *gridSlider = slider("iconSizeGrid");
        QVERIFY(gridSlider);
        QVERIFY(slider("iconSizeDetailed") && slider("iconSizeMiller"));

        // Dragging the grid slider one notch right must enlarge the icons,
        // which means one column fewer.
        const int columnsBefore = app.sessionState->gridColumns();
        QVERIFY(QMetaObject::invokeMethod(gridSlider, "moved",
                                          Q_ARG(qreal, gridSlider->property("value").toReal() + 1)));
        QCOMPARE(app.sessionState->gridColumns(), columnsBefore - 1);

        // Zoom changed elsewhere shows up when the page is next shown.
        app.sessionState->setGridColumns(3);
        app.sessionState->setRowHeightDetailed(50);
        app.sessionState->setRowHeightMiller(24);
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 0)));
        QVERIFY(QMetaObject::invokeMethod(panel, "showSection", Q_ARG(QVariant, 1)));

        QObject *reloadedGrid = slider("iconSizeGrid");
        QVERIFY(reloadedGrid);
        QCOMPARE(reloadedGrid->property("value").toInt(),
                 reloadedGrid->property("gridSpan").toInt() - 3);
        QCOMPARE(slider("iconSizeDetailed")->property("value").toInt(), 50);
        QCOMPARE(slider("iconSizeMiller")->property("value").toInt(), 24);
    }

    // Switching view used to be reachable only through Ctrl+1/2/3 or the
    // right-click menu. The toolbar now carries the three modes, and the
    // active one is marked.
    void testToolbarViewSwitcherChangesTheViewMode()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(app.tabModel->activeTab());
        QCOMPARE(app.tabModel->activeTab()->viewMode(), QString("grid"));

        auto button = [&](const char *mode) {
            return app.item(QStringLiteral("viewModeButton_") + QLatin1String(mode));
        };
        QQuickItem *grid = button("grid");
        QQuickItem *miller = button("miller");
        QQuickItem *detailed = button("detailed");
        QVERIFY(grid && miller && detailed);
        QVERIFY(grid->property("current").toBool());
        QVERIFY(!miller->property("current").toBool());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(miller));
        QTRY_COMPARE(app.tabModel->activeTab()->viewMode(), QString("miller"));
        QTRY_VERIFY(miller->property("current").toBool());
        QVERIFY(!grid->property("current").toBool());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(detailed));
        QTRY_COMPARE(app.tabModel->activeTab()->viewMode(), QString("detailed"));

        // The Ctrl+1/2/3 shortcuts still drive the same state, so the toolbar
        // has to follow them too.
        QTest::keyClick(app.window, Qt::Key_1, Qt::ControlModifier);
        QTRY_COMPARE(app.tabModel->activeTab()->viewMode(), QString("grid"));
        QTRY_VERIFY(grid->property("current").toBool());
    }

    void testToolbarSplitButtonsSelectTheirOrientation()
    {
        App app;
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        QVERIFY(tab);
        auto *vertical = app.item("verticalSplitButton");
        auto *horizontal = app.item("horizontalSplitButton");
        QVERIFY(vertical && horizontal);
        auto *grid = app.item("viewModeButton_grid");
        QVERIFY(grid);
        QCOMPARE(vertical->parentItem(), horizontal->parentItem());
        QVERIFY(vertical->parentItem() != grid->parentItem());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(vertical));
        QTRY_VERIFY(tab->splitViewEnabled());
        QCOMPARE(tab->splitOrientation(), QStringLiteral("vertical"));
        QVERIFY(vertical->property("current").toBool());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(horizontal));
        QTRY_COMPARE(tab->splitOrientation(), QStringLiteral("horizontal"));
        QVERIFY(tab->splitViewEnabled());
        QVERIFY(horizontal->property("current").toBool());

        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(horizontal));
        QTRY_VERIFY(!tab->splitViewEnabled());
    }

    static void showOtherFolderInSecondary(App &app)
    {
        const QString other = app.home.path() + "/other";
        QVERIFY(QDir().mkpath(other));
        app.tabModel->activeTab()->navigateSecondaryTo(other);
        QTRY_COMPARE(app.tabModel->activeTab()->secondaryCurrentPath(), other);
    }

    // Opening a split in the other orientation used to animate the side-by-side
    // to stacked fold while the new pane grew in, so a horizontal split first
    // appeared on the right and then dropped down. With no split on screen the
    // orientation must jump, so the pane grows in from below from the start.
    void testOpeningHorizontalSplitDoesNotFold()
    {
        App app;
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        QVERIFY(tab && !tab->splitViewEnabled());
        auto *frame = app.item("primaryPaneFrame");
        QVERIFY(frame && frame->parentItem());
        QQuickItem *paneRow = frame->parentItem();
        QCOMPARE(paneRow->property("orientationProgress").toReal(), 0.0);

        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitInOrientation",
                                          Q_ARG(QVariant, QStringLiteral("horizontal"))));
        QVERIFY(tab->splitViewEnabled());
        QCOMPARE(paneRow->property("orientationProgress").toReal(), 1.0);
        auto *secondary = app.item("secondaryPaneLoader");
        QVERIFY(secondary);
        QCOMPARE(secondary->x(), 0.0);

        // A split already on screen still folds when its orientation changes.
        QTRY_COMPARE(app.window->property("splitTransitionProgress").toReal(), 1.0);
        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitOrientation"));
        QTRY_VERIFY(paneRow->property("orientationProgress").toReal() < 1.0
                    && paneRow->property("orientationProgress").toReal() > 0.0);
    }

    void testActiveSplitAppearsInSidebarUntilSaved()
    {
        App app;
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        QVERIFY(tab);
        auto *sidebar = app.item("sidebarPanel");
        auto *activeSplit = app.item("activeSplitRow");
        auto *save = app.item("saveActiveSplitButton");
        auto *emptyHint = app.item("emptyBookmarksHint");
        QVERIFY(sidebar && activeSplit && save && emptyHint);
        QVERIFY(!sidebar->property("activeSplitVisible").toBool());

        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
        // A new split shows the same folder twice: nothing worth saving yet.
        QTRY_VERIFY(tab->splitViewEnabled());
        QVERIFY(!sidebar->property("activeSplitVisible").toBool());
        showOtherFolderInSecondary(app);
        QTRY_VERIFY(sidebar->property("activeSplitVisible").toBool());
        QVERIFY(emptyHint->isVisible());
        app.window->grabWindow();
        QTRY_VERIFY(app.center(save).x() > 0);
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(save));
        QTRY_COMPARE(app.bookmarks->rowCount(), 1);
        QVERIFY(tab->splitViewEnabled());
        QTRY_VERIFY(!sidebar->property("activeSplitVisible").toBool());
        const auto split = app.bookmarks->splitAt(0);
        QCOMPARE(split.value("primaryPath").toString(), tab->currentPath());
        QCOMPARE(split.value("secondaryPath").toString(), tab->secondaryCurrentPath());
    }

    void testDragActiveSplitIntoEmptyBookmarks()
    {
        App app;
        QVERIFY(app.load());
        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
        showOtherFolderInSecondary(app);
        auto *activeSplit = app.item("activeSplitRow");
        auto *emptyHint = app.item("emptyBookmarksHint");
        QVERIFY(activeSplit && emptyHint);
        QTRY_VERIFY(emptyHint->isVisible());
        app.window->grabWindow();
        QTRY_VERIFY(app.center(activeSplit).x() > 0);

        const QPoint start = app.center(activeSplit);
        const QPoint finish = app.center(emptyHint);
        QTest::mousePress(app.window, Qt::LeftButton, {}, start);
        QTest::mouseMove(app.window, start + QPoint(0, 12));
        QTest::mouseMove(app.window, finish);
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, finish);
        QTRY_COMPARE(app.bookmarks->rowCount(), 1);
    }

    void testDragActiveSplitAmongExistingBookmarks()
    {
        App app;
        QVERIFY(app.load());
        const QString folder = app.home.path() + "/favorite";
        QVERIFY(QDir().mkpath(folder));
        app.bookmarks->addBookmark(folder);
        QCOMPARE(app.bookmarks->rowCount(), 1);
        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
        showOtherFolderInSecondary(app);
        auto *activeSplit = app.item("activeSplitRow");
        QQuickItem *firstBookmark = nullptr;
        QTRY_VERIFY(firstBookmark = app.item("bookmark_0"));
        QVERIFY(activeSplit);
        app.window->grabWindow();

        const QPoint start = app.center(activeSplit);
        const QPoint finish = firstBookmark->mapToScene(
            QPointF(firstBookmark->width() / 2, 4)).toPoint();
        QTest::mousePress(app.window, Qt::LeftButton, {}, start);
        QTest::mouseMove(app.window, start + QPoint(0, 12));
        QTest::mouseMove(app.window, finish);
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, finish);
        QTRY_COMPARE(app.bookmarks->rowCount(), 2);
        QCOMPARE(app.bookmarks->splitAt(0).value("primaryPath").toString(),
                 app.tabModel->activeTab()->currentPath());
    }

    // The status bar reports free space as a Dolphin-style meter: the bar
    // fills with what is used and the label sits on it. The fill has to track
    // the ratio and step through accent/warning/error at 75% and 90%, since a
    // meter nobody can read at a glance is just a coloured box.
    // The sidebar folds away on its own in a narrow window, comes back when
    // there is room again, and stops second-guessing the user the moment they
    // decide for themselves.
    void testSidebarFoldsAwayInANarrowWindow()
    {
        App app;
        QVERIFY(app.load());
        QQuickWindow *window = app.window;
        // The default threshold is 700; the window starts at 1100x700.
        QVERIFY(window->property("sidebarVisible").toBool());
        QVERIFY(!window->property("windowTooNarrowForSidebar").toBool());

        // Narrow: folds away.
        window->resize(560, 700);
        QTRY_VERIFY(!window->property("sidebarVisible").toBool());

        // Still toggleable by hand while narrow.
        QMetaObject::invokeMethod(window, "toggleSidebar");
        QTRY_VERIFY(window->property("sidebarVisible").toBool());

        // And that choice survives widening - no second restore on top of it.
        window->resize(1100, 700);
        QTRY_VERIFY(window->property("sidebarVisible").toBool());

        // Closing it by hand in a wide window keeps it closed when narrowed
        // and widened again.
        QMetaObject::invokeMethod(window, "toggleSidebar");
        QTRY_VERIFY(!window->property("sidebarVisible").toBool());
        window->resize(560, 700);
        QTest::qWait(50);
        QVERIFY(!window->property("sidebarVisible").toBool());
        window->resize(1100, 700);
        QTest::qWait(50);
        QVERIFY(!window->property("sidebarVisible").toBool());

        // HYPRFM_TEST_GRAB=<prefix> writes wide/narrow frames for eyeballing.
        if (qEnvironmentVariableIsSet("HYPRFM_TEST_GRAB")) {
            const QString prefix = qEnvironmentVariable("HYPRFM_TEST_GRAB");
            QMetaObject::invokeMethod(window, "toggleSidebar");   // back on
            QTest::qWait(400);
            window->grabWindow().save(prefix + QStringLiteral("-wide.png"));
            window->resize(560, 700);
            QTest::qWait(600);
            window->grabWindow().save(prefix + QStringLiteral("-narrow.png"));
            window->resize(1100, 700);
            QTest::qWait(600);
            window->grabWindow().save(prefix + QStringLiteral("-wide-again.png"));
        }
    }

    void testHidingLastQuickAccessEntryCollapsesSection()
    {
        App app;
        QVERIFY(app.load());
        auto *config = app.owner.findChild<ConfigManager *>();
        auto *home = app.item("quickAccess_Home");
        auto *separator = app.item("quickAccessSeparator");
        QVERIFY(config && home && separator);
        auto *column = home->parentItem();
        QStringList hidden{"Recents", "Trash", "Network", "Pictures", "Downloads"};
        config->saveSettings({{"hiddenQuickAccess", hidden}});
        QTRY_COMPARE(column->height(), home->height());
        QVERIFY(home->isVisible() && separator->isVisible());

        hidden.append("Home");
        config->saveSettings({{"hiddenQuickAccess", hidden}});
        QTRY_COMPARE(column->height(), 0);
        QVERIFY(!separator->isVisible());

        hidden.removeLast();
        config->saveSettings({{"hiddenQuickAccess", hidden}});
        QTRY_VERIFY(column->height() > 0 && separator->isVisible());
    }

    void testSidebarHeaderChoices()
    {
        App app;
        QVERIFY(app.load());
        QQuickWindow *window = app.window;
        auto *config = app.engine.rootContext()->contextProperty("config").value<QObject *>();
        QQuickItem *root = window->contentItem();
        QQuickItem *header = App::findItem(root, QStringLiteral("sidebarHeader"));
        QQuickItem *title = App::findItem(root, QStringLiteral("sidebarTitle"));
        QQuickItem *logo = App::findItem(root, QStringLiteral("sidebarLogo"));
        QQuickItem *toggle = App::findItem(root, QStringLiteral("sidebarToggleButton"));
        QVERIFY(header && title && logo && toggle);

        auto choose = [&](const char *value) {
            QVariantMap settings;
            settings.insert(QStringLiteral("sidebarHeader"), QString::fromLatin1(value));
            QMetaObject::invokeMethod(config, "saveSettings", Q_ARG(QVariantMap, settings));
        };

        QVERIFY(header->isVisible() && title->isVisible() && !logo->isVisible());
        QVERIFY(!toggle->property("shown").toBool());

        choose("logo");
        QTRY_VERIFY(logo->isVisible());
        QVERIFY(header->isVisible() && !title->isVisible());
        QTRY_VERIFY(logo->property("status").toInt() == 1);   // Image.Ready

        choose("button");
        QTRY_VERIFY(!logo->isVisible());
        QVERIFY(header->isVisible() && !title->isVisible());
        QVERIFY(!toggle->property("shown").toBool());

        // No header: the toolbar button closes the sidebar, and opens it again.
        choose("none");
        QTRY_VERIFY(!header->isVisible());
        QVERIFY(toggle->property("shown").toBool());
        QVERIFY(window->property("sidebarVisible").toBool());
        QMetaObject::invokeMethod(toggle, "clicked");
        QTRY_VERIFY(!window->property("sidebarVisible").toBool());
        QMetaObject::invokeMethod(toggle, "clicked");
        QTRY_VERIFY(window->property("sidebarVisible").toBool());
    }

    void testStatusBarDiskMeterTracksUsage()
    {
        App app;
        QVERIFY(app.load());
        QQuickItem *statusBar = app.item("statusBar");
        QVERIFY(statusBar);
        QQuickItem *meter = App::findItem(statusBar, QStringLiteral("diskMeter"));
        QQuickItem *fill = App::findItem(statusBar, QStringLiteral("diskMeterFill"));
        QVERIFY(meter && fill);

        // A real directory is on screen, so the meter is showing something.
        QVERIFY(meter->isVisible());

        auto show = [&](qint64 total, qint64 free) {
            statusBar->setProperty("diskTotal", double(total));
            statusBar->setProperty("diskFree", double(free));
        };
        auto tierColour = [&] { return meter->property("fillColor").value<QColor>(); };

        show(1000, 750);
        QTRY_COMPARE(meter->property("usedFraction").toDouble(), 0.25);
        QTRY_VERIFY(qAbs(fill->width() - meter->width() * 0.25) < 1.0);
        const QColor normal = tierColour();

        // Just under and just over each threshold, so the boundaries are the
        // thing under test rather than three arbitrary values.
        show(1000, 251);
        QTRY_COMPARE(tierColour(), normal);
        show(1000, 250);
        QTRY_VERIFY(tierColour() != normal);
        const QColor warning = tierColour();

        show(1000, 101);
        QTRY_COMPARE(tierColour(), warning);
        show(1000, 100);
        QTRY_VERIFY(tierColour() != warning);
        QVERIFY(tierColour() != normal);

        show(1000, 50);
        QTRY_VERIFY(qAbs(fill->width() - meter->width() * 0.95) < 1.0);

        // Nothing to report hides the meter rather than drawing an empty bar.
        statusBar->setProperty("diskTotal", -1.0);
        statusBar->setProperty("diskFree", -1.0);
        QTRY_VERIFY(!meter->isVisible());
    }

    void testPreviewCopyAndSelectAll_data()
    {
        QTest::addColumn<bool>("quick");
        QTest::addColumn<QString>("extension");
        for (bool quick : {true, false})
            for (const QString &ext : {QString("md"), QString("txt"), QString("rs")})
                QTest::newRow(qPrintable((quick ? "quick-" : "miller-") + ext)) << quick << ext;
    }

    void testPreviewCopyAndSelectAll()
    {
        QFETCH(bool, quick);
        QFETCH(QString, extension);
        App app;
        const QString fileName = QStringLiteral("sample.") + extension;
        const QString path = app.home.filePath(fileName);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        if (extension == "md")
            file.write("# Heading\n\nAlpha Beta Gamma\nSecond line\n");
        else if (extension == "txt")
            file.write("Alpha Beta Gamma\nSecond line\n");
        else
            file.write("fn main() { /* Alpha Beta Gamma */ }\n");
        file.close();

        QVERIFY(app.load());
        auto *config = qobject_cast<ConfigManager *>(
            app.engine.rootContext()->contextProperty("config").value<QObject *>());
        QVERIFY(config);
        config->saveSettings({{QStringLiteral("dependencyStartupCheck"), false}});
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(app.home.path());
        tab->setViewMode("miller");
        auto *model = app.engine.rootContext()->contextProperty("fsModel").value<QObject *>();
        QTRY_COMPARE(model->property("rootPath").toString(), app.home.path());
        QTRY_VERIFY(!model->property("isLoading").toBool());
        QVERIFY(QMetaObject::invokeMethod(app.window, "focusPathInPane", Q_ARG(QVariant, QString("primary")),
                                          Q_ARG(QVariant, path), Q_ARG(QVariant, true)));
        QTRY_COMPARE(app.window->property("currentSelectedCount").toInt(), 1);

        // Normal file-copy keeps working while the file list has focus.
        QGuiApplication::clipboard()->clear();
        QTest::keyClick(app.window, Qt::Key_C, Qt::ControlModifier);
        QTRY_VERIFY(QGuiApplication::clipboard()->text().startsWith(QStringLiteral("file://")));
        QVERIFY(QGuiApplication::clipboard()->text().contains(fileName));

        if (quick)
            QVERIFY(QMetaObject::invokeMethod(app.window, "showQuickPreview", Q_ARG(QVariant, path)));
        QTRY_VERIFY(app.item(quick ? "quickPreviewText" : "millerPreviewText"));
        auto *text = app.item(quick ? "quickPreviewText" : "millerPreviewText");
        QTRY_VERIFY(text->isVisible());
        auto *document = text->property("textDocument").value<QQuickTextDocument *>();
        QVERIFY(document && document->textDocument());
        QTRY_VERIFY(document->textDocument()->toPlainText().contains(QStringLiteral("Alpha Beta Gamma")));

        if (quick)
            QTest::qWait(config->animDurationSlow());

        const QString plain = document->textDocument()->toPlainText();
        const int phraseStart = plain.indexOf(QStringLiteral("Alpha Beta Gamma"));
        QVERIFY(phraseStart >= 0);
        const int phraseEnd = phraseStart + QStringLiteral("Alpha Beta Gamma").size();
        QRectF startRect;
        QRectF endRect;
        QVERIFY(QMetaObject::invokeMethod(text, "positionToRectangle",
                                          Q_RETURN_ARG(QRectF, startRect), Q_ARG(int, phraseStart)));
        QVERIFY(QMetaObject::invokeMethod(text, "positionToRectangle",
                                          Q_RETURN_ARG(QRectF, endRect), Q_ARG(int, phraseEnd)));
        const QPoint start = text->mapToScene(QPointF(startRect.left() + 1, startRect.center().y())).toPoint();
        const QPoint end = text->mapToScene(QPointF(endRect.left() + 1, endRect.center().y())).toPoint();

        QTest::mousePress(app.window, Qt::LeftButton, {}, start);
        QTest::mouseMove(app.window, QPoint((start.x() + end.x()) / 2, end.y()));
        QTest::mouseMove(app.window, end);
        QTest::mouseRelease(app.window, Qt::LeftButton, {}, end);

        QVERIFY(text->hasActiveFocus());
        const QString selected = text->property("selectedText").toString();
        QVERIFY(!selected.isEmpty());
        QVERIFY(selected.contains(QStringLiteral("Alpha")));

        QGuiApplication::clipboard()->clear();
        QTest::keyClick(app.window, Qt::Key_C, Qt::ControlModifier);
        const QString expectedSelection = QString(selected).replace(QChar(0x2029), QLatin1Char('\n'));
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), expectedSelection);
        QVERIFY(!QGuiApplication::clipboard()->text().startsWith(QStringLiteral("file://")));

        QGuiApplication::clipboard()->clear();
        QTest::keyClick(app.window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(app.window, Qt::Key_C, Qt::ControlModifier);
        QTRY_VERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("Alpha Beta Gamma")));
        if (extension == "md" || extension == "txt")
            QVERIFY(QGuiApplication::clipboard()->text().contains(QStringLiteral("Second line")));

        if (quick) {
            QTest::keyClick(app.window, Qt::Key_Escape);
            auto *previewScope = app.window->property("quickPreview").value<QQuickItem *>();
            QVERIFY(previewScope);
            QTRY_VERIFY(!previewScope->property("active").toBool());
        }
    }

    void testOpenContainingFolderFromSearch_data()
    {
        QTest::addColumn<QString>("pane");
        QTest::addColumn<QString>("viewMode");
        QTest::addColumn<bool>("sameFolder");
        QTest::newRow("grid") << "primary" << "grid" << false;
        QTest::newRow("already-in-folder") << "primary" << "miller" << true;
        QTest::newRow("split-column") << "secondary" << "miller" << false;
    }

    void testOpenContainingFolderFromSearch()
    {
        QFETCH(QString, pane);
        QFETCH(QString, viewMode);
        QFETCH(bool, sameFolder);
        App app;
        QVERIFY(app.load());
        const QString directory = app.home.path() + "/search-root";
        const QString containingFolder = sameFolder ? directory : directory + "/target";
        const QString otherFolder = directory + "/other";
        QVERIFY(QDir().mkpath(containingFolder));
        QVERIFY(QDir().mkpath(otherFolder));
        const QString file = containingFolder + "/match.txt";
        for (const QString &path : {file, otherFolder + "/match.txt", containingFolder + "/aaa.txt"}) {
            QFile entry(path);
            QVERIFY(entry.open(QIODevice::WriteOnly));
            entry.write("test");
        }

        auto *tab = app.tabModel->activeTab();
        tab->setViewMode(viewMode);
        const bool secondary = pane == "secondary";
        if (secondary) {
            tab->navigateTo(app.home.path());
            QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
            tab->navigateSecondaryTo(directory);
            QVERIFY(QMetaObject::invokeMethod(app.window, "setActivePane", Q_ARG(QVariant, pane)));
        } else {
            tab->navigateTo(directory);
        }
        QVERIFY(QMetaObject::invokeMethod(app.window, "openSearch"));
        QVERIFY(QMetaObject::invokeMethod(app.window, "handleSearchQuery",
                                          Q_ARG(QVariant, QStringLiteral("match"))));
        QVERIFY(QMetaObject::invokeMethod(app.window, "handleSearchEnter"));
        auto *proxy = secondary ? qobject_cast<SearchProxyModel *>(
            app.engine.rootContext()->contextProperty("splitSearchProxy").value<QObject *>()) : app.searchProxy;
        QVERIFY(proxy);
        QTRY_COMPARE(proxy->rowCount(), 2);
        int row = 0;
        while (row < proxy->rowCount() && proxy->filePath(row) != file)
            ++row;
        QVERIFY(row < proxy->rowCount());

        QVariant containerResult;
        QVERIFY(QMetaObject::invokeMethod(app.window, "fileViewForPane", Q_RETURN_ARG(QVariant, containerResult),
                                          Q_ARG(QVariant, pane)));
        auto *container = containerResult.value<QQuickItem *>();
        QVERIFY(container);
        auto *list = viewMode == "miller" ? App::findItem(container, "millerCurrentColumn")
                                          : container->property("gridViewItem").value<QQuickItem *>();
        QVERIFY(list);
        auto resultItem = [&] {
            QQuickItem *item = nullptr;
            QMetaObject::invokeMethod(list, "itemAtIndex", Q_RETURN_ARG(QQuickItem *, item), Q_ARG(int, row));
            return item;
        };
        QTRY_VERIFY(resultItem());
        QTest::mouseClick(app.window, Qt::RightButton, {}, app.center(resultItem()));
        QTRY_VERIFY(app.item("contextMenu") && app.item("contextMenu")->isVisible());
        auto *menu = app.item("contextMenu");
        QCOMPARE(menu->property("targetPath").toString(), file);
        const QString label = QStringLiteral("Open Containing Folder");
        QTRY_VERIFY(App::findText(menu, label));
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(App::findText(menu, label)));

        QTRY_COMPARE(secondary ? tab->secondaryCurrentPath() : tab->currentPath(), containingFolder);
        QTRY_VERIFY(!app.window->property("searchMode").toBool());
        if (secondary)
            QCOMPARE(tab->currentPath(), app.home.path());
        auto selectedPaths = [&] {
            QVariant paths;
            QMetaObject::invokeMethod(app.window, "getSelectedPaths", Q_RETURN_ARG(QVariant, paths),
                                      Q_ARG(QVariant, pane));
            return paths.toStringList();
        };
        QTRY_COMPARE(selectedPaths(), QStringList{file});
    }

    static Qt::DropAction dropUrls(App &app, const QPoint &pos, const QList<QUrl> &urls,
                                   Qt::DropActions actions = Qt::CopyAction,
                                   Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        QMimeData mime;
        mime.setUrls(urls);
        QDragEnterEvent enter(pos, actions, &mime, Qt::LeftButton, modifiers);
        QCoreApplication::sendEvent(app.window, &enter);
        QDragMoveEvent move(pos, actions, &mime, Qt::LeftButton, modifiers);
        QCoreApplication::sendEvent(app.window, &move);
        QDropEvent drop(QPointF(pos), actions, &mime, Qt::LeftButton, modifiers);
        QCoreApplication::sendEvent(app.window, &drop);
        return drop.isAccepted() ? drop.dropAction() : Qt::IgnoreAction;
    }

    void testDropThroughSymlinkDefaultsToCopy()
    {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString link = root.filePath("link");
        QVERIFY(QFile::link(root.path(), link));
        DragHelper helper(nullptr);
        QCOMPARE(helper.defaultFileDropAction({root.filePath("a")}, link), int(Qt::CopyAction));
        QCOMPARE(helper.defaultFileDropAction({link + "/a"}, root.path()), int(Qt::CopyAction));
    }

    void testSplitDropChoosesCopyOrMove_data()
    {
        QTest::addColumn<QString>("viewMode");
        QTest::addColumn<bool>("differentMount");
        QTest::addColumn<Qt::KeyboardModifiers>("modifiers");
        QTest::addColumn<Qt::DropAction>("action");
        QTest::newRow("grid-across-mounts") << "grid" << true << Qt::KeyboardModifiers{} << Qt::CopyAction;
        QTest::newRow("detailed-same-mount") << "detailed" << false << Qt::KeyboardModifiers{} << Qt::MoveAction;
        QTest::newRow("detailed-ctrl") << "detailed" << false << Qt::KeyboardModifiers{Qt::ControlModifier} << Qt::CopyAction;
        QTest::newRow("miller-shift") << "miller" << true << Qt::KeyboardModifiers{Qt::ShiftModifier} << Qt::MoveAction;
    }

    void testSplitDropChoosesCopyOrMove()
    {
        QFETCH(QString, viewMode);
        QFETCH(bool, differentMount);
        QFETCH(Qt::KeyboardModifiers, modifiers);
        QFETCH(Qt::DropAction, action);
        App app;
        QTemporaryDir destination(differentMount ? QStringLiteral("/dev/shm/hyprfm-drop-XXXXXX")
                                                : app.home.filePath("drop-XXXXXX"));
        auto mountKey = [](const QString &path) {
            const QStorageInfo info(path);
            return info.isValid() ? info.device() + QByteArrayLiteral("|") + info.rootPath().toUtf8() : QByteArray{};
        };
        const QByteArray sourceMount = mountKey(app.home.path());
        if (sourceMount.isEmpty() || (differentMount
                && (!destination.isValid() || mountKey(destination.path()) == sourceMount)))
            QSKIP("The test needs a known mount for each pane");
        QVERIFY(destination.isValid());
        const QString source = app.home.filePath("dragged folder");
        QVERIFY(QDir().mkpath(source));
        {
            QFile file(source + "/document.txt");
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("test contents"), 13);
        }
        QVERIFY(app.load());
        auto *tab = app.tabModel->activeTab();
        tab->navigateTo(app.home.path());
        tab->setViewMode(viewMode);
        QVERIFY(QMetaObject::invokeMethod(app.window, "toggleSplitView"));
        tab->navigateSecondaryTo(destination.path());

        QVariant secondary;
        QTRY_VERIFY(QMetaObject::invokeMethod(app.window, "fileViewForPane", Q_RETURN_ARG(QVariant, secondary),
                                              Q_ARG(QVariant, QStringLiteral("secondary")))
                    && secondary.value<QQuickItem *>());
        auto *view = secondary.value<QQuickItem *>();
        QTRY_VERIFY(view->width() > 0 && view->height() > 0);
        QTRY_COMPARE(app.window->property("splitTransitionProgress").toReal(), 1.0);
        auto *fileOps = qobject_cast<FileOperations *>(
            app.engine.rootContext()->contextProperty("fileOps").value<QObject *>());
        QVERIFY(fileOps);
        QSignalSpy finished(fileOps, &FileOperations::operationFinished);
        const QPoint target = view->mapToScene(QPointF(view->width() * 0.45, view->height() * 0.75)).toPoint();
        QCOMPARE(dropUrls(app, target, {QUrl::fromLocalFile(source)}, Qt::CopyAction | Qt::MoveAction, modifiers),
                 action);
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY2(finished.at(0).at(0).toBool(), qPrintable(finished.at(0).at(1).toString()));
        QFile copied(destination.filePath("dragged folder/document.txt"));
        QVERIFY(copied.open(QIODevice::ReadOnly));
        QCOMPARE(copied.readAll(), QByteArray("test contents"));
        QCOMPARE(QFile::exists(source + "/document.txt"), action == Qt::CopyAction);
    }

    void testChooseApplicationMakesDefaultAndReportsFailure()
    {
        if (QStandardPaths::findExecutable("gio").isEmpty())
            QSKIP("GIO is required");

        App app;
        const QString userConfig = app.home.filePath("user-config");
        const QString systemConfig = app.home.filePath("system-config");
        const QString data = app.home.filePath("data");
        QVERIFY(QDir().mkpath(data + "/applications"));
        QVERIFY(QDir().mkpath(systemConfig));
        QFile blocked(userConfig);
        QVERIFY(blocked.open(QIODevice::WriteOnly));
        blocked.close();
        QFile desktop(data + "/applications/hyprfm-test-editor.desktop");
        QVERIFY(desktop.open(QIODevice::WriteOnly));
        desktop.write("[Desktop Entry]\nType=Application\nName=Editor\nExec=true %f\nMimeType=application/json;\n");
        desktop.close();
        QFile fallback(systemConfig + "/mimeapps.list");
        QVERIFY(fallback.open(QIODevice::WriteOnly));
        fallback.write("[Default Applications]\napplication/json=hyprfm-test-editor.desktop;\n");
        fallback.close();

        const QMap<QByteArray, QByteArray> environment {
            {"XDG_CONFIG_HOME", userConfig.toUtf8()}, {"XDG_CONFIG_DIRS", systemConfig.toUtf8()},
            {"XDG_DATA_HOME", data.toUtf8()}, {"XDG_DATA_DIRS", data.toUtf8()},
            {"XDG_CURRENT_DESKTOP", "umbriel"}
        };
        QMap<QByteArray, QByteArray> previous;
        for (auto iter = environment.cbegin(); iter != environment.cend(); ++iter) {
            previous.insert(iter.key(), qgetenv(iter.key().constData()));
            qputenv(iter.key().constData(), iter.value());
        }
        auto restore = qScopeGuard([&previous] {
            for (auto iter = previous.cbegin(); iter != previous.cend(); ++iter) {
                if (iter.value().isNull()) qunsetenv(iter.key().constData());
                else qputenv(iter.key().constData(), iter.value());
            }
        });

        QVERIFY(app.load());
        auto *chooserLoader = app.item("appChooserDialogLoader");
        QVERIFY(chooserLoader && chooserLoader->setProperty("active", true));
        auto *chooser = app.window->property("appChooserDialog").value<QQuickItem *>();
        QVERIFY(chooser);
        QVERIFY(chooser->setProperty("mimeType", "text/plain"));
        QVERIFY(QMetaObject::invokeMethod(chooser, "open"));
        QTRY_VERIFY(App::findItem(chooser, "makeDefaultApplication_0"));
        auto *button = App::findItem(chooser, "makeDefaultApplication_0");
        QVERIFY(button->isVisible());
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(button));
        QTRY_VERIFY(!chooser->property("errorText").toString().isEmpty());
        QVERIFY(chooser->isVisible());

        QVERIFY(blocked.remove());
        QVERIFY(QDir().mkpath(userConfig));
        QTest::mouseClick(app.window, Qt::LeftButton, {}, app.center(button));
        QTRY_VERIFY2(!chooser->isVisible(), qPrintable(chooser->property("errorText").toString()));
        auto *model = app.engine.rootContext()->contextProperty("fsModel").value<FileSystemModel *>();
        QVERIFY(model);
        QCOMPARE(model->defaultApp("text/plain"), QString("hyprfm-test-editor.desktop"));
        QVERIFY(QFile::exists(userConfig + "/mimeapps.list"));
    }
};

QTEST_MAIN(TestMainWindow)
#include "tst_mainwindow.moc"
