#pragma once

#include "services/cloudmounts.h"
#include <QFile>
#include <QFileInfo>

// Read the kernel's mount table without stat'ing a potentially unreachable
// mount. The most specific entry wins, including local mounts nested inside it.
class NetworkMounts
{
public:
    NetworkMounts()
    {
        QFile file(QStringLiteral("/proc/self/mountinfo"));
        if (file.open(QIODevice::ReadOnly))
            parse(file.readAll());
    }

    explicit NetworkMounts(const QByteArray &table) { parse(table); }

    static bool isRemoteType(const QByteArray &type)
    {
        return type == "nfs" || type == "nfs4" || type == "cifs"
            || type == "smb3" || type == "9p" || type == "ceph" || type == "autofs"
            || type == "fuse.sshfs" || type == "fuse.rclone" || type == "fuse.davfs"
            || type == "fuse.gvfsd-fuse";
    }

    bool hasCloudMount(const QString &path) const
    {
        const auto clean = QDir::cleanPath(path);
        if (!isCloudMountPath(clean))
            return false;
        const auto root = clean.left(clean.indexOf('/', cloudMountsBaseDir().size() + 1));
        // Resolve only the local container, never the possibly stalled mount.
        const auto base = QFileInfo(cloudMountsBaseDir()).canonicalFilePath();
        const auto canonical = base.isEmpty() ? root : base + root.mid(cloudMountsBaseDir().size());
        for (const auto &mount : m_mounts)
            if ((mount.first == root || mount.first == canonical) && mount.second)
                return true;
        return false;
    }

    bool contains(const QString &path) const
    {
        if (!path.startsWith('/'))
            return false;
        const QString clean = QDir::cleanPath(path);
        if (isCloudMountPath(clean))
            return true;
        qsizetype longest = -1;
        bool remote = false;
        for (const auto &mount : m_mounts) {
            if (mount.first.size() >= longest &&
                (clean == mount.first || clean.startsWith(mount.first + '/'))) {
                longest = mount.first.size();
                remote = mount.second;
            }
        }
        return remote;
    }

private:
    void parse(const QByteArray &table)
    {
        for (const auto &line : table.split('\n')) {
            const auto fields = line.split(' ');
            const auto sep = fields.indexOf("-");
            if (sep < 6 || sep + 1 >= fields.size())
                continue;
            auto point = fields.at(4);
            if (point == "/")
                continue;
            point.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
            const auto &type = fields.at(sep + 1);
            m_mounts.append({QFile::decodeName(point), isRemoteType(type)});
        }
    }
    QList<QPair<QString, bool>> m_mounts;
};
