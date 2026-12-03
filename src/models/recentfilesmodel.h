#pragma once

#include <QAbstractListModel>
#include <QFileInfo>
#include <QString>
#include <QList>
#include <QDateTime>

class QFileInfo;
class QMimeType;

class RecentFilesModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles {
        FileNameRole = Qt::UserRole + 1,
        FilePathRole,
        FileSizeRole,
        FileSizeTextRole,
        FileTypeRole,
        FileModifiedRole,
        FileModifiedTextRole,
        FilePermissionsRole,
        IsDirRole,
        IsSymlinkRole,
        FileIconNameRole,
        // Recent files aren't git-tracked, but the view delegates declare
        // these as required properties.
        GitStatusRole,
        GitStatusIconRole,
        HasImagePreviewRole,
        HasVideoPreviewRole,
        HasPdfPreviewRole,
    };
    Q_ENUM(Roles)

    explicit RecentFilesModel(const QString &storagePath, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void addRecent(const QString &path);
    Q_INVOKABLE void clear();
    Q_INVOKABLE QString filePath(int row) const;

signals:
    void countChanged();

private:
    void load();
    void save() const;

    struct RecentEntry {
        QString path;
        QDateTime accessTime;
        QHash<int, QVariant> details;
    };

    void probeEntries(const QList<RecentEntry> &entries);
    static QVariant readRole(const QFileInfo &info, const QMimeType &mime, int role);

    QList<RecentEntry> m_entries;
    QString m_storagePath;
    int m_maxEntries = 50;
};
