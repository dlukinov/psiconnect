#include "PdaProfile.h"

#include <QJsonArray>
#include <QUuid>
#include <QtGlobal>

// ── Free functions ────────────────────────────────────────────────────────────

QString platformToString(PsionPlatform p)
{
    switch (p) {
    case PsionPlatform::SIBO: return QStringLiteral("SIBO");
    case PsionPlatform::EPOC: return QStringLiteral("EPOC");
    default:                  return QStringLiteral("Unknown");
    }
}

QString modelToString(PsionModel m)
{
    switch (m) {
    case PsionModel::Series3:   return QStringLiteral("Series3");
    case PsionModel::Series3a:  return QStringLiteral("Series3a");
    case PsionModel::Series3c:  return QStringLiteral("Series3c");
    case PsionModel::Series3mx: return QStringLiteral("Series3mx");
    case PsionModel::Siena:     return QStringLiteral("Siena");
    case PsionModel::Workabout: return QStringLiteral("Workabout");
    case PsionModel::Series5:   return QStringLiteral("Series5");
    case PsionModel::Series5mx: return QStringLiteral("Series5mx");
    case PsionModel::Series7:   return QStringLiteral("Series7");
    case PsionModel::Revo:      return QStringLiteral("Revo");
    case PsionModel::RevoPLus:  return QStringLiteral("RevoPLus");
    case PsionModel::NetBook:   return QStringLiteral("NetBook");
    case PsionModel::Mako:      return QStringLiteral("Mako");
    default:                    return QStringLiteral("Unknown");
    }
}

PsionPlatform platformFromString(const QString &s)
{
    if (s == QLatin1String("SIBO")) return PsionPlatform::SIBO;
    if (s == QLatin1String("EPOC")) return PsionPlatform::EPOC;
    return PsionPlatform::Unknown;
}

PsionModel modelFromString(const QString &s)
{
    static const QHash<QString, PsionModel> table {
        { QStringLiteral("Series3"),   PsionModel::Series3   },
        { QStringLiteral("Series3a"),  PsionModel::Series3a  },
        { QStringLiteral("Series3c"),  PsionModel::Series3c  },
        { QStringLiteral("Series3mx"), PsionModel::Series3mx },
        { QStringLiteral("Siena"),     PsionModel::Siena     },
        { QStringLiteral("Workabout"), PsionModel::Workabout },
        { QStringLiteral("Series5"),   PsionModel::Series5   },
        { QStringLiteral("Series5mx"), PsionModel::Series5mx },
        { QStringLiteral("Series7"),   PsionModel::Series7   },
        { QStringLiteral("Revo"),      PsionModel::Revo      },
        { QStringLiteral("RevoPLus"),  PsionModel::RevoPLus  },
        { QStringLiteral("NetBook"),   PsionModel::NetBook   },
        { QStringLiteral("Mako"),      PsionModel::Mako      },
    };
    return table.value(s, PsionModel::Unknown);
}

// ── PdaProfile ────────────────────────────────────────────────────────────────

PdaProfile::PdaProfile(QObject *parent)
    : QObject(parent)
    , m_uid(QUuid::createUuid().toString(QUuid::WithoutBraces))
{}

PdaProfile::PdaProfile(const QJsonObject &json, QObject *parent)
    : QObject(parent)
{
    fromJson(json);
}

QString PdaProfile::uid() const { return m_uid; }

QString PdaProfile::name() const { return m_name; }
void PdaProfile::setName(const QString &name)
{
    if (m_name == name) return;
    m_name = name;
    emit nameChanged(m_name);
    emit modified();
}

PsionPlatform PdaProfile::platform() const { return m_platform; }
void PdaProfile::setPlatform(PsionPlatform p) { m_platform = p; emit modified(); }

PsionModel PdaProfile::model() const { return m_model; }
void PdaProfile::setModel(PsionModel m) { m_model = m; emit modified(); }

QString PdaProfile::serialNumber() const { return m_serialNumber; }
void PdaProfile::setSerialNumber(const QString &sn) { m_serialNumber = sn; emit modified(); }

QString PdaProfile::vaultPath() const { return m_vaultPath; }
void PdaProfile::setVaultPath(const QString &path) { m_vaultPath = path; emit modified(); }

QString PdaProfile::lastPort() const { return m_lastPort; }
void PdaProfile::setLastPort(const QString &port) { m_lastPort = port; emit modified(); }

int PdaProfile::baudRate() const { return m_baudRate; }
void PdaProfile::setBaudRate(int baud) { m_baudRate = baud; emit modified(); }

QString PdaProfile::filenameCodePage() const { return m_filenameCodePage; }
void PdaProfile::setFilenameCodePage(const QString &codePage)
{
    if (m_filenameCodePage == codePage) return;
    m_filenameCodePage = codePage;
    emit modified();
}

QDateTime PdaProfile::lastConnected() const { return m_lastConnected; }
void PdaProfile::setLastConnected(const QDateTime &dt) { m_lastConnected = dt; emit modified(); }

QDateTime PdaProfile::lastSynced() const { return m_lastSynced; }
void PdaProfile::setLastSynced(const QDateTime &dt) { m_lastSynced = dt; emit modified(); }

QStringList PdaProfile::backupDrives() const { return m_backupDrives; }
void PdaProfile::setBackupDrives(const QStringList &drives)
{
    m_backupDrives = drives;
    emit modified();
}

QStringList PdaProfile::backupExcludePatterns() const { return m_backupExcludePatterns; }
void PdaProfile::setBackupExcludePatterns(const QStringList &patterns)
{
    m_backupExcludePatterns = patterns;
    emit modified();
}

int PdaProfile::backupLimit() const { return m_backupLimit; }
void PdaProfile::setBackupLimit(int limit)
{
    m_backupLimit = qMax(1, limit);
    emit modified();
}

QJsonObject PdaProfile::toJson() const
{
    return {
        { QStringLiteral("uid"),           m_uid },
        { QStringLiteral("name"),          m_name },
        { QStringLiteral("platform"),      platformToString(m_platform) },
        { QStringLiteral("model"),         modelToString(m_model) },
        { QStringLiteral("serialNumber"),  m_serialNumber },
        { QStringLiteral("vaultPath"),     m_vaultPath },
        { QStringLiteral("lastPort"),      m_lastPort },
        { QStringLiteral("baudRate"),      m_baudRate },
        { QStringLiteral("filenameCodePage"), m_filenameCodePage },
        { QStringLiteral("lastConnected"), m_lastConnected.toString(Qt::ISODate) },
        { QStringLiteral("lastSynced"),    m_lastSynced.toString(Qt::ISODate) },
        { QStringLiteral("backupDrives"), QJsonArray::fromStringList(m_backupDrives) },
        { QStringLiteral("backupExcludePatterns"), QJsonArray::fromStringList(m_backupExcludePatterns) },
        { QStringLiteral("backupLimit"), m_backupLimit },
    };
}

void PdaProfile::fromJson(const QJsonObject &j)
{
    m_uid          = j.value(QStringLiteral("uid")).toString(
                         QUuid::createUuid().toString(QUuid::WithoutBraces));
    m_name         = j.value(QStringLiteral("name")).toString();
    m_platform     = platformFromString(j.value(QStringLiteral("platform")).toString());
    m_model        = modelFromString(j.value(QStringLiteral("model")).toString());
    m_serialNumber = j.value(QStringLiteral("serialNumber")).toString();
    m_vaultPath    = j.value(QStringLiteral("vaultPath")).toString();
    m_lastPort     = j.value(QStringLiteral("lastPort")).toString();
    m_baudRate     = j.value(QStringLiteral("baudRate")).toInt(0);
    m_filenameCodePage = j.value(QStringLiteral("filenameCodePage")).toString();
    m_lastConnected = QDateTime::fromString(
        j.value(QStringLiteral("lastConnected")).toString(), Qt::ISODate);
    m_lastSynced = QDateTime::fromString(
        j.value(QStringLiteral("lastSynced")).toString(), Qt::ISODate);
    for (const auto &v : j.value(QStringLiteral("backupDrives")).toArray()) {
        m_backupDrives.append(v.toString());
    }
    for (const auto &v : j.value(QStringLiteral("backupExcludePatterns")).toArray()) {
        m_backupExcludePatterns.append(v.toString());
    }
    m_backupLimit = qMax(1, j.value(QStringLiteral("backupLimit")).toInt(3));
}
