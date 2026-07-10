#pragma once

#include <QString>
#include <QStringList>

/**
 * Thin wrapper over QSettings for app-wide preferences that are not tied to a
 * particular PDA profile. Uses the organisation/application names configured in
 * main() so the backing store lives alongside the platform's other Qt settings.
 *
 * Currently holds the ncpd connection settings: which TCP port PsiConnect's
 * ncpd listens on (and the client connects to), and which ncpd executable to
 * launch. Exposing the port lets the user sidestep a system-wide ncpd that is
 * already squatting on the default port 7501.
 */
namespace AppSettings {

constexpr int kDefaultNcpdPort = 7501;

/** TCP port for ncpd (client + daemon). Falls back to 7501 if unset/invalid. */
int  ncpdPort();
void setNcpdPort(int port);

/** ncpd executable to launch (name resolved via PATH, or an absolute path). */
QString ncpdExecutable();
void    setNcpdExecutable(const QString &exe);

/** Most-recently uploaded local file paths (newest first), for quick re-selection. */
QStringList recentUploadPaths();
/** Record a path as most-recent (de-duplicated, capped at 16). */
void        addRecentUploadPath(const QString &path);
/** Forget all recent upload paths. */
void        clearRecentUploadPaths();

} // namespace AppSettings
