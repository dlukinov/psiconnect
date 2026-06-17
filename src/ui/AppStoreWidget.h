#pragma once

#include <QWidget>

class AppLibrary;
class ConnectionManager;

QT_BEGIN_NAMESPACE
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QLabel;
class QLineEdit;
class QComboBox;
QT_END_NAMESPACE

/**
 * App Store / Library page.
 *
 * Manages a local catalog of Psion application packages.
 * Users can import .sis and .app files into the library, filter by
 * platform, and install any catalogued app to a connected PDA.
 */
class AppStoreWidget : public QWidget
{
    Q_OBJECT

public:
    explicit AppStoreWidget(AppLibrary *library,
                             ConnectionManager *cm,
                             QWidget *parent = nullptr);

private slots:
    void refreshList();
    void onImportApp();
    void onRemoveFromLibrary();
    void onInstallToPda();
    void onFilterChanged();

private:
    void setupUi();

    AppLibrary        *m_library;
    ConnectionManager *m_connectionManager;

    QLineEdit   *m_searchEdit;
    QComboBox   *m_platformFilter;
    QListWidget *m_appList;
    QPushButton *m_importBtn;
    QPushButton *m_removeBtn;
    QPushButton *m_installBtn;
    QLabel      *m_detailLabel;
    QLabel      *m_statusLabel;
};
