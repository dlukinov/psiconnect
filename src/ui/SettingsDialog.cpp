#include "SettingsDialog.h"

#include "core/AppSettings.h"
#include "core/ConnectionManager.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

SettingsDialog::SettingsDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Settings"));
    setMinimumWidth(480);

    auto *mainLayout = new QVBoxLayout(this);

    // ── ncpd group ──────────────────────────────────────────────────────────
    auto *ncpdGroup = new QGroupBox(tr("ncpd (Psion link daemon)"), this);
    auto *form = new QFormLayout(ncpdGroup);

    // Port + inline "Check" button.
    auto *portRow = new QHBoxLayout;
    m_portSpin = new QSpinBox(ncpdGroup);
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(AppSettings::ncpdPort());
    portRow->addWidget(m_portSpin, 1);

    auto *checkBtn = new QPushButton(tr("Check"), ncpdGroup);
    checkBtn->setToolTip(tr("Check whether this port is already in use"));
    connect(checkBtn, &QPushButton::clicked, this, &SettingsDialog::checkPort);
    portRow->addWidget(checkBtn);
    form->addRow(tr("TCP port:"), portRow);

    m_portStatus = new QLabel(ncpdGroup);
    m_portStatus->setWordWrap(true);
    form->addRow(QString(), m_portStatus);

    m_exeEdit = new QLineEdit(ncpdGroup);
    m_exeEdit->setText(AppSettings::ncpdExecutable());
    m_exeEdit->setPlaceholderText(QStringLiteral("ncpd"));
    form->addRow(tr("Executable:"), m_exeEdit);

    mainLayout->addWidget(ncpdGroup);

    auto *hint = new QLabel(
        tr("<i>The default port is 7501. If the system plptools service is running its "
           "own ncpd on 7501, PsiConnect can't start its own there — pick a free port "
           "(e.g. 7510) or stop the service with <tt>sudo service plptools stop</tt>.</i>"),
        this);
    hint->setWordWrap(true);
    mainLayout->addWidget(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &SettingsDialog::reject);
    mainLayout->addWidget(buttons);

    // Show the current status for the initial port straight away.
    refreshPortStatus(m_portSpin->value());
}

void SettingsDialog::checkPort()
{
    refreshPortStatus(m_portSpin->value());
}

void SettingsDialog::refreshPortStatus(int port)
{
    if (ConnectionManager::isNcpdPortInUse(port)) {
        m_portStatus->setText(
            tr("⚠ Port %1 is already in use — likely another ncpd. PsiConnect "
               "would connect to it instead of starting its own.").arg(port));
        m_portStatus->setStyleSheet(QStringLiteral("color: #c46b02;"));
    } else {
        m_portStatus->setText(tr("✓ Port %1 is free.").arg(port));
        m_portStatus->setStyleSheet(QStringLiteral("color: #2e7d32;"));
    }
}

void SettingsDialog::accept()
{
    AppSettings::setNcpdPort(m_portSpin->value());
    AppSettings::setNcpdExecutable(m_exeEdit->text());
    QDialog::accept();
}
