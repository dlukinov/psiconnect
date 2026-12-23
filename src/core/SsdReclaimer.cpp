#include "SsdReclaimer.h"

#include "drive.h"
#include "plpdirent.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>

#include <unistd.h>

namespace {

// Record sizes of the Flash filing system (docs/Psionics/flash).
constexpr quint64 kCardHeader = 64 + 26;     // header, identity string, root entry
constexpr quint64 kFileRecord = 31;
constexpr quint64 kDirRecord = 26;
constexpr quint64 kContinuationRecord = 17;
// copyToPsion() reads 2000 bytes at a time and RFSV16 sends them in pieces of
// 852; each piece is assumed to become its own record.
constexpr quint64 kReadBlock = 2000;
constexpr quint64 kWritePiece = 852;

quint64 pieces(quint64 size)
{
    auto split = [](quint64 n) { return (n + kWritePiece - 1) / kWritePiece; };
    return size / kReadBlock * split(kReadBlock) + split(size % kReadBlock);
}

QString jobPath(const QString &dir) { return dir + QLatin1String("/ssd_reclaim.json"); }

const char *phaseName(SsdReclaimer::Phase p)
{
    switch (p) {
    case SsdReclaimer::Phase::BackedUp:   return "backed-up";
    case SsdReclaimer::Phase::Formatting: return "formatting";
    case SsdReclaimer::Phase::Restoring:  return "restoring";
    case SsdReclaimer::Phase::Done:       return "done";
    }
    return "";
}

QString text(const Enum<RFSV::errs> &e)
{
    const int code = static_cast<int>(static_cast<RFSV::errs>(e));
    // SIBO codes plptools has no name for (see Psionics ERRCODES); it would
    // print them all as "[OUT-OF-RANGE]".
    switch (code) {
    case -10: return QObject::tr("no memory left, error -10");
    case -24: return QObject::tr("battery too low for sound, error -24");
    case -25: return QObject::tr("battery too low for Flash, error -25");
    default: break;
    }
    const QString name = QString::fromStdString(e.toString());
    if (name.contains(QLatin1String("OUT-OF-RANGE")))
        return QObject::tr("error %1").arg(code);
    return QObject::tr("%1, error %2").arg(name).arg(code);
}

bool sameContents(const QString &a, const QString &b)
{
    QFile fa(a), fb(b);
    return fa.open(QIODevice::ReadOnly) && fb.open(QIODevice::ReadOnly)
           && fa.readAll() == fb.readAll();
}

quint64 totalSize(const QList<DeviceEntry> &entries)
{
    quint64 n = 0;
    for (const DeviceEntry &e : entries) n += e.size;
    return n;
}

// Names differ in case between SIBO calls, so compare them upper-cased.
QHash<QString, DeviceEntry> byPath(const QList<DeviceEntry> &entries)
{
    QHash<QString, DeviceEntry> h;
    for (const DeviceEntry &e : entries) h.insert(e.remote.toUpper(), e);
    return h;
}

}

SsdReclaimer::SsdReclaimer(Device device, QByteArray codePage, Progress progress)
    : m_dev(std::move(device))
    , m_codePage(std::move(codePage))
    , m_progress(std::move(progress))
{
}

void SsdReclaimer::report(const QString &what, quint64 done, quint64 total) const
{
    if (m_progress) m_progress(what, done, total);
}

int SsdReclaimer::copyProgress(void *ctx, uint32_t total)
{
    auto *self = static_cast<SsdReclaimer *>(ctx);
    self->report(self->m_what, self->m_doneBytes + total, self->m_totalBytes);
    return !(self->m_cancellable && self->m_cancel.load());
}

SsdReclaimer::Estimate SsdReclaimer::estimate(const QList<DeviceEntry> &entries,
                                              quint64 capacity, quint64 free)
{
    Estimate r;
    r.capacity = capacity;
    r.usedNow = capacity > free ? capacity - free : 0;
    r.usedAfter = kCardHeader;
    for (const DeviceEntry &e : entries) {
        // Setting attributes or the time adds one more record each.
        const quint64 attrs = DeviceManifest::settableAttributes(e.attr) ? kContinuationRecord : 0;
        if (e.isDir) {
            r.usedAfter += kDirRecord + attrs;
            continue;
        }
        const quint64 n = pieces(e.size);
        r.files++;
        r.liveBytes += e.size;
        r.usedAfter += kFileRecord + e.size + (n > 1 ? (n - 1) * kContinuationRecord : 0)
                       + kContinuationRecord + attrs;
    }
    r.gain = static_cast<qint64>(r.usedNow) - static_cast<qint64>(r.usedAfter);
    r.fits = r.usedAfter + capacity / 100 <= capacity;
    return r;
}

bool SsdReclaimer::scan(Job &job, QString &error)
{
    report(QObject::tr("Reading the contents of %1:…").arg(QLatin1Char(job.drive)), 0, 0);
    Drive info;
    const Enum<RFSV::errs> err = m_dev.fs->devinfo(job.drive, info);
    if (err != RFSV::E_PSI_GEN_NONE) {
        error = QObject::tr("Can't read drive %1: (%2)").arg(QLatin1Char(job.drive)).arg(text(err));
        return false;
    }
    if (info.getMediaType() != MediaType::kFlashDisk) {
        error = QObject::tr("Drive %1: is not a Flash SSD.").arg(QLatin1Char(job.drive));
        return false;
    }
    job.volume = QString::fromLatin1(info.getName().c_str());
    job.capacity = info.getSize();
    job.freeBefore = info.getSpace();
    return DeviceManifest::scanDrive(m_dev.fs, job.drive, m_codePage, job.entries, error,
                                     [this]() { return m_cancellable && m_cancel.load(); });
}

bool SsdReclaimer::backup(Job &job, bool readTwice, QString &error)
{
    m_doneBytes = 0;
    m_totalBytes = totalSize(job.entries) * (readTwice ? 2 : 1);
    if (!QDir().mkpath(job.dir + QLatin1Char('/') + QLatin1Char(job.drive))) {
        error = QObject::tr("Can't create the backup folder %1").arg(job.dir);
        return false;
    }

    for (const DeviceEntry &e : qAsConst(job.entries)) {
        if (m_cancel.load()) {
            error = QObject::tr("Cancelled.");
            return false;
        }
        const QString local = job.dir + QLatin1Char('/') + e.local;
        if (e.isDir) {
            if (QDir().mkpath(local)) continue;
            error = QObject::tr("Can't create the folder %1").arg(local);
            return false;
        }

        const QByteArray remote = e.remote.toLatin1();
        const QString again = job.dir + QLatin1String("/second-read.tmp");
        for (int pass = 0; pass < (readTwice ? 2 : 1); ++pass) {
            const QString target = pass == 0 ? local : again;
            m_what = (pass == 0 ? QObject::tr("Backing up %1") : QObject::tr("Checking %1"))
                         .arg(e.local);
            const Enum<RFSV::errs> err = m_dev.fs->copyFromPsion(
                remote.constData(), QFile::encodeName(target).constData(), this, &copyProgress);
            if (err != RFSV::E_PSI_GEN_NONE) {
                error = m_cancel.load() ? QObject::tr("Cancelled.")
                                        : QObject::tr("Couldn't read %1 (%2)").arg(e.local, text(err));
                return false;
            }
            const qint64 got = QFileInfo(target).size();
            if (got != static_cast<qint64>(e.size)) {
                error = QObject::tr("%1 is %2 bytes on the SSD but %3 bytes were saved.")
                            .arg(e.local).arg(e.size).arg(got);
                return false;
            }
            m_doneBytes += e.size;
        }
        if (readTwice) {
            const bool same = sameContents(local, again);
            QFile::remove(again);
            if (!same) {
                error = QObject::tr("%1 came out differently when read a second time.").arg(e.local);
                return false;
            }
        }
    }

    job.phase = Phase::BackedUp;
    if (!DeviceManifest::save(job.dir, job.entries) || !saveJob(job)) {
        error = QObject::tr("Couldn't write to the backup folder %1").arg(job.dir);
        return false;
    }
    ::sync();   // the PC copy is about to become the only one
    return true;
}

bool SsdReclaimer::checkBackup(const Job &job, QString &error) const
{
    for (const DeviceEntry &e : job.entries) {
        const QFileInfo fi(job.dir + QLatin1Char('/') + e.local);
        if (e.isDir ? fi.isDir()
                    : fi.isFile() && fi.isReadable() && fi.size() == static_cast<qint64>(e.size))
            continue;
        error = QObject::tr("The backup is incomplete: %1 is missing or has the wrong size.")
                    .arg(fi.filePath());
        return false;
    }
    return true;
}

bool SsdReclaimer::formatAndRestore(Job &job, QString &error, QStringList &warnings)
{
    m_cancellable = false;
    if (!checkBackup(job, error)) return false;

    // The confirmation may have been on screen for a while: make sure this is
    // still the same SSD with the same files.
    if (!untouched(job, &error)) {
        if (error.isEmpty())
            error = QObject::tr("The SSD changed after the backup was made. Nothing was erased; "
                                "please start again.");
        return false;
    }
    return format(job, error) && restore(job, error, warnings);
}

bool SsdReclaimer::untouched(const Job &job, QString *error)
{
    Job now;
    now.drive = job.drive;
    QString scanError;
    if (!scan(now, scanError)) {
        if (error) *error = scanError;
        return false;
    }
    return now.capacity == job.capacity && now.freeBefore == job.freeBefore
           && now.volume == job.volume && sameEntries(now.entries, job.entries);
}

bool SsdReclaimer::sameEntries(const QList<DeviceEntry> &a, const QList<DeviceEntry> &b)
{
    const auto known = byPath(a);
    if (a.size() != b.size()) return false;
    for (const DeviceEntry &e : b) {
        const auto it = known.constFind(e.remote.toUpper());
        if (it == known.constEnd() || it->isDir != e.isDir || it->size != e.size
            || it->siboTime != e.siboTime)
            return false;
    }
    return true;
}

bool SsdReclaimer::rightSsdInserted(const Job &job, QString &error)
{
    Drive info;
    const bool readable = m_dev.fs->devinfo(job.drive, info) == RFSV::E_PSI_GEN_NONE;
    if (readable && info.getMediaType() != MediaType::kFlashDisk) {
        error = QObject::tr("Drive %1: is not a Flash SSD.").arg(QLatin1Char(job.drive));
        return false;
    }

    bool ok = false;
    if (job.phase == Phase::Restoring) {
        ok = readable && info.getSize() == job.capacity
             && QString::fromLatin1(info.getName().c_str()) == job.volume;
    } else {
        // A half-formatted SSD has no readable files. If there are some, this is
        // another SSD — or ours, if we were stopped just before the format began.
        QList<DeviceEntry> found;
        QString ignored;
        ok = !DeviceManifest::scanDrive(m_dev.fs, job.drive, m_codePage, found, ignored)
             || found.isEmpty() || sameEntries(found, job.entries);
    }
    if (!ok)
        error = QObject::tr("The SSD in drive %1: isn't the one that was being restored. "
                            "Nothing was changed on it.").arg(QLatin1Char(job.drive));
    return ok;
}

bool SsdReclaimer::resume(Job &job, QString &error, QStringList &warnings)
{
    m_cancellable = false;
    if (!checkBackup(job, error)) return false;
    if (job.phase != Phase::Formatting && job.phase != Phase::Restoring) {
        error = QObject::tr("There is nothing to finish for this SSD.");
        return false;
    }
    if (!rightSsdInserted(job, error)) return false;
    if (job.phase == Phase::Formatting && !format(job, error)) return false;
    return restore(job, error, warnings);
}

bool SsdReclaimer::format(Job &job, QString &error)
{
    const Phase previous = job.phase;
    const QString what = QObject::tr("Formatting %1: — do not remove the SSD")
                             .arg(QLatin1Char(job.drive));
    report(what, 0, 0);

    job.phase = Phase::Formatting;
    if (!saveJob(job)) {
        job.phase = previous;
        error = QObject::tr("Couldn't write to the backup folder %1. Nothing was erased.")
                    .arg(job.dir);
        return false;
    }

    int handle = 0;
    int count = 0;
    Enum<RFSV::errs> err = m_dev.formatOpen(job.drive, handle, count);
    qInfo().noquote() << "[SsdReclaimer] format open" << QString(QLatin1Char(job.drive))
                      << "err=" << static_cast<int>(static_cast<RFSV::errs>(err))
                      << "handle=" << handle << "steps=" << count;
    QString failure;
    if (err != RFSV::E_PSI_GEN_NONE || count <= 0) {
        failure = QObject::tr("The Psion refused to format %1: (%2).")
                      .arg(QLatin1Char(job.drive)).arg(text(err));
    } else {
        // Each step reports progress as any value >= 0, and the end of the format
        // as E_PSI_FILE_EOF (PLIB Reference, p_read on a P_FFORMAT channel).
        // Treating progress as failure, and stopping there, is what corrupts an
        // SSD: never give up on a format for anything but a real error. The end
        // normally comes on the call after the counted ones; allow a few more in
        // case the count is off.
        for (int step = 0; step < count + 16; ++step) {
            err = m_dev.formatRead(handle);
            const int code = static_cast<int>(static_cast<RFSV::errs>(err));
            if (step < 3 || code < 0 || step + 1 >= count)
                qInfo().noquote() << "[SsdReclaimer] format step" << step + 1 << "of" << count
                                  << "returned" << code;
            if (code == RFSV::E_PSI_FILE_EOF) break;
            // The status arrives as one signed byte, so a progress value above
            // 127 reads as negative. The Psion's file and device errors run from
            // -1 to -69 (Psionics ERRCODES); nothing below that is a format error.
            if (code < 0 && code >= -69) {
                // Past the counted steps the format is done; the Psion may have
                // ended it without saying so. The check below settles it.
                if (step >= count) break;
                failure = QObject::tr("Formatting stopped at step %1 of %2 (%3).")
                              .arg(step + 1).arg(count).arg(text(err));
                break;
            }
            report(what, static_cast<quint64>(qMin(step + 1, count)),
                   static_cast<quint64>(count));
        }
    }
    if (!failure.isEmpty()) {
        error = failure;
        const int code = static_cast<int>(static_cast<RFSV::errs>(err));
        if (code == -25 || code == -24) {
            error += QObject::tr(" Writing to a Flash SSD needs strong batteries: put in "
                                 "fresh ones or plug in the mains adapter, then try again.");
        } else if (err == RFSV::E_PSI_FILE_LOCKED || err == RFSV::E_PSI_GEN_INUSE) {
            error += QObject::tr(" Something on the Psion is using drive %1:, such as an app "
                                 "installed there, a document open from it, or a font or "
                                 "keyboard file loaded from it. Close it, then try again.")
                         .arg(QLatin1Char(job.drive));
        }
        // The Psion may turn a format down before erasing anything, even after
        // accepting it (a locked drive fails the first step). If every file is
        // still there, as it was, the SSD is not half-formatted: say so, rather
        // than leave a job that insists on formatting it again.
        if (untouched(job)) {
            job.phase = Phase::BackedUp;
            saveJob(job);
            error += QObject::tr(" Nothing was erased.");
        }
        return false;
    }

    Drive info;
    err = m_dev.fs->devinfo(job.drive, info);
    const quint64 needed = estimate(job.entries, job.capacity, 0).usedAfter;
    if (err != RFSV::E_PSI_GEN_NONE || info.getSpace() + kCardHeader < needed) {
        error = QObject::tr("The SSD doesn't look empty after formatting.");
        return false;
    }

    // Repeating an interrupted format loses the label, and resume() compares it.
    job.volume = QString::fromLatin1(info.getName().c_str());
    job.phase = Phase::Restoring;
    if (!saveJob(job)) {
        error = QObject::tr("Couldn't write to the backup folder %1").arg(job.dir);
        return false;
    }
    return true;
}

bool SsdReclaimer::restore(Job &job, QString &error, QStringList &warnings)
{
    m_doneBytes = 0;
    m_totalBytes = totalSize(job.entries);

    for (const DeviceEntry &e : qAsConst(job.entries)) {
        const QByteArray remote = e.remote.toLatin1();
        PlpDirent there;
        const bool exists = m_dev.fs->fgeteattr(remote.constData(), there) == RFSV::E_PSI_GEN_NONE;

        if (e.isDir) {
            const Enum<RFSV::errs> err = exists ? Enum<RFSV::errs>(RFSV::E_PSI_GEN_NONE)
                                                : m_dev.fs->mkdir((remote + '\\').constData());
            if (err != RFSV::E_PSI_GEN_NONE) {
                error = QObject::tr("Couldn't create %1 (%2)").arg(e.local, text(err));
                return false;
            }
        } else if (!(exists && there.getSize() == e.size
                     && DeviceManifest::sameTime(there.getPsiTime().getSiboTime(), e.siboTime))) {
            // The time is set only after a complete copy, so a matching one marks
            // a file that an interrupted run already finished.
            m_what = QObject::tr("Restoring %1").arg(e.local);
            const Enum<RFSV::errs> err = m_dev.fs->copyToPsion(
                QFile::encodeName(job.dir + QLatin1Char('/') + e.local).constData(),
                remote.constData(), this, &copyProgress);
            if (err != RFSV::E_PSI_GEN_NONE) {
                error = QObject::tr("Couldn't restore %1 (%2)").arg(e.local, text(err));
                return false;
            }
        }
        // A mismatch isn't fatal here: verify() reports what really ended up wrong.
        DeviceManifest::restoreMetadata(m_dev.fs, e);
        m_doneBytes += e.size;
        report(m_what, m_doneBytes, m_totalBytes);
    }

    if (!verify(job, error, warnings)) return false;
    job.phase = Phase::Done;
    if (!saveJob(job))
        warnings.append(QObject::tr("Couldn't mark the job as finished in %1").arg(job.dir));
    return true;
}

bool SsdReclaimer::verify(const Job &job, QString &error, QStringList &warnings)
{
    report(QObject::tr("Checking the result…"), 0, 0);
    QList<DeviceEntry> entries;
    if (!DeviceManifest::scanDrive(m_dev.fs, job.drive, m_codePage, entries, error)) return false;
    const auto now = byPath(entries);
    for (const DeviceEntry &e : job.entries) {
        const auto it = now.constFind(e.remote.toUpper());
        if (it == now.constEnd() || it->isDir != e.isDir || it->size != e.size) {
            error = QObject::tr("%1 is missing or has the wrong size on the SSD.").arg(e.local);
            return false;
        }
        if (!e.isDir && !DeviceManifest::sameTime(it->siboTime, e.siboTime))
            warnings.append(QObject::tr("%1: date not restored").arg(e.local));
        if (DeviceManifest::settableAttributes(it->attr) != DeviceManifest::settableAttributes(e.attr))
            warnings.append(QObject::tr("%1: attributes not restored").arg(e.local));
    }
    return true;
}

bool SsdReclaimer::saveJob(const Job &job)
{
    QJsonObject o;
    o.insert(QStringLiteral("drive"), QString(QLatin1Char(job.drive)));
    o.insert(QStringLiteral("volume"), job.volume);
    o.insert(QStringLiteral("capacity"), static_cast<double>(job.capacity));
    o.insert(QStringLiteral("freeBefore"), static_cast<double>(job.freeBefore));
    o.insert(QStringLiteral("phase"), QString::fromLatin1(phaseName(job.phase)));
    const QByteArray json = QJsonDocument(o).toJson();
    QSaveFile f(jobPath(job.dir));
    return f.open(QIODevice::WriteOnly) && f.write(json) == json.size() && f.commit();
}

bool SsdReclaimer::loadJob(const QString &dir, Job &job)
{
    QFile f(jobPath(dir));
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    const QString drive = o.value(QStringLiteral("drive")).toString();
    const QString phase = o.value(QStringLiteral("phase")).toString();
    if (drive.size() != 1) return false;

    job = Job();
    job.dir = dir;
    job.drive = drive.at(0).toLatin1();
    job.volume = o.value(QStringLiteral("volume")).toString();
    job.capacity = static_cast<quint64>(o.value(QStringLiteral("capacity")).toDouble());
    job.freeBefore = static_cast<quint64>(o.value(QStringLiteral("freeBefore")).toDouble());
    for (Phase p : { Phase::BackedUp, Phase::Formatting, Phase::Restoring, Phase::Done }) {
        if (phase != QLatin1String(phaseName(p))) continue;
        job.phase = p;
        return DeviceManifest::load(dir, job.entries);
    }
    return false;
}

QList<SsdReclaimer::Job> SsdReclaimer::unfinishedJobs(const QString &backupRoot)
{
    QList<Job> out;
    const QFileInfoList dirs =
        QDir(backupRoot).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    for (const QFileInfo &fi : dirs) {
        Job job;
        if (loadJob(fi.absoluteFilePath(), job)
            && (job.phase == Phase::Formatting || job.phase == Phase::Restoring))
            out.append(job);
    }
    return out;
}
