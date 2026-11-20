#pragma once

#include "appsettings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLineEdit>

class QLabel;
class QPushButton;

class SettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit SettingsDialog(const AppSettings &settings, QWidget *parent = nullptr);

    QString exportFolder() const;
    QString exportPathTemplate() const;
    QString collectionName() const;
    QString sqlitePath() const;
    AppTheme theme() const;
    AppLanguage language() const;
    bool exportAsZip() const;
    QString exportFormat() const;
    bool writeMetadata() const;
    QString converterCommand() const;
    QString readerCommand(const QString &format) const;
    void setLanguageContext(AppLanguage language);

private slots:
    void chooseExportFolder();
    void chooseSqlitePath();

private:
    void populateCombos();
    void setInitialSelection(AppTheme theme, AppLanguage language);
    void retranslateUi();

    AppLanguage m_uiLanguage;
    QLineEdit *m_exportFolderEdit = nullptr;
    QLineEdit *m_exportTemplateEdit = nullptr;
    QLineEdit *m_collectionNameEdit = nullptr;
    QLineEdit *m_sqlitePathEdit = nullptr;
    QCheckBox *m_exportZipCheck = nullptr;
    QComboBox *m_exportFormatCombo = nullptr;
    QCheckBox *m_writeMetadataCheck = nullptr;
    QLineEdit *m_converterEdit = nullptr;
    // Reader command rows: formats sharing one row ("mobi azw3"), label, edit.
    struct ReaderRow {
        QStringList formats;
        QLabel *label = nullptr;
        QLineEdit *edit = nullptr;
    };
    QList<ReaderRow> m_readerRows;
    QLabel *m_exportFormatLabel = nullptr;
    QLabel *m_converterLabel = nullptr;

    QComboBox *m_themeCombo = nullptr;
    QComboBox *m_languageCombo = nullptr;
    QLabel *m_exportFolderLabel = nullptr;
    QLabel *m_exportTemplateLabel = nullptr;
    QLabel *m_collectionLabel = nullptr;
    QLabel *m_sqlitePathLabel = nullptr;
    QLabel *m_themeLabel = nullptr;
    QLabel *m_languageLabel = nullptr;
    QPushButton *m_browseButton = nullptr;
    QPushButton *m_sqliteBrowseButton = nullptr;
    QPushButton *m_okButton = nullptr;
    QPushButton *m_cancelButton = nullptr;
    QLabel *m_exportTemplateHintLabel = nullptr;
};
