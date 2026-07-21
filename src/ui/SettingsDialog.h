#pragma once

#include <QDialog>

QT_BEGIN_NAMESPACE
class QSpinBox;
class QLineEdit;
class QLabel;
class QCheckBox;
QT_END_NAMESPACE

/**
 * Application settings dialog. Currently exposes the ncpd connection settings:
 * the TCP port (so the user can avoid a system-wide ncpd squatting on 7501) and
 * the ncpd executable to launch. Includes a live check that reports whether the
 * chosen port is already in use by another ncpd.
 */
class SettingsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SettingsDialog(QWidget *parent = nullptr);

private slots:
    void checkPort();
    void accept() override;

private:
    void refreshPortStatus(int port);

    QSpinBox  *m_portSpin;
    QLineEdit *m_exeEdit;
    QLabel    *m_portStatus;

    // Internet Sharing
    QLineEdit *m_sudoEdit;
    QLineEdit *m_pppdEdit;
    QLineEdit *m_askpassEdit;
    QLineEdit *m_localIpEdit;
    QLineEdit *m_peerIpEdit;
    QLineEdit *m_dnsEdit;
    QLineEdit *m_uplinkEdit;

    // Web proxy
    QSpinBox  *m_proxyPortSpin;
    QCheckBox *m_proxyAutoStart;
    QLineEdit *m_proxyCharsetEdit;
};
