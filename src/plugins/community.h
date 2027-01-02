#pragma once
#include <QJsonArray>
#include <QStringList>
#include <functional>

namespace Community {
// A local catalog of data-only actions. Never import plugin QML or run a command.
QJsonArray discover(const QString &configDir, QStringList &warnings);
QString manage(const QString &configDir, const QString &operation, const QString &argument,
               const std::function<bool(const QString &, const QString &)> &revoke);
}
