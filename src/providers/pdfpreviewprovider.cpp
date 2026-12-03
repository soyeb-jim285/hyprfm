#include "providers/pdfpreviewprovider.h"
#include "services/documentformats.h"
#include "services/filesystemtasks.h"

#include <QBuffer>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QCache>
#include <QHash>
#include <QMimeDatabase>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QQuickTextureFactory>
#include <QRegularExpression>
#include <QRunnable>
#include <QCryptographicHash>
#include <QDir>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <mutex>
#include <QStandardPaths>
#include <QThreadPool>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

#ifdef Q_OS_LINUX
#include <signal.h>
#include <sys/prctl.h>
#include <unistd.h>
#endif

namespace {

struct PdfRequest {
    QString path;
    int page = 0;
};

PdfRequest parseRequest(const QString &id)
{
    PdfRequest request;
    const int queryIndex = id.indexOf('?');
    const QString encodedPath = queryIndex >= 0 ? id.left(queryIndex) : id;
    request.path = QUrl::fromPercentEncoding(encodedPath.toUtf8());

    if (queryIndex >= 0) {
        QUrlQuery query;
        query.setQuery(id.mid(queryIndex + 1));
        request.page = query.queryItemValue("page").toInt();
    }

    return request;
}

QByteArray runPdfCommand(const QString &executable, const QStringList &arguments,
                         int timeout, const std::atomic_bool &cancelled)
{
    if (cancelled.load())
        return {};

    QProcess proc;
#ifdef Q_OS_LINUX
    const pid_t parentPid = ::getpid();
    proc.setChildProcessModifier([parentPid] {
        // Also stop a renderer if HyprFM exits before its worker can cancel it.
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) == 0 && ::getppid() != parentPid)
            ::_exit(1);
    });
#endif
    proc.start(executable, arguments);
    if (!proc.waitForStarted(2000))
        return {};

    constexpr qsizetype kMaxStdoutBytes = 32 * 1024 * 1024;
    QByteArray output;
    QDeadlineTimer deadline(timeout);
    while (proc.state() != QProcess::NotRunning && !cancelled.load() && !deadline.hasExpired()) {
        if (!proc.waitForReadyRead(static_cast<int>(qMin<qint64>(100, qMax<qint64>(1, deadline.remainingTime())))))
            proc.waitForFinished(10);
        output += proc.readAllStandardOutput();
        if (output.size() > kMaxStdoutBytes) {
            proc.kill();
            proc.waitForFinished(1000);
            return {};
        }
    }

    if (proc.state() != QProcess::NotRunning) {
        proc.kill();
        proc.waitForFinished(1000);
        return {};
    }
    output += proc.readAllStandardOutput();
    if (output.size() > kMaxStdoutBytes || cancelled.load()
        || proc.error() == QProcess::FailedToStart
        || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        return {};
    }
    return output;
}

// pdfinfo prints "Page size:   595.28 x 841.89 pts (A4)" on one line.
// Measured ~17 ms, and it used to run on every single page change even
// though the answer is a property of the document, not the page.
QSizeF pageSizeUncached(const QString &path, const std::atomic_bool &cancelled)
{
    const auto output = runPdfCommand(QStringLiteral("pdfinfo"), {path}, 5000, cancelled);
    if (output.isEmpty())
        return {};

    const QRegularExpression re(
        QStringLiteral(R"(Page size:\s*([0-9.]+)\s*x\s*([0-9.]+)\s*pts)"));
    const auto m = re.match(QString::fromUtf8(output));
    if (!m.hasMatch())
        return {};
    return QSizeF(m.captured(1).toDouble(), m.captured(2).toDouble());
}

// ponytail: unbounded map, but it holds one QSizeF per PDF previewed this
// session. Add an LRU cap if someone ever previews thousands of documents.
// Same answer as pdfinfo, without the ~17 ms process: it is a property of the
// document, so it survives on disk beside the rendered pages. The rendered
// page's cache key contains the dpi, which is derived from this size, so this
// lookup has to happen before the page cache can be consulted at all - which
// is why a warm page cache alone still cost a pdfinfo run per process.
QSizeF pageSizeFromDisk(const QString &key);
void pageSizeToDisk(const QString &key, const QSizeF &size);

QSizeF pageSizePoints(const QString &path, const std::atomic_bool &cancelled)
{
    const QString key = path + QLatin1Char('\0')
        + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch());

    static auto *mutex = new QMutex;
    static auto *cache = new QHash<QString, QSizeF>;

    {
        QMutexLocker locker(mutex);
        const auto it = cache->constFind(key);
        if (it != cache->constEnd())
            return *it;
    }

    QSizeF size = pageSizeFromDisk(key);
    if (!size.isValid()) {
        size = pageSizeUncached(path, cancelled);
        if (size.isValid())
            pageSizeToDisk(key, size);
    }

    if (!cancelled.load()) {
        QMutexLocker locker(mutex);
        cache->insert(key, size);
    }
    return size;
}

int dpiForRequest(const QSizeF &pageSizePts, const QSize &requestedSize)
{
    if (!pageSizePts.isValid() || pageSizePts.isEmpty()
        || !std::isfinite(pageSizePts.width()) || !std::isfinite(pageSizePts.height())) {
        return 120;
    }

    double scale = 1.0;
    if (requestedSize.width() > 0 && requestedSize.height() > 0) {
        const double xScale = requestedSize.width() / pageSizePts.width();
        const double yScale = requestedSize.height() / pageSizePts.height();
        scale = std::min(xScale, yScale);
    } else if (requestedSize.width() > 0) {
        scale = requestedSize.width() / pageSizePts.width();
    } else if (requestedSize.height() > 0) {
        scale = requestedSize.height() / pageSizePts.height();
    }

    if (!std::isfinite(scale))
        return 120;

    // Never exceed 4096 px on the longest side and keep DPI in [15, 600].
    const double maxDimPts = std::max(pageSizePts.width(), pageSizePts.height());
    const double maxDpiForPixels = maxDimPts > 0.0 ? (4096.0 * 72.0 / maxDimPts) : 600.0;
    const double rawDpi = 72.0 * std::max(0.2, scale);
    const double cappedDpi = std::min(rawDpi, std::max(15.0, maxDpiForPixels));
    return qBound(15, static_cast<int>(cappedDpi + 0.5), 600);
}


// Rendered-page cache.
//
// QML asks for the same page more than once: an Image's sourceSize is part
// of Qt's own pixmap-cache key, and it changes as the item lays out, so the
// first paint routinely renders a page twice. The prefetch of the adjacent
// pages doubles that again. Keying on the quantised dpi we actually pass to
// pdftoppm collapses all of it to a single render.
//
// ponytail: cost is the decoded image size, capped at 64 MB -- roughly 20
// A4 pages at 150 dpi, comfortably more than the prefetch window needs.
QString renderKey(const QString &path, int page, int dpi)
{
    return path + QLatin1Char('\0')
        + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch())
        + QLatin1Char('\0') + QString::number(page)
        + QLatin1Char('@') + QString::number(dpi);
}

QMutex &renderCacheMutex()
{
    static auto *mutex = new QMutex;
    return *mutex;
}

QCache<QString, QImage> &renderCache()
{
    static auto *cache = new QCache<QString, QImage>(64 * 1024 * 1024);
    return *cache;
}

// Pages that could not be rendered: a file that is not really a PDF, or one
// poppler refuses. Otherwise, scrolling back would run pdftoppm again.
QSet<QString> &failedRenders()
{
    static auto *failed = new QSet<QString>;
    return *failed;
}

// The in-memory cache dies with the process and is capped at 64 MB, so a
// folder of PDFs re-renders on every launch and on every scroll back. The
// rendered JPEG is a few tens of KB; keeping it on disk turns a ~50 ms
// pdftoppm run into a file read.
QString pageCacheDir()
{
    // Not cached in a static: it is only consulted on a cache miss or a write,
    // and resolving it each time keeps it honest when XDG_CACHE_HOME changes.
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
        + QStringLiteral("/hyprfm/pdf-pages");
}

QString diskCachePath(const QString &key)
{
    const QByteArray hash =
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex();
    return pageCacheDir() + QLatin1Char('/') + QString::fromLatin1(hash) + QStringLiteral(".jpg");
}

QSizeF pageSizeFromDisk(const QString &key)
{
    QFile file(diskCachePath(key) + QStringLiteral(".size"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QList<QByteArray> parts = file.read(64).trimmed().split(' ');
    if (parts.size() != 2)
        return {};
    return QSizeF(parts.at(0).toDouble(), parts.at(1).toDouble());
}

void pageSizeToDisk(const QString &key, const QSizeF &size)
{
    if (!QDir().mkpath(pageCacheDir()))
        return;
    QSaveFile file(diskCachePath(key) + QStringLiteral(".size"));
    if (!file.open(QIODevice::WriteOnly))
        return;
    file.write(QByteArray::number(size.width()) + ' ' + QByteArray::number(size.height()));
    file.commit();
}

// ponytail: one sweep per process, oldest first, no LRU bookkeeping. 128 MB is
// a few thousand pages; if someone ever browses more than that in one session
// the newest ones simply stay in the memory cache.
void pruneDiskCacheOnce()
{
    static std::once_flag once;
    std::call_once(once, [] {
        const QDir cacheDir(pageCacheDir());
        QFileInfoList files = cacheDir.entryInfoList({QStringLiteral("*.jpg")},
                                                     QDir::Files, QDir::Time);
        qint64 total = 0;
        for (const QFileInfo &info : std::as_const(files))
            total += info.size();
        while (total > 128 * 1024 * 1024 && !files.isEmpty()) {
            const QFileInfo oldest = files.takeLast();
            total -= oldest.size();
            QFile::remove(oldest.absoluteFilePath());
            QFile::remove(oldest.absoluteFilePath() + QStringLiteral(".size"));
        }
        const QFileInfoList sizeFiles = cacheDir.entryInfoList({QStringLiteral("*.jpg.size")}, QDir::Files);
        for (const QFileInfo &sizeInfo : sizeFiles) {
            const QString jpgPath = sizeInfo.absoluteFilePath().chopped(5);
            if (!QFile::exists(jpgPath))
                QFile::remove(sizeInfo.absoluteFilePath());
        }
    });
}

QThreadPool *pdfPool(const QString &path)
{
    const QByteArray mount = MountTable().forPath(path);
    static auto *mutex = new QMutex;
    static auto *pools = new QHash<QByteArray, QThreadPool *>;
    QMutexLocker locker(mutex);
    auto *&pool = (*pools)[mount];
    if (!pool) {
        // Serialise duplicate renders for a mount, while keeping other mounts
        // independent. Qt waits for its global pool on exit, so keep these
        // pools and the caches they use alive until the process ends.
        pool = new QThreadPool;
        pool->setMaxThreadCount(1);
    }
    return pool;
}

bool tryMemoryCache(const QString &key, QImage &outImage)
{
    QMutexLocker locker(&renderCacheMutex());
    if (const QImage *cached = renderCache().object(key)) {
        outImage = *cached;
        return true;
    }
    return false;
}

bool tryDiskCache(const QString &key, QImage &outImage)
{
    QFile file(diskCachePath(key));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray jpeg = file.readAll();
    if (jpeg.isEmpty() || !outImage.loadFromData(jpeg, "JPEG"))
        return false;
    QMutexLocker locker(&renderCacheMutex());
    renderCache().insert(key, new QImage(outImage),
                         static_cast<qsizetype>(outImage.sizeInBytes()));
    return true;
}

void writeDiskCache(const QString &key, const QByteArray &jpeg)
{
    if (!QDir().mkpath(pageCacheDir()))
        return;
    QSaveFile file(diskCachePath(key));
    if (!file.open(QIODevice::WriteOnly))
        return;
    if (file.write(jpeg) == jpeg.size())
        file.commit();
    pruneDiskCacheOnce();
}

QImage renderPageTask(const PdfPreviewResponse::SharedState &state)
{
    const QString &path = state.path;
    const int page = state.page;
    const QSize &requestedSize = state.requestedSize;
    const std::atomic_bool &cancelled = state.cancelled;

    if (cancelled.load() || page < 0 || path.isEmpty() || !QFileInfo(path).isFile())
        return {};

    HyprFmDocuments::DocumentBackend backend = HyprFmDocuments::documentBackendForPath(path);
    if (backend == HyprFmDocuments::DocumentBackend::None) {
        static auto *mimeMutex = new QMutex;
        static auto *mimeDb = new QMimeDatabase;
        QString mime;
        {
            QMutexLocker locker(mimeMutex);
            mime = mimeDb->mimeTypeForFile(path).name();
        }
        backend = HyprFmDocuments::documentBackendForPath(path, mime);
    }

    QImage image;
    if (backend == HyprFmDocuments::DocumentBackend::MuPdf
        || backend == HyprFmDocuments::DocumentBackend::DjVu) {
        const QString executable = backend == HyprFmDocuments::DocumentBackend::MuPdf
            ? QStringLiteral("mutool")
            : QStringLiteral("ddjvu");
        if (cancelled.load() || QStandardPaths::findExecutable(executable).isEmpty())
            return {};
        if (!HyprFmDocuments::looksLikeDocument(path, backend) || cancelled.load())
            return {};

        const int rawW = requestedSize.width() > 0 ? qBound(64, requestedSize.width(), 4096) : 1200;
        const int rawH = requestedSize.height() > 0 ? qBound(64, requestedSize.height(), 4096) : 1600;
        const int qw = qMin(4096, ((rawW + 63) / 64) * 64);
        const int qh = qMin(4096, ((rawH + 63) / 64) * 64);
        const QString tag = backend == HyprFmDocuments::DocumentBackend::MuPdf
            ? QStringLiteral("mupdf:")
            : QStringLiteral("djvu:");
        const QString key = path + QLatin1Char('\0')
            + QString::number(QFileInfo(path).lastModified().toMSecsSinceEpoch())
            + QLatin1Char('\0') + QString::number(page)
            + QLatin1Char('@') + tag + QString::number(qw) + QLatin1Char('x') + QString::number(qh);

        if (tryMemoryCache(key, image) || tryDiskCache(key, image))
            return image;

        {
            QMutexLocker locker(&renderCacheMutex());
            if (failedRenders().contains(key))
                return {};
        }

        const QStringList args = backend == HyprFmDocuments::DocumentBackend::MuPdf
            ? QStringList{
                QStringLiteral("draw"),
                QStringLiteral("-q"),
                QStringLiteral("-c"), QStringLiteral("rgb"),
                QStringLiteral("-W"), QString::number(HyprFmDocuments::kEbookPageWidth),
                QStringLiteral("-H"), QString::number(HyprFmDocuments::kEbookPageHeight),
                QStringLiteral("-S"), QString::number(HyprFmDocuments::kEbookFontSize),
                QStringLiteral("-w"), QString::number(qw),
                QStringLiteral("-h"), QString::number(qh),
                QStringLiteral("-F"), QStringLiteral("pnm"),
                QStringLiteral("-o"), QStringLiteral("-"),
                path,
                QString::number(page + 1),
            }
            : QStringList{
                QStringLiteral("-format=ppm"),
                QStringLiteral("-page=%1").arg(page + 1),
                QStringLiteral("-size=%1x%2").arg(qw).arg(qh),
                path,
                QStringLiteral("-"),
            };

        const QByteArray ppm = runPdfCommand(executable, args, 15000, cancelled);
        if (cancelled.load())
            return {};
        if (ppm.isEmpty() || !image.loadFromData(ppm, "PPM") || image.isNull()) {
            QMutexLocker locker(&renderCacheMutex());
            failedRenders().insert(key);
            return {};
        }

        const qsizetype cost = image.sizeInBytes();
        {
            QMutexLocker locker(&renderCacheMutex());
            renderCache().insert(key, new QImage(image), cost);
        }
        QByteArray jpeg;
        QBuffer buffer(&jpeg);
        if (buffer.open(QIODevice::WriteOnly) && image.save(&buffer, "JPEG", 90) && !jpeg.isEmpty())
            writeDiskCache(key, jpeg);
        return image;
    }

    if (cancelled.load() || QStandardPaths::findExecutable(QStringLiteral("pdftoppm")).isEmpty())
        return {};

    // poppler scans the first kilobyte for the header and renders anything it
    // finds one in, so this rejects only what it would reject anyway - but it
    // does so with a 1 KB read instead of a process spawn.
    if (!HyprFmDocuments::looksLikeDocument(path, HyprFmDocuments::DocumentBackend::Pdf)
        || cancelled.load()) {
        return {};
    }

    const QSizeF sizePts = pageSizePoints(path, cancelled);
    if (cancelled.load())
        return {};
    const int dpi = dpiForRequest(sizePts, requestedSize);
    const QString key = renderKey(path, page, dpi);

    if (tryMemoryCache(key, image) || tryDiskCache(key, image))
        return image;

    {
        QMutexLocker locker(&renderCacheMutex());
        if (failedRenders().contains(key))
            return {};
    }

    // pdftoppm writes to stdout only when no output-prefix argument is
    // given. Passing "-" as the prefix (a common assumption) makes recent
    // poppler write a file named "--1.png" in the current working
    // directory instead — silently producing no stdout output.
    // -png spends ~87% of its wall time in zlib, not in rendering: 570 ms
    // vs 70 ms for -jpeg on the same page at the same dpi. The pages are
    // photographic-quality raster either way, and at quality=90 the mean
    // per-pixel difference from the PNG is 0.42/255 — invisible in a
    // preview pane, 8x faster to produce.
    QStringList pdfArgs = {
        QStringLiteral("-jpeg"),
        QStringLiteral("-jpegopt"), QStringLiteral("quality=90"),
        QStringLiteral("-singlefile"),
        QStringLiteral("-f"), QString::number(page + 1),
        QStringLiteral("-l"), QString::number(page + 1),
        QStringLiteral("-r"), QString::number(dpi),
    };
    // Guard against multi-page PDFs whose page > 0 has a larger MediaBox than page 1.
    if (page > 0 || !sizePts.isValid() || sizePts.isEmpty()) {
        pdfArgs << QStringLiteral("-scale-to") << QStringLiteral("4096");
    }
    pdfArgs << path;

    const QByteArray jpeg = runPdfCommand(QStringLiteral("pdftoppm"), pdfArgs, 15000, cancelled);

    if (cancelled.load())
        return {};
    if (jpeg.isEmpty() || !image.loadFromData(jpeg, "JPEG") || image.isNull()) {
        QMutexLocker locker(&renderCacheMutex());
        failedRenders().insert(key);
        return {};
    }

    const qsizetype cost = image.sizeInBytes();
    {
        QMutexLocker locker(&renderCacheMutex());
        renderCache().insert(key, new QImage(image), static_cast<qsizetype>(cost));
    }
    writeDiskCache(key, jpeg);
    return image;
}

class PdfRenderTask : public QRunnable
{
public:
    explicit PdfRenderTask(std::shared_ptr<PdfPreviewResponse::SharedState> state)
        : m_state(std::move(state))
    {
        setAutoDelete(true);
    }

    void run() override
    {
        {
            QMutexLocker locker(&m_state->mutex);
            m_state->task = nullptr;
        }
        QImage result = renderPageTask(*m_state);
        QMutexLocker locker(&m_state->mutex);
        if (m_state->owner)
            m_state->owner->completeWithImage(std::move(result));
    }

private:
    std::shared_ptr<PdfPreviewResponse::SharedState> m_state;
};

}

PdfPreviewResponse::PdfPreviewResponse(const QString &id, const QSize &requestedSize)
    : m_state(std::make_shared<SharedState>())
{
    const auto request = parseRequest(id);
    m_state->owner = this;
    m_state->path = request.path;
    m_state->page = request.page;
    m_state->requestedSize = requestedSize;
    m_pool = pdfPool(m_state->path);
    auto *task = new PdfRenderTask(m_state);
    {
        QMutexLocker locker(&m_state->mutex);
        m_state->task = task;
    }
    m_pool->start(task);
}

PdfPreviewResponse::~PdfPreviewResponse()
{
    QMutexLocker locker(&m_state->mutex);
    m_state->owner = nullptr;
    m_state->cancelled.store(true);
    if (m_state->task && m_pool && m_pool->tryTake(m_state->task))
        delete m_state->task;
    m_state->task = nullptr;
}

void PdfPreviewResponse::completeWithImage(QImage image)
{
    m_image = std::move(image);
    QMetaObject::invokeMethod(this, &QQuickImageResponse::finished, Qt::QueuedConnection);
}

void PdfPreviewResponse::cancel()
{
    QMutexLocker locker(&m_state->mutex);
    m_state->cancelled.store(true);
    if (m_state->task && m_pool && m_pool->tryTake(m_state->task)) {
        delete m_state->task;
        m_state->task = nullptr;
        QMetaObject::invokeMethod(this, &QQuickImageResponse::finished, Qt::QueuedConnection);
    }
}

QQuickTextureFactory *PdfPreviewResponse::textureFactory() const
{
    return QQuickTextureFactory::textureFactoryForImage(m_image);
}

QQuickImageResponse *PdfPreviewProvider::requestImageResponse(const QString &id,
                                                             const QSize &requestedSize)
{
    return new PdfPreviewResponse(id, requestedSize);
}

void PdfPreviewProvider::clearMemoryCacheForTesting()
{
    QMutexLocker locker(&renderCacheMutex());
    renderCache().clear();
    failedRenders().clear();
}
