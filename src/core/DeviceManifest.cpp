#include "DeviceManifest.h"

#include "Enum.h"
#include "drive.h"
#include "plpdirent.h"
#include "rfsv.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTextCodec>

namespace {

QTextCodec *codecFor(const QByteArray &codePage)
{
    QTextCodec *codec = codePage.isEmpty() ? nullptr : QTextCodec::codecForName(codePage);
    return codec ? codec : QTextCodec::codecForName("ISO-8859-1");
}

QString manifestPath(const QString &backupDir)
{
    return backupDir + QLatin1String("/device_files.json");
}

bool scanDir(RFSV *fs, const QString &remoteDir, const QString &localDir,
             const QByteArray &codePage, QList<DeviceEntry> &out, QString &error,
             const std::function<bool()> &cancelled)
{
    PlpDir listing;
    const Enum<RFSV::errs> err =
        fs->dir((remoteDir + QLatin1Char('*')).toLatin1().constData(), listing);
    if (err != RFSV::E_PSI_GEN_NONE) {
        error = QObject::tr("Failed to list %1: %2")
                    .arg(remoteDir, QString::fromStdString(err.toString()));
        return false;
    }

    QSet<QString> localNames;
    for (PlpDirent &d : listing) {
        if (cancelled && cancelled()) {
            error = QObject::tr("Cancelled.");
            return false;
        }
        const QByteArray raw(d.getName());
        if (raw.isEmpty() || raw == "." || raw == "..") continue;
        if (d.getAttr() & RFSV::PSI_A_VOLUME) continue;   // the label, not a file

        DeviceEntry e;
        e.remote = remoteDir + QString::fromLatin1(raw);
        e.isDir = (d.getAttr() & RFSV::PSI_A_DIR) != 0;
        e.size = e.isDir ? 0 : d.getSize();
        e.attr = d.getAttr();
        e.siboTime = d.getPsiTime().getSiboTime();

        const QString name = DeviceManifest::localName(raw, codePage);
        if (localNames.contains(name)) {
            error = QObject::tr("Two items in %1 would get the same name on the PC: %2")
                        .arg(remoteDir, name);
            return false;
        }
        localNames.insert(name);
        e.local = localDir + QLatin1Char('/') + name;
        out.append(e);

        if (e.isDir && !scanDir(fs, e.remote + QLatin1Char('\\'), e.local, codePage, out,
                                error, cancelled))
            return false;
    }
    return true;
}

}

uint32_t DeviceManifest::settableAttributes(uint32_t attr)
{
    return attr & (RFSV::PSI_A_RDONLY | RFSV::PSI_A_HIDDEN | RFSV::PSI_A_SYSTEM);
}

QString DeviceManifest::localName(const QByteArray &rawName, const QByteArray &codePage)
{
    QTextCodec *codec = codecFor(codePage);
    QString out;
    for (const char c : rawName) {
        const QByteArray one(1, c);
        const QString u = codec->toUnicode(one);
        const bool safe = u.size() == 1 && u.at(0).isPrint() && u.at(0) != QLatin1Char('/')
                          && u.at(0) != QLatin1Char('%') && codec->fromUnicode(u) == one;
        out += safe ? u : QLatin1Char('%') + QString::fromLatin1(one.toHex().toUpper());
    }
    return out;
}

QByteArray DeviceManifest::deviceName(const QString &localName, const QByteArray &codePage)
{
    QTextCodec *codec = codecFor(codePage);
    QByteArray out;
    for (int i = 0; i < localName.size(); ++i) {
        if (localName.at(i) == QLatin1Char('%') && i + 2 < localName.size()) {
            bool ok = false;
            const int byte = localName.mid(i + 1, 2).toInt(&ok, 16);
            if (ok && byte > 0) {
                out += static_cast<char>(byte);
                i += 2;
                continue;
            }
        }
        out += codec->fromUnicode(QString(localName.at(i)));
    }
    return out;
}

bool DeviceManifest::scanDrive(RFSV *fs, char drive, const QByteArray &codePage,
                               QList<DeviceEntry> &out, QString &error,
                               const std::function<bool()> &cancelled)
{
    out.clear();
    const QString letter(QLatin1Char(static_cast<char>(toupper(drive))));
    return scanDir(fs, letter + QLatin1String(":\\"), letter, codePage, out, error, cancelled);
}

bool DeviceManifest::matchesExclude(const QStringList &patterns, const QString &path)
{
    for (const QString &pattern : patterns) {
        const QRegularExpression rx(QRegularExpression::wildcardToRegularExpression(pattern),
                                    QRegularExpression::CaseInsensitiveOption);
        if (rx.match(path).hasMatch()) return true;
    }
    return false;
}

QStringList DeviceManifest::filesToBackUp(RFSV *fs, const QStringList &drives,
                                          const QStringList &excludePatterns,
                                          const QByteArray &codePage)
{
    QStringList files;
    for (const QString &d : drives) {
        if (d.trimmed().isEmpty()) continue;
        const char letter = d.trimmed().at(0).toUpper().toLatin1();
        Drive info;
        if (fs->devinfo(letter, info) == RFSV::E_PSI_GEN_NONE
            && info.getMediaType() == MediaType::kROM)
            continue;

        QList<DeviceEntry> entries;
        QString ignored;
        scanDrive(fs, letter, codePage, entries, ignored);

        QString excludedDir;   // entries are listed parents first
        for (const DeviceEntry &e : qAsConst(entries)) {
            if (!excludedDir.isEmpty() && e.remote.startsWith(excludedDir)) continue;
            // Same forms as the backup matches: "A:\\DIR\\" and "DIR" without the drive.
            const QString remote = e.isDir ? e.remote + QLatin1Char('\\') : e.remote;
            if (matchesExclude(excludePatterns, remote)
                || matchesExclude(excludePatterns, e.local.mid(2))) {
                if (e.isDir) excludedDir = remote;
                continue;
            }
            if (!e.isDir) files.append(e.remote);
        }
    }
    files.removeDuplicates();
    return files;
}

bool DeviceManifest::sameTime(uint32_t a, uint32_t b)
{
    return (a > b ? a - b : b - a) <= 2;
}

bool DeviceManifest::restoreMetadata(RFSV *fs, const DeviceEntry &entry)
{
    const QByteArray path = entry.remote.toLatin1();
    PlpDirent now;
    if (fs->fgeteattr(path.constData(), now) != RFSV::E_PSI_GEN_NONE) return false;

    bool ok = true;
    // Time first: a file that becomes read-only may refuse further changes.
    // Directories are left alone, their time isn't something the user sees kept.
    if (!entry.isDir && !sameTime(now.getPsiTime().getSiboTime(), entry.siboTime)) {
        PsiTime t;
        t.setSiboTime(entry.siboTime);
        ok = fs->fsetmtime(path.constData(), t) == RFSV::E_PSI_GEN_NONE;
    }

    constexpr uint32_t all = RFSV::PSI_A_RDONLY | RFSV::PSI_A_HIDDEN | RFSV::PSI_A_SYSTEM;
    const uint32_t want = settableAttributes(entry.attr);
    if (settableAttributes(now.getAttr()) == want) return ok;

    // The protocol document and plptools disagree on which way round the
    // read-only bit goes in SFSTAT, so check the result and flip if needed.
    uint32_t set = want;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (fs->fsetattr(path.constData(), set, all & ~set) != RFSV::E_PSI_GEN_NONE) return false;
        if (fs->fgeteattr(path.constData(), now) != RFSV::E_PSI_GEN_NONE) return false;
        if (settableAttributes(now.getAttr()) == want) return ok;
        set ^= RFSV::PSI_A_RDONLY;
    }
    return false;
}

bool DeviceManifest::save(const QString &backupDir, const QList<DeviceEntry> &entries)
{
    QJsonArray arr;
    for (const DeviceEntry &e : entries) {
        QJsonObject o;
        o.insert(QStringLiteral("remote"), e.remote);
        o.insert(QStringLiteral("local"), e.local);
        o.insert(QStringLiteral("dir"), e.isDir);
        o.insert(QStringLiteral("size"), static_cast<qint64>(e.size));
        o.insert(QStringLiteral("siboTime"), static_cast<qint64>(e.siboTime));
        o.insert(QStringLiteral("attr"), static_cast<qint64>(e.attr));
        arr.append(o);
    }
    const QByteArray json = QJsonDocument(arr).toJson();
    QSaveFile f(manifestPath(backupDir));
    return f.open(QIODevice::WriteOnly) && f.write(json) == json.size() && f.commit();
}

bool DeviceManifest::load(const QString &backupDir, QList<DeviceEntry> &entries)
{
    entries.clear();
    QFile f(manifestPath(backupDir));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isArray()) return false;
    for (const QJsonValue &v : doc.array()) {
        const QJsonObject o = v.toObject();
        DeviceEntry e;
        e.remote = o.value(QStringLiteral("remote")).toString();
        e.local = o.value(QStringLiteral("local")).toString();
        e.isDir = o.value(QStringLiteral("dir")).toBool();
        e.size = static_cast<uint32_t>(o.value(QStringLiteral("size")).toDouble());
        e.siboTime = static_cast<uint32_t>(o.value(QStringLiteral("siboTime")).toDouble());
        e.attr = static_cast<uint32_t>(o.value(QStringLiteral("attr")).toDouble());
        if (e.remote.isEmpty() || e.local.isEmpty()) return false;
        entries.append(e);
    }
    return true;
}
