#include "settings_dialog.h"

#include "text_catalog.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

SettingsDialog::SettingsDialog(const AppSettings &settings, QWidget *parent)
    : QDialog(parent)
    , m_uiLanguage(settings.language())
{
    m_tabs = new QTabWidget(this);
    m_tabs->addTab(buildGeneralTab(), QString());
    m_tabs->addTab(buildEmailTab(settings), QString());
    m_tabs->addTab(buildAppsTab(settings), QString());

    m_exportFolderEdit->setText(settings.exportFolder());
    m_exportTemplateEdit->setText(settings.exportPathTemplate());
    m_exportFormatCombo->setCurrentIndex(qMax(0, m_exportFormatCombo->findData(settings.exportFormat())));
    m_writeMetadataCheck->setChecked(settings.writeMetadataOnExport());

    auto *buttonBox = new QDialogButtonBox(this);
    m_okButton = buttonBox->addButton(QDialogButtonBox::Ok);
    m_cancelButton = buttonBox->addButton(QDialogButtonBox::Cancel);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_tabs);
    layout->addWidget(buttonBox);

    populateCombos();
    setInitialSelection(settings.theme(), settings.language());

    connect(m_browseButton, &QPushButton::clicked, this, &SettingsDialog::chooseExportFolder);
    connect(buttonBox, &QDialogButtonBox::accepted, this, &SettingsDialog::accept);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    retranslateUi();
    resize(qMax(sizeHint().width(), 640), sizeHint().height());
}

QString SettingsDialog::text(const char *key) const
{
    return Strings::text(QLatin1String(key), m_uiLanguage);
}

QWidget *SettingsDialog::buildGeneralTab()
{
    auto *page = new QWidget(this);
    m_themeCombo = new QComboBox(page);
    m_languageCombo = new QComboBox(page);
    m_exportFolderEdit = new QLineEdit(page);
    m_exportTemplateEdit = new QLineEdit(page);
    m_exportFormatCombo = new QComboBox(page);
    m_exportFormatCombo->addItem(QStringLiteral(".fb2"), QStringLiteral("fb2"));
    m_exportFormatCombo->addItem(QStringLiteral(".fb2.zip"), QStringLiteral("fb2.zip"));
    m_exportFormatCombo->addItem(QStringLiteral(".epub"), QStringLiteral("epub"));
    m_exportFormatCombo->addItem(QStringLiteral(".kepub.epub (Kobo)"), QStringLiteral("kepub"));
    m_exportFormatCombo->addItem(QStringLiteral(".azw3 (Kindle)"), QStringLiteral("azw3"));
    m_exportFormatCombo->addItem(QStringLiteral(".mobi (Kindle, old)"), QStringLiteral("mobi"));
    m_writeMetadataCheck = new QCheckBox(page);
    m_themeLabel = new QLabel(page);
    m_languageLabel = new QLabel(page);
    m_exportFolderLabel = new QLabel(page);
    m_exportTemplateLabel = new QLabel(page);
    m_exportFormatLabel = new QLabel(page);
    m_browseButton = new QPushButton(page);
    m_exportTemplateHintLabel = new QLabel(page);
    m_exportTemplateHintLabel->setWordWrap(true);

    auto *pathLayout = new QHBoxLayout;
    pathLayout->addWidget(m_exportFolderEdit);
    pathLayout->addWidget(m_browseButton);
    auto *templateLayout = new QVBoxLayout;
    templateLayout->addWidget(m_exportTemplateEdit);
    templateLayout->addWidget(m_exportTemplateHintLabel);

    auto *form = new QFormLayout(page);
    form->addRow(m_themeLabel, m_themeCombo);
    form->addRow(m_languageLabel, m_languageCombo);
    form->addRow(m_exportFolderLabel, pathLayout);
    form->addRow(m_exportTemplateLabel, templateLayout);
    form->addRow(m_exportFormatLabel, m_exportFormatCombo);
    form->addRow(QString(), m_writeMetadataCheck);
    return page;
}

QWidget *SettingsDialog::buildEmailTab(const AppSettings &settings)
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    m_emailHint = new QLabel(page);
    m_emailHint->setWordWrap(true);
    m_emailHint->setOpenExternalLinks(true);
    layout->addWidget(m_emailHint);

    const SmtpSettings current = smtpSettings(settings);
    m_kindleAddressEdit = new QLineEdit(kindleAddress(settings), page);
    m_kindleAddressEdit->setPlaceholderText(QStringLiteral("name@kindle.com"));
    m_fromEdit = new QLineEdit(current.from, page);
    m_fromEdit->setPlaceholderText(QStringLiteral("me@gmail.com"));
    m_hostEdit = new QLineEdit(current.host, page);
    m_hostEdit->setPlaceholderText(QStringLiteral("smtp.gmail.com"));
    m_portSpin = new QSpinBox(page);
    m_portSpin->setRange(1, 65535);
    m_portSpin->setValue(current.port);
    m_securityCombo = new QComboBox(page);
    m_securityCombo->addItem(QStringLiteral("STARTTLS"), int(SmtpSettings::StartTls));
    m_securityCombo->addItem(QStringLiteral("SSL/TLS"), int(SmtpSettings::SslTls));
    m_securityCombo->addItem(QString(), int(SmtpSettings::None));
    m_securityCombo->setCurrentIndex(qMax(0, m_securityCombo->findData(int(current.security))));
    connect(m_securityCombo, &QComboBox::activated, this, [this]() {
        const int mode = m_securityCombo->currentData().toInt();
        if (mode == SmtpSettings::SslTls && m_portSpin->value() == 587) {
            m_portSpin->setValue(465);
        } else if (mode == SmtpSettings::StartTls && m_portSpin->value() == 465) {
            m_portSpin->setValue(587);
        }
    });
    m_userEdit = new QLineEdit(current.user, page);
    m_passwordEdit = new QLineEdit(current.password, page);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    m_convertPdfCheck = new QCheckBox(page);
    m_convertPdfCheck->setChecked(settings.uiValue(QStringLiteral("kindle/convertPdf"), false).toBool());

    auto *form = new QFormLayout;
    const QList<QPair<const char *, QWidget *>> rows{
        {"kindle.address", m_kindleAddressEdit}, {"kindle.from", m_fromEdit},
        {"kindle.smtp_host", m_hostEdit},        {"kindle.smtp_port", m_portSpin},
        {"kindle.security", m_securityCombo},    {"kindle.user", m_userEdit},
        {"kindle.password", m_passwordEdit}};
    for (const auto &row : rows) {
        auto *label = new QLabel(page);
        m_emailLabels.append({label, row.first});
        form->addRow(label, row.second);
    }
    form->addRow(QString(), m_convertPdfCheck);
    layout->addLayout(form);
    if (!SmtpMailer::tlsAvailable()) {
        auto *warning = new QLabel(page);
        warning->setWordWrap(true);
        warning->setStyleSheet(QStringLiteral("color: #c0392b;"));
        warning->setText(Strings::text(QStringLiteral("kindle.no_tls"), m_uiLanguage)
                             .arg(SmtpMailer::tlsBackendDescription()));
        layout->addWidget(warning);
    }
    layout->addStretch();
    return page;
}

QWidget *SettingsDialog::buildAppsTab(const AppSettings &settings)
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    m_appsHint = new QLabel(page);
    m_appsHint->setWordWrap(true);
    layout->addWidget(m_appsHint);
    auto *form = new QFormLayout;
    for (const QStringList &formats : QList<QStringList>{{"fb2"}, {"epub"}, {"pdf"}, {"djvu"}, {"mobi", "azw3"},
                                                         {"docx", "doc", "rtf"}, {"chm"}}) {
        ReaderRow row{formats, new QLabel(page), new QLineEdit(settings.readerCommand(formats.first()), page)};
        m_readerRows.append(row);
        form->addRow(row.label, row.edit);
    }
    m_converterLabel = new QLabel(page);
    m_converterEdit = new QLineEdit(settings.converterCommand(), page);
    form->addRow(m_converterLabel, m_converterEdit);
    layout->addLayout(form);
    layout->addStretch();
    return page;
}

void SettingsDialog::setCurrentTab(Tab tab)
{
    m_tabs->setCurrentIndex(int(tab));
}

void SettingsDialog::accept()
{
    // E-mail: only checked when something was filled in (the tab is optional).
    const QString address = m_kindleAddressEdit->text().trimmed();
    if (!address.isEmpty()) {
        if (m_hostEdit->text().trimmed().isEmpty() || m_fromEdit->text().trimmed().isEmpty()) {
            m_tabs->setCurrentIndex(EmailTab);
            QMessageBox::warning(this, text("kindle.settings_title"), text("kindle.incomplete"));
            return;
        }
        if (!Kindle::isKindleAddress(address)) {
            m_tabs->setCurrentIndex(EmailTab);
            if (QMessageBox::question(this, text("kindle.settings_title"), text("kindle.not_kindle_address"))
                != QMessageBox::Yes) {
                return;
            }
        }
    }
    QDialog::accept();
}

SmtpSettings SettingsDialog::smtpSettings(const AppSettings &settings)
{
    SmtpSettings smtp;
    smtp.host = settings.uiValue(QStringLiteral("kindle/smtpHost")).toString();
    smtp.port = settings.uiValue(QStringLiteral("kindle/smtpPort"), 587).toInt();
    smtp.security = SmtpSettings::Security(settings.uiValue(QStringLiteral("kindle/smtpSecurity"), 0).toInt());
    smtp.user = settings.uiValue(QStringLiteral("kindle/smtpUser")).toString();
    smtp.password = QString::fromUtf8(
        QByteArray::fromBase64(settings.uiValue(QStringLiteral("kindle/smtpPassword")).toByteArray()));
    smtp.from = settings.uiValue(QStringLiteral("kindle/from")).toString();
    return smtp;
}

QString SettingsDialog::kindleAddress(const AppSettings &settings)
{
    return settings.uiValue(QStringLiteral("kindle/address")).toString();
}

void SettingsDialog::saveEmailSettings(AppSettings &settings) const
{
    settings.setUiValue(QStringLiteral("kindle/address"), m_kindleAddressEdit->text().trimmed());
    settings.setUiValue(QStringLiteral("kindle/from"), m_fromEdit->text().trimmed());
    settings.setUiValue(QStringLiteral("kindle/smtpHost"), m_hostEdit->text().trimmed());
    settings.setUiValue(QStringLiteral("kindle/smtpPort"), m_portSpin->value());
    settings.setUiValue(QStringLiteral("kindle/smtpSecurity"), m_securityCombo->currentData().toInt());
    settings.setUiValue(QStringLiteral("kindle/smtpUser"), m_userEdit->text().trimmed());
    // Not encryption: only keeps the password from being readable at a glance in the .ini.
    settings.setUiValue(QStringLiteral("kindle/smtpPassword"), m_passwordEdit->text().toUtf8().toBase64());
    settings.setUiValue(QStringLiteral("kindle/convertPdf"), m_convertPdfCheck->isChecked());
}

QString SettingsDialog::exportFolder() const
{
    return m_exportFolderEdit->text().trimmed();
}

QString SettingsDialog::exportPathTemplate() const
{
    return m_exportTemplateEdit->text().trimmed();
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
    const AppTheme currentTheme = theme();
    const AppLanguage currentLanguage = this->language();
    m_uiLanguage = language;
    populateCombos();
    setInitialSelection(currentTheme, currentLanguage);
    retranslateUi();
}

void SettingsDialog::chooseExportFolder()
{
    const QString selectedDirectory = QFileDialog::getExistingDirectory(this, text("dialog.select_export"),
                                                                        exportFolder());
    if (!selectedDirectory.isEmpty()) {
        m_exportFolderEdit->setText(selectedDirectory);
    }
}

void SettingsDialog::setInitialSelection(AppTheme theme, AppLanguage language)
{
    m_themeCombo->setCurrentIndex(qMax(0, m_themeCombo->findData(static_cast<int>(theme))));
    m_languageCombo->setCurrentIndex(qMax(0, m_languageCombo->findData(static_cast<int>(language))));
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
    setWindowTitle(text("dialog.settings"));
    m_tabs->setTabText(GeneralTab, text("settings.tab_general"));
    m_tabs->setTabText(EmailTab, text("settings.tab_email"));
    m_tabs->setTabText(AppsTab, text("settings.tab_apps"));

    m_exportFolderLabel->setText(text("settings.export_folder"));
    m_exportTemplateLabel->setText(text("settings.export_template"));
    m_themeLabel->setText(text("settings.theme"));
    m_languageLabel->setText(text("settings.language"));
    m_browseButton->setText(text("settings.browse"));
    m_exportTemplateHintLabel->setText(text("settings.export_sample"));
    m_exportFormatLabel->setText(text("settings.export_format"));
    m_exportFormatCombo->setToolTip(text("settings.export_format_tooltip"));
    m_writeMetadataCheck->setText(text("settings.write_metadata"));
    m_writeMetadataCheck->setToolTip(text("settings.write_metadata_tooltip"));
    m_exportFolderEdit->setPlaceholderText(QStringLiteral("/path/to/export"));
    m_exportTemplateEdit->setPlaceholderText(QStringLiteral("%author/%title_%year.fb2"));

    m_emailHint->setText(text("kindle.settings_hint"));
    for (const auto &label : std::as_const(m_emailLabels)) {
        label.first->setText(Strings::text(QLatin1String(label.second), m_uiLanguage));
    }
    m_securityCombo->setItemText(2, text("kindle.no_encryption"));
    m_passwordEdit->setToolTip(text("kindle.password_tooltip"));
    m_convertPdfCheck->setText(text("kindle.convert_pdf"));

    m_appsHint->setText(text("settings.apps_hint"));
    m_converterLabel->setText(text("settings.converter"));
    m_converterEdit->setToolTip(text("settings.converter_tooltip"));
    m_converterEdit->setPlaceholderText(QStringLiteral("builtin"));
    for (const ReaderRow &row : std::as_const(m_readerRows)) {
        QStringList names;
        for (const QString &format : row.formats) {
            names << (format == QStringLiteral("djvu") ? QStringLiteral("DjVu") : format.toUpper());
        }
        row.label->setText(text("settings.reader_format").arg(names.join(QStringLiteral(" / "))));
        row.edit->setPlaceholderText(text("settings.reader_default"));
        row.edit->setToolTip(text("settings.reader_tooltip"));
    }
    m_okButton->setText(text("settings.ok"));
    m_cancelButton->setText(text("settings.cancel"));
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
