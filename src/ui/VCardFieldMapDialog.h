#pragma once

#include <QDialog>
#include <QStringList>
#include <QVector>

#include "organizer/VCardMapper.h"

QT_BEGIN_NAMESPACE
class QComboBox;
QT_END_NAMESPACE

/**
 * Lets the user review/adjust how the current Data file's columns map to vCard
 * fields before an import or export. One combo per vCard field selects which
 * Data column it corresponds to (or "(none)").
 */
class VCardFieldMapDialog : public QDialog
{
    Q_OBJECT

public:
    VCardFieldMapDialog(const QStringList &columnLabels,
                        const VCardMapper::Mapping &mapping,
                        bool importing,
                        QWidget *parent = nullptr);

    VCardMapper::Mapping mapping() const;

private:
    QStringList m_columnLabels;
    QVector<QComboBox*> m_combos;   // one per VCardMapper::Field
};
