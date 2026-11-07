#include "book_types.h"
#include "cli.h"
#include "main_window.h"

#include <QApplication>
#include <QCoreApplication>
#include <QMetaType>

int main(int argc, char *argv[])
{
    qRegisterMetaType<BookRecord>("BookRecord");
    qRegisterMetaType<QList<BookRecord>>("QList<BookRecord>");

    if (Cli::isCliInvocation(argc, argv)) {
        // Headless: no display needed (cron, systemd timers, the web server).
        QCoreApplication app(argc, argv);
        QCoreApplication::setApplicationName(QStringLiteral("fb2lib"));
        return Cli::run(QCoreApplication::arguments());
    }

    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("fb2lib"));
    QApplication::setOrganizationName(QStringLiteral("fb2lib"));

    MainWindow window;
    window.show();
    return app.exec();
}
