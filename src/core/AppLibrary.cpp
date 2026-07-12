#include "AppLibrary.h"
#include "SisMetadata.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

// ── AppEntry ──────────────────────────────────────────────────────────────────

QJsonObject AppEntry::toJson() const
{
    return {
        { QStringLiteral("name"),        name        },
        { QStringLiteral("version"),     version     },
        { QStringLiteral("description"), description },
        { QStringLiteral("author"),      author      },
        { QStringLiteral("platform"),    platform    },
        { QStringLiteral("sisFilePath"), sisFilePath },
    };
}

AppEntry AppEntry::fromJson(const QJsonObject &j)
{
    AppEntry e;
    e.name        = j.value(QStringLiteral("name")).toString();
    e.version     = j.value(QStringLiteral("version")).toString();
    e.description = j.value(QStringLiteral("description")).toString();
    e.author      = j.value(QStringLiteral("author")).toString();
    e.platform    = j.value(QStringLiteral("platform")).toString();
    e.sisFilePath = j.value(QStringLiteral("sisFilePath")).toString();
    return e;
}

// ── AppLibrary ────────────────────────────────────────────────────────────────

AppLibrary::AppLibrary(QObject *parent)
    : QObject(parent)
{}

QString AppLibrary::libraryPath() const
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
           + QLatin1String("/applibrary");
}

static QString catalogPath(const QString &libPath)
{
    return libPath + QLatin1String("/catalog.json");
}

void AppLibrary::load()
{
    m_entries.clear();
    QFile f(catalogPath(libraryPath()));
    if (!f.open(QIODevice::ReadOnly)) return;

    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) return;

    for (const auto &val : doc.array()) {
        if (val.isObject())
            m_entries.append(AppEntry::fromJson(val.toObject()));
    }
}

void AppLibrary::save() const
{
    QDir().mkpath(libraryPath());
    QJsonArray arr;
    for (const auto &e : m_entries)
        arr.append(e.toJson());
    QFile f(catalogPath(libraryPath()));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(arr).toJson());
}

QList<AppEntry> AppLibrary::entries() const { return m_entries; }

QList<AppEntry> AppLibrary::entriesForPlatform(const QString &platform) const
{
    QList<AppEntry> result;
    for (const auto &e : m_entries) {
        if (e.platform == platform || e.platform == QLatin1String("Both"))
            result.append(e);
    }
    return result;
}

bool AppLibrary::importApp(const QString &filePath)
{
    QFileInfo fi(filePath);
    if (!fi.exists()) return false;

    const QString dest = libraryPath() + QLatin1Char('/') + fi.fileName();
    QDir().mkpath(libraryPath());

    if (!QFile::copy(filePath, dest)) return false;

    AppEntry e;
    e.name        = fi.completeBaseName();
    e.sisFilePath = dest;
    // Auto-detect platform from extension.
    const QString ext = fi.suffix().toLower();
    if (ext == QLatin1String("sis") || ext == QLatin1String("sisx")) {
        e.platform = QStringLiteral("EPOC");
        // Enrich name and version by parsing the .sis header (much better than
        // the file name); falls back to the file name if it isn't a valid .sis.
        const SisMetadata meta = readSisMetadata(dest);
        if (meta.valid) {
            if (!meta.name.isEmpty()) e.name = meta.name;
            e.version = QStringLiteral("%1.%2").arg(meta.major).arg(meta.minor);
        }
    } else if (ext == QLatin1String("app")) {
        e.platform = QStringLiteral("SIBO");
    } else {
        e.platform = QStringLiteral("Both");
    }

    m_entries.append(e);
    save();
    emit libraryChanged();
    return true;
}

void AppLibrary::removeEntry(const QString &sisFilePath)
{
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].sisFilePath == sisFilePath) {
            // Delete the copy import made in the library folder. Guarded so we
            // never touch a file outside the library (the user's originals).
            if (sisFilePath.startsWith(libraryPath()))
                QFile::remove(sisFilePath);
            m_entries.removeAt(i);
            save();
            emit libraryChanged();
            return;
        }
    }
}
