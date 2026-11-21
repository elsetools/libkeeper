#include "collection_dialog.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>

CollectionDialog::CollectionDialog(Mode mode, AppLanguage language, DatabaseProbe probe, QWidget *parent)
    : QDialog(parent)
    , m_mode(mode)
    , m_language(language)
    , m_probe(std::move(probe))
{
    setWindowTitle(text(mode == NewCollection ? "colset.title_new" : "colset.title_edit"));
    m_nameEdit = new QLineEdit(this);
    m_databaseEdit = new QLineEdit(this);
    m_databaseEdit->setPlaceholderText(QStringLiteral("/path/to/library.sqlite"));
    m_libraryEdit = new QLineEdit(this);
    m_libraryEdit->setPlaceholderText(QStringLiteral("/path/to/books"));
    auto *databaseBrowse = new QPushButton(text("settings.browse"), this);
    auto *libraryBrowse = new QPushButton(text("settings.browse"), this);
    m_watchCheck = new QCheckBox(text("colset.watch"), this);
    m_watchCheck->setToolTip(text("watch.tooltip"));
    m_watchCheck->setChecked(true);
    m_rebuildCheck = new QCheckBox(text("colset.rebuild"), this);
    m_rebuildCheck->setToolTip(text("colset.rebuild_tooltip"));
    m_rebuildCheck->setVisible(mode == EditCollection);
    m_threadsSpin = new QSpinBox(this);
    m_threadsSpin->setRange(1, qMax(1, QThread::idealThreadCount() * 2));
    m_threadsSpin->setValue(qMax(1, QThread::idealThreadCount()));
    m_infoLabel = new QLabel(this);
    m_infoLabel->setWordWrap(true);
    m_infoLabel->setTextFormat(Qt::RichText);

    auto *databaseRow = new QHBoxLayout;
    databaseRow->addWidget(m_databaseEdit, 1);
    databaseRow->addWidget(databaseBrowse);
    auto *libraryRow = new QHBoxLayout;
    libraryRow->addWidget(m_libraryEdit, 1);
    libraryRow->addWidget(libraryBrowse);

    auto *form = new QFormLayout;
    form->addRow(text("colset.name"), m_nameEdit);
    form->addRow(text("colset.library"), libraryRow);
    form->addRow(text("colset.database"), databaseRow);
    form->addRow(text("settings.threads"), m_threadsSpin);
    form->addRow(QString(), m_watchCheck);
    form->addRow(QString(), m_rebuildCheck);

    auto *hint = new QLabel(text("colset.hint"), this);
    hint->setWordWrap(true);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Ok)->setText(text(mode == NewCollection ? "colset.create" : "settings.ok"));
    buttons->button(QDialogButtonBox::Cancel)->setText(text("settings.cancel"));

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(hint);
    layout->addLayout(form);
    layout->addWidget(m_infoLabel);
    layout->addStretch();
    layout->addWidget(buttons);

    connect(databaseBrowse, &QPushButton::clicked, this, &CollectionDialog::chooseDatabase);
    connect(libraryBrowse, &QPushButton::clicked, this, &CollectionDialog::chooseLibrary);
    connect(m_nameEdit, &QLineEdit::textEdited, this, [this]() { m_nameEdited = true; });
    connect(m_databaseEdit, &QLineEdit::editingFinished, this, &CollectionDialog::updateInfo);
    connect(m_libraryEdit, &QLineEdit::editingFinished, this, &CollectionDialog::updateInfo);
    connect(m_rebuildCheck, &QCheckBox::toggled, this, &CollectionDialog::updateInfo);
    connect(buttons, &QDialogButtonBox::accepted, this, &CollectionDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    resize(qMax(sizeHint().width(), 680), sizeHint().height());
}

QString CollectionDialog::text(const char *key) const
{
    return Strings::text(QLatin1String(key), m_language);
}

void CollectionDialog::setValues(const QString &name, const QString &databasePath, const QString &libraryPath,
                                 bool watchFolder)
{
    m_nameEdit->setText(name);
    m_databaseEdit->setText(QDir::toNativeSeparators(databasePath));
    m_libraryEdit->setText(QDir::toNativeSeparators(libraryPath));
    m_watchCheck->setChecked(watchFolder);
    m_nameEdited = m_mode == EditCollection;
    m_initialDatabase = databasePath;
    m_initialLibrary = libraryPath;
    updateInfo();
}

QString CollectionDialog::name() const
{
    return m_nameEdit->text().trimmed();
}

QString CollectionDialog::databasePath() const
{
    QString path = QDir::fromNativeSeparators(m_databaseEdit->text().trimmed());
    if (path.isEmpty()) {
        return path;
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix != QStringLiteral("sqlite") && suffix != QStringLiteral("db")) {
        path += QStringLiteral(".sqlite");
    }
    return QFileInfo(path).absoluteFilePath();
}

QString CollectionDialog::libraryPath() const
{
    const QString path = QDir::fromNativeSeparators(m_libraryEdit->text().trimmed());
    return path.isEmpty() ? path : QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

bool CollectionDialog::watchFolder() const
{
    return m_watchCheck->isChecked();
}

bool CollectionDialog::fullRebuild() const
{
    return m_rebuildCheck->isVisible() && m_rebuildCheck->isChecked();
}

int CollectionDialog::threadCount() const
{
    return m_threadsSpin->value();
}

void CollectionDialog::chooseDatabase()
{
    QString initial = databasePath();
    if (initial.isEmpty()) {
        const QString base = name().isEmpty() ? QStringLiteral("library") : name();
        initial = QDir::home().filePath(base + QStringLiteral(".sqlite"));
    }
    // A new file name creates a database; an existing one is opened as it is.
    const QString path = QFileDialog::getSaveFileName(this, text("dialog.select_db"), initial,
                                                      QStringLiteral("SQLite Database (*.sqlite *.db)"), nullptr,
                                                      QFileDialog::DontConfirmOverwrite);
    if (path.isEmpty()) {
        return;
    }
    m_databaseEdit->setText(QDir::toNativeSeparators(path));
    if (m_probe && QFileInfo::exists(path)) {
        const DatabaseInfo info = m_probe(path);
        if (info.exists) {
            if (!info.libraryPath.isEmpty() && (m_libraryEdit->text().trimmed().isEmpty() || m_mode == NewCollection)) {
                m_libraryEdit->setText(QDir::toNativeSeparators(info.libraryPath));
            }
            if (!m_nameEdited && !info.collectionName.isEmpty()) {
                m_nameEdit->setText(info.collectionName);
            }
        }
    }
    updateInfo();
}

void CollectionDialog::chooseLibrary()
{
    const QString initial = libraryPath().isEmpty() ? QDir::homePath() : libraryPath();
    const QString path = QFileDialog::getExistingDirectory(this, text("settings.archive_folder"), initial);
    if (path.isEmpty()) {
        return;
    }
    m_libraryEdit->setText(QDir::toNativeSeparators(path));
    const QString folderName = QFileInfo(QDir::cleanPath(path)).fileName();
    if (!m_nameEdited && !folderName.isEmpty()) {
        m_nameEdit->setText(folderName);
    }
    // A new collection's database goes next to the others, named after the folder.
    if (m_mode == NewCollection && !folderName.isEmpty()) {
        const QString current = databasePath();
        if (current.isEmpty() || !QFileInfo::exists(current)) {
            const QString folder = current.isEmpty() ? QDir::homePath() : QFileInfo(current).absolutePath();
            m_databaseEdit->setText(QDir::toNativeSeparators(QDir(folder).filePath(folderName + QStringLiteral(".sqlite"))));
        }
    }
    updateInfo();
}

void CollectionDialog::updateInfo()
{
    const QString database = databasePath();
    const QString library = libraryPath();
    QStringList lines;
    if (database.isEmpty()) {
        lines << text("colset.info_no_database");
    } else if (QFileInfo::exists(database)) {
        DatabaseInfo info;
        if (m_probe) {
            info = m_probe(database);
        }
        if (info.bookCount >= 0) {
            lines << text("colset.info_existing").arg(QLocale().toString(info.bookCount));
        } else {
            lines << text("colset.info_existing_unknown");
        }
        if (!info.libraryPath.isEmpty() && !library.isEmpty()
            && QDir::cleanPath(info.libraryPath) != QDir::cleanPath(library)) {
            lines << text("colset.info_moved").arg(info.libraryPath.toHtmlEscaped());
        }
    } else {
        lines << text("colset.info_new");
    }
    if (!library.isEmpty() && !QFileInfo(library).isDir()) {
        lines << QStringLiteral("<span style='color:#c0392b'>%1</span>").arg(text("colset.info_no_folder"));
    }
    if (fullRebuild()) {
        lines << text("colset.info_rebuild");
    }
    m_infoLabel->setText(lines.join(QStringLiteral("<br>")));
}

void CollectionDialog::accept()
{
    if (name().isEmpty()) {
        QMessageBox::warning(this, windowTitle(), text("colset.need_name"));
        return;
    }
    const QString database = databasePath();
    const QString library = libraryPath();
    if (database.isEmpty()) {
        QMessageBox::warning(this, windowTitle(), text("colset.need_database"));
        return;
    }
    // A new database needs a folder to index; an existing one can be opened on its own.
    if (!QFileInfo::exists(database) && (library.isEmpty() || !QFileInfo(library).isDir())) {
        QMessageBox::warning(this, windowTitle(), text("colset.need_folder"));
        return;
    }
    if (!library.isEmpty() && !QFileInfo(library).isDir()) {
        QMessageBox::warning(this, windowTitle(), text("colset.info_no_folder"));
        return;
    }
    QDialog::accept();
}
