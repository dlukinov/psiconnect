#pragma once

#include <QDateTime>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QList>

class PdaProfile;

class BackupManager
{
public:
    struct BackupEntry {
        QString name;
        QString path;
        QDateTime createdAt;
        bool sticky{false};
        QString deviceName;
        QStringList drives;
    };

    static QString backupRootPath(const PdaProfile *profile);
    static QString sanitizeDeviceName(const QString &name);
    static QString backupDirectoryName(const QString &deviceName, const QDateTime &dt);

    static QList<BackupEntry> listBackups(const PdaProfile *profile);
    static bool writeMetadata(const QString &backupDir,
                              const QString &deviceName,
                              const QDateTime &createdAt,
                              const QStringList &drives,
                              bool sticky);
    static bool updateSticky(const QString &backupDir, bool sticky);

    static void applyRetention(const PdaProfile *profile, int limit);
};
