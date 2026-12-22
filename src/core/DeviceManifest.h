#pragma once

#include <QByteArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <functional>

class RFSV;

/**
 * One file or directory on the device, with what is needed to put it back
 * exactly as it was. The PC filesystem can't hold all of it (raw 8-bit names,
 * SIBO attributes), so it is stored next to a backup as device_files.json.
 */
struct DeviceEntry {
    QString  remote;        ///< full device path, byte-exact (Latin-1), no trailing '\'
    QString  local;         ///< path below the backup folder, e.g. "A/WRD/NOTES.WRD"
    bool     isDir{false};
    uint32_t size{0};
    uint32_t siboTime{0};   ///< raw SIBO time, so it round-trips independent of time zones
    uint32_t attr{0};       ///< RFSV::PSI_A_* bits
};

namespace DeviceManifest {

/** The attributes worth restoring; the others describe the entry, not a setting. */
uint32_t settableAttributes(uint32_t attr);

/**
 * PC file name for a raw device name: decoded with @p codePage when that is
 * reversible and safe, otherwise with the offending bytes written as %XX.
 */
QString localName(const QByteArray &rawName, const QByteArray &codePage);

/** Inverse of localName() for backups without a manifest. */
QByteArray deviceName(const QString &localName, const QByteArray &codePage);

/**
 * Recursively list @p drive, parents before children. Fails on the first
 * directory that can't be read rather than returning a partial list.
 */
bool scanDrive(RFSV *fs, char drive, const QByteArray &codePage,
               QList<DeviceEntry> &out, QString &error,
               const std::function<bool()> &cancelled = {});

/** Whether @p path matches one of the wildcard @p patterns, ignoring case. */
bool matchesExclude(const QStringList &patterns, const QString &path);

/**
 * Device paths of the files a backup of @p drives would copy, i.e. without
 * excluded files and folders. ROM drives are left out: nothing can hold a file
 * there open for writing. A drive that can't be read completely contributes
 * what was found; the backup itself reports the error.
 */
QStringList filesToBackUp(RFSV *fs, const QStringList &drives,
                          const QStringList &excludePatterns, const QByteArray &codePage);

/**
 * Put back the modification time and the read-only/hidden/system attributes
 * (SIBO only). Does nothing for values that already match: on Flash every such
 * change permanently uses space. Returns false if they still differ afterwards.
 */
bool restoreMetadata(RFSV *fs, const DeviceEntry &entry);

bool save(const QString &backupDir, const QList<DeviceEntry> &entries);
bool load(const QString &backupDir, QList<DeviceEntry> &entries);

/** Whether two SIBO times match, allowing for Flash's two-second resolution. */
bool sameTime(uint32_t a, uint32_t b);

}
