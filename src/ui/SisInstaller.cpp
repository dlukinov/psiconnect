#include "SisInstaller.h"

#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"

#include "rfsv.h"
#include "plpdirent.h"
#include "drive.h"
#include "Enum.h"
#include "psion.h"
#include "sisfile.h"
#include "sisfilerecord.h"
#include "sisinstaller.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include <QLocale>
#include <QMessageBox>
#include <QProgressDialog>
#include <QStringList>
#include <QTemporaryFile>

#include <functional>
#include <string>

namespace {

QString humanSize(qlonglong bytes)
{
    return QLocale::system().formattedDataSize(bytes);
}

// Adapts plptools' Psion install proxy onto our already-open RFSV connection,
// instead of letting it dial ncpd itself (a second session). Every device method
// delegates to our RFSV handle; connect()/disconnect() are no-ops so the installer
// never touches the connection lifetime. copyToPsion/copyFromPsion route their
// progress/abort callback through onProgress so the GUI can show progress and
// cancel a running transfer.
class AppInstallPsion : public Psion
{
public:
    explicit AppInstallPsion(RFSV *fs) : m_fs(fs) { s_active = this; }
    ~AppInstallPsion() override { if (s_active == this) s_active = nullptr; }

    // Return false to abort the running copy. Cumulative bytes copied so far for
    // the current file are passed in.
    std::function<bool(quint64)> onProgress;

    // Device path of the file currently being transferred (for the progress UI).
    QString currentTarget() const { return QString::fromLatin1(m_currentTarget); }

    bool connect() override { return m_fs != nullptr; }
    void disconnect() override {}   // we do not own the connection

    Enum<RFSV::errs> copyFromPsion(const char *const from, int fd, cpCallback_t) override
        { m_currentTarget = from; return m_fs->copyFromPsion(from, fd, &AppInstallPsion::progressThunk); }

    Enum<RFSV::errs> copyToPsion(const char *const from, const char *const to,
                                 void *, cpCallback_t) override
        { m_currentTarget = to; return m_fs->copyToPsion(from, to, this, &AppInstallPsion::progressThunk); }

    Enum<RFSV::errs> devinfo(const char drive, Drive &d) override
        { return m_fs->devinfo(drive, d); }
    Enum<RFSV::errs> devlist(uint32_t &devbits) override
        { return m_fs->devlist(devbits); }
    Enum<RFSV::errs> dir(const char *dir, PlpDir &files) override
        { return m_fs->dir(dir, files); }
    Enum<RFSV::errs> mkdir(const char *dir) override
        { return m_fs->mkdir(dir); }
    void remove(const char *name) override { m_fs->remove(name); }

    bool dirExists(const char *name) override
    {
        RFSVDirHandle h;
        const bool ok = (m_fs->opendir(RFSV::PSI_A_ARCHIVE, name, h) == RFSV::E_PSI_GEN_NONE);
        if (ok) m_fs->closedir(h);
        return ok;
    }

private:
    // copyToPsion passes `this` as the cookie; copyFromPsion(fd) passes null, so
    // fall back to the single active installer (only one runs at a time).
    static int progressThunk(void *cookie, uint32_t bytes)
    {
        auto *self = cookie ? static_cast<AppInstallPsion *>(cookie) : s_active;
        if (self && self->onProgress)
            return self->onProgress(bytes) ? 1 : 0;   // 0 aborts the transfer
        return 1;
    }

    RFSV *m_fs;
    QByteArray m_currentTarget;
    static AppInstallPsion *s_active;
};

AppInstallPsion *AppInstallPsion::s_active = nullptr;

// Ask which writable drive to install to (ROM excluded). Returns the chosen
// drive letter, or 0 if the user cancels.
char chooseInstallDrive(QWidget *parent, RFSV *fs, char suggested)
{
    uint32_t bits = 0;
    QStringList labels;
    QList<char> letters;
    if (fs->devlist(bits) == RFSV::E_PSI_GEN_NONE) {
        for (int i = 0; i < 26; ++i) {
            if (!(bits & (1u << i))) continue;
            Drive info;
            if (fs->devinfo(static_cast<char>('A' + i), info) != RFSV::E_PSI_GEN_NONE) continue;
            if (info.getMediaType() == MediaType::kROM) continue;   // can't install to ROM
            const char letter = static_cast<char>('A' + i);
            labels  << QObject::tr("%1:  (%2 free)").arg(QChar::fromLatin1(letter),
                        humanSize(static_cast<qlonglong>(info.getSpace())));
            letters << letter;
        }
    }
    if (letters.isEmpty())   return 'C';             // no info; default internal disk
    if (letters.size() == 1) return letters.first();

    int def = letters.indexOf(suggested);
    if (def < 0) def = letters.indexOf('C');
    if (def < 0) def = 0;
    bool ok = false;
    const QString choice = QInputDialog::getItem(parent, QObject::tr("Install Location"),
        QObject::tr("Install to which drive?"), labels, def, false, &ok);
    if (!ok) return 0;
    const int idx = labels.indexOf(choice);
    return (idx >= 0) ? letters[idx] : 'C';
}

}  // namespace

SisInstaller::SisInstaller(ConnectionManager *cm, QWidget *dialogParent)
    : m_cm(cm), m_parent(dialogParent)
{}

bool SisInstaller::install(const QString &packagePath)
{
    if (!m_cm->isConnected()) {
        QMessageBox::warning(m_parent, tr("Install"), tr("Not connected to a device."));
        return false;
    }
    if (m_cm->isDeviceBusy()) {
        QMessageBox::information(m_parent, tr("Install"),
            tr("The device is busy with another operation. Please try again in a moment."));
        return false;
    }
    auto *profile = m_cm->activeProfile();
    const bool isEpoc = !profile || (profile->platform() == PsionPlatform::EPOC);
    return isEpoc ? installEpocSis(packagePath) : installSiboApp(packagePath);
}

bool SisInstaller::uninstall(const QString &path, const QString &appName)
{
    if (!m_cm->isConnected() || m_cm->isDeviceBusy()) return false;
    auto *profile = m_cm->activeProfile();
    const bool isSibo = profile && profile->platform() == PsionPlatform::SIBO;
    return isSibo ? uninstallSiboApp(path, appName) : uninstallEpocApp(path, appName);
}

bool SisInstaller::installEpocSis(const QString &sisPath)
{
    RFSV *fs = m_cm->connection() ? m_cm->connection()->rfsvHandle() : nullptr;
    if (!fs) { QMessageBox::warning(m_parent, tr("Install"), tr("Not connected.")); return false; }

    // Load the package into memory.
    QFile file(sisPath);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(m_parent, tr("Install"), tr("Could not open %1.").arg(sisPath));
        return false;
    }
    QByteArray data = file.readAll();
    file.close();
    if (data.isEmpty()) {
        QMessageBox::warning(m_parent, tr("Install"), tr("The package file is empty."));
        return false;
    }

    // Parse the SIS package in-process (no external sisinstall). createCRCTable()
    // fills a static table the parser needs; calling it again is harmless.
    createCRCTable();
    uint8_t *buf = reinterpret_cast<uint8_t *>(data.data());
    SISFile sisFile;
    if (sisFile.fillFrom(buf, data.size()) != SIS_OK) {
        QMessageBox::warning(m_parent, tr("Install"),
            tr("This is not a valid EPOC .sis package, or it is corrupted."));
        return false;
    }
    const QString appName =
        QString::fromLatin1(reinterpret_cast<const char *>(sisFile.getName()));

    // Choose the target drive (ROM excluded); default to the package's suggestion.
    const char drive = chooseInstallDrive(m_parent, fs,
                          static_cast<char>(sisFile.m_header.m_installationDrive));
    if (drive == 0) return false;   // user canceled

    bool canceled = false, declined = false;
    SisRC rc = SIS_OK;
    {
        m_cm->setDeviceBusy(true);
        struct Scope { ConnectionManager *cm; ~Scope() { cm->setDeviceBusy(false); } } scope{m_cm};

        QProgressDialog dlg(tr("Checking existing installation…"), tr("Cancel"), 0, 0, m_parent);
        dlg.setWindowTitle(tr("Install"));
        dlg.setWindowModality(Qt::ApplicationModal);
        dlg.setMinimumDuration(0);
        dlg.setValue(0);

        AppInstallPsion psion(fs);
        QString phase = tr("Checking existing installation…");
        psion.onProgress = [&](quint64 bytes) -> bool {
            const QString f = psion.currentTarget().section(QLatin1Char('\\'), -1);
            dlg.setLabelText(f.isEmpty() ? phase
                : tr("%1\n\nCopying %2  (%3)").arg(phase, f, humanSize(static_cast<qlonglong>(bytes))));
            QCoreApplication::processEvents();
            if (dlg.wasCanceled()) { canceled = true; return false; }
            return true;
        };

        SISInstaller installer;
        installer.setPsion(&psion);
        installer.setDrive(drive);

        // Already-installed check by application UID (the identity EPOC uses).
        SISFile *existing = installer.findInstalled(&sisFile);
        if (!canceled && existing) {
            const auto btn = QMessageBox::question(&dlg, tr("Already Installed"),
                tr("An application with the same ID is already installed "
                   "(installed version %1.%2; this package is version %3.%4).\n\n"
                   "Install anyway? The installed version will be replaced.")
                    .arg(existing->m_header.m_major).arg(existing->m_header.m_minor)
                    .arg(sisFile.m_header.m_major).arg(sisFile.m_header.m_minor),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (btn != QMessageBox::Yes) declined = true;
        }
        if (!canceled && !declined) {
            phase = tr("Installing %1…").arg(appName);
            dlg.setLabelText(phase);
            rc = installer.run(&sisFile, buf, data.size());
        }
        dlg.close();
    }   // device busy released here

    if (canceled) {
        QMessageBox::information(m_parent, tr("Install"),
            tr("Installation of %1 was canceled — it may be partially installed.").arg(appName));
        return false;
    }
    if (declined) return false;
    if (rc == SIS_OK) {
        QMessageBox::information(m_parent, tr("Installation Complete"),
            tr("%1 was installed to drive %2:.").arg(appName, QChar::fromLatin1(drive)));
        return true;
    }
    if (rc == SIS_ABORTED) {
        QMessageBox::information(m_parent, tr("Install"),
            tr("Installation of %1 was aborted.").arg(appName));
        return false;
    }
    QMessageBox::warning(m_parent, tr("Installation Failed"),
        tr("Could not install %1 (SIS error %2).").arg(appName).arg(static_cast<int>(rc)));
    return false;
}

bool SisInstaller::installSiboApp(const QString &appPath)
{
    RFSV *fs = m_cm->connection() ? m_cm->connection()->rfsvHandle() : nullptr;
    if (!fs) { QMessageBox::warning(m_parent, tr("Install"), tr("Not connected.")); return false; }

    m_cm->setDeviceBusy(true);
    const QFileInfo fi(appPath);
    const std::string dest = std::string("M:\\APP\\") + fi.fileName().toStdString();
    const Enum<RFSV::errs> err =
        fs->copyToPsion(appPath.toStdString().c_str(), dest.c_str(), nullptr, nullptr);
    m_cm->setDeviceBusy(false);

    if (err == RFSV::E_PSI_GEN_NONE) {
        QMessageBox::information(m_parent, tr("Installation Complete"),
            tr("Copied %1 to %2.").arg(fi.fileName(), QString::fromStdString(dest)));
        return true;
    }
    QMessageBox::warning(m_parent, tr("Installation Failed"),
        tr("Copy failed (error %1).").arg(QString::fromStdString(err.toString())));
    return false;
}

bool SisInstaller::uninstallEpocApp(const QString &appFolder, const QString &appName)
{
    RFSV *fs = m_cm->connection() ? m_cm->connection()->rfsvHandle() : nullptr;
    if (!fs) return false;

    // Match residual paths that may be drive-substituted ('!' or a letter) by
    // comparing the drive-less remainder of the path.
    auto stripDrive = [](const QString &p) -> QString {
        return (p.size() >= 2 && p[1] == QLatin1Char(':')) ? p.mid(2) : p;
    };
    const QString folderKey = stripDrive(appFolder);   // e.g. \System\Apps\Foo\

    // fillFrom() validates a header CRC against this static table; without it every
    // parse fails ("bad crc").
    createCRCTable();

    bool canceled = false, declined = false, removed = false;
    QString matchedResidual;      // device path of the residual .sis that owns this app
    QByteArray matchedBytes;      // its bytes (kept alive for the uninstall)
    {
        m_cm->setDeviceBusy(true);
        struct Scope { ConnectionManager *cm; ~Scope() { cm->setDeviceBusy(false); } } scope{m_cm};

        QProgressDialog dlg(tr("Removing %1…").arg(appName), tr("Cancel"), 0, 0, m_parent);
        dlg.setWindowTitle(tr("Remove Application"));
        dlg.setWindowModality(Qt::ApplicationModal);
        dlg.setMinimumDuration(0);
        dlg.setValue(0);

        // Find the installed package that put files under this app's folder, by
        // scanning the residual .sis files in C:\System\Install\.
        const QString installDir = QStringLiteral("C:\\System\\Install\\");
        PlpDir residuals;
        const QByteArray dirPattern = (installDir + QLatin1Char('*')).toLatin1();
        if (fs->dir(dirPattern.constData(), residuals) == RFSV::E_PSI_GEN_NONE) {
            for (auto &e : residuals) {
                if (dlg.wasCanceled()) { canceled = true; break; }
                if (!m_cm->isConnected()) break;
                const QString name = QString::fromLatin1(e.getName());
                if (!name.endsWith(QLatin1String(".sis"), Qt::CaseInsensitive)) continue;
                dlg.setLabelText(tr("Removing %1…\n\nChecking %2").arg(appName, name));
                QCoreApplication::processEvents();

                const QString devicePath = installDir + name;
                QTemporaryFile tmp;
                if (!tmp.open()) continue;
                const QString local = tmp.fileName();
                tmp.close();
                if (fs->copyFromPsion(devicePath.toLatin1().constData(),
                                      local.toLatin1().constData(), nullptr, nullptr)
                        != RFSV::E_PSI_GEN_NONE)
                    continue;
                QFile lf(local);
                if (!lf.open(QIODevice::ReadOnly)) continue;
                const QByteArray bytes = lf.readAll();
                lf.close();
                if (bytes.isEmpty()) continue;

                SISFile pkg;
                if (pkg.fillFrom(reinterpret_cast<uint8_t *>(const_cast<char *>(bytes.constData())),
                                 bytes.size()) != SIS_OK)
                    continue;
                bool hit = false;
                for (int i = 0; i < pkg.m_header.m_nfiles && !hit; ++i) {
                    uint8_t *dp = pkg.m_fileRecords[i].getDestPtr();
                    if (!dp) continue;
                    const QString dest = QString::fromLatin1(
                        reinterpret_cast<const char *>(dp), pkg.m_fileRecords[i].m_destLength);
                    if (stripDrive(dest).startsWith(folderKey, Qt::CaseInsensitive))
                        hit = true;
                }
                if (hit) { matchedResidual = devicePath; matchedBytes = bytes; break; }
            }
        }

        if (!canceled && !matchedResidual.isEmpty()) {
            SISFile pkg;
            pkg.fillFrom(reinterpret_cast<uint8_t *>(matchedBytes.data()), matchedBytes.size());
            const auto btn = QMessageBox::question(&dlg, tr("Remove Application"),
                tr("Remove %1?\n\nThis deletes the %2 file(s) it installed and its "
                   "uninstall record. Files you created are not affected.")
                    .arg(appName).arg(pkg.m_header.m_installationFiles),
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
            if (btn == QMessageBox::Yes) {
                dlg.setLabelText(tr("Removing %1…").arg(appName));
                QCoreApplication::processEvents();
                AppInstallPsion psion(fs);
                SISInstaller inst;
                inst.setPsion(&psion);
                inst.uninstall(&pkg);                               // delete installed files
                fs->remove(matchedResidual.toLatin1().constData()); // delete the residual .sis
                removed = true;
            } else {
                declined = true;
            }
        }
        dlg.close();
    }   // device busy released here

    if (canceled || declined) return false;
    if (removed) {
        QMessageBox::information(m_parent, tr("Application Removed"),
            tr("%1 was removed from the device.").arg(appName));
        return true;
    }
    QMessageBox::information(m_parent, tr("Remove Application"),
        tr("%1 has no .sis uninstall record on the device — it may have been "
           "copied there manually rather than installed from a package.\n\n"
           "You can delete its files in the File Manager.").arg(appName));
    return false;
}

bool SisInstaller::uninstallSiboApp(const QString &appFilePath, const QString &appName)
{
    RFSV *fs = m_cm->connection() ? m_cm->connection()->rfsvHandle() : nullptr;
    if (!fs) return false;

    if (QMessageBox::question(m_parent, tr("Remove Application"),
            tr("Remove %1 from the device?").arg(appName),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return false;

    m_cm->setDeviceBusy(true);
    const Enum<RFSV::errs> err = fs->remove(appFilePath.toLatin1().constData());
    m_cm->setDeviceBusy(false);

    if (err == RFSV::E_PSI_GEN_NONE) {
        QMessageBox::information(m_parent, tr("Application Removed"),
            tr("%1 was removed from the device.").arg(appName));
        return true;
    }
    QMessageBox::warning(m_parent, tr("Remove Failed"),
        tr("Could not remove %1 (error %2).")
            .arg(appName, QString::fromStdString(err.toString())));
    return false;
}
