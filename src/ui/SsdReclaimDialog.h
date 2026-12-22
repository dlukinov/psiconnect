#pragma once

#include "core/SsdReclaimer.h"

#include <QDialog>
#include <QFutureWatcher>

#include <memory>

class ConnectionManager;
class PdaProfile;

QT_BEGIN_NAMESPACE
class QCheckBox;
class QLabel;
class QProgressBar;
class QPushButton;
QT_END_NAMESPACE

/**
 * "Reclaim SSD Space": shows how much a Flash SSD would gain, and if the user
 * goes ahead backs it up, formats it and copies everything back. Also finishes
 * a job that was interrupted after the format had begun.
 */
class SsdReclaimDialog : public QDialog
{
    Q_OBJECT

public:
    /** Analyse @p drive. Nothing is changed until the user starts and confirms. */
    SsdReclaimDialog(ConnectionManager *cm, PdaProfile *profile, char drive,
                     QWidget *parent = nullptr);
    /** Finish an interrupted @p job. */
    SsdReclaimDialog(ConnectionManager *cm, PdaProfile *profile, const SsdReclaimer::Job &job,
                     QWidget *parent = nullptr);
    ~SsdReclaimDialog() override;

    /** Whether the SSD may have been changed, so the caller should refresh. */
    bool touchedSsd() const { return m_touched; }

public slots:
    void reject() override;

private:
    enum class Step { Scan, Backup, Rewrite, Resume };

    void setupUi();
    void run(Step step);
    void onStepFinished();
    void showEstimate();
    void startBackup();
    void confirmAndRewrite();
    void showInterrupted(const QString &reason);
    void showDone();
    void setProgress(const QString &what, quint64 done, quint64 total);
    bool batteryAllows();
    QString driveLabel() const;

    ConnectionManager *m_cm;
    PdaProfile *m_profile;
    SsdReclaimer::Job m_job;
    SsdReclaimer::Estimate m_estimate;
    std::unique_ptr<SsdReclaimer> m_engine;
    QFutureWatcher<bool> *m_watcher;

    Step m_step{Step::Scan};
    bool m_running{false};
    bool m_touched{false};
    int m_linkSpeed{0};
    int m_lastPercent{-1};     // worker thread only
    QString m_lastWhat;        // worker thread only
    QString m_error;           // written by the worker, read after it finished
    QStringList m_warnings;

    QLabel *m_text;
    QCheckBox *m_readTwice;
    QLabel *m_status;
    QProgressBar *m_bar;
    QPushButton *m_action;
    QPushButton *m_close;
};
