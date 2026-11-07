#pragma once

#include "appsettings.h"

#include <QCheckBox>
#include <QDialog>
#include <QLineEdit>
#include <QSpinBox>

class QLabel;

class CreateDbDialog : public QDialog {
    Q_OBJECT

public:
    explicit CreateDbDialog(const AppSettings &settings,
                            const QString &initialDbFolder,
                            const QString &initialArchiveFolder,
                            QWidget *parent = nullptr);

    QString databaseFileName() const;
    QString databaseFolder() const;
    QString archiveFolder() const;
    bool fullRebuild() const;
    int threadCount() const;

private slots:
    void chooseDatabaseFolder();
    void chooseArchiveFolder();

private:
    void retranslateUi();

    AppLanguage m_language;
    QLineEdit *m_dbFileNameEdit = nullptr;
    QLineEdit *m_dbFolderEdit = nullptr;
    QLineEdit *m_archiveFolderEdit = nullptr;
    QCheckBox *m_fullRebuildCheckBox = nullptr;
    QSpinBox *m_threadsSpinBox = nullptr;
    QLabel *m_dbNameLabel = nullptr;
    QLabel *m_dbFolderLabel = nullptr;
    QLabel *m_archiveFolderLabel = nullptr;
    QLabel *m_threadsLabel = nullptr;
};
