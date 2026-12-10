#include "clicommands.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QPointer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QSaveFile>
#include <QTextStream>

#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "agent/agenttools.h"
#include "agent/mcpserver.h"
#include "agent/serverprofiles.h"
#include "agent/stdiotransport.h"
#include "core/addressspacesnapshot.h"
#include "core/apppaths.h"
#include "core/snapshotdiff.h"
#include "core/snapshotrequest.h"
#include "serverproject/serverprojectserializer.h"
#include "serverproject/twinproject.h"
#include "cancelregistry.h"
#include "hostcommands.h"
#include "snapshotrunner.h"

using Cli::fail;
using Cli::printResult;

/*!
    \namespace Cli
    \inmodule OpcUaManager
    \brief Subcommands and output contract of the \c opcuamanager-cli executable.

    The executable has three subcommands: \c endpoints lists the endpoints of
    a server, \c snapshot writes an address-space snapshot like
    \e{Save Server Snapshot…} in the application, and \c diff compares two
    snapshot files by namespace URI. None of them writes to a server.

    Every run prints exactly one JSON object on stdout with \c apiVersion,
    \c command and \c outcome (\c Complete, \c Incomplete, \c Cancelled or
    \c Error, plus \c error for the last one). Log and progress lines go to
    stderr and, with \c{--log <file>}, to that file. The exit code follows
    Cli::ExitCode. Passwords are read from stdin only (\c{--password-stdin})
    and never printed or logged.
*/

namespace {

QMutex g_logMutex;               //!< Guards g_logFile.
QFile *g_logFile = nullptr;      //!< Log file of --log; owned until exit.

/*!
 * \internal
 * \brief Writes \a message of \a type to stderr and the log file.
 */
void messageHandler(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    const QString line = qFormatLogMessage(type, context, message) + QLatin1Char('\n');
    const QByteArray bytes = line.toUtf8();
    QMutexLocker locker(&g_logMutex);
    std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stderr);
    std::fflush(stderr);
    if (g_logFile) {
        g_logFile->write(bytes);
        g_logFile->flush();
    }
}

#ifdef Q_OS_WIN
/*!
 * \internal
 * \brief Cancels the running operation on Ctrl+C or Ctrl+Break instead of ending the process.
 *
 * Runs on a thread of its own. Returns FALSE (the default handling ends the
 * process) when no operation runs or a cancel was already requested, so a
 * second Ctrl+C always stops the program.
 */
BOOL WINAPI consoleHandler(DWORD event)
{
    if (event != CTRL_C_EVENT && event != CTRL_BREAK_EVENT)
        return FALSE;
    return CancelRegistry::requestCancel() ? TRUE : FALSE;
}
#endif

/*!
 * \internal
 * \brief Prints \a text unchanged on stdout.
 */
void printOut(const QByteArray &text)
{
    std::fwrite(text.constData(), 1, size_t(text.size()), stdout);
    std::fflush(stdout);
}

/*!
 * \internal
 * \brief Returns the name of \a outcome as printed in the result.
 */
QString outcomeName(RunnerResult::Outcome outcome)
{
    switch (outcome) {
    case RunnerResult::Outcome::Complete: return QStringLiteral("Complete");
    case RunnerResult::Outcome::Incomplete: return QStringLiteral("Incomplete");
    case RunnerResult::Outcome::Cancelled: return QStringLiteral("Cancelled");
    case RunnerResult::Outcome::Error: break;
    }
    return QStringLiteral("Error");
}

/*!
 * \internal
 * \brief Returns the exit code of \a outcome.
 */
int exitCode(RunnerResult::Outcome outcome)
{
    switch (outcome) {
    case RunnerResult::Outcome::Complete: return Cli::ExitOk;
    case RunnerResult::Outcome::Incomplete: return Cli::ExitIncomplete;
    case RunnerResult::Outcome::Cancelled: return Cli::ExitCancelled;
    case RunnerResult::Outcome::Error: break;
    }
    return Cli::ExitError;
}

/*!
 * \internal
 * \brief The options shared by the subcommands that connect to a server.
 */
struct ConnectionOptions
{
    QCommandLineOption endpoint{QStringLiteral("endpoint"),
                                QStringLiteral("Discovery URL of the server, e.g. opc.tcp://host:4840."),
                                QStringLiteral("url")};
    QCommandLineOption security{QStringLiteral("security"),
                                QStringLiteral("Message security: none (default), sign or signandencrypt."),
                                QStringLiteral("mode"), QStringLiteral("none")};
    QCommandLineOption policy{QStringLiteral("policy"),
                              QStringLiteral("Security policy suffix, e.g. Basic256Sha256; default any."),
                              QStringLiteral("policy")};
    QCommandLineOption user{QStringLiteral("user"),
                            QStringLiteral("User name; requires --password-stdin. Default: anonymous."),
                            QStringLiteral("name")};
    QCommandLineOption passwordStdin{QStringLiteral("password-stdin"),
                                     QStringLiteral("Read the password from the first line of stdin.")};
    QCommandLineOption noRewrite{QStringLiteral("no-rewrite-endpoint-url"),
                                 QStringLiteral("Connect to advertised endpoint URLs as they are.")};
    QCommandLineOption connectTimeout{QStringLiteral("connect-timeout"),
                                      QStringLiteral("Seconds allowed for discovery and connection (default 30)."),
                                      QStringLiteral("seconds"), QStringLiteral("30")};
    QCommandLineOption log{QStringLiteral("log"),
                           QStringLiteral("Also write the log lines to this file."),
                           QStringLiteral("file")};

    /*!
     * \internal
     * \brief Adds the options to \a parser.
     */
    void addTo(QCommandLineParser &parser) const
    {
        parser.addOptions({endpoint, security, policy, user, passwordStdin, noRewrite,
                           connectTimeout, log});
    }
};

/*!
 * \internal
 * \brief Opens the log file of --log in \a parser; returns an error text or an empty string.
 */
QString openLog(const QCommandLineParser &parser, const QCommandLineOption &option)
{
    if (!parser.isSet(option))
        return {};
    auto *file = new QFile(parser.value(option));
    if (!file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        const QString error = QStringLiteral("cannot open log file %1: %2")
                                  .arg(file->fileName(), file->errorString());
        delete file;
        return error;
    }
    QMutexLocker locker(&g_logMutex);
    g_logFile = file;
    return {};
}

/*!
 * \internal
 * \brief Fills \a connection from the connection options in \a parser.
 * \return An error text, or an empty string when the options are valid.
 */
QString readConnection(const QCommandLineParser &parser, const ConnectionOptions &options,
                       RunnerConnection &connection)
{
    if (!parser.isSet(options.endpoint))
        return QStringLiteral("--endpoint is required");
    connection.endpointUrl = parser.value(options.endpoint);

    const QString mode = parser.value(options.security).toLower();
    if (mode == QLatin1String("none"))
        connection.securityMode = QStringLiteral("None");
    else if (mode == QLatin1String("sign"))
        connection.securityMode = QStringLiteral("Sign");
    else if (mode == QLatin1String("signandencrypt"))
        connection.securityMode = QStringLiteral("SignAndEncrypt");
    else
        return QStringLiteral("--security must be none, sign or signandencrypt");
    connection.securityPolicy = parser.value(options.policy);
    connection.rewriteEndpointUrl = !parser.isSet(options.noRewrite);

    bool ok = false;
    const double seconds = parser.value(options.connectTimeout).toDouble(&ok);
    if (!ok || seconds <= 0)
        return QStringLiteral("--connect-timeout must be a positive number of seconds");
    connection.connectTimeoutMs = int(seconds * 1000);

    if (parser.isSet(options.user)) {
        if (!parser.isSet(options.passwordStdin))
            return QStringLiteral("--user requires --password-stdin");
        connection.userName = parser.value(options.user);
        if (connection.userName.trimmed().isEmpty())
            return QStringLiteral("--user needs a non-empty user name");
        QTextStream in(stdin);
        connection.password = in.readLine();
        if (connection.password.isEmpty())
            return QStringLiteral("no password on stdin");
    }
    return {};
}

/*!
 * \internal
 * \brief Parses \a arguments with \a parser; prints help or an error result for \a command.
 * \return -1 to continue, otherwise the exit code to return.
 */
int parse(QCommandLineParser &parser, const QStringList &arguments, const QString &command)
{
    const QCommandLineOption help = parser.addHelpOption();
    if (!parser.parse(arguments))
        return fail(command, parser.errorText());
    if (parser.isSet(help)) {
        printOut(parser.helpText().toUtf8());
        return Cli::ExitOk;
    }
    return -1;
}

/*!
 * \internal
 * \brief Runs \a start on a new runner, waits for it and prints its result for \a command.
 */
int runRunner(const QString &command, const std::function<void(SnapshotRunner &)> &start)
{
    SnapshotRunner runner;
    CancelRegistry::setTarget(&runner, [&runner] { runner.cancel(); });
    RunnerResult result;
    QEventLoop loop;
    QObject::connect(&runner, &SnapshotRunner::finished, &loop,
                     [&result, &loop](const RunnerResult &finished) {
                         result = finished;
                         loop.quit();
                     });
    QObject::connect(&runner, &SnapshotRunner::progress, &runner, [](const CloneProgress &p) {
        qInfo().noquote() << QStringLiteral("progress: captured %1, pending %2, reading %3, "
                                            "browse queued %4, in flight %5")
                                 .arg(p.captured)
                                 .arg(p.pending())
                                 .arg(p.reading)
                                 .arg(p.browseQueued)
                                 .arg(p.browsing);
    });
    start(runner);
    loop.exec();
    CancelRegistry::clearTarget();

    QJsonObject members = result.details;
    if (!result.error.isEmpty())
        members.insert(QStringLiteral("error"), result.error);
    if (result.outcome == RunnerResult::Outcome::Error)
        qWarning().noquote() << "error:" << result.error;
    printResult(command, outcomeName(result.outcome), members);
    return exitCode(result.outcome);
}

/*!
 * \internal
 * \brief Runs the \c endpoints subcommand with \a arguments.
 */
int runEndpoints(const QStringList &arguments)
{
    const QString command = QStringLiteral("endpoints");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Lists the endpoints of an OPC UA server."));
    const ConnectionOptions options;
    options.addTo(parser);
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (const QString error = openLog(parser, options.log); !error.isEmpty())
        return fail(command, error);
    RunnerConnection connection;
    if (const QString error = readConnection(parser, options, connection); !error.isEmpty())
        return fail(command, error);
    return runRunner(command, [&connection](SnapshotRunner &runner) {
        runner.listEndpoints(connection);
    });
}

/*!
 * \internal
 * \brief Returns the integer value of \a option in \a parser, or \a fallback when it is not set.
 * \return Whether the value is a non-negative integer.
 */
bool intValue(const QCommandLineParser &parser, const QCommandLineOption &option, int &value)
{
    bool ok = true;
    if (parser.isSet(option))
        value = parser.value(option).toInt(&ok);
    return ok && value >= 0;
}

/*!
 * \internal
 * \brief Checks that \a path can be written as a new output file.
 * \param path Absolute path of the output file.
 * \param force Whether an existing file may be replaced.
 * \return An error text, or an empty string when the file may be written.
 *
 * Runs before connecting, so a snapshot that browses for an hour is not lost
 * to an output path that cannot be written. Writability is probed by opening
 * a QSaveFile, which creates and then discards a temporary file next to the
 * target without touching an existing file.
 */
QString checkOutput(const QString &path, bool force)
{
    const QFileInfo info(path);
    if (!info.absoluteDir().exists())
        return QStringLiteral("output directory does not exist: %1").arg(info.absolutePath());
    if (info.isDir())
        return QStringLiteral("output path is a directory: %1").arg(info.absoluteFilePath());
    if (info.exists() && !force)
        return QStringLiteral("output file exists: %1; pass --force to replace it")
            .arg(info.absoluteFilePath());
    QSaveFile probe(path);
    if (!probe.open(QIODevice::WriteOnly))
        return QStringLiteral("cannot write %1: %2").arg(info.absoluteFilePath(), probe.errorString());
    probe.cancelWriting();
    return {};
}

/*!
 * \internal
 * \brief Runs the \c snapshot subcommand with \a arguments.
 */
int runSnapshot(const QStringList &arguments)
{
    const QString command = QStringLiteral("snapshot");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Writes an address-space snapshot (*.uasnapshot.json) of an OPC UA server."));
    const ConnectionOptions options;
    options.addTo(parser);
    const QCommandLineOption output(QStringLiteral("output"),
                                    QStringLiteral("Snapshot file to write."), QStringLiteral("file"));
    const QCommandLineOption scope(QStringLiteral("scope"),
                                   QStringLiteral("objects (default), root or node."),
                                   QStringLiteral("scope"), QStringLiteral("objects"));
    const QCommandLineOption node(QStringLiteral("node"),
                                  QStringLiteral("Root node of --scope node, e.g. ns=4;s=|var|PLC.App.X."),
                                  QStringLiteral("nodeId"));
    const QCommandLineOption values(QStringLiteral("values"),
                                    QStringLiteral("Read the variable values too."));
    const QCommandLineOption maxNodes(QStringLiteral("max-nodes"),
                                      QStringLiteral("Node limit (default 1000000)."),
                                      QStringLiteral("count"), QStringLiteral("1000000"));
    const QCommandLineOption maxArray(QStringLiteral("max-array-elements"),
                                      QStringLiteral("Elements per array with --strategy fast; "
                                                     "0 (default) captures all."),
                                      QStringLiteral("count"), QStringLiteral("0"));
    const QCommandLineOption force(QStringLiteral("force"),
                                   QStringLiteral("Replace an existing output file."));
    const QCommandLineOption strategy(
        QStringLiteral("strategy"),
        QStringLiteral("strict (default: every node browsed) or fast (clone heuristics)."),
        QStringLiteral("strategy"), QStringLiteral("strict"));
    parser.addOptions({output, scope, node, values, maxNodes, maxArray, force, strategy});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (const QString error = openLog(parser, options.log); !error.isEmpty())
        return fail(command, error);

    if (!parser.isSet(output))
        return fail(command, QStringLiteral("--output is required"));
    const QString outputPath = QFileInfo(parser.value(output)).absoluteFilePath();
    if (const QString error = checkOutput(outputPath, parser.isSet(force)); !error.isEmpty())
        return fail(command, error);

    SnapshotScopeKind kind = SnapshotScopeKind::Objects;
    const QString scopeName = parser.value(scope).toLower();
    if (scopeName == QLatin1String("root"))
        kind = SnapshotScopeKind::Server;
    else if (scopeName == QLatin1String("node"))
        kind = SnapshotScopeKind::Node;
    else if (scopeName != QLatin1String("objects"))
        return fail(command, QStringLiteral("--scope must be objects, root or node"));
    if (kind == SnapshotScopeKind::Node && parser.value(node).isEmpty())
        return fail(command, QStringLiteral("--scope node requires --node"));

    const QString strategyName = parser.value(strategy).toLower();
    if (strategyName != QLatin1String("strict") && strategyName != QLatin1String("fast"))
        return fail(command, QStringLiteral("--strategy must be strict or fast"));
    const bool strict = strategyName == QLatin1String("strict");
    if (strict && parser.isSet(maxArray))
        return fail(command, QStringLiteral("--max-array-elements needs --strategy fast; "
                                            "a strict snapshot captures every element"));

    int nodeLimit = 1000000;
    int arrayLimit = 0;
    if (!intValue(parser, maxNodes, nodeLimit) || nodeLimit == 0)
        return fail(command, QStringLiteral("--max-nodes must be a positive integer"));
    if (!intValue(parser, maxArray, arrayLimit))
        return fail(command, QStringLiteral("--max-array-elements must be a non-negative integer"));

    RunnerConnection connection;
    if (const QString error = readConnection(parser, options, connection); !error.isEmpty())
        return fail(command, error);

    const SnapshotRequest request = makeSnapshotRequest(
        kind, parser.value(node), parser.isSet(values), nodeLimit, arrayLimit,
        strict ? SnapshotStrategy::Strict : SnapshotStrategy::Fast);
    return runRunner(command, [&](SnapshotRunner &runner) {
        runner.takeSnapshot(connection, request, outputPath);
    });
}

/*!
 * \internal
 * \brief Runs the \c diff subcommand with \a arguments.
 */
int runDiff(const QStringList &arguments)
{
    const QString command = QStringLiteral("diff");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Compares two snapshot files by namespace URI and identifier.\n"
                       "Exit code 0: no differences, 1: differences, 2: error."));
    parser.addPositionalArgument(QStringLiteral("left"), QStringLiteral("First snapshot file."));
    parser.addPositionalArgument(QStringLiteral("right"), QStringLiteral("Second snapshot file."));
    const QCommandLineOption output(QStringLiteral("output"),
                                    QStringLiteral("Write the full diff document to this file."),
                                    QStringLiteral("file"));
    const QCommandLineOption limit(QStringLiteral("limit"),
                                   QStringLiteral("Entries per list on stdout (default 50; 0 all)."),
                                   QStringLiteral("count"), QStringLiteral("50"));
    const QCommandLineOption force(QStringLiteral("force"),
                                   QStringLiteral("Replace an existing output file."));
    const QCommandLineOption log(QStringLiteral("log"),
                                 QStringLiteral("Also write the log lines to this file."),
                                 QStringLiteral("file"));
    parser.addOptions({output, limit, force, log});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (const QString error = openLog(parser, log); !error.isEmpty())
        return fail(command, error);

    const QStringList files = parser.positionalArguments();
    if (files.size() != 2)
        return fail(command, QStringLiteral("diff needs exactly two snapshot files"));
    int entryLimit = 50;
    if (!intValue(parser, limit, entryLimit))
        return fail(command, QStringLiteral("--limit must be a non-negative integer"));
    QString outputPath;
    if (parser.isSet(output)) {
        outputPath = QFileInfo(parser.value(output)).absoluteFilePath();
        if (const QString error = checkOutput(outputPath, parser.isSet(force)); !error.isEmpty())
            return fail(command, error);
    }

    const AddressSpaceSnapshot::ReadResult left = AddressSpaceSnapshot::read(files.at(0));
    if (!left.ok)
        return fail(command, QStringLiteral("%1: %2").arg(files.at(0), left.errorString));
    const AddressSpaceSnapshot::ReadResult right = AddressSpaceSnapshot::read(files.at(1));
    if (!right.ok)
        return fail(command, QStringLiteral("%1: %2").arg(files.at(1), right.errorString));

    const SnapshotDiffResult diff = diffSnapshots(left.snapshot, right.snapshot);
    const bool identical = diff.onlyLeft.isEmpty() && diff.onlyRight.isEmpty() && diff.changed.isEmpty();
    QJsonObject members;
    if (outputPath.isEmpty()) {
        members = snapshotDiffToJson(diff, entryLimit);
    } else {
        const QJsonObject document = snapshotDiffToJson(diff, 0);
        QSaveFile file(outputPath);
        if (!file.open(QIODevice::WriteOnly)
            || file.write(QJsonDocument(document).toJson(QJsonDocument::Indented)) < 0
            || !file.commit()) {
            return fail(command, QStringLiteral("cannot write %1: %2").arg(outputPath, file.errorString()));
        }
        members.insert(QStringLiteral("summary"), document.value(QStringLiteral("summary")));
        members.insert(QStringLiteral("output"), outputPath);
    }
    members.remove(QStringLiteral("format"));
    members.remove(QStringLiteral("formatVersion"));
    members.insert(QStringLiteral("identical"), identical);
    members.insert(QStringLiteral("left"), QFileInfo(files.at(0)).absoluteFilePath());
    members.insert(QStringLiteral("right"), QFileInfo(files.at(1)).absoluteFilePath());
    printResult(command, QStringLiteral("Complete"), members);
    return identical ? Cli::ExitOk : Cli::ExitIncomplete;
}

/*!
 * \internal
 * \brief Runs the \c twin subcommand with \a arguments.
 *
 * Writes a twin project (.uaserver) that serves the snapshot through
 * OpcUaServerRuntime and prints what the twin will serve: the structure types
 * served whole or by field only, and the simplifications. Reads files only;
 * no server is contacted.
 */
int runTwin(const QStringList &arguments)
{
    const QString command = QStringLiteral("twin");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Writes a static twin project that serves a snapshot.\n"
                       "Exit code 0: written, 2: error."));
    const QCommandLineOption snapshot(QStringLiteral("snapshot"),
                                      QStringLiteral("Snapshot file (*.uasnapshot.json)."),
                                      QStringLiteral("file"));
    const QCommandLineOption output(QStringLiteral("output"),
                                    QStringLiteral("Twin project file to write (*.uaserver)."),
                                    QStringLiteral("file"));
    const QCommandLineOption port(QStringLiteral("port"),
                                  QStringLiteral("Endpoint port of the twin (default 4840)."),
                                  QStringLiteral("port"), QStringLiteral("4840"));
    const QCommandLineOption force(QStringLiteral("force"),
                                   QStringLiteral("Replace an existing output file."));
    const QCommandLineOption log(QStringLiteral("log"),
                                 QStringLiteral("Also write the log lines to this file."),
                                 QStringLiteral("file"));
    parser.addOptions({snapshot, output, port, force, log});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (const QString error = openLog(parser, log); !error.isEmpty())
        return fail(command, error);
    if (!parser.isSet(snapshot))
        return fail(command, QStringLiteral("--snapshot is required"));
    if (!parser.isSet(output))
        return fail(command, QStringLiteral("--output is required"));
    int portValue = 4840;
    if (!intValue(parser, port, portValue) || portValue < 1 || portValue > 65535)
        return fail(command, QStringLiteral("--port must be between 1 and 65535"));
    const QString outputPath = QFileInfo(parser.value(output)).absoluteFilePath();
    if (const QString error = checkOutput(outputPath, parser.isSet(force)); !error.isEmpty())
        return fail(command, error);

    const QString snapshotPath = QFileInfo(parser.value(snapshot)).absoluteFilePath();
    Twin::TwinModel model;
    QString error;
    if (!Twin::loadModel(snapshotPath, &model, &error))
        return fail(command, QStringLiteral("%1: %2").arg(snapshotPath, error));
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
    const ServerProject::ProjectData project =
        Twin::makeTwinProject(snapshotPath, model, quint16(portValue));
    const ServerProject::Serializer::SaveResult saved =
        ServerProject::Serializer::save(outputPath, project);
    if (!saved.ok)
        return fail(command, QStringLiteral("cannot write %1: %2").arg(outputPath, saved.errorString));

    QJsonObject members = Twin::twinReport(model, layouts);
    members.insert(QStringLiteral("output"), outputPath);
    members.insert(QStringLiteral("snapshot"), snapshotPath);
    printResult(command, QStringLiteral("Complete"), members);
    return Cli::ExitOk;
}

/*!
 * \internal
 * \brief Runs the MCP server over stdio until stdin closes.
 * \param arguments Program name and the options of the command.
 *
 * stdout carries only MCP messages; a startup error goes to stderr with exit
 * code 2. Log lines go to stderr and to the log
 * file (\c --log, by default \c mcp-<date>.log in the log directory). The
 * server profiles come from \c --config or servers.json in the configuration
 * directory; a missing file allows snapshot sources only.
 */
int runMcp(const QStringList &arguments)
{
    const QString command = QStringLiteral("mcp");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Runs the read-only MCP server for AI agents over stdin/stdout.\n"
                       "Live servers come from the server profiles file or a discovery."));
    const QCommandLineOption config(
        QStringLiteral("config"),
        QStringLiteral("Server profiles file (default: servers.json in the configuration directory)."),
        QStringLiteral("file"));
    const QCommandLineOption log(QStringLiteral("log"),
                                 QStringLiteral("Write the log lines to this file "
                                                "(default: mcp-<date>.log in the log directory)."),
                                 QStringLiteral("file"));
    parser.addOptions({config, log});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    // stdout belongs to the MCP client: a startup error goes to stderr only.
    const auto failStartup = [](const QString &error) {
        qWarning().noquote() << "error:" << error;
        return Cli::ExitError;
    };
    if (parser.isSet(log)) {
        if (const QString error = openLog(parser, log); !error.isEmpty())
            return failStartup(error);
    } else {
        AppPaths::instance().initialize();
        const QString path = QDir(AppPaths::instance().logDir())
                                 .filePath(QStringLiteral("mcp-%1.log")
                                               .arg(QDate::currentDate().toString(Qt::ISODate)));
        QDir().mkpath(QFileInfo(path).absolutePath());
        auto *file = new QFile(path);
        if (file->open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QMutexLocker locker(&g_logMutex);
            g_logFile = file;
        } else {
            delete file;
        }
    }

    const QString profilesPath =
        parser.isSet(config) ? parser.value(config) : Agent::defaultProfilesPath();
    Agent::ProfileSet profiles;
    if (QString error; !Agent::loadProfiles(profilesPath, &profiles, &error))
        return failStartup(error);

    Agent::McpServer server;
    Agent::AgentTools tools(profiles);
    tools.registerTools(&server);
    Agent::StdioTransport transport;
    QObject::connect(&transport, &Agent::StdioTransport::lineReceived, &server,
                     &Agent::McpServer::handleLine);
    QObject::connect(&server, &Agent::McpServer::messageReady, &transport,
                     &Agent::StdioTransport::write);
    QObject::connect(&transport, &Agent::StdioTransport::endOfInput, qApp,
                     []() { QCoreApplication::exit(Cli::ExitOk); });
    qInfo().noquote() << "mcp server started; profiles:" << QDir::toNativeSeparators(profilesPath)
                      << "servers:" << profiles.profiles.size();
    transport.start();
    const int code = QCoreApplication::exec();
    qInfo("mcp server stopped");
    return code;
}

/*!
 * \internal
 * \brief The options that choose the source of a one-shot agent command.
 *
 * Exactly one source: a server by its connection options (\c --endpoint),
 * a server profile (\c --server), or a snapshot file (\c --snapshot).
 */
struct SourceOptions
{
    ConnectionOptions connection; //!< Connection options of an ad-hoc server.
    QCommandLineOption server{QStringLiteral("server"),
                              QStringLiteral("Server profile from the profiles file (instead of --endpoint)."),
                              QStringLiteral("name")};
    QCommandLineOption config{QStringLiteral("config"),
                              QStringLiteral("Server profiles file for --server "
                                             "(default: servers.json in the configuration directory)."),
                              QStringLiteral("file")};
    QCommandLineOption snapshot{QStringLiteral("snapshot"),
                                QStringLiteral("Answer from this snapshot file instead of a server."),
                                QStringLiteral("file")};

    /*!
     * \internal
     * \brief Adds the options to \a parser.
     * \param parser The command's parser.
     */
    void addTo(QCommandLineParser &parser) const
    {
        connection.addTo(parser);
        parser.addOptions({server, config, snapshot});
    }
};

/*!
 * \internal
 * \brief One tool call of a one-shot command.
 */
struct ToolCall
{
    QString tool;         //!< Tool name, as in the MCP server.
    QJsonObject arguments; //!< Tool arguments without \c source.
};

/*!
 * \internal
 * \brief Runs \a calls through the agent tools and prints the last result.
 * \param command Name of the subcommand.
 * \param profiles The servers the tools may reach.
 * \param calls Tool calls in order; a failed one ends the command.
 * \param closing Call made at the end whose answer is not printed; none without a tool.
 * \return The exit code: 0 complete, 1 incomplete coverage, 2 error, 3 cancelled.
 */
int runTools(const QString &command, const Agent::ProfileSet &profiles, const QList<ToolCall> &calls,
             const ToolCall &closing = {})
{
    Agent::AgentTools tools(profiles);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    QEventLoop loop;
    bool cancelled = false;
    CancelRegistry::setTarget(&tools, [cancel, &cancelled, &loop]() {
        cancel->store(true);
        cancelled = true;
        loop.quit();
    });
    // A reply can still arrive while the tools are destroyed after a cancel,
    // when these locals are gone: it writes only to shared state.
    struct Answer
    {
        QJsonObject result;
        QString error;
        QString detail;
    };
    const auto last = std::make_shared<Answer>();
    const QPointer<QEventLoop> loopGuard(&loop);
    const auto call = [&](const ToolCall &toolCall) {
        const auto answered = std::make_shared<bool>(false);
        tools.call(toolCall.tool, toolCall.arguments, cancel,
                   [last = -1.0](double done, double total, const QString &message) mutable {
                       if (done == last)
                           return;
                       last = done;
                       qInfo().noquote() << QStringLiteral("progress: %1 of %2 %3").arg(done).arg(total).arg(message);
                   },
                   [answered, last, loopGuard](const QJsonObject &reply, const QString &replyError,
                                               const QString &replyDetail) {
                       *answered = true;
                       *last = {reply, replyError, replyDetail};
                       if (loopGuard)
                           loopGuard->quit();
                   });
        if (!*answered && !cancelled)
            loop.exec();
        return *answered && last->error.isEmpty();
    };
    for (const ToolCall &toolCall : calls) {
        if (!call(toolCall) || cancelled)
            break;
    }
    CancelRegistry::clearTarget();
    const QJsonObject printed = last->result;
    const QString printedError = last->error;
    const QString printedDetail = last->detail;
    if (!closing.tool.isEmpty() && !cancelled) {
        // Close the session cleanly; its answer does not change the result.
        call(closing);
    }

    if (cancelled) {
        printResult(command, QStringLiteral("Cancelled"), {});
        return Cli::ExitCancelled;
    }
    if (!printedError.isEmpty()) {
        qWarning().noquote() << "error:" << printedError << printedDetail;
        printResult(command, QStringLiteral("Error"),
                    {{QStringLiteral("error"), printedError}, {QStringLiteral("detail"), printedDetail}});
        return Cli::ExitError;
    }
    const QJsonValue coverage = printed.value(QStringLiteral("coverage"));
    const bool incomplete =
        (coverage.isObject() && !coverage.toObject().value(QStringLiteral("complete")).toBool(true))
        || !printed.value(QStringLiteral("complete")).toBool(true);
    printResult(command, incomplete ? QStringLiteral("Incomplete") : QStringLiteral("Complete"), printed);
    return incomplete ? Cli::ExitIncomplete : Cli::ExitOk;
}

/*!
 * \internal
 * \brief Runs \a calls through the agent tools on the source chosen in \a parser and prints the last result.
 * \param command Name of the subcommand.
 * \param parser The parsed command line.
 * \param options The source options of the command.
 * \param calls Tool calls in order; the result of the last one is printed.
 * \param writeDirs Directories the command may write to besides the data directory.
 * \return The exit code: 0 complete, 1 incomplete coverage, 2 error, 3 cancelled.
 *
 * The command uses the same tools as the MCP server, so its stdout is the
 * tool's structured result (with \c apiVersion, \c command and \c outcome
 * added). An ad-hoc server from the connection options becomes an in-memory
 * profile; its password, read from stdin, stays in memory and never appears
 * in a result or a log line. A live session is closed before the result is
 * printed. The outcome is Incomplete when the result reports incomplete
 * coverage (find, index) or an incomplete export.
 */
int runAgentCommand(const QString &command, const QCommandLineParser &parser, const SourceOptions &options,
                    const QList<ToolCall> &calls, const QStringList &writeDirs = {})
{
    if (const QString error = openLog(parser, options.connection.log); !error.isEmpty())
        return fail(command, error);
    const int sources = int(parser.isSet(options.snapshot)) + int(parser.isSet(options.server))
                        + int(parser.isSet(options.connection.endpoint));
    if (sources != 1)
        return fail(command, QStringLiteral("choose exactly one source: --endpoint, --server or --snapshot"));
    AppPaths::instance().initialize();

    Agent::ProfileSet profiles;
    QString source;
    ToolCall open;
    const bool live = !parser.isSet(options.snapshot);
    if (parser.isSet(options.snapshot)) {
        source = QStringLiteral("snapshot");
        open = {QStringLiteral("snapshot_open"),
                {{QStringLiteral("path"), QFileInfo(parser.value(options.snapshot)).absoluteFilePath()},
                 {QStringLiteral("name"), source}}};
    } else if (parser.isSet(options.server)) {
        const QString path = parser.isSet(options.config) ? parser.value(options.config)
                                                          : Agent::defaultProfilesPath();
        if (QString error; !Agent::loadProfiles(path, &profiles, &error))
            return fail(command, error);
        source = parser.value(options.server);
        open = {QStringLiteral("connect"), {{QStringLiteral("server"), source}}};
    } else {
        RunnerConnection connection;
        if (const QString error = readConnection(parser, options.connection, connection); !error.isEmpty())
            return fail(command, error);
        Agent::ServerProfile profile;
        profile.name = QStringLiteral("cli");
        profile.endpoint = connection.endpointUrl;
        profile.securityMode = connection.securityMode;
        profile.securityPolicy = connection.securityPolicy;
        profile.rewriteEndpointUrl = connection.rewriteEndpointUrl;
        profile.limits.insert(QStringLiteral("connectTimeoutMs"), connection.connectTimeoutMs);
        if (!connection.userName.isEmpty()) {
            profile.auth = QStringLiteral("username");
            profile.user = connection.userName;
            profile.password = connection.password;
        }
        profiles.profiles.append(profile);
        source = profile.name;
        open = {QStringLiteral("connect"), {{QStringLiteral("server"), source}}};
    }
    profiles.writeDirs += writeDirs;

    QList<ToolCall> all{open};
    for (ToolCall toolCall : calls) {
        toolCall.arguments.insert(QStringLiteral("source"), source);
        all.append(toolCall);
    }
    ToolCall closing;
    if (live)
        closing = {QStringLiteral("disconnect"), {{QStringLiteral("source"), source}}};
    return runTools(command, profiles, all, closing);
}

/*!
 * \internal
 * \brief Runs the \c discover subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 *
 * Without \c --range the local networks of this PC are searched. Found servers
 * are only listed; no session is opened.
 */
int runDiscover(const QStringList &arguments)
{
    const QString command = QStringLiteral("discover");
    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Finds OPC UA servers in the local network or a given range.\n"
                       "Scan only networks whose owner allows it."));
    const QCommandLineOption range(
        QStringLiteral("range"),
        QStringLiteral("IPv4 addresses to search: 192.168.1.0/24, 192.168.1.1-254 or a "
                       "single address (default: the networks of this PC)."),
        QStringLiteral("range"));
    const QCommandLineOption ports(QStringLiteral("ports"),
                                   QStringLiteral("TCP ports, e.g. 4840,48010-48012 (default 4840)."),
                                   QStringLiteral("ports"));
    const QCommandLineOption log(QStringLiteral("log"), QStringLiteral("Also write the log lines to this file."),
                                 QStringLiteral("file"));
    parser.addOptions({range, ports, log});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (const QString error = openLog(parser, log); !error.isEmpty())
        return fail(command, error);
    AppPaths::instance().initialize();
    QJsonObject toolArguments;
    if (parser.isSet(range))
        toolArguments.insert(QStringLiteral("range"), parser.value(range));
    if (parser.isSet(ports))
        toolArguments.insert(QStringLiteral("ports"), parser.value(ports));
    return runTools(command, {}, {{QStringLiteral("discover"), toolArguments}});
}

/*!
 * \internal
 * \brief Runs the \c find subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 */
int runFind(const QStringList &arguments)
{
    const QString command = QStringLiteral("find");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Finds nodes whose name or path matches a glob pattern."));
    const SourceOptions options;
    options.addTo(parser);
    const QCommandLineOption pattern(QStringLiteral("pattern"),
                                     QStringLiteral("Glob on BrowseName or path ('*', '?'); default *."),
                                     QStringLiteral("glob"), QStringLiteral("*"));
    const QCommandLineOption root(QStringLiteral("root"), QStringLiteral("Search below this node or /path."),
                                  QStringLiteral("ref"));
    const QCommandLineOption writable(QStringLiteral("writable"),
                                      QStringLiteral("Only variables the session may write."));
    const QCommandLineOption limit(QStringLiteral("limit"), QStringLiteral("Most matches (default 200)."),
                                   QStringLiteral("n"), QStringLiteral("200"));
    const QCommandLineOption budget(QStringLiteral("budget"),
                                    QStringLiteral("Most nodes browsed on a live server (default 20000)."),
                                    QStringLiteral("n"), QStringLiteral("20000"));
    parser.addOptions({pattern, root, writable, limit, budget});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    int limitValue = 200;
    int budgetValue = 20000;
    if (!intValue(parser, limit, limitValue) || !intValue(parser, budget, budgetValue))
        return fail(command, QStringLiteral("--limit and --budget must be non-negative integers"));
    QJsonObject toolArguments{{QStringLiteral("pattern"), parser.value(pattern)},
                              {QStringLiteral("limit"), limitValue},
                              {QStringLiteral("budget"), budgetValue}};
    if (parser.isSet(root))
        toolArguments.insert(QStringLiteral("root"), parser.value(root));
    if (parser.isSet(writable))
        toolArguments.insert(QStringLiteral("writable"), true);
    return runAgentCommand(command, parser, options, {{QStringLiteral("find"), toolArguments}});
}

/*!
 * \internal
 * \brief Runs the \c describe subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 */
int runDescribe(const QStringList &arguments)
{
    const QString command = QStringLiteral("describe");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Describes one node: attributes, members and properties."));
    const SourceOptions options;
    options.addTo(parser);
    const QCommandLineOption node(QStringLiteral("node"), QStringLiteral("NodeId, nsu= form or /path."),
                                  QStringLiteral("ref"));
    parser.addOption(node);
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (!parser.isSet(node))
        return fail(command, QStringLiteral("--node is required"));
    return runAgentCommand(command, parser, options,
                           {{QStringLiteral("describe_node"), {{QStringLiteral("node"), parser.value(node)}}}});
}

/*!
 * \internal
 * \brief Runs the \c describe-type subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 *
 * \c --node names an instance that is described first, so the session
 * learns the type's layout from it.
 */
int runDescribeType(const QStringList &arguments)
{
    const QString command = QStringLiteral("describe-type");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Describes a DataType: fields, layout and instances."));
    const SourceOptions options;
    options.addTo(parser);
    const QCommandLineOption type(QStringLiteral("type"), QStringLiteral("DataType NodeId or name."),
                                  QStringLiteral("ref"));
    const QCommandLineOption node(QStringLiteral("node"),
                                  QStringLiteral("An instance to learn the type from first."),
                                  QStringLiteral("ref"));
    parser.addOptions({type, node});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (!parser.isSet(type))
        return fail(command, QStringLiteral("--type is required"));
    QList<ToolCall> calls;
    if (parser.isSet(node))
        calls.append({QStringLiteral("describe_node"), {{QStringLiteral("node"), parser.value(node)}}});
    calls.append({QStringLiteral("describe_type"), {{QStringLiteral("type"), parser.value(type)}}});
    return runAgentCommand(command, parser, options, calls);
}

/*!
 * \internal
 * \brief Runs the \c read subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 */
int runRead(const QStringList &arguments)
{
    const QString command = QStringLiteral("read");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Reads current values; structures are decoded."));
    const SourceOptions options;
    options.addTo(parser);
    const QCommandLineOption node(QStringLiteral("node"),
                                  QStringLiteral("NodeId, nsu= form or /path; repeat for several nodes."),
                                  QStringLiteral("ref"));
    const QCommandLineOption raw(QStringLiteral("raw"), QStringLiteral("Do not decode structure values."));
    parser.addOptions({node, raw});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (!parser.isSet(node))
        return fail(command, QStringLiteral("--node is required"));
    return runAgentCommand(command, parser, options,
                           {{QStringLiteral("read"),
                             {{QStringLiteral("nodes"), QJsonArray::fromStringList(parser.values(node))},
                              {QStringLiteral("decode"), !parser.isSet(raw)}}}});
}

/*!
 * \internal
 * \brief Runs the \c export subcommand with \a arguments.
 * \param arguments Program name and the options of the command.
 *
 * Unlike the MCP tool, the output file is the user's own choice: its
 * directory is allowed for this run. An existing file needs \c --force.
 */
int runExport(const QStringList &arguments)
{
    const QString command = QStringLiteral("export");
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Writes a snapshot of a subtree of a live server."));
    const SourceOptions options;
    options.addTo(parser);
    const QCommandLineOption root(QStringLiteral("root"), QStringLiteral("Subtree NodeId or /path; default the root."),
                                  QStringLiteral("ref"));
    const QCommandLineOption output(QStringLiteral("output"), QStringLiteral("Snapshot file to write."),
                                    QStringLiteral("file"));
    const QCommandLineOption values(QStringLiteral("values"), QStringLiteral("Capture variable values."));
    const QCommandLineOption maxNodes(QStringLiteral("max-nodes"),
                                      QStringLiteral("Most nodes captured (default 200000)."), QStringLiteral("n"),
                                      QStringLiteral("200000"));
    const QCommandLineOption force(QStringLiteral("force"), QStringLiteral("Replace an existing output file."));
    parser.addOptions({root, output, values, maxNodes, force});
    if (const int code = parse(parser, arguments, command); code >= 0)
        return code;
    if (!parser.isSet(output))
        return fail(command, QStringLiteral("--output is required"));
    int maxNodesValue = 200000;
    if (!intValue(parser, maxNodes, maxNodesValue))
        return fail(command, QStringLiteral("--max-nodes must be a non-negative integer"));
    const QString path = QFileInfo(parser.value(output)).absoluteFilePath();
    QJsonObject toolArguments{{QStringLiteral("path"), path},
                              {QStringLiteral("values"), parser.isSet(values)},
                              {QStringLiteral("maxNodes"), maxNodesValue},
                              {QStringLiteral("overwrite"), parser.isSet(force)}};
    if (parser.isSet(root))
        toolArguments.insert(QStringLiteral("root"), parser.value(root));
    return runAgentCommand(command, parser, options, {{QStringLiteral("export"), toolArguments}},
                           {QFileInfo(path).absolutePath()});
}

/*!
 * \internal
 * \brief Returns the usage text of the executable.
 */
QByteArray usage()
{
    return QByteArrayLiteral(
        "Usage: opcuamanager-cli <command> [options]\n"
        "\n"
        "Read-only command-line client of OPC UA Manager.\n"
        "\n"
        "Commands:\n"
        "  endpoints  List the endpoints of an OPC UA server.\n"
        "  snapshot   Write an address-space snapshot (*.uasnapshot.json).\n"
        "  diff       Compare two snapshot files by namespace URI.\n"
        "  twin       Write a static twin project that serves a snapshot.\n"
        "  mcp        Run the read-only MCP server for AI agents over stdio.\n"
        "  discover   Find OPC UA servers in the local network or a given range.\n"
        "  find       Find nodes by name or path pattern (server, profile or snapshot).\n"
        "  describe   Describe one node: attributes, members, properties.\n"
        "  describe-type  Describe a DataType: fields, layout, instances.\n"
        "  read       Read current values; structures are decoded.\n"
        "  export     Write a snapshot of a live subtree.\n"
        "  host       Control the server host: status, deploy, start, stop, restart,\n"
        "             clear-warning, autostart on|off.\n"
        "\n"
        "Run 'opcuamanager-cli <command> --help' for the options of a command.\n"
        "stdout carries one JSON result object; log lines go to stderr.\n");
}

} // namespace

/*!
    \brief Prints the result object of \a command with \a outcome and \a members on stdout.
    \param command The command name stored in the result.
    \param outcome The outcome name stored in the result.
    \param members Additional result members.
*/
void Cli::printResult(const QString &command, const QString &outcome, const QJsonObject &members)
{
    QJsonObject result = members;
    result.insert(QStringLiteral("apiVersion"), Cli::kApiVersion);
    result.insert(QStringLiteral("command"), command);
    result.insert(QStringLiteral("outcome"), outcome);
    printOut(QJsonDocument(result).toJson(QJsonDocument::Indented));
}

/*!
    \brief Prints an error result for \a command with \a error and returns ExitError.
    \param command The command name stored in the result.
    \param error The error text, also logged as a warning.
*/
int Cli::fail(const QString &command, const QString &error)
{
    qWarning().noquote() << "error:" << error;
    printResult(command, QStringLiteral("Error"), {{QStringLiteral("error"), error}});
    return Cli::ExitError;
}

/*!
    \brief Installs the message handler that writes log lines to stderr and the log file.

    Also installs the Ctrl+C handler, which cancels the running operation
    instead of ending the process, so a cancelled snapshot writes no file.
*/
void Cli::installMessageHandler()
{
    qInstallMessageHandler(messageHandler);
#ifdef Q_OS_WIN
    SetConsoleCtrlHandler(consoleHandler, TRUE);
#endif
}

/*!
    \brief Runs the command line \a arguments and returns the exit code.
    \param arguments Program name, subcommand and its arguments.
*/
int Cli::run(const QStringList &arguments)
{
    const QString command = arguments.value(1);
    if (command.isEmpty() || command == QLatin1String("--help") || command == QLatin1String("-h")
        || command == QLatin1String("help")) {
        printOut(usage());
        return ExitOk;
    }
    if (command == QLatin1String("--version")) {
        printOut(QStringLiteral("opcuamanager-cli %1\n")
                     .arg(QCoreApplication::applicationVersion())
                     .toUtf8());
        return ExitOk;
    }

    // The subcommand parser sees "opcuamanager-cli <command>" as its program name.
    QStringList subArguments = arguments.mid(2);
    subArguments.prepend(arguments.value(0) + QLatin1Char(' ') + command);
    if (command == QLatin1String("endpoints"))
        return runEndpoints(subArguments);
    if (command == QLatin1String("snapshot"))
        return runSnapshot(subArguments);
    if (command == QLatin1String("diff"))
        return runDiff(subArguments);
    if (command == QLatin1String("twin"))
        return runTwin(subArguments);
    if (command == QLatin1String("mcp"))
        return runMcp(subArguments);
    if (command == QLatin1String("discover"))
        return runDiscover(subArguments);
    if (command == QLatin1String("find"))
        return runFind(subArguments);
    if (command == QLatin1String("describe"))
        return runDescribe(subArguments);
    if (command == QLatin1String("describe-type"))
        return runDescribeType(subArguments);
    if (command == QLatin1String("read"))
        return runRead(subArguments);
    if (command == QLatin1String("export"))
        return runExport(subArguments);
    if (command == QLatin1String("host"))
        return Cli::runHost(subArguments);
    std::fwrite(usage().constData(), 1, size_t(usage().size()), stderr);
    return fail(command, QStringLiteral("unknown command '%1'").arg(command));
}
