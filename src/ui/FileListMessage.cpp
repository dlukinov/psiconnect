#include "FileListMessage.h"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QStyle>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

QStyle::StandardPixmap pixmapFor(QMessageBox::Icon icon)
{
    switch (icon) {
    case QMessageBox::Warning:  return QStyle::SP_MessageBoxWarning;
    case QMessageBox::Critical: return QStyle::SP_MessageBoxCritical;
    case QMessageBox::Question: return QStyle::SP_MessageBoxQuestion;
    default:                    return QStyle::SP_MessageBoxInformation;
    }
}

}

FileListMessage::FileListMessage(QMessageBox::Icon icon, const QString &title,
                                 const QString &headline, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(title);

    auto *iconLabel = new QLabel;
    if (icon != QMessageBox::NoIcon) {
        const int size = style()->pixelMetric(QStyle::PM_MessageBoxIconSize, nullptr, this);
        iconLabel->setPixmap(style()->standardIcon(pixmapFor(icon), nullptr, this).pixmap(size));
    }
    iconLabel->setAlignment(Qt::AlignTop);

    auto *headlineLabel = new QLabel(headline);
    headlineLabel->setWordWrap(true);
    QFont bold = headlineLabel->font();
    bold.setBold(true);
    headlineLabel->setFont(bold);

    m_text = new QLabel;
    m_text->setWordWrap(true);
    m_text->setTextFormat(Qt::PlainText);
    m_text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_text->hide();

    auto *message = new QVBoxLayout;
    message->addWidget(headlineLabel);
    message->addWidget(m_text);
    message->addStretch();

    auto *top = new QHBoxLayout;
    top->addWidget(iconLabel);
    top->addLayout(message, 1);

    m_list = new QTreeWidget;
    m_list->setRootIsDecorated(false);
    m_list->setUniformRowHeights(true);
    m_list->setAlternatingRowColors(true);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setSortingEnabled(true);
    m_list->sortByColumn(0, Qt::AscendingOrder);
    m_list->header()->setStretchLastSection(true);
    setColumns({ tr("File") });

    m_footer = new QLabel;
    m_footer->setWordWrap(true);
    m_footer->setTextFormat(Qt::PlainText);
    m_footer->hide();

    m_buttons = new QDialogButtonBox;
    QPushButton *copy = m_buttons->addButton(tr("Copy List"), QDialogButtonBox::HelpRole);
    copy->setAutoDefault(false);
    connect(m_buttons, &QDialogButtonBox::clicked, this, [this, copy](QAbstractButton *b) {
        if (b == copy) {
            QStringList lines;
            for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
                const QTreeWidgetItem *item = m_list->topLevelItem(i);
                QStringList cells;
                for (int c = 0; c < m_list->columnCount(); ++c) cells.append(item->text(c));
                lines.append(cells.join(QLatin1Char('\t')));
            }
            QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
            return;
        }
        m_clicked = b;
        const auto role = m_buttons->buttonRole(b);
        if (role == QDialogButtonBox::RejectRole || role == QDialogButtonBox::NoRole)
            reject();
        else
            accept();
    });

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(top);
    layout->addWidget(m_list, 1);
    layout->addWidget(m_footer);
    layout->addWidget(m_buttons);

    resize(600, 420);
}

void FileListMessage::setText(const QString &text)
{
    m_text->setText(text);
    m_text->setVisible(!text.isEmpty());
}

void FileListMessage::setFooter(const QString &text)
{
    m_footer->setText(text);
    m_footer->setVisible(!text.isEmpty());
}

void FileListMessage::setColumns(const QStringList &headers)
{
    m_list->setColumnCount(headers.size());
    m_list->setHeaderLabels(headers);
    m_list->setHeaderHidden(headers.size() < 2);
}

void FileListMessage::addRow(const QStringList &cells)
{
    auto *item = new QTreeWidgetItem(cells);
    for (int c = 0; c < cells.size(); ++c) item->setToolTip(c, cells.at(c));
    m_list->addTopLevelItem(item);
}

QPushButton *FileListMessage::addButton(const QString &text, QDialogButtonBox::ButtonRole role)
{
    return m_buttons->addButton(text, role);
}

QPushButton *FileListMessage::addButton(QDialogButtonBox::StandardButton button)
{
    return m_buttons->addButton(button);
}

void FileListMessage::setDefaultButton(QPushButton *button)
{
    button->setDefault(true);
    button->setFocus();
}

int FileListMessage::exec()
{
    m_clicked = nullptr;
    if (m_list->columnCount() > 1) {
        // Fit the columns before the last to their contents, within reason.
        for (int c = 0; c < m_list->columnCount() - 1; ++c) {
            m_list->resizeColumnToContents(c);
            m_list->setColumnWidth(c, qMin(m_list->columnWidth(c), width() * 2 / 3));
        }
    }
    return QDialog::exec();
}

void FileListMessage::inform(QWidget *parent, QMessageBox::Icon icon, const QString &title,
                             const QString &headline, const QString &text,
                             const QStringList &headers, const QList<QStringList> &rows)
{
    FileListMessage box(icon, title, headline, parent);
    box.setText(text);
    box.setColumns(headers);
    for (const QStringList &row : rows) box.addRow(row);
    box.setDefaultButton(box.addButton(QDialogButtonBox::Ok));
    box.exec();
}
