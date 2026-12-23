#pragma once

#include "DeviceManifest.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

#include "Enum.h"
#include "rfsv.h"

/**
 * Recovers dead space on a SIBO Flash SSD.
 *
 * Flash SSDs never reuse the space of deleted or overwritten files; only a
 * format does. So: copy everything to the PC, format, copy everything back.
 *
 * Between format() and the end of restore() the PC copy is the only one, so
 * progress is kept in a journal inside the backup folder. A job whose journal
 * says Formatting or Restoring can be picked up later with resume().
 *
 * All calls block and report through the callbacks; run them on a worker thread.
 */
class SsdReclaimer
{
public:
    enum class Phase { BackedUp, Formatting, Restoring, Done };

    struct Job {
        QString  dir;             ///< backup folder on the PC
        char     drive{'A'};
        QString  volume;
        quint64  capacity{0};
        quint64  freeBefore{0};
        Phase    phase{Phase::BackedUp};
        QList<DeviceEntry> entries;
    };

    struct Estimate {
        quint64 capacity{0};
        quint64 usedNow{0};
        quint64 liveBytes{0};     ///< total size of the files that exist now
        quint64 usedAfter{0};     ///< predicted, including filing-system records
        qint64  gain{0};          ///< usedNow - usedAfter; may be negative
        int     files{0};
        bool    fits{false};      ///< whether everything is sure to fit back

        quint64 freeAfter() const { return capacity > usedAfter ? capacity - usedAfter : 0; }
    };

    struct Device {
        RFSV *fs{nullptr};
        std::function<Enum<RFSV::errs>(char drive, int &handle, int &count)> formatOpen;
        std::function<Enum<RFSV::errs>(int handle)> formatRead;
    };

    /** (what is happening, done, total) — bytes when copying, steps when formatting. */
    using Progress = std::function<void(const QString &, quint64, quint64)>;

    SsdReclaimer(Device device, QByteArray codePage, Progress progress);

    /** Stops scan() and backup(). Ignored once the SSD has been touched. */
    void cancel() { m_cancel.store(true); }

    static Estimate estimate(const QList<DeviceEntry> &entries, quint64 capacity, quint64 free);

    /** Fill in job.entries, volume and sizes from the SSD. Reads only. */
    bool scan(Job &job, QString &error);

    /**
     * Copy every file to job.dir and check it. With @p readTwice each file is
     * read again and compared. Any single failure fails the whole backup.
     */
    bool backup(Job &job, bool readTwice, QString &error);

    /**
     * Format and restore. Refuses unless the backup is intact and the SSD still
     * holds exactly what was backed up.
     * @param warnings items restored with the wrong date or attributes
     */
    bool formatAndRestore(Job &job, QString &error, QStringList &warnings);

    /** Finish a job that was interrupted while Formatting or Restoring. */
    bool resume(Job &job, QString &error, QStringList &warnings);

    static bool saveJob(const Job &job);
    static bool loadJob(const QString &dir, Job &job);
    /** Jobs below @p backupRoot that left an SSD incomplete. */
    static QList<Job> unfinishedJobs(const QString &backupRoot);

private:
    bool checkBackup(const Job &job, QString &error) const;
    bool rightSsdInserted(const Job &job, QString &error);
    static bool sameEntries(const QList<DeviceEntry> &a, const QList<DeviceEntry> &b);
    /** Whether the SSD still holds exactly what @p job backed up. */
    bool untouched(const Job &job, QString *error = nullptr);
    bool format(Job &job, QString &error);
    bool restore(Job &job, QString &error, QStringList &warnings);
    bool verify(const Job &job, QString &error, QStringList &warnings);
    static int copyProgress(void *self, uint32_t total);
    void report(const QString &what, quint64 done, quint64 total) const;

    Device m_dev;
    QByteArray m_codePage;
    Progress m_progress;
    std::atomic<bool> m_cancel{false};
    bool m_cancellable{true};
    QString m_what;
    quint64 m_doneBytes{0};
    quint64 m_totalBytes{0};
};
