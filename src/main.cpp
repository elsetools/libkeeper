#include "book_types.h"
#include "cli.h"
#include "main_window.h"

#include <QApplication>
#include <QIcon>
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
    // Matches fb2lib.desktop when installed; the built-in icon covers a plain ./build/fb2lib.
    QGuiApplication::setDesktopFileName(QStringLiteral("fb2lib"));
    QIcon icon;
    for (const int size : {16, 32, 48, 64, 128, 256}) {
        icon.addFile(QStringLiteral(":/icons/fb2lib-%1.png").arg(size), QSize(size, size));
    }
    QApplication::setWindowIcon(icon);

    MainWindow window;
    window.show();
    return app.exec();
}
