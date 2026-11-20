#include "settings_dialog.h"

#include "text_catalog.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

SettingsDialog::SettingsDialog(const AppSettings &settings, QWidget *parent)
    : QDialog(parent)
    , m_uiLanguage(settings.language())
{
    m_exportFolderEdit = new QLineEdit(this);
    m_exportFolderEdit->setText(settings.exportFolder());

    m_exportTemplateEdit = new QLineEdit(this);
    m_exportTemplateEdit->setText(settings.exportPathTemplate());

    m_exportZipCheck = new QCheckBox(this);
    m_exportZipCheck->setChecked(settings.exportAsZip());
    m_exportZipCheck->setVisible(false);  // replaced by the format combo
    m_exportFormatCombo = new QComboBox(this);
    m_exportFormatCombo->addItem(QStringLiteral(".fb2"), QStringLiteral("fb2"));
    m_exportFormatCombo->addItem(QStringLiteral(".fb2.zip"), QStringLiteral("fb2.zip"));
    m_exportFormatCombo->addItem(QStringLiteral(".epub"), QStringLiteral("epub"));
    m_exportFormatCombo->addItem(QStringLiteral(".azw3 (Kindle)"), QStringLiteral("azw3"));
    m_exportFormatCombo->addItem(QStringLiteral(".mobi (Kindle, old)"), QStringLiteral("mobi"));
    m_exportFormatCombo->setCurrentIndex(qMax(0, m_exportFormatCombo->findData(settings.exportFormat())));
    m_writeMetadataCheck = new QCheckBox(this);
    m_writeMetadataCheck->setChecked(settings.writeMetadataOnExport());
    m_converterEdit = new QLineEdit(settings.converterCommand(), this);
    for (const QStringList &formats : QList<QStringList>{{"fb2"}, {"epub"}, {"pdf"}, {"djvu"}, {"mobi", "azw3"},
                                                         {"docx", "doc", "rtf"}, {"chm"}}) {
        m_readerRows.append({formats, new QLabel(this), new QLineEdit(settings.readerCommand(formats.first()), this)});
    }
    m_exportFormatLabel = new QLabel(this);
    m_converterLabel = new QLabel(this);

    m_collectionNameEdit = new QLineEdit(this);
    m_collectionNameEdit->setText(settings.collectionName());

    m_sqlitePathEdit = new QLineEdit(this);
    m_sqlitePathEdit->setText(settings.sqlitePath());

    m_themeCombo = new QComboBox(this);
    m_languageCombo = new QComboBox(this);

    m_exportFolderLabel = new QLabel(this);
    m_exportTemplateLabel = new QLabel(this);
    m_collectionLabel = new QLabel(this);
    m_sqlitePathLabel = new QLabel(this);
    m_themeLabel = new QLabel(this);
    m_languageLabel = new QLabel(this);

    m_browseButton = new QPushButton(this);
    m_sqliteBrowseButton = new QPushButton(this);
    m_exportTemplateHintLabel = new QLabel(this);
    m_exportTemplateHintLabel->setWordWrap(true);

    auto *pathLayout = new QHBoxLayout;
    pathLayout->addWidget(m_exportFolderEdit);
    pathLayout->addWidget(m_browseButton);

    auto *templateLayout = new QVBoxLayout;
    templateLayout->addWidget(m_exportTemplateEdit);
    templateLayout->addWidget(m_exportTemplateHintLabel);

    auto *sqliteLayout = new QHBoxLayout;
    sqliteLayout->addWidget(m_sqlitePathEdit);
    sqliteLayout->addWidget(m_sqliteBrowseButton);

    auto *formLayout = new QFormLayout;
    formLayout->addRow(m_exportFolderLabel, pathLayout);
    formLayout->addRow(m_exportTemplateLabel, templateLayout);
    formLayout->addRow(QString(), m_exportZipCheck);
    formLayout->addRow(m_exportFormatLabel, m_exportFormatCombo);
    formLayout->addRow(QString(), m_writeMetadataCheck);
    formLayout->addRow(m_converterLabel, m_converterEdit);
    for (const ReaderRow &row : std::as_const(m_readerRows)) {
        formLayout->addRow(row.label, row.edit);
    }
    formLayout->addRow(m_collectionLabel, m_collectionNameEdit);
    formLayout->addRow(m_sqlitePathLabel, sqliteLayout);
    formLayout->addRow(m_themeLabel, m_themeCombo);
    formLayout->addRow(m_languageLabel, m_languageCombo);

    auto *buttonBox = new QDialogButtonBox(this);
    m_okButton = buttonBox->addButton(QDialogButtonBox::Ok);
    m_cancelButton = buttonBox->addButton(QDialogButtonBox::Cancel);

    auto *layout = new QVBoxLayout(this);
    layout->addLayout(formLayout);
    layout->addWidget(buttonBox);

    populateCombos();
    setInitialSelection(settings.theme(), settings.language());

    connect(m_browseButton, &QPushButton::clicked, this, &SettingsDialog::chooseExportFolder);
    connect(m_sqliteBrowseButton, &QPushButton::clicked, this, &SettingsDialog::chooseSqlitePath);
    connect(buttonBox, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    retranslateUi();
}

QString SettingsDialog::exportFolder() const
{
    return m_exportFolderEdit->text().trimmed();
}

QString SettingsDialog::exportPathTemplate() const
{
    return m_exportTemplateEdit->text().trimmed();
}

QString SettingsDialog::collectionName() const
{
    return m_collectionNameEdit->text().trimmed();
}

QString SettingsDialog::sqlitePath() const
{
    return m_sqlitePathEdit->text().trimmed();
}

bool SettingsDialog::exportAsZip() const
{
    return m_exportZipCheck->isChecked();
}

AppTheme SettingsDialog::theme() const
{
    return static_cast<AppTheme>(m_themeCombo->currentData().toInt());
}

AppLanguage SettingsDialog::language() const
{
    switch (m_languageCombo->currentData().toInt()) {
    case 1:
        return AppLanguage::Russian;
    case 2:
        return AppLanguage::Belarusian;
    default:
        return AppLanguage::English;
    }
}

void SettingsDialog::setLanguageContext(AppLanguage language)
{
    m_uiLanguage = language;
    populateCombos();
    retranslateUi();
}

void SettingsDialog::chooseExportFolder()
{
    const QString selectedDirectory = QFileDialog::getExistingDirectory(
        this,
        Strings::text(QStringLiteral("dialog.select_export"), m_uiLanguage),
        exportFolder());
    if (!selectedDirectory.isEmpty()) {
        m_exportFolderEdit->setText(selectedDirectory);
    }
}

void SettingsDialog::chooseSqlitePath()
{
    const QString initialPath = m_sqlitePathEdit->text().isEmpty()
                                   ? QStringLiteral("fb2lib.sqlite")
                                   : QFileInfo(m_sqlitePathEdit->text()).absolutePath();
    const QString selectedFile = QFileDialog::getSaveFileName(
        this,
        Strings::text(QStringLiteral("dialog.select_db"), m_uiLanguage),
        initialPath,
        QStringLiteral("SQLite Database (*.sqlite *.db)"));
    if (!selectedFile.isEmpty()) {
        m_sqlitePathEdit->setText(selectedFile);
    }
}

void SettingsDialog::setInitialSelection(AppTheme theme, AppLanguage language)
{
    const int themeData = static_cast<int>(theme);
    const int themeIndex = m_themeCombo->findData(themeData);
    m_themeCombo->setCurrentIndex(themeIndex >= 0 ? themeIndex : 0);

    const int languageData = static_cast<int>(language);
    const int languageIndex = m_languageCombo->findData(languageData);
    m_languageCombo->setCurrentIndex(languageIndex >= 0 ? languageIndex : 0);
}

void SettingsDialog::populateCombos()
{
    m_themeCombo->clear();
    m_themeCombo->addItem(Strings::themeLabel(AppTheme::Light, m_uiLanguage), static_cast<int>(AppTheme::Light));
    m_themeCombo->addItem(Strings::themeLabel(AppTheme::Dark, m_uiLanguage), static_cast<int>(AppTheme::Dark));
    m_themeCombo->addItem(Strings::themeLabel(AppTheme::System, m_uiLanguage), static_cast<int>(AppTheme::System));

    m_languageCombo->clear();
    m_languageCombo->addItem(Strings::languageLabel(AppLanguage::English), static_cast<int>(AppLanguage::English));
    m_languageCombo->addItem(Strings::languageLabel(AppLanguage::Russian), static_cast<int>(AppLanguage::Russian));
    m_languageCombo->addItem(Strings::languageLabel(AppLanguage::Belarusian), static_cast<int>(AppLanguage::Belarusian));
}

void SettingsDialog::retranslateUi()
{
    setWindowTitle(Strings::text(QStringLiteral("dialog.settings"), m_uiLanguage));
    m_exportFolderLabel->setText(Strings::text(QStringLiteral("settings.export_folder"), m_uiLanguage));
    m_exportTemplateLabel->setText(Strings::text(QStringLiteral("settings.export_template"), m_uiLanguage));
    m_collectionLabel->setText(Strings::text(QStringLiteral("settings.collection_name"), m_uiLanguage));
    m_sqlitePathLabel->setText(Strings::text(QStringLiteral("settings.sqlite_path"), m_uiLanguage));
    m_themeLabel->setText(Strings::text(QStringLiteral("settings.theme"), m_uiLanguage));
    m_languageLabel->setText(Strings::text(QStringLiteral("settings.language"), m_uiLanguage));
    m_browseButton->setText(Strings::text(QStringLiteral("settings.browse"), m_uiLanguage));
    m_sqliteBrowseButton->setText(Strings::text(QStringLiteral("settings.browse"), m_uiLanguage));
    m_exportTemplateHintLabel->setText(Strings::text(QStringLiteral("settings.export_sample"), m_uiLanguage));
    m_exportZipCheck->setText(Strings::text(QStringLiteral("settings.export_zip"), m_uiLanguage));
    m_exportFormatLabel->setText(Strings::text(QStringLiteral("settings.export_format"), m_uiLanguage));
    m_exportFormatCombo->setToolTip(Strings::text(QStringLiteral("settings.export_format_tooltip"), m_uiLanguage));
    m_writeMetadataCheck->setText(Strings::text(QStringLiteral("settings.write_metadata"), m_uiLanguage));
    m_writeMetadataCheck->setToolTip(Strings::text(QStringLiteral("settings.write_metadata_tooltip"), m_uiLanguage));
    m_converterLabel->setText(Strings::text(QStringLiteral("settings.converter"), m_uiLanguage));
    m_converterEdit->setToolTip(Strings::text(QStringLiteral("settings.converter_tooltip"), m_uiLanguage));
    for (const ReaderRow &row : std::as_const(m_readerRows)) {
        QStringList names;
        for (const QString &format : row.formats) {
            names << (format == QStringLiteral("djvu") ? QStringLiteral("DjVu") : format.toUpper());
        }
        row.label->setText(Strings::text(QStringLiteral("settings.reader_format"), m_uiLanguage)
                               .arg(names.join(QStringLiteral(" / "))));
    }
    m_converterEdit->setPlaceholderText(QStringLiteral("builtin"));
    for (const ReaderRow &row : std::as_const(m_readerRows)) {
        QLineEdit *edit = row.edit;
        edit->setPlaceholderText(Strings::text(QStringLiteral("settings.reader_default"), m_uiLanguage));
        edit->setToolTip(Strings::text(QStringLiteral("settings.reader_tooltip"), m_uiLanguage));
    }
    m_okButton->setText(Strings::text(QStringLiteral("settings.ok"), m_uiLanguage));
    m_cancelButton->setText(Strings::text(QStringLiteral("settings.cancel"), m_uiLanguage));

    m_exportFolderEdit->setPlaceholderText(QStringLiteral("C:/path/to/export"));
    m_sqlitePathEdit->setPlaceholderText(QStringLiteral("/path/to/fb2lib.sqlite"));
    m_exportTemplateEdit->setPlaceholderText(QStringLiteral("%author/%title_%year.fb2"));
    m_collectionNameEdit->setPlaceholderText(QStringLiteral("fb2lib"));
}

QString SettingsDialog::exportFormat() const
{
    return m_exportFormatCombo->currentData().toString();
}

bool SettingsDialog::writeMetadata() const
{
    return m_writeMetadataCheck->isChecked();
}

QString SettingsDialog::converterCommand() const
{
    const QString command = m_converterEdit->text().trimmed();
    return command.isEmpty() ? QStringLiteral("builtin") : command;
}

QString SettingsDialog::readerCommand(const QString &format) const
{
    for (const ReaderRow &row : m_readerRows) {
        if (row.formats.contains(format)) {
            return row.edit->text().trimmed();
        }
    }
    return QString();
}
