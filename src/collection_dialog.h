#pragma once

#include "text_catalog.h"

#include <QDialog>
#include <functional>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

// One collection = one database of one books folder. This window creates a collection
// (name, where its database goes, which folder of books/archives it indexes) or edits one:
// renaming it, pointing it at another database file, or at a moved books folder.
class CollectionDialog : public QDialog {
    Q_OBJECT

public:
    enum Mode { NewCollection, EditCollection };

    // What an existing database file says about itself (read without changing it).
    struct DatabaseInfo {
        bool exists = false;
        QString collectionName;
        QString libraryPath;
        qint64 bookCount = -1;
    };
    using DatabaseProbe = std::function<DatabaseInfo(const QString &path)>;

    CollectionDialog(Mode mode, AppLanguage language, DatabaseProbe probe, QWidget *parent = nullptr);

    void setValues(const QString &name, const QString &databasePath, const QString &libraryPath, bool watchFolder);

    QString name() const;
    QString databasePath() const;   // absolute file path (".sqlite" added when missing)
    QString libraryPath() const;
    bool watchFolder() const;
    bool fullRebuild() const;       // Edit: re-index the folder from scratch
    int threadCount() const;

    void accept() override;

private:
    QString text(const char *key) const;
    void chooseDatabase();
    void chooseLibrary();
    void updateInfo();

    Mode m_mode;
    AppLanguage m_language;
    DatabaseProbe m_probe;
    bool m_nameEdited = false;
    QString m_initialDatabase;
    QString m_initialLibrary;
    QLineEdit *m_nameEdit = nullptr;
    QLineEdit *m_databaseEdit = nullptr;
    QLineEdit *m_libraryEdit = nullptr;
    QCheckBox *m_watchCheck = nullptr;
    QCheckBox *m_rebuildCheck = nullptr;
    QSpinBox *m_threadsSpin = nullptr;
    QLabel *m_infoLabel = nullptr;
};
