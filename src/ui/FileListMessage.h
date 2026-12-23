#pragma once

#include <QDialog>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QStringList>

class QAbstractButton;
class QLabel;
class QPushButton;
class QTreeWidget;

/**
 * A message box for messages that come with a list of files, which may be long.
 *
 * QMessageBox grows with its text, so a few hundred paths push it off the screen
 * and hide the question. Here the message stays at the top, the files go into a
 * scrollable list of fixed height, and the buttons stay at the bottom.
 */
class FileListMessage : public QDialog
{
    Q_OBJECT
public:
    FileListMessage(QMessageBox::Icon icon, const QString &title, const QString &headline,
                    QWidget *parent = nullptr);

    /// Plain text under the headline, above the list.
    void setText(const QString &text);
    /// Plain text under the list, e.g. the question the buttons answer.
    void setFooter(const QString &text);

    /// One header per column; a single column hides the header row.
    void setColumns(const QStringList &headers);
    void addRow(const QStringList &cells);

    QPushButton *addButton(const QString &text, QDialogButtonBox::ButtonRole role);
    QPushButton *addButton(QDialogButtonBox::StandardButton button);
    void setDefaultButton(QPushButton *button);
    /// The button that closed the dialog, or nullptr if it was closed otherwise.
    QAbstractButton *clickedButton() const { return m_clicked; }

    /// Information or warning with an OK button.
    static void inform(QWidget *parent, QMessageBox::Icon icon, const QString &title,
                     const QString &headline, const QString &text,
                     const QStringList &headers, const QList<QStringList> &rows);

    int exec() override;

private:
    QLabel *m_text;
    QLabel *m_footer;
    QTreeWidget *m_list;
    QDialogButtonBox *m_buttons;
    QAbstractButton *m_clicked = nullptr;
};
