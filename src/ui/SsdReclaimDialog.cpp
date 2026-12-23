#include "SsdReclaimDialog.h"

#include "core/BackupManager.h"
#include "core/ConnectionManager.h"
#include "core/OpenFileGuard.h"
#include "core/PdaProfile.h"
#include "core/PlpConnection.h"
#include "FileListMessage.h"

#include "drive.h"
#include "rpcs.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace {

QString bytes(quint64 n)
{
    return QLocale().formattedDataSize(static_cast<qint64>(n), 1, QLocale::DataSizeTraditionalFormat);
}

QString row(const QString &name, const QString &value)
{
    return QStringLiteral("<tr><td>%1&nbsp;&nbsp;</td><td align='right'>%2</td></tr>")
        .arg(name, value);
}

}

SsdReclaimDialog::SsdReclaimDialog(ConnectionManager *cm, PdaProfile *profile, char drive,
                                   QWidget *parent)
    : QDialog(parent), m_cm(cm), m_profile(profile)
{
    m_job.drive = drive;
    setupUi();
    run(Step::Scan);
}

SsdReclaimDialog::SsdReclaimDialog(ConnectionManager *cm, PdaProfile *profile,
                                   const SsdReclaimer::Job &job, QWidget *parent)
    : QDialog(parent), m_cm(cm), m_profile(profile), m_job(job)
{
    setupUi();
    showInterrupted(QString());
}

SsdReclaimDialog::~SsdReclaimDialog()
{
    if (m_running) {
        m_engine->cancel();
        m_watcher->waitForFinished();
    }
    m_cm->setDeviceBusy(false);
}

void SsdReclaimDialog::setupUi()
{
    // The connection isn't reentrant; keep everyone else off it while we're open.
    m_cm->setDeviceBusy(true);

    setModal(true);
    setWindowTitle(tr("Reclaim SSD Space"));
    resize(580, 440);   // room for the longest text; the label can't scroll

    m_text = new QLabel(this);
    m_text->setWordWrap(true);
    m_text->setTextFormat(Qt::RichText);
    m_text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_readTwice = new QCheckBox(tr("Read every file twice to double-check the backup (slower)"), this);
    m_readTwice->hide();
    m_status = new QLabel(this);
    m_bar = new QProgressBar(this);
    m_action = new QPushButton(this);
    m_action->setAutoDefault(false);
    m_action->hide();
    m_close = new QPushButton(tr("Cancel"), this);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(m_action);
    buttons->addWidget(m_close);

    auto *root = new QVBoxLayout(this);
    root->addWidget(m_text);
    root->addWidget(m_readTwice);
    root->addStretch();
    root->addWidget(m_status);
    root->addWidget(m_bar);
    root->addLayout(buttons);

    m_watcher = new QFutureWatcher<bool>(this);
    connect(m_watcher, &QFutureWatcher<bool>::finished, this, &SsdReclaimDialog::onStepFinished);
    connect(m_close, &QPushButton::clicked, this, &SsdReclaimDialog::reject);
}

QString SsdReclaimDialog::driveLabel() const
{
    const QString letter = QString(QLatin1Char(m_job.drive)) + QLatin1Char(':');
    return m_job.volume.isEmpty() ? letter
                                  : QStringLiteral("%1 (%2)").arg(letter, m_job.volume.toHtmlEscaped());
}

void SsdReclaimDialog::setProgress(const QString &what, quint64 done, quint64 total)
{
    // Called on the worker for every chunk; only pass on visible changes.
    const int percent = total ? static_cast<int>(done * 100 / total) : -1;
    if (what == m_lastWhat && percent == m_lastPercent) return;
    m_lastWhat = what;
    m_lastPercent = percent;
    QMetaObject::invokeMethod(this, [this, what, percent]() {
        if (!m_running) return;
        m_status->setText(what);
        m_bar->setRange(0, percent < 0 ? 0 : 100);   // 0..0 shows a busy bar
        m_bar->setValue(qMax(0, percent));
    }, Qt::QueuedConnection);
}

void SsdReclaimDialog::run(Step step)
{
    PlpConnection *conn = m_cm->connection();
    RFSV *fs = conn ? conn->rfsvHandle() : nullptr;
    RPCS *rpcs = conn ? conn->rpcsHandle() : nullptr;
    m_step = step;
    m_error.clear();
    m_warnings.clear();
    if (!fs || !rpcs) {
        m_error = tr("The device is not connected.");
        if (step == Step::Resume) {
            showInterrupted(m_error);
        } else {
            m_text->setText(m_error);
            m_close->setText(tr("Close"));
        }
        return;
    }

    SsdReclaimer::Device dev;
    dev.fs = fs;
    dev.formatOpen = [rpcs](char d, int &h, int &n) { return rpcs->formatOpen(d, h, n); };
    dev.formatRead = [rpcs](int h) { return rpcs->formatRead(h); };
    m_engine = std::make_unique<SsdReclaimer>(
        dev, m_profile->filenameCodePage().toLatin1(),
        [this](const QString &w, quint64 d, quint64 t) { setProgress(w, d, t); });

    const bool rewriting = step == Step::Rewrite || step == Step::Resume;
    m_running = true;
    m_touched = m_touched || rewriting;
    m_readTwice->hide();
    m_action->hide();
    m_bar->show();
    m_bar->setRange(0, 0);
    m_close->setText(tr("Cancel"));
    m_close->setEnabled(!rewriting);
    if (rewriting) {
        m_text->setText(tr("<b>Rewriting %1.</b><br><br>Don't remove the SSD, unplug the cable or "
                           "turn off the Psion until this is finished.<br><br>"
                           "Your files are also saved on this PC in:<br>%2")
                            .arg(driveLabel(), m_job.dir.toHtmlEscaped()));
    }

    const bool readTwice = m_readTwice->isChecked();
    m_watcher->setFuture(QtConcurrent::run([this, step, readTwice, fs]() {
        switch (step) {
        case Step::Scan:
            m_linkSpeed = fs->getSpeed();
            return m_engine->scan(m_job, m_error);
        case Step::Backup:  return m_engine->backup(m_job, readTwice, m_error);
        case Step::Rewrite: return m_engine->formatAndRestore(m_job, m_error, m_warnings);
        case Step::Resume:  return m_engine->resume(m_job, m_error, m_warnings);
        }
        return false;
    }));
}

void SsdReclaimDialog::onStepFinished()
{
    const bool ok = m_watcher->result();
    m_running = false;
    m_bar->hide();
    m_status->clear();
    m_close->setEnabled(true);

    if (ok) {
        switch (m_step) {
        case Step::Scan:    showEstimate(); return;
        case Step::Backup:  confirmAndRewrite(); return;
        case Step::Rewrite:
        case Step::Resume:  showDone(); return;
        }
    }

    if (m_job.phase == SsdReclaimer::Phase::Formatting
        || m_job.phase == SsdReclaimer::Phase::Restoring) {
        showInterrupted(m_error);
        return;
    }
    QString msg = m_error.toHtmlEscaped() + tr("<br><br>The SSD was not changed.");
    // An unusable partial copy, in a folder that this dialog created.
    if (m_step == Step::Backup) QDir(m_job.dir).removeRecursively();
    else if (m_step == Step::Rewrite)
        msg += tr(" The backup was kept in:<br>%1").arg(m_job.dir.toHtmlEscaped());
    m_text->setText(msg);
    m_close->setText(tr("Close"));
}

void SsdReclaimDialog::showEstimate()
{
    m_estimate = SsdReclaimer::estimate(m_job.entries, m_job.capacity, m_job.freeBefore);
    const auto &e = m_estimate;
    const quint64 gain = e.gain > 0 ? static_cast<quint64>(e.gain) : 0;
    const int percent = e.capacity ? static_cast<int>(gain * 100 / e.capacity) : 0;

    QString html = gain > 0
        ? tr("<h3>About %1 can be recovered on %2</h3>").arg(bytes(gain), driveLabel())
        : tr("<h3>Nothing to recover on %1</h3>").arg(driveLabel());
    html += QLatin1String("<table>")
            + row(tr("SSD size"), bytes(e.capacity))
            + row(tr("Free now"), bytes(m_job.freeBefore))
            + row(tr("Free afterwards (estimate)"),
                  gain > 0 ? tr("<b>%1</b> (+%2% of the SSD)").arg(bytes(e.freeAfter())).arg(percent)
                           : bytes(m_job.freeBefore))
            + row(tr("Files to copy"), tr("%1 in %n file(s)", "", e.files).arg(bytes(e.liveBytes)));
    if (gain > 0 && m_linkSpeed > 0) {
        // 10 bits per byte on the wire, there and back. A lower bound: protocol
        // overhead, Flash writing and the format itself come on top.
        const int minutes = static_cast<int>(e.liveBytes * 2 * 10 / m_linkSpeed / 60) + 1;
        html += row(tr("Time needed"), tr("at least %n minute(s)", "", minutes));
    }
    html += QLatin1String("</table>");

    if (gain > 0 && !e.fits) {
        html += tr("<p>This SSD is too full of current files: they might not all fit back after "
                   "formatting. Move some to the PC and try again.</p>");
    } else if (gain > 0) {
        html += tr("<p>Deleted and overwritten files keep using space on a Flash SSD until it is "
                   "formatted. PsiConnect will copy everything to this PC, format the SSD and copy "
                   "everything back. You will be asked once more before anything is erased.</p>");
        m_readTwice->show();
        m_action->setText(tr("Back Up and Continue…"));
        m_action->disconnect();
        connect(m_action, &QPushButton::clicked, this, &SsdReclaimDialog::startBackup);
        m_action->show();
    }
    m_text->setText(html);
    m_close->setText(tr("Close"));
}

bool SsdReclaimDialog::batteryAllows()
{
    // SIBO has no machine-wide battery query; M: reports the main battery.
    int status = Drive::kBatteryUnknown;
    Drive internal;
    if (m_cm->connection()->rfsvHandle()->devinfo('M', internal) == RFSV::E_PSI_GEN_NONE)
        status = internal.getBatteryStatus();
    if (status == Drive::kBatteryGood) return true;
    if (status == Drive::kBatteryDead || status == Drive::kBatteryVeryLow) {
        QMessageBox::warning(this, windowTitle(),
            tr("The Psion's batteries are too low to rewrite an SSD safely. "
               "Replace them, then try again."));
        return false;
    }
    const QString question = status == Drive::kBatteryLow
        ? tr("The Psion's batteries are low. If they give out while the SSD is being rewritten, "
             "it will have to be formatted again.\n\nContinue anyway?")
        : tr("PsiConnect can't tell how full the Psion's batteries are. Writing to a Flash SSD "
             "needs good batteries or the mains adapter.\n\nAre they good?");
    return QMessageBox::question(this, windowTitle(), question, QMessageBox::Yes | QMessageBox::No,
                                 QMessageBox::No) == QMessageBox::Yes;
}

void SsdReclaimDialog::startBackup()
{
    if (!m_cm->isConnected()) {
        m_text->setText(tr("The device is not connected."));
        m_action->hide();
        return;
    }
    if (!batteryAllows()) return;

    // The Psion won't format a drive any program has files open on, so ask it
    // which programs those are, before spending minutes on a backup. There is no
    // "skip": a file left open would be erased by the format.
    if (!OpenFileGuard::promptCloseDriveUsers(this, m_cm->connection(), windowTitle(),
                                              m_job.drive))
        return;

    m_job.dir = BackupManager::backupRootPath(m_profile) + QLatin1Char('/')
                + BackupManager::sanitizeDeviceName(m_profile->name())
                + QStringLiteral("_ssd_%1_").arg(QLatin1Char(m_job.drive))
                + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    run(Step::Backup);
}

void SsdReclaimDialog::confirmAndRewrite()
{
    // Sticky: automatic clean-up must never remove what may be the only copy.
    if (!BackupManager::writeMetadata(m_job.dir, m_profile->name(), QDateTime::currentDateTime(),
                                      { QString(QLatin1Char(m_job.drive)) }, true)) {
        m_text->setText(tr("Couldn't write to the backup folder:<br>%1<br><br>"
                           "The SSD was not changed.").arg(m_job.dir.toHtmlEscaped()));
        m_close->setText(tr("Close"));
        return;
    }

    QMessageBox box(this);
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(windowTitle());
    box.setText(tr("The backup is complete. Format %1 now?").arg(driveLabel()));
    box.setInformativeText(tr("Everything on the SSD will be erased and then copied back from:\n%1\n\n"
                              "This can't be cancelled once started. Keep the SSD inserted and the "
                              "cable connected until it is finished.").arg(m_job.dir));
    QPushButton *go = box.addButton(tr("Format and Restore"), QMessageBox::DestructiveRole);
    box.setDefaultButton(box.addButton(QMessageBox::Cancel));
    box.exec();
    if (box.clickedButton() == go) {
        // An app may have been opened while the backup ran.
        if (!m_cm->isConnected()
            || OpenFileGuard::promptCloseDriveUsers(this, m_cm->connection(), windowTitle(),
                                                    m_job.drive)) {
            run(Step::Rewrite);
            return;
        }
    }
    m_text->setText(tr("The SSD was not changed. The backup was kept in:<br>%1")
                        .arg(m_job.dir.toHtmlEscaped()));
    m_close->setText(tr("Close"));
}

void SsdReclaimDialog::showInterrupted(const QString &reason)
{
    const bool formatting = m_job.phase == SsdReclaimer::Phase::Formatting;
    QString html = tr("<h3>%1 is not finished</h3>").arg(driveLabel());
    if (!reason.isEmpty()) html += QStringLiteral("<p>%1</p>").arg(reason.toHtmlEscaped());
    html += formatting
        ? tr("<p>Formatting was interrupted, so the SSD can't be used yet. <b>Continuing formats "
             "the SSD in drive %1: again</b> and copies the files back.</p>")
              .arg(QLatin1Char(m_job.drive))
        : tr("<p>Some files haven't been copied back yet. Continuing copies the missing ones to "
             "drive %1:.</p>").arg(QLatin1Char(m_job.drive));
    html += tr("<p>Make sure the same SSD is inserted. All its files are safe on this PC in:<br>%1</p>"
               "<p>You can also close this window and continue later with Reclaim SSD Space.</p>")
                .arg(m_job.dir.toHtmlEscaped());
    m_text->setText(html);
    m_bar->hide();
    m_action->setText(formatting ? tr("Format and Restore") : tr("Continue"));
    m_action->disconnect();
    connect(m_action, &QPushButton::clicked, this, [this]() {
        if (!m_cm->isConnected()) {
            run(Step::Resume);   // reports the missing connection
            return;
        }
        if (!batteryAllows()) return;
        if (m_job.phase == SsdReclaimer::Phase::Formatting
            && !OpenFileGuard::promptCloseDriveUsers(this, m_cm->connection(), windowTitle(),
                                                     m_job.drive))
            return;
        run(Step::Resume);
    });
    m_action->show();
    m_close->setText(tr("Close"));
}

void SsdReclaimDialog::showDone()
{
    Drive info;
    QString html = tr("<h3>%1 is ready</h3>").arg(driveLabel());
    if (m_cm->isConnected()
        && m_cm->connection()->rfsvHandle()->devinfo(m_job.drive, info) == RFSV::E_PSI_GEN_NONE) {
        const quint64 now = info.getSpace();
        html += QLatin1String("<table>")
                + row(tr("Recovered"),
                      QStringLiteral("<b>%1</b>").arg(bytes(now > m_job.freeBefore
                                                                ? now - m_job.freeBefore : 0)))
                + row(tr("Free before"), bytes(m_job.freeBefore))
                + row(tr("Free now"), bytes(now)) + QLatin1String("</table>");
    }
    html += tr("<p>All files are back on the SSD. The backup was kept in:<br>%1</p>")
                .arg(m_job.dir.toHtmlEscaped());
    if (!m_warnings.isEmpty()) {
        // Could be every file (say, if no date would stick), so the details go
        // in a list of their own rather than in this page.
        html += tr("<p>Not everything could be restored exactly. Press Show List to see "
                   "what is different.</p>");
        m_action->setText(tr("Show List…"));
        m_action->disconnect();
        connect(m_action, &QPushButton::clicked, this, [this]() {
            QList<QStringList> rows;
            for (const QString &w : qAsConst(m_warnings)) {
                const int sep = w.lastIndexOf(QStringLiteral(": "));
                rows.append(sep > 0 ? QStringList{ w.left(sep), w.mid(sep + 2) }
                                    : QStringList{ w, QString() });
            }
            FileListMessage::inform(this, QMessageBox::Information, windowTitle(),
                tr("Not everything could be restored exactly."),
                tr("Their contents were restored. The backup on this PC still has the "
                   "original dates and attributes."),
                { tr("File"), tr("Problem") }, rows);
        });
        m_action->show();
    }
    m_text->setText(html);
    m_close->setText(tr("Close"));
}

void SsdReclaimDialog::reject()
{
    if (!m_running) {
        QDialog::reject();
        return;
    }
    if (m_step == Step::Rewrite || m_step == Step::Resume) return;   // must run to the end
    m_engine->cancel();
    m_close->setEnabled(false);
    m_status->setText(tr("Cancelling…"));
}
