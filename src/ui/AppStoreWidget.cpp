#include "AppStoreWidget.h"
#include "core/AppLibrary.h"
#include "core/ConnectionManager.h"
#include "core/PlpConnection.h"
#include "core/PdaProfile.h"

#include "rfsv.h"
#include "Enum.h"

#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QVBoxLayout>

AppStoreWidget::AppStoreWidget(AppLibrary *library,
                                ConnectionManager *cm,
                                QWidget *parent)
    : QWidget(parent)
    , m_library(library)
    , m_connectionManager(cm)
{
    setupUi();
    refreshList();
    connect(m_library, &AppLibrary::libraryChanged, this, &AppStoreWidget::refreshList);
}

void AppStoreWidget::setupUi()
{
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);

    // ── Left: catalog list ────────────────────────────────────────────────────
    auto *leftPanel = new QWidget(this);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 0, 0);

    auto *filterRow = new QHBoxLayout;
    m_searchEdit = new QLineEdit(leftPanel);
    m_searchEdit->setPlaceholderText(tr("Search…"));
    m_platformFilter = new QComboBox(leftPanel);
    m_platformFilter->addItems({ tr("All"), tr("SIBO"), tr("EPOC") });
    filterRow->addWidget(m_searchEdit, 1);
    filterRow->addWidget(m_platformFilter);

    m_appList = new QListWidget(leftPanel);

    auto *btnRow = new QHBoxLayout;
    m_importBtn = new QPushButton(tr("+ Import…"), leftPanel);
    m_removeBtn = new QPushButton(tr("Remove"), leftPanel);
    btnRow->addWidget(m_importBtn);
    btnRow->addWidget(m_removeBtn);
    btnRow->addStretch();

    leftLayout->addLayout(filterRow);
    leftLayout->addWidget(m_appList, 1);
    leftLayout->addLayout(btnRow);

    // ── Right: details + actions ──────────────────────────────────────────────
    auto *rightPanel = new QWidget(this);
    auto *rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(0, 0, 0, 0);

    m_detailLabel = new QLabel(tr("Select an application from the list."), rightPanel);
    m_detailLabel->setWordWrap(true);
    m_detailLabel->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_detailLabel->setStyleSheet(QStringLiteral("font-size: 13px; padding: 6px;"));

    m_installBtn = new QPushButton(tr("Install to PDA"), rightPanel);
    m_installBtn->setEnabled(false);

    m_statusLabel = new QLabel(rightPanel);

    rightLayout->addWidget(m_detailLabel, 1);
    rightLayout->addWidget(m_installBtn);
    rightLayout->addWidget(m_statusLabel);

    root->addWidget(leftPanel, 1);
    root->addWidget(rightPanel, 1);

    connect(m_searchEdit,     &QLineEdit::textChanged,   this, &AppStoreWidget::onFilterChanged);
    connect(m_platformFilter, &QComboBox::currentTextChanged, this, &AppStoreWidget::onFilterChanged);
    connect(m_importBtn,      &QPushButton::clicked,     this, &AppStoreWidget::onImportApp);
    connect(m_removeBtn,      &QPushButton::clicked,     this, &AppStoreWidget::onRemoveFromLibrary);
    connect(m_installBtn,     &QPushButton::clicked,     this, &AppStoreWidget::onInstallToPda);

    connect(m_appList, &QListWidget::currentItemChanged,
            this, [this](QListWidgetItem *item) {
        if (!item) {
            m_detailLabel->setText(tr("Select an application from the list."));
            m_installBtn->setEnabled(false);
            return;
        }
        const auto &e = item->data(Qt::UserRole).value<AppEntry>();
        m_detailLabel->setText(
            tr("<b>%1</b>  v%2<br>"
               "<i>%3</i><br><br>"
               "Author: %4<br>"
               "Platform: %5<br>"
               "File: %6")
            .arg(e.name, e.version, e.description, e.author, e.platform,
                 QFileInfo(e.sisFilePath).fileName()));
        m_installBtn->setEnabled(m_connectionManager->isConnected());
    });
}

void AppStoreWidget::refreshList()
{
    m_appList->clear();
    const QString search   = m_searchEdit ? m_searchEdit->text().trimmed() : QString{};
    const QString platform = m_platformFilter
                             ? m_platformFilter->currentText() : QStringLiteral("All");

    for (const auto &e : m_library->entries()) {
        if (!search.isEmpty() && !e.name.contains(search, Qt::CaseInsensitive))
            continue;
        if (platform != QLatin1String("All")
            && e.platform != platform
            && e.platform != QLatin1String("Both"))
            continue;

        auto *item = new QListWidgetItem(
            QStringLiteral("[%1] %2").arg(e.platform, e.name), m_appList);
        item->setData(Qt::UserRole, QVariant::fromValue(e));
    }
}

void AppStoreWidget::onImportApp()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Import Application(s)"),
        {},
        tr("Psion Applications (*.sis *.app);;SIS packages (*.sis);;SIBO apps (*.app);;All files (*)"));
    int imported = 0;
    for (const auto &f : files) {
        if (m_library->importApp(f)) ++imported;
    }
    if (imported > 0)
        m_statusLabel->setText(tr("Imported %1 file(s).").arg(imported));
}

void AppStoreWidget::onRemoveFromLibrary()
{
    auto *item = m_appList->currentItem();
    if (!item) return;
    const auto &e = item->data(Qt::UserRole).value<AppEntry>();
    if (QMessageBox::question(this, tr("Remove"),
            tr("Remove \"%1\" from the library?\n"
               "(The original file will not be deleted.)").arg(e.name))
        == QMessageBox::Yes) {
        m_library->removeEntry(e.sisFilePath);
    }
}

void AppStoreWidget::onInstallToPda()
{
    auto *item = m_appList->currentItem();
    if (!item) return;
    const auto &e = item->data(Qt::UserRole).value<AppEntry>();

    auto *profile = m_connectionManager->activeProfile();
    const bool isEpoc = !profile || (profile->platform() == PsionPlatform::EPOC);

    m_statusLabel->setText(tr("Installing %1…").arg(e.name));

    if (isEpoc) {
        QProcess installer;
        installer.start(QStringLiteral("sisinstall"),
                        { QStringLiteral("127.0.0.1"),
                          QString::number(PlpConnection::DEFAULT_PORT),
                          e.sisFilePath });
        installer.waitForFinished(30000);
        if (installer.exitCode() == 0)
            m_statusLabel->setText(tr("Installed %1 successfully.").arg(e.name));
        else
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("sisinstall exited with code %1.\n%2")
                .arg(installer.exitCode())
                .arg(QString::fromLocal8Bit(installer.readAllStandardError())));
    } else {
        RFSV *fs = m_connectionManager->connection()->rfsvHandle();
        if (!fs) return;
        const QFileInfo fi(e.sisFilePath);
        const std::string dest = std::string("M:\\APP\\") + fi.fileName().toStdString();
        const Enum<RFSV::errs> err = fs->copyToPsion(
            e.sisFilePath.toStdString().c_str(), dest.c_str(), nullptr, nullptr);
        if (err == RFSV::E_PSI_GEN_NONE)
            m_statusLabel->setText(tr("Installed %1 to %2")
                .arg(e.name, QString::fromStdString(dest)));
        else
            QMessageBox::warning(this, tr("Installation Failed"),
                tr("Copy failed (error %1)").arg(
                    QString::fromStdString(err.toString())));
    }
}

void AppStoreWidget::onFilterChanged()
{
    refreshList();
}
