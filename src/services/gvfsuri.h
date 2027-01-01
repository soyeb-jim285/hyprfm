#pragma once

#include <QUrl>

namespace GvfsUri {
// GVfs uses the device ID as an opaque authority. A percent-encoded colon
// in it is valid for MTP but Qt rejects it as a DNS host. Parse just the
// path with a dummy host, and always send the original authority to gio.
inline bool isMtp(const QString &path)
{
    return path.startsWith(QLatin1String("mtp://"), Qt::CaseInsensitive);
}

inline QUrl forParsing(const QString &path)
{
    if (!isMtp(path))
        return QUrl(path);
    const auto slash = path.indexOf('/', 6);
    return QUrl(QStringLiteral("mtp://device") + (slash < 0 ? QStringLiteral("/") : path.mid(slash)));
}
}
