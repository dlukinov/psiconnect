#include "SettingsDialog.h"

#include "core/AppSettings.h"
#include "core/ConnectionManager.h"

#include <QCheckBox>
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

    // ── Internet Sharing group ──────────────────────────────────────────────
    auto *shareGroup = new QGroupBox(tr("Internet Sharing"), this);
    auto *shareForm = new QFormLayout(shareGroup);

    m_sudoEdit = new QLineEdit(shareGroup);
    m_sudoEdit->setText(AppSettings::sudoExecutable());
    m_sudoEdit->setPlaceholderText(QStringLiteral("sudo"));
    shareForm->addRow(tr("sudo:"), m_sudoEdit);

    m_pppdEdit = new QLineEdit(shareGroup);
    m_pppdEdit->setText(AppSettings::pppdExecutable());
    m_pppdEdit->setPlaceholderText(QStringLiteral("pppd"));
    shareForm->addRow(tr("pppd:"), m_pppdEdit);

    m_askpassEdit = new QLineEdit(shareGroup);
    m_askpassEdit->setText(AppSettings::sudoAskpass());
    m_askpassEdit->setPlaceholderText(tr("(optional; blank = PsiConnect's own password dialog)"));
    shareForm->addRow(tr("Askpass:"), m_askpassEdit);

    m_localIpEdit = new QLineEdit(shareGroup);
    m_localIpEdit->setText(AppSettings::shareLocalIp());
    m_localIpEdit->setPlaceholderText(QStringLiteral("10.0.0.1"));
    shareForm->addRow(tr("Host address:"), m_localIpEdit);

    m_peerIpEdit = new QLineEdit(shareGroup);
    m_peerIpEdit->setText(AppSettings::sharePeerIp());
    m_peerIpEdit->setPlaceholderText(QStringLiteral("10.0.0.2"));
    shareForm->addRow(tr("Device address:"), m_peerIpEdit);

    m_dnsEdit = new QLineEdit(shareGroup);
    m_dnsEdit->setText(AppSettings::shareDns());
    m_dnsEdit->setPlaceholderText(tr("(auto from /etc/resolv.conf)"));
    shareForm->addRow(tr("DNS:"), m_dnsEdit);

    m_uplinkEdit = new QLineEdit(shareGroup);
    m_uplinkEdit->setText(AppSettings::shareUplink());
    m_uplinkEdit->setPlaceholderText(tr("(auto from default route)"));
    shareForm->addRow(tr("Uplink interface:"), m_uplinkEdit);

    mainLayout->addWidget(shareGroup);

    // ── Web proxy group ─────────────────────────────────────────────────────
    auto *proxyGroup = new QGroupBox(tr("Web proxy"), this);
    auto *proxyForm = new QFormLayout(proxyGroup);

    m_proxyPortSpin = new QSpinBox(proxyGroup);
    m_proxyPortSpin->setRange(1, 65535);
    m_proxyPortSpin->setValue(AppSettings::proxyPort());
    proxyForm->addRow(tr("Listen port:"), m_proxyPortSpin);

    m_proxyAutoStart = new QCheckBox(tr("Start automatically when sharing goes active"),
                                     proxyGroup);
    m_proxyAutoStart->setChecked(AppSettings::proxyAutoStart());
    proxyForm->addRow(QString(), m_proxyAutoStart);

    m_proxyCharsetEdit = new QLineEdit(proxyGroup);
    m_proxyCharsetEdit->setText(AppSettings::proxyCharset());
    m_proxyCharsetEdit->setPlaceholderText(QStringLiteral("windows-1251"));
    m_proxyCharsetEdit->setToolTip(tr("Transcode text pages to this 8-bit charset for the "
                                      "device (e.g. windows-1251 for Cyrillic). Blank = leave "
                                      "pages unchanged."));
    proxyForm->addRow(tr("Text charset:"), m_proxyCharsetEdit);

    mainLayout->addWidget(proxyGroup);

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

    AppSettings::setSudoExecutable(m_sudoEdit->text());
    AppSettings::setPppdExecutable(m_pppdEdit->text());
    AppSettings::setSudoAskpass(m_askpassEdit->text());
    AppSettings::setShareLocalIp(m_localIpEdit->text());
    AppSettings::setSharePeerIp(m_peerIpEdit->text());
    AppSettings::setShareDns(m_dnsEdit->text());
    AppSettings::setShareUplink(m_uplinkEdit->text());

    AppSettings::setProxyPort(m_proxyPortSpin->value());
    AppSettings::setProxyAutoStart(m_proxyAutoStart->isChecked());
    AppSettings::setProxyCharset(m_proxyCharsetEdit->text());

    QDialog::accept();
}
