#pragma once

#include <QStringList>

namespace Cli {
// True when argv asks for a headless command (--update, --rebuild, ...).
bool isCliInvocation(int argc, char *argv[]);
// Runs the command; requires a Q(Core)Application. Returns the process exit code.
int run(const QStringList &arguments);
}
