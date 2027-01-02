#pragma once
#include <QObject>
#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <functional>

// One window owns at most one outstanding formatter. No selection or script
// is passed on the command line. Only the calling window receives the result.
class Formatter : public QObject
{
    Q_OBJECT
public:
    using Approval = std::function<bool(const QString &, const QString &)>;
    explicit Formatter(const QJsonArray &plugins, QObject *parent, Approval approved);
    void checkPermission();
    Q_INVOKABLE void request(const QString &id, const QStringList &paths);
    Q_INVOKABLE void cancel();
    static int worker();
signals:
    void ready(const QString &text);
    void failed(const QString &message);
private:
    QHash<QString, QString> m_programs;
    QHash<QString, QString> m_digests;
    Approval m_approved;
    QString m_current;
    QSet<QString> m_failed;
    class QProcess *m_process = nullptr;
};
