#pragma once

#include <QCoreApplication>   // Q_DECLARE_TR_FUNCTIONS
#include <QString>

class QWidget;
class ConnectionManager;

/**
 * Installs and uninstalls Psion application packages on the connected device,
 * in-process, with drive selection, duplicate detection, a cancellable progress
 * dialog and result message boxes. Shared by the App Manager and App Store.
 *
 * EPOC .sis packages are parsed and driven through the vendored SISInstaller over
 * the live RFSV connection (no external sisinstall); SIBO .app/.opa files are
 * copied to \APP\. Uninstall finds the residual .sis in \System\Install\ that
 * installed an app and removes the files it recorded.
 */
class SisInstaller
{
    Q_DECLARE_TR_FUNCTIONS(SisInstaller)

public:
    SisInstaller(ConnectionManager *cm, QWidget *dialogParent);

    /** Install a package to the connected device. Returns true if installed. */
    bool install(const QString &packagePath);

    /**
     * Uninstall an application. On EPOC, @p path is its \System\Apps\<app>\
     * folder; on SIBO it is the .app/.opa file. Returns true if removed.
     */
    bool uninstall(const QString &path, const QString &appName);

private:
    bool installEpocSis(const QString &sisPath);
    bool installSiboApp(const QString &appPath);
    bool uninstallEpocApp(const QString &appFolder, const QString &appName);
    bool uninstallSiboApp(const QString &appFilePath, const QString &appName);

    ConnectionManager *m_cm;
    QWidget           *m_parent;
};
