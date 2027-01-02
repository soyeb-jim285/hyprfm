#include "models/filesystemmodel.h"

#include <dirent.h>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include "services/cloudmounts.h"
#include "plugins/filestatusprovider.h"
#include "services/xdgtrash.h"
#include <QFile>
#include <QLocale>
#include <QDateTime>
#include <QDebug>
#include <QFuture>
#include <QMimeDatabase>
#include <QMutex>
#include <QStorageInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QDirIterator>
#include <QCoreApplication>
#include <QPointer>
#include <QThreadPool>
#include <QUrl>
#include "services/gvfsuri.h"
#include "services/networkmounts.h"
#include "services/diskusageservice.h"
#include <QtConcurrent>
#include <QCollator>
#include <algorithm>

// Natural, case-insensitive ordering for names (file2 before file10). In the
// "C"/POSIX locale QCollator degrades to a plain byte compare and ignores
// numeric mode and case-insensitivity, so fall back to English collation
// there; LANG is often unset in CI, containers and minimal setups.
static QCollator nameCollator()
{
    QLocale locale;
    if (locale.language() == QLocale::C)
        locale = QLocale(QLocale::English);
    QCollator collator(locale);
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    return collator;
}

namespace {

// Shared MIME database: construction is cheap but keeping one instance
// avoids repeating the same static-init dance across every helper below.
QMimeDatabase &mimeDb()
{
    static QMimeDatabase db;
    return db;
}

bool isTrashUri(const QString &path)
{
    return QUrl(path).scheme() == "trash";
}

bool shouldSpawnHostTool()
{
    static const bool inSandbox = QFile::exists(QStringLiteral("/.flatpak-info"));
    return inSandbox;
}

void startHostToolProcess(QProcess *process, const QString &program, const QStringList &arguments)
{
    if (shouldSpawnHostTool()) {
        QStringList args;
        args << QStringLiteral("--host") << program << arguments;
        process->start(QStringLiteral("flatpak-spawn"), args);
        return;
    }

    process->start(program, arguments);
}

bool isRemoteUri(const QString &path)
{
    const QUrl url = GvfsUri::forParsing(path);
    return url.isValid() && !url.scheme().isEmpty()
        && url.scheme() != QStringLiteral("file")
        && url.scheme() != QStringLiteral("trash");
}

QString remoteAuthority(const QString &uri)
{
    const int schemeSep = uri.indexOf(QStringLiteral("://"));
    if (schemeSep < 0)
        return {};

    const int authorityStart = schemeSep + 3;
    int authorityEnd = uri.size();
    const int pathStart = uri.indexOf(QLatin1Char('/'), authorityStart);
    const int queryStart = uri.indexOf(QLatin1Char('?'), authorityStart);
    const int fragmentStart = uri.indexOf(QLatin1Char('#'), authorityStart);
    for (const int marker : {pathStart, queryStart, fragmentStart}) {
        if (marker >= 0)
            authorityEnd = std::min(authorityEnd, marker);
    }

    return uri.mid(authorityStart, authorityEnd - authorityStart);
}

QString normalizeRemoteUri(const QString &path)
{
    const QUrl url = GvfsUri::forParsing(path);
    if (!url.isValid() || url.scheme().isEmpty())
        return path;

    const QUrl normalizedUrl = url.adjusted(QUrl::NormalizePathSegments);

    const QString encodedPath = [&normalizedUrl]() {
        QString value = normalizedUrl.path(QUrl::FullyEncoded);
        if (value.isEmpty())
            value = QStringLiteral("/");
        if (value.size() > 1 && value.endsWith(QLatin1Char('/')))
            value.chop(1);
        return value;
    }();

    QString normalized = url.scheme().toLower() + QStringLiteral("://")
        + remoteAuthority(path)
        + encodedPath;

    const QString query = normalizedUrl.query(QUrl::FullyEncoded);
    if (!query.isEmpty())
        normalized += QLatin1Char('?') + query;

    const QString fragment = normalizedUrl.fragment(QUrl::FullyEncoded);
    if (!fragment.isEmpty())
        normalized += QLatin1Char('#') + fragment;

    return normalized;
}

QString normalizeLocation(const QString &path)
{
    if (path.isEmpty())
        return {};

    const QUrl url(path);
    if (url.isValid() && url.scheme() == QStringLiteral("file"))
        return QDir::cleanPath(url.toLocalFile());

    if (GvfsUri::isMtp(path) || (url.isValid() && !url.scheme().isEmpty()))
        return normalizeRemoteUri(path);

    return QDir::cleanPath(path);
}

QString gioLocationArg(const QString &path)
{
    const QString normalized = normalizeLocation(path);
    if (QUrl(normalized).scheme().isEmpty())
        return normalized;
    return normalized;
}

QString locationFileName(const QString &path)
{
    const QString normalized = normalizeLocation(path);
    if (isRemoteUri(normalized)) {
        const QUrl url = GvfsUri::forParsing(normalized);
        QString fileName = QUrl::fromPercentEncoding(url.fileName().toUtf8());
        if (!fileName.isEmpty())
            return fileName;
        const QString authority = remoteAuthority(normalized);
        if (!authority.isEmpty())
            return QUrl::fromPercentEncoding(authority.toUtf8());
        return url.scheme().toUpper();
    }

    if (normalized == QStringLiteral("/"))
        return normalized;

    const QFileInfo info(normalized);
    return info.fileName().isEmpty() ? normalized : info.fileName();
}

QString parentLocation(const QString &path)
{
    const QString normalized = normalizeLocation(path);
    if (isRemoteUri(normalized)) {
        const QUrl url = GvfsUri::forParsing(normalized);
        QString urlPath = url.path(QUrl::FullyEncoded);
        const QString base = url.scheme().toLower() + QStringLiteral("://")
            + remoteAuthority(normalized);
        if (urlPath.isEmpty() || urlPath == QStringLiteral("/"))
            return base + QStringLiteral("/");
        if (urlPath.endsWith('/'))
            urlPath.chop(1);
        const int slashIndex = urlPath.lastIndexOf('/');
        return base + (slashIndex <= 0 ? QStringLiteral("/") : urlPath.left(slashIndex));
    }

    return QFileInfo(normalized).absolutePath();
}

QString afcDocumentsUriFor(const QString &path)
{
    const QString normalized = normalizeLocation(path);
    const QUrl url(normalized);
    if (url.scheme() != QLatin1String("afc"))
        return {};

    const QString authority = remoteAuthority(normalized);
    if (authority.isEmpty() || authority.contains(QLatin1String(":3")))
        return {};

    return QStringLiteral("afc://%1:3/").arg(authority);
}

QString expandUserPath(const QString &path)
{
    if (path == QStringLiteral("~"))
        return QDir::homePath();
    if (path.startsWith(QStringLiteral("~/")))
        return QDir::cleanPath(QDir::homePath() + path.mid(1));
    return path;
}

QString displayPathForSuggestion(const QString &path)
{
    const QString cleanPath = QDir::cleanPath(path);
    const QString homePath = QDir::homePath();
    if (cleanPath == homePath)
        return QStringLiteral("~");
    if (cleanPath.startsWith(homePath + QLatin1Char('/')))
        return QStringLiteral("~") + cleanPath.mid(homePath.size());
    return cleanPath;
}

QDateTime dateTimeFromSeconds(const QString &value)
{
    return value.isEmpty() ? QDateTime() : QDateTime::fromSecsSinceEpoch(value.toLongLong());
}

QString permissionsStringFromMode(int mode)
{
    if (mode <= 0)
        return {};

    QString s;
    s += (mode & 0400) ? 'r' : '-';
    s += (mode & 0200) ? 'w' : '-';
    s += (mode & 0100) ? 'x' : '-';
    s += (mode & 0040) ? 'r' : '-';
    s += (mode & 0020) ? 'w' : '-';
    s += (mode & 0010) ? 'x' : '-';
    s += (mode & 0004) ? 'r' : '-';
    s += (mode & 0002) ? 'w' : '-';
    s += (mode & 0001) ? 'x' : '-';
    return s;
}

int accessIndexFromMode(int mode, int readMask, int writeMask, int execMask)
{
    const bool canRead = mode & readMask;
    const bool canWrite = mode & writeMask;
    const bool canExecute = mode & execMask;
    if (canRead && canWrite && canExecute)
        return 3;
    if (canRead && canWrite)
        return 2;
    if (canRead)
        return 1;
    return 0;
}

QString formattedSize(qint64 size, bool verbose = false)
{
    return DiskUsageService::formattedSize(size, verbose);
}

// Resolve a MIME type name (e.g. "text/x-typescript", "video/mp2t") to a
// freedesktop icon theme name. Falls back to the type's generic icon, then
// to a plain text icon as last resort.
QString iconNameForMimeName(const QString &mimeName)
{
    if (mimeName.isEmpty())
        return QStringLiteral("text-x-generic");
    const QMimeType mime = mimeDb().mimeTypeForName(mimeName);
    if (!mime.isValid())
        return QStringLiteral("text-x-generic");
    QString icon = mime.iconName();
    if (icon.isEmpty())
        icon = mime.genericIconName();
    return icon.isEmpty() ? QStringLiteral("text-x-generic") : icon;
}

QMimeType mimeTypeForFile(const QString &path)
{
    // Content sniffing on a FUSE mount means a network round trip per entry.
    if (isCloudMountPath(path)) {
        return mimeDb().mimeTypeForFile(path, QMimeDatabase::MatchExtension);
    }
    return mimeDb().mimeTypeForFile(path, QMimeDatabase::MatchDefault);
}

QMimeType mimeTypeForFile(const QFileInfo &info)
{
    return mimeTypeForFile(info.absoluteFilePath());
}

// Resolve an icon for a file from its name (and optional precomputed
// content type, e.g. from `gio list -a standard::content-type` for trash
// entries). When no content type is given, ask QMimeDatabase based on the
// name; for ambiguous extensions like .ts (TypeScript vs MPEG-TS) the
// MIME database picks based on glob priority and content sniffing rather
// than a hand-maintained suffix table.
QString iconNameForEntry(const QString &name, bool isDir, const QString &contentType = QString())
{
    if (isDir)
        return QStringLiteral("folder");

    if (!contentType.isEmpty())
        return iconNameForMimeName(contentType);

    // mimeTypeForFile with just a name uses extension/glob lookup. If the
    // path is a real local file, MatchDefault will additionally sniff the
    // content when the glob is ambiguous, which is what disambiguates
    // .ts files between TypeScript and MPEG-TS video.
    const QMimeType mime = mimeTypeForFile(name);
    return iconNameForMimeName(mime.name());
}

QString fileTypeForEntry(const QString &name, bool isDir, const QString &contentType = QString())
{
    if (isDir)
        return QStringLiteral("folder");

    if (!contentType.isEmpty()) {
        const QMimeType mime = mimeDb().mimeTypeForName(contentType);
        if (mime.isValid())
            return mime.comment();
        return contentType;
    }

    const QMimeType mime = mimeTypeForFile(name);
    return mime.isValid() ? mime.comment() : QFileInfo(name).suffix();
}

// Classify a file as image/video for thumbnail purposes. Prefers an
// already-known content type (e.g. from `gio list -a standard::content-type`
// for trash entries) and otherwise asks QMimeDatabase. For local files
// QMimeDatabase content-sniffs ambiguous extensions like .ts.
enum class PreviewKind { None, Image, Video, Pdf };

PreviewKind previewKindForEntry(const QString &localPath, bool isDir,
                                const QString &contentType = QString())
{
    if (isDir)
        return PreviewKind::None;

    QString mimeName = contentType;
    if (mimeName.isEmpty()) {
        const QMimeType mime = mimeTypeForFile(localPath);
        if (mime.isValid())
            mimeName = mime.name();
    }
    if (mimeName.isEmpty())
        return PreviewKind::None;

    if (mimeName.startsWith(QLatin1String("image/")))
        return PreviewKind::Image;
    if (mimeName.startsWith(QLatin1String("video/")))
        return PreviewKind::Video;
    if (mimeName == QLatin1String("application/pdf"))
        return PreviewKind::Pdf;
    return PreviewKind::None;
}

// QFileInfo::owner()/group() resolve the id through NSS on every call:
// ~250 us each with systemd-userdb, which made them 80% of the cost of
// filling in a row. A directory holds a handful of distinct ids, so resolve
// each once. ponytail: never invalidated; a renamed user or group keeps its
// old name until restart.
QString cachedIdName(const QFileInfo &info, bool group)
{
    static QMutex mutex;
    static QHash<quint64, QString> names;
    const quint64 key = (quint64(group) << 32) | (group ? info.groupId() : info.ownerId());
    {
        QMutexLocker locker(&mutex);
        const auto it = names.constFind(key);
        if (it != names.constEnd())
            return *it;
    }
    const QString name = group ? info.group() : info.owner();
    QMutexLocker locker(&mutex);
    names.insert(key, name);
    return name;
}

// Build a cached permission string (e.g. "rwxr-xr-x") from QFileInfo.
QString permissionsString(const QFileInfo &info)
{
    const auto p = info.permissions();
    QString s;
    s += (p & QFile::ReadOwner)  ? 'r' : '-';
    s += (p & QFile::WriteOwner) ? 'w' : '-';
    s += (p & QFile::ExeOwner)   ? 'x' : '-';
    s += (p & QFile::ReadGroup)  ? 'r' : '-';
    s += (p & QFile::WriteGroup) ? 'w' : '-';
    s += (p & QFile::ExeGroup)   ? 'x' : '-';
    s += (p & QFile::ReadOther)  ? 'r' : '-';
    s += (p & QFile::WriteOther) ? 'w' : '-';
    s += (p & QFile::ExeOther)   ? 'x' : '-';
    return s;
}

QHash<QString, QString> parseGioAttributes(const QString &attributeText)
{
    QHash<QString, QString> attrs;
    static const QRegularExpression attrRe(R"(([A-Za-z0-9:-]+)=(.*?)(?= [A-Za-z0-9:-]+=|$))");

    auto it = attrRe.globalMatch(attributeText.trimmed());
    while (it.hasNext()) {
        const auto match = it.next();
        attrs.insert(match.captured(1), match.captured(2));
    }

    return attrs;
}

QVariantMap buildRemoteEntryFromLine(const QString &line)
{
    static const QRegularExpression lineRe(QStringLiteral("^([^\\t]+)\\t([0-9-]+)\\t\\(([^)]*)\\)(?:\\t(.*))?$"));
    const auto match = lineRe.match(line.trimmed());
    if (!match.hasMatch())
        return {};

    const QString uri = normalizeLocation(match.captured(1).trimmed());
    const qint64 size = match.captured(2).trimmed().toLongLong();
    const QString typeToken = match.captured(3).trimmed().toLower();
    const auto attrs = parseGioAttributes(match.captured(4));

    const QString targetUri = attrs.value(QStringLiteral("standard::target-uri"));
    const QString contentType = attrs.value(QStringLiteral("standard::content-type"));

    // Follow standard::target-uri whenever the entry points somewhere
    // other than itself. gvfs uses this across every backend:
    //   - network:/// discovery shortcuts (wsdd / dnssd) → smb://host/
    //   - SMB share roots under smb://host/               → smb://host/share
    //   - similar indirection on sftp, ftp, dav, …
    // The entry's own path is a placeholder in the discovery/browse
    // namespace; the target is the real browsable location. Skipping
    // self-referential targets prevents redirect loops.
    const QString resolvedTarget = normalizeLocation(targetUri);
    const bool hasTarget = !targetUri.isEmpty() && resolvedTarget != uri;
    const QString filePath = hasTarget ? resolvedTarget : uri;

    // Discovery shortcuts and mountable share roots are directories in
    // practice. A regular entry with a target stays a file: recent:///
    // lists its files with a target-uri pointing at the real file.
    const bool isDir = typeToken.contains(QStringLiteral("directory"))
        || (hasTarget && (typeToken.contains(QStringLiteral("shortcut"))
                          || typeToken.contains(QStringLiteral("mountable"))));

    const QString displayName = attrs.value(QStringLiteral("standard::display-name"), locationFileName(uri));
    const int unixMode = attrs.value(QStringLiteral("unix::mode")).toInt();
    const QDateTime modified = dateTimeFromSeconds(attrs.value(QStringLiteral("time::modified")));

    QVariantMap entry;
    entry[QStringLiteral("fileName")] = displayName;
    entry[QStringLiteral("filePath")] = filePath;
    entry[QStringLiteral("fileSize")] = isDir ? QVariant(qint64(-1)) : QVariant(size);
    entry[QStringLiteral("fileSizeText")] = isDir ? QString() : formattedSize(size);
    entry[QStringLiteral("fileType")] = fileTypeForEntry(displayName, isDir, contentType);
    entry[QStringLiteral("fileModified")] = modified;
    entry[QStringLiteral("fileModifiedText")] = modified.isValid() ? QLocale().toString(modified, QLocale::ShortFormat) : QString();
    entry[QStringLiteral("filePermissions")] = permissionsStringFromMode(unixMode);
    entry[QStringLiteral("isDir")] = isDir;
    entry[QStringLiteral("isSymlink")] = attrs.value(QStringLiteral("standard::is-symlink")) == QStringLiteral("TRUE");
    entry[QStringLiteral("fileIconName")] = iconNameForEntry(displayName, isDir, contentType);
    entry[QStringLiteral("mimeType")] = contentType;
    entry[QStringLiteral("symlinkTarget")] = attrs.value(QStringLiteral("standard::symlink-target"));
    return entry;
}

QVariantMap buildFallbackRemoteProperties(const QString &path)
{
    QVariantMap props;
    props[QStringLiteral("name")] = locationFileName(path);
    props[QStringLiteral("path")] = path;
    props[QStringLiteral("parentDir")] = parentLocation(path);
    props[QStringLiteral("isDir")] = false;
    props[QStringLiteral("isSymlink")] = false;
    props[QStringLiteral("iconName")] = iconNameForEntry(props.value(QStringLiteral("name")).toString(), false);
    props[QStringLiteral("size")] = qint64(-1);
    props[QStringLiteral("sizeText")] = QString();
    props[QStringLiteral("permissions")] = QString();
    props[QStringLiteral("ownerAccess")] = 0;
    props[QStringLiteral("groupAccess")] = 0;
    props[QStringLiteral("otherAccess")] = 0;
    props[QStringLiteral("isExecutable")] = false;
    props[QStringLiteral("canEditPermissions")] = false;
    return props;
}

// Properties of a remote location from `gio info` output.
QVariantMap remotePropertiesFromGioInfo(const QString &normalizedPath, const QString &output)
{
    QVariantMap props;
    QHash<QString, QString> fields;
    bool inAttributes = false;
    for (const QString &line : output.split('\n', Qt::SkipEmptyParts)) {
        const QString trimmed = line.trimmed();
        if (trimmed == QStringLiteral("attributes:")) {
            inAttributes = true;
            continue;
        }

        const int separator = trimmed.indexOf(':');
        if (separator < 0)
            continue;

        const QString key = trimmed.left(separator).trimmed();
        const QString value = trimmed.mid(separator + 1).trimmed();
        if (inAttributes)
            fields.insert(key, value);
        else
            fields.insert(key, value);
    }

    const QString typeText = fields.value(QStringLiteral("type")).toLower();
    const bool isDir = typeText.contains(QStringLiteral("directory"));
    const QString displayName = fields.value(QStringLiteral("display name"), locationFileName(normalizedPath));
    const QString mimeType = fields.value(QStringLiteral("standard::content-type"));
    const qint64 size = fields.value(QStringLiteral("standard::size")).toLongLong();
    const int unixMode = fields.value(QStringLiteral("unix::mode")).toInt();

    props["name"] = displayName;
    props["path"] = normalizedPath;
    props["parentDir"] = parentLocation(normalizedPath);
    props["isDir"] = isDir;
    props["isSymlink"] = fields.value(QStringLiteral("standard::is-symlink")) == QStringLiteral("TRUE");
    props["symlinkTarget"] = fields.value(QStringLiteral("standard::symlink-target"));
    props["iconName"] = iconNameForEntry(displayName, isDir, mimeType);
    props["mimeType"] = mimeType;
    props["mimeDescription"] = mimeType.isEmpty() ? QString() : mimeDb().mimeTypeForName(mimeType).comment();
    props["created"] = QLocale().toString(dateTimeFromSeconds(fields.value(QStringLiteral("time::created"))), QLocale::LongFormat);
    props["modified"] = QLocale().toString(dateTimeFromSeconds(fields.value(QStringLiteral("time::modified"))), QLocale::LongFormat);
    props["accessed"] = QLocale().toString(dateTimeFromSeconds(fields.value(QStringLiteral("time::access"))), QLocale::LongFormat);
    props["owner"] = fields.value(QStringLiteral("owner::user"));
    props["group"] = fields.value(QStringLiteral("owner::group"));
    props["permissions"] = permissionsStringFromMode(unixMode);
    props["ownerAccess"] = accessIndexFromMode(unixMode, 0400, 0200, 0100);
    props["groupAccess"] = accessIndexFromMode(unixMode, 0040, 0020, 0010);
    props["otherAccess"] = accessIndexFromMode(unixMode, 0004, 0002, 0001);
    props["isExecutable"] = bool(unixMode & 0100) || fields.value(QStringLiteral("access::can-execute")) == QStringLiteral("TRUE");
    props["canEditPermissions"] = false;

    if (isDir) {
        props["contentText"] = QString();
        props["sizeText"] = QString();
        props["size"] = qint64(-1);
    } else {
        props["size"] = size;
        props["sizeText"] = formattedSize(size, true);
    }

    return props;
}


QVariantMap buildRemotePropertiesFromEntry(const QVariantMap &entry)
{
    QVariantMap props;
    const QString displayName = entry.value(QStringLiteral("fileName")).toString();
    const QString path = entry.value(QStringLiteral("filePath")).toString();
    const bool isDir = entry.value(QStringLiteral("isDir")).toBool();
    const QString mimeType = entry.value(QStringLiteral("mimeType")).toString();
    const QDateTime modified = entry.value(QStringLiteral("fileModified")).toDateTime();
    const qint64 size = entry.value(QStringLiteral("fileSize")).toLongLong();

    props[QStringLiteral("name")] = displayName;
    props[QStringLiteral("path")] = path;
    props[QStringLiteral("parentDir")] = parentLocation(path);
    props[QStringLiteral("isDir")] = isDir;
    props[QStringLiteral("isSymlink")] = entry.value(QStringLiteral("isSymlink")).toBool();
    props[QStringLiteral("symlinkTarget")] = entry.value(QStringLiteral("symlinkTarget")).toString();
    props[QStringLiteral("iconName")] = entry.value(QStringLiteral("fileIconName")).toString();
    props[QStringLiteral("mimeType")] = mimeType;
    props[QStringLiteral("mimeDescription")] = mimeType.isEmpty() ? QString() : mimeDb().mimeTypeForName(mimeType).comment();
    props[QStringLiteral("created")] = QString();
    props[QStringLiteral("modified")] = modified.isValid() ? QLocale().toString(modified, QLocale::LongFormat) : QString();
    props[QStringLiteral("accessed")] = QString();
    props[QStringLiteral("owner")] = QString();
    props[QStringLiteral("group")] = QString();
    props[QStringLiteral("permissions")] = entry.value(QStringLiteral("filePermissions")).toString();
    props[QStringLiteral("ownerAccess")] = 0;
    props[QStringLiteral("groupAccess")] = 0;
    props[QStringLiteral("otherAccess")] = 0;
    props[QStringLiteral("isExecutable")] = false;
    props[QStringLiteral("canEditPermissions")] = false;

    if (isDir) {
        props[QStringLiteral("size")] = qint64(-1);
        props[QStringLiteral("sizeText")] = QString();
        props[QStringLiteral("contentText")] = QString();
    } else {
        props[QStringLiteral("size")] = size;
        props[QStringLiteral("sizeText")] = size >= 0 ? formattedSize(size, true) : QString();
    }

    return props;
}

// Builds a trash row straight from the on-disk entry. filePath is the real
// path under <trash>/files, not a trash:// URI: FileOperations already
// recognises those (matchingTrashFilesRoot/isTrashPath), so delete, restore
// and preview all work on them without gvfs in the loop.
QVariantMap buildTrashEntryFromLocal(const XdgTrash::Entry &source)
{
    const QFileInfo info(source.filesPath);
    if (!info.exists())
        return {};

    const bool isDir = info.isDir();
    const QString displayName = source.name;
    const qint64 size = isDir ? 0 : info.size();
    const QDateTime modified = info.lastModified();
    const QDateTime deletedAt = source.deletedAt;

    const QString contentType = isDir
        ? QStringLiteral("inode/directory")
        : mimeTypeForFile(info).name();
    const QString mimeDescription = contentType.isEmpty()
        ? QString()
        : mimeDb().mimeTypeForName(contentType).comment();

    QVariantMap entry;
    entry["fileName"] = displayName;
    entry["filePath"] = source.filesPath;
    entry["fileSize"] = isDir ? QVariant(-1) : QVariant(size);
    entry["fileSizeText"] = isDir ? QString() : formattedSize(size);
    entry["fileType"] = fileTypeForEntry(displayName, isDir, contentType);
    entry["fileModified"] = modified;
    entry["fileModifiedText"] = modified.isValid() ? QLocale().toString(modified, QLocale::ShortFormat) : QString();
    entry["filePermissions"] = QString();
    entry["isDir"] = isDir;
    entry["isSymlink"] = info.isSymLink();
    entry["fileIconName"] = iconNameForEntry(displayName, isDir, contentType);
    entry["originalPath"] = source.originalPath;
    entry["deletedAt"] = deletedAt;
    entry["deletedAtText"] = deletedAt.isValid() ? QLocale().toString(deletedAt, QLocale::LongFormat) : QString();
    entry["mimeType"] = contentType;
    entry["mimeDescription"] = mimeDescription;
    return entry;
}

QVariantMap buildTrashProperties(const QVariantMap &entry)
{
    QVariantMap props;
    const QString originalPath = entry.value("originalPath").toString();
    const QFileInfo originalInfo(originalPath);

    props["name"] = entry.value("fileName").toString();
    props["path"] = entry.value("filePath").toString();
    props["parentDir"] = originalPath.isEmpty() ? QString() : originalInfo.absolutePath();
    props["originalPath"] = originalPath;
    props["isDir"] = entry.value("isDir").toBool();
    props["isSymlink"] = false;
    props["iconName"] = entry.value("fileIconName").toString();
    props["size"] = entry.value("fileSize");
    props["sizeText"] = entry.value("fileSizeText").toString();
    props["mimeType"] = entry.value("mimeType").toString();
    props["mimeDescription"] = entry.value("mimeDescription").toString();
    props["created"] = QString();
    props["modified"] = entry.value("fileModified").toDateTime().isValid()
        ? QLocale().toString(entry.value("fileModified").toDateTime(), QLocale::LongFormat)
        : QString();
    props["accessed"] = QString();
    props["owner"] = QString();
    props["group"] = QString();
    props["permissions"] = QString();
    props["ownerAccess"] = 0;
    props["groupAccess"] = 0;
    props["otherAccess"] = 0;
    props["isExecutable"] = false;
    props["canEditPermissions"] = false;
    props["isTrashItem"] = true;
    props["deleted"] = entry.value("deletedAtText").toString();
    return props;
}

}

FileSystemModel::FileSystemModel(QObject *parent)
    : QAbstractListModel(parent)
{
    // inotify delivers one event per file; an unpack of thousands of files
    // would otherwise queue thousands of full rescans.
    m_refreshDebounce.setSingleShot(true);
    m_refreshDebounce.setInterval(150);
    connect(&m_refreshDebounce, &QTimer::timeout, this, &FileSystemModel::refresh);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this]() {
        if (!m_rootPath.isEmpty())
            emit watchedDirectoryChanged(m_rootPath);
        m_refreshDebounce.start();
    });
}

FileSystemModel::~FileSystemModel()
{
    cancelRemoteReload();
    cancelLocalReload();
}

void FileSystemModel::setStatusProvider(FileStatusProvider *service)
{
    if (m_statusProvider)
        disconnect(m_statusProvider, nullptr, this, nullptr);
    m_statusProvider = service;
    if (m_statusProvider) {
        connect(m_statusProvider, &QObject::destroyed, this, [this] { m_statusProvider = nullptr; });
        connect(m_statusProvider, &FileStatusProvider::statusChanged, this, [this]() {
            if (rowCount() > 0)
                emit dataChanged(index(0), index(rowCount() - 1), {GitStatusRole, GitStatusIconRole});
        });
        m_statusProvider->setRootPath(m_rootPath);
    }
}

int FileSystemModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    if (isTrashRoot())
        return m_trashEntries.size();
    if (isRemoteRoot())
        return m_remoteEntries.size();
    return m_entries.size();
}

QVariant FileSystemModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};

    if (isTrashRoot()) {
        const QVariantMap &entry = m_trashEntries.at(index.row());

        switch (role) {
        case FileNameRole:
            return entry.value("fileName");
        case FilePathRole:
            return entry.value("filePath");
        case FileSizeRole:
            return entry.value("fileSize");
        case FileSizeTextRole:
            return entry.value("fileSizeText");
        case FileTypeRole:
            return entry.value("fileType");
        case FileModifiedRole:
            return entry.value("fileModified");
        case FileModifiedTextRole:
            return entry.value("fileModifiedText");
        case FilePermissionsRole:
            return entry.value("filePermissions");
        case IsDirRole:
            return entry.value("isDir");
        case IsSymlinkRole:
            return entry.value("isSymlink");
        case FileIconNameRole:
            return entry.value("fileIconName");
        case GitStatusRole:
        case GitStatusIconRole:
            // Trashed files aren't git-tracked, but the view delegates
            // declare these as required properties.
            return QString();
        case HasImagePreviewRole: {
            const PreviewKind kind = previewKindForEntry(
                entry.value(QStringLiteral("fileName")).toString(),
                entry.value(QStringLiteral("isDir")).toBool(),
                entry.value(QStringLiteral("mimeType")).toString());
            return kind == PreviewKind::Image;
        }
        case HasVideoPreviewRole: {
            const PreviewKind kind = previewKindForEntry(
                entry.value(QStringLiteral("fileName")).toString(),
                entry.value(QStringLiteral("isDir")).toBool(),
                entry.value(QStringLiteral("mimeType")).toString());
            return kind == PreviewKind::Video;
        }
        default:
            return {};
        }
    }

    if (isRemoteRoot()) {
        const QVariantMap &entry = m_remoteEntries.at(index.row());

        switch (role) {
        case FileNameRole:
            return entry.value(QStringLiteral("fileName"));
        case FilePathRole:
            return entry.value(QStringLiteral("filePath"));
        case FileSizeRole:
            return entry.value(QStringLiteral("fileSize"));
        case FileSizeTextRole:
            return entry.value(QStringLiteral("fileSizeText"));
        case FileTypeRole:
            return entry.value(QStringLiteral("fileType"));
        case FileModifiedRole:
            return entry.value(QStringLiteral("fileModified"));
        case FileModifiedTextRole:
            return entry.value(QStringLiteral("fileModifiedText"));
        case FilePermissionsRole:
            return entry.value(QStringLiteral("filePermissions"));
        case IsDirRole:
            return entry.value(QStringLiteral("isDir"));
        case IsSymlinkRole:
            return entry.value(QStringLiteral("isSymlink"));
        case FileIconNameRole:
            return entry.value(QStringLiteral("fileIconName"));
        case GitStatusRole:
        case GitStatusIconRole:
            // Remote files (sftp/smb/dav) aren't git-tracked, but the view
            // delegates declare these as required properties.
            return QString();
        case HasImagePreviewRole:
        case HasVideoPreviewRole:
            // No thumbnails for remote files (the thumbnailer needs local
            // file access).
            return false;
        default:
            return {};
        }
    }

    const Entry &entry = m_entries.at(index.row());

    switch (role) {
    // Path / filename / size / dir / symlink / modified are kept on the row
    // from the scan, so they don't need the lazy populate path.
    case FileNameRole:
        return entry.name;
    case FilePathRole:
        return entryPath(entry);
    case FileSizeRole:
        if (entry.isDir)
            return QVariant(-1);
        ensureStat(entry);
        return QVariant(entry.size);
    case FileModifiedRole:
        ensureStat(entry);
        return entry.modifiedMs == kNoTime ? QDateTime()
                                           : QDateTime::fromMSecsSinceEpoch(entry.modifiedMs);
    case IsDirRole:
        return entry.isDir;
    case IsSymlinkRole:
        return entry.isSymLink;
    case FileSizeTextRole:
        ensurePopulated(entry);
        return detailsOf(entry).sizeText;
    case FileTypeRole:
        ensurePopulated(entry);
        return detailsOf(entry).fileType;
    case FileModifiedTextRole:
        ensurePopulated(entry);
        return detailsOf(entry).modifiedText;
    case FilePermissionsRole:
        ensurePopulated(entry);
        return detailsOf(entry).permissionsText;
    case FileOwnerRole:
        ensurePopulated(entry);
        return detailsOf(entry).owner;
    case FileGroupRole:
        ensurePopulated(entry);
        return detailsOf(entry).group;
    case FileCreatedTextRole:
        ensurePopulated(entry);
        return detailsOf(entry).createdText;
    case FileAccessedTextRole:
        ensurePopulated(entry);
        return detailsOf(entry).accessedText;
    case FileExtensionRole:
        return entry.isDir ? QString() : QFileInfo(entry.name).suffix();
    case MimeTypeRole: {
        Details &details = detailsOf(entry);
        if (details.mimeType.isEmpty())
            details.mimeType = mimeTypeForFile(entryPath(entry)).name();
        return details.mimeType;
    }
    case SymlinkTargetRole:
        return entry.isSymLink ? QFileInfo(entryPath(entry)).symLinkTarget() : QString();
    case FileIconNameRole:
        ensurePopulated(entry);
        return detailsOf(entry).iconName;
    case HasImagePreviewRole:
        ensurePopulated(entry);
        return detailsOf(entry).hasImagePreview;
    case HasVideoPreviewRole:
        ensurePopulated(entry);
        return detailsOf(entry).hasVideoPreview;
    case HasPdfPreviewRole:
        ensurePopulated(entry);
        return detailsOf(entry).hasPdfPreview;
    case GitStatusRole:
        return m_statusProvider ? m_statusProvider->statusForPath(entryPath(entry)) : QString();
    case GitStatusIconRole: {
        if (!m_statusProvider)
            return QString();
        const QString st = m_statusProvider->statusForPath(entryPath(entry));
        if (st == "modified")   return QStringLiteral("git-modified");
        if (st == "staged")     return QStringLiteral("git-staged");
        if (st == "untracked")  return QStringLiteral("git-untracked");
        if (st == "deleted")    return QStringLiteral("git-deleted");
        if (st == "renamed")    return QStringLiteral("git-renamed");
        if (st == "conflicted") return QStringLiteral("git-conflicted");
        if (st == "ignored")    return QStringLiteral("git-ignored");
        if (st == "dirty")      return QStringLiteral("git-dirty");
        return QString();
    }
    default:
        return {};
    }
}

QHash<int, QByteArray> FileSystemModel::roleNames() const
{
    return {
        {FileNameRole,         "fileName"},
        {FilePathRole,         "filePath"},
        {FileSizeRole,         "fileSize"},
        {FileSizeTextRole,     "fileSizeText"},
        {FileTypeRole,         "fileType"},
        {FileModifiedRole,     "fileModified"},
        {FileModifiedTextRole, "fileModifiedText"},
        {FilePermissionsRole,  "filePermissions"},
        {IsDirRole,            "isDir"},
        {IsSymlinkRole,        "isSymlink"},
        {FileIconNameRole,     "fileIconName"},
        {GitStatusRole,        "gitStatus"},
        {GitStatusIconRole,    "gitStatusIcon"},
        {HasImagePreviewRole,  "hasImagePreview"},
        {HasVideoPreviewRole,  "hasVideoPreview"},
        {HasPdfPreviewRole,    "hasPdfPreview"},
        {FileOwnerRole,        "fileOwner"},
        {FileGroupRole,        "fileGroup"},
        {FileCreatedTextRole,  "fileCreatedText"},
        {FileAccessedTextRole, "fileAccessedText"},
        {FileExtensionRole,    "fileExtension"},
        {MimeTypeRole,         "mimeType"},
        {SymlinkTargetRole,    "symlinkTarget"},
    };
}

QString FileSystemModel::rootPath() const { return m_rootPath; }
bool FileSystemModel::showHidden() const { return m_showHidden; }
int FileSystemModel::fileCount() const { return m_fileCount; }
int FileSystemModel::folderCount() const { return m_folderCount; }

bool FileSystemModel::isLoading() const { return m_isLoading; }

void FileSystemModel::setIsLoading(bool loading)
{
    if (m_isLoading == loading)
        return;
    m_isLoading = loading;
    emit isLoadingChanged();
}

void FileSystemModel::setLoadError(int error)
{
    QString message;
    if (error == EACCES || error == EPERM)
        message = tr("You don't have permission to view this folder");
    else if (error)
        message = QString::fromLocal8Bit(std::strerror(error));
    if (m_loadError == message)
        return;
    m_loadError = message;
    emit loadErrorChanged();
}

bool FileSystemModel::isTrashRoot() const
{
    return isTrashUri(m_rootPath);
}

bool FileSystemModel::isRemoteRoot() const
{
    return m_networkMount || isRemoteUri(m_rootPath);
}

QStorageInfo FileSystemModel::rootStorage() const
{
    // Trash and remote mounts would report the host's own disk, which says
    // nothing about the listing in front of the user, so report nothing.
    if (m_rootPath.isEmpty() || isTrashRoot() || isRemoteRoot())
        return {};
    if (!QFileInfo(m_rootPath).isDir())
        return {};
    return QStorageInfo(m_rootPath);
}

// Nothing is cached: this is a statfs(2) behind a getter the status bar reads
// once per listing change, so there is no staleness to manage either.
qint64 FileSystemModel::diskFree() const
{
    const QStorageInfo storage = rootStorage();
    return storage.isValid() && storage.isReady() ? storage.bytesAvailable() : -1;
}

qint64 FileSystemModel::diskTotal() const
{
    const QStorageInfo storage = rootStorage();
    return storage.isValid() && storage.isReady() ? storage.bytesTotal() : -1;
}

void FileSystemModel::setRootPath(const QString &path)
{
    const QString normalizedPath = normalizeLocation(path);
    if (m_rootPath == normalizedPath)
        return;

    // Stop watching old directory
    if (!m_rootPath.isEmpty() && !isTrashRoot() && !isRemoteRoot())
        m_watcher.removePath(m_rootPath);

    m_rootPath = normalizedPath;
    // Use the bounded gio subprocess for network-backed local directories.
    // No inotify, statfs or synchronous row metadata on an offline mount.
    m_networkMount = m_rootPath.startsWith('/') && NetworkMounts().contains(m_rootPath);
    m_entryPrefix = QDir(m_rootPath).absolutePath();
    if (!m_entryPrefix.endsWith(QLatin1Char('/')))
        m_entryPrefix += QLatin1Char('/');

    // Watch new directory
    if (!m_rootPath.isEmpty() && !isTrashRoot() && !isRemoteRoot())
        m_watcher.addPath(m_rootPath);

    reload();
    if (m_statusProvider)
        m_statusProvider->setRootPath(m_rootPath);
    emit rootPathChanged();
}

void FileSystemModel::setShowHidden(bool show)
{
    if (m_showHidden == show)
        return;
    m_showHidden = show;
    if (!m_rootPath.isEmpty())
        reload();
    emit showHiddenChanged();
}

void FileSystemModel::setHiddenLast(bool last)
{
    if (m_hiddenLast == last)
        return;
    m_hiddenLast = last;
    if (!m_rootPath.isEmpty())
        reload();
}

void FileSystemModel::sortByColumn(const QString &column, bool ascending)
{
    if (m_sortColumn == column && m_sortAscending == ascending)
        return;

    m_sortColumn = column;
    m_sortAscending = ascending;

    QDir::SortFlags flags = QDir::DirsFirst | QDir::IgnoreCase;
    if (column == "name")
        flags |= QDir::Name;
    else if (column == "size")
        flags |= QDir::Size;
    else if (column == "modified")
        flags |= QDir::Time;
    else if (column == "type")
        flags |= QDir::Type;
    else
        flags |= QDir::Name;

    if (!ascending)
        flags |= QDir::Reversed;

    m_sortFlags = flags;
    reload();
}

void FileSystemModel::refresh()
{
    if (isTrashRoot()) {
        reload();
        return;
    }

    if (isRemoteRoot()) {
        reload();
        return;
    }

    // Local refresh triggered by QFileSystemWatcher or user action: keep
    // existing rows visible and diff the new scan against them so small
    // edits don't force a full reset.
    scheduleLocalReload(/*tryDiff=*/true);
}

QString FileSystemModel::filePath(int row) const
{
    if (row < 0 || row >= rowCount())
        return {};

    if (isTrashRoot())
        return m_trashEntries.at(row).value("filePath").toString();

    if (isRemoteRoot())
        return m_remoteEntries.at(row).value(QStringLiteral("filePath")).toString();

    return entryPath(m_entries.at(row));
}

bool FileSystemModel::isDir(int row) const
{
    if (row < 0 || row >= rowCount())
        return false;

    if (isTrashRoot())
        return m_trashEntries.at(row).value("isDir").toBool();

    if (isRemoteRoot())
        return m_remoteEntries.at(row).value(QStringLiteral("isDir")).toBool();

    return m_entries.at(row).isDir;
}

QString FileSystemModel::fileName(int row) const
{
    if (row < 0 || row >= rowCount())
        return {};

    if (isTrashRoot())
        return m_trashEntries.at(row).value("fileName").toString();

    if (isRemoteRoot())
        return m_remoteEntries.at(row).value(QStringLiteral("fileName")).toString();

    return m_entries.at(row).name;
}

void FileSystemModel::reload()
{
    setIsLoading(true);
    cancelRemoteReload();
    ++m_remoteReloadGeneration;
    // A folder scan still in flight belongs to the previous root; Trash and
    // remote roots never start one of their own to supersede it.
    ++m_localReloadGeneration;

    if (isTrashRoot()) {
        // Trash scan runs gio synchronously already; wrap in the reset.
        setLoadError(0);
        beginResetModel();
        m_entries.clear();
        m_remoteEntries.clear();
        m_trashEntries.clear();
        m_fileCount = 0;
        m_folderCount = 0;
        reloadTrash();
        endResetModel();
        emit countsChanged();
        setIsLoading(false);
        return;
    }

    if (isRemoteRoot()) {
        // Remote: clear existing rows first so the old dir disappears,
        // then fire the async gio process. reloadRemote() / applyRemoteReload
        // own their own model-reset around the result.
        beginResetModel();
        m_entries.clear();
        m_remoteEntries.clear();
        m_trashEntries.clear();
        m_fileCount = 0;
        m_folderCount = 0;
        endResetModel();
        emit countsChanged();
        reloadRemote();
        return;
    }

    // Local: clear existing rows immediately so old directory's contents
    // vanish the moment the user navigates; the async scan will repopulate
    // via applyLocalReload() which runs its own begin/endResetModel.
    beginResetModel();
    m_entries.clear();
    m_remoteEntries.clear();
    m_trashEntries.clear();
    m_fileCount = 0;
    m_folderCount = 0;
    endResetModel();
    emit countsChanged();

    reloadLocal();
}

void FileSystemModel::reloadLocal()
{
    scheduleLocalReload(/*tryDiff=*/false);
}

// QFileInfo::suffix() without the QFileInfo: everything after the last dot,
// and nothing for a name that only starts with one (".bashrc").
static QString suffixOf(const QString &name)
{
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot > 0 ? name.mid(dot + 1) : QString();
}

FileSystemModel::LocalReloadResult FileSystemModel::scanLocalEntries(
    quint64 generation, const QString &rootPath, bool showHidden,
    QDir::SortFlags sortFlags, bool hiddenLast)
{
    LocalReloadResult result;
    result.generation = generation;
    if (rootPath.isEmpty())
        return result;

    const int sortBy = sortFlags & QDir::SortByMask;
    const bool wantStat = sortBy == QDir::Size || sortBy == QDir::Time;
    result.entries = readLocalEntries(rootPath, showHidden, wantStat, &result.error);
    sortEntries(result.entries, sortFlags, hiddenLast);
    return result;
}

// Reads the directory itself instead of asking QDir for a QFileInfo per entry
// (~15 ms for 10,000 of them). Everything a row needs up front is in the
// dirent already: the name, and on every filesystem this runs on the type.
// stat() is only for what the dirent cannot answer - a symlink, whose
// dir-ness follows its target the way QFileInfo::isDir() does, an entry on a
// filesystem that reports DT_UNKNOWN, and every entry when the listing is
// ordered by size or time.
QList<FileSystemModel::Entry> FileSystemModel::readLocalEntries(const QString &rootPath,
                                                                bool showHidden, bool wantStat,
                                                                int *error)
{
    QList<Entry> entries;
    const QByteArray nativeRoot = QFile::encodeName(rootPath);
    DIR *dir = ::opendir(nativeRoot.constData());
    if (!dir) {
        if (error)
            *error = errno;
        return entries;
    }

    QByteArray path = nativeRoot;
    if (!path.endsWith('/'))
        path += '/';
    const qsizetype prefix = path.size();

    while (struct dirent *e = ::readdir(dir)) {
        const char *name = e->d_name;
        if (name[0] == '.') {
            if (name[1] == '\0' || (name[1] == '.' && name[2] == '\0'))
                continue;   // "." and ".."
            if (!showHidden)
                continue;
        }

        bool isLink = e->d_type == DT_LNK;
        bool isDir = e->d_type == DT_DIR;
        bool isRegular = e->d_type == DT_REG;
        struct stat st;
        bool statted = false;
        if (isLink || wantStat || e->d_type == DT_UNKNOWN) {
            path.truncate(prefix);
            path += name;
            statted = ::stat(path.constData(), &st) == 0;   // follows symlinks
            if (e->d_type == DT_UNKNOWN) {
                struct stat linkStat;
                isLink = ::lstat(path.constData(), &linkStat) == 0 && S_ISLNK(linkStat.st_mode);
            }
            isDir = statted && S_ISDIR(st.st_mode);
            isRegular = statted && S_ISREG(st.st_mode);
        }
        // What QDir::AllEntries keeps: directories and regular files, through
        // symlinks. Fifos, sockets, devices and broken links are not listed.
        if (!isDir && !isRegular)
            continue;

        Entry entry;
        entry.name = QFile::decodeName(name);
        entry.isDir = isDir;
        entry.isSymLink = isLink;
        if (wantStat && statted) {
            entry.size = isDir ? 0 : st.st_size;
            entry.modifiedMs = qint64(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
            entry.statted = true;
        }
        entries.append(std::move(entry));
    }
    ::closedir(dir);
    return entries;
}

// Mirrors QDir's own ordering: directories first when asked, size largest
// first, time newest first, ties broken by name, and Reversed flipping
// everything but the dirs-first rule. hiddenLast puts dotfiles after the
// rest of their group (folders or files), also regardless of Reversed.
void FileSystemModel::sortEntries(QList<Entry> &entries, QDir::SortFlags flags, bool hiddenLast)
{
    const int sortBy = flags & QDir::SortByMask;
    if (sortBy == QDir::Unsorted)
        return;

    QCollator collator = nameCollator();
    const bool dirsFirst = flags & QDir::DirsFirst;
    const bool byType = flags & QDir::Type;
    const bool reversed = flags & QDir::Reversed;

    // One collation key per entry, not one collator.compare() per comparison:
    // sorting 10,000 names takes ~120,000 comparisons, and an ICU comparison
    // costs far more than a memcmp of keys computed once (19 ms -> 4 ms).
    struct Keyed {
        QCollatorSortKey name;
        QCollatorSortKey type;
        int index;
    };
    QList<Keyed> keys;
    keys.reserve(entries.size());
    for (int i = 0; i < entries.size(); ++i) {
        const QString &name = entries.at(i).name;
        keys.append({collator.sortKey(name),
                     collator.sortKey(byType ? suffixOf(name) : QString()),
                     i});
    }

    std::stable_sort(keys.begin(), keys.end(), [&](const Keyed &a, const Keyed &b) {
        const Entry &ea = entries.at(a.index);
        const Entry &eb = entries.at(b.index);
        if (dirsFirst && ea.isDir != eb.isDir)
            return ea.isDir;
        if (hiddenLast) {
            const bool ha = ea.name.startsWith(QLatin1Char('.'));
            if (ha != eb.name.startsWith(QLatin1Char('.')))
                return !ha;
        }
        int c = 0;
        if (sortBy == QDir::Size)
            c = ea.size == eb.size ? 0 : (ea.size > eb.size ? -1 : 1);
        else if (sortBy == QDir::Time)
            c = ea.modifiedMs == eb.modifiedMs ? 0 : (ea.modifiedMs > eb.modifiedMs ? -1 : 1);
        else if (byType)
            c = a.type.compare(b.type);
        if (c == 0)
            c = a.name.compare(b.name);
        return reversed ? c > 0 : c < 0;
    });

    QList<Entry> sorted;
    sorted.reserve(entries.size());
    for (const Keyed &k : std::as_const(keys))
        sorted.append(std::move(entries[k.index]));
    entries = std::move(sorted);
}

void FileSystemModel::scheduleLocalReload(bool tryDiff)
{
    setIsLoading(true);
    const quint64 gen = ++m_localReloadGeneration;
    m_localReloadTryDiff = tryDiff;

    if (m_synchronousReload) {
        // Test mode: run scan inline so rowCount is correct before the
        // caller moves on.
        applyLocalReload(scanLocalEntries(gen, m_rootPath, m_showHidden, m_sortFlags, m_hiddenLast),
                         tryDiff);
        return;
    }

    if (!m_localReloadWatcher) {
        m_localReloadWatcher = new QFutureWatcher<LocalReloadResult>(this);
        connect(m_localReloadWatcher, &QFutureWatcherBase::finished, this, [this]() {
            if (!m_localReloadWatcher)
                return;
            // takeResult, not result(): result() hands back a copy and the
            // future keeps its own until the next scan, so the entry list
            // was held twice and the first write to m_entries detached it
            // into a second full copy (2.4 MB per 10k files).
            applyLocalReload(m_localReloadWatcher->future().takeResult(), m_localReloadTryDiff);
        });
    }

    auto future = QtConcurrent::run(&FileSystemModel::scanLocalEntries,
                                    gen, m_rootPath, m_showHidden, m_sortFlags, m_hiddenLast);
    m_localReloadWatcher->setFuture(future);
}

void FileSystemModel::cancelLocalReload()
{
    if (!m_localReloadWatcher)
        return;
    m_localReloadWatcher->disconnect(this);
    m_localReloadWatcher->waitForFinished();
    setIsLoading(false);
}

void FileSystemModel::applyLocalReload(LocalReloadResult result, bool tryDiff)
{
    // Drop stale results — the user already navigated elsewhere and a newer
    // scan has been dispatched; whatever came back is for a path we no
    // longer care about.
    if (result.generation != m_localReloadGeneration)
        return;

    setLoadError(result.error);

    if (tryDiff && applyLocalDiff(result.entries)) {
        setIsLoading(false);
        return;
    }

    beginResetModel();
    m_entries = std::move(result.entries);
    m_trashEntries.clear();
    updateLocalCounts();
    endResetModel();
    emit countsChanged();
    setIsLoading(false);
}

void FileSystemModel::reloadRemote()
{
    setLoadError(0);
    if (m_rootPath.isEmpty()) {
        m_fileCount = 0;
        m_folderCount = 0;
        return;
    }

    setIsLoading(true);

    startRemoteList(m_rootPath, m_remoteReloadGeneration, false);
}

// Share paths (smb://host/share/) need a gvfs mount before `gio list` can
// enumerate them, so a failed list mounts the location and lists once more.
// Already-mounted paths never pay for the extra process.
void FileSystemModel::startRemoteMount(const QString &rootPath, int generation)
{
    auto *mountProc = new QProcess(this);
    m_remoteReloadProcess = mountProc;
    // Without keyring credentials gio mount prompts on stdin; EOF makes it
    // give up at once instead of waiting for the kill timer.
    mountProc->setStandardInputFile(QProcess::nullDevice());
    connect(mountProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, mountProc, generation, rootPath](int, QProcess::ExitStatus) {
        mountProc->deleteLater();
        if (mountProc != m_remoteReloadProcess || generation != m_remoteReloadGeneration)
            return;
        m_remoteReloadProcess = nullptr;
        startRemoteList(rootPath, generation, true);
    });
    startHostToolProcess(mountProc, QStringLiteral("gio"),
                         {QStringLiteral("mount"), gioLocationArg(rootPath)});
    QTimer::singleShot(10000, this, [this, mountProc, generation]() {
        if (mountProc == m_remoteReloadProcess && generation == m_remoteReloadGeneration) {
            cancelRemoteReload();
            setLoadError(ETIMEDOUT);
        }
    });
}

void FileSystemModel::startRemoteList(const QString &rootPath, int generation, bool afterMount)
{
    QStringList args = {
        QStringLiteral("list"),
        QStringLiteral("-l"),
        QStringLiteral("-u"),
        QStringLiteral("-a"),
        QStringLiteral("standard::display-name,standard::content-type,time::modified,unix::mode,standard::is-symlink,standard::symlink-target,standard::target-uri")
    };
    if (m_showHidden)
        args.append(QStringLiteral("-h"));
    args.append(gioLocationArg(rootPath));

    auto *process = new QProcess(this);
    m_remoteReloadProcess = process;

    connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [this, process, generation, rootPath, afterMount](int exitCode, QProcess::ExitStatus status) {
        if (process != m_remoteReloadProcess || generation != m_remoteReloadGeneration) {
            process->deleteLater();
            return;
        }

        // A crash or the timeout kill is not a missing mount; retrying would
        // only double the wait.
        if (exitCode != 0 && status == QProcess::NormalExit && !afterMount && !m_networkMount) {
            process->deleteLater();
            m_remoteReloadProcess = nullptr;
            startRemoteMount(rootPath, generation);
            return;
        }

        const QByteArray output = exitCode == 0 ? process->readAllStandardOutput() : QByteArray();
        m_remoteReloadProcess = nullptr;
        process->deleteLater();

        if (status != QProcess::NormalExit || exitCode != 0) {
            setLoadError(status == QProcess::NormalExit ? EIO : ETIMEDOUT);
            setIsLoading(false);
            return;
        }

        applyRemoteReload(rootPath, output);
    });

    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && process == m_remoteReloadProcess) {
            m_remoteReloadProcess = nullptr;
            process->deleteLater();
            setLoadError(EIO);
            setIsLoading(false);
        }
    });
    startHostToolProcess(process, QStringLiteral("gio"), args);
    QTimer::singleShot(m_networkMount ? 30000 : 8000, this, [this, process, generation]() {
        if (process == m_remoteReloadProcess && generation == m_remoteReloadGeneration) {
            cancelRemoteReload();
            setLoadError(ETIMEDOUT);
        }
    });
}

void FileSystemModel::cancelRemoteReload()
{
    if (!m_remoteReloadProcess)
        return;

    auto *process = m_remoteReloadProcess;
    m_remoteReloadProcess = nullptr;
    process->disconnect(this);
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
    } else {
        // Destruction waits for exit, even if the kernel has not yet
        // delivered SIGKILL to a process blocked in filesystem I/O.
        process->setParent(nullptr);
        connect(process, &QProcess::finished, process, &QObject::deleteLater);
        process->kill();
    }
    setIsLoading(false);
}

void FileSystemModel::applyRemoteReload(const QString &rootPath, const QByteArray &output)
{
    if (rootPath != m_rootPath || !isRemoteRoot())
        return;

    QList<QVariantMap> entries;
    const QStringList lines = QString::fromUtf8(output).split('\n', Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QVariantMap entry = buildRemoteEntryFromLine(line);
        if (!entry.isEmpty())
            entries.append(entry);
    }

    const QString afcDocumentsUri = afcDocumentsUriFor(m_rootPath);
    if (!afcDocumentsUri.isEmpty()) {
        bool alreadyPresent = false;
        for (const QVariantMap &entry : std::as_const(entries)) {
            if (entry.value(QStringLiteral("filePath")).toString() == afcDocumentsUri) {
                alreadyPresent = true;
                break;
            }
        }

        if (!alreadyPresent) {
            QVariantMap entry;
            entry[QStringLiteral("fileName")] = QStringLiteral("Apps");
            entry[QStringLiteral("filePath")] = afcDocumentsUri;
            entry[QStringLiteral("fileSize")] = QVariant(qint64(-1));
            entry[QStringLiteral("fileSizeText")] = QString();
            entry[QStringLiteral("fileType")] = QStringLiteral("folder");
            entry[QStringLiteral("fileModified")] = QDateTime();
            entry[QStringLiteral("fileModifiedText")] = QString();
            entry[QStringLiteral("filePermissions")] = QString();
            entry[QStringLiteral("isDir")] = true;
            entry[QStringLiteral("isSymlink")] = false;
            entry[QStringLiteral("fileIconName")] = QStringLiteral("folder");
            entry[QStringLiteral("mimeType")] = QStringLiteral("inode/directory");
            entry[QStringLiteral("symlinkTarget")] = QString();
            entries.prepend(entry);
        }
    }

    QCollator collator = nameCollator();
    std::sort(entries.begin(), entries.end(), [this, &collator](const QVariantMap &lhs, const QVariantMap &rhs) {
        const bool lhsDir = lhs.value(QStringLiteral("isDir")).toBool();
        const bool rhsDir = rhs.value(QStringLiteral("isDir")).toBool();
        if (lhsDir != rhsDir)
            return lhsDir > rhsDir;
        if (m_hiddenLast) {
            const bool lhsHidden = lhs.value(QStringLiteral("fileName")).toString().startsWith(QLatin1Char('.'));
            if (lhsHidden != rhs.value(QStringLiteral("fileName")).toString().startsWith(QLatin1Char('.')))
                return !lhsHidden;
        }

        int comparison = 0;
        if (m_sortColumn == QStringLiteral("size")) {
            const qint64 leftSize = lhs.value(QStringLiteral("fileSize")).toLongLong();
            const qint64 rightSize = rhs.value(QStringLiteral("fileSize")).toLongLong();
            comparison = (leftSize < rightSize) ? -1 : (leftSize > rightSize ? 1 : 0);
        } else if (m_sortColumn == QStringLiteral("modified")) {
            const QDateTime leftModified = lhs.value(QStringLiteral("fileModified")).toDateTime();
            const QDateTime rightModified = rhs.value(QStringLiteral("fileModified")).toDateTime();
            comparison = (leftModified < rightModified) ? -1 : (leftModified > rightModified ? 1 : 0);
        } else if (m_sortColumn == QStringLiteral("type")) {
            comparison = collator.compare(lhs.value(QStringLiteral("fileType")).toString(),
                                          rhs.value(QStringLiteral("fileType")).toString());
        } else {
            comparison = collator.compare(lhs.value(QStringLiteral("fileName")).toString(),
                                          rhs.value(QStringLiteral("fileName")).toString());
        }

        return m_sortAscending ? comparison < 0 : comparison > 0;
    });

    int files = 0;
    int folders = 0;
    for (const auto &entry : std::as_const(entries)) {
        if (entry.value(QStringLiteral("isDir")).toBool())
            ++folders;
        else
            ++files;
    }

    beginResetModel();
    m_remoteEntries = std::move(entries);
    m_fileCount = files;
    m_folderCount = folders;
    endResetModel();
    emit countsChanged();
    setIsLoading(false);
}

QList<FileSystemModel::Entry> FileSystemModel::currentLocalEntries() const
{
    // Same listing the worker produces, on the calling thread. Only the
    // syscall + QFileInfo construction: derived fields (icon name,
    // mime-backed type, locale-formatted date, permission text) populate
    // lazily on first data() request for each row.
    return scanLocalEntries(m_localReloadGeneration, m_rootPath, m_showHidden, m_sortFlags, m_hiddenLast).entries;
}

FileSystemModel::Entry FileSystemModel::entryFromInfo(const QFileInfo &info, bool statted)
{
    Entry entry;
    entry.name = info.fileName();
    entry.isDir = info.isDir();
    entry.isSymLink = info.isSymLink();
    if (statted) {
        entry.size = entry.isDir ? 0 : info.size();
        const QDateTime modified = info.lastModified();
        entry.modifiedMs = modified.isValid() ? modified.toMSecsSinceEpoch() : kNoTime;
        entry.statted = true;
    }
    return entry;
}

void FileSystemModel::ensureStat(const Entry &entry, const QFileInfo &info) const
{
    if (entry.statted)
        return;
    entry.size = entry.isDir ? 0 : info.size();
    const QDateTime modified = info.lastModified();
    entry.modifiedMs = modified.isValid() ? modified.toMSecsSinceEpoch() : kNoTime;
    entry.statted = true;
}

void FileSystemModel::ensureStat(const Entry &entry) const
{
    if (!entry.statted)
        ensureStat(entry, QFileInfo(entryPath(entry)));
}

FileSystemModel::Details &FileSystemModel::detailsOf(const Entry &entry) const
{
    if (!entry.details)
        entry.details = std::make_shared<Details>();
    return *entry.details;
}

void FileSystemModel::ensurePopulated(const Entry &entry) const
{
    Details &details = detailsOf(entry);
    if (details.populated)
        return;
    const bool isDir = entry.isDir;
    const QString absPath = entryPath(entry);
    // One MIME lookup feeds the icon, the type column and the preview kind;
    // each used to run its own, and MatchDefault stats the file every time.
    if (!isDir && details.mimeType.isEmpty())
        details.mimeType = mimeTypeForFile(absPath).name();
    const QString &mimeName = details.mimeType;
    const QLocale locale;
    // One stat for the columns the row does not carry, only for rows that
    // are actually shown.
    const QFileInfo info(absPath);
    ensureStat(entry, info);
    details.iconName = iconNameForEntry(absPath, isDir, mimeName);
    details.fileType = fileTypeForEntry(absPath, isDir, mimeName);
    details.sizeText = isDir ? QString() : formattedSize(entry.size);
    details.modifiedText = entry.modifiedMs == kNoTime
        ? QString()
        : locale.toString(QDateTime::fromMSecsSinceEpoch(entry.modifiedMs), QLocale::ShortFormat);

    const bool isRemote = isCloudMountPath(absPath);

    if (isRemote) {
        // A FUSE mount reports the mounting user for every entry and stats
        // cost a round trip, so none of this is worth fetching. Leave it
        // blank the way trash entries do rather than invent plausible values.
        details.permissionsText = QString();
        details.owner = QString();
        details.group = QString();
        details.createdText = QString();
        details.accessedText = QString();
    } else {
        details.permissionsText = permissionsString(info);
        details.owner = cachedIdName(info, false);
        details.group = cachedIdName(info, true);
        details.createdText = locale.toString(info.birthTime(), QLocale::ShortFormat);
        details.accessedText = locale.toString(info.lastRead(), QLocale::ShortFormat);
    }

    const PreviewKind kind = previewKindForEntry(absPath, isDir, mimeName);
    details.hasImagePreview = kind == PreviewKind::Image;
    details.hasVideoPreview = kind == PreviewKind::Video;
    details.hasPdfPreview = kind == PreviewKind::Pdf;
    details.populated = true;
}

void FileSystemModel::updateLocalCounts()
{
    int files = 0;
    int folders = 0;
    for (const Entry &entry : m_entries) {
        if (entry.isDir)
            ++folders;
        else
            ++files;
    }
    m_fileCount = files;
    m_folderCount = folders;
}

bool FileSystemModel::applyLocalDiff(const QList<Entry> &newEntries)
{
    const int oldCount = m_entries.size();
    const int newCount = newEntries.size();

    // Both lists are listings of m_rootPath, so the name identifies a row.
    auto pathAt = [](const QList<Entry> &list, int row) -> const QString & {
        return list.at(row).name;
    };

    if (newCount == oldCount + 1) {
        int insertRow = 0;
        while (insertRow < oldCount
               && pathAt(m_entries, insertRow) == pathAt(newEntries, insertRow)) {
            ++insertRow;
        }

        bool matches = true;
        for (int oldRow = insertRow, newRow = insertRow + 1; oldRow < oldCount; ++oldRow, ++newRow) {
            if (pathAt(m_entries, oldRow) != pathAt(newEntries, newRow)) {
                matches = false;
                break;
            }
        }

        if (matches) {
            beginInsertRows({}, insertRow, insertRow);
            m_entries.insert(insertRow, newEntries.at(insertRow));
            endInsertRows();
            updateLocalCounts();
            emit countsChanged();
            return true;
        }
    }

    if (newCount + 1 == oldCount) {
        int removeRow = 0;
        while (removeRow < newCount
               && pathAt(m_entries, removeRow) == pathAt(newEntries, removeRow)) {
            ++removeRow;
        }

        bool matches = true;
        for (int oldRow = removeRow + 1, newRow = removeRow; newRow < newCount; ++oldRow, ++newRow) {
            if (pathAt(m_entries, oldRow) != pathAt(newEntries, newRow)) {
                matches = false;
                break;
            }
        }

        if (matches) {
            beginRemoveRows({}, removeRow, removeRow);
            m_entries.removeAt(removeRow);
            endRemoveRows();
            updateLocalCounts();
            emit countsChanged();
            return true;
        }
    }

    if (newCount == oldCount) {
        bool sameOrder = true;
        for (int row = 0; row < newCount; ++row) {
            if (pathAt(m_entries, row) != pathAt(newEntries, row)) {
                sameOrder = false;
                break;
            }
        }

        if (sameOrder) {
            m_entries = newEntries;
            updateLocalCounts();
            if (newCount > 0) {
                static const QVector<int> changedRoles = {
                    FileSizeRole, FileSizeTextRole,
                    FileModifiedRole, FileModifiedTextRole,
                    FilePermissionsRole,
                    HasImagePreviewRole, HasVideoPreviewRole,
                };
                emit dataChanged(index(0, 0), index(newCount - 1, 0), changedRoles);
            }
            emit countsChanged();
            return true;
        }
    }

    return false;
}

void FileSystemModel::reloadTrash()
{
    if (m_rootPath.isEmpty()) {
        m_fileCount = 0;
        m_folderCount = 0;
        return;
    }

    // Read the trash directories directly rather than asking gvfs for a
    // trash:// listing. gvfs is a session daemon, so any install without one
    // (Nix without services.gvfs.enable, AppImage, Flatpak) showed an empty
    // Trash even with files sitting in ~/.local/share/Trash/files.
    // XdgTrash::scan() also covers .Trash-<uid> on other mounted volumes,
    // which the old `gio list trash:///` call did too.
    const QList<XdgTrash::Entry> found = XdgTrash::scan();
    for (const XdgTrash::Entry &source : found) {
        const QVariantMap entry = buildTrashEntryFromLocal(source);
        if (!entry.isEmpty())
            m_trashEntries.append(entry);
    }

    QCollator collator = nameCollator();
    std::sort(m_trashEntries.begin(), m_trashEntries.end(), [this, &collator](const QVariantMap &lhs, const QVariantMap &rhs) {
        const bool lhsDir = lhs.value("isDir").toBool();
        const bool rhsDir = rhs.value("isDir").toBool();
        if (lhsDir != rhsDir)
            return lhsDir > rhsDir;
        if (m_hiddenLast) {
            const bool lhsHidden = lhs.value(QStringLiteral("fileName")).toString().startsWith(QLatin1Char('.'));
            if (lhsHidden != rhs.value(QStringLiteral("fileName")).toString().startsWith(QLatin1Char('.')))
                return !lhsHidden;
        }

        int comparison = 0;
        if (m_sortColumn == "size") {
            const qint64 leftSize = lhs.value("fileSize").toLongLong();
            const qint64 rightSize = rhs.value("fileSize").toLongLong();
            comparison = (leftSize < rightSize) ? -1 : (leftSize > rightSize ? 1 : 0);
        } else if (m_sortColumn == "modified") {
            const QDateTime leftModified = lhs.value("fileModified").toDateTime();
            const QDateTime rightModified = rhs.value("fileModified").toDateTime();
            comparison = (leftModified < rightModified) ? -1 : (leftModified > rightModified ? 1 : 0);
        } else if (m_sortColumn == "type") {
            comparison = collator.compare(lhs.value("fileType").toString(), rhs.value("fileType").toString());
        } else {
            comparison = collator.compare(lhs.value("fileName").toString(), rhs.value("fileName").toString());
        }

        return m_sortAscending ? comparison < 0 : comparison > 0;
    });

    int files = 0;
    int folders = 0;
    for (const auto &entry : std::as_const(m_trashEntries)) {
        if (entry.value("isDir").toBool())
            ++folders;
        else
            ++files;
    }

    m_fileCount = files;
    m_folderCount = folders;
}

// Counted with an iterator: entryList() sorted every folder's names only
// for them to be counted.
QVariantMap FileSystemModel::countFolderItems(const QStringList &paths)
{
    QVariantMap result;
    for (const QString &path : paths) {
        if (path.isEmpty() || !QFileInfo(path).isDir())
            continue;
        int count = 0;
        QDirIterator it(path, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        while (it.hasNext()) {
            it.next();
            ++count;
        }
        result.insert(path, count);
    }
    return result;
}

// The detailed view asks for every folder row near the viewport, and each
// count is a directory read: on a cold cache or a slow disk that stalled
// scrolling (every window's, since they share the GUI thread). Count on a
// worker; the answer comes back through folderItemCountsReady.
int FileSystemModel::requestFolderItemCounts(const QStringList &paths)
{
    const int id = ++m_folderCountRequest;
    // The reply goes through the application object and checks the guard on
    // the GUI thread: the model can be destroyed (its window closed) while
    // the worker is still counting.
    QThreadPool::globalInstance()->start([paths, id, guard = QPointer<FileSystemModel>(this)]() {
        const QVariantMap counts = countFolderItems(paths);
        QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, id, counts]() {
            if (guard)
                emit guard->folderItemCountsReady(id, counts);
        }, Qt::QueuedConnection);
    });
    return id;
}

QVariantMap FileSystemModel::fileProperties(const QString &path) const
{
    const QString normalizedPath = normalizeLocation(path);
    // Trash rows carry a real path under <trash>/files rather than a trash://
    // URI, so match against the loaded entries too — otherwise a trashed item
    // falls through to the plain-file branch and loses originalPath/deletedAt.

    if (isTrashUri(normalizedPath))
        return trashFileProperties(normalizedPath);
    if (isTrashRoot()) {
        if (const QVariantMap *entry = findTrashEntry(normalizedPath))
            return buildTrashProperties(*entry);
    }

    if (isRemoteUri(normalizedPath))
        return remoteFileProperties(normalizedPath);

    const bool isRemote = isCloudMountPath(normalizedPath);

    QFileInfo info(normalizedPath);
    QVariantMap props;

    props["name"] = info.fileName();
    props["path"] = info.absoluteFilePath();
    props["parentDir"] = info.absolutePath();
    props["isDir"] = info.isDir();
    props["isSymlink"] = info.isSymLink();

    // Icon name (reuse the same mapping as data())
    props["iconName"] = iconNameForEntry(info.absoluteFilePath(), info.isDir());
    if (info.isSymLink())
        props["symlinkTarget"] = info.symLinkTarget();

    // Size
    if (info.isDir()) {
        if (isRemote) {
            props["containedItems"] = QVariant();
            props["containedFiles"] = QVariant();
            props["containedFolders"] = QVariant();
            props["contentText"] = QStringLiteral("Folder");
            props["sizeText"] = QStringLiteral("Folder");
            props["size"] = QVariant(static_cast<qint64>(-1));
        } else {
            QDir dir(normalizedPath);
            auto allEntries = dir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
            int fileCount = 0, folderCount = 0;
            for (const auto &e : allEntries) {
                if (e.isDir()) ++folderCount;
                else ++fileCount;
            }
            props["containedItems"] = allEntries.count();
            props["containedFiles"] = fileCount;
            props["containedFolders"] = folderCount;
            props["contentText"] = QString("%1 items (%2 files, %3 folders)").arg(allEntries.count()).arg(fileCount).arg(folderCount);
            props["sizeText"] = QString("%1 items").arg(allEntries.count());
            props["size"] = QVariant(static_cast<qint64>(-1));
        }
    } else {
        qint64 size = info.size();
        props["size"] = size;
        props["sizeText"] = formattedSize(size, true);
    }

    // Disk usage
    if (!isRemote) {
        QStorageInfo storage(info.absoluteFilePath());
        if (storage.isValid()) {
            qint64 total = storage.bytesTotal();
            qint64 free = storage.bytesAvailable();
            qint64 used = total - free;
            double usedPct = total > 0 ? (double)used / total : 0;
            double freePct = total > 0 ? (double)free / total : 0;

            auto fmtSize = [](qint64 s) -> QString {
                if (s < 1024) return QString("%1 B").arg(s);
                if (s < 1024LL * 1024) return QString("%1 KB").arg(s / 1024.0, 0, 'f', 1);
                if (s < 1024LL * 1024 * 1024) return QString("%1 MB").arg(s / (1024.0 * 1024.0), 0, 'f', 1);
                return QString("%1 GB").arg(s / (1024.0 * 1024.0 * 1024.0), 0, 'f', 1);
            };
            props["diskTotal"] = fmtSize(total);
            props["diskUsed"] = fmtSize(used);
            props["diskFree"] = fmtSize(free);
            props["diskUsedPercent"] = usedPct;
            props["diskUsedPctText"] = QString("%1%").arg(qRound(usedPct * 100));
            props["diskFreePctText"] = QString("%1%").arg(qRound(freePct * 100));
        }
    }

    // MIME type
    auto mime = mimeTypeForFile(info);
    props["mimeType"] = mime.name();
    props["mimeDescription"] = mime.comment();

    if (isRemote) {
        props["created"] = QString();
        props["modified"] = QLocale().toString(info.lastModified(), QLocale::LongFormat);
        props["accessed"] = QString();

        props["owner"] = QString();
        props["group"] = QString();
        props["permissions"] = QString();
        props["ownerAccess"] = 0;
        props["groupAccess"] = 0;
        props["otherAccess"] = 0;
        props["isExecutable"] = false;
        props["canEditPermissions"] = false;
    } else {
        // Timestamps
        props["created"] = QLocale().toString(info.birthTime(), QLocale::LongFormat);
        props["modified"] = QLocale().toString(info.lastModified(), QLocale::LongFormat);
        props["accessed"] = QLocale().toString(info.lastRead(), QLocale::LongFormat);

        // Ownership
        props["owner"] = cachedIdName(info, false);
        props["group"] = cachedIdName(info, true);

        // Permissions string
        auto p = info.permissions();
        QString permStr;
        permStr += (p & QFile::ReadOwner)  ? 'r' : '-';
        permStr += (p & QFile::WriteOwner) ? 'w' : '-';
        permStr += (p & QFile::ExeOwner)   ? 'x' : '-';
        permStr += (p & QFile::ReadGroup)  ? 'r' : '-';
        permStr += (p & QFile::WriteGroup) ? 'w' : '-';
        permStr += (p & QFile::ExeGroup)   ? 'x' : '-';
        permStr += (p & QFile::ReadOther)  ? 'r' : '-';
        permStr += (p & QFile::WriteOther) ? 'w' : '-';
        permStr += (p & QFile::ExeOther)   ? 'x' : '-';
        props["permissions"] = permStr;

        // Per-role access index: 0=None, 1=Read only, 2=Read & Write, 3=Read & Write & Execute
        // (for dropdown selectors)
        auto accessIndex = [](bool r, bool w, bool x) -> int {
            if (r && w && x) return 3;
            if (r && w)      return 2;
            if (r)           return 1;
            return 0;
        };
        props["ownerAccess"] = accessIndex(p & QFile::ReadOwner, p & QFile::WriteOwner, p & QFile::ExeOwner);
        props["groupAccess"] = accessIndex(p & QFile::ReadGroup, p & QFile::WriteGroup, p & QFile::ExeGroup);
        props["otherAccess"] = accessIndex(p & QFile::ReadOther, p & QFile::WriteOther, p & QFile::ExeOther);
        props["isExecutable"] = bool(p & QFile::ExeOwner);
    }

    return props;
}

QVariantMap FileSystemModel::remoteFileProperties(const QString &path) const
{
    const QString normalizedPath = normalizeLocation(path);
    for (const auto &entry : m_remoteEntries) {
        if (entry.value(QStringLiteral("filePath")).toString() == normalizedPath)
            return buildRemotePropertiesFromEntry(entry);
    }

    // Not in the current listing (the listed folder itself, say): ask gio,
    // without waiting for it. That wait was up to 8 s on the GUI thread over
    // a slow link. Answer now with what the path alone says, marked pending,
    // and deliver the rest through remotePropertiesReady.
    auto *self = const_cast<FileSystemModel *>(this);
    if (!self->m_remotePropertiesPending.contains(normalizedPath)) {
        self->m_remotePropertiesPending.insert(normalizedPath);
        auto *proc = new QProcess(self);
        auto *timeout = new QTimer(proc);
        timeout->setSingleShot(true);
        connect(timeout, &QTimer::timeout, proc, [proc]() { proc->kill(); });
        connect(proc, &QProcess::finished, self, [self, proc, normalizedPath](int exitCode, QProcess::ExitStatus status) {
            self->m_remotePropertiesPending.remove(normalizedPath);
            proc->deleteLater();
            const bool ok = status == QProcess::NormalExit && exitCode == 0;
            emit self->remotePropertiesReady(normalizedPath, ok
                ? remotePropertiesFromGioInfo(normalizedPath, QString::fromUtf8(proc->readAllStandardOutput()))
                : buildFallbackRemoteProperties(normalizedPath));
        });
        proc->start(QStringLiteral("gio"), {
            QStringLiteral("info"),
            QStringLiteral("-a"),
            QStringLiteral("standard::name,standard::display-name,standard::content-type,standard::size,standard::is-symlink,standard::symlink-target,time::created,time::modified,time::access,owner::user,owner::group,unix::mode,access::can-read,access::can-write,access::can-execute"),
            gioLocationArg(normalizedPath)
        });
        timeout->start(8000);
    }

    QVariantMap props = buildFallbackRemoteProperties(normalizedPath);
    props[QStringLiteral("pending")] = true;
    return props;
}

const QVariantMap *FileSystemModel::findTrashEntry(const QString &path) const
{
    for (const auto &entry : m_trashEntries) {
        if (entry.value("filePath").toString() == path)
            return &entry;
    }
    return nullptr;
}

QVariantMap FileSystemModel::trashFileProperties(const QString &path) const
{
    if (const QVariantMap *entry = findTrashEntry(path))
        return buildTrashProperties(*entry);

    QVariantMap props;
    props["name"] = QUrl(path).fileName();
    props["path"] = path;
    props["parentDir"] = QString();
    props["isDir"] = false;
    props["isSymlink"] = false;
    props["iconName"] = iconNameForEntry(props.value("name").toString(), false);
    props["size"] = qint64(-1);
    props["sizeText"] = QString();
    props["mimeType"] = QString();
    props["mimeDescription"] = QString();
    props["created"] = QString();
    props["modified"] = QString();
    props["accessed"] = QString();
    props["owner"] = QString();
    props["group"] = QString();
    props["permissions"] = QString();
    props["ownerAccess"] = 0;
    props["groupAccess"] = 0;
    props["otherAccess"] = 0;
    props["isExecutable"] = false;
    props["canEditPermissions"] = false;
    props["isTrashItem"] = true;
    props["deleted"] = QString();
    return props;
}

// True when this binary is running inside a Flatpak sandbox.
static bool runningInFlatpak()
{
    static const bool inSandbox = QFile::exists(QStringLiteral("/.flatpak-info"));
    return inSandbox;
}

// Directories to scan for installed application .desktop files. Inside a
// Flatpak sandbox, QStandardPaths::ApplicationsLocation only sees the
// runtime + bundled apps, so we point at the host paths exposed via
// `--filesystem=host` (which mounts host /usr at /run/host/usr).
static QStringList applicationDataDirs()
{
    if (!runningInFlatpak())
        return QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);

    QStringList dirs;
    const QString home = QDir::homePath();
    dirs << home + QStringLiteral("/.local/share/applications")
         << home + QStringLiteral("/.local/share/flatpak/exports/share/applications")
         << QStringLiteral("/run/host/usr/local/share/applications")
         << QStringLiteral("/run/host/usr/share/applications")
         << QStringLiteral("/run/host/var/lib/flatpak/exports/share/applications");
    return dirs;
}

// Run a host CLI tool, transparently wrapping it in `flatpak-spawn --host`
// when we're inside a Flatpak sandbox. Returns trimmed stdout. (Default
// for timeoutMs is on the forward declaration at the top of the file.)
struct MimeResult
{
    QString output;
    QString error;
    bool missing = false;
};

static MimeResult runMimeTool(const QStringList &args, int timeoutMs)
{
    QProcess proc;
    // Set the locale on the host side of flatpak-spawn, too. env returns
    // 127 for a missing command, distinct from a rejected association.
    startHostToolProcess(&proc, QStringLiteral("env"), QStringList{"LC_ALL=C"} + args);
    if (!proc.waitForFinished(timeoutMs)) {
        const QString message = proc.errorString();
        proc.kill();
        proc.waitForFinished(500);
        return {{}, message};
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        const auto message = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        return {{}, message.isEmpty() ? FileSystemModel::tr("Application association command failed") : message,
                proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 127};
    }
    return {QString::fromUtf8(proc.readAllStandardOutput()), {}};
}

static QString mimeInfo(const QString &mimeType)
{
    const auto result = runMimeTool({"gio", "mime", mimeType}, 2000);
    if (!result.missing)
        return result.output;
    const auto id = runMimeTool({"xdg-mime", "query", "default", mimeType}, 2000).output.trimmed();
    return id.isEmpty() ? QString() : QStringLiteral("Default application: ") + id;
}

static QString desktopFileName(const QString &desktopId)
{
    // Search standard application dirs for a .desktop file
    for (const auto &dir : applicationDataDirs()) {
        QString path = dir + "/" + desktopId;
        if (QFile::exists(path))
            return path;
    }
    return {};
}

static QString readDesktopField(const QString &desktopPath, const QString &field)
{
    if (desktopPath.isEmpty())
        return {};
    QSettings desktop(desktopPath, QSettings::IniFormat);
    desktop.beginGroup("Desktop Entry");
    return desktop.value(field).toString();
}

QVariantList FileSystemModel::availableApps(const QString &mimeType) const
{
    QVariantList apps;
    if (mimeType.isEmpty())
        return apps;

    const QString output = mimeInfo(mimeType);

    // Parse "gio mime" output — registered apps appear after "Registered applications:"
    bool inRegistered = false;
    auto lines = output.split('\n');
    QSet<QString> seen;

    // Also grab the default
    QString defaultId;
    for (const auto &line : lines) {
        auto trimmed = line.trimmed();
        if (trimmed.startsWith("Default application")) {
            int colonIdx = trimmed.lastIndexOf(':');
            if (colonIdx >= 0)
                defaultId = trimmed.mid(colonIdx + 1).trimmed();
        }
        if (trimmed.startsWith("Registered applications:") || trimmed.startsWith("Recommended applications:")) {
            inRegistered = true;
            continue;
        }
        if (trimmed.isEmpty() || trimmed.startsWith("No ")) {
            inRegistered = false;
            continue;
        }
        if (inRegistered && trimmed.endsWith(".desktop") && !seen.contains(trimmed)) {
            seen.insert(trimmed);
            QString desktopId = trimmed;
            QString path = desktopFileName(desktopId);
            QString name = readDesktopField(path, "Name");
            if (name.isEmpty())
                name = desktopId.chopped(8);
            QString icon = readDesktopField(path, "Icon");

            QVariantMap app;
            app["desktopFile"] = desktopId;
            app["name"] = name;
            app["iconName"] = icon;
            app["isDefault"] = (desktopId == defaultId);
            apps.append(app);
        }
    }

    // Ensure the default app is in the list even if not registered/recommended
    if (!defaultId.isEmpty() && !seen.contains(defaultId)) {
        QString path = desktopFileName(defaultId);
        QString name = readDesktopField(path, "Name");
        if (name.isEmpty())
            name = defaultId.chopped(8);
        QString icon = readDesktopField(path, "Icon");

        QVariantMap app;
        app["desktopFile"] = defaultId;
        app["name"] = name;
        app["iconName"] = icon;
        app["isDefault"] = true;
        apps.prepend(app);
    }

    return apps;
}

static QString defaultDesktopId(const QString &mimeType)
{
    const QString firstLine = mimeInfo(mimeType).section(QLatin1Char('\n'), 0, 0);
    if (!firstLine.startsWith(QLatin1String("Default application")))
        return {};
    return firstLine.section(QLatin1Char(':'), -1).trimmed();
}

QString FileSystemModel::defaultApp(const QString &mimeType) const
{
    return defaultDesktopId(mimeType);
}

void FileSystemModel::setDefaultApp(const QString &mimeType, const QString &desktopFile)
{
    // The worker owns its subprocesses and never dereferences the model:
    // a window can be closed while the host is applying the change.
    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, mimeType, desktopFile] {
        watcher->deleteLater();
        emit defaultAppFinished(mimeType, desktopFile, watcher->result());
    });
    watcher->setFuture(QtConcurrent::run([mimeType, desktopFile]() -> QString {
        if (mimeType.isEmpty() || desktopFile.isEmpty())
            return tr("Choose an application and file type");
        auto result = runMimeTool({"gio", "mime", mimeType, desktopFile}, 3000);
        if (result.missing)
            result = runMimeTool({"xdg-mime", "default", desktopFile, mimeType}, 3000);
        if (!result.error.isEmpty())
            return tr("Could not set the default application: %1").arg(result.error);
        if (defaultDesktopId(mimeType) != desktopFile)
            return tr("The desktop still reports a different default application for %1").arg(mimeType);
        return {};
    }));
}

QVariantList FileSystemModel::allInstalledApps() const
{
    QVariantList apps;
    QSet<QString> seen;

    const auto dataDirs = applicationDataDirs();
    for (const auto &dir : dataDirs) {
        QDirIterator it(dir, {"*.desktop"}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            // Use relative path as desktop ID (e.g. "org.kde.dolphin.desktop")
            QString desktopId = QDir(dir).relativeFilePath(it.filePath());
            if (seen.contains(desktopId))
                continue;
            seen.insert(desktopId);

            QString name = readDesktopField(it.filePath(), "Name");
            if (name.isEmpty())
                continue;
            QString icon = readDesktopField(it.filePath(), "Icon");
            QString noDisplay = readDesktopField(it.filePath(), "NoDisplay");
            if (noDisplay.compare("true", Qt::CaseInsensitive) == 0)
                continue;

            QVariantMap app;
            app["desktopFile"] = desktopId;
            app["name"] = name;
            app["iconName"] = icon;
            apps.append(app);
        }
    }

    // Sort by name
    std::sort(apps.begin(), apps.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap()["name"].toString().compare(b.toMap()["name"].toString(), Qt::CaseInsensitive) < 0;
    });

    return apps;
}

bool FileSystemModel::setFilePermissions(const QString &path, int ownerAccess, int groupAccess, int otherAccess)
{
    if (isTrashUri(path) || isRemoteUri(path))
        return false;

    // accessIndex: 0=None, 1=Read only, 2=Read & Write, 3=Read & Write & Execute
    QFile::Permissions perms;

    auto applyAccess = [](int access, QFile::Permission r, QFile::Permission w, QFile::Permission x) -> QFile::Permissions {
        QFile::Permissions p;
        if (access >= 1) p |= r;
        if (access >= 2) p |= w;
        if (access >= 3) p |= x;
        return p;
    };

    perms |= applyAccess(ownerAccess, QFile::ReadOwner, QFile::WriteOwner, QFile::ExeOwner);
    perms |= applyAccess(groupAccess, QFile::ReadGroup, QFile::WriteGroup, QFile::ExeGroup);
    perms |= applyAccess(otherAccess, QFile::ReadOther, QFile::WriteOther, QFile::ExeOther);

    // Also set the User variants (Qt uses both)
    perms |= applyAccess(ownerAccess, QFile::ReadUser, QFile::WriteUser, QFile::ExeUser);

    return QFile::setPermissions(path, perms);
}

QString FileSystemModel::homePath() const
{
    return QDir::homePath();
}

// Resolves a well-known folder through the XDG user dirs so the sidebar points
// at the real directory on localised systems. Falls back to home when the key
// is unknown or the platform has nothing configured.
QString FileSystemModel::standardPath(const QString &key) const
{
    static const QHash<QString, QStandardPaths::StandardLocation> locations = {
        {QStringLiteral("desktop"), QStandardPaths::DesktopLocation},
        {QStringLiteral("documents"), QStandardPaths::DocumentsLocation},
        {QStringLiteral("downloads"), QStandardPaths::DownloadLocation},
        {QStringLiteral("music"), QStandardPaths::MusicLocation},
        {QStringLiteral("pictures"), QStandardPaths::PicturesLocation},
        {QStringLiteral("videos"), QStandardPaths::MoviesLocation},
    };

    const auto it = locations.constFind(key.toLower());
    if (it == locations.constEnd())
        return QDir::homePath();

    const QString path = QStandardPaths::writableLocation(*it);
    return path.isEmpty() ? QDir::homePath() : path;
}

QVariantList FileSystemModel::pathSuggestions(const QString &input, int limit) const
{
    QVariantList suggestions;

    const QString trimmed = input.trimmed();
    if (trimmed.isEmpty() || limit == 0)
        return suggestions;

    const bool preferTildeDisplay = trimmed == QStringLiteral("~")
        || trimmed.startsWith(QStringLiteral("~/"));

    const QString expanded = expandUserPath(trimmed);
    if (isRemoteUri(expanded) || isTrashUri(expanded) || NetworkMounts().contains(expanded))
        return suggestions;

    QString parentPath;
    QString fragment;

    if (expanded == QStringLiteral("/")) {
        parentPath = QStringLiteral("/");
    } else if (expanded.endsWith(QLatin1Char('/'))) {
        parentPath = QDir::cleanPath(expanded);
    } else {
        const int slashIndex = expanded.lastIndexOf(QLatin1Char('/'));
        if (slashIndex < 0)
            return suggestions;

        parentPath = slashIndex == 0 ? QStringLiteral("/") : expanded.left(slashIndex);
        fragment = expanded.mid(slashIndex + 1);
    }

    const QDir dir(parentPath);
    if (!dir.exists())
        return suggestions;

    QDir::Filters filters = QDir::Dirs | QDir::NoDotAndDotDot;
    if (m_showHidden || fragment.startsWith(QLatin1Char('.')))
        filters |= QDir::Hidden;

    const QString foldedFragment = fragment.toCaseFolded();
    auto matchScore = [&foldedFragment](const QString &name) -> int {
        if (foldedFragment.isEmpty())
            return 0;

        const QString foldedName = name.toCaseFolded();
        const int nameSize = static_cast<int>(foldedName.size());
        if (foldedName == foldedFragment)
            return 400000;
        if (foldedName.startsWith(foldedFragment))
            return 300000 - nameSize;

        const int substringIndex = foldedName.indexOf(foldedFragment);
        if (substringIndex >= 0)
            return 200000 - substringIndex * 100 - nameSize;

        int queryIndex = 0;
        int firstMatch = -1;
        int lastMatch = -1;
        for (int i = 0; i < foldedName.size() && queryIndex < foldedFragment.size(); ++i) {
            if (foldedName.at(i) != foldedFragment.at(queryIndex))
                continue;
            if (firstMatch < 0)
                firstMatch = i;
            lastMatch = i;
            ++queryIndex;
        }

        if (queryIndex != foldedFragment.size())
            return -1;
        return 100000 - (lastMatch - firstMatch) * 100 - nameSize;
    };

    QList<QPair<int, QFileInfo>> rankedEntries;
    const QFileInfoList entries = dir.entryInfoList(filters, QDir::Name | QDir::IgnoreCase);
    rankedEntries.reserve(entries.size());
    for (const QFileInfo &entry : entries) {
        const int score = matchScore(entry.fileName());
        if (score >= 0)
            rankedEntries.append({score, entry});
    }

    std::sort(rankedEntries.begin(), rankedEntries.end(), [](const auto &left, const auto &right) {
        if (left.first != right.first)
            return left.first > right.first;
        return QString::compare(left.second.fileName(), right.second.fileName(),
                                Qt::CaseInsensitive) < 0;
    });

    for (const auto &rankedEntry : rankedEntries) {
        const QFileInfo &entry = rankedEntry.second;
        const QString name = entry.fileName();

        QVariantMap suggestion;
        const QString absolutePath = QDir::cleanPath(entry.absoluteFilePath());
        suggestion.insert(QStringLiteral("path"), absolutePath);
        suggestion.insert(QStringLiteral("displayPath"), preferTildeDisplay ? displayPathForSuggestion(absolutePath) : absolutePath);
        suggestion.insert(QStringLiteral("name"), name);
        suggestions.append(suggestion);

        if (limit > 0 && suggestions.size() >= limit)
            break;
    }

    return suggestions;
}
