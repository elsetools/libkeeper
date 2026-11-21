#pragma once

#include "appsettings.h"
#include "smtp_mailer.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>

class QLabel;
class QPushButton;
class QSpinBox;
class QTabWidget;

// Application settings in three tabs:
//   General — theme, language, export (folder, path template, format, metadata);
//   E-mail  — "Send to Kindle" address and the SMTP account it is sent from;
//   Apps    — programs that open each format and the converter.
// The collection's own settings (name, database, books folder) live in the collection
// settings window (Collections menu).
class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    enum Tab { GeneralTab = 0, EmailTab = 1, AppsTab = 2 };

    explicit SettingsDialog(const AppSettings &settings, QWidget *parent = nullptr);

    void setCurrentTab(Tab tab);

    QString exportFolder() const;
    QString exportPathTemplate() const;
    AppTheme theme() const;
    AppLanguage language() const;
    QString exportFormat() const;
    bool writeMetadata() const;
    QString converterCommand() const;
    QString readerCommand(const QString &format) const;
    void setLanguageContext(AppLanguage language);

    // Writes the E-mail tab into the settings (ui "kindle/*" keys).
    void saveEmailSettings(AppSettings &settings) const;
    // The SMTP account stored by saveEmailSettings().
    static SmtpSettings smtpSettings(const AppSettings &settings);
    static QString kindleAddress(const AppSettings &settings);

    void accept() override;

private slots:
    void chooseExportFolder();

private:
    QWidget *buildGeneralTab();
    QWidget *buildEmailTab(const AppSettings &settings);
    QWidget *buildAppsTab(const AppSettings &settings);
    void populateCombos();
    void setInitialSelection(AppTheme theme, AppLanguage language);
    void retranslateUi();
    QString text(const char *key) const;

    AppLanguage m_uiLanguage;
    QTabWidget *m_tabs = nullptr;

    // General
    QLineEdit *m_exportFolderEdit = nullptr;
    QLineEdit *m_exportTemplateEdit = nullptr;
    QComboBox *m_exportFormatCombo = nullptr;
    QCheckBox *m_writeMetadataCheck = nullptr;
    QComboBox *m_themeCombo = nullptr;
    QComboBox *m_languageCombo = nullptr;
    QLabel *m_exportFolderLabel = nullptr;
    QLabel *m_exportTemplateLabel = nullptr;
    QLabel *m_exportFormatLabel = nullptr;
    QLabel *m_themeLabel = nullptr;
    QLabel *m_languageLabel = nullptr;
    QLabel *m_exportTemplateHintLabel = nullptr;
    QPushButton *m_browseButton = nullptr;

    // E-mail
    QLabel *m_emailHint = nullptr;
    QLineEdit *m_kindleAddressEdit = nullptr;
    QLineEdit *m_fromEdit = nullptr;
    QLineEdit *m_hostEdit = nullptr;
    QSpinBox *m_portSpin = nullptr;
    QComboBox *m_securityCombo = nullptr;
    QLineEdit *m_userEdit = nullptr;
    QLineEdit *m_passwordEdit = nullptr;
    QCheckBox *m_convertPdfCheck = nullptr;
    QList<QPair<QLabel *, const char *>> m_emailLabels;

    // Apps
    QLineEdit *m_converterEdit = nullptr;
    QLabel *m_converterLabel = nullptr;
    QLabel *m_appsHint = nullptr;
    struct ReaderRow {
        QStringList formats;
        QLabel *label = nullptr;
        QLineEdit *edit = nullptr;
    };
    QList<ReaderRow> m_readerRows;

    QPushButton *m_okButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
};
