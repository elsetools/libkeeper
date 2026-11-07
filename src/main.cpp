#include "main_window.h"
#include "book_types.h"

#include <QApplication>
#include <QMetaType>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("fb2lib"));
    QApplication::setOrganizationName(QStringLiteral("fb2lib"));
    qRegisterMetaType<BookRecord>("BookRecord");
    qRegisterMetaType<QList<BookRecord>>("QList<BookRecord>");

    MainWindow window;
    window.show();

    return app.exec();
}
