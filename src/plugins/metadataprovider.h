#pragma once
#include <QVariantMap>

class MetadataProvider
{
public:
    virtual ~MetadataProvider() = default;
    virtual QVariantMap extract(const QString &path) const = 0;
};
