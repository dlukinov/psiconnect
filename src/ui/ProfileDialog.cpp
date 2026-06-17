#include "ProfileDialog.h"
#include "core/PdaProfile.h"
#include "core/DeviceDetector.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <QDirIterator>
#include <QLocale>

ProfileDialog::ProfileDialog(PdaProfile *profile, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(profile ? tr("Edit PDA Profile") : tr("New PDA Profile"));
    setMinimumWidth(460);
    setupUi(profile);
}

void ProfileDialog::setupUi(PdaProfile *profile)
{
    auto *mainLayout = new QVBoxLayout(this);

    // ── Basic info ────────────────────────────────────────────────────────────
    auto *basicGroup = new QGroupBox(tr("Profile"), this);
    auto *formLayout = new QFormLayout(basicGroup);

    m_nameEdit = new QLineEdit(basicGroup);
    m_nameEdit->setPlaceholderText(tr("My Psion 5mx"));
    if (profile) m_nameEdit->setText(profile->name());
    formLayout->addRow(tr("Name:"), m_nameEdit);

    m_platformCombo = new QComboBox(basicGroup);
    m_platformCombo->addItem(tr("Unknown"),  QVariant::fromValue(int(PsionPlatform::Unknown)));
    m_platformCombo->addItem(tr("SIBO (Series 3)"),  QVariant::fromValue(int(PsionPlatform::SIBO)));
    m_platformCombo->addItem(tr("EPOC (Series 5)"),  QVariant::fromValue(int(PsionPlatform::EPOC)));
    if (profile) {
        const int idx = m_platformCombo->findData(int(profile->platform()));
        if (idx >= 0) m_platformCombo->setCurrentIndex(idx);
    }
    formLayout->addRow(tr("Platform:"), m_platformCombo);

    m_modelCombo = new QComboBox(basicGroup);
    const QList<QPair<QString, PsionModel>> models {
        { tr("Unknown"),    PsionModel::Unknown   },
        { tr("Series 3"),   PsionModel::Series3   },
        { tr("Series 3a"),  PsionModel::Series3a  },
        { tr("Series 3c"),  PsionModel::Series3c  },
        { tr("Series 3mx"), PsionModel::Series3mx },
        { tr("Siena"),      PsionModel::Siena     },
        { tr("Workabout"),  PsionModel::Workabout },
        { tr("Series 5"),   PsionModel::Series5   },
        { tr("Series 5mx"), PsionModel::Series5mx },
        { tr("Series 7"),   PsionModel::Series7   },
        { tr("Revo"),       PsionModel::Revo      },
        { tr("Revo Plus"),  PsionModel::RevoPLus  },
        { tr("netBook"),    PsionModel::NetBook   },
        { tr("Mako"),       PsionModel::Mako      },
    };
    for (const auto &[label, model] : models)
        m_modelCombo->addItem(label, QVariant::fromValue(int(model)));
    if (profile) {
        const int idx = m_modelCombo->findData(int(profile->model()));
        if (idx >= 0) m_modelCombo->setCurrentIndex(idx);
    }
    formLayout->addRow(tr("Model:"), m_modelCombo);

    m_serialEdit = new QLineEdit(basicGroup);
    if (profile) m_serialEdit->setText(profile->serialNumber());
    formLayout->addRow(tr("Serial number:"), m_serialEdit);

    // ── Data vault ────────────────────────────────────────────────────────────
    auto *vaultGroup = new QGroupBox(tr("Data Vault"), this);
    auto *vaultLayout = new QVBoxLayout(vaultGroup);
    auto *vaultRow = new QHBoxLayout;

    m_vaultPathEdit = new QLineEdit(vaultGroup);
    if (profile) m_vaultPathEdit->setText(profile->vaultPath());
    auto *browseBtn = new QPushButton(tr("Browse…"), vaultGroup);
    auto *estimateBtn = new QPushButton(tr("Estimate Size"), vaultGroup);

    vaultRow->addWidget(m_vaultPathEdit, 1);
    vaultRow->addWidget(browseBtn);
    vaultRow->addWidget(estimateBtn);

    m_vaultSizeLabel = new QLabel(tr("—"), vaultGroup);
    m_vaultSizeLabel->setStyleSheet(QStringLiteral("color: gray; font-size: 11px;"));

    vaultLayout->addLayout(vaultRow);
    vaultLayout->addWidget(m_vaultSizeLabel);

    connect(browseBtn,   &QPushButton::clicked, this, &ProfileDialog::browseVaultPath);
    connect(estimateBtn, &QPushButton::clicked, this, &ProfileDialog::estimateVaultSize);

    // ── Serial port ───────────────────────────────────────────────────────────
    auto *portGroup = new QGroupBox(tr("Connection"), this);
    auto *portForm  = new QFormLayout(portGroup);

    m_portCombo = new QComboBox(portGroup);
    m_portCombo->setEditable(true);
    const QStringList ports = DeviceDetector::availableSerialPorts();
    for (const auto &p : ports)
        m_portCombo->addItem(QStringLiteral("/dev/") + p);
    if (m_portCombo->count() == 0)
        m_portCombo->addItem(QStringLiteral("/dev/ttyS0"));
    if (profile && !profile->lastPort().isEmpty())
        m_portCombo->setCurrentText(profile->lastPort());
    portForm->addRow(tr("Serial port:"), m_portCombo);

    m_baudrateCombo = new QComboBox(portGroup);
    // 0 = use ncpd default (115200 for EPOC)
    const QList<QPair<QString, int>> bauds {
        { tr("Default (ncpd auto)"), 0     },
        { QStringLiteral("9600"),    9600  },
        { QStringLiteral("19200"),   19200 },
        { QStringLiteral("38400"),   38400 },
        { QStringLiteral("57600"),   57600 },
        { QStringLiteral("115200"),  115200 },
    };
    for (const auto &[label, rate] : bauds)
        m_baudrateCombo->addItem(label, rate);
    {
        const int savedBaud = profile ? profile->baudRate() : 0;
        const int idx = m_baudrateCombo->findData(savedBaud);
        m_baudrateCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    portForm->addRow(tr("Baud rate:"), m_baudrateCombo);
    portForm->addRow(new QLabel(
        tr("<i>Series 3/SIBO devices typically need 19200</i>"), portGroup));

    // ── Buttons ───────────────────────────────────────────────────────────────
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    mainLayout->addWidget(basicGroup);
    mainLayout->addWidget(vaultGroup);
    mainLayout->addWidget(portGroup);
    mainLayout->addStretch();
    mainLayout->addWidget(buttons);
}

QString ProfileDialog::profileName() const
{
    return m_nameEdit->text().trimmed();
}

void ProfileDialog::applyToProfile(PdaProfile *profile) const
{
    profile->setName(m_nameEdit->text().trimmed());
    profile->setPlatform(static_cast<PsionPlatform>(m_platformCombo->currentData().toInt()));
    profile->setModel(static_cast<PsionModel>(m_modelCombo->currentData().toInt()));
    profile->setSerialNumber(m_serialEdit->text().trimmed());
    profile->setVaultPath(m_vaultPathEdit->text().trimmed());
    profile->setLastPort(m_portCombo->currentText().trimmed());
    profile->setBaudRate(m_baudrateCombo->currentData().toInt());
}

void ProfileDialog::browseVaultPath()
{
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Select Vault Directory"), m_vaultPathEdit->text());
    if (!dir.isEmpty())
        m_vaultPathEdit->setText(dir);
}

void ProfileDialog::estimateVaultSize()
{
    const QString path = m_vaultPathEdit->text();
    if (path.isEmpty()) {
        m_vaultSizeLabel->setText(tr("No path set"));
        return;
    }

    qint64 totalBytes = 0;
    QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        totalBytes += it.fileInfo().size();
    }

    m_vaultSizeLabel->setText(tr("Vault size: %1")
        .arg(QLocale::system().formattedDataSize(totalBytes)));
}
