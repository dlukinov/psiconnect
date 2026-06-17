#pragma once

#include <QDialog>

class PdaProfile;

QT_BEGIN_NAMESPACE
class QLineEdit;
class QComboBox;
class QLabel;
class QPushButton;
class QGroupBox;
QT_END_NAMESPACE

/**
 * Dialog for creating or editing a PDA profile.
 * If `profile` is nullptr the dialog is in "create" mode.
 */
class ProfileDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ProfileDialog(PdaProfile *profile, QWidget *parent = nullptr);

    QString profileName() const;

    /** Apply dialog values back to the profile. */
    void applyToProfile(PdaProfile *profile) const;

private slots:
    void browseVaultPath();
    void estimateVaultSize();

private:
    void setupUi(PdaProfile *profile);

    QLineEdit  *m_nameEdit;
    QComboBox  *m_platformCombo;
    QComboBox  *m_modelCombo;
    QLineEdit  *m_serialEdit;
    QLineEdit  *m_vaultPathEdit;
    QLabel     *m_vaultSizeLabel;
    QComboBox  *m_portCombo;
    QComboBox  *m_baudrateCombo;
};
