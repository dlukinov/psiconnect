#include "TodoListsDialog.h"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

TodoListsDialog::TodoListsDialog(const QMap<quint8, QString> &lists, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Manage To-Do Lists"));
    resize(360, 320);

    auto *root = new QVBoxLayout(this);
    auto *intro = new QLabel(
        tr("Rename lists or add a new one. Changes are written to the Psion Agenda on the next sync."),
        this);
    intro->setWordWrap(true);
    root->addWidget(intro);

    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    auto *content = new QWidget(scroll);
    m_form = new QFormLayout(content);
    scroll->setWidget(content);
    root->addWidget(scroll, 1);

    for (auto it = lists.constBegin(); it != lists.constEnd(); ++it)
        addRow(it.key(), it.value());

    auto *addBtn = new QPushButton(tr("Add List…"), this);
    connect(addBtn, &QPushButton::clicked, this, [this]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
            this, tr("New To-Do List"), tr("List name:"), QLineEdit::Normal, QString(), &ok);
        if (ok && !name.trimmed().isEmpty())
            addRow(nextFreeCode(), name.trimmed());
    });
    root->addWidget(addBtn);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    root->addWidget(buttons);
}

void TodoListsDialog::addRow(quint8 code, const QString &name)
{
    auto *edit = new QLineEdit(name);
    edit->setMaxLength(16);   // type-9 list name field is capped at 16 chars
    m_edits.insert(code, edit);
    m_form->addRow(tr("List %1:").arg(code), edit);
}

quint8 TodoListsDialog::nextFreeCode() const
{
    for (int c = 1; c <= 255; ++c)
        if (!m_edits.contains(static_cast<quint8>(c)))
            return static_cast<quint8>(c);
    return 255;
}

QMap<quint8, QString> TodoListsDialog::lists() const
{
    QMap<quint8, QString> out;
    for (auto it = m_edits.constBegin(); it != m_edits.constEnd(); ++it) {
        const QString n = it.value()->text().trimmed();
        if (!n.isEmpty())
            out.insert(it.key(), n);
    }
    return out;
}
