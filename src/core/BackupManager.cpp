#include "BackupManager.h"
#include "PdaProfile.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>

namespace {
QString metadataPath(const QString &backupDir)
{
    return backupDir + QLatin1String("/backup_meta.json");
}

QJsonObject readMetaObject(const QString &backupDir)
{
    QFile f(metadataPath(backupDir));
    if (!f.open(QIODevice::ReadOnly)) return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return {};
    return doc.object();
}
}

QString BackupManager::backupRootPath(const PdaProfile *profile)
{
    return profile->vaultPath() + QLatin1String("/backup");
}

QString BackupManager::sanitizeDeviceName(const QString &name)
{
    QString s = name.trimmed();
    if (s.isEmpty()) s = QStringLiteral("Device");
    s.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    while (s.contains(QStringLiteral("__"))) s.replace(QStringLiteral("__"), QStringLiteral("_"));
    if (s.isEmpty()) s = QStringLiteral("Device");
    return s;
}

QString BackupManager::backupDirectoryName(const QString &deviceName, const QDateTime &dt)
{
    const QString safe = sanitizeDeviceName(deviceName);
    return safe + QStringLiteral("_backup_") + dt.toString(QStringLiteral("hh_mmAP_MMM_d_yyyy"));
}

QList<BackupManager::BackupEntry> BackupManager::listBackups(const PdaProfile *profile)
{
    QList<BackupEntry> out;
    QDir root(backupRootPath(profile));
    if (!root.exists()) return out;

    const QFileInfoList dirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time | QDir::Reversed);
    for (const QFileInfo &fi : dirs) {
        BackupEntry e;
        e.name = fi.fileName();
        e.path = fi.absoluteFilePath();
        e.createdAt = fi.lastModified();

        const QJsonObject meta = readMetaObject(e.path);
        if (!meta.isEmpty()) {
            e.sticky = meta.value(QStringLiteral("sticky")).toBool(false);
            const QString created = meta.value(QStringLiteral("createdAt")).toString();
            const QDateTime cdt = QDateTime::fromString(created, Qt::ISODate);
            if (cdt.isValid()) e.createdAt = cdt;
            e.deviceName = meta.value(QStringLiteral("deviceName")).toString();
            for (const auto &v : meta.value(QStringLiteral("drives")).toArray()) {
                e.drives.append(v.toString());
            }
        }
        out.append(e);
    }

    std::sort(out.begin(), out.end(), [](const BackupEntry &a, const BackupEntry &b) {
        return a.createdAt > b.createdAt;
    });
    return out;
}

bool BackupManager::writeMetadata(const QString &backupDir,
                                  const QString &deviceName,
                                  const QDateTime &createdAt,
                                  const QStringList &drives,
                                  bool sticky)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("deviceName"), deviceName);
    obj.insert(QStringLiteral("createdAt"), createdAt.toString(Qt::ISODate));
    obj.insert(QStringLiteral("sticky"), sticky);
    obj.insert(QStringLiteral("drives"), QJsonArray::fromStringList(drives));

    QFile f(metadataPath(backupDir));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    return f.write(json) == json.size() && f.flush();
}

bool BackupManager::updateSticky(const QString &backupDir, bool sticky)
{
    QJsonObject obj = readMetaObject(backupDir);
    if (obj.isEmpty()) {
        obj.insert(QStringLiteral("createdAt"), QDateTime::currentDateTime().toString(Qt::ISODate));
    }
    obj.insert(QStringLiteral("sticky"), sticky);

    QFile f(metadataPath(backupDir));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    return true;
}

void BackupManager::applyRetention(const PdaProfile *profile, int limit)
{
    const QList<BackupEntry> backups = listBackups(profile);
    QList<BackupEntry> nonSticky;
    for (const auto &b : backups) {
        if (!b.sticky) nonSticky.append(b);
    }
    if (nonSticky.size() <= limit) return;

    std::sort(nonSticky.begin(), nonSticky.end(), [](const BackupEntry &a, const BackupEntry &b) {
        return a.createdAt > b.createdAt;
    });

    for (int i = limit; i < nonSticky.size(); ++i) {
        QDir(nonSticky[i].path).removeRecursively();
    }
}
