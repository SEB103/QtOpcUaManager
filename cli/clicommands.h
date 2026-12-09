#ifndef CLICOMMANDS_H
#define CLICOMMANDS_H

#include <QJsonObject>
#include <QString>
#include <QStringList>

/** Subcommands and output contract of the opcuamanager-cli executable. */
namespace Cli {

/** Version of the JSON result contract printed on stdout. */
inline constexpr int kApiVersion = 1;

/** Process exit codes. */
enum ExitCode {
    /** The operation completed; for diff: no differences. */
    ExitOk = 0,
    /** A snapshot was written but is incomplete; for diff: differences were found. */
    ExitIncomplete = 1,
    /** The operation failed or the arguments were invalid. */
    ExitError = 2,
    /** The operation was cancelled (Ctrl+C); nothing was written. */
    ExitCancelled = 3
};

/** Prints the JSON result of \a command with \a outcome and \a members on stdout. */
void printResult(const QString &command, const QString &outcome, const QJsonObject &members);

/** Prints an error result for \a command and returns ExitError. */
int fail(const QString &command, const QString &error);

/** Installs the message handler that writes log lines to stderr and the log file. */
void installMessageHandler();

/** Runs the command line \a arguments (including the program name) and returns the exit code. */
int run(const QStringList &arguments);

} // namespace Cli

#endif // CLICOMMANDS_H
