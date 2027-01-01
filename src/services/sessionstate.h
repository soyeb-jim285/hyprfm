#pragma once
#include <QJsonObject>
#include <QObject>
#include <QString>

// The view and zoom a window starts from when it has no session of its own
// (an extra window, the file chooser): those of the window that keeps
// session.json. An empty view mode and zeros mean "nothing saved", and the
// window keeps its built-in defaults for them.
struct WindowLayout {
    QString viewMode;
    int gridColumns = 0;
    int rowHeightDetailed = 0;
    int rowHeightMiller = 0;

    // As session.json holds them: the active tab's view and the saved zoom.
    static WindowLayout fromSession(const QJsonObject &session);
};

// Session-scoped view state persisted in session.json (never config.toml).
// Currently just the zoom remembered for each view so a restart keeps the
// column count / row height the user left them at. Values default to 0,
// meaning "nothing saved yet": the views then keep their built-in defaults.
class SessionState : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int gridColumns READ gridColumns WRITE setGridColumns NOTIFY gridColumnsChanged)
    Q_PROPERTY(int rowHeightDetailed READ rowHeightDetailed WRITE setRowHeightDetailed NOTIFY rowHeightDetailedChanged)
    Q_PROPERTY(int rowHeightMiller READ rowHeightMiller WRITE setRowHeightMiller NOTIFY rowHeightMillerChanged)

public:
    explicit SessionState(QObject *parent = nullptr) : QObject(parent) {}

    int gridColumns() const { return m_gridColumns; }
    void setGridColumns(int value);

    int rowHeightDetailed() const { return m_rowHeightDetailed; }
    void setRowHeightDetailed(int value);

    int rowHeightMiller() const { return m_rowHeightMiller; }
    void setRowHeightMiller(int value);

signals:
    void gridColumnsChanged();
    void rowHeightDetailedChanged();
    void rowHeightMillerChanged();

private:
    int m_gridColumns = 0;
    int m_rowHeightDetailed = 0;
    int m_rowHeightMiller = 0;
};
