#pragma once

#include <QDialog>
#include <QStringList>

QT_BEGIN_NAMESPACE
class QTreeView;
class QFileSystemModel;
class QPushButton;
class QLineEdit;
class QComboBox;
class QWidget;
QT_END_NAMESPACE

/**
 * Custom file/directory browser dialog that allows selecting multiple files
 * AND/OR directories without the confusing "navigate into directory" behavior.
 *
 * Uses QFileSystemModel + QTreeView for full control over the selection behavior.
 */
class MultiSelectFileDialog : public QDialog
{
    Q_OBJECT

public:
    explicit MultiSelectFileDialog(QWidget *parent = nullptr);

    QStringList selectedFiles() const;
    void setDirectory(const QString &path);

private slots:
    void onDoubleClicked(const QModelIndex &index);
    void onSelectionChanged();
    void onUpClicked();
    void onHomeClicked();
    void onOkClicked();
    void onRecentActivated(int index);
    void onClearRecent();

private:
    void setupUi();
    void updateLocationBar();
    void populateRecent();
    void updateRecentVisibility();
    void selectFileInView(const QString &filePath);
    /** Retry scrolling the file into view over a few event-loop turns (the view
        needs time to lay out a freshly-rooted/loaded directory). */
    void scrollToFileDeferred(const QString &filePath, int attemptsLeft);

    QFileSystemModel *m_model;
    QTreeView *m_tree;
    QLineEdit *m_locationBar;
    QComboBox *m_recentCombo;
    QPushButton *m_clearRecentBtn;
    QWidget *m_recentRow;
    QPushButton *m_upBtn;
    QPushButton *m_homeBtn;
    QPushButton *m_okBtn;
    QPushButton *m_cancelBtn;
    QString m_currentPath;
};
