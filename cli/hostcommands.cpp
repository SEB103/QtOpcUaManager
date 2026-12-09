#include "hostcommands.h"

#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QThread>

#include <memory>
#include <optional>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "clicommands.h"
#include "serverhost/autostart.h"
#include "serverhost/hostclient.h"
#include "serverhost/hostpaths.h"
#include "serverhost/hostprotocol.h"
#include "serverhost/hostslot.h"
#include "serverhost/hoststate.h"
#include "serverproject/serverprojectserializer.h"

/*!
    \namespace Cli
    \brief The "host" command group of opcuamanager-cli.

    Controls the per-user server host (OpcUaServerHost.exe): status, deploy,
    start, stop, restart, clear-warning and autostart. While no host runs the
    commands work on the slot directory of this copy directly.
*/

namespace {

using namespace ServerHost;

const QString kCommand = QStringLiteral("host");

/*!
 * \internal
 * \brief Result of asking the control pipe for the host status.
 */
struct Probe
{
    bool up = false;        //!< A host answered the status request.
    bool mismatch = false;  //!< A host answered, but speaks another protocol version.
    QString hostVersion;    //!< Version reported with a protocol mismatch.
    QJsonObject status;     //!< The host's status object (valid when \c up).
};

/*!
 * \internal
 * \brief Returns true if \a answer is the host's protocol-mismatch refusal.
 */
bool isMismatch(const QJsonObject &answer)
{
    return !answer.value(QStringLiteral("ok")).toBool()
           && answer.value(QStringLiteral("error")).toString() == QLatin1String("protocol mismatch");
}

/*!
 * \internal
 * \brief Returns the error text for a host of another protocol version.
 * \param answer The refusal answer carrying the host version.
 */
QString mismatchText(const QJsonObject &answer)
{
    return QStringLiteral("the running server host is a different version (%1); "
                          "stop it and start this one")
        .arg(answer.value(QStringLiteral("hostVersion")).toString(QStringLiteral("unknown")));
}

/*!
 * \internal
 * \brief Builds a control request for \a cmd that carries the protocol version.
 * \param cmd The protocol command name.
 */
QJsonObject makeRequest(const char *cmd)
{
    return QJsonObject{{QStringLiteral("protocol"), kProtocolVersion},
                       {QStringLiteral("cmd"), QLatin1String(cmd)}};
}

/*!
 * \internal
 * \brief Asks the host pipe for its status.
 * \param timeoutMs Maximum time to wait for the answer.
 */
Probe probe(int timeoutMs)
{
    Probe result;
    HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(makeRequest(Command::Status), timeoutMs, &error);
    if (!answer)
        return result;
    if (isMismatch(*answer)) {
        result.mismatch = true;
        result.hostVersion = answer->value(QStringLiteral("hostVersion")).toString();
        return result;
    }
    result.up = answer->value(QStringLiteral("ok")).toBool();
    result.status = answer->value(QStringLiteral("status")).toObject();
    return result;
}

/*!
 * \internal
 * \brief Returns the autostart registration as {enabled, path, matches}.
 */
QJsonObject autostartObject()
{
    const AutostartInfo info = autostartInfo(hostExecutablePath());
    return QJsonObject{{QStringLiteral("enabled"), info.enabled},
                       {QStringLiteral("path"), info.path},
                       {QStringLiteral("matches"), info.matches}};
}

/*!
 * \internal
 * \brief Returns the status of a host that is not running, read from state.json and the registry.
 */
QJsonObject notRunningStatus()
{
    const QJsonObject state = toJson(loadSlotState(slotDir()));
    return QJsonObject{{QStringLiteral("hostState"), QStringLiteral("notRunning")},
                       {QStringLiteral("slotDir"), slotDir()},
                       {QStringLiteral("project"), state.value(QStringLiteral("current"))},
                       {QStringLiteral("warning"), state.value(QStringLiteral("warning"))},
                       {QStringLiteral("autostart"), autostartObject()}};
}

/*!
 * \internal
 * \brief Returns \a status extended with the autostart registration of this copy.
 * \param status The host's status object.
 */
QJsonObject withAutostart(QJsonObject status)
{
    status.insert(QStringLiteral("autostart"), autostartObject());
    return status;
}

/*!
 * \internal
 * \brief Returns true if the process \a pid still exists.
 * \param pid The process id.
 */
bool processAlive(qint64 pid)
{
#ifdef Q_OS_WIN
    if (pid <= 0)
        return false;
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return alive;
#else
    return pid > 0;
#endif
}

/*!
 * \internal
 * \brief Parses \a arguments for \a action, accepting only the options in \a parser.
 *
 * Prints help (exit 0) or an error result (exit 2) itself.
 *
 * \param parser The configured parser; the help option is added here.
 * \param arguments The arguments including the program name.
 * \param action The action name used in error messages.
 * \return -1 to continue, otherwise the exit code to return.
 */
int parseArguments(QCommandLineParser &parser, const QStringList &arguments, const QString &action)
{
    const QCommandLineOption help = parser.addHelpOption();
    if (!parser.parse(arguments))
        return Cli::fail(kCommand, QStringLiteral("%1: %2").arg(action, parser.errorText()));
    if (parser.isSet(help)) {
        const QByteArray text = parser.helpText().toUtf8();
        std::fwrite(text.constData(), 1, size_t(text.size()), stdout);
        std::fflush(stdout);
        return Cli::ExitOk;
    }
    return -1;
}

/*!
 * \internal
 * \brief Prints an Ok result for \a action with \a members and returns ExitOk.
 */
int succeed(const QString &action, QJsonObject members = {})
{
    members.insert(QStringLiteral("action"), action);
    Cli::printResult(kCommand, QStringLiteral("Ok"), members);
    return Cli::ExitOk;
}

/*!
 * \internal
 * \brief Starts the host detached and waits up to 5 s until its pipe answers.
 *
 * The child inherits this process's environment, so the test seams propagate. An
 * already running host is a success.
 *
 * \param status Receives the host status on success.
 * \param error Receives the failure text.
 * \return True if a host is running afterwards.
 */
bool startHost(QJsonObject *status, QString *error)
{
    const Probe running = probe(2000);
    if (running.mismatch) {
        *error = mismatchText(QJsonObject{{QStringLiteral("hostVersion"), running.hostVersion}});
        return false;
    }
    if (running.up) {
        *status = running.status;
        return true;
    }
    const QString exe = hostExecutablePath();
    if (exe.isEmpty()) {
        *error = QStringLiteral("OpcUaServerHost.exe was not found next to the application");
        return false;
    }
    if (!QProcess::startDetached(exe, {})) {
        *error = QStringLiteral("cannot start %1").arg(QDir::toNativeSeparators(exe));
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        const Probe now = probe(500);
        if (now.up) {
            *status = now.status;
            return true;
        }
        QThread::msleep(100);
    }
    *error = QStringLiteral("the server host did not answer within 5 s");
    return false;
}

/*!
 * \internal
 * \brief Deploys \a project through the running host \a hostStatus.
 *
 * Stages into the host's slot directory, sends the deploy request and waits for the
 * answer. A fall back to the previous project is reported as an error with fellBack.
 *
 * \param project The loaded project.
 * \param sourcePath Absolute path of the file the project was loaded from.
 * \param hostStatus Status of the running host (provides slotDir and hostExe).
 * \param timeoutMs Wait limit for the deploy answer; negative waits while connected.
 */
int deployViaHost(const ServerProject::ProjectData &project, const QString &sourcePath,
                  const QJsonObject &hostStatus, int timeoutMs)
{
    const QString hostSlot = hostStatus.value(QStringLiteral("slotDir")).toString();
    if (hostSlot.isEmpty())
        return Cli::fail(kCommand, QStringLiteral("the running server host does not report its slot "
                                                  "directory; stop it and start this one"));
    const StageResult staged = stageProject(hostSlot, project, sourcePath);
    if (!staged.ok)
        return Cli::fail(kCommand, staged.error);

    QJsonObject request = makeRequest(Command::Deploy);
    request.insert(QStringLiteral("staging"), staged.stagingDir);
    HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(request, timeoutMs, &error);
    if (!answer)
        return Cli::fail(kCommand, QStringLiteral("deploy: %1").arg(error));
    if (isMismatch(*answer))
        return Cli::fail(kCommand, mismatchText(*answer));

    QJsonObject members;
    const QJsonObject status = withAutostart(answer->value(QStringLiteral("status")).toObject());
    members.insert(QStringLiteral("action"), QStringLiteral("deploy"));
    members.insert(QStringLiteral("status"), status);
    const QString hostExe = hostStatus.value(QStringLiteral("hostExe")).toString();
    const QString ownExe = hostExecutablePath();
    if (!hostExe.isEmpty()
        && QDir::cleanPath(QDir::fromNativeSeparators(hostExe)).compare(
               QDir::cleanPath(QDir::fromNativeSeparators(ownExe)), Qt::CaseInsensitive) != 0) {
        members.insert(QStringLiteral("note"),
                       QStringLiteral("deployed to the host of %1").arg(hostExe));
    }
    if (answer->value(QStringLiteral("ok")).toBool()) {
        Cli::printResult(kCommand, QStringLiteral("Ok"), members);
        return Cli::ExitOk;
    }
    const QString text = answer->value(QStringLiteral("error")).toString(
        QStringLiteral("the deploy failed"));
    members.insert(QStringLiteral("fellBack"), answer->value(QStringLiteral("fellBack")).toBool());
    members.insert(QStringLiteral("error"), text);
    qWarning().noquote() << "error:" << text;
    Cli::printResult(kCommand, QStringLiteral("Error"), members);
    return Cli::ExitError;
}

/*!
 * \internal
 * \brief Deploys \a project while no host runs: commits it into this copy's slot.
 *
 * Takes the deploy lock, re-checks once that no host came up meanwhile (then the
 * deploy goes through the pipe instead), stages and commits.
 *
 * \param project The loaded project.
 * \param sourcePath Absolute path of the file the project was loaded from.
 * \param timeoutMs Wait limit passed on when the host turned up.
 * \param deployedOffline Set to true when the slot was committed directly.
 * \return The exit code, or -1 when the slot was committed and the caller continues.
 */
int deployOffline(const ServerProject::ProjectData &project, const QString &sourcePath, int timeoutMs,
                  bool *deployedOffline)
{
    const QString slot = slotDir();
    std::unique_ptr<QLockFile> lock = lockDeploy(slot, 5000);
    if (!lock)
        return Cli::fail(kCommand, QStringLiteral("cannot take the deploy lock of %1").arg(slot));

    const Probe now = probe(1000);
    if (now.mismatch)
        return Cli::fail(kCommand, mismatchText(QJsonObject{{QStringLiteral("hostVersion"), now.hostVersion}}));
    if (now.up) {
        lock.reset();
        return deployViaHost(project, sourcePath, now.status, timeoutMs);
    }

    const StageResult staged = stageProject(slot, project, sourcePath);
    if (!staged.ok)
        return Cli::fail(kCommand, staged.error);
    QString error;
    if (!commitStaged(slot, staged, &error)) {
        QString recoverError;
        recoverSlot(slot, &recoverError);
        return Cli::fail(kCommand, QStringLiteral("cannot commit the project: %1").arg(error));
    }
    *deployedOffline = true;
    return -1;
}

/*!
 * \internal
 * \brief Implements "host deploy <file> [--start] [--timeout <s>]".
 * \param arguments The arguments including the program name.
 */
int runDeploy(const QStringList &arguments)
{
    const QString action = QStringLiteral("deploy");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Deploys a .uaserver project into the server host.\n\n"
                       "A running host switches to the project (falling back to the previous one on "
                       "failure, exit 2). Without a host the project is committed to the slot."));
    parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("The .uaserver project."));
    const QCommandLineOption startOption(QStringLiteral("start"),
                                         QStringLiteral("Start the host afterwards."));
    const QCommandLineOption timeoutOption(QStringLiteral("timeout"),
                                           QStringLiteral("Seconds to wait for the deploy (default: until "
                                                          "the host answers)."),
                                           QStringLiteral("s"));
    parser.addOption(startOption);
    parser.addOption(timeoutOption);
    if (const int code = parseArguments(parser, arguments, action); code >= 0)
        return code;
    if (parser.positionalArguments().size() != 1)
        return Cli::fail(kCommand, QStringLiteral("deploy needs exactly one .uaserver file"));
    int timeoutMs = -1;
    if (parser.isSet(timeoutOption)) {
        bool ok = false;
        const int seconds = parser.value(timeoutOption).toInt(&ok);
        if (!ok || seconds <= 0)
            return Cli::fail(kCommand, QStringLiteral("--timeout must be a positive number of seconds"));
        timeoutMs = seconds * 1000;
    }

    const QString file = QFileInfo(parser.positionalArguments().constFirst()).absoluteFilePath();
    const ServerProject::Serializer::LoadResult loaded = ServerProject::Serializer::load(file);
    if (!loaded.ok)
        return Cli::fail(kCommand, QStringLiteral("%1: %2").arg(file, loaded.errorString));

    const Probe running = probe(2000);
    if (running.mismatch)
        return Cli::fail(kCommand, mismatchText(QJsonObject{{QStringLiteral("hostVersion"),
                                                             running.hostVersion}}));
    if (running.up) {
        const int code = deployViaHost(loaded.data, file, running.status, timeoutMs);
        return code;
    }

    bool committed = false;
    const int code = deployOffline(loaded.data, file, timeoutMs, &committed);
    if (!committed)
        return code;

    QJsonObject members{{QStringLiteral("deployed"), QStringLiteral("slot")},
                        {QStringLiteral("slotDir"), slotDir()}};
    if (parser.isSet(startOption)) {
        QJsonObject status;
        QString error;
        if (!startHost(&status, &error))
            return Cli::fail(kCommand, error);
        members.insert(QStringLiteral("status"), withAutostart(status));
    } else {
        members.insert(QStringLiteral("status"), notRunningStatus());
    }
    return succeed(action, members);
}

/*!
 * \internal
 * \brief Implements "host status".
 * \param arguments The arguments including the program name.
 */
int runStatus(const QStringList &arguments)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Shows the state of the server host."));
    if (const int code = parseArguments(parser, arguments, QStringLiteral("status")); code >= 0)
        return code;
    const Probe now = probe(2000);
    if (now.mismatch)
        return Cli::fail(kCommand, mismatchText(QJsonObject{{QStringLiteral("hostVersion"), now.hostVersion}}));
    return succeed(QStringLiteral("status"),
                   {{QStringLiteral("status"), now.up ? withAutostart(now.status) : notRunningStatus()}});
}

/*!
 * \internal
 * \brief Implements "host start".
 * \param arguments The arguments including the program name.
 */
int runStart(const QStringList &arguments)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Starts the server host (no-op if it runs)."));
    if (const int code = parseArguments(parser, arguments, QStringLiteral("start")); code >= 0)
        return code;
    QJsonObject status;
    QString error;
    if (!startHost(&status, &error))
        return Cli::fail(kCommand, error);
    return succeed(QStringLiteral("start"), {{QStringLiteral("status"), withAutostart(status)}});
}

/*!
 * \internal
 * \brief Implements "host stop".
 *
 * Sends the stop request and waits up to 8 s until the pipe is gone and the host
 * process has ended. A host that is not running is a success.
 *
 * \param arguments The arguments including the program name.
 */
int runStop(const QStringList &arguments)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Stops the server host and its runtime."));
    if (const int code = parseArguments(parser, arguments, QStringLiteral("stop")); code >= 0)
        return code;
    const Probe now = probe(2000);
    if (now.mismatch)
        return Cli::fail(kCommand, mismatchText(QJsonObject{{QStringLiteral("hostVersion"), now.hostVersion}}));
    if (!now.up)
        return succeed(QStringLiteral("stop"), {{QStringLiteral("status"), notRunningStatus()}});

    const qint64 hostPid = now.status.value(QStringLiteral("hostPid")).toInteger();
    HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(makeRequest(Command::Stop), 5000, &error);
    if (!answer)
        return Cli::fail(kCommand, QStringLiteral("stop: %1").arg(error));
    if (!answer->value(QStringLiteral("ok")).toBool())
        return Cli::fail(kCommand, answer->value(QStringLiteral("error")).toString(
                                       QStringLiteral("the host refused to stop")));
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 8000) {
        if (!probe(300).up && !processAlive(hostPid))
            return succeed(QStringLiteral("stop"), {{QStringLiteral("status"), notRunningStatus()}});
        QThread::msleep(100);
    }
    return Cli::fail(kCommand, QStringLiteral("the server host did not stop within 8 s"));
}

/*!
 * \internal
 * \brief Implements "host restart" and "host clear-warning" over the pipe.
 *
 * \param arguments The arguments including the program name.
 * \param action The action name ("restart" or "clear-warning").
 */
int runPipeAction(const QStringList &arguments, const QString &action)
{
    const bool isRestart = action == QLatin1String("restart");
    QCommandLineParser parser;
    parser.setApplicationDescription(isRestart ? QStringLiteral("Restarts the runtime of the deployed project.")
                                               : QStringLiteral("Clears the recorded deploy warning."));
    if (const int code = parseArguments(parser, arguments, action); code >= 0)
        return code;

    const Probe now = probe(2000);
    if (now.mismatch)
        return Cli::fail(kCommand, mismatchText(QJsonObject{{QStringLiteral("hostVersion"), now.hostVersion}}));
    if (!now.up) {
        if (isRestart)
            return Cli::fail(kCommand, QStringLiteral("the server host is not running"));
        // Without a host the warning lives only in state.json; edit it under the deploy lock.
        const std::unique_ptr<QLockFile> lock = lockDeploy(slotDir(), 5000);
        if (!lock)
            return Cli::fail(kCommand, QStringLiteral("cannot take the deploy lock of %1").arg(slotDir()));
        if (!clearWarning(slotDir()))
            return Cli::fail(kCommand, QStringLiteral("cannot clear the warning in %1").arg(slotDir()));
        return succeed(action, {{QStringLiteral("status"), notRunningStatus()}});
    }

    HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(
        makeRequest(isRestart ? Command::Restart : Command::ClearWarning), 10000, &error);
    if (!answer)
        return Cli::fail(kCommand, QStringLiteral("%1: %2").arg(action, error));
    if (isMismatch(*answer))
        return Cli::fail(kCommand, mismatchText(*answer));
    if (!answer->value(QStringLiteral("ok")).toBool())
        return Cli::fail(kCommand, answer->value(QStringLiteral("error")).toString(
                                       QStringLiteral("the host refused the request")));
    return succeed(action, {{QStringLiteral("status"),
                             withAutostart(answer->value(QStringLiteral("status")).toObject())}});
}

/*!
 * \internal
 * \brief Implements "host autostart on|off".
 * \param arguments The arguments including the program name.
 */
int runAutostart(const QStringList &arguments)
{
    const QString action = QStringLiteral("autostart");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Registers or removes the per-user logon autostart."));
    parser.addPositionalArgument(QStringLiteral("on|off"), QStringLiteral("Enable or disable the autostart."));
    if (const int code = parseArguments(parser, arguments, action); code >= 0)
        return code;
    const QStringList positional = parser.positionalArguments();
    if (positional.size() != 1
        || (positional.constFirst() != QLatin1String("on") && positional.constFirst() != QLatin1String("off")))
        return Cli::fail(kCommand, QStringLiteral("autostart needs 'on' or 'off'"));
    const bool enable = positional.constFirst() == QLatin1String("on");
    const QString exe = hostExecutablePath();
    if (enable && exe.isEmpty())
        return Cli::fail(kCommand, QStringLiteral("OpcUaServerHost.exe was not found next to the application"));
    QString error;
    if (!setAutostart(enable, exe, &error))
        return Cli::fail(kCommand, error);
    return succeed(action, {{QStringLiteral("autostart"), autostartObject()}});
}

} // namespace

/*!
    \brief Runs the "host" command group.
    \param arguments The program name followed by the action and its options.
*/
int Cli::runHost(const QStringList &arguments)
{
    const QString program = arguments.value(0);
    const QString action = arguments.value(1);
    if (action.isEmpty() || action == QLatin1String("--help") || action == QLatin1String("-h")) {
        const QByteArray text = QByteArrayLiteral(
            "Usage: opcuamanager-cli host <action> [options]\n"
            "\n"
            "Actions:\n"
            "  status                 Show the state of the server host.\n"
            "  deploy <file> [--start] [--timeout <s>]\n"
            "                         Deploy a .uaserver project into the host.\n"
            "  start | stop | restart Control the host.\n"
            "  clear-warning          Clear the recorded deploy warning.\n"
            "  autostart on|off       Register or remove the per-user logon autostart.\n");
        std::fwrite(text.constData(), 1, size_t(text.size()), stdout);
        std::fflush(stdout);
        return action.isEmpty() ? ExitError : ExitOk;
    }
    // Each action's parser sees "<program> <action>" as its program name.
    QStringList rest = arguments.mid(2);
    rest.prepend(program + QLatin1Char(' ') + action);
    if (action == QLatin1String("status"))
        return runStatus(rest);
    if (action == QLatin1String("deploy"))
        return runDeploy(rest);
    if (action == QLatin1String("start"))
        return runStart(rest);
    if (action == QLatin1String("stop"))
        return runStop(rest);
    if (action == QLatin1String("restart") || action == QLatin1String("clear-warning"))
        return runPipeAction(rest, action);
    if (action == QLatin1String("autostart"))
        return runAutostart(rest);
    return fail(kCommand, QStringLiteral("unknown host action '%1'").arg(action));
}
