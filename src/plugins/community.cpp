#include "plugins/community.h"
#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr int maxPlugins = 32;
constexpr int maxBytes = 4096;

bool validId(const QString &id)
{
    static const QRegularExpression pattern("\\Acommunity-[a-z][a-z0-9-]{0,47}\\z");
    return pattern.match(id).hasMatch();
}

QJsonObject readManifest(const QString &path)
{
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return {};
    struct stat st{};
    QFile file;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size > maxBytes ||
        !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        ::close(fd);
        return {};
    }
    const auto bytes = file.read(maxBytes + 1);
    if (bytes.size() > maxBytes || file.error() != QFileDevice::NoError)
        return {};
    const auto obj = QJsonDocument::fromJson(bytes).object();
    static const QRegularExpression name("\\A[A-Za-z0-9][A-Za-z0-9 ._-]{0,39}\\z");
    static const QRegularExpression version("\\A[0-9]{1,5}\\.[0-9]{1,5}\\.[0-9]{1,5}\\z");
    const QStringList formats{"names", "paths", "json-names", "json-paths"};
    const auto program = obj["format"].toString();
    const bool formatter = !program.isEmpty() && program.size() <= 2048;
    if (obj.size() != 5 || obj["api"] != QJsonValue(1) || !validId(obj["id"].toString())
        || !name.match(obj["name"].toString()).hasMatch()
        || !version.match(obj["version"].toString()).hasMatch()
        || (!formatter && !formats.contains(obj["copy"].toString())))
        return {};
    return obj;
}

bool writeManifest(const QString &path, const QJsonObject &manifest)
{
    QSaveFile out(path);
    const auto bytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
    return bytes.size() <= maxBytes && out.open(QIODevice::WriteOnly)
        && out.write(bytes) == bytes.size() && out.commit();
}
}

QJsonArray Community::discover(const QString &configDir, QStringList &warnings)
{
    QJsonArray result;
    const QDir dir(configDir + "/community");
    const auto files = dir.entryList({"*.json"}, QDir::Files | QDir::NoSymLinks, QDir::Name);
    if (files.size() > maxPlugins) {
        warnings << "Too many community plugins (maximum 32)";
        return {};
    }
    for (const auto &file : files) {
        auto obj = readManifest(dir.filePath(file));
        if (obj.isEmpty() || obj["id"].toString() + ".json" != file) {
            warnings << "Ignored invalid community manifest: " + file;
            continue;
        }
        obj["community"] = true;
        if (obj.contains("format")) {
            const auto digest = QCryptographicHash::hash(QJsonDocument(obj).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256);
            obj["digest"] = QString::fromLatin1(digest.toHex());
        }
        obj["standard"] = false;
        obj["requires"] = QJsonArray{};
        obj["provides"] = QJsonArray{obj.contains("format") ? "format-names" : "selection-copy"};
        obj["scope"] = "selection";
        result.append(obj);
    }
    return result;
}

QString Community::manage(const QString &configDir, const QString &operation, const QString &argument,
                          const std::function<bool(const QString &, const QString &)> &revoke)
{
    const bool install = operation == "--install-plugin";
    const bool update = operation == "--update-plugin";
    const bool rollback = operation == "--rollback-plugin";
    if (!install && !update && !rollback && operation != "--remove-plugin")
        return "Unknown operation";
    auto obj = install || update ? readManifest(argument) : QJsonObject{};
    const auto id = install || update ? obj["id"].toString() : argument;
    if (!validId(id))
        return "Invalid plugin ID or unsupported manifest";
    QDir dir(configDir + "/community");
    if (QFileInfo(dir.path()).isSymLink() || !dir.mkpath("."))
        return "Cannot open community directory";
    QLockFile lock(dir.filePath(".lock"));
    if (!lock.tryLock(0))
        return "Community directory is busy";
    const auto path = dir.filePath(id + ".json");
    const auto previous = path + ".previous";
    const auto config = configDir + "/config.toml";
    if (QFileInfo(path).isSymLink() || QFileInfo(previous).isSymLink())
        return "Refusing symlinked manifest";
    if (install) {
        if (QFile::exists(path))
            return "Already installed; use --update-plugin";
        if (dir.entryList({"*.json"}, QDir::Files).size() >= maxPlugins)
            return "Community plugin limit reached";
        if (QFile::exists(previous) && !QFile::remove(previous))
            return "Cannot clear previous version";
    } else if (!QFile::exists(path)) {
        return "Plugin is not installed";
    } else if (rollback) {
        obj = readManifest(previous);
        if (obj["id"].toString() != id)
            return "No valid previous version";
    } else if (update) {
        const auto current = readManifest(path);
        if (current["id"].toString() != id || !writeManifest(previous, current))
            return "Cannot back up installed version";
    } else {
        if (!revoke(config, id))
            return "Cannot revoke access in config.toml";
        if (QFile::exists(previous) && !QFile::remove(previous))
            return "Cannot remove previous version";
        return QFile::remove(path) ? QString{} : QStringLiteral("Cannot remove plugin");
    }
    if ((install || obj.contains("format") || readManifest(path)["copy"] != obj["copy"]) && !revoke(config, id))
        return "Cannot clear previous access in config.toml";
    return writeManifest(path, obj) ? QString{} : QStringLiteral("Cannot save plugin");
}
