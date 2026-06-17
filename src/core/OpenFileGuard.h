#pragma once

#include <QList>
#include <QString>
#include <QStringList>

class QWidget;
class PlpConnection;

struct OpenFileConflict {
    QString filePath;
    QString processName;
};

class OpenFileGuard
{
public:
    static QList<OpenFileConflict> findOpenFiles(PlpConnection *connection,
                                                 const QStringList &remoteFiles);

    static bool promptAndClose(QWidget *parent,
                               PlpConnection *connection,
                               const QString &operationName,
                               const QStringList &remoteFiles,
                               QString *errorMessage = nullptr);
};
