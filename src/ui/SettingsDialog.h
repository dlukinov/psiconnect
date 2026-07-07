#pragma once

#include <QDialog>

QT_BEGIN_NAMESPACE
class QSpinBox;
class QLineEdit;
class QLabel;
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
};
