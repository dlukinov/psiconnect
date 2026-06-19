#pragma once

#include <QDialog>
#include <QMap>

QT_BEGIN_NAMESPACE
class QLineEdit;
class QFormLayout;
QT_END_NAMESPACE

/**
 * Manage the agenda's to-do lists: rename existing lists and create new ones.
 * Lists are identified by an internal code; the dialog edits the display names
 * and assigns a free code to each new list. Deletion is intentionally omitted
 * (to-dos reference lists by code).
 */
class TodoListsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit TodoListsDialog(const QMap<quint8, QString> &lists, QWidget *parent = nullptr);

    /** The resulting code -> name map (empty names are dropped). */
    QMap<quint8, QString> lists() const;

private:
    void addRow(quint8 code, const QString &name);
    quint8 nextFreeCode() const;

    QFormLayout *m_form{nullptr};
    QMap<quint8, QLineEdit*> m_edits;   // internal code -> name editor
};
