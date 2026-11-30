#include "services/sessionstate.h"
#include <QJsonArray>

WindowLayout WindowLayout::fromSession(const QJsonObject &session)
{
    WindowLayout layout;
    const QJsonArray tabs = session.value(QStringLiteral("tabs")).toArray();
    const int active = session.value(QStringLiteral("activeTab")).toInt(0);
    if (active >= 0 && active < tabs.size())
        layout.viewMode = tabs.at(active).toObject().value(QStringLiteral("viewMode")).toString();
    layout.gridColumns = session.value(QStringLiteral("gridColumns")).toInt();
    layout.rowHeightDetailed = session.value(QStringLiteral("rowHeightDetailed")).toInt();
    layout.rowHeightMiller = session.value(QStringLiteral("rowHeightMiller")).toInt();
    return layout;
}

void SessionState::setGridColumns(int value)
{
    if (m_gridColumns == value) return;
    m_gridColumns = value;
    emit gridColumnsChanged();
}

void SessionState::setRowHeightDetailed(int value)
{
    if (m_rowHeightDetailed == value) return;
    m_rowHeightDetailed = value;
    emit rowHeightDetailedChanged();
}

void SessionState::setRowHeightMiller(int value)
{
    if (m_rowHeightMiller == value) return;
    m_rowHeightMiller = value;
    emit rowHeightMillerChanged();
}
