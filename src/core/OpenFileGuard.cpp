#include "OpenFileGuard.h"

#include "PlpConnection.h"

#include "rpcs.h"
#include "rfsv.h"

#include <QDebug>
#include <QEventLoop>
#include <QMap>
#include <QMessageBox>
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

QString buildFileList(const QMap<QString, QStringList> &processToFiles)
{
    QString text;
    for (auto it = processToFiles.constBegin(); it != processToFiles.constEnd(); ++it) {
        text += QStringLiteral("- ") + it.key() + QStringLiteral("\n");
        const QStringList files = it.value();
        const int maxLines = 6;
        for (int i = 0; i < files.size() && i < maxLines; ++i) {
            text += QStringLiteral("    ") + files.at(i) + QStringLiteral("\n");
        }
        if (files.size() > maxLines) {
            text += QObject::tr("    ... and %1 more\n").arg(files.size() - maxLines);
        }
        text += QLatin1Char('\n');
    }
    return text;
}

QString buildConflictText(const QMap<QString, QStringList> &processToFiles)
{
    QString text = QObject::tr("The following apps are using files required for "
                               "this operation:\n\n");
    text += buildFileList(processToFiles);
    text += QObject::tr("Close these apps now and continue?");
    return text;
}

QString processBaseName(const QString &proc)
{
    const int idx = proc.indexOf(QStringLiteral(".$"));
    if (idx > 0) return proc.left(idx);
    return proc;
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

QString buildManualText(const QString &operationName,
                        const QMap<QString, QStringList> &processToFiles)
{
    QString text = QObject::tr("These files are open on the Psion and PsiConnect "
                               "can't close them automatically:\n\n");
    text += buildFileList(processToFiles);
    text += QObject::tr("Close them on the device, then press Retry to continue with %1.")
                .arg(operationName);
    return text;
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
    if (!rpcs) return out;

    // The running-process list is the reliable way to find a *stoppable* owner:
    // SIBO fuser (NCP_STOP_FILE) returns the open document path, not a process
    // name you can pass to stopProgram, so we use fuser only to confirm a file is
    // open and map it to a real process via this list.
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

        // Confirm the file is open (NCP_STOP_FILE). Its returned "owner" is the
        // document path, not a stoppable name, so we don't use it directly.
        char owner[256] = {0};
        const QByteArray bytes = path.toLatin1();
        const Enum<RFSV::errs> fuserErr = rpcs->fuser(bytes.constData(), owner, sizeof(owner));
        const QString fuserOwner = (fuserErr == RFSV::E_PSI_GEN_NONE)
                                       ? normalizeProcessName(owner) : QString();

        // A clean fuser response means the device reports this file as open.
        if (fuserErr != RFSV::E_PSI_GEN_NONE) continue;

        // Find the real, stoppable process holding this file.
        QString processName = ownerFromProcessList(running, path);
        bool stoppable = !processName.isEmpty();
        // Only treat fuser's string as stoppable if it names a running process.
        if (!stoppable && runningHasName(running, fuserOwner)) {
            processName = fuserOwner;
            stoppable = true;
        }
        // The device confirmed the lock even if we couldn't map it to something
        // we can stop (typical on EPOC, where fuser names the open document
        // rather than a stoppable process). Report it anyway so the caller can
        // make the user close it — silently dropping it here is what let a
        // backup sail past the check and then die mid-transfer on E_PSI_FILE_LOCKED.
        if (processName.isEmpty()) {
            if (fuserOwner.isEmpty()) continue;   // no evidence at all
            processName = fuserOwner;
        }

        qWarning().noquote() << "[OpenFileGuard]" << path
                             << "fuserErr=" << static_cast<int>(fuserErr)
                             << "fuserOwner=" << fuserOwner
                             << "=> processName=" << processName
                             << "stoppable=" << stoppable;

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
            QMessageBox box(parent);
            box.setIcon(QMessageBox::Warning);
            box.setWindowTitle(operationName);
            box.setText(buildConflictText(stoppable));
            QPushButton *closeBtn = box.addButton(QObject::tr("Close Apps"),
                                                  QMessageBox::AcceptRole);
            QPushButton *skipBtn = skippedFiles
                ? box.addButton(QObject::tr("Skip These Files"), QMessageBox::DestructiveRole)
                : nullptr;
            box.addButton(QMessageBox::Cancel);
            box.setDefaultButton(closeBtn);
            box.exec();

            if (skipBtn && box.clickedButton() == skipBtn) {
                *skippedFiles += toCheck;   // proceed without the locked files
                return true;
            }
            if (box.clickedButton() != closeBtn) {
                if (errorMessage)
                    *errorMessage = QObject::tr("Operation canceled because files are open.");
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

        QString msg = buildManualText(operationName, stillOpen);
        if (!stopErrors.isEmpty()) {
            msg += QObject::tr("\n\nThe device declined to close:\n%1\n"
                               "If an app is showing a \"Save changes?\" prompt on the "
                               "Psion, answer it first.")
                       .arg(stopErrors.join(QStringLiteral("\n")));
        }

        QMessageBox box(parent);
        box.setIcon(QMessageBox::Warning);
        box.setWindowTitle(operationName);
        box.setText(msg);
        QPushButton *retryBtn = box.addButton(QMessageBox::Retry);
        QPushButton *skipBtn = skippedFiles
            ? box.addButton(QObject::tr("Skip These Files"), QMessageBox::DestructiveRole)
            : nullptr;
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(retryBtn);
        box.exec();

        if (skipBtn && box.clickedButton() == skipBtn) {
            *skippedFiles += toCheck;   // proceed without the still-locked files
            return true;
        }
        if (box.clickedButton() != retryBtn) {
            if (errorMessage) *errorMessage = msg;
            return false;
        }
        // else: loop and re-probe the still-locked files
    }
}
