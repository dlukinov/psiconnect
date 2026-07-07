#pragma once

#include <QString>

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

} // namespace AppSettings
