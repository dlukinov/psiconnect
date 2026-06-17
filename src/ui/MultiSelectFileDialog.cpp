#include "MultiSelectFileDialog.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTreeView>
#include <QFileSystemModel>
#include <QLineEdit>
#include <QPushButton>
#include <QHeaderView>
#include <QStandardPaths>
#include <QLabel>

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
    m_tree->setColumnHidden(1, true);  // Hide size column
    m_tree->setColumnHidden(2, true);  // Hide type column
    m_tree->setColumnHidden(3, true);  // Hide modified date column
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);

    m_locationBar = new QLineEdit(this);
    m_locationBar->setReadOnly(true);
    m_locationBar->setText(m_currentPath);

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
}

void MultiSelectFileDialog::setupUi()
{
    auto *root = new QVBoxLayout(this);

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
    if (!selectedFiles().isEmpty()) {
        accept();
    }
}

void MultiSelectFileDialog::updateLocationBar()
{
    m_locationBar->setText(m_currentPath);
}
