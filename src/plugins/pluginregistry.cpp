#include "plugins/pluginregistry.h"
#include "plugins/community.h"
#include "third_party/toml.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>

PluginRegistry PluginRegistry::fromConfig(const QString &path, bool safeMode)
{
    QJsonArray descriptors;
    const QDir dir(QStringLiteral(":/plugins"));
    for (const auto &id : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        QFile manifest(dir.filePath(id + "/plugin.json"));
        if (!manifest.open(QIODevice::ReadOnly))
            qFatal("Missing built-in manifest: %s", qPrintable(id));
        auto descriptor = QJsonDocument::fromJson(manifest.readAll()).object();
        if (descriptor.value("id").toString() != id)
            qFatal("Invalid built-in manifest: %s", qPrintable(id));
        descriptors.append(descriptor);
    }
    const auto ids = QStringLiteral(HYPRFM_BUILTINS).split(',', Qt::SkipEmptyParts);
    QFile config(path);
    QByteArray contents;
    if (!safeMode && config.exists()) {
        if (config.open(QIODevice::ReadOnly))
            contents = config.readAll();
        else
            safeMode = true;
    }
    QSet<QString> available(ids.begin(), ids.end());
    QStringList warnings;
    if (!safeMode) {
        const auto community = Community::discover(QFileInfo(path).absolutePath(), warnings);
        for (const auto &entry : community) {
            descriptors.append(entry);
#ifndef HYPRFM_WORKERS
            if (entry.toObject().contains("format"))
                continue;
#endif
            available.insert(entry.toObject()["id"].toString());
        }
    }
    PluginRegistry registry(descriptors, available, contents, safeMode);
    registry.m_warnings.append(warnings);
    return registry;
}

PluginRegistry::PluginRegistry(const QJsonArray &descriptors, const QSet<QString> &compiled,
                               const QByteArray &config, bool safeMode)
    : m_safe(safeMode)
{
    const QRegularExpression validId(QStringLiteral("^[a-z][a-z0-9-]*$"));
    for (const auto &value : descriptors) {
        const auto entry = value.toObject();
        const auto id = entry.value("id").toString();
        if (!validId.match(id).hasMatch()) {
            m_warnings << "Invalid plugin ID: " + id;
            continue;
        }
        if (m_plugins.contains(id)) {
            m_reasons[id] = "duplicate ID";
            continue;
        }
        m_plugins.insert(id, entry);
        if (entry.value("api") != QJsonValue(1))
            m_reasons[id] = "unsupported API";
        else if (!compiled.contains(id))
            m_reasons[id] = "not built";
        else if (!entry.value("requires").isArray())
            m_reasons[id] = "invalid dependencies";
    }
    if (m_safe)
        return;

    try {
        const auto doc = toml::parse(config.toStdString());
        const auto plugins = doc["plugins"];
        if (plugins && !plugins.is_table())
            m_warnings << "Expected [plugins] table";
        if (plugins["profile"]) {
            m_profile = QString::fromStdString(plugins["profile"].value_or(std::string{}));
            if (m_profile != "minimal" && m_profile != "standard" && m_profile != "full")
                m_warnings << "Unknown plugin profile: " + m_profile;
        }
        auto readIds = [&](const char *key, QSet<QString> &dest) {
            if (!plugins[key])
                return;
            const auto *array = plugins[key].as_array();
            if (!array) {
                m_warnings << QStringLiteral("Expected an array: plugins.") + key;
                return;
            }
            for (const auto &item : *array) {
                const auto id = QString::fromStdString(item.value_or(std::string{}));
                if (!validId.match(id).hasMatch())
                    m_warnings << QStringLiteral("Invalid ID in plugins.") + key;
                else
                    dest.insert(id);
            }
        };
        readIds("enabled", m_requested);
        readIds("disabled", m_disabled);
        for (auto it = m_plugins.cbegin(); it != m_plugins.cend(); ++it) {
            if (m_reasons.contains(it.key()) || !it.value().contains("format") || !m_requested.contains(it.key()))
                continue;
            const auto approved = plugins["approved"][it.key().toStdString()].value_or(std::string{});
            if (approved != it.value()["digest"].toString().toStdString())
                m_reasons[it.key()] = "approval required";
        }
    } catch (const toml::parse_error &) {
        m_warnings << "Invalid config.toml";
    }
    if (!m_warnings.isEmpty()) {
        m_safe = true;
        return;
    }
    for (const auto &id : m_requested | m_disabled)
        if (!m_plugins.contains(id))
            m_warnings << "Unknown plugin: " + id;
    m_warnings.sort();
    for (auto it = m_plugins.cbegin(); it != m_plugins.cend(); ++it) {
        if (m_requested.contains(it.key()) || (m_profile == "full" && !it.value()["community"].toBool())
            || (m_profile == "standard" && it.value().value("standard").toBool()))
            activate(it.key());
    }
}

bool PluginRegistry::activate(const QString &id)
{
    if (m_active.contains(id))
        return true;
    if (!m_plugins.contains(id) || m_reasons.contains(id) || m_disabled.contains(id))
        return false;
    if (m_resolving.contains(id)) {
        m_reasons[id] = "dependency cycle";
        return false;
    }
    m_resolving.insert(id);
    const auto start = m_order.size();
    for (const auto &dep : m_plugins.value(id).value("requires").toArray()) {
        if (!activate(dep.toString())) {
            // Discard providers requested solely by this failed activation.
            while (m_order.size() > start)
                m_active.remove(m_order.takeLast());
            if (!m_reasons.contains(id))
                m_reasons[id] = "requires " + dep.toString();
            m_resolving.remove(id);
            return false;
        }
    }
    m_resolving.remove(id);
    m_active.insert(id);
    m_order.append(id);
    return true;
}

QJsonObject PluginRegistry::report() const
{
    QJsonArray entries;
    for (auto it = m_plugins.cbegin(); it != m_plugins.cend(); ++it) {
        auto entry = it.value();
        const auto &id = it.key();
        entry["enabled"] = enabled(id);
        entry["preference"] = m_disabled.contains(id) ? "disabled"
                              : m_requested.contains(id) ? "enabled" : "auto";
        entry["reason"] = m_reasons.value(id, m_safe ? "safe mode" : m_disabled.contains(id)
                                         ? "disabled" : enabled(id) ? "active" : "profile");
        entries.append(entry);
    }
    return {{"profile", m_profile}, {"safeMode", m_safe}, {"plugins", entries},
            {"activationOrder", QJsonArray::fromStringList(m_order)},
            {"warnings", QJsonArray::fromStringList(m_warnings)}};
}
