#include "ProfileManager.h"
#include "PdaProfile.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

ProfileManager::ProfileManager(QObject *parent)
    : QObject(parent)
{}

QString ProfileManager::profilesDir() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QLatin1String("/profiles");
}

QString ProfileManager::profileFilePath(const QString &uid) const
{
    return profilesDir() + QLatin1Char('/') + uid + QLatin1String(".json");
}

void ProfileManager::load()
{
    qDeleteAll(m_profiles);
    m_profiles.clear();

    QDir dir(profilesDir());
    if (!dir.exists()) return;

    const auto entries = dir.entryInfoList({ QStringLiteral("*.json") }, QDir::Files);
    for (const auto &fi : entries) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(f.readAll(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) continue;
        auto *profile = new PdaProfile(doc.object(), this);
        m_profiles.append(profile);
        wireProfile(profile);
    }
}

void ProfileManager::wireProfile(PdaProfile *profile)
{
    // Persist and broadcast whenever a profile's data changes (last-connected,
    // last-synced, port, …) so timestamps survive restarts and the UI updates.
    connect(profile, &PdaProfile::modified, this, [this, profile]() {
        save();
        emit profileModified(profile);
    });
}

void ProfileManager::save() const
{
    QDir().mkpath(profilesDir());
    for (const auto *p : m_profiles) {
        QFile f(profileFilePath(p->uid()));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) continue;
        f.write(QJsonDocument(p->toJson()).toJson());
    }
}

QList<PdaProfile*> ProfileManager::profiles() const { return m_profiles; }

PdaProfile* ProfileManager::findByUid(const QString &uid) const
{
    for (auto *p : m_profiles)
        if (p->uid() == uid) return p;
    return nullptr;
}

PdaProfile* ProfileManager::findBySerial(const QString &serial) const
{
    if (serial.isEmpty()) return nullptr;
    for (auto *p : m_profiles)
        if (p->serialNumber() == serial) return p;
    return nullptr;
}

PdaProfile* ProfileManager::createProfile(const QString &name)
{
    auto *p = new PdaProfile(this);
    p->setName(name);
    p->setVaultPath(vaultPathForUid(p->uid()));
    m_profiles.append(p);
    wireProfile(p);
    QDir().mkpath(p->vaultPath());
    save();
    emit profileAdded(p);
    return p;
}

void ProfileManager::removeProfile(const QString &uid)
{
    for (int i = 0; i < m_profiles.size(); ++i) {
        if (m_profiles[i]->uid() == uid) {
            auto *p = m_profiles.takeAt(i);
            QFile::remove(profileFilePath(uid));
            delete p;
            emit profileRemoved(uid);
            return;
        }
    }
}

QString ProfileManager::vaultPathForUid(const QString &uid) const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QLatin1String("/vaults/") + uid;
}
