#include "MultiSelectFileDialog.h"
#include "ViewUtils.h"

#include "core/AppSettings.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTreeView>
#include <QFileSystemModel>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QHeaderView>
#include <QStandardPaths>
#include <QLabel>
#include <QFileInfo>
#include <QDir>
#include <QTimer>
#include <QWidget>

MultiSelectFileDialog::MultiSelectFileDialog(QWidget *parent)
    : QDialog(parent)
    , m_currentPath(QStandardPaths::writableLocation(QStandardPaths::HomeLocation))
{
    setWindowTitle(tr("Select Files and/or Directories to Upload"));
    resize(600, 500);
    setModal(true);

    m_model = new QFileSystemModel(this);
    m_model->setRootPath(m_currentPath);

    m_tree = new QTreeView(this);
    m_tree->setModel(m_model);
    m_tree->setRootIndex(m_model->index(m_currentPath));
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    // Show Size and Date Modified so you can tell files apart before uploading;
    // Type stays hidden (it's verbose and adds little over the extension).
    m_tree->setColumnHidden(2, true);
    makeHeaderResizable(m_tree->header(), { 300, 90, 100, 160 });
    // Let the new columns be sorted on (e.g. newest-first when hunting a file).
    m_tree->setSortingEnabled(true);
    m_tree->sortByColumn(0, Qt::AscendingOrder);

    m_locationBar = new QLineEdit(this);
    m_locationBar->setReadOnly(true);
    m_locationBar->setText(m_currentPath);

    m_recentCombo = new QComboBox(this);
    m_recentCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_clearRecentBtn = new QPushButton(tr("Clear"), this);
    m_clearRecentBtn->setToolTip(tr("Forget the recent-uploads list"));
    populateRecent();

    m_upBtn = new QPushButton(tr("Up"), this);
    m_homeBtn = new QPushButton(tr("Home"), this);
    m_okBtn = new QPushButton(tr("OK"), this);
    m_cancelBtn = new QPushButton(tr("Cancel"), this);

    setupUi();

    connect(m_tree, &QTreeView::doubleClicked, this, &MultiSelectFileDialog::onDoubleClicked);
    connect(m_tree->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, &MultiSelectFileDialog::onSelectionChanged);
    connect(m_upBtn, &QPushButton::clicked, this, &MultiSelectFileDialog::onUpClicked);
    connect(m_homeBtn, &QPushButton::clicked, this, &MultiSelectFileDialog::onHomeClicked);
    connect(m_okBtn, &QPushButton::clicked, this, &MultiSelectFileDialog::onOkClicked);
    connect(m_cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_recentCombo, QOverload<int>::of(&QComboBox::activated),
            this, &MultiSelectFileDialog::onRecentActivated);
    connect(m_clearRecentBtn, &QPushButton::clicked,
            this, &MultiSelectFileDialog::onClearRecent);
}

void MultiSelectFileDialog::setupUi()
{
    auto *root = new QVBoxLayout(this);

    // Recent-uploads shortcut (whole row hidden when there is no history)
    m_recentRow = new QWidget(this);
    auto *recentLayout = new QHBoxLayout(m_recentRow);
    recentLayout->setContentsMargins(0, 0, 0, 0);
    recentLayout->addWidget(new QLabel(tr("Recent:"), m_recentRow));
    recentLayout->addWidget(m_recentCombo, 1);
    recentLayout->addWidget(m_clearRecentBtn);
    root->addWidget(m_recentRow);
    updateRecentVisibility();

    // Location bar with navigation buttons
    auto *navLayout = new QHBoxLayout;
    navLayout->addWidget(new QLabel(tr("Location:"), this));
    navLayout->addWidget(m_locationBar, 1);
    navLayout->addWidget(m_upBtn);
    navLayout->addWidget(m_homeBtn);
    root->addLayout(navLayout);

    // Tree view
    root->addWidget(m_tree, 1);

    // OK/Cancel buttons
    auto *btnLayout = new QHBoxLayout;
    btnLayout->addStretch();
    btnLayout->addWidget(m_okBtn);
    btnLayout->addWidget(m_cancelBtn);
    root->addLayout(btnLayout);
}

QStringList MultiSelectFileDialog::selectedFiles() const
{
    QStringList result;
    const auto indexes = m_tree->selectionModel()->selectedIndexes();
    for (const auto &idx : indexes) {
        // Only include the first column (filename) to avoid duplicates
        if (idx.column() != 0) continue;
        result.append(m_model->filePath(idx));
    }
    return result;
}

void MultiSelectFileDialog::setDirectory(const QString &path)
{
    m_currentPath = path;
    m_model->setRootPath(m_currentPath);
    m_tree->setRootIndex(m_model->index(m_currentPath));
    updateLocationBar();
}

void MultiSelectFileDialog::onDoubleClicked(const QModelIndex &index)
{
    // If it's a directory, navigate into it
    if (m_model->isDir(index)) {
        const QString newPath = m_model->filePath(index);
        setDirectory(newPath);
    }
}

void MultiSelectFileDialog::onSelectionChanged()
{
    // Enable OK only if something is selected
    m_okBtn->setEnabled(!selectedFiles().isEmpty());
}

void MultiSelectFileDialog::onUpClicked()
{
    QFileInfo info(m_currentPath);
    QString parent = info.dir().absolutePath();
    if (parent != m_currentPath) {  // Prevent infinite loop at root
        setDirectory(parent);
    }
}

void MultiSelectFileDialog::onHomeClicked()
{
    setDirectory(QStandardPaths::writableLocation(QStandardPaths::HomeLocation));
}

void MultiSelectFileDialog::onOkClicked()
{
    const QStringList files = selectedFiles();
    if (files.isEmpty()) return;

    // Remember plain files (not directories) for quick re-selection next time,
    // newest first.
    for (const QString &f : files) {
        if (QFileInfo(f).isFile())
            AppSettings::addRecentUploadPath(f);
    }
    accept();
}

void MultiSelectFileDialog::populateRecent()
{
    m_recentCombo->clear();
    m_recentCombo->addItem(tr("— Recent uploads —"), QString());

    const QStringList recent = AppSettings::recentUploadPaths();
    for (const QString &path : recent) {
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) continue;   // skip vanished/moved files
        // Show "name — /parent/dir" so identically named files stay distinguishable.
        m_recentCombo->addItem(tr("%1 — %2").arg(fi.fileName(), fi.absolutePath()), path);
        m_recentCombo->setItemData(m_recentCombo->count() - 1, path, Qt::ToolTipRole);
    }
}

void MultiSelectFileDialog::updateRecentVisibility()
{
    // >1 because index 0 is the "— Recent uploads —" placeholder.
    m_recentRow->setVisible(m_recentCombo->count() > 1);
}

void MultiSelectFileDialog::onClearRecent()
{
    AppSettings::clearRecentUploadPaths();
    populateRecent();
    updateRecentVisibility();
}

void MultiSelectFileDialog::onRecentActivated(int index)
{
    if (index <= 0) return;   // the placeholder row
    const QString path = m_recentCombo->itemData(index).toString();
    m_recentCombo->setCurrentIndex(0);   // reset so the same item can be re-picked
    if (path.isEmpty()) return;

    const QFileInfo fi(path);
    if (!fi.exists()) return;

    // Jump to the file's folder, then highlight the file itself.
    setDirectory(fi.absolutePath());
    selectFileInView(path);
}

void MultiSelectFileDialog::selectFileInView(const QString &filePath)
{
    // QFileSystemModel populates a freshly-rooted directory asynchronously, so the
    // index may not exist yet. Try now, and once more when the directory finishes
    // loading.
    auto trySelect = [this, filePath]() -> bool {
        const QModelIndex idx = m_model->index(filePath);
        if (!idx.isValid()) return false;
        m_tree->setCurrentIndex(idx);
        m_tree->selectionModel()->select(
            idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        onSelectionChanged();
        m_tree->setFocus();
        // Retry the scroll over the next few event-loop turns: the view has just
        // been re-rooted and needs time to lay out before scrollTo can find the row.
        scrollToFileDeferred(filePath, 8);
        return true;
    };

    // Select now if the index already resolves, but ALSO re-run once the directory
    // finishes loading (the immediate index may be valid before the view lays out,
    // or the directory may still be loading for a fresh path).
    trySelect();

    const QString wantDir = QDir::cleanPath(QFileInfo(filePath).absolutePath());
    auto *conn = new QMetaObject::Connection;
    *conn = connect(m_model, &QFileSystemModel::directoryLoaded, this,
                    [this, filePath, wantDir, conn, trySelect](const QString &loaded) {
        if (QDir::cleanPath(loaded) != wantDir) return;
        trySelect();
        QObject::disconnect(*conn);
        delete conn;
    });
}

void MultiSelectFileDialog::scrollToFileDeferred(const QString &filePath, int attemptsLeft)
{
    if (attemptsLeft <= 0) return;
    QTimer::singleShot(40, this, [this, filePath, attemptsLeft]() {
        const QModelIndex idx = m_model->index(filePath);
        if (idx.isValid()) {
            m_tree->scrollTo(idx, QAbstractItemView::PositionAtCenter);
            m_tree->setCurrentIndex(idx);
        }
        scrollToFileDeferred(filePath, attemptsLeft - 1);
    });
}

void MultiSelectFileDialog::updateLocationBar()
{
    m_locationBar->setText(m_currentPath);
}
