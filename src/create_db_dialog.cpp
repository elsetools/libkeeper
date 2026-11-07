#include "create_db_dialog.h"

#include "text_catalog.h"

#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>

CreateDbDialog::CreateDbDialog(const AppSettings &settings, const QString &initialDbFolder, const QString &initialArchiveFolder, QWidget *parent)
    : QDialog(parent)
    , m_language(settings.language())
{
    m_dbFileNameEdit = new QLineEdit(this);
    m_dbFileNameEdit->setText(QStringLiteral("fb2lib.sqlite"));

    m_dbFolderEdit = new QLineEdit(this);
    m_dbFolderEdit->setText(initialDbFolder);

    m_archiveFolderEdit = new QLineEdit(this);
    m_archiveFolderEdit->setText(initialArchiveFolder);

    m_fullRebuildCheckBox = new QCheckBox(this);
    m_fullRebuildCheckBox->setChecked(true);

    m_threadsSpinBox = new QSpinBox(this);
    m_threadsSpinBox->setMinimum(1);
    m_threadsSpinBox->setMaximum(qMax(1, QThread::idealThreadCount()));
    m_threadsSpinBox->setValue(qMax(1, QThread::idealThreadCount()));

    m_dbNameLabel = new QLabel(this);
    m_dbFolderLabel = new QLabel(this);
    m_archiveFolderLabel = new QLabel(this);
    m_threadsLabel = new QLabel(this);

    auto *dbFolderLayout = new QHBoxLayout;
    auto *dbFolderBrowse = new QPushButton(Strings::text(QStringLiteral("settings.browse"), m_language), this);
    auto *archiveFolderLayout = new QHBoxLayout;
    auto *archiveFolderBrowse = new QPushButton(Strings::text(QStringLiteral("settings.browse"), m_language), this);
    dbFolderLayout->addWidget(m_dbFolderEdit);
    dbFolderLayout->addWidget(dbFolderBrowse);
    archiveFolderLayout->addWidget(m_archiveFolderEdit);
    archiveFolderLayout->addWidget(archiveFolderBrowse);

    auto *formLayout = new QFormLayout;
    formLayout->addRow(m_dbNameLabel, m_dbFileNameEdit);
    formLayout->addRow(m_dbFolderLabel, dbFolderLayout);
    formLayout->addRow(m_archiveFolderLabel, archiveFolderLayout);
    formLayout->addRow(new QLabel(this), m_fullRebuildCheckBox);
    formLayout->addRow(m_threadsLabel, m_threadsSpinBox);

    auto *buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(formLayout);
    layout->addWidget(buttonBox);

    connect(dbFolderBrowse, &QPushButton::clicked, this, &CreateDbDialog::chooseDatabaseFolder);
    connect(archiveFolderBrowse, &QPushButton::clicked, this, &CreateDbDialog::chooseArchiveFolder);
    connect(buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    retranslateUi();
}

QString CreateDbDialog::databaseFileName() const
{
    QString fileName = m_dbFileNameEdit->text().trimmed();
    if (!fileName.endsWith(QStringLiteral(".sqlite"), Qt::CaseInsensitive)) {
        fileName += QStringLiteral(".sqlite");
    }
    return fileName;
}

QString CreateDbDialog::databaseFolder() const
{
    return m_dbFolderEdit->text().trimmed();
}

QString CreateDbDialog::archiveFolder() const
{
    return m_archiveFolderEdit->text().trimmed();
}

bool CreateDbDialog::fullRebuild() const
{
    return m_fullRebuildCheckBox->isChecked();
}

int CreateDbDialog::threadCount() const
{
    return m_threadsSpinBox->value();
}

void CreateDbDialog::chooseDatabaseFolder()
{
    const QString initial = m_dbFolderEdit->text().isEmpty()
                               ? QDir::homePath()
                               : m_dbFolderEdit->text();
    const QString selected = QFileDialog::getExistingDirectory(this, Strings::text(QStringLiteral("settings.database_folder"), m_language), initial);
    if (!selected.isEmpty()) {
        m_dbFolderEdit->setText(selected);
    }
}

void CreateDbDialog::chooseArchiveFolder()
{
    const QString initial = m_archiveFolderEdit->text().isEmpty()
                               ? QDir::homePath()
                               : m_archiveFolderEdit->text();
    const QString selected = QFileDialog::getExistingDirectory(this, Strings::text(QStringLiteral("settings.archive_folder"), m_language), initial);
    if (!selected.isEmpty()) {
        m_archiveFolderEdit->setText(selected);
    }
}

void CreateDbDialog::retranslateUi()
{
    setWindowTitle(Strings::text(QStringLiteral("dialog.create_db"), m_language));
    m_dbFileNameEdit->setPlaceholderText(QStringLiteral("fb2lib.sqlite"));
    m_dbFolderEdit->setPlaceholderText(QStringLiteral("/path/to/database/folder"));
    m_archiveFolderEdit->setPlaceholderText(QStringLiteral("/path/to/archives"));
    m_fullRebuildCheckBox->setText(Strings::text(QStringLiteral("settings.rebuild"), m_language));
    m_dbNameLabel->setText(Strings::text(QStringLiteral("settings.db_name"), m_language));
    m_dbFolderLabel->setText(Strings::text(QStringLiteral("settings.database_folder"), m_language));
    m_archiveFolderLabel->setText(Strings::text(QStringLiteral("settings.archive_folder"), m_language));
    m_threadsLabel->setText(Strings::text(QStringLiteral("settings.threads"), m_language));
}
