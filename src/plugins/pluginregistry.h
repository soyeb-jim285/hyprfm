#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QStringList>

// Immutable startup snapshot. Descriptors are trusted resources built into
// HyprFM. Never use an ID from the user's config to find a library or script.
class PluginRegistry
{
public:
    static PluginRegistry fromConfig(const QString &path, bool safeMode);
    PluginRegistry(const QJsonArray &descriptors, const QSet<QString> &compiled,
                   const QByteArray &config, bool safeMode);
    bool enabled(const QString &id) const { return m_active.contains(id); }
    QStringList activationOrder() const { return m_order; }
    QJsonObject report() const;

private:
    bool activate(const QString &id);
    QMap<QString, QJsonObject> m_plugins;
    QMap<QString, QString> m_reasons;
    QSet<QString> m_active, m_resolving, m_disabled, m_requested;
    QStringList m_order, m_warnings;
    QString m_profile = QStringLiteral("standard");
    bool m_safe = false;
};
