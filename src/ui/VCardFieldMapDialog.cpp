#include "VCardFieldMapDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QVBoxLayout>

VCardFieldMapDialog::VCardFieldMapDialog(const QStringList &columnLabels,
                                         const VCardMapper::Mapping &mapping,
                                         bool importing,
                                         QWidget *parent)
    : QDialog(parent)
    , m_columnLabels(columnLabels)
{
    setWindowTitle(importing ? tr("Import vCard — field mapping")
                             : tr("Export vCard — field mapping"));

    auto *root = new QVBoxLayout(this);
    auto *intro = new QLabel(
        importing
            ? tr("Choose which Data-file column each vCard field is imported into:")
            : tr("Choose which Data-file column each vCard field is exported from:"),
        this);
    intro->setWordWrap(true);
    root->addWidget(intro);

    auto *form = new QFormLayout;
    m_combos.resize(VCardMapper::FieldCount);
    for (int f = 0; f < VCardMapper::FieldCount; ++f) {
        auto *combo = new QComboBox(this);
        combo->addItem(tr("(none)"), -1);
        for (int c = 0; c < m_columnLabels.size(); ++c)
            combo->addItem(m_columnLabels.at(c), c);
        const int mapped = mapping.value(f, -1);
        const int idx = combo->findData(mapped);
        combo->setCurrentIndex(idx >= 0 ? idx : 0);
        m_combos[f] = combo;
        form->addRow(VCardMapper::fieldLabel(static_cast<VCardMapper::Field>(f)) + QLatin1Char(':'),
                     combo);
    }
    root->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    root->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
}

VCardMapper::Mapping VCardFieldMapDialog::mapping() const
{
    VCardMapper::Mapping m;
    for (int f = 0; f < m_combos.size(); ++f) {
        const int col = m_combos.at(f)->currentData().toInt();
        if (col >= 0) m[f] = col;
    }
    return m;
}
