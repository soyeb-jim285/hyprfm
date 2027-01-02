#pragma once

#include <QObject>

// A pane owns its provider. Keep delegate roles stable when none is active.
class FileStatusProvider : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void setRootPath(const QString &path) = 0;
    virtual QString statusForPath(const QString &path) const = 0;
signals:
    void statusChanged();
};
