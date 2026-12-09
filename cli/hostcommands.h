#ifndef HOSTCOMMANDS_H
#define HOSTCOMMANDS_H

#include <QStringList>

namespace Cli {

/** Runs "host <action>"; \a arguments starts with the program name, then the action and its options. Returns the exit code. */
int runHost(const QStringList &arguments);

} // namespace Cli

#endif // HOSTCOMMANDS_H
