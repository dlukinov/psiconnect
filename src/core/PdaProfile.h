#pragma once

#include <QObject>
#include <QString>
#include <QDateTime>
#include <QJsonObject>
#include <QStringList>

/**
 * Represents the Psion platform generation.
 */
enum class PsionPlatform {
    Unknown,
    SIBO,   ///< Series 3 / 3a / 3c / 3mx / Siena (SIBO OS)
    EPOC    ///< Series 5 / 5mx / Revo / netBook (EPOC/Symbian OS)
};

/**
 * Represents the Psion device model.
 */
enum class PsionModel {
    Unknown,
    // SIBO
    Series3,
    Series3a,
    Series3c,
    Series3mx,
    Siena,
    Workabout,
    // EPOC
    Series5,
    Series5mx,
    Series7,
    Revo,
    RevoPLus,
    NetBook,
    Mako
};

QString platformToString(PsionPlatform platform);
QString modelToString(PsionModel model);
PsionPlatform platformFromString(const QString &str);
PsionModel modelFromString(const QString &str);

/**
 * Holds all persistent information about a paired Psion PDA.
 * Serialised to/from JSON and stored per-profile in the user data directory.
 */
class PdaProfile : public QObject
{
    Q_OBJECT

    Q_PROPERTY(QString name READ name WRITE setName NOTIFY nameChanged)
    Q_PROPERTY(QString uid  READ uid  CONSTANT)

public:
    explicit PdaProfile(QObject *parent = nullptr);
    explicit PdaProfile(const QJsonObject &json, QObject *parent = nullptr);

    // ── Identity ──────────────────────────────────────────────────────────
    QString uid() const;
    QString name() const;
    void setName(const QString &name);

    // ── Hardware ──────────────────────────────────────────────────────────
    PsionPlatform platform() const;
    void setPlatform(PsionPlatform platform);

    PsionModel model() const;
    void setModel(PsionModel model);

    QString serialNumber() const;
    void setSerialNumber(const QString &sn);

    // ── Data vault ────────────────────────────────────────────────────────
    /** Path on the host filesystem where sync data is stored. */
    QString vaultPath() const;
    void setVaultPath(const QString &path);

    // ── Connection ────────────────────────────────────────────────────────
    /** Last used serial port (e.g. /dev/ttyS0) */
    QString lastPort() const;
    void setLastPort(const QString &port);

    /** Serial baud rate for ncpd (0 = use ncpd default).  Series 3 typically needs 19200. */
    int baudRate() const;
    void setBaudRate(int baud);

    /**
     * QTextCodec name used to decode device filenames (e.g. "Windows-1251").
     * Empty = UTF-8/Unicode default. Persisted per device because a Russian SIBO
     * device stores names in a Cyrillic code page, etc.
     */
    QString filenameCodePage() const;
    void setFilenameCodePage(const QString &codePage);

    QDateTime lastConnected() const;
    void setLastConnected(const QDateTime &dt);

    QDateTime lastSynced() const;
    void setLastSynced(const QDateTime &dt);

    // ── Backup configuration (per device) ───────────────────────────────
    QStringList backupDrives() const;
    void setBackupDrives(const QStringList &drives);

    QStringList backupExcludePatterns() const;
    void setBackupExcludePatterns(const QStringList &patterns);

    int backupLimit() const;
    void setBackupLimit(int limit);

    // ── Serialisation ─────────────────────────────────────────────────────
    QJsonObject toJson() const;
    void fromJson(const QJsonObject &json);

signals:
    void nameChanged(const QString &name);
    void modified();

private:
    QString m_uid;
    QString m_name;
    PsionPlatform m_platform{PsionPlatform::Unknown};
    PsionModel m_model{PsionModel::Unknown};
    QString m_serialNumber;
    QString m_vaultPath;
    QString m_lastPort;
    int     m_baudRate{0};
    QString m_filenameCodePage;
    QDateTime m_lastConnected;
    QDateTime m_lastSynced;
    QStringList m_backupDrives;
    QStringList m_backupExcludePatterns;
    int m_backupLimit{3};
};
