#include "services/previewservice.h"
#include "services/documentformats.h"
#include "services/filesystemtasks.h"
#include "services/archivepassword.h"

#include "services/metadataextractor.h"

#include <QDir>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QColor>
#include <QCryptographicHash>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QMimeDatabase>
#include <QProcess>
#include <QRegularExpression>
#include <QRawFont>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextDocument>
#include <QUrl>

#ifdef Q_OS_LINUX
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
#endif

namespace {

QString encodedUri(const QString &path)
{
    return QUrl(path).toString(QUrl::FullyEncoded);
}

bool runningInFlatpak()
{
    static const bool inSandbox = QFile::exists(QStringLiteral("/.flatpak-info"));
    return inSandbox;
}

// Spawn `gio cat <uri>` for reading trash:// URIs. Inside a Flatpak we
// route through `flatpak-spawn --host` so the host's gio reads from the
// host's real trash (the sandbox's gio sees only an empty per-app trash).
void startGioCommand(QProcess &proc, const QStringList &gioArgs)
{
    if (runningInFlatpak()) {
        QStringList args{QStringLiteral("--host"), QStringLiteral("gio")};
        args.append(gioArgs);
        proc.start(QStringLiteral("flatpak-spawn"), args);
    } else {
        proc.start(QStringLiteral("gio"), gioArgs);
    }
}

void attachDeathSig(QProcess &proc)
{
#ifdef Q_OS_LINUX
    const pid_t parentPid = ::getpid();
    proc.setChildProcessModifier([parentPid] {
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) == 0 && ::getppid() != parentPid)
            ::_exit(1);
    });
#else
    Q_UNUSED(proc);
#endif
}

struct CommandResult {
    bool ok = false;
    bool timedOut = false;
    bool cancelled = false;
    int exitCode = -1;
    QProcess::ExitStatus exitStatus = QProcess::CrashExit;
    QByteArray stdoutData;
    QByteArray stderrData;
};

CommandResult runBoundedCommand(const QString &program, const QStringList &args,
                                const QByteArray &stdinData, qsizetype maxStdoutBytes,
                                int timeoutMs, const std::shared_ptr<std::atomic_bool> &cancelled = {})
{
    CommandResult res;
    if (cancelled && cancelled->load()) {
        res.cancelled = true;
        return res;
    }

    QProcess proc;
    attachDeathSig(proc);
    proc.start(program, args);
    if (!proc.waitForStarted(2000))
        return res;

    if (!stdinData.isEmpty())
        proc.write(stdinData);
    proc.closeWriteChannel();

    QDeadlineTimer deadline(timeoutMs);
    while (proc.state() != QProcess::NotRunning) {
        if (cancelled && cancelled->load()) {
            res.cancelled = true;
            proc.kill();
            proc.waitForFinished(1000);
            return res;
        }
        if (deadline.hasExpired()) {
            res.timedOut = true;
            proc.kill();
            proc.waitForFinished(1000);
            return res;
        }
        const int slice = static_cast<int>(qMin<qint64>(100, qMax<qint64>(1, deadline.remainingTime())));
        if (!proc.waitForReadyRead(slice))
            proc.waitForFinished(10);
        res.stdoutData += proc.readAllStandardOutput();
        if (res.stdoutData.size() > maxStdoutBytes) {
            proc.kill();
            proc.waitForFinished(1000);
            return res;
        }
    }

    res.stdoutData += proc.readAllStandardOutput();
    res.stderrData = proc.readAllStandardError();
    res.exitCode = proc.exitCode();
    res.exitStatus = proc.exitStatus();
    res.ok = (res.stdoutData.size() <= maxStdoutBytes
              && res.exitStatus == QProcess::NormalExit && res.exitCode == 0);
    return res;
}

QMutex &trashPreviewCacheMutex()
{
    static auto *mutex = new QMutex;
    return *mutex;
}

QString mimeTypeForLocalFile(const QString &path)
{
    static auto *mutex = new QMutex;
    static auto *db = new QMimeDatabase;
    QMutexLocker locker(mutex);
    return db->mimeTypeForFile(path).name();
}

QString batExecutable()
{
    static const QString executable = []() {
        const QString bat = QStandardPaths::findExecutable(QStringLiteral("bat"));
        if (!bat.isEmpty())
            return bat;
        return QStandardPaths::findExecutable(QStringLiteral("batcat"));
    }();

    return executable;
}

QColor ansiColor(int code, bool bright)
{
    static const QColor normalColors[] = {
        QColor(QStringLiteral("#1e1e2e")), QColor(QStringLiteral("#f38ba8")),
        QColor(QStringLiteral("#a6e3a1")), QColor(QStringLiteral("#f9e2af")),
        QColor(QStringLiteral("#89b4fa")), QColor(QStringLiteral("#cba6f7")),
        QColor(QStringLiteral("#94e2d5")), QColor(QStringLiteral("#bac2de"))
    };
    static const QColor brightColors[] = {
        QColor(QStringLiteral("#45475a")), QColor(QStringLiteral("#eba0ac")),
        QColor(QStringLiteral("#a6e3a1")), QColor(QStringLiteral("#f9e2af")),
        QColor(QStringLiteral("#89dceb")), QColor(QStringLiteral("#f5c2e7")),
        QColor(QStringLiteral("#94e2d5")), QColor(QStringLiteral("#f5e0dc"))
    };

    if (code < 0 || code > 7)
        return {};
    return bright ? brightColors[code] : normalColors[code];
}

QColor ansi256Color(int index)
{
    if (index < 0)
        return {};
    if (index < 8)
        return ansiColor(index, false);
    if (index < 16)
        return ansiColor(index - 8, true);
    if (index < 232) {
        const int base = index - 16;
        const int r = base / 36;
        const int g = (base / 6) % 6;
        const int b = base % 6;
        auto scale = [](int value) { return value == 0 ? 0 : 55 + value * 40; };
        return QColor(scale(r), scale(g), scale(b));
    }
    if (index < 256) {
        const int gray = 8 + (index - 232) * 10;
        return QColor(gray, gray, gray);
    }
    return {};
}

struct AnsiState {
    bool bold = false;
    bool italic = false;
    bool underline = false;
    QColor fg;
    QColor bg;
};

QString htmlStyle(const AnsiState &state)
{
    QStringList style;
    if (state.fg.isValid())
        style.append(QStringLiteral("color:%1").arg(state.fg.name()));
    if (state.bg.isValid())
        style.append(QStringLiteral("background-color:%1").arg(state.bg.name()));
    if (state.bold)
        style.append(QStringLiteral("font-weight:700"));
    if (state.italic)
        style.append(QStringLiteral("font-style:italic"));
    if (state.underline)
        style.append(QStringLiteral("text-decoration:underline"));
    return style.join(QStringLiteral(";"));
}

void applyAnsiCode(AnsiState &state, const QList<int> &codes)
{
    QList<int> values = codes;
    if (values.isEmpty())
        values.append(0);

    for (int i = 0; i < values.size(); ++i) {
        const int code = values.at(i);
        if (code == 0) {
            state = {};
        } else if (code == 1) {
            state.bold = true;
        } else if (code == 3) {
            state.italic = true;
        } else if (code == 4) {
            state.underline = true;
        } else if (code == 22) {
            state.bold = false;
        } else if (code == 23) {
            state.italic = false;
        } else if (code == 24) {
            state.underline = false;
        } else if (code >= 30 && code <= 37) {
            state.fg = ansiColor(code - 30, false);
        } else if (code >= 90 && code <= 97) {
            state.fg = ansiColor(code - 90, true);
        } else if (code == 39) {
            state.fg = QColor();
        } else if (code >= 40 && code <= 47) {
            state.bg = ansiColor(code - 40, false);
        } else if (code >= 100 && code <= 107) {
            state.bg = ansiColor(code - 100, true);
        } else if (code == 49) {
            state.bg = QColor();
        } else if ((code == 38 || code == 48) && i + 1 < values.size()) {
            QColor color;
            const int mode = values.at(++i);
            if (mode == 5 && i + 1 < values.size()) {
                color = ansi256Color(values.at(++i));
            } else if (mode == 2 && i + 3 < values.size()) {
                color = QColor(values.at(i + 1), values.at(i + 2), values.at(i + 3));
                i += 3;
            }

            if (code == 38)
                state.fg = color;
            else
                state.bg = color;
        }
    }
}

} // namespace

QString PreviewService::ansiToHtml(const QByteArray &ansiText)
{
    QString html = QStringLiteral("<pre style=\"margin:0;font-family:monospace;white-space:pre;\">");
    AnsiState state;
    bool spanOpen = false;

    auto updateSpan = [&]() {
        if (spanOpen) {
            html += QStringLiteral("</span>");
            spanOpen = false;
        }
        const QString style = htmlStyle(state);
        if (!style.isEmpty()) {
            html += QStringLiteral("<span style=\"") + style.toHtmlEscaped() + QStringLiteral("\">");
            spanOpen = true;
        }
    };

    int index = 0;
    while (index < ansiText.size()) {
        if (ansiText.at(index) == '\x1b' && index + 1 < ansiText.size() && ansiText.at(index + 1) == '[') {
            const int seqStart = index + 2;
            int seqEnd = seqStart;
            bool sgrOnly = true;
            while (seqEnd < ansiText.size()) {
                const unsigned char ch = static_cast<unsigned char>(ansiText.at(seqEnd));
                if (ch >= 0x40 && ch <= 0x7E)
                    break;
                if ((ch < '0' || ch > '9') && ch != ';')
                    sgrOnly = false;
                ++seqEnd;
            }

            if (seqEnd < ansiText.size()) {
                const char finalByte = ansiText.at(seqEnd);
                if (finalByte == 'm' && sgrOnly) {
                    const QByteArray params = ansiText.mid(seqStart, seqEnd - seqStart);
                    QList<int> codes;
                    const QList<QByteArray> parts = params.split(';');
                    for (const QByteArray &part : parts) {
                        if (part.isEmpty())
                            codes.append(0);
                        else
                            codes.append(part.toInt());
                    }
                    applyAnsiCode(state, codes);
                    updateSpan();
                }
                index = seqEnd + 1;
                continue;
            }
            // Unterminated CSI sequence: drop ESC and move on.
            index += 2;
            continue;
        }

        int nextEscape = ansiText.indexOf('\x1b', index);
        if (nextEscape < 0)
            nextEscape = ansiText.size();
        if (nextEscape == index) {
            // ESC that is not a CSI colour sequence (e.g. ESC ( B): drop
            // the byte and keep going, otherwise the loop never advances.
            ++index;
            continue;
        }
        QString chunk = QString::fromUtf8(ansiText.mid(index, nextEscape - index));
        chunk.replace(QStringLiteral("\t"), QStringLiteral("    "));
        html += chunk.toHtmlEscaped();
        index = nextEscape;
    }

    if (spanOpen)
        html += QStringLiteral("</span>");
    html += QStringLiteral("</pre>");
    return html;
}

namespace {

// Collects stdout until the process exits or readLimit bytes arrive, then
// kills it. Keeps `gio cat` of a multi-GB file from buffering it all.
QByteArray readBoundedOutput(QProcess &proc, qint64 readLimit, int timeoutMs = 10000,
                             const std::shared_ptr<std::atomic_bool> &cancelled = {})
{
    QByteArray data;
    QDeadlineTimer deadline(timeoutMs);
    while (proc.state() != QProcess::NotRunning) {
        if ((cancelled && cancelled->load()) || deadline.hasExpired()) {
            proc.kill();
            proc.waitForFinished(1000);
            return {};
        }
        const int slice = static_cast<int>(qMin<qint64>(100, qMax<qint64>(1, deadline.remainingTime())));
        if (!proc.waitForReadyRead(slice))
            proc.waitForFinished(10);
        data += proc.readAllStandardOutput();
        if (data.size() >= readLimit) {
            proc.kill();
            proc.waitForFinished(1000);
            break;
        }
    }
    data += proc.readAllStandardOutput();
    return data;
}

// bat highlights `data` (already capped by the caller) rather than the file
// itself: one 300 MB line would otherwise come back as 300 MB of HTML.
QByteArray batPreview(const QString &path, const QByteArray &data, int maxLines, bool lightTheme, QString *error,
                      const std::shared_ptr<std::atomic_bool> &cancelled = {})
{
    if (error)
        error->clear();

    const QString executable = batExecutable();
    if (executable.isEmpty())
        return {};

    QStringList args = {
        QStringLiteral("--color=always"),
        QStringLiteral("--paging=never"),
        QStringLiteral("--style=plain"),
        QStringLiteral("--wrap=never")
    };
    // An explicit palette overrides BAT_THEME and the user's bat config,
    // which otherwise keep a fixed palette after an app theme change.
    args.append(lightTheme ? QStringLiteral("--theme=GitHub") : QStringLiteral("--theme=Monokai Extended"));
    if (maxLines > 0)
        args.append(QStringLiteral("--line-range=:%1").arg(maxLines));
    const QString fileName = QUrl(path).fileName().isEmpty() ? path : QUrl(path).fileName();
    args.append(QStringLiteral("--file-name=%1").arg(fileName));

    const CommandResult res = runBoundedCommand(executable, args, data, 16 * 1024 * 1024, 10000, cancelled);
    if (res.timedOut) {
        if (error)
            *error = QStringLiteral("bat preview timed out");
        return {};
    }
    if (!res.ok) {
        if (error)
            *error = QString::fromUtf8(res.stderrData).trimmed();
        return {};
    }

    return res.stdoutData;
}

// A Markdown document is rendered to HTML rather than run through bat, so the
// preview pane shows a styled document instead of highlighted raw source.
bool isMarkdownPath(const QString &path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("md") || ext == QLatin1String("markdown")
        || ext == QLatin1String("mdown") || ext == QLatin1String("mkd");
}

// CSV/TSV get a table instead of bat: bat colours every field, and laying the
// resulting rich text out took seconds on the GUI thread for a big file.
bool isDelimitedPath(const QString &path)
{
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("csv") || ext == QLatin1String("tsv");
}

// Rows of cells for the table preview, the header first. Quoted fields may
// hold the delimiter, newlines and "" escapes (RFC 4180). The delimiter is
// whichever of , ; tab | the first line uses most, so European
// semicolon-separated exports work too.
// ponytail: sniffs the first line only; quote-aware sniffing if that misfires.
QVariantMap delimitedTable(const QString &text, const QString &path, bool cutMidRow,
                           int maxRows)
{
    QChar delimiter = QLatin1Char('\t');
    if (QFileInfo(path).suffix().toLower() != QLatin1String("tsv")) {
        const QStringView firstLine = QStringView(text).left(text.indexOf(QLatin1Char('\n')));
        qsizetype best = 0;
        delimiter = QLatin1Char(',');
        for (const QChar c : {QLatin1Char(','), QLatin1Char(';'), QLatin1Char('\t'), QLatin1Char('|')}) {
            if (const qsizetype n = firstLine.count(c); n > best) {
                best = n;
                delimiter = c;
            }
        }
    }

    // A cell is shown on one line and elided, so a long one only costs memory.
    constexpr int kMaxCell = 300;
    // The table builds every column of a visible row, so a header of 100k
    // commas would freeze the window.
    constexpr int kMaxColumns = 200;
    constexpr int kMaxWidthChars = 40;
    QVariantList rows;
    QList<int> widths;
    QStringList row;
    QString cell;
    bool quoted = false;
    bool truncated = false;
    const auto endCell = [&]() {
        if (row.size() >= kMaxColumns) {
            cell.clear();
            return;
        }
        cell.replace(QLatin1Char('\n'), QLatin1Char(' '));
        if (cell.size() > kMaxCell)
            cell.truncate(kMaxCell);
        const int column = int(row.size());
        if (column >= widths.size())
            widths.append(3);
        widths[column] = qMax(widths[column], int(qMin<qsizetype>(cell.size(), kMaxWidthChars)));
        row.append(cell);
        cell.clear();
    };
    const auto endRow = [&]() {
        endCell();
        rows.append(row);
        row.clear();
    };

    // Runs of ordinary characters are copied in one slice, not char by char.
    const auto runEnd = [&](qsizetype from, auto stop) {
        while (from < text.size() && !stop(text.at(from)))
            ++from;
        return from;
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (quoted) {
            if (c != QLatin1Char('"')) {
                const qsizetype end = runEnd(i, [](QChar ch) { return ch == QLatin1Char('"'); });
                cell += QStringView(text).sliced(i, end - i);
                i = end - 1;
            } else if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('"')) {
                cell += text.at(++i);
            } else {
                quoted = false;
            }
        } else if (c == QLatin1Char('"') && cell.isEmpty()) {
            quoted = true;
        } else if (c == delimiter) {
            endCell();
        } else if (c == QLatin1Char('\n')) {
            endRow();
            if (rows.size() >= maxRows) {
                truncated = i + 1 < text.size() || cutMidRow;
                break;
            }
        } else if (c != QLatin1Char('\r')) {
            const qsizetype end = runEnd(i, [delimiter](QChar ch) {
                return ch == delimiter || ch == QLatin1Char('\n') || ch == QLatin1Char('\r');
            });
            cell += QStringView(text).sliced(i, end - i);
            i = end - 1;
        }
    }
    // The read stopped inside the last row: drop it rather than show half.
    if (!truncated && (!row.isEmpty() || !cell.isEmpty())) {
        if (cutMidRow)
            truncated = true;
        else
            endRow();
    }

    QVariantList columnWidths;
    for (const int w : std::as_const(widths))
        columnWidths.append(w);
    return {
        {QStringLiteral("rows"), rows},
        {QStringLiteral("columnWidths"), columnWidths},
        {QStringLiteral("truncated"), truncated},
    };
}

// Re-indents JSON token by token instead of parsing it: QJsonDocument would
// sort object keys and reject a file cut off by the preview read, and a big
// minified file is exactly the one that needs this. Stops after maxLines.
QByteArray prettyJson(const QByteArray &json, int maxLines)
{
    // Deep nesting would otherwise cost depth * 2 bytes on every line.
    constexpr int kMaxIndent = 32;
    QByteArray out;
    out.reserve(json.size() + json.size() / 2);
    int depth = 0;
    int lines = 1;
    bool inString = false;
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
    const auto newline = [&]() {
        out += '\n';
        out.append(qMin(depth, kMaxIndent) * 2, ' ');
        ++lines;
    };
    for (qsizetype i = 0; i < json.size() && (maxLines <= 0 || lines <= maxLines); ++i) {
        const char c = json.at(i);
        if (inString) {
            out += c;
            if (c == '\\' && i + 1 < json.size())
                out += json.at(++i);
            else if (c == '"')
                inString = false;
            continue;
        }
        if (isSpace(c))
            continue;
        switch (c) {
        case '"':
            inString = true;
            out += c;
            break;
        case '{':
        case '[': {
            out += c;
            qsizetype next = i + 1;
            while (next < json.size() && isSpace(json.at(next)))
                ++next;
            if (next < json.size() && (json.at(next) == '}' || json.at(next) == ']')) {
                out += json.at(next);   // {} and [] stay on one line
                i = next;
            } else {
                ++depth;
                newline();
            }
            break;
        }
        case '}':
        case ']':
            depth = qMax(depth - 1, 0);
            newline();
            out += c;
            break;
        case ',':
            out += c;
            newline();
            break;
        case ':':
            out += ": ";
            break;
        default:
            out += c;
        }
    }
    return out;
}

bool isJsonPath(const QString &path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("json"), Qt::CaseInsensitive) == 0;
}

// Qt's own Markdown reader (md4c is built into QtGui), for systems without
// md2html: Debian and Ubuntu package md4c's libraries but not its CLI. Only
// the body is kept: the <body> tag pins the document's font and size, which
// the preview sets itself.
QString qtMarkdownToHtml(const QByteArray &markdown)
{
    QTextDocument doc;
    doc.setMarkdown(QString::fromUtf8(markdown), QTextDocument::MarkdownDialectGitHub);
    const QString html = doc.toHtml();
    const qsizetype bodyTag = html.indexOf(QLatin1String("<body"));
    const qsizetype start = bodyTag < 0 ? -1 : html.indexOf(QLatin1Char('>'), bodyTag);
    const qsizetype end = html.lastIndexOf(QLatin1String("</body>"));
    if (start < 0 || end < start)
        return html;
    return html.mid(start + 1, end - start - 1);
}

// Render Markdown to HTML via `md2html` (md4c), or Qt's reader without it.
// md2html reads the data on stdin so the path never has to be quoted, and
// never touches a shell. Returns empty and sets `error` when md2html times
// out or fails.
QByteArray markdownToHtml(const QByteArray &markdown, QString *error)
{
    if (error)
        error->clear();

    // Looked up once, the way batExecutable() does: this runs for every
    // Markdown file the selection lands on.
    static const QString executable =
        QStandardPaths::findExecutable(QStringLiteral("md2html"));
    QString html;
    if (executable.isEmpty()) {
        html = qtMarkdownToHtml(markdown);
    } else {
        QProcess proc;
        // GFM (--github) enables GitHub-flavoured tables plus strikethrough,
        // autolinks and task lists. Qt's rich-text engine renders all of them
        // (minus the checkbox glyphs on task list items).
        proc.start(executable, {QStringLiteral("--github")});
        if (!proc.waitForStarted(2000)) {
            if (error)
                *error = proc.errorString();
            return {};
        }
        proc.write(markdown);
        proc.closeWriteChannel();
        if (!proc.waitForFinished(5000)) {
            proc.kill();
            if (error)
                *error = QStringLiteral("md2html preview timed out");
            return {};
        }
        if (proc.exitCode() != 0) {
            if (error)
                *error = QString::fromUtf8(proc.readAllStandardError()).trimmed();
            return {};
        }

        html = QString::fromUtf8(proc.readAllStandardOutput());
    }
    // Qt's rich-text engine only draws an HTML <table> as a bordered grid when
    // the tag carries a border attribute; otherwise it flattens the cells into
    // run-on text. md2html emits a bare <table>, so inject the attributes here
    // to get real column layout and gridlines in the preview.
    html.replace(QStringLiteral("<table>"),
                 QStringLiteral("<table border=\"1\" cellpadding=\"4\" cellspacing=\"0\">"));

    // Qt resolves <img> through QQuickPixmap, which fetches http(s) URLs. A
    // Markdown file from a download, an archive or a shared folder could
    // therefore tell whoever wrote it that the file had been opened, and hand
    // over the reader's IP, from nothing more than selecting it in the file
    // list. Remote images are dropped before the HTML ever reaches the view;
    // local ones stay, since drawing them costs no request. Covers Markdown's
    // own image syntax and the raw <img> tags md4c passes straight through.
    static const QRegularExpression remoteImage(
        QStringLiteral("<img\\b[^>]*\\bsrc\\s*=\\s*[\"']?\\s*(?:[a-z][a-z0-9+.-]*:)?//[^>]*>"),
        QRegularExpression::CaseInsensitiveOption);
    html.remove(remoteImage);
    return html.toUtf8();
}

}

PreviewService::PreviewService(QObject *parent)
    : QObject(parent)
{
}

void PreviewService::setMetadataExtractor(MetadataExtractor *extractor)
{
    m_extractMetadata = extractor != nullptr;
}

void PreviewService::cancelPreview(const QString &requester)
{
    const PendingPreview pending = m_requests.take(requester);
    if (pending.cancelled)
        pending.cancelled->store(true);
    delete pending.watcher;
}

void PreviewService::requestPreview(const QString &requester, const QString &path,
                                    const QString &kind, const QString &password, bool lightTheme)
{
    cancelPreview(requester);
    if (path.isEmpty()) {
        emit previewReady(requester, path, QVariantMap());
        return;
    }

    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto *watcher = watchFilesystemTask(this, MountTable().forPath(path),
        [path, kind, password, lightTheme, extractMetadata = m_extractMetadata, cancelled]() {
            // These helpers read only their arguments. Give the job its own
            // objects so closing a window never joins a blocked preview.
            const PreviewService worker;
            QVariantMap data = worker.buildPreview(path, kind, password, lightTheme, extractMetadata, cancelled);
            if (!cancelled->load() && extractMetadata && !data.contains(QStringLiteral("metadata")))
                data["metadata"] = MetadataExtractor().extract(path);
            return data;
        }, [this, requester, path, cancelled](QVariantMap data) {
            m_requests.remove(requester);
            if (cancelled->load())
                return;
            if (data.contains(QStringLiteral("fontBytes")))
                data["font"] = registerFontPreview(path, data.take(QStringLiteral("fontBytes")).toByteArray());
            emit previewReady(requester, path, data);
        });
    m_requests.insert(requester, {watcher, std::move(cancelled)});
}

QVariantMap PreviewService::buildPreview(const QString &path, const QString &kind,
                                         const QString &password, bool lightTheme,
                                         bool extractMetadata,
                                         const std::shared_ptr<std::atomic_bool> &cancelled) const
{
    QVariantMap data;
    if (cancelled && cancelled->load())
        return data;

    if (kind == QLatin1String("text"))
        data["text"] = loadTextPreview(path, 131072, 400, lightTheme);
    else if (kind == QLatin1String("pdf")) {
        QVariantMap docMeta;
        HyprFmDocuments::DocumentBackend backend = HyprFmDocuments::documentBackendForPath(path);
        if (backend == HyprFmDocuments::DocumentBackend::None && !isTrashUri(path) && QFileInfo(path).isFile())
            backend = HyprFmDocuments::documentBackendForPath(path, mimeTypeForLocalFile(path));
        const bool wantInlineMeta = extractMetadata && HyprFmDocuments::isEbookBackend(backend);
        data["pdf"] = loadDocumentPreview(path, wantInlineMeta ? &docMeta : nullptr, cancelled);
        if (wantInlineMeta)
            data["metadata"] = docMeta;
    } else if (kind == QLatin1String("archive"))
        data["archive"] = loadArchivePreview(path, 200, password);
    else if (kind == QLatin1String("directory"))
        data["directory"] = loadDirectoryPreview(path);
    else if (kind == QLatin1String("font")) {
        bool truncated = false;
        QString error;
        const QByteArray bytes = readPathBytes(path, 32 * 1024 * 1024, &truncated, &error, cancelled);
        data["fontBytes"] = truncated || !error.isEmpty() ? QByteArray() : bytes;
    }

    return data;
}

bool PreviewService::pdfPreviewAvailable() const
{
    return !QStandardPaths::findExecutable(QStringLiteral("pdftoppm")).isEmpty()
        && !QStandardPaths::findExecutable(QStringLiteral("pdfinfo")).isEmpty();
}

bool PreviewService::ebookPreviewAvailable() const
{
    return !QStandardPaths::findExecutable(QStringLiteral("mutool")).isEmpty();
}

bool PreviewService::djvuPreviewAvailable() const
{
    return !QStandardPaths::findExecutable(QStringLiteral("ddjvu")).isEmpty()
        && !QStandardPaths::findExecutable(QStringLiteral("djvused")).isEmpty();
}

bool PreviewService::isEbookPath(const QString &path, const QString &mimeType) const
{
    return HyprFmDocuments::isEbookBackend(
        HyprFmDocuments::documentBackendForPath(path, mimeType));
}

bool PreviewService::isDocumentPreviewAvailable(const QString &path, const QString &mimeType) const
{
    switch (HyprFmDocuments::documentBackendForPath(path, mimeType)) {
    case HyprFmDocuments::DocumentBackend::MuPdf:
        return ebookPreviewAvailable();
    case HyprFmDocuments::DocumentBackend::DjVu:
        return djvuPreviewAvailable();
    case HyprFmDocuments::DocumentBackend::Pdf:
    case HyprFmDocuments::DocumentBackend::None:
        return pdfPreviewAvailable();
    }
    return false;
}

QString PreviewService::documentKindLabel(const QString &path, const QString &mimeType) const
{
    return HyprFmDocuments::documentKindLabel(path, mimeType);
}

void PreviewService::refreshSupport()
{
    emit supportChanged();
}

QVariantMap PreviewService::loadTextPreview(const QString &path, int maxBytes, int maxLines, bool lightTheme) const
{
    QVariantMap result;
    bool truncated = false;
    QString error;
    QByteArray data = readPathBytes(path, maxBytes, &truncated, &error);

    if (!error.isEmpty()) {
        result["content"] = QString();
        result["html"] = QString();
        result["truncated"] = false;
        result["isBinary"] = false;
        result["usesBat"] = false;
        result["error"] = error;
        return result;
    }

    const bool binary = looksBinary(data);
    if (!binary && isJsonPath(path))
        data = prettyJson(data, maxLines);
    QString text;
    if (!binary)
        text = decodeText(data);

    if (!binary && isDelimitedPath(path)) {
        const QVariantMap table = delimitedTable(text, path, truncated, 1000);
        result["content"] = QString();
        result["html"] = QString();
        result["truncated"] = table.value(QStringLiteral("truncated"));
        result["isBinary"] = false;
        result["usesBat"] = false;
        result["error"] = QString();
        result["table"] = table;
        return result;
    }

    QStringList lines = text.split('\n');
    if (maxLines > 0 && lines.size() > maxLines) {
        lines = lines.mid(0, maxLines);
        truncated = true;
    }

    const QString plainText = lines.join('\n');
    result["content"] = plainText;
    result["html"] = QString();
    result["truncated"] = truncated;
    result["isBinary"] = binary;
    result["usesBat"] = false;
    result["error"] = QString();
    result["lineCount"] = lines.size();

    if (!binary && isMarkdownPath(path)) {
        // Rendered Markdown document (md2html), not bat highlighting. Renders
        // the text the cap already trimmed, so a long document costs the same
        // as it does through bat.
        QString mdError;
        const QByteArray html = markdownToHtml(plainText.toUtf8(), &mdError);
        if (!html.isEmpty()) {
            result["html"] = QString::fromUtf8(html);
            result["usesBat"] = true;   // QML routes this into its RichText branch
            result["markdown"] = true;  // lets QML choose wrap/font for a document
            return result;
        }
        // md2html missing/failed: fall through to bat so the user still sees
        // the raw source, highlighted, rather than a blank pane.
    }

    if (!binary) {
        QString batError;
        const QByteArray coloredOutput = batPreview(path, data, maxLines, lightTheme, &batError);
        if (!coloredOutput.isEmpty()) {
            result["html"] = ansiToHtml(coloredOutput);
            result["usesBat"] = true;
        }
    }

    return result;
}

QVariantMap PreviewService::loadDirectoryPreview(const QString &path, int maxEntries) const
{
    QVariantMap result;
    bool truncated = false;
    QString error;
    const QStringList entries = listDirectoryEntries(path, maxEntries, &truncated, &error);

    result["entries"] = entries;
    result["truncated"] = truncated;
    result["error"] = error;
    result["count"] = entries.size();
    return result;
}

QVariantMap PreviewService::loadArchivePreview(const QString &path, int maxEntries,
                                               const QString &password) const
{
    QVariantMap result;
    result["entries"] = QStringList();
    result["truncated"] = false;
    result["error"] = QString();
    result["count"] = 0;

    // Determine list command based on archive type
    // Reuse the same detection as fileoperations
    const QString lower = path.toLower();
    QString program;
    QStringList args;

    if (lower.endsWith(".zip")) {
        program = "unzip";
        args = {"-Z1", path};
    } else if (lower.endsWith(".tar.zst") || lower.endsWith(".tzst")) {
        program = "tar";
        args = {"--zstd", "-tf", path};
    } else if (lower.endsWith(".tar.gz") || lower.endsWith(".tgz")) {
        program = "tar";
        args = {"-tzf", path};
    } else if (lower.endsWith(".tar.xz") || lower.endsWith(".txz")) {
        program = "tar";
        args = {"-tJf", path};
    } else if (lower.endsWith(".tar.bz2") || lower.endsWith(".tbz2")) {
        program = "tar";
        args = {"-tjf", path};
    } else if (lower.endsWith(".tar")) {
        program = "tar";
        args = {"-tf", path};
} else if (lower.endsWith(".7z") || lower.endsWith(".rar")) {
        // Always pass -p so 7z never waits for interactive input: an archive
        // without a password ignores it, an encrypted one fails immediately.
        program = "7z";
        args = {"l", "-slt", "-p" + effectiveArchivePassword(password), path};
    } else {
        result["error"] = "Unsupported archive format";
        return result;
    }

    if (!QFileInfo(path).isFile()) {
        result["error"] = "Not a regular file";
        return result;
    }

    const CommandResult res = runBoundedCommand(program, args, {}, 8 * 1024 * 1024, 10000);
    if (res.timedOut || (res.exitStatus != QProcess::NormalExit)) {
        result["error"] = "Could not list archive contents";
        return result;
    }

    if (res.exitCode != 0) {
        const QString errorText = QString::fromUtf8(res.stderrData);
        if (errorText.contains(QLatin1String("password"), Qt::CaseInsensitive)
            || errorText.contains(QLatin1String("passphrase"), Qt::CaseInsensitive)
            || errorText.contains(QLatin1String("encrypted"), Qt::CaseInsensitive)) {
            result["requiresPassword"] = true;
            result["error"] = "This archive is password-protected.";
        } else {
            result["error"] = "Could not list archive contents";
        }
        return result;
    }

    const QString output = QString::fromUtf8(res.stdoutData);
    QStringList entries;
    bool truncated = false;

    if (program == "7z") {
        // 7z -slt output: "Path = filename" lines
        static const QRegularExpression pathRe(R"(^Path = (.+)$)", QRegularExpression::MultilineOption);
        auto it = pathRe.globalMatch(output);
        while (it.hasNext()) {
            const QString entry = it.next().captured(1).trimmed();
            if (entry.isEmpty() || entry == path)
                continue;
            if (entries.size() >= maxEntries) { truncated = true; break; }
            entries.append(entry);
        }
    } else {
        const QStringList lines = output.split('\n', Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            const QString trimmed = line.trimmed();
            if (trimmed.isEmpty())
                continue;
            if (entries.size() >= maxEntries) { truncated = true; break; }
            entries.append(trimmed);
        }
    }

    result["entries"] = entries;
    result["truncated"] = truncated;
    result["count"] = entries.size();
    return result;
}

QString PreviewService::localPreviewPath(const QString &path) const
{
    if (path.isEmpty())
        return {};

    if (!isTrashUri(path))
        return QFileInfo(path).isFile() ? path : QString();

    // ponytail: 64 MB hard cap; larger trashed files simply get no preview.
    constexpr qint64 kMaxPreviewCopyBytes = 64 * 1024 * 1024;
    QProcess proc;
    attachDeathSig(proc);
    startGioCommand(proc, {QStringLiteral("cat"), encodedUri(path)});
    if (!proc.waitForStarted(2000))
        return {};
    const QByteArray data = readBoundedOutput(proc, kMaxPreviewCopyBytes + 1);
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0
            || data.size() > kMaxPreviewCopyBytes)
        return {};

    QMutexLocker locker(&trashPreviewCacheMutex());
    const QString cacheRoot = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/hyprfm/preview-cache");
    QDir().mkpath(cacheRoot);
    QFile::setPermissions(cacheRoot, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    const QString suffix = HyprFmDocuments::documentSuffixForPath(path);
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex());
    const QString fileName = suffix.isEmpty() ? hash : hash + QLatin1Char('.') + suffix;
    const QString cachedPath = QDir(cacheRoot).filePath(fileName);

    QSaveFile cacheFile(cachedPath);
    if (!cacheFile.open(QIODevice::WriteOnly))
        return {};
    if (cacheFile.write(data) != data.size() || !cacheFile.commit())
        return {};

    // Keep only the current trashed preview file on disk so plaintext trashed
    // files don't accumulate, while still using unlink rather than wiping the
    // directory itself (safe if a concurrent reader already holds an open fd).
    const QStringList existing = QDir(cacheRoot).entryList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QString &entry : existing) {
        if (entry != fileName)
            QFile::remove(QDir(cacheRoot).filePath(entry));
    }

    return cachedPath;
}

QVariantMap PreviewService::registerFontPreview(const QString &path, const QByteArray &bytes)
{
    QVariantMap result;
    result["family"] = QString();
    result["styleName"] = QString();
    result["weight"] = static_cast<int>(QFont::Normal);
    result["italic"] = false;
    result["valid"] = false;
    result["error"] = QString();

    if (bytes.isEmpty()) {
        result["error"] = QStringLiteral("Unable to read font file");
        return result;
    }

    // Short-circuit when the same path is already loaded so repeated reads
    // (e.g. preview refresh on selection change) don't thrash the database.
    const bool alreadyLoaded = m_activeFontPreviewId >= 0 && m_activeFontPreviewPath == path;

    if (!alreadyLoaded) {
        if (m_activeFontPreviewId >= 0) {
            QFontDatabase::removeApplicationFont(m_activeFontPreviewId);
            m_activeFontPreviewId = -1;
            m_activeFontPreviewPath.clear();
        }

        const int id = QFontDatabase::addApplicationFontFromData(bytes);
        if (id < 0) {
            result["error"] = QStringLiteral("Unable to load font file");
            return result;
        }
        m_activeFontPreviewId = id;
        m_activeFontPreviewPath = path;
    }

    const QStringList families = QFontDatabase::applicationFontFamilies(m_activeFontPreviewId);
    if (families.isEmpty()) {
        result["error"] = QStringLiteral("Font contains no usable families");
        return result;
    }

    const QString family = families.first();

    // Pull exact face metadata straight from the file so variants of the
    // same family (e.g. MapleMono-Bold vs MapleMono-Italic) don't alias.
    QRawFont raw(bytes, 16.0);
    QString styleName = raw.isValid() ? raw.styleName() : QString();
    int weight = raw.isValid() ? raw.weight() : static_cast<int>(QFont::Normal);
    const bool italic = raw.isValid() ? (raw.style() != QFont::StyleNormal) : false;

    if (styleName.isEmpty()) {
        const QStringList styles = QFontDatabase::styles(family);
        if (!styles.isEmpty())
            styleName = styles.first();
    }

    result["family"] = family;
    result["styleName"] = styleName;
    result["weight"] = weight;
    result["italic"] = italic;
    result["valid"] = true;
    return result;
}

QVariantMap PreviewService::loadDocumentPreview(const QString &path, QVariantMap *metaOut,
                                                const std::shared_ptr<std::atomic_bool> &cancelled) const
{
    QVariantMap result;
    result["localPath"] = QString();
    result["pageCount"] = 0;
    result["error"] = QString();

    const QString localPath = localPreviewPath(path);
    const QString probePath = localPath.isEmpty() ? path : localPath;
    HyprFmDocuments::DocumentBackend backend = HyprFmDocuments::documentBackendForPath(probePath);
    if (backend == HyprFmDocuments::DocumentBackend::None)
        backend = HyprFmDocuments::documentBackendForPath(path);
    if (backend == HyprFmDocuments::DocumentBackend::None && !localPath.isEmpty() && QFileInfo(localPath).isFile())
        backend = HyprFmDocuments::documentBackendForPath(localPath, mimeTypeForLocalFile(localPath));
    if (backend == HyprFmDocuments::DocumentBackend::None)
        backend = HyprFmDocuments::DocumentBackend::Pdf;

    if (localPath.isEmpty()) {
        result["error"] = backend == HyprFmDocuments::DocumentBackend::Pdf
            ? QStringLiteral("Unable to prepare PDF preview")
            : QStringLiteral("Unable to prepare document preview");
        return result;
    }

    if (backend == HyprFmDocuments::DocumentBackend::MuPdf) {
        if (!ebookPreviewAvailable()) {
            result["error"] = QStringLiteral("Install mupdf (mutool) for e-book preview");
            return result;
        }
        if (!HyprFmDocuments::looksLikeDocument(localPath, backend)) {
            result["error"] = QStringLiteral("Unable to open e-book document");
            return result;
        }
        const QString scriptPath = HyprFmDocuments::ensureMutoolInfoScript();
        if (scriptPath.isEmpty()) {
            result["error"] = QStringLiteral("Unable to prepare e-book inspector");
            return result;
        }
        const CommandResult res = runBoundedCommand(QStringLiteral("mutool"),
                                                    {QStringLiteral("run"), scriptPath, localPath},
                                                    {}, 4 * 1024 * 1024, 10000, cancelled);
        if (!res.ok) {
            const QString err = QString::fromUtf8(res.stderrData);
            if (err.contains(QLatin1String("drm"), Qt::CaseInsensitive)
                || err.contains(QLatin1String("encrypt"), Qt::CaseInsensitive)
                || err.contains(QLatin1String("password"), Qt::CaseInsensitive)) {
                result["error"] = QStringLiteral("This e-book is DRM-protected and cannot be previewed");
            } else {
                result["error"] = QStringLiteral("Unable to open e-book document");
            }
            return result;
        }
        int pageCount = 0;
        const QVariantMap meta = HyprFmDocuments::parseMutoolInfoOutput(
            QString::fromUtf8(res.stdoutData), &pageCount);
        if (pageCount <= 0) {
            result["error"] = QStringLiteral("Unable to read e-book page count");
            return result;
        }
        if (metaOut)
            *metaOut = meta;
        result["localPath"] = localPath;
        result["pageCount"] = pageCount;
        return result;
    }

    if (backend == HyprFmDocuments::DocumentBackend::DjVu) {
        if (!djvuPreviewAvailable()) {
            result["error"] = QStringLiteral("Install djvulibre for DjVu preview");
            return result;
        }
        if (!HyprFmDocuments::looksLikeDocument(localPath, backend)) {
            result["error"] = QStringLiteral("Unable to open DjVu document");
            return result;
        }
        const CommandResult res = runBoundedCommand(QStringLiteral("djvused"),
                                                    {QStringLiteral("-e"), QStringLiteral("n"), localPath},
                                                    {}, 1024 * 1024, 5000, cancelled);
        if (!res.ok) {
            result["error"] = QStringLiteral("Unable to open DjVu document");
            return result;
        }
        bool ok = false;
        const int pageCount = QString::fromUtf8(res.stdoutData).trimmed().toInt(&ok);
        if (!ok || pageCount <= 0) {
            result["error"] = QStringLiteral("Unable to read DjVu page count");
            return result;
        }
        if (metaOut) {
            const CommandResult metaRes = runBoundedCommand(
                QStringLiteral("djvused"),
                {QStringLiteral("-u"), QStringLiteral("-e"), QStringLiteral("print-meta"), localPath},
                {}, 1024 * 1024, 5000, cancelled);
            const QString metaText = metaRes.ok ? QString::fromUtf8(metaRes.stdoutData) : QString();
            *metaOut = HyprFmDocuments::parseDjvuMetadataOutput(metaText, pageCount);
        }
        result["localPath"] = localPath;
        result["pageCount"] = pageCount;
        return result;
    }

    if (!pdfPreviewAvailable()) {
        result["error"] = QStringLiteral("Install poppler-utils for PDF preview");
        return result;
    }

    const CommandResult res = runBoundedCommand(QStringLiteral("pdfinfo"), {localPath}, {}, 1024 * 1024, 5000, cancelled);
    if (!res.ok) {
        result["error"] = QStringLiteral("Unable to open PDF document");
        return result;
    }

    const QString out = QString::fromUtf8(res.stdoutData);
    static const auto *pagesRe = new QRegularExpression(QStringLiteral(R"(^Pages:\s*(\d+))"),
                                                       QRegularExpression::MultilineOption);
    const auto m = pagesRe->match(out);
    if (!m.hasMatch()) {
        result["error"] = QStringLiteral("Unable to read PDF page count");
        return result;
    }

    result["localPath"] = localPath;
    result["pageCount"] = m.captured(1).toInt();
    return result;
}

QVariantMap PreviewService::loadPdfPreview(const QString &path) const
{
    return loadDocumentPreview(path, nullptr);
}

QByteArray PreviewService::readPathBytes(const QString &path, qint64 maxBytes, bool *truncated,
                                         QString *error,
                                         const std::shared_ptr<std::atomic_bool> &cancelled) const
{
    if (truncated)
        *truncated = false;
    if (error)
        error->clear();

    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("No file selected");
        return {};
    }

    const qint64 readLimit = qMax<qint64>(1, maxBytes) + 1;

    if (isTrashUri(path)) {
        QProcess proc;
        attachDeathSig(proc);
        startGioCommand(proc, {QStringLiteral("cat"), encodedUri(path)});
        if (!proc.waitForStarted(2000)) {
            if (error)
                *error = QStringLiteral("Failed to start preview reader");
            return {};
        }

        QByteArray data = readBoundedOutput(proc, readLimit, 10000, cancelled);

        if ((proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) && data.isEmpty()) {
            if (error)
                *error = QStringLiteral("Failed to read preview data");
            return {};
        }

        if (data.size() > maxBytes) {
            if (truncated)
                *truncated = true;
            data.truncate(maxBytes);
        }
        return data;
    }

    // FIFOs, devices and sockets block open()/read() indefinitely.
    if (!QFileInfo(path).isFile()) {
        if (error)
            *error = QStringLiteral("Not a regular file");
        return {};
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return {};
    }

    QByteArray data = file.read(readLimit);
    if (data.size() > maxBytes) {
        if (truncated)
            *truncated = true;
        data.truncate(maxBytes);
    }
    return data;
}

QStringList PreviewService::listDirectoryEntries(const QString &path, int maxEntries, bool *truncated,
                                                QString *error,
                                                const std::shared_ptr<std::atomic_bool> &cancelled) const
{
    if (truncated)
        *truncated = false;
    if (error)
        error->clear();

    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("No folder selected");
        return {};
    }

    if (isTrashUri(path)) {
        const QString program = runningInFlatpak() ? QStringLiteral("flatpak-spawn") : QStringLiteral("gio");
        const QStringList args = runningInFlatpak()
            ? QStringList{QStringLiteral("--host"), QStringLiteral("gio"), QStringLiteral("list"), QStringLiteral("-h"), encodedUri(path)}
            : QStringList{QStringLiteral("list"), QStringLiteral("-h"), encodedUri(path)};
        const CommandResult res = runBoundedCommand(program, args, {}, 4 * 1024 * 1024, 5000, cancelled);
        if (!res.ok) {
            if (error)
                *error = QString::fromUtf8(res.stderrData).trimmed();
            return {};
        }

        const QStringList allEntries = QString::fromUtf8(res.stdoutData).split('\n', Qt::SkipEmptyParts);
        if (truncated)
            *truncated = maxEntries > 0 && allEntries.size() > maxEntries;
        return maxEntries > 0 ? allEntries.mid(0, maxEntries) : allEntries;
    }

    QDir dir(path);
    if (!dir.exists()) {
        if (error)
            *error = QStringLiteral("Folder does not exist");
        return {};
    }

    const QFileInfoList allEntries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                                                       QDir::DirsFirst | QDir::IgnoreCase | QDir::Name);
    QStringList names;
    const int count = maxEntries > 0 ? qMin(maxEntries, allEntries.size()) : allEntries.size();
    for (int i = 0; i < count; ++i) {
        const QFileInfo &info = allEntries.at(i);
        names.append(info.isDir() ? info.fileName() + "/" : info.fileName());
    }

    if (truncated)
        *truncated = maxEntries > 0 && allEntries.size() > maxEntries;
    return names;
}

bool PreviewService::isTrashUri(const QString &path)
{
    return QUrl(path).scheme() == QStringLiteral("trash");
}

bool PreviewService::looksBinary(const QByteArray &data)
{
    if (data.contains('\0'))
        return true;

    const int sampleSize = qMin(data.size(), 4096);
    if (sampleSize <= 0)
        return false;

    int suspicious = 0;
    for (int i = 0; i < sampleSize; ++i) {
        const unsigned char ch = static_cast<unsigned char>(data.at(i));
        const bool isWhitespace = ch == '\n' || ch == '\r' || ch == '\t' || ch == '\f';
        if (!isWhitespace && ch < 0x20)
            ++suspicious;
    }

    return suspicious * 10 > sampleSize;
}

QString PreviewService::decodeText(const QByteArray &data)
{
    const QString utf8 = QString::fromUtf8(data);
    if (!utf8.contains(QChar::ReplacementCharacter))
        return utf8;
    return QString::fromLocal8Bit(data);
}
