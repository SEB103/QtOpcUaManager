// Integration test for the headless snapshot runner against the Server Studio
// runtime: endpoint listing, an Objects snapshot, endpoint selection by security
// mode, an unreachable endpoint and cancellation.

#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <QOpcUaProvider>

#include "core/addressspacesnapshot.h"
#include "core/snapshotrequest.h"
#include "serverproject/serverprojectdata.h"
#include "serverproject/serverprojectserializer.h"
#include "snapshotrunner.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

using namespace ServerProject;

namespace {
constexpr quint16 kPort = 48451;
} // namespace

/*! Verifies SnapshotRunner against a local OpcUaServerRuntime. */
class SnapshotRunnerTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Starts the runtime with a small project. */
    void initTestCase();

    /*! listEndpoints() reports the runtime's endpoint without security. */
    void listsEndpoints();

    /*! takeSnapshot() writes a complete snapshot that contains the project's variable. */
    void takesObjectsSnapshot();

    /*! A security mode the server does not offer fails and names the offered endpoints. */
    void rejectsMissingSecurityMode();

    /*! An endpoint nobody listens on fails within the connect timeout. */
    void failsOnUnreachableEndpoint();

    /*! Cancelling during the browse ends as Cancelled and writes no file. */
    void cancelWritesNoFile();

    /*! Stops the runtime. */
    void cleanupTestCase();

private:
    /*! Returns a connection to the runtime without security. */
    static RunnerConnection runtimeConnection();

    /*! Waits for \a spy to record finished() and returns its result. */
    static RunnerResult waitForResult(QSignalSpy &spy, int timeoutMs = 60000);

    QTemporaryDir m_dir;
    QProcess m_process;
    QOpcUaProvider m_provider;
};

void SnapshotRunnerTest::initTestCase()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
    QVERIFY(m_dir.isValid());

    ProjectData project;
    project.displayName = QStringLiteral("Fixture");
    project.server.endpoint.port = kPort;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:runnerfixture")});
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

    m_process.setProcessChannelMode(QProcess::MergedChannels);
    m_process.start(runtimePath,
                    {QStringLiteral("--project"), projectPath, QStringLiteral("--port"),
                     QString::number(kPort), QStringLiteral("--pki"),
                     m_dir.filePath(QStringLiteral("pki"))},
                    QIODevice::ReadWrite | QIODevice::Text);
    QVERIFY2(m_process.waitForStarted(5000), "runtime failed to start");
    bool ready = false;
    QElapsedTimer timer;
    timer.start();
    QByteArray output;
    while (timer.elapsed() < 15000 && !ready) {
        if (m_process.waitForReadyRead(1000)) {
            output += m_process.readAll();
            ready = output.contains("READY endpoint=");
        }
        if (m_process.state() == QProcess::NotRunning)
            break;
    }
    QVERIFY2(ready, output.constData());
}

RunnerConnection SnapshotRunnerTest::runtimeConnection()
{
    RunnerConnection connection;
    connection.endpointUrl = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
    connection.connectTimeoutMs = 15000;
    return connection;
}

RunnerResult SnapshotRunnerTest::waitForResult(QSignalSpy &spy, int timeoutMs)
{
    if (spy.isEmpty() && !spy.wait(timeoutMs))
        return {};
    return spy.first().first().value<RunnerResult>();
}

void SnapshotRunnerTest::listsEndpoints()
{
    SnapshotRunner runner;
    QSignalSpy finished(&runner, &SnapshotRunner::finished);
    runner.listEndpoints(runtimeConnection());
    const RunnerResult result = waitForResult(finished);
    QVERIFY2(result.outcome == RunnerResult::Outcome::Complete, qPrintable(result.error));
    const QJsonArray endpoints = result.details.value(QStringLiteral("endpoints")).toArray();
    QVERIFY(!endpoints.isEmpty());
    bool hasNone = false;
    for (const QJsonValue &endpoint : endpoints)
        hasNone |= endpoint.toObject().value(QStringLiteral("securityMode")).toString()
                   == QStringLiteral("None");
    QVERIFY(hasNone);
}

void SnapshotRunnerTest::takesObjectsSnapshot()
{
    const QString output = m_dir.filePath(QStringLiteral("objects.uasnapshot.json"));
    SnapshotRunner runner;
    QSignalSpy finished(&runner, &SnapshotRunner::finished);
    runner.takeSnapshot(runtimeConnection(),
                        makeSnapshotRequest(SnapshotScopeKind::Objects, QString(), true, 0, 0, SnapshotStrategy::Strict),
                        output);
    const RunnerResult result = waitForResult(finished);
    QVERIFY2(result.outcome == RunnerResult::Outcome::Complete, qPrintable(result.error));
    QCOMPARE(result.details.value(QStringLiteral("output")).toString(), output);
    QVERIFY(result.details.value(QStringLiteral("nodeCount")).toInt() > 0);

    const AddressSpaceSnapshot::ReadResult read = AddressSpaceSnapshot::read(output);
    QVERIFY2(read.ok, qPrintable(read.errorString));
    QCOMPARE(read.snapshot.header.value(QStringLiteral("generator")).toObject()
                 .value(QStringLiteral("application")).toString(),
             QStringLiteral("opcuamanager-cli"));
    const qsizetype ns = read.snapshot.namespaceUris.indexOf(
        QStringLiteral("urn:opcuamanager:runnerfixture"));
    QVERIFY(ns > 0);
    const QString answerId = QStringLiteral("ns=%1;s=Demo.Answer").arg(ns);
    bool found = false;
    for (const QJsonObject &node : read.snapshot.nodes)
        found |= node.value(QStringLiteral("nodeId")).toString() == answerId;
    QVERIFY2(found, qPrintable(answerId));
}

void SnapshotRunnerTest::rejectsMissingSecurityMode()
{
    RunnerConnection connection = runtimeConnection();
    connection.securityMode = QStringLiteral("SignAndEncrypt");
    SnapshotRunner runner;
    QSignalSpy finished(&runner, &SnapshotRunner::finished);
    runner.takeSnapshot(connection,
                        makeSnapshotRequest(SnapshotScopeKind::Objects, QString(), false, 0, 0, SnapshotStrategy::Strict),
                        m_dir.filePath(QStringLiteral("never.uasnapshot.json")));
    const RunnerResult result = waitForResult(finished);
    QVERIFY(result.outcome == RunnerResult::Outcome::Error);
    QVERIFY2(result.error.contains(QStringLiteral("offered")), qPrintable(result.error));
    QVERIFY(!QFileInfo::exists(m_dir.filePath(QStringLiteral("never.uasnapshot.json"))));
}

void SnapshotRunnerTest::failsOnUnreachableEndpoint()
{
    RunnerConnection connection;
    connection.endpointUrl = QStringLiteral("opc.tcp://127.0.0.1:1");
    connection.connectTimeoutMs = 3000;
    SnapshotRunner runner;
    QSignalSpy finished(&runner, &SnapshotRunner::finished);
    QElapsedTimer timer;
    timer.start();
    runner.listEndpoints(connection);
    const RunnerResult result = waitForResult(finished, 15000);
    QVERIFY(timer.elapsed() < 10000);
    QVERIFY(result.outcome == RunnerResult::Outcome::Error);
    QVERIFY(!result.error.isEmpty());
}

void SnapshotRunnerTest::cancelWritesNoFile()
{
    const QString output = m_dir.filePath(QStringLiteral("cancelled.uasnapshot.json"));
    SnapshotRunner runner;
    QSignalSpy finished(&runner, &SnapshotRunner::finished);
    connect(&runner, &SnapshotRunner::browseStarted, &runner, [&runner] { runner.cancel(); });
    runner.takeSnapshot(runtimeConnection(),
                        makeSnapshotRequest(SnapshotScopeKind::Server, QString(), true, 0, 0, SnapshotStrategy::Strict),
                        output);
    const RunnerResult result = waitForResult(finished);
    QVERIFY2(result.outcome == RunnerResult::Outcome::Cancelled, qPrintable(result.error));
    QVERIFY(!QFileInfo::exists(output));
}

void SnapshotRunnerTest::cleanupTestCase()
{
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(5000);
    }
}

QTEST_GUILESS_MAIN(SnapshotRunnerTest)

#include "tst_snapshotrunner.moc"
