#pragma once

#include "services/networkmounts.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QHash>
#include <QPromise>
#include <QSet>
#include <QThreadPool>
#include <mutex>
#include <type_traits>
#include <utility>

// Mount metadata comes from procfs. Resolving a path through the VFS here
// could itself wait for the mount we are trying to isolate.
class MountTable
{
public:
    static QByteArray readTable()
    {
        QFile file(QStringLiteral("/proc/self/mountinfo"));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    }

    explicit MountTable(const QByteArray &table = readTable())
    {
        for (const QByteArray &line : table.split('\n')) {
            const auto fields = line.split(' ');
            const auto sep = fields.indexOf("-");
            if (sep < 6 || sep + 1 >= fields.size())
                continue;
            const auto &type = fields.at(sep + 1);
            if (NetworkMounts::isRemoteType(type) || type == "fuse" || type.startsWith("fuse."))
                m_copyOnly.insert(fields.at(0));
            QByteArray path = fields.at(4);
            path.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
            m_ids.insert(QFile::decodeName(path), fields.at(0));
        }
    }

    bool isMountPoint(const QString &path) const { return m_ids.contains(path); }

    QString mountPointForPath(QString path) const
    {
        if (!path.startsWith(QLatin1Char('/')))
            return {};
        path = QDir::cleanPath(path);
        while (!path.isEmpty()) {
            if (m_ids.contains(path))
                return path;
            if (path == QStringLiteral("/"))
                break;
            path = path.left(qMax(1, path.lastIndexOf(QLatin1Char('/'))));
        }
        return {};
    }

    QByteArray forPath(const QString &path) const { return m_ids.value(mountPointForPath(path)); }

    bool canMoveByDefault(const QStringList &paths, const QString &destination) const
    {
        const auto id = forPath(destination);
        if (id.isEmpty() || m_copyOnly.contains(id) || isCloudMountPath(destination))
            return false;
        for (const auto &path : paths) {
            if (isCloudMountPath(path) || forPath(path) != id)
                return false;
        }
        return !paths.isEmpty();
    }

private:
    QHash<QString, QByteArray> m_ids;
    QSet<QByteArray> m_copyOnly;
};

inline QThreadPool *filesystemTaskPool(const QByteArray &mount)
{
    // Used from the GUI thread. A blocked kernel call must neither occupy
    // another mount's worker slots nor make Qt join the global pool on exit.
    // Keep one pool for each mount that still has work; idle pools can expire.
    static auto *pools = new QHash<QByteArray, QThreadPool *>;
    static std::once_flag quitHookOnce;
    std::call_once(quitHookOnce, []() {
        if (auto *app = QCoreApplication::instance()) {
            QObject::connect(app, &QCoreApplication::aboutToQuit, app, []() {
                for (QThreadPool *pool : std::as_const(*pools)) {
                    if (pool && pool->activeThreadCount() > 0)
                        pool->waitForDone(200);
                }
            });
        }
    });
    for (auto it = pools->begin(); it != pools->end();) {
        if (it.key() != mount && it.value()->activeThreadCount() == 0) {
            delete it.value();
            it = pools->erase(it);
        } else {
            ++it;
        }
    }
    QThreadPool *&pool = (*pools)[mount];
    if (!pool) {
        pool = new QThreadPool;
        pool->setMaxThreadCount(4);
    }
    return pool;
}

template <typename Job, typename Finished>
auto watchFilesystemTask(QObject *owner, const QByteArray &mount, Job job, Finished finished)
{
    using Result = std::invoke_result_t<Job>;
    QPromise<Result> promise;
    promise.start();
    auto future = promise.future();
    auto *watcher = new QFutureWatcher<Result>(owner);
    QObject::connect(watcher, &QObject::destroyed, [future]() mutable { future.cancel(); });
    QObject::connect(watcher, &QFutureWatcherBase::finished, owner, [watcher, finished]() mutable {
        const auto result = watcher->future();
        watcher->deleteLater();
        if (!result.isCanceled())
            finished(result.result());
    });
    watcher->setFuture(future);
    filesystemTaskPool(mount)->start([job = std::move(job), promise = std::move(promise)]() mutable {
        if (!promise.isCanceled())
            promise.addResult(job());
        promise.finish();
    });
    return watcher;
}
