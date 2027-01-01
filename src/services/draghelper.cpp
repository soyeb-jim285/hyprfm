#include "draghelper.h"
#include "services/filesystemtasks.h"
#include "providers/iconprovider.h"

#include <QCoreApplication>
#include <QDrag>
#include <QDropEvent>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QTimer>
#include <QUrl>
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#if __has_include(<linux/openat2.h>)
#include <linux/openat2.h>
#endif

// A lexical mount lookup is only trustworthy when no parent is a symlink.
// Ask the kernel to use cached entries only. Cold paths, links and kernels
// without this facility conservatively default to copy.
static bool cachedDirectoryWithoutLinks(const QString &path)
{
#if defined(SYS_openat2) && defined(RESOLVE_CACHED)
    open_how how{};
    how.flags = O_PATH | O_DIRECTORY | O_CLOEXEC;
    how.resolve = RESOLVE_CACHED | RESOLVE_NO_SYMLINKS;
    const int fd = syscall(SYS_openat2, AT_FDCWD, QFile::encodeName(path).constData(), &how, sizeof(how));
    if (fd < 0)
        return false;
    close(fd);
    return true;
#else
    Q_UNUSED(path);
    return false;
#endif
}

DragHelper::DragHelper(IconProvider *iconProvider, QObject *parent)
    : QObject(parent)
    , m_iconProvider(iconProvider)
{
    if (auto *app = QCoreApplication::instance())
        app->installEventFilter(this);
}

bool DragHelper::active() const
{
    return m_active;
}

QStringList DragHelper::activePaths() const
{
    return m_activePaths;
}

bool DragHelper::eventFilter(QObject *watched, QEvent *event)
{
    // QML's DragEvent exposes the proposed action but not the modifiers.
    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove
            || event->type() == QEvent::Drop) {
        m_dropModifiers = static_cast<QDropEvent *>(event)->modifiers();
    } else if (event->type() == QEvent::DragLeave) {
        m_dropModifiers = Qt::NoModifier;
    }
    return QObject::eventFilter(watched, event);
}

int DragHelper::defaultFileDropAction(const QStringList &paths, const QString &destination) const
{
    // One procfs snapshot per decision. Never stat a drag target on the GUI thread.
    if (!MountTable().canMoveByDefault(paths, destination) || !cachedDirectoryWithoutLinks(destination))
        return Qt::CopyAction;
    QSet<QString> checked;
    for (const auto &path : paths) {
        // A link being dragged is itself the item; only check its parent.
        const QString parent = path.left(qMax<qsizetype>(1, path.lastIndexOf('/')));
        if (!checked.contains(parent)) {
            if (!cachedDirectoryWithoutLinks(parent))
                return Qt::CopyAction;
            checked.insert(parent);
        }
    }
    return Qt::MoveAction;
}

int DragHelper::fileDropAction(int defaultAction, int supportedActions) const
{
    const bool copy = supportedActions & Qt::CopyAction;
    const bool move = supportedActions & Qt::MoveAction;
    if (m_dropModifiers.testFlag(Qt::ControlModifier))
        return copy ? Qt::CopyAction : Qt::IgnoreAction;
    if (move && m_dropModifiers.testFlag(Qt::ShiftModifier))
        return Qt::MoveAction;
    if (supportedActions & defaultAction)
        return defaultAction;
    if (copy)
        return Qt::CopyAction;
    return Qt::IgnoreAction;
}

void DragHelper::startDrag(const QStringList &filePaths,
                           const QString &iconName,
                           int fileCount)
{
    if (filePaths.isEmpty())
        return;

    QStringList paths = filePaths;
    QString icon = iconName;
    int count = fileCount;

    // Defer to next event loop iteration to avoid nested event loop
    // issues when called from QML mouse handlers
    QTimer::singleShot(0, this, [this, paths, icon, count]() {
        if (m_active)
            return;

        m_activePaths = paths;
        m_active = true;
        emit dragStateChanged();
        emit dragStarted();

        auto *drag = new QDrag(this);
        auto *mimeData = new QMimeData;

        QList<QUrl> urls;
        urls.reserve(paths.size());
        for (const QString &path : paths) {
            const QUrl url(path);
            urls.append(url.isValid() && !url.scheme().isEmpty() ? url : QUrl::fromLocalFile(path));
        }
        mimeData->setUrls(urls);
        drag->setMimeData(mimeData);

        // Build drag pixmap using the same IconProvider as QML
        const int iconSize = 48;
        const int badgeH = 18;
        int totalH = count > 1 ? iconSize + badgeH / 2 : iconSize;
        int totalW = iconSize + (count > 1 ? 12 : 0);

        QPixmap pixmap(totalW, totalH);
        pixmap.fill(Qt::transparent);

        // Render via IconProvider (uses rsvg-convert, same as QML)
        QSize actualSize;
        QImage iconImg;
        if (m_iconProvider && !icon.isEmpty())
            iconImg = m_iconProvider->requestImage(icon, &actualSize, QSize(iconSize, iconSize));

        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing);

        if (!iconImg.isNull()) {
            int iconY = count > 1 ? badgeH / 2 : 0;
            painter.drawImage(0, iconY, iconImg);
        }

        // Count badge for multiple files
        if (count > 1) {
            QString label = QString::number(count);
            QFont font = painter.font();
            font.setPixelSize(11);
            font.setBold(true);
            painter.setFont(font);

            QFontMetrics fm(font);
            int textWidth = fm.horizontalAdvance(label);
            int badgeW = qMax(textWidth + 8, 18);
            QRect badge(totalW - badgeW, 0, badgeW, badgeH);

            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(220, 50, 50));
            painter.drawRoundedRect(badge, badgeH / 2, badgeH / 2);

            painter.setPen(Qt::white);
            painter.drawText(badge, Qt::AlignCenter, label);
        }

        painter.end();

        drag->setPixmap(pixmap);
        drag->setHotSpot(QPoint(iconSize / 2, count > 1 ? badgeH / 2 + iconSize / 2 : iconSize / 2));

        drag->exec(Qt::CopyAction | Qt::MoveAction, Qt::CopyAction);

        m_activePaths.clear();
        m_active = false;
        emit dragStateChanged();
        emit dragFinished();
    });
}
