#include "OpenFileGuard.h"

#include "PlpConnection.h"
#include "ui/FileListMessage.h"

#include "rpcs.h"
#include "rfsv.h"

#include <QDebug>
#include <QEventLoop>
#include <QMap>
#include <QProgressDialog>
#include <QPushButton>
#include <QSet>
#include <QTimer>

namespace {

QString normalizeProcessName(const char *raw)
{
    if (!raw) return {};
    QString p = QString::fromLocal8Bit(raw).trimmed();
    const int ctrl = p.indexOf(QChar(6));
    if (ctrl >= 0) p = p.left(ctrl);
    return p.trimmed();
}

QString processBaseName(const QString &proc)
{
    const int idx = proc.indexOf(QStringLiteral(".$"));
    if (idx > 0) return proc.left(idx);
    return proc;
}

// What to call the owner in the file list: "WORD", not "WORD.$12". When only
// fuser answered, the "owner" is the document's own path, which names no app.
QString appLabel(const QString &proc)
{
    const QString base = processBaseName(proc).trimmed();
    if (base.isEmpty() || base.contains(QLatin1Char('\\')) || base.contains(QLatin1Char(':')))
        return QObject::tr("(unknown app)");
    return base;
}

int fileCount(const QMap<QString, QStringList> &processToFiles)
{
    int n = 0;
    for (const QStringList &files : processToFiles) n += files.size();
    return n;
}

// The files go in a scrollable list: a whole drive's worth would push a plain
// message box off the screen.
void fillFileList(FileListMessage &box, const QMap<QString, QStringList> &processToFiles)
{
    box.setColumns({ QObject::tr("File"), QObject::tr("Open in") });
    for (auto it = processToFiles.constBegin(); it != processToFiles.constEnd(); ++it)
        for (const QString &file : it.value()) box.addRow({ file, appLabel(it.key()) });
}

QString appList(const QMap<QString, QStringList> &processToFiles)
{
    QStringList apps;
    for (auto it = processToFiles.constBegin(); it != processToFiles.constEnd(); ++it) {
        const QString app = appLabel(it.key());
        if (!apps.contains(app)) apps.append(app);
    }
    return apps.join(QStringLiteral(", "));
}

QString processIdFromPsiProcess(PsiProcess &p)
{
    const QString name = QString::fromLocal8Bit(p.getName()).trimmed();
    const int pid = p.getPID();
    if (name.isEmpty() || pid <= 0) return {};
    return QStringLiteral("%1.$%2").arg(name).arg(pid);
}

// Fallback owner detection for when fuser doesn't surface a lock (observed on
// SIBO Agenda/Data files): match the file against each running process's command
// line, which on SIBO includes the open document path. Returns the owner in
// "name.$pid" form when possible.
QString ownerFromProcessList(processList &running, const QString &path)
{
    const QString upPath = path.toUpper();
    const int slash = path.lastIndexOf(QLatin1Char('\\'));
    const QString fileName = (slash >= 0 ? path.mid(slash + 1) : path).toUpper();
    const QString dirPath = (slash >= 0 ? path.left(slash + 1) : QString()).toUpper();
    const int dot = fileName.lastIndexOf(QLatin1Char('.'));
    const QString baseName = (dot > 0 ? fileName.left(dot) : fileName); // e.g. AGENDA

    // Best (full path) match wins; otherwise fall back through progressively
    // looser matches since SIBO apps report the open document in varying forms —
    // and some don't expose it in the args at all, in which case the process
    // NAME (e.g. "DATA" for DATA.DBF, "AGENDA" for AGENDA.AGN) is the only clue.
    PsiProcess *looseHit = nullptr;
    for (PsiProcess &proc : running) {
        // Device paths are byte-exact Latin-1 throughout, so decode the same way.
        const QString args = QString::fromLatin1(proc.getArgs()).toUpper();
        const QString name = QString::fromLatin1(proc.getName()).trimmed().toUpper();

        if (!args.isEmpty() && args.contains(upPath)) {   // precise full-path match
            const QString id = processIdFromPsiProcess(proc);
            return id.isEmpty() ? QString::fromLocal8Bit(proc.getName()).trimmed() : id;
        }

        const bool argMatch = !args.isEmpty()
            && ((!fileName.isEmpty() && args.contains(fileName))
                || (!baseName.isEmpty() && args.contains(baseName))
                || (!dirPath.isEmpty() && args.contains(dirPath)));
        // The process name may be the bare app name ("DATA"/"AGENDA") or the full
        // document path; match either against the file's base name (≥3 chars to
        // avoid silly collisions).
        const bool nameMatch = !name.isEmpty() && baseName.size() >= 3
            && (name == baseName || name == fileName
                || name.contains(baseName) || name.contains(fileName));

        if (!looseHit && (argMatch || nameMatch))
            looseHit = &proc;
    }

    if (looseHit) {
        const QString id = processIdFromPsiProcess(*looseHit);
        return id.isEmpty() ? QString::fromLocal8Bit(looseHit->getName()).trimmed() : id;
    }
    return {};
}

// Whether a process with the given name (matched on the part before ".$pid") is
// in the running list.
bool runningHasName(processList &running, const QString &name)
{
    if (name.isEmpty()) return false;
    const QString base = name.section(QStringLiteral(".$"), 0, 0).trimmed();
    for (PsiProcess &proc : running) {
        const QString procName = QString::fromLocal8Bit(proc.getName()).trimmed();
        if (!procName.isEmpty()
            && (procName.compare(base, Qt::CaseInsensitive) == 0
                || procName.compare(name, Qt::CaseInsensitive) == 0)) {
            return true;
        }
    }
    return false;
}

// NCP_PROG_RUNNING (0x04): the protocol's designated way to confirm a stop
// completed. queryProgram() returns E_PSI_GEN_NONE while the process is still
// running and E_PSI_FILE_NXIST once it has gone. Returns true if any of the
// named processes is still alive.
bool anyTargetRunning(RPCS *rpcs, const QStringList &procs)
{
    for (const QString &p : procs) {
        if (p.isEmpty()) continue;
        const QByteArray bytes = p.toLocal8Bit();
        if (rpcs->queryProgram(bytes.constData()) == RFSV::E_PSI_GEN_NONE)
            return true;
    }
    return false;
}

QStringList buildStopCandidates(RPCS *rpcs, const QString &ownerName)
{
    QStringList candidates;
    if (ownerName.isEmpty()) return candidates;

    candidates.append(ownerName);

    const QString base = processBaseName(ownerName).trimmed();
    if (!base.isEmpty() && !candidates.contains(base)) {
        candidates.append(base);
    }

    processList running;
    if (rpcs->queryPrograms(running) != RFSV::E_PSI_GEN_NONE) {
        return candidates;
    }

    for (PsiProcess &proc : running) {
        const QString procName = QString::fromLocal8Bit(proc.getName()).trimmed();
        if (procName.isEmpty()) continue;
        if (procName.compare(base, Qt::CaseInsensitive) != 0) continue;

        const QString procId = processIdFromPsiProcess(proc);
        if (!procId.isEmpty() && !candidates.contains(procId)) {
            candidates.prepend(procId);
        }
    }

    return candidates;
}

// Ask the device to stop each owning app, then wait until the files are actually
// released *and* those apps have really terminated (or we time out). Returns the
// owners the device refused to stop, for reporting.
//
// stopProgram() only *asks* the Psion to quit — the app then flushes and releases
// the file asynchronously, and may even raise a "Save changes?" dialog — so its
// return code is best-effort diagnostics and the real gate is re-probing below.
// We pump the event loop rather than blocking so the UI stays responsive.
QStringList stopOwnersAndWait(RPCS *rpcs,
                              PlpConnection *connection,
                              const QMap<QString, QStringList> &processToFiles,
                              const QStringList &filesToRecheck)
{
    QStringList stopErrors;
    QStringList stoppedProcs;

    for (auto it = processToFiles.constBegin(); it != processToFiles.constEnd(); ++it) {
        const QStringList stopCandidates = buildStopCandidates(rpcs, it.key());
        Enum<RFSV::errs> lastErr = RFSV::E_PSI_GEN_FAIL;
        bool requested = false;

        for (const QString &candidate : stopCandidates) {
            const QByteArray procBytes = candidate.toLocal8Bit();
            const Enum<RFSV::errs> err = rpcs->stopProgram(procBytes.constData());
            lastErr = err;
            if (err == RFSV::E_PSI_GEN_NONE || err == RFSV::E_PSI_FILE_EOF) {
                requested = true;
                stoppedProcs.append(candidate);   // confirm this one terminates below
                break;
            }
        }

        if (!requested) {
            stopErrors.append(QObject::tr("%1 (%2)")
                                  .arg(it.key(), QString::fromStdString(lastErr.toString())));
        }
    }

    const int pollIntervalMs = 300;
    const int maxWaitMs = 6000;
    QList<OpenFileConflict> remaining = OpenFileGuard::findOpenFiles(connection, filesToRecheck);
    for (int waited = 0;
         (!remaining.isEmpty() || anyTargetRunning(rpcs, stoppedProcs)) && waited < maxWaitMs;
         waited += pollIntervalMs) {
        QEventLoop loop;
        QTimer::singleShot(pollIntervalMs, &loop, &QEventLoop::quit);
        loop.exec();
        remaining = OpenFileGuard::findOpenFiles(connection, filesToRecheck);
    }
    return stopErrors;
}

}

QList<OpenFileConflict> OpenFileGuard::findOpenFiles(PlpConnection *connection,
                                                     const QStringList &remoteFiles,
                                                     const std::function<bool(int)> &progress)
{
    QList<OpenFileConflict> out;
    if (!connection) return out;

    RPCS *rpcs = connection->rpcsHandle();
    RFSV *fs = connection->rfsvHandle();
    if (!rpcs || !fs) return out;
    const bool sibo = fs->getProtocolVersion() == 3;

    // The running-process list is the reliable way to find a *stoppable* owner:
    // fuser (NCP_STOP_FILE) gives the document, not a process name you can pass
    // to stopProgram, so the owner is looked up in this list instead.
    processList running;
    const Enum<RFSV::errs> qpErr = rpcs->queryPrograms(running);
    qWarning().noquote() << "[OpenFileGuard] queryPrograms err="
                         << static_cast<int>(qpErr)
                         << "count=" << static_cast<int>(running.size());
    for (PsiProcess &proc : running) {
        qWarning().noquote() << "    proc name='"
                             << QString::fromLocal8Bit(proc.getName()).trimmed()
                             << "' pid=" << proc.getPID()
                             << "args='" << QString::fromLocal8Bit(proc.getArgs()).trimmed()
                             << "'";
    }

    QSet<QString> seen;
    int index = 0;
    for (const QString &path : remoteFiles) {
        if (progress && !progress(index++)) break;
        if (path.isEmpty()) continue;
        const QString key = path.toUpper();
        if (seen.contains(key)) continue;
        seen.insert(key);

        const QByteArray bytes = path.toLatin1();
        QString processName;
        bool stoppable = false;

        if (sibo) {
            // SIBO's fuser (NCP_STOP_FILE) answers every file as if it were open,
            // echoing the name back without its drive letter, so it proves nothing.
            // Open the file the way a copy reads it instead: shared read-only, which
            // fails with E_PSI_FILE_LOCKED only while an app holds it open. Reading
            // writes nothing, not even on a Flash SSD.
            uint32_t handle = 0;
            const Enum<RFSV::errs> err =
                fs->fopen(fs->opMode(RFSV::PSI_O_RDONLY), bytes.constData(), handle);
            if (err == RFSV::E_PSI_GEN_NONE) {
                fs->fclose(handle);
                continue;
            }
            // Anything but a lock (the file has gone, say) is for the operation
            // itself to report.
            if (err != RFSV::E_PSI_FILE_LOCKED && err != RFSV::E_PSI_GEN_INUSE) continue;
            processName = ownerFromProcessList(running, path);
            stoppable = !processName.isEmpty();
            qWarning().noquote() << "[OpenFileGuard]" << path << "open err="
                                 << static_cast<int>(err) << "=> processName=" << processName;
        } else {
            // EPOC: a clean NCP_STOP_FILE reply means the file is open. Its "owner"
            // may be the document rather than a stoppable process.
            char owner[256] = {0};
            const Enum<RFSV::errs> fuserErr =
                rpcs->fuser(bytes.constData(), owner, sizeof(owner));
            if (fuserErr != RFSV::E_PSI_GEN_NONE) continue;
            const QString fuserOwner = normalizeProcessName(owner);

            // Find the real, stoppable process holding this file.
            processName = ownerFromProcessList(running, path);
            stoppable = !processName.isEmpty();
            // Only treat fuser's string as stoppable if it names a running process.
            if (!stoppable && runningHasName(running, fuserOwner)) {
                processName = fuserOwner;
                stoppable = true;
            }
            // The device confirmed the lock even if we couldn't map it to something
            // we can stop. Report it anyway so the caller can make the user close
            // it — silently dropping it here is what let a backup sail past the
            // check and then die mid-transfer on E_PSI_FILE_LOCKED.
            if (processName.isEmpty()) {
                if (fuserOwner.isEmpty()) continue;   // no evidence at all
                processName = fuserOwner;
            }
            qWarning().noquote() << "[OpenFileGuard]" << path
                                 << "fuserOwner=" << fuserOwner
                                 << "=> processName=" << processName
                                 << "stoppable=" << stoppable;
        }

        OpenFileConflict c;
        c.filePath = path;
        c.processName = processName;
        c.stoppable = stoppable;
        out.append(c);
    }

    return out;
}

bool OpenFileGuard::promptAndClose(QWidget *parent,
                                   PlpConnection *connection,
                                   const QString &operationName,
                                   const QStringList &remoteFiles,
                                   QString *errorMessage,
                                   QStringList *skippedFiles)
{
    if (errorMessage) errorMessage->clear();
    if (!connection || remoteFiles.isEmpty()) return true;

    RPCS *rpcs = connection->rpcsHandle();
    if (!rpcs) return true;

    // Scan the whole set once; after that only re-probe the files that were
    // actually blocking, so a retry doesn't re-walk an entire backup set.
    QStringList toCheck = remoteFiles;

    forever {
        QList<OpenFileConflict> conflicts;
        if (toCheck.size() > 20) {
            // A whole drive can take a while over the serial link.
            QProgressDialog dlg(QObject::tr("Checking for files that are open on the Psion…"),
                                QObject::tr("Cancel"), 0, toCheck.size(), parent);
            dlg.setWindowTitle(operationName);
            dlg.setWindowModality(Qt::WindowModal);
            dlg.setMinimumDuration(500);
            bool stopped = false;
            conflicts = findOpenFiles(connection, toCheck, [&](int i) {
                dlg.setValue(i);   // runs the event loop, so the link may drop here
                stopped = dlg.wasCanceled() || connection->rpcsHandle() != rpcs;
                return !stopped;
            });
            if (stopped) {
                if (errorMessage) *errorMessage = QObject::tr("Operation canceled.");
                return false;
            }
        } else {
            conflicts = findOpenFiles(connection, toCheck);
        }
        if (conflicts.isEmpty()) return true;

        toCheck.clear();
        QMap<QString, QStringList> stoppable;
        for (const OpenFileConflict &c : conflicts) {
            toCheck.append(c.filePath);
            if (c.stoppable)
                stoppable[c.processName].append(c.filePath);
        }

        // 1) Close whatever the device will let us stop from here.
        QStringList stopErrors;
        if (!stoppable.isEmpty()) {
            const int n = fileCount(stoppable);
            FileListMessage box(QMessageBox::Warning, operationName,
                QObject::tr("%n file(s) are open on the Psion.", "", n), parent);
            box.setText(QObject::tr("%1 needs them closed first. They are open in: %2.\n\n"
                                    "PsiConnect can close these apps for you. An app with "
                                    "unsaved changes may ask on the Psion whether to save them.")
                            .arg(operationName, appList(stoppable)));
            fillFileList(box, stoppable);
            QPushButton *closeBtn = box.addButton(QObject::tr("Close Apps"),
                                                  QDialogButtonBox::AcceptRole);
            QPushButton *skipBtn = skippedFiles
                ? box.addButton(QObject::tr("Skip These Files"), QDialogButtonBox::DestructiveRole)
                : nullptr;
            box.addButton(QDialogButtonBox::Cancel);
            box.setDefaultButton(closeBtn);
            box.exec();

            if (skipBtn && box.clickedButton() == skipBtn) {
                *skippedFiles += toCheck;   // proceed without the locked files
                return true;
            }
            if (box.clickedButton() != closeBtn) {
                if (errorMessage)
                    *errorMessage = QObject::tr("Canceled: %n file(s) are open on the Psion.",
                                                "", n);
                return false;
            }
            stopErrors = stopOwnersAndWait(rpcs, connection, stoppable, toCheck);
        }

        const QList<OpenFileConflict> remaining = findOpenFiles(connection, toCheck);
        if (remaining.isEmpty()) return true;

        // 2) Whatever is still locked has to be closed on the device by hand —
        // typically an EPOC app whose owner we can name but can't stop. Offer a
        // retry so the operation is *gated* on the files being free, rather than
        // proceeding and dying mid-transfer with E_PSI_FILE_LOCKED.
        toCheck.clear();
        QMap<QString, QStringList> stillOpen;
        for (const OpenFileConflict &c : remaining) {
            toCheck.append(c.filePath);
            stillOpen[c.processName].append(c.filePath);
        }

        const int n = fileCount(stillOpen);
        FileListMessage box(QMessageBox::Warning, operationName,
            QObject::tr("%n file(s) are still open on the Psion.", "", n), parent);
        QString text = QObject::tr("%1 needs them closed first, and PsiConnect couldn't close "
                                   "the apps that have them open (%2). Close them on the Psion, "
                                   "then press Retry.")
                           .arg(operationName, appList(stillOpen));
        if (!stopErrors.isEmpty()) {
            text += QObject::tr("\n\nThe Psion declined to close: %1. If an app is showing a "
                                "\"Save changes?\" prompt on the Psion, answer it first.")
                        .arg(stopErrors.join(QStringLiteral(", ")));
        }
        box.setText(text);
        fillFileList(box, stillOpen);
        QPushButton *retryBtn = box.addButton(QDialogButtonBox::Retry);
        QPushButton *skipBtn = skippedFiles
            ? box.addButton(QObject::tr("Skip These Files"), QDialogButtonBox::DestructiveRole)
            : nullptr;
        box.addButton(QDialogButtonBox::Cancel);
        box.setDefaultButton(retryBtn);
        box.exec();

        if (skipBtn && box.clickedButton() == skipBtn) {
            *skippedFiles += toCheck;   // proceed without the still-locked files
            return true;
        }
        if (box.clickedButton() != retryBtn) {
            if (errorMessage)
                *errorMessage = QObject::tr("Canceled: %n file(s) are open on the Psion.", "", n);
            return false;
        }
        // else: loop and re-probe the still-locked files
    }
}

namespace {

// The System screen, window server, link servers and so on: stopping one of
// these from the PC could take the Psion or the link down with it.
bool isSystemProcess(PsiProcess &p)
{
    return QString::fromLatin1(p.getName()).trimmed().startsWith(QLatin1String("SYS$"),
                                                                 Qt::CaseInsensitive);
}

}

bool OpenFileGuard::promptCloseDriveUsers(QWidget *parent,
                                          PlpConnection *connection,
                                          const QString &operationName,
                                          char drive)
{
    RPCS *rpcs = connection ? connection->rpcsHandle() : nullptr;
    if (!rpcs) return true;
    const QChar letter = QLatin1Char(drive);

    forever {
        processList users;
        const Enum<RFSV::errs> err = rpcs->queryDrive(drive, users);
        qWarning().noquote() << "[OpenFileGuard] programs using" << QString(letter) + ':'
                             << "err=" << static_cast<int>(err)
                             << "count=" << static_cast<int>(users.size());
        if (err != RFSV::E_PSI_GEN_NONE || users.empty()) return true;

        QStringList closable;
        bool system = false;
        bool ownServer = false;
        QList<QStringList> rows;
        for (PsiProcess &p : users) {
            const QString name = QString::fromLatin1(p.getName()).trimmed();
            const QString args = QString::fromLatin1(p.getArgs()).trimmed();
            const QString id = processIdFromPsiProcess(p);
            qWarning().noquote() << "    " << id << "args='" << args << "'";
            const bool sys = isSystemProcess(p);
            system |= sys;
            ownServer |= name.compare(QLatin1String("SYS$RPCS"), Qt::CaseInsensitive) == 0;
            if (!sys && !id.isEmpty()) closable.append(id);
            // The tildes in a SIBO command line are separators (zero bytes).
            QString shown = args;
            shown.replace(QLatin1Char('~'), QLatin1Char(' '));
            rows.append({ name, sys ? QObject::tr("Part of the Psion's system") : QString(),
                          shown.simplified() });
        }

        FileListMessage box(QMessageBox::Warning, operationName,
            QObject::tr("%n program(s) on the Psion are using drive %1:.", "",
                        static_cast<int>(users.size())).arg(letter),
            parent);
        QString text = QObject::tr("The Psion won't format %1: while they have files open "
                                   "on it.").arg(letter);
        if (!closable.isEmpty())
            text += QObject::tr("\n\nPsiConnect can close the apps for you. An app with "
                                "unsaved changes may ask on the Psion whether to save them.");
        if (system)
            text += QObject::tr("\n\nPrograms marked as part of the Psion's system can't be "
                                "closed from here. They may have loaded something from %1:, "
                                "such as a font or a keyboard file: set the Psion to stop "
                                "using it, then press Retry.").arg(letter);
        if (ownServer)
            text += QObject::tr("\n\nSYS$RPCS is PsiConnect's own helper on the Psion. It may "
                                "still hold %1: from an earlier format attempt: disconnect, "
                                "turn Remote Link off and on again on the Psion, reconnect, "
                                "and try again.").arg(letter);
        box.setText(text);
        box.setColumns({ QObject::tr("Program"), QObject::tr("Note"), QObject::tr("Details") });
        for (const QStringList &row : qAsConst(rows)) box.addRow(row);
        QPushButton *closeBtn = closable.isEmpty()
            ? nullptr : box.addButton(QObject::tr("Close Apps"), QDialogButtonBox::AcceptRole);
        QPushButton *retryBtn = box.addButton(QDialogButtonBox::Retry);
        box.addButton(QDialogButtonBox::Cancel);
        box.setDefaultButton(closeBtn ? closeBtn : retryBtn);
        box.exec();

        if (closeBtn && box.clickedButton() == closeBtn) {
            for (const QString &proc : qAsConst(closable)) {
                const QByteArray bytes = proc.toLatin1();
                rpcs->stopProgram(bytes.constData());   // a request; checked below
            }
            // Stopping is asynchronous: wait until they have gone, or give up and
            // show whatever is left.
            for (int waited = 0; waited < 6000 && anyTargetRunning(rpcs, closable);
                 waited += 300) {
                QEventLoop loop;
                QTimer::singleShot(300, &loop, &QEventLoop::quit);
                loop.exec();
            }
            continue;
        }
        if (box.clickedButton() != retryBtn) return false;
    }
}
