// Integration test of the opcuamanager-cli executable against the Server Studio
// runtime: the endpoints, snapshot and diff commands, the stdout/stderr
// contract, exit codes and the argument checks that fail before connecting.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#include <string>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <QOpcUaProvider>

#include "serverhost/hostclient.h"
#include "serverhost/hostpaths.h"
#include "serverhost/hostslot.h"
#include "serverproject/serverprojectdata.h"
#include "serverproject/serverprojectserializer.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif
#ifndef OPCUA_SERVER_HOST_PATH
#define OPCUA_SERVER_HOST_PATH ""
#endif
#ifndef OPCUA_CLI_PATH
#define OPCUA_CLI_PATH ""
#endif

using namespace ServerProject;

namespace {
constexpr quint16 kPort = 48452;
//! The fixture's variable and folder in the namespace-URI form (the runtime assigns the index).
const QString kAnswer = QStringLiteral("nsu=urn:opcuamanager:clifixture;s=Demo.Answer");
const QString kDemo = QStringLiteral("nsu=urn:opcuamanager:clifixture;s=Demo");

/*!
 * \internal
 * \brief Result of one CLI run.
 */
struct CliRun
{
    int exitCode = -1;      //!< Process exit code; -1 when it did not finish.
    QByteArray out;         //!< Everything written to stdout.
    QByteArray err;         //!< Everything written to stderr.
    QJsonObject result;     //!< stdout parsed as one JSON object; empty if it is not one.
};
constexpr quint16 kHostPort = 48461;
constexpr quint16 kHostPortB = 48462;

/*!
 * \internal
 * \brief Builds a one-variable project that serves \a answer on \a port.
 */
ProjectData makeHostProject(const QString &name, quint16 port, int answer)
{
    ProjectData project;
    project.displayName = name;
    project.server.endpoint.port = port;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:hostcli")});
    Node variable;
    variable.kind = NodeKind::Variable;
    variable.nodeId = QStringLiteral("ns=1;s=Answer");
    variable.browseName = QStringLiteral("Answer");
    variable.displayName = QStringLiteral("Answer");
    variable.dataType = QStringLiteral("Int32");
    variable.valueRank = -1;
    variable.initialValue = answer;
    project.nodes.append(variable);
    return project;
}

/*!
 * \internal
 * \brief Isolated locations for the CLI host commands: slot, pipe, PKI and Run key.
 *
 * Every location is private to one instance, so no test can touch the real slot, pipe,
 * server PKI or autostart registration. The destructor stops any host started through
 * the CLI and removes the test Run key.
 */
class HostEnv
{
public:
    /*! Creates unique temporary locations. */
    HostEnv()
    {
        const QString id = QUuid::createUuid().toString(QUuid::Id128).left(16);
        m_pipe = QStringLiteral("opcuamanager-test-clihost-%1").arg(id);
        m_keyName = QStringLiteral("Run-") + id;
        m_slot = m_dir.filePath(QStringLiteral("slot"));
        m_pki = m_dir.filePath(QStringLiteral("pki"));
    }

    /*! Stops the host and removes the test Run key. */
    ~HostEnv()
    {
        stopHost();
        QSettings parent(QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest"),
                         QSettings::NativeFormat);
        parent.remove(m_keyName);
        parent.sync();
        if (parent.childKeys().isEmpty() && parent.childGroups().isEmpty()) {
            QSettings root(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
            root.remove(QStringLiteral("OpcUaManagerTest"));
            root.sync();
        }
    }

    bool valid() const { return m_dir.isValid(); }
    QString slot() const { return m_slot; }
    QString pipe() const { return m_pipe; }
    QString path(const QString &name) const { return m_dir.filePath(name); }

    /*! Returns the registry key the CLI uses for the Run value. */
    QString runKey() const
    {
        return QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest\\") + m_keyName;
    }

    /*! Returns the environment that points every CLI seam at the private locations. */
    QProcessEnvironment environment() const
    {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("OPCUAMANAGER_HOST_DIR"), m_slot);
        env.insert(QStringLiteral("OPCUAMANAGER_HOST_PIPE"), m_pipe);
        env.insert(QStringLiteral("OPCUAMANAGER_AUTOSTART_KEY"), runKey());
        env.insert(QStringLiteral("OPCUAMANAGER_HOST_PATH"), QStringLiteral(OPCUA_SERVER_HOST_PATH));
        env.insert(QStringLiteral("OPCUAMANAGER_RUNTIME_PATH"), QStringLiteral(OPCUA_SERVER_RUNTIME_PATH));
        env.insert(QStringLiteral("OPCUAMANAGER_SERVER_PKI_DIR"), m_pki);
        return env;
    }

    /*! Returns the status object of the host, or an empty object if it is not running. */
    QJsonObject hostStatus() const
    {
        ServerHost::HostClient client(m_pipe);
        QString error;
        const auto answer = client.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("status")}},
                                        1000, &error);
        return answer ? answer->value(QStringLiteral("status")).toObject() : QJsonObject();
    }

    /*! Stops a running host: asks politely, then terminates the processes by id. */
    void stopHost()
    {
        const QJsonObject status = hostStatus();
        if (status.isEmpty())
            return;
        const qint64 hostPid = status.value(QStringLiteral("hostPid")).toInteger();
        const qint64 runtimePid = status.value(QStringLiteral("runtimePid")).toInteger();
        ServerHost::HostClient client(m_pipe);
        QString error;
        client.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("stop")}}, 3000, &error);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 6000 && !hostStatus().isEmpty())
            QTest::qWait(100);
        terminate(hostPid);
        terminate(runtimePid);
    }

private:
    static void terminate(qint64 pid)
    {
#ifdef Q_OS_WIN
        if (pid <= 0)
            return;
        if (HANDLE handle = OpenProcess(PROCESS_TERMINATE, FALSE, DWORD(pid))) {
            TerminateProcess(handle, 1);
            CloseHandle(handle);
        }
#else
        Q_UNUSED(pid)
#endif
    }

    QTemporaryDir m_dir;
    QString m_pipe;
    QString m_keyName;
    QString m_slot;
    QString m_pki;
};

/*!
 * \internal
 * \brief Returns true if a process with \a pid still exists (Windows).
 */
bool processAlive(qint64 pid)
{
#ifdef Q_OS_WIN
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
} // namespace

/*! Verifies the opcuamanager-cli command line against a local OpcUaServerRuntime. */
class CliTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Starts the runtime with a small project and takes one reference snapshot. */
    void initTestCase();

    /*! endpoints prints one JSON result with the runtime's endpoints. */
    void endpointsPrintsJson();

    /*! snapshot writes a readable file; stdout is one JSON object, the log goes to stderr. */
    void snapshotWritesFile();

    /*! diff of a snapshot with itself finds nothing and exits 0. */
    void diffSameFileIsEmpty();

    /*! diff of two different snapshots lists the change and exits 1. */
    void diffReportsDifference();

    /*! An existing output file is not overwritten without --force. */
    void refusesExistingOutput();

    /*! An output file in a missing directory fails before connecting. */
    void failsOnMissingDirectory();

    /*! --user without --password-stdin fails before connecting. */
    void rejectsUserWithoutPasswordStdin();

    /*! --help prints the usage and exits 0 without connecting. */
    void helpDoesNotConnect();

    /*! An unknown command prints only the JSON error result on stdout. */
    void unknownCommandPrintsOnlyJson();

    /*! An existing directory as output fails before connecting, even with --force. */
    void rejectsDirectoryAsOutput();

    /*! An output file that cannot be created fails before connecting. */
    void failsOnUnwritableOutput();

    /*! An empty --user fails instead of connecting anonymously. */
    void rejectsBlankUser();

    /*! --strategy strict with --max-array-elements fails before connecting. */
    void strictRejectsArrayLimit();

    /*! A strict snapshot of the runtime is complete and reports no reasons. */
    void strictSnapshotIsComplete();

    /*! --strategy fast writes a snapshot marked as fast. */
    void fastSnapshotRuns();

    /*! A None + anonymous endpoint is browsed over the direct open62541 session. */
    void snapshotUsesDirectBrowse();

    /*! The password from --password-stdin never appears in the output or the log. */
    void passwordNotInOutputOrLog();

    /*! twin writes a twin project for a snapshot and reports what it will serve. */
    void twinWritesProject();

    /*! twin refuses a snapshot it cannot read. */
    void twinRejectsMissingSnapshot();

    /*! find over a live endpoint prints the matching node and exits 0. */
    void findPrintsMatch();
    /*! read prints the current value. */
    void readPrintsValue();
    /*! describe prints the node with its access levels. */
    void describePrintsAccess();
    /*! find works on a snapshot file without a server. */
    void findOnSnapshotFile();
    /*! export writes a snapshot of the subtree to --output. */
    void exportWritesFile();
    /*! The password of a one-shot command never appears in its output. */
    void oneShotPasswordNotInOutput();
    /*! The endpoints result keeps its members. */
    void existingCommandsUnchanged();
    /*! discover prints the servers of a range and exits 0; nothing is connected to. */
    void discoverFindsFixture();
    /*! discover refuses an invalid range with exit code 2. */
    void discoverInvalidRangeExit2();
    /*! The usage text lists discover. */
    void usageListsDiscover();
    /*! Ctrl+C (sent as Ctrl+Break) while a one-shot live command waits for the server ends it with exit code 3. */
    void ctrlCDuringLiveCommandIsCancelled();

    /*! host status without a host reports notRunning and the autostart object. */
    void hostStatusNotRunning();
    /*! host deploy without a host stages into the slot; host start then runs it. */
    void hostDeployWithoutHostThenStart();
    /*! A deploy that falls back exits with 2, leaves a warning and clear-warning removes it. */
    void hostDeployFallbackExitCode();
    /*! host autostart on and off toggle only the test Run key. */
    void hostAutostartOnOff();
    /*! host stop ends the host process. */
    void hostStop();
    /*! host start returns with its stdout closed: the detached host does not inherit it. */
    void hostStartReleasesStdout();
    /*! While another process holds the slot's host.lock, deploy and clear-warning do not touch the slot. */
    void hostDeployRefusedWhileHostLockHeld();

    /*! Stops the runtime. */
    void cleanupTestCase();

private:
    /*! Runs the CLI with \a arguments, writing \a input to its stdin; \a env replaces the environment when given. */
    static CliRun run(const QStringList &arguments, const QByteArray &input = QByteArray(),
                      const QProcessEnvironment *env = nullptr);

    /*! Runs the CLI "host" group with \a arguments inside the isolated \a host environment. */
    static CliRun runHost(const HostEnv &host, const QStringList &arguments);

    /*! Polls "host status" until hostState equals \a state; true on success. */
    static bool waitForHostState(const HostEnv &host, const QString &state, int timeoutMs = 15000);

    /*! Returns the runtime's discovery URL. */
    static QString endpoint();

    QTemporaryDir m_dir;
    QProcess m_runtime;
    QOpcUaProvider m_provider;
    QString m_reference; //!< Snapshot taken in initTestCase().
};

CliRun CliTest::run(const QStringList &arguments, const QByteArray &input,
                    const QProcessEnvironment *env)
{
    CliRun result;
    QProcess process;
    if (env)
        process.setProcessEnvironment(*env);
    process.start(QStringLiteral(OPCUA_CLI_PATH), arguments);
    if (!process.waitForStarted(5000))
        return result;
    if (!input.isEmpty())
        process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(5000);
        return result;
    }
    result.exitCode = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    result.out = process.readAllStandardOutput();
    result.err = process.readAllStandardError();
    const QJsonDocument document = QJsonDocument::fromJson(result.out);
    if (document.isObject())
        result.result = document.object();
    return result;
}

CliRun CliTest::runHost(const HostEnv &host, const QStringList &arguments)
{
    const QProcessEnvironment env = host.environment();
    return run(QStringList{QStringLiteral("host")} + arguments, QByteArray(), &env);
}

bool CliTest::waitForHostState(const HostEnv &host, const QString &state, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        const CliRun status = runHost(host, {QStringLiteral("status")});
        if (status.result.value(QStringLiteral("status")).toObject()
                .value(QStringLiteral("hostState")).toString() == state)
            return true;
        QTest::qWait(200);
    }
    return false;
}

QString CliTest::endpoint()
{
    return QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
}

void CliTest::initTestCase()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    if (!QFileInfo::exists(QStringLiteral(OPCUA_CLI_PATH)))
        QSKIP("opcuamanager-cli executable is not available.");
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
    QVERIFY(m_dir.isValid());

    ProjectData project;
    project.displayName = QStringLiteral("Fixture");
    project.server.endpoint.port = kPort;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:clifixture")});
    Node folder;
    folder.kind = NodeKind::Folder;
    folder.nodeId = QStringLiteral("ns=1;s=Demo");
    folder.browseName = QStringLiteral("Demo");
    folder.displayName = QStringLiteral("Demo");
    project.nodes.append(folder);
    Node variable;
    variable.kind = NodeKind::Variable;
    variable.nodeId = QStringLiteral("ns=1;s=Demo.Answer");
    variable.parentNodeId = folder.nodeId;
    variable.browseName = QStringLiteral("Answer");
    variable.displayName = QStringLiteral("Answer");
    variable.dataType = QStringLiteral("Int32");
    variable.valueRank = -1;
    variable.initialValue = 42;
    project.nodes.append(variable);
    const QString projectPath = m_dir.filePath(QStringLiteral("fixture.uaserver"));
    const Serializer::SaveResult saved = Serializer::save(projectPath, project);
    QVERIFY2(saved.ok, qPrintable(saved.errorString));

    m_runtime.setProcessChannelMode(QProcess::MergedChannels);
    m_runtime.start(runtimePath,
                    {QStringLiteral("--project"), projectPath, QStringLiteral("--port"),
                     QString::number(kPort), QStringLiteral("--pki"),
                     m_dir.filePath(QStringLiteral("pki"))},
                    QIODevice::ReadWrite | QIODevice::Text);
    QVERIFY2(m_runtime.waitForStarted(5000), "runtime failed to start");
    bool ready = false;
    QElapsedTimer timer;
    timer.start();
    QByteArray output;
    while (timer.elapsed() < 15000 && !ready) {
        if (m_runtime.waitForReadyRead(1000)) {
            output += m_runtime.readAll();
            ready = output.contains("READY endpoint=");
        }
        if (m_runtime.state() == QProcess::NotRunning)
            break;
    }
    QVERIFY2(ready, output.constData());

    m_reference = m_dir.filePath(QStringLiteral("reference.uasnapshot.json"));
    const CliRun snapshot = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                                 endpoint(), QStringLiteral("--values"),
                                 QStringLiteral("--output"), m_reference});
    QVERIFY2(snapshot.exitCode == 0, snapshot.err.right(2000).constData());
}

void CliTest::endpointsPrintsJson()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"), endpoint()});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("apiVersion")).toInt(), 1);
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("endpoints"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QVERIFY(!result.result.value(QStringLiteral("endpoints")).toArray().isEmpty());
}

void CliTest::snapshotWritesFile()
{
    const QString output = m_dir.filePath(QStringLiteral("snapshot.uasnapshot.json"));
    const QString log = m_dir.filePath(QStringLiteral("snapshot.log"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--log"), log});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY2(!result.result.isEmpty(), result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("snapshot"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QCOMPARE(result.result.value(QStringLiteral("output")).toString(), output);
    QVERIFY(result.result.value(QStringLiteral("nodeCount")).toInt() > 0);
    QVERIFY(!result.err.isEmpty());
    QVERIFY(QFileInfo(log).size() > 0);

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("format")).toString(),
             QStringLiteral("opcuamanager.addressspace-snapshot"));
}

void CliTest::diffSameFileIsEmpty()
{
    const CliRun result = run({QStringLiteral("diff"), m_reference, m_reference});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("diff"));
    const QJsonObject summary = result.result.value(QStringLiteral("summary")).toObject();
    QCOMPARE(summary.value(QStringLiteral("changed")).toInt(), 0);
    QCOMPARE(summary.value(QStringLiteral("onlyLeft")).toInt(), 0);
    QVERIFY(summary.value(QStringLiteral("leftNodes")).toInt() > 0);
}

void CliTest::diffReportsDifference()
{
    QFile reference(m_reference);
    QVERIFY(reference.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(reference.readAll()).object();
    QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    qsizetype changed = -1;
    for (qsizetype i = 0; i < nodes.size() && changed < 0; ++i) {
        QJsonObject node = nodes.at(i).toObject();
        if (!node.value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")))
            continue;
        QJsonObject variable = node.value(QStringLiteral("variable")).toObject();
        variable.insert(QStringLiteral("valueRank"), 1);
        node.insert(QStringLiteral("variable"), variable);
        nodes.replace(i, node);
        changed = i;
    }
    QVERIFY(changed >= 0);
    document.insert(QStringLiteral("nodes"), nodes);
    const QString modified = m_dir.filePath(QStringLiteral("modified.uasnapshot.json"));
    QFile out(modified);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(QJsonDocument(document).toJson());
    out.close();

    const QString diffFile = m_dir.filePath(QStringLiteral("diff.json"));
    const CliRun result = run({QStringLiteral("diff"), m_reference, modified,
                               QStringLiteral("--output"), diffFile});
    QCOMPARE(result.exitCode, 1);
    QCOMPARE(result.result.value(QStringLiteral("summary")).toObject()
                 .value(QStringLiteral("changed")).toInt(), 1);
    QVERIFY(!result.result.contains(QStringLiteral("changed")));

    QFile written(diffFile);
    QVERIFY(written.open(QIODevice::ReadOnly));
    const QJsonArray entries = QJsonDocument::fromJson(written.readAll()).object()
                                   .value(QStringLiteral("changed")).toArray();
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().toObject().value(QStringLiteral("fields")).toArray().first()
                 .toObject().value(QStringLiteral("field")).toString(),
             QStringLiteral("variable.valueRank"));
}

void CliTest::refusesExistingOutput()
{
    const QString output = m_dir.filePath(QStringLiteral("existing.uasnapshot.json"));
    QFile file(output);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("keep");
    file.close();

    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QCOMPARE(result.exitCode, 2);
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Error"));
    QVERIFY(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("--force")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("keep"));
}

void CliTest::failsOnMissingDirectory()
{
    const QString output = m_dir.filePath(QStringLiteral("missing/dir/out.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               output});
    QCOMPARE(result.exitCode, 2);
    QVERIFY(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("directory")));
}

void CliTest::rejectsUserWithoutPasswordStdin()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--user"),
                               QStringLiteral("operator")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY(result.result.value(QStringLiteral("error")).toString()
                .contains(QStringLiteral("--password-stdin")));
}

void CliTest::helpDoesNotConnect()
{
    const CliRun result = run({QStringLiteral("--help")});
    QCOMPARE(result.exitCode, 0);
    QVERIFY(result.out.contains("snapshot"));
    QVERIFY(result.out.contains("diff"));
}

void CliTest::unknownCommandPrintsOnlyJson()
{
    const CliRun result = run({QStringLiteral("frobnicate")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(!result.result.isEmpty(), result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Error"));
    QVERIFY(result.err.contains("Usage"));
}

void CliTest::rejectsDirectoryAsOutput()
{
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               m_dir.path(), QStringLiteral("--force")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("is a directory")),
             result.out.constData());
}

void CliTest::failsOnUnwritableOutput()
{
    // '|' is not allowed in Windows file names, so the file cannot be created.
    const QString output = m_dir.filePath(QStringLiteral("bad|name.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               output});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("cannot write")),
             result.out.constData());
}

void CliTest::rejectsBlankUser()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--user"),
                               QStringLiteral(" "), QStringLiteral("--password-stdin")},
                              "secret\n");
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("--user")),
             result.out.constData());
}

void CliTest::strictRejectsArrayLimit()
{
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               m_dir.filePath(QStringLiteral("limited.uasnapshot.json")),
                               QStringLiteral("--strategy"), QStringLiteral("strict"),
                               QStringLiteral("--max-array-elements"), QStringLiteral("10")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("--max-array-elements")),
             result.out.constData());
}

void CliTest::strictSnapshotIsComplete()
{
    const QString output = m_dir.filePath(QStringLiteral("strict.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QVERIFY(result.result.value(QStringLiteral("complete")).toBool());
    QVERIFY(result.result.value(QStringLiteral("reasons")).toArray().isEmpty());
    QVERIFY(result.result.value(QStringLiteral("serverFindings")).isObject());

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("strategy")),
             QJsonValue(QStringLiteral("strict")));
}

void CliTest::snapshotUsesDirectBrowse()
{
    const QString output = m_dir.filePath(QStringLiteral("direct.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QVERIFY(result.result.value(QStringLiteral("complete")).toBool());

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("limits")).toObject()
                 .value(QStringLiteral("browseProvider")).toString(),
             QStringLiteral("open62541"));
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    const int serviceRequests = completion.value(QStringLiteral("browseServiceRequests")).toInt();
    QVERIFY(serviceRequests > 0);
    QVERIFY2(serviceRequests < completion.value(QStringLiteral("nodeCount")).toInt(),
             qPrintable(QString::number(serviceRequests)));
}

void CliTest::passwordNotInOutputOrLog()
{
    const QByteArray password("Pw-9f3c1e-never-shown");
    const QString output = m_dir.filePath(QStringLiteral("user.uasnapshot.json"));
    const QString log = m_dir.filePath(QStringLiteral("user.log"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--log"), log,
                               QStringLiteral("--user"), QStringLiteral("operator"),
                               QStringLiteral("--password-stdin")},
                              password + "\n");
    QVERIFY(!result.out.contains(password));
    QVERIFY(!result.err.contains(password));
    QFile logFile(log);
    if (logFile.open(QIODevice::ReadOnly))
        QVERIFY(!logFile.readAll().contains(password));
    QFile snapshot(output);
    if (snapshot.open(QIODevice::ReadOnly))
        QVERIFY(!snapshot.readAll().contains(password));
}

void CliTest::twinWritesProject()
{
    const QString project = m_dir.filePath(QStringLiteral("twin.uaserver"));
    const CliRun result = run({QStringLiteral("twin"), QStringLiteral("--snapshot"), m_reference,
                               QStringLiteral("--output"), project, QStringLiteral("--port"),
                               QStringLiteral("48470")});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("twin"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QVERIFY(result.result.value(QStringLiteral("nodes")).toInt() > 0);
    QVERIFY(result.result.value(QStringLiteral("simplifications")).isArray());

    const Serializer::LoadResult loaded = Serializer::load(project);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));
    QVERIFY(loaded.data.isTwin());
    QCOMPARE(QFileInfo(loaded.data.twin.snapshotPath).canonicalFilePath(),
             QFileInfo(m_reference).canonicalFilePath());
    QCOMPARE(loaded.data.server.endpoint.port, quint16(48470));
}

void CliTest::twinRejectsMissingSnapshot()
{
    const CliRun result = run({QStringLiteral("twin"), QStringLiteral("--snapshot"),
                               m_dir.filePath(QStringLiteral("missing.uasnapshot.json")),
                               QStringLiteral("--output"),
                               m_dir.filePath(QStringLiteral("missing.uaserver"))});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("missing.uasnapshot.json")),
             result.out.constData());
}

void CliTest::findPrintsMatch()
{
    const CliRun result = run({QStringLiteral("find"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--pattern"), QStringLiteral("Answer")});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("apiVersion")).toInt(), 1);
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("find"));
    const QJsonArray matches = result.result.value(QStringLiteral("matches")).toArray();
    QCOMPARE(matches.size(), 1);
    QVERIFY(matches.first().toObject().value(QStringLiteral("nodeId")).toString().endsWith(
        QLatin1String(";s=Demo.Answer")));
}

void CliTest::readPrintsValue()
{
    const CliRun result = run({QStringLiteral("read"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    const QJsonObject entry = result.result.value(QStringLiteral("values")).toArray().first().toObject();
    QCOMPARE(entry.value(QStringLiteral("value")).toObject().value(QStringLiteral("data")).toInt(), 42);
    QCOMPARE(entry.value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
}

void CliTest::describePrintsAccess()
{
    const CliRun result = run({QStringLiteral("describe"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY(result.result.value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")));
    QVERIFY2(result.result.value(QStringLiteral("access")).toObject()
                 .value(QStringLiteral("words")).toArray().contains(QStringLiteral("read")),
             result.out.constData());
}

void CliTest::findOnSnapshotFile()
{
    const CliRun result = run({QStringLiteral("find"), QStringLiteral("--snapshot"), m_reference,
                               QStringLiteral("--pattern"), QStringLiteral("Answer")});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY2(result.result.value(QStringLiteral("matches")).toArray().first().toObject()
                 .value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")),
             result.out.constData());
}

void CliTest::exportWritesFile()
{
    const QString output = m_dir.filePath(QStringLiteral("export.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("export"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--root"), kDemo,
                               QStringLiteral("--output"), output, QStringLiteral("--values")});
    QVERIFY2(result.exitCode == 0, (result.out + result.err.right(2000)).constData());
    QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(result.result.value(QStringLiteral("path")).toString())),
             QDir::cleanPath(output));
    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll().contains("Demo.Answer"));
}

void CliTest::oneShotPasswordNotInOutput()
{
    const QByteArray password("Pw-6b1d0a-never-shown");
    const CliRun result = run({QStringLiteral("read"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer,
                               QStringLiteral("--user"), QStringLiteral("operator"),
                               QStringLiteral("--password-stdin")},
                              password + "\n");
    QVERIFY(result.exitCode >= 0);
    QVERIFY(!result.out.isEmpty());
    QVERIFY(!result.out.contains(password));
    QVERIFY(!result.err.contains(password));
}

void CliTest::ctrlCDuringLiveCommandIsCancelled()
{
#ifndef Q_OS_WIN
    QSKIP("The console control event is Windows-specific.");
#else
    // A TCP server that accepts and never answers keeps the connect pending.
    QTcpServer silent;
    QVERIFY(silent.listen(QHostAddress::LocalHost));
    QList<QTcpSocket *> accepted;
    connect(&silent, &QTcpServer::newConnection, this, [&silent, &accepted] {
        while (QTcpSocket *socket = silent.nextPendingConnection())
            accepted.append(socket);
    });

    QProcess process;
    // An invisible console and a process group of its own, so the event reaches only the CLI.
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *arguments) {
        arguments->flags |= CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW;
    });
    process.start(QStringLiteral(OPCUA_CLI_PATH),
                  {QStringLiteral("find"), QStringLiteral("--endpoint"),
                   QStringLiteral("opc.tcp://127.0.0.1:%1").arg(silent.serverPort()), QStringLiteral("--pattern"),
                   QStringLiteral("*"), QStringLiteral("--connect-timeout"), QStringLiteral("60")});
    QVERIFY(process.waitForStarted(5000));
    process.closeWriteChannel();
    QTRY_VERIFY_WITH_TIMEOUT(!accepted.isEmpty(), 20000);
    QTest::qWait(500);

    // Ctrl+Break is handled like Ctrl+C. It is sent on the CLI's console to the
    // CLI's process group only; this process then returns to its own console.
    const DWORD pid = DWORD(process.processId());
    FreeConsole();
    const bool attached = AttachConsole(pid);
    const bool sent = attached && GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid);
    FreeConsole();
    AttachConsole(ATTACH_PARENT_PROCESS);
    QVERIFY(attached);
    QVERIFY(sent);

    QVERIFY(process.waitForFinished(30000));
    const QByteArray out = process.readAllStandardOutput();
    const QByteArray err = process.readAllStandardError();
    QVERIFY2(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 3,
             qPrintable(QStringLiteral("exit %1 status %2\n%3\n%4")
                            .arg(process.exitCode())
                            .arg(int(process.exitStatus()))
                            .arg(QString::fromUtf8(out), QString::fromUtf8(err.right(2000)))));
    QCOMPARE(QJsonDocument::fromJson(out).object().value(QStringLiteral("outcome")).toString(),
             QStringLiteral("Cancelled"));
    qDeleteAll(accepted);
#endif
}

void CliTest::existingCommandsUnchanged()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"), endpoint()});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QStringList keys = result.result.keys();
    keys.sort();
    QCOMPARE(keys, (QStringList{QStringLiteral("apiVersion"), QStringLiteral("command"),
                                QStringLiteral("endpoints"), QStringLiteral("outcome")}));
}

void CliTest::discoverFindsFixture()
{
    const CliRun found = run({QStringLiteral("discover"), QStringLiteral("--range"), QStringLiteral("127.0.0.1"),
                              QStringLiteral("--ports"), QString::number(kPort)});
    QVERIFY2(found.exitCode == 0, found.err.right(2000).constData());
    QCOMPARE(found.result.value(QStringLiteral("command")).toString(), QStringLiteral("discover"));
    QCOMPARE(found.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    const QJsonArray servers = found.result.value(QStringLiteral("servers")).toArray();
    QCOMPARE(servers.size(), 1);
    QCOMPARE(servers.first().toObject().value(QStringLiteral("endpoint")).toString(), endpoint());
}

void CliTest::discoverInvalidRangeExit2()
{
    const CliRun refused = run({QStringLiteral("discover"), QStringLiteral("--range"), QStringLiteral("999.1.1.1")});
    QCOMPARE(refused.exitCode, 2);
    QCOMPARE(refused.result.value(QStringLiteral("error")).toString(), QStringLiteral("invalid arguments"));
}

void CliTest::usageListsDiscover()
{
    const CliRun help = run({QStringLiteral("--help")});
    QCOMPARE(help.exitCode, 0);
    QVERIFY(help.out.contains("  discover   "));
}

void CliTest::fastSnapshotRuns()
{
    const QString output = m_dir.filePath(QStringLiteral("fast.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--strategy"),
                               QStringLiteral("fast")});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("strategy")),
             QJsonValue(QStringLiteral("fast")));
}

void CliTest::hostStatusNotRunning()
{
    HostEnv host;
    QVERIFY(host.valid());
    const CliRun result = runHost(host, {QStringLiteral("status")});
    QCOMPARE(result.exitCode, 0);
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("host"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Ok"));
    const QJsonObject status = result.result.value(QStringLiteral("status")).toObject();
    QCOMPARE(status.value(QStringLiteral("hostState")).toString(), QStringLiteral("notRunning"));
    const QJsonObject autostart = status.value(QStringLiteral("autostart")).toObject();
    QVERIFY(autostart.contains(QStringLiteral("enabled")));
    QVERIFY(!autostart.value(QStringLiteral("enabled")).toBool());
}

void CliTest::hostDeployWithoutHostThenStart()
{
    HostEnv host;
    QVERIFY(host.valid());
    const QString file = host.path(QStringLiteral("a.uaserver"));
    QVERIFY(Serializer::save(file, makeHostProject(QStringLiteral("HostA"), kHostPort, 1)).ok);

    const CliRun deploy = runHost(host, {QStringLiteral("deploy"), file});
    QVERIFY2(deploy.exitCode == 0, deploy.err.right(2000).constData());
    QVERIFY(QFileInfo::exists(ServerHost::currentProjectFile(host.slot())));
    QVERIFY(host.hostStatus().isEmpty());

    const CliRun start = runHost(host, {QStringLiteral("start")});
    QVERIFY2(start.exitCode == 0, start.err.right(2000).constData());
    QVERIFY(waitForHostState(host, QStringLiteral("Running")));
    const QJsonObject status = runHost(host, {QStringLiteral("status")}).result
                                   .value(QStringLiteral("status")).toObject();
    QCOMPARE(status.value(QStringLiteral("project")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("HostA"));
    QVERIFY(status.contains(QStringLiteral("autostart")));

    // Starting again is a no-op that still succeeds.
    QCOMPARE(runHost(host, {QStringLiteral("start")}).exitCode, 0);
}

void CliTest::hostDeployFallbackExitCode()
{
    HostEnv host;
    QVERIFY(host.valid());
    const QString fileA = host.path(QStringLiteral("a.uaserver"));
    const QString fileB = host.path(QStringLiteral("b.uaserver"));
    QVERIFY(Serializer::save(fileA, makeHostProject(QStringLiteral("HostA"), kHostPort, 1)).ok);
    QVERIFY(Serializer::save(fileB, makeHostProject(QStringLiteral("HostB"), kHostPortB, 2)).ok);

    // A second runtime holds the port of B (a QTcpServer is not a reliable block on Windows).
    QProcess holder;
    holder.setProcessChannelMode(QProcess::MergedChannels);
    holder.start(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH),
                 {QStringLiteral("--project"), fileB, QStringLiteral("--port"),
                  QString::number(kHostPortB), QStringLiteral("--pki"), host.path(QStringLiteral("holderpki"))},
                 QIODevice::ReadWrite | QIODevice::Text);
    QVERIFY(holder.waitForStarted(5000));
    auto stopHolder = qScopeGuard([&holder]() {
        holder.kill();
        holder.waitForFinished(3000);
    });
    QByteArray holderOutput;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 15000 && !holderOutput.contains("READY endpoint=")) {
        if (holder.waitForReadyRead(500))
            holderOutput += holder.readAll();
        if (holder.state() == QProcess::NotRunning)
            break;
    }
    QVERIFY2(holderOutput.contains("READY endpoint="), holderOutput.constData());

    const CliRun first = runHost(host, {QStringLiteral("deploy"), fileA, QStringLiteral("--start")});
    QVERIFY2(first.exitCode == 0, first.err.right(2000).constData());
    QVERIFY(waitForHostState(host, QStringLiteral("Running")));

    const CliRun second = runHost(host, {QStringLiteral("deploy"), fileB, QStringLiteral("--timeout"),
                                         QStringLiteral("60")});
    QCOMPARE(second.exitCode, 2);
    QCOMPARE(second.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Error"));
    QVERIFY(second.result.value(QStringLiteral("fellBack")).toBool());
    QVERIFY(!second.result.value(QStringLiteral("error")).toString().isEmpty());

    const QJsonObject status = runHost(host, {QStringLiteral("status")}).result
                                   .value(QStringLiteral("status")).toObject();
    QVERIFY(status.value(QStringLiteral("warning")).isObject());
    QCOMPARE(status.value(QStringLiteral("project")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("HostA"));

    QCOMPARE(runHost(host, {QStringLiteral("clear-warning")}).exitCode, 0);
    const QJsonObject cleared = runHost(host, {QStringLiteral("status")}).result
                                    .value(QStringLiteral("status")).toObject();
    QVERIFY(!cleared.value(QStringLiteral("warning")).isObject());
}

void CliTest::hostAutostartOnOff()
{
    HostEnv host;
    QVERIFY(host.valid());
    const CliRun on = runHost(host, {QStringLiteral("autostart"), QStringLiteral("on")});
    QVERIFY2(on.exitCode == 0, on.err.right(2000).constData());
    QVERIFY(on.result.value(QStringLiteral("autostart")).toObject().value(QStringLiteral("enabled")).toBool());
    QVERIFY(on.result.value(QStringLiteral("autostart")).toObject().value(QStringLiteral("matches")).toBool());

    const QJsonObject status = runHost(host, {QStringLiteral("status")}).result
                                   .value(QStringLiteral("status")).toObject();
    QVERIFY(status.value(QStringLiteral("autostart")).toObject().value(QStringLiteral("enabled")).toBool());

    const CliRun off = runHost(host, {QStringLiteral("autostart"), QStringLiteral("off")});
    QVERIFY2(off.exitCode == 0, off.err.right(2000).constData());
    QVERIFY(!off.result.value(QStringLiteral("autostart")).toObject().value(QStringLiteral("enabled")).toBool());

    QCOMPARE(runHost(host, {QStringLiteral("autostart"), QStringLiteral("maybe")}).exitCode, 2);
}

void CliTest::hostStop()
{
    HostEnv host;
    QVERIFY(host.valid());
    QCOMPARE(runHost(host, {QStringLiteral("start")}).exitCode, 0);
    const qint64 hostPid = host.hostStatus().value(QStringLiteral("hostPid")).toInteger();
    QVERIFY(hostPid > 0);

    const CliRun stop = runHost(host, {QStringLiteral("stop")});
    QCOMPARE(stop.exitCode, 0);
    QVERIFY(host.hostStatus().isEmpty());
    QVERIFY(!processAlive(hostPid));

    // Stopping a host that is not running is a success.
    const CliRun again = runHost(host, {QStringLiteral("stop")});
    QCOMPARE(again.exitCode, 0);
    QCOMPARE(again.result.value(QStringLiteral("status")).toObject().value(QStringLiteral("hostState")).toString(),
             QStringLiteral("notRunning"));
}

void CliTest::hostStartReleasesStdout()
{
#ifndef Q_OS_WIN
    QSKIP("Handle inheritance is checked on Windows only.");
#else
    HostEnv host;
    QVERIFY(host.valid());

    // The CLI gets the write end of an anonymous pipe as stdout and stderr, exactly like
    // out=$(opcuamanager-cli host start) in a shell. Reading must reach EOF once the CLI has
    // exited; a host that inherited the write end would keep the pipe open.
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readEnd = nullptr;
    HANDLE writeEnd = nullptr;
    QVERIFY(CreatePipe(&readEnd, &writeEnd, &inheritable, 0));
    const auto closeRead = qScopeGuard([readEnd] { CloseHandle(readEnd); });
    QVERIFY(SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0));
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
                             OPEN_EXISTING, 0, nullptr);
    QVERIFY(nul != INVALID_HANDLE_VALUE);

    QString environment;
    for (const QString &entry : host.environment().toStringList())
        environment += entry + QChar(0);
    environment += QChar(0);
    std::wstring commandLine =
        QStringLiteral("\"%1\" host start")
            .arg(QDir::toNativeSeparators(QStringLiteral(OPCUA_CLI_PATH)))
            .toStdWString();

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nul;
    startup.hStdOutput = writeEnd;
    startup.hStdError = writeEnd;
    PROCESS_INFORMATION info{};
    const BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE,
                                        CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                                        const_cast<QChar *>(environment.constData()), nullptr,
                                        &startup, &info);
    CloseHandle(writeEnd);
    CloseHandle(nul);
    QVERIFY(created);
    const auto closeProcess = qScopeGuard([&info] {
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
    });

    QByteArray output;
    bool eof = false;
    bool exited = false;
    QElapsedTimer sinceExit;
    QElapsedTimer total;
    total.start();
    while (!eof && total.elapsed() < 60000 && !(exited && sinceExit.elapsed() > 10000)) {
        DWORD available = 0;
        if (!PeekNamedPipe(readEnd, nullptr, 0, nullptr, &available, nullptr)) {
            eof = GetLastError() == ERROR_BROKEN_PIPE;
            break;
        }
        if (available > 0) {
            char buffer[4096];
            DWORD read = 0;
            if (ReadFile(readEnd, buffer, qMin<DWORD>(available, sizeof(buffer)), &read, nullptr))
                output.append(buffer, int(read));
            continue;
        }
        if (!exited && WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0) {
            exited = true;
            sinceExit.start();
        }
        QTest::qWait(50);
    }
    QVERIFY2(exited || WaitForSingleObject(info.hProcess, 0) == WAIT_OBJECT_0, output.constData());
    DWORD exitCode = 1;
    GetExitCodeProcess(info.hProcess, &exitCode);
    QVERIFY2(exitCode == 0, output.constData());
    QVERIFY2(eof, "stdout of 'host start' stays open after the CLI exited: the host inherited it");
    QVERIFY(!host.hostStatus().isEmpty());
#endif
}

void CliTest::hostDeployRefusedWhileHostLockHeld()
{
    HostEnv host;
    QVERIFY(host.valid());
    const QString file = host.path(QStringLiteral("a.uaserver"));
    QVERIFY(Serializer::save(file, makeHostProject(QStringLiteral("HostA"), kHostPort, 1)).ok);

    // A host owns the slot (it holds host.lock) but does not answer on the pipe.
    QVERIFY(QDir().mkpath(host.slot()));
    QLockFile owner(QDir(host.slot()).filePath(QStringLiteral("host.lock")));
    QVERIFY(owner.tryLock(0));

    const CliRun deploy = runHost(host, {QStringLiteral("deploy"), file});
    QCOMPARE(deploy.exitCode, 2);
    QVERIFY2(deploy.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("busy")),
             deploy.out.constData());
    QVERIFY(!QFileInfo::exists(ServerHost::currentProjectFile(host.slot())));

    const CliRun clear = runHost(host, {QStringLiteral("clear-warning")});
    QCOMPARE(clear.exitCode, 2);
    QVERIFY2(clear.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("busy")),
             clear.out.constData());

    // Once the owner is gone the offline deploy works again.
    owner.unlock();
    QCOMPARE(runHost(host, {QStringLiteral("deploy"), file}).exitCode, 0);
    QVERIFY(QFileInfo::exists(ServerHost::currentProjectFile(host.slot())));
}

void CliTest::cleanupTestCase()
{
    if (m_runtime.state() != QProcess::NotRunning) {
        m_runtime.kill();
        m_runtime.waitForFinished(5000);
    }
}

QTEST_GUILESS_MAIN(CliTest)

#include "tst_cli.moc"
