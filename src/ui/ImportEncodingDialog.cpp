#include "ImportEncodingDialog.h"
#include "organizer/PsionText.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QVBoxLayout>

ImportEncodingDialog::ImportEncodingDialog(const QByteArray &currentDevicePage, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Import encoding"));

    auto *root = new QVBoxLayout(this);
    auto *intro = new QLabel(
        tr("The Psion stores text in a single 8-bit code page (it is not Unicode).\n"
           "Choose the imported file's encoding and the device code page to convert to."),
        this);
    intro->setWordWrap(true);
    root->addWidget(intro);

    const auto pages = PsionText::availableCodePages();

    // Source: Unicode first (the vCard/iCal standard), then the 8-bit pages for
    // legacy files.
    m_source = new QComboBox(this);
    m_source->addItem(tr("Unicode (UTF-8)"), QByteArrayLiteral("UTF-8"));
    for (const auto &p : pages)
        m_source->addItem(p.first, p.second);
    m_source->setCurrentIndex(0);

    // Target: the device's 8-bit pages only (the Psion can't store UTF-8).
    m_target = new QComboBox(this);
    for (const auto &p : pages)
        m_target->addItem(p.first, p.second);
    const int t = m_target->findData(currentDevicePage);
    m_target->setCurrentIndex(t >= 0 ? t : 0);

    auto *form = new QFormLayout;
    form->addRow(tr("Source file encoding:"), m_source);
    form->addRow(tr("Target (device) code page:"), m_target);
    root->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

QByteArray ImportEncodingDialog::sourceCodec() const
{
    return m_source->currentData().toByteArray();
}

QByteArray ImportEncodingDialog::targetCodec() const
{
    return m_target->currentData().toByteArray();
}
