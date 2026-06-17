#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include <QJsonObject>
#include <QMetaType>

/**
 * Describes a single application in the local app library.
 */
struct AppEntry {
    QString name;
    QString version;
    QString description;
    QString author;
    QString platform;       ///< "SIBO", "EPOC", or "Both"
    QString sisFilePath;    ///< Path to the .sis or .app file on the host

    QJsonObject toJson() const;
    static AppEntry fromJson(const QJsonObject &j);
};

Q_DECLARE_METATYPE(AppEntry)

/**
 * Manages a local library of Psion applications (.sis / SIBO .app files).
 *
 * Applications are stored under:
 *   QStandardPaths::AppDataLocation / "applibrary"
 *
 * The library catalog is a single JSON file at:
 *   QStandardPaths::AppDataLocation / "applibrary" / "catalog.json"
 */
class AppLibrary : public QObject
{
    Q_OBJECT

public:
    explicit AppLibrary(QObject *parent = nullptr);

    void load();
    void save() const;

    QList<AppEntry> entries() const;
    QList<AppEntry> entriesForPlatform(const QString &platform) const;

    /** Import an application file into the library. Returns true on success. */
    bool importApp(const QString &filePath);

    /** Remove an entry from the library (does not delete the file). */
    void removeEntry(const QString &sisFilePath);

    QString libraryPath() const;

signals:
    void libraryChanged();

private:
    QList<AppEntry> m_entries;
};
