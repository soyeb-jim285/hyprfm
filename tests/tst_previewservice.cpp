#include <QSignalSpy>
#include <QTest>
#include <QThread>
#include <functional>
#include <sys/stat.h>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QPdfWriter>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSvgRenderer>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QUuid>

#include "services/previewservice.h"
#include "services/markdownpreview.h"

class TestPreviewService : public QObject
{
    Q_OBJECT

private:
    static constexpr const char *kRequester = "test";

    static bool batAvailable()
    {
        return !QStandardPaths::findExecutable("bat").isEmpty()
            || !QStandardPaths::findExecutable("batcat").isEmpty();
    }

    static bool md2htmlAvailable()
    {
        return !QStandardPaths::findExecutable("md2html").isEmpty();
    }

    static QString findTrashEntryUri(const QString &originalPath)
    {
        QProcess proc;
        proc.start("gio", {
            "list",
            "-l",
            "-u",
            "-a",
            "trash::orig-path",
            "trash:///"
        });
        if (!proc.waitForFinished(5000) || proc.exitCode() != 0)
            return {};

        const QStringList lines = QString::fromUtf8(proc.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            if (line.contains("trash::orig-path=" + originalPath))
                return line.section('\t', 0, 0).trimmed();
        }

        return {};
    }

private slots:
    void testLoadTextPreview()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/notes.txt";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("alpha\nbeta\ngamma\n");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 1024, 20);

        QCOMPARE(preview.value("error").toString(), QString());
        QCOMPARE(preview.value("isBinary").toBool(), false);
        QVERIFY(preview.value("content").toString().contains("beta"));
        if (batAvailable()) {
            QCOMPARE(preview.value("usesBat").toBool(), true);
            QVERIFY(preview.value("html").toString().contains("alpha"));
        }
    }

    // Qt loads <img> through QQuickPixmap, which fetches http(s) URLs, so a
    // Markdown file from anywhere untrusted could report back that it had been
    // previewed and hand over the reader's IP. Remote images never reach the
    // rendered HTML; local ones stay, since they cost no network request.
    // tst_previewservice_no_md2html runs this again with Qt's renderer.
    void testMarkdownPreviewDropsRemoteImages()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/notes.md";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# Title\n\n"
                   "![tracker](http://tracker.invalid/pixel.png)\n\n"
                   "![secure](https://tracker.invalid/pixel.png)\n\n"
                   "<img src=\"http://tracker.invalid/raw.png\">\n\n"
                   "<img src='//tracker.invalid/scheme-relative.png'>\n\n"
                   "![local](diagram.png)\n");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 4096, 40);
        const QString html = preview.value("html").toString();

        QCOMPARE(preview.value("markdown").toBool(), true);
        QVERIFY2(!html.contains("tracker.invalid"), qPrintable(html));
        QVERIFY(html.contains("diagram.png"));
        QVERIFY(html.contains("Title"));
    }

    // The Markdown branch renders the text the line cap already trimmed, so a
    // long document costs no more than it does through bat.
    // CSV/TSV come back as table rows, not bat output: quotes may hold the
    // delimiter, "" and newlines, a semicolon export is sniffed, and a read
    // that stops mid-row drops that row instead of showing half of it.
    void testDelimitedFilesPreviewAsTables()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &data) {
            QFile file(dir.filePath(name));
            if (file.open(QIODevice::WriteOnly))
                file.write(data);
            return file.fileName();
        };
        const auto rows = [](const QVariantMap &preview) {
            QList<QStringList> out;
            for (const QVariant &row : preview.value("table").toMap().value("rows").toList())
                out.append(row.toStringList());
            return out;
        };
        PreviewService service;

        QVariantMap preview = service.loadTextPreview(write("a.csv",
            "name,note\r\n\"Doe, Jane\",\"said \"\"hi\"\"\nthen left\"\r\nBob,\r\n"));
        QCOMPARE(preview.value("usesBat").toBool(), false);
        QCOMPARE(rows(preview), (QList<QStringList>{
            {"name", "note"}, {"Doe, Jane", "said \"hi\" then left"}, {"Bob", ""}}));
        QCOMPARE(preview.value("truncated").toBool(), false);

        preview = service.loadTextPreview(write("eu.csv", "a;b;c\n1,5;2;3\n"));
        QCOMPARE(rows(preview), (QList<QStringList>{{"a", "b", "c"}, {"1,5", "2", "3"}}));

        preview = service.loadTextPreview(write("t.tsv", "x\ty,z\n1\t2\n"));
        QCOMPARE(rows(preview), (QList<QStringList>{{"x", "y,z"}, {"1", "2"}}));

        // 16 bytes ends inside "row2": that half row is dropped.
        preview = service.loadTextPreview(write("cut.csv", "h1,h2\nrow1,v\nrow2,v\n"), 16);
        QCOMPARE(rows(preview), (QList<QStringList>{{"h1", "h2"}, {"row1", "v"}}));
        QCOMPARE(preview.value("truncated").toBool(), true);
    }

    // JSON is re-indented, not parsed: key order survives, braces and quotes
    // inside strings are left alone, a cut-off file still formats, and deep
    // nesting cannot blow the output up.
    void testJsonPreviewIsPrettyPrinted()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto write = [&](const QString &name, const QByteArray &data) {
            QFile file(dir.filePath(name));
            if (file.open(QIODevice::WriteOnly))
                file.write(data);
            return file.fileName();
        };
        PreviewService service;

        QVariantMap preview = service.loadTextPreview(write("a.json",
            "{\"z\":1,\"a\":[1,2,{}],\"s\":\"x{,}\\\"y\",\"e\":[]}"));
        QCOMPARE(preview.value("content").toString(), QStringLiteral(
            "{\n  \"z\": 1,\n  \"a\": [\n    1,\n    2,\n    {}\n  ],\n"
            "  \"s\": \"x{,}\\\"y\",\n  \"e\": []\n}"));

        // A read that stops mid-file still formats what it got.
        preview = service.loadTextPreview(write("cut.json", "{\"k\":[1,2,3,4]}"), 9);
        QCOMPARE(preview.value("content").toString(), QStringLiteral("{\n  \"k\": [\n    1,\n    2"));

        preview = service.loadTextPreview(write("deep.json", QByteArray(100000, '[')), 1024 * 1024, 400);
        QVERIFY(preview.value("content").toString().size() < 400 * 70);
        QCOMPARE(preview.value("truncated").toBool(), true);
    }

    void testCsvColumnsAreCapped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("wide.csv"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray(100000, ',') + "\n");
        file.close();
        PreviewService service;
        const QVariantMap table = service.loadTextPreview(file.fileName(), 1024 * 1024)
                                      .value("table").toMap();
        QCOMPARE(table.value("columnWidths").toList().size(), 200);
        QCOMPARE(table.value("rows").toList().constFirst().toStringList().size(), 200);
    }

    void testMarkdownPreviewHonoursTheLineCap()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/long.md";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        for (int line = 0; line < 400; ++line)
            file.write(QStringLiteral("- entry %1\n").arg(line).toUtf8());
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 1024 * 1024, 20);

        QCOMPARE(preview.value("markdown").toBool(), true);
        const QString html = preview.value("html").toString();
        QVERIFY(html.contains("entry 0"));
        QVERIFY2(!html.contains("entry 300"), qPrintable(html.left(200)));
    }

    // Runs fn on a worker thread and reports whether it returned in time.
    // A stuck thread is leaked on purpose: deleting a running QThread qFatals.
    static bool returnsWithin(int ms, std::function<void()> fn)
    {
        QThread *thread = QThread::create(std::move(fn));
        thread->start();
        const bool finished = thread->wait(ms);
        if (finished)
            delete thread;
        return finished;
    }

    void testAnsiToHtmlSurvivesBareEscape()
    {
        // bat passes non-CSI escapes (e.g. ESC ( B) through verbatim; the
        // converter must consume them instead of spinning forever.
        QString html;
        QVERIFY2(returnsWithin(3000, [&html]() {
            html = PreviewService::ansiToHtml(QByteArray("hi \x1b(B there\n"));
        }), "ansiToHtml did not return on a bare ESC byte");
        QVERIFY(html.contains("hi"));
        QVERIFY(html.contains("there"));
    }

    void testFifoPreviewDoesNotBlock()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString fifo = dir.path() + "/notes";
        QCOMPARE(::mkfifo(fifo.toLocal8Bit().constData(), 0600), 0);

        PreviewService service;
        QVariantMap preview;
        QVERIFY2(returnsWithin(3000, [&]() {
            preview = service.loadTextPreview(fifo, 1024, 20);
        }), "loadTextPreview blocked on a FIFO");
        QVERIFY(!preview.value("error").toString().isEmpty());
    }

    void testBatOutputIsBoundedByMaxBytes()
    {
        if (!batAvailable())
            QSKIP("bat not found in PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/huge.json";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[");
        file.write(QByteArray(1024 * 1024, '1'));   // one 1 MB line
        file.write("]");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 1024, 20);
        QCOMPARE(preview.value("usesBat").toBool(), true);
        // highlighting 1 KB of input can never need anything near 64 KB of HTML
        QVERIFY2(preview.value("html").toString().size() < 64 * 1024,
                 qPrintable(QString::number(preview.value("html").toString().size())));
    }

    // Markdown goes through md2html rather than bat, so the preview pane can
    // show a styled document. Without md4c's CLI installed the service must
    // still hand back the raw source via bat instead of a blank pane.
    void testMarkdownPreviewRendersHtml()
    {
        if (!md2htmlAvailable())
            QSKIP("md2html not found in PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/README.md";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# Title\n\nSome *emphasis* here.\n");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 4096, 100);

        QCOMPARE(preview.value("error").toString(), QString());
        QCOMPARE(preview.value("isBinary").toBool(), false);
        QCOMPARE(preview.value("markdown").toBool(), true);
        // QML routes the RichText branch off usesBat, so it must be set too.
        QCOMPARE(preview.value("usesBat").toBool(), true);
        const QString html = preview.value("html").toString();
        QVERIFY2(html.contains("<h1"), qPrintable(html.left(200)));
        QVERIFY2(html.contains("<em>"), qPrintable(html.left(200)));
        // Raw source must not leak through as the body.
        QVERIFY2(!html.contains("# Title"), qPrintable(html.left(200)));
    }

    void testMarkdownPreviewRendersGraphicsAndTasks()
    {
        if (!md2htmlAvailable())
            QSKIP("md2html not found in PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("graphics.md"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# Graphics\n"
                   "\n"
                   "- [x] Done\n"
                   "- [ ] Pending\n"
                   "\n"
                   "> ~~~svg\n"
                   "> <svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 60 40\">\n"
                   ">   <rect width=\"60\" height=\"40\" fill=\"#de251e\"/>\n"
                   "> </svg>\n"
                   "> ~~~\n"
                   "\n"
                   "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"30\">\n"
                   "  <circle cx=\"20\" cy=\"15\" r=\"10\" fill=\"#229a50\"/>\n"
                   "</svg>\n"
                   "\n"
                   "```svg\n"
                   "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"60\" height=\"40\">\n"
                   "  <image href=\"https://tracker.invalid/pixel.png\" width=\"60\" height=\"40\"/>\n"
                   "</svg>\n"
                   "```\n"
                   "\n"
                   "```xml\n"
                   "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"60\" height=\"40\"/>\n"
                   "```\n"
                   "\n"
                   "![Local figure](images/plot.svg)\n");
        file.close();

        PreviewService service;
        const QString html = service.loadTextPreview(file.fileName()).value("html").toString();
        QCOMPARE(html.count("data:image/svg+xml;base64,"), 2);
        const QRegularExpression imageData("data:image/svg[+]xml;base64,([A-Za-z0-9+/=]+)");
        const auto firstImage = imageData.match(html);
        QSvgRenderer renderer(QByteArray::fromBase64(firstImage.captured(1).toLatin1()));
        QVERIFY(renderer.isValid());
        QImage diagram(renderer.defaultSize(), QImage::Format_ARGB32_Premultiplied);
        diagram.fill(Qt::transparent);
        QPainter painter(&diagram);
        renderer.render(&painter);
        painter.end();
        QCOMPARE(diagram.pixelColor(diagram.width() / 2, diagram.height() / 2), QColor("#de251e"));
        QVERIFY(html.contains("&#9745;"));
        QVERIFY(html.contains("&#9744;"));
        QVERIFY(html.contains("&lt;image href="));
        QVERIFY(html.contains("images/plot.svg"));
    }

    void testMarkdownPreviewRendersMathOutsideCode()
    {
#ifndef HYPRFM_MARKDOWN_MATH
        QSKIP("Built without JKQTMathText");
#else
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("equations.md"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("An inline $x_1^2$ and \\(\\sqrt{x}\\).\n"
                   "\n"
                   "\\[\n"
                   "\\frac{a}{b}\n"
                   "\\]\n"
                   "\n"
                   "$$\\sum_{i=1}^{n} i$$\n"
                   "\n"
                   "Prices $5 and $10 are ordinary text.\n"
                   "\n"
                   "Literal `$x^2$` and \\$z+1$.\n"
                   "\n"
                   "```sh\n"
                   "printf '%s' '$x^2$'\n"
                   "```\n"
                   "\n"
                   "An unsupported $\\HyprfmUnknownCommand{1}$ stays readable.\n");
        file.close();

        PreviewService service;
        const auto preview = [&](bool lightTheme) {
            return service.loadTextPreview(file.fileName(), 4096, 100, lightTheme).value("html").toString();
        };
        const QString dark = preview(false);
        const QString light = preview(true);
        QCOMPARE(dark.count("data:image/svg+xml;base64,"), 4);
        QCOMPARE(light.count("data:image/svg+xml;base64,"), 4);
        QVERIFY(dark != light);
        const QRegularExpression equationSvg("data:image/svg[+]xml;base64,([A-Za-z0-9+/=]+)#hyprfm-svg,");
        auto equations = equationSvg.globalMatch(dark);
        while (equations.hasNext()) {
            const QByteArray svg = QByteArray::fromBase64(equations.next().captured(1).toLatin1());
            QVERIFY(svg.contains("<path"));
            QVERIFY(!svg.contains("<text"));
            QVERIFY(!svg.contains("<image"));
        }
        QVERIFY(dark.contains("$5 and $10"));
        QVERIFY(dark.contains("$x^2$"));
        QVERIFY(dark.contains("$z+1$"));
        QVERIFY(dark.contains("$\\HyprfmUnknownCommand{1}$"));
#endif
    }

    void testHtmlPreviewAndLiteralSource()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath("notes.xhtml"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray html = "<html><head><link rel=stylesheet href=https://blocked.invalid/a.css>"
                                "<style>@import 'https://blocked.invalid/b.css';</style></head>"
                                "<body><h1>Heading</h1><script>hidden()</script>"
                                "<p style='background-image:url(https://blocked.invalid/p.png)'>Text</p>"
                                "<img src=&#104;ttps://blocked.invalid/c.png>"
                                "<img src='local.png' src='https://blocked.invalid/d.png'>"
                                "<table><tr><td>Cell</td></tr></table></body></html>";
        QCOMPARE(file.write(html), html.size());
        file.close();

        PreviewService service;
        QVERIFY(service.hasSourceView(file.fileName()));
        const auto rendered = service.loadTextPreview(file.fileName());
        QVERIFY(rendered.value("htmlDocument").toBool());
        const auto rich = rendered.value("html").toString();
        QVERIFY(rich.contains("<h1>Heading</h1>"));
        QVERIFY(rich.contains("local.png"));
        QVERIFY(rich.contains("border=\"1\""));
        QVERIFY(!rich.contains("blocked.invalid"));
        QVERIFY(!rich.contains("hidden()"));

        const auto source = service.loadTextPreview(file.fileName(), 4096, 40, false, true);
        QCOMPARE(source.value("content").toString(), QString::fromUtf8(html));
        QVERIFY(!source.value("htmlDocument").toBool());
    }

    void testLiteralSourceHighlighting_data()
    {
        QTest::addColumn<QString>("extension");
        QTest::addColumn<QByteArray>("source");
        QTest::newRow("markdown") << QString("md") << QByteArray("# Heading\n\n`code`\n");
        QTest::newRow("html") << QString("html") << QByteArray("<h1>Heading</h1>");
        QTest::newRow("xht") << QString("XHT") << QByteArray("<h1>Heading</h1>");
        QTest::newRow("svg") << QString("svg") << QByteArray("<svg width=\"30\"></svg>\n");
        QTest::newRow("json") << QString("json") << QByteArray("{ \"value\": 42 }\n");
        QTest::newRow("csv") << QString("csv") << QByteArray("Name,Value\n\"a,b\",42\n");
        QTest::newRow("tsv") << QString("tsv") << QByteArray("Name\tValue\n\"a,b\"\t42\n");
    }

    void testLiteralSourceHighlighting()
    {
        if (!batAvailable())
            QSKIP("bat not installed");
        QFETCH(QString, extension);
        QFETCH(QByteArray, source);
        QTemporaryDir dir;
        QFile file(dir.filePath("example." + extension));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(source), source.size());
        file.close();

        PreviewService service;
        for (const bool lightTheme : {false, true}) {
            const auto preview = service.loadTextPreview(file.fileName(), 4096, 40, lightTheme, true);
            const QString highlighted = preview.value("html").toString();
            QVERIFY(preview.value("usesBat").toBool());
            QVERIFY(highlighted.contains("<span style=\"color:"));
            QCOMPARE(preview.value("content").toString(), QString::fromUtf8(source));
            QTextDocument document;
            document.setHtml(highlighted);
            QCOMPARE(document.toPlainText(), QString::fromUtf8(source));
        }
    }

    void testMarkdownTablesGetBorders()
    {
        if (!md2htmlAvailable())
            QSKIP("md2html not found in PATH");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/table.md";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("| a | b |\n|---|---|\n| 1 | 2 |\n");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 4096, 100);

        // Qt only draws a bordered grid when the tag carries a border
        // attribute; md2html emits a bare <table>.
        QVERIFY2(preview.value("html").toString().contains("border=\"1\""),
                 "table border attribute was not injected");
    }

    void testPlainTextIsNotTreatedAsMarkdown()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/notes.txt";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# not a heading here\n");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 4096, 20);

        QCOMPARE(preview.value("markdown").toBool(), false);
        if (batAvailable()) {
            QCOMPARE(preview.value("usesBat").toBool(), true);
            QVERIFY(!preview.value("html").toString().contains("<h1"));
        }
    }

    void testBinaryPreviewDetection()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/blob.bin";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray::fromHex("89504e470d0a1a0a00000000"));
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(path, 1024, 20);

        QCOMPARE(preview.value("isBinary").toBool(), true);
        QCOMPARE(preview.value("content").toString(), QString());
    }

    void testDirectoryPreview()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        QDir root(dir.path());
        QVERIFY(root.mkdir("Folder"));
        QFile file(root.filePath("alpha.txt"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("hello");
        file.close();

        PreviewService service;
        const QVariantMap preview = service.loadDirectoryPreview(dir.path(), 20);
        const QStringList entries = preview.value("entries").toStringList();

        QVERIFY(entries.contains("Folder/"));
        QVERIFY(entries.contains("alpha.txt"));
    }

    void testLocalPreviewPathForRegularFile()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/doc.pdf";
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("dummy");
        file.close();

        PreviewService service;
        QCOMPARE(service.localPreviewPath(path), path);
    }

    void testLoadPdfPreview()
    {
        PreviewService service;
        if (!service.pdfPreviewAvailable())
            QSKIP("PDF preview support is unavailable in this build");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString path = dir.path() + "/preview.pdf";
        QPdfWriter writer(path);
        writer.setPageSize(QPageSize(QPageSize::A4));
        QPainter painter(&writer);
        painter.drawText(QPointF(72.0, 100.0), QStringLiteral("Preview Test"));
        painter.end();

        const QVariantMap preview = service.loadPdfPreview(path);
        QCOMPARE(preview.value("error").toString(), QString());
        QCOMPARE(preview.value("localPath").toString(), path);
        QVERIFY(preview.value("pageCount").toInt() >= 1);
    }

    void testTrashPreviewCacheKeepsOnlyCurrentFile()
    {
        if (QStandardPaths::findExecutable("gio").isEmpty())
            QSKIP("gio not found in PATH");

        const QString uniqueId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString dirPath = QDir::homePath() + "/.cache/hyprfm-test-preview-evict-" + uniqueId;
        QDir().mkpath(dirPath);
        QStringList uris;
        for (const char *name : {"one.txt", "two.txt"}) {
            const QString filePath = dirPath + "/" + name;
            QFile file(filePath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(name);
            file.close();
            QProcess trashProc;
            trashProc.start("gio", {"trash", filePath});
            if (!trashProc.waitForFinished(5000) || trashProc.exitCode() != 0)
                QSKIP("gio trash failed in this environment");
            const QString uri = findTrashEntryUri(filePath);
            if (uri.isEmpty())
                QSKIP("Could not find trashed file URI");
            uris.append(uri);
        }
        QDir().rmdir(dirPath);

        PreviewService service;
        const QString first = service.localPreviewPath(uris.at(0));
        QVERIFY(QFile::exists(first));
        const QString second = service.localPreviewPath(uris.at(1));
        QVERIFY(QFile::exists(second));
        QVERIFY2(!QFile::exists(first), "previous trash preview copy was not evicted");
    }

    void testTrashTextPreview()
    {
        if (QStandardPaths::findExecutable("gio").isEmpty())
            QSKIP("gio not found in PATH");

        const QString uniqueId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString dirPath = QDir::homePath() + "/.cache/hyprfm-test-preview-service-" + uniqueId;
        QDir().mkpath(dirPath);

        const QString filePath = dirPath + "/preview.txt";
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("trash preview text");
        file.close();

        QProcess trashProc;
        trashProc.start("gio", {"trash", filePath});
        if (!trashProc.waitForFinished(5000) || trashProc.exitCode() != 0)
            QSKIP("gio trash failed in this environment");

        const QString trashUri = findTrashEntryUri(filePath);
        if (trashUri.isEmpty())
            QSKIP("Could not find trashed file URI");

        PreviewService service;
        const QVariantMap preview = service.loadTextPreview(trashUri, 1024, 20);

        QCOMPARE(preview.value("error").toString(), QString());
        QCOMPARE(preview.value("isBinary").toBool(), false);
        QVERIFY(preview.value("content").toString().contains("trash preview text"));
        if (batAvailable())
            QCOMPARE(preview.value("usesBat").toBool(), true);

        const QString cachedPath = service.localPreviewPath(trashUri);
        QVERIFY(!cachedPath.isEmpty());
        QVERIFY(QFileInfo::exists(cachedPath));

        QProcess removeProc;
        removeProc.start("gio", {"remove", "-f", trashUri});
        removeProc.waitForFinished(5000);
        QDir(dirPath).removeRecursively();
    }

    // ── Async path ──

    void testRequestPreviewDeliversOffThread()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/note.txt";
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("hello async\n");
        f.close();

        PreviewService service;
        QSignalSpy spy(&service, &PreviewService::previewReady);
        service.requestPreview(kRequester, path, QStringLiteral("text"));

        // Must not have completed synchronously -- the whole point is that
        // the GUI thread returns immediately.
        QCOMPARE(spy.count(), 0);
        QVERIFY(spy.wait(10000));

        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), kRequester);
        QCOMPARE(spy.at(0).at(1).toString(), path);
        const QVariantMap data = spy.at(0).at(2).toMap();
        QVERIFY(data.contains("text"));
        QVERIFY(data.value("text").toMap().value("content").toString().contains("hello async"));
    }

    void testSupersededRequestIsDropped()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto write = [&](const QString &name, const QByteArray &body) {
            const QString path = dir.path() + "/" + name;
            QFile f(path);
            f.open(QIODevice::WriteOnly);
            f.write(body);
            f.close();
            return path;
        };
        const QString first = write("first.txt", "FIRST");
        const QString second = write("second.txt", "SECOND");

        PreviewService service;
        QSignalSpy spy(&service, &PreviewService::previewReady);

        // Simulates holding an arrow key: the earlier request must never
        // reach QML, or the panel shows the wrong file's contents.
        service.requestPreview(kRequester, first, QStringLiteral("text"));
        service.requestPreview(kRequester, second, QStringLiteral("text"));

        QVERIFY(spy.wait(10000));
        QTest::qWait(500);   // give any stale worker time to misbehave

        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(1).toString(), second);
    }

    void testCancelPreviewSuppressesResult()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/cancelled.txt";
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("nobody sees this");
        f.close();

        PreviewService service;
        QSignalSpy spy(&service, &PreviewService::previewReady);
        service.requestPreview(kRequester, path, QStringLiteral("text"));
        service.cancelPreview(kRequester);

        QTest::qWait(1000);
        QCOMPARE(spy.count(), 0);
    }

    void testRequestersDoNotCancelEachOther()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.path() + "/shared.txt";
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("shared");
        f.close();

        PreviewService service;
        QSignalSpy spy(&service, &PreviewService::previewReady);

        // The Miller column and the quick-preview overlay share one service.
        // With a single global generation counter, whichever asked first
        // would be silently dropped and its panel would stay blank.
        service.requestPreview(QStringLiteral("miller"), path, QStringLiteral("text"));
        service.requestPreview(QStringLiteral("quick"), path, QStringLiteral("text"));

        QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 10000);

        QStringList requesters{spy.at(0).at(0).toString(), spy.at(1).at(0).toString()};
        requesters.sort();
        QCOMPARE(requesters, (QStringList{"miller", "quick"}));
    }

    void testMarkdownRejectsForgedSvgMarkerAndOfflineBypasses()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString notePath = dir.filePath(QStringLiteral("note.md"));
        const QString outside = dir.filePath(QStringLiteral("secret.svg"));
        const QString subDir = dir.filePath(QStringLiteral("sub"));
        QVERIFY(QDir().mkpath(subDir));
        {
            QFile f(outside);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("<svg xmlns='http://www.w3.org/2000/svg'><rect width='10' height='10'/></svg>");
        }
        const QString forgedData = QStringLiteral("data:image/svg+xml;base64,PHN2Zz48L3N2Zz4=#hyprfm-svg,forged");
        const QString md = QStringLiteral(
            "![forged](%1)\n\n"
            "<img src=\"../secret.svg\">\n\n"
            "<img src=\"https://example.com/pixel.png\" onerror=\"alert(1)\">\n")
            .arg(forgedData);
        const QString mdHtml = renderMarkdownPreview(md, false, subDir + QStringLiteral("/doc.md"));
        QVERIFY(!mdHtml.contains(QStringLiteral("#hyprfm-svg")));
        QVERIFY(!mdHtml.contains(QStringLiteral("https://example.com/pixel.png")));
        QVERIFY(!mdHtml.contains(QStringLiteral("onerror")));
        QVERIFY(!mdHtml.contains(outside));

        // Direct HTML preview also strips unspaced attributes and external images.
        const QString rawHtml = renderHtmlPreview(
            QStringLiteral("<p><img alt=\"a\"src=\"https://example.com/pixel.png\" onerror=\"alert(1)\"></p>"),
            false, subDir + QStringLiteral("/doc.html"));
        QVERIFY(!rawHtml.contains(QStringLiteral("https://example.com/pixel.png")));
        QVERIFY(!rawHtml.contains(QStringLiteral("onerror")));

        // Forged data URL with fake marker token must not be trusted by prepareMarkdownGraphics.
        PreviewService service;
        QTextDocument doc;
        const QVariantMap prepared = service.prepareMarkdownGraphics(
            &doc, QStringLiteral("<p><img src=\"%1\" hyprfm-md-tok=\"forged\"></p>").arg(forgedData));
        QCOMPARE(prepared.value(QStringLiteral("images")).toList().size(), 0);
        Q_UNUSED(notePath);
    }

    // A figure as a plotting library or an editor saves it -- a DOCTYPE, <metadata>, a <style>,
    // Inkscape's and Sodipodi's own elements -- is drawn, without them; it used to vanish whole,
    // not even its caption left. One that loads from outside still is not, and says so by its
    // caption, its source never written.
    void testMarkdownPreviewDrawsEditorSvgFiguresAndCaptionsRefusedOnes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            QFile f(dir.filePath(QStringLiteral("plot.svg")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"no\"?>\n"
                    "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\"\n"
                    "  \"http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd\">\n"
                    "<svg xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"60pt\" height=\"40pt\""
                    " viewBox=\"0 0 60 40\" xmlns=\"http://www.w3.org/2000/svg\" version=\"1.1\""
                    " xmlns:inkscape=\"http://www.inkscape.org/namespaces/inkscape\""
                    " xmlns:sodipodi=\"http://sodipodi.sourceforge.net/DTD/sodipodi-0.dtd\""
                    " inkscape:version=\"1.4\">\n"
                    " <metadata>\n  <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                    "<rdf:Description/></rdf:RDF>\n </metadata>\n"
                    " <sodipodi:namedview id=\"view\" pagecolor=\"#ffffff\"/>\n"
                    " <defs>\n  <style type=\"text/css\">*{stroke-linejoin: round; stroke-linecap: butt}"
                    "</style>\n </defs>\n"
                    " <!-- a comment -->\n"
                    " <g id=\"figure_1\" inkscape:label=\"Layer 1\">\n"
                    "  <a href=\"https://example.invalid/page\"><rect width=\"60\" height=\"40\""
                    " style=\"fill: #de251e\"/></a>\n"
                    "  <text x=\"5\" y=\"20\" style=\"font-size: 8px\">x &amp; y</text>\n"
                    " </g>\n</svg>\n");
        }
        {
            QFile f(dir.filePath(QStringLiteral("tracker.svg")));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
                    "<image href=\"https://tracker.invalid/pixel.png\" width=\"10\" height=\"10\"/></svg>");
        }
        const QString md = QStringLiteral(
            "![The plot](plot.svg)\n\n![A tracking figure](tracker.svg)\n\n"
            "![A remote one](https://tracker.invalid/pixel.png)\n");
        const QString html = renderMarkdownPreview(md, true, dir.filePath(QStringLiteral("doc.md")));

        QCOMPARE(html.count(QStringLiteral("data:image/svg+xml;base64,")), 1);
        const QRegularExpression imageData(QStringLiteral("data:image/svg[+]xml;base64,([A-Za-z0-9+/=]+)"));
        const QByteArray svg = QByteArray::fromBase64(imageData.match(html).captured(1).toLatin1());
        for (const char *gone : {"DOCTYPE", "metadata", "rdf:", "sodipodi", "inkscape", "comment",
                                 "example.invalid"})
            QVERIFY2(!svg.contains(gone), gone);
        QVERIFY(svg.contains("stroke-linejoin: round"));      // (its own safe <style> kept)
        QVERIFY(svg.contains("x &amp; y"));
        QSvgRenderer renderer(svg);
        QVERIFY(renderer.isValid());
        QImage drawn(renderer.defaultSize(), QImage::Format_ARGB32_Premultiplied);
        drawn.fill(Qt::transparent);
        QPainter painter(&drawn);
        renderer.render(&painter);
        painter.end();
        QCOMPARE(drawn.pixelColor(drawn.width() - 2, drawn.height() - 2), QColor("#de251e"));

        QVERIFY2(!html.contains(QStringLiteral("tracker.invalid")), qPrintable(html));
        if (md2htmlAvailable())                               // (Qt's renderer drops the alt)
            QVERIFY2(html.contains(QStringLiteral("[image: A tracking figure]")), qPrintable(html));
        QVERIFY(html.contains(QStringLiteral("[image")));      // (the remote one, by Qt's renderer too)
    }

    // A YAML header is shown as GitHub shows it -- a table of its keys -- not as a rule and a
    // heading of raw YAML; a document that only opens with a rule keeps it.
    void testMarkdownPreviewShowsYamlHeaderAsATable()
    {
        const QString html = renderMarkdownPreview(QStringLiteral(
            "---\ntitle: \"Fibre ends: a proposal\"\nsubtitle: 'RD -- 2026'\ntags:\n  - optics\n  - fab\n"
            "---\n\n# Summary\n\nBody text.\n"), true, QString());
        QVERIFY2(html.contains(QStringLiteral("<th align=\"left\">title</th><td>Fibre ends: a proposal</td>")),
                 qPrintable(html));
        QVERIFY(html.contains(QStringLiteral("<th align=\"left\">subtitle</th><td>RD -- 2026</td>")));
        QVERIFY(html.contains(QStringLiteral("<th align=\"left\">tags</th><td>optics, fab</td>")));
        QVERIFY(!html.contains(QStringLiteral("title:")));
        QVERIFY(html.contains(QStringLiteral("Summary")) && html.contains(QStringLiteral("Body text.")));

        const QString rule = renderMarkdownPreview(
            QStringLiteral("---\n\nJust a paragraph after a rule.\n\n---\n"), true, QString());
        QVERIFY(!rule.contains(QStringLiteral("<th")));
        QVERIFY2(rule.contains(QStringLiteral("Just a paragraph after a rule.")), qPrintable(rule));
    }

    // Footnotes as GitHub has them: [^name] a raised number in the order first referred to, the
    // notes numbered at the end; code keeps them as written.
    void testMarkdownPreviewNumbersFootnotes()
    {
        const QString html = renderMarkdownPreview(QStringLiteral(
            "Bend loss[^loss] and stress[^stress], loss again[^loss].\n\n"
            "[^stress]: Cold-bend stress, E a / R.\n"
            "[^loss]: Marcuse's loss,\n    by trident's fibre models.\n\n"
            "```\nliteral [^loss] in code\n```\n\nInline `[^stress]` too.\n"), true, QString());
        if (md2htmlAvailable()) {
            QVERIFY2(html.contains(QStringLiteral(
                         "Bend loss<sup>1</sup> and stress<sup>2</sup>, loss again<sup>1</sup>")),
                     qPrintable(html));
        }
        QVERIFY(!html.contains(QStringLiteral("Bend loss[^loss]")));
        const qsizetype first = html.indexOf(QStringLiteral("Marcuse"));
        const qsizetype second = html.indexOf(QStringLiteral("Cold-bend stress"));
        QVERIFY(first > 0 && second > first);                 // (numbered as first referred to)
        QVERIFY(html.contains(QStringLiteral("by trident")));  // (its indented line kept)
        QVERIFY(html.contains(QStringLiteral("literal [^loss] in code")));
        QVERIFY(html.contains(QStringLiteral("[^stress]")));    // (the inline code span)
        QVERIFY(!html.contains(QStringLiteral("[^loss]:")));
    }

    // GitHub's notes: the quote headed by the note's name in its colour, not "[!WARNING]".
    void testMarkdownPreviewHeadsGithubNotes()
    {
        if (!md2htmlAvailable())
            QSKIP("md2html not found in PATH");
        const QString light = renderMarkdownPreview(
            QStringLiteral("> [!WARNING]\n> Hot surface.\n\n> [!NOTE]\n>\n> A note.\n"), true, QString());
        QVERIFY2(light.contains(QStringLiteral("<span style=\"color:#9a6700\">Warning</span>")), qPrintable(light));
        QVERIFY(light.contains(QStringLiteral("<span style=\"color:#0969da\">Note</span>")));
        QVERIFY(light.contains(QStringLiteral("Hot surface.")) && light.contains(QStringLiteral("A note.")));
        QVERIFY(!light.contains(QStringLiteral("[!")));
        const QString dark = renderMarkdownPreview(QStringLiteral("> [!TIP]\n> Use a jig.\n"), false, QString());
        QVERIFY(dark.contains(QStringLiteral("<span style=\"color:#3fb950\">Tip</span>")));
    }

    void testLoadEditableText()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 1. Full file (> 400 lines) is returned untruncated.
        const QString longFile = dir.filePath(QStringLiteral("long.txt"));
        QStringList manyLines;
        for (int i = 0; i < 450; ++i)
            manyLines << QStringLiteral("line_%1").arg(i);
        {
            QFile f(longFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(manyLines.join(QLatin1Char('\n')).toUtf8());
        }
        PreviewService service;
        const QVariantMap longPreview = service.loadTextPreview(longFile);
        QCOMPARE(longPreview.value(QStringLiteral("truncated")).toBool(), true);
        const QVariantMap longEditable = service.loadEditableText(longFile);
        QCOMPARE(longEditable.value(QStringLiteral("editable")).toBool(), true);
        QCOMPARE(longEditable.value(QStringLiteral("encoding")).toString(), QStringLiteral("utf-8"));
        QCOMPARE(longEditable.value(QStringLiteral("lineEnding")).toString(), QStringLiteral("lf"));
        QVERIFY(longEditable.value(QStringLiteral("text")).toString().contains(QStringLiteral("line_449")));

        // 2. UTF-8 BOM + CRLF detection.
        const QString bomCrlfFile = dir.filePath(QStringLiteral("bom.txt"));
        {
            QFile f(bomCrlfFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray("\xEF\xBB\xBF") + QByteArray("alpha\r\nbeta\r\n"));
        }
        const QVariantMap bomRes = service.loadEditableText(bomCrlfFile);
        QCOMPARE(bomRes.value(QStringLiteral("editable")).toBool(), true);
        QCOMPARE(bomRes.value(QStringLiteral("encoding")).toString(), QStringLiteral("utf-8-bom"));
        QCOMPARE(bomRes.value(QStringLiteral("lineEnding")).toString(), QStringLiteral("crlf"));
        QCOMPARE(bomRes.value(QStringLiteral("text")).toString(), QStringLiteral("alpha\nbeta\n"));

        // 3. UTF-16LE BOM before binary check.
        const QString utf16File = dir.filePath(QStringLiteral("u16.txt"));
        {
            QFile f(utf16File);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QByteArray bytes("\xFF\xFE", 2);
            const char16_t str[] = u"hi\r\n";
            bytes.append(reinterpret_cast<const char *>(str), 4 * sizeof(char16_t));
            f.write(bytes);
        }
        const QVariantMap u16Res = service.loadEditableText(utf16File);
        QCOMPARE(u16Res.value(QStringLiteral("editable")).toBool(), true);
        QCOMPARE(u16Res.value(QStringLiteral("encoding")).toString(), QStringLiteral("utf-16le"));
        QCOMPARE(u16Res.value(QStringLiteral("lineEnding")).toString(), QStringLiteral("crlf"));
        QCOMPARE(u16Res.value(QStringLiteral("text")).toString(), QStringLiteral("hi\n"));

        // 4. Rejections: binary, read-only, oversized, URI, directory.
        const QString binFile = dir.filePath(QStringLiteral("bin.dat"));
        {
            QFile f(binFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16));
        }
        const QVariantMap binRes = service.loadEditableText(binFile);
        QCOMPARE(binRes.value(QStringLiteral("editable")).toBool(), false);
        QCOMPARE(binRes.value(QStringLiteral("isBinary")).toBool(), true);

        const QString roFile = dir.filePath(QStringLiteral("ro.txt"));
        {
            QFile f(roFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("readonly");
        }
        QVERIFY(QFile::setPermissions(roFile, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther));
        const QVariantMap roRes = service.loadEditableText(roFile);
        QCOMPARE(roRes.value(QStringLiteral("editable")).toBool(), false);
        QCOMPARE(roRes.value(QStringLiteral("readOnly")).toBool(), true);

        const QVariantMap bigRes = service.loadEditableText(longFile, 32);
        QCOMPARE(bigRes.value(QStringLiteral("editable")).toBool(), false);
        QCOMPARE(bigRes.value(QStringLiteral("tooLarge")).toBool(), true);

        QCOMPARE(service.loadEditableText(QStringLiteral("trash:///note.txt")).value(QStringLiteral("editable")).toBool(), false);
        QCOMPARE(service.loadEditableText(dir.path()).value(QStringLiteral("editable")).toBool(), false);

        // 5. Async delivery and cancellation.
        QSignalSpy readySpy(&service, &PreviewService::editableTextReady);
        service.requestEditableText(QStringLiteral("req1"), longFile);
        QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 5000);
        QCOMPARE(readySpy.at(0).at(0).toString(), QStringLiteral("req1"));
        QCOMPARE(readySpy.at(0).at(2).toMap().value(QStringLiteral("editable")).toBool(), true);

        readySpy.clear();
        service.requestEditableText(QStringLiteral("reqCancel"), longFile);
        service.cancelEditableText(QStringLiteral("reqCancel"));
        QTest::qWait(200);
        QCOMPARE(readySpy.count(), 0);
    }
};

QTEST_MAIN(TestPreviewService)
#include "tst_previewservice.moc"
