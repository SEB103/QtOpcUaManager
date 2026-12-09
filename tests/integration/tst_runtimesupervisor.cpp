// Integration test of the host's runtime supervisor against the real
// OpcUaServerRuntime: deployment, rollback fallback, restart policy with backoff,
// permanent failures, twin projects and graceful stop. Every test uses its own
// temporary slot and PKI directory and the fixed ports 48441/48442.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <QOpcUaClient>
#include <QOpcUaEndpointDescription>
#include <QOpcUaNode>
#include <QOpcUaProvider>
#include <QOpcUaReferenceDescription>

#include <memory>

#include "serverhost/hostslot.h"
#include "serverhost/hoststate.h"
#include "serverhost/runtimesupervisor.h"
#include "serverproject/serverprojectdata.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

using namespace ServerHost;
using State = RuntimeSupervisor::State;

namespace {

constexpr quint16 kPortA = 48441;
constexpr quint16 kPortB = 48442;
constexpr int kWaitMs = 20000;

/*!
 * Holds a TCP port by running a second headless runtime on it. A QTcpServer is not used:
 * on Windows a dual-stack QTcpServer does not reliably block the runtime's exclusive bind.
 */
class PortHolder
{
public:
    /*! Starts a runtime on \a port and waits for READY; returns whether the port is held. */
    bool hold(quint16 port)
    {
        m_process.setProcessChannelMode(QProcess::MergedChannels);
        m_process.start(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH),
                        {QStringLiteral("--port"), QString::number(port)},
                        QIODevice::ReadWrite | QIODevice::Text);
        if (!m_process.waitForStarted(5000))
            return false;
        QByteArray output;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 10000) {
            if (m_process.waitForReadyRead(200))
                output += m_process.readAllStandardOutput();
            if (output.contains("READY endpoint="))
                return true;
            if (m_process.state() == QProcess::NotRunning)
                return false;
        }
        return false;
    }

    /*! Stops the held runtime gracefully so the port becomes free. */
    void release()
    {
        if (m_process.state() == QProcess::NotRunning)
            return;
        m_process.write("STOP\n");
        m_process.closeWriteChannel();
        if (!m_process.waitForFinished(5000)) {
            m_process.kill();
            m_process.waitForFinished(2000);
        }
    }

    ~PortHolder()
    {
        release();
    }

private:
    QProcess m_process;
};

} // namespace

/*! Verifies the RuntimeSupervisor with the real server runtime process. */
class RuntimeSupervisorTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Skips the whole test when the runtime or the client backend is missing. */
    void initTestCase();

    /*! Creates a fresh slot, PKI directory and supervisor. */
    void init();

    /*! Stops the supervisor and releases the ports. */
    void cleanup();

    /*! A committed project is started, served and marked proven. */
    void servesDeployedProject();

    /*! A deploy replaces the running project and keeps the old one as previous. */
    void deployReplacesProject();

    /*! A deploy whose runtime cannot start rolls back to the previous project. */
    void failedDeployFallsBack();

    /*! A killed runtime is restarted after the backoff delay. */
    void killedRuntimeIsRestarted();

    /*! A proven project that cannot be loaded ends in Failed without retries. */
    void permanentFailureDoesNotLoop();

    /*! A busy port puts a proven project into Backoff until the port is free. */
    void busyPortBacksOffThenRecovers();

    /*! A twin project still starts after its source snapshot was deleted. */
    void twinSurvivesSourceSnapshotDeletion();

    /*! stop() ends the runtime gracefully and the log records STOPPED. */
    void gracefulStop();

    /*! A never-proven fallback that cannot bind its port backs off instead of failing. */
    void unprovenFallbackBacksOff();

    /*! A fresh first project that fails has nothing to fall back to and ends in Failed. */
    void freshFirstProjectFailureIsFailed();

    /*! restart() of a never-proven fallback keeps the proven policy (Backoff, no rollback). */
    void restartOfUnprovenFallbackKeepsBackoff();

private:
    /*! Builds a project with Demo.Answer = \a answer on \a port. */
    ServerProject::ProjectData makeProject(const QString &name, quint16 port, int answer) const;

    /*! Stages and commits \a project into the slot; fails the test on error. */
    bool stageAndCommit(const ServerProject::ProjectData &project);

    /*! Waits until the supervisor reaches \a state. */
    bool waitForState(State state, int timeoutMs = kWaitMs);

    /*! Reads Demo.Answer from the runtime on \a port; invalid variant on failure. */
    QVariant readAnswer(quint16 port);

    /*! Returns the child of \a parentNodeId named \a name, or an empty string. */
    QString findChild(QOpcUaClient *client, const QString &parentNodeId, const QString &name);

    /*! Stops the supervisor and waits for stopped(). */
    void stopSupervisor();

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_slot;
    QString m_pki;
    std::unique_ptr<RuntimeSupervisor> m_sup;
    QOpcUaProvider m_provider;
};

void RuntimeSupervisorTest::initTestCase()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
}

void RuntimeSupervisorTest::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_slot = QDir(m_dir->path()).filePath(QStringLiteral("slot"));
    m_pki = QDir(m_dir->path()).filePath(QStringLiteral("pki"));
    QVERIFY(QDir().mkpath(m_slot));
    m_sup = std::make_unique<RuntimeSupervisor>(m_slot, QStringLiteral(OPCUA_SERVER_RUNTIME_PATH), m_pki);
    m_sup->setBackoffDelaysForTest({200, 200, 200});
}

void RuntimeSupervisorTest::cleanup()
{
    if (m_sup) {
        stopSupervisor();
        m_sup.reset();
    }
    m_dir.reset();
}

void RuntimeSupervisorTest::stopSupervisor()
{
    if (m_sup->state() == State::Stopped || m_sup->state() == State::NoProject)
        return;
    QSignalSpy spy(m_sup.get(), &RuntimeSupervisor::stopped);
    m_sup->stop();
    if (spy.isEmpty())
        spy.wait(8000);
}

ServerProject::ProjectData RuntimeSupervisorTest::makeProject(const QString &name, quint16 port,
                                                              int answer) const
{
    using namespace ServerProject;
    ProjectData project;
    project.displayName = name;
    project.server.endpoint.port = port;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:supervisor")});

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
    variable.initialValue = answer;
    project.nodes.append(variable);
    return project;
}

bool RuntimeSupervisorTest::stageAndCommit(const ServerProject::ProjectData &project)
{
    const StageResult staged = stageProject(m_slot, project, QString());
    if (!staged.ok) {
        qWarning() << "stage failed:" << staged.error;
        return false;
    }
    QString error;
    if (!commitStaged(m_slot, staged, &error)) {
        qWarning() << "commit failed:" << error;
        return false;
    }
    return true;
}

bool RuntimeSupervisorTest::waitForState(State state, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (m_sup->state() != state && timer.elapsed() < timeoutMs)
        QTest::qWait(25);
    if (m_sup->state() != state)
        qWarning() << "state is" << RuntimeSupervisor::stateName(m_sup->state()) << "expected"
                   << RuntimeSupervisor::stateName(state)
                   << "lastError:" << m_sup->status().value(QStringLiteral("lastError")).toString();
    return m_sup->state() == state;
}

QString RuntimeSupervisorTest::findChild(QOpcUaClient *client, const QString &parentNodeId,
                                         const QString &name)
{
    std::unique_ptr<QOpcUaNode> parent(client->node(parentNodeId));
    if (!parent)
        return {};
    QSignalSpy browseSpy(parent.get(), &QOpcUaNode::browseFinished);
    parent->browseChildren();
    if (!browseSpy.wait(5000))
        return {};
    const auto refs = browseSpy.takeFirst().at(0).value<QList<QOpcUaReferenceDescription>>();
    for (const QOpcUaReferenceDescription &ref : refs) {
        if (ref.browseName().name() == name)
            return ref.targetNodeId().nodeId();
    }
    return {};
}

QVariant RuntimeSupervisorTest::readAnswer(quint16 port)
{
    std::unique_ptr<QOpcUaClient> client(m_provider.createClient(QStringLiteral("open62541")));
    if (!client)
        return {};
    QSignalSpy endpointsSpy(client.get(), &QOpcUaClient::endpointsRequestFinished);
    client->requestEndpoints(QUrl(QStringLiteral("opc.tcp://127.0.0.1:%1").arg(port)));
    if (!endpointsSpy.wait(10000))
        return {};
    const auto endpoints = endpointsSpy.takeFirst().at(0).value<QList<QOpcUaEndpointDescription>>();
    if (endpoints.isEmpty())
        return {};
    QSignalSpy connectedSpy(client.get(), &QOpcUaClient::connected);
    client->connectToEndpoint(endpoints.first());
    if (!connectedSpy.wait(10000))
        return {};

    QVariant result;
    const QString demo = findChild(client.get(), QStringLiteral("ns=0;i=85"), QStringLiteral("Demo"));
    const QString answerId = demo.isEmpty() ? QString() : findChild(client.get(), demo, QStringLiteral("Answer"));
    if (!answerId.isEmpty()) {
        std::unique_ptr<QOpcUaNode> answer(client->node(answerId));
        QSignalSpy readSpy(answer.get(), &QOpcUaNode::attributeRead);
        answer->readAttributes(QOpcUa::NodeAttribute::Value);
        if (readSpy.wait(5000))
            result = answer->valueAttribute();
    }
    QSignalSpy disconnectedSpy(client.get(), &QOpcUaClient::disconnected);
    client->disconnectFromEndpoint();
    disconnectedSpy.wait(5000);
    return result;
}

void RuntimeSupervisorTest::servesDeployedProject()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));
    QCOMPARE(readAnswer(kPortA).toInt(), 1);
    const SlotState state = loadSlotState(m_slot);
    QVERIFY(state.current);
    QVERIFY(state.current->provenReady);

    const QJsonObject status = m_sup->status();
    QCOMPARE(status.value(QStringLiteral("hostState")).toString(), QStringLiteral("Running"));
    QCOMPARE(status.value(QStringLiteral("project")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("A"));
    const QJsonArray endpoints = status.value(QStringLiteral("endpoints")).toArray();
    QCOMPARE(endpoints.size(), 2);
    QVERIFY(endpoints.at(0).toString().startsWith(QStringLiteral("opc.tcp://")));
    QVERIFY(endpoints.at(1).toString().endsWith(QStringLiteral(":48441")));
    QCOMPARE(status.value(QStringLiteral("slotDir")).toString(), m_slot);
    QVERIFY(QFileInfo::exists(QDir(m_slot).filePath(QStringLiteral("logs/runtime.log"))));
}

void RuntimeSupervisorTest::deployReplacesProject()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));
    QCOMPARE(readAnswer(kPortA).toInt(), 1);

    const StageResult staged = stageProject(m_slot, makeProject(QStringLiteral("B"), kPortA, 2), QString());
    QVERIFY2(staged.ok, qPrintable(staged.error));
    QSignalSpy finished(m_sup.get(), &RuntimeSupervisor::deployFinished);
    m_sup->deploy(staged);
    QVERIFY(finished.wait(kWaitMs) || !finished.isEmpty());
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).toBool(), true);
    QCOMPARE(finished.at(0).at(1).toBool(), false);
    QCOMPARE(finished.at(0).at(2).toString(), QString());
    QVERIFY(waitForState(State::Running));
    QCOMPARE(readAnswer(kPortA).toInt(), 2);
    const SlotState state = loadSlotState(m_slot);
    QVERIFY(state.previous);
    QCOMPARE(state.previous->name, QStringLiteral("A"));
    QCOMPARE(state.current->name, QStringLiteral("B"));
    QVERIFY(state.current->provenReady);
}

void RuntimeSupervisorTest::failedDeployFallsBack()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));

    PortHolder blocker;
    QVERIFY(blocker.hold(kPortB));

    const StageResult staged = stageProject(m_slot, makeProject(QStringLiteral("B"), kPortB, 2), QString());
    QVERIFY2(staged.ok, qPrintable(staged.error));
    QSignalSpy finished(m_sup.get(), &RuntimeSupervisor::deployFinished);
    m_sup->deploy(staged);
    QVERIFY(finished.wait(kWaitMs) || !finished.isEmpty());
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).toBool(), false);
    QCOMPARE(finished.at(0).at(1).toBool(), true);
    QVERIFY2(finished.at(0).at(2).toString().contains(QStringLiteral("48442")),
             qPrintable(finished.at(0).at(2).toString()));

    QVERIFY(waitForState(State::Running));
    QCOMPARE(readAnswer(kPortA).toInt(), 1);
    const QJsonObject warning = m_sup->status().value(QStringLiteral("warning")).toObject();
    QCOMPARE(warning.value(QStringLiteral("failedProject")).toString(), QStringLiteral("B"));
    QVERIFY(warning.value(QStringLiteral("error")).toString().contains(QStringLiteral("48442")));
    const SlotState state = loadSlotState(m_slot);
    QCOMPARE(state.current->name, QStringLiteral("A"));
    QVERIFY(state.warning);
}

void RuntimeSupervisorTest::killedRuntimeIsRestarted()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));
    const qint64 pid = m_sup->runtimePid();
    QVERIFY(pid > 0);

    QCOMPARE(QProcess::execute(QStringLiteral("taskkill"),
                               {QStringLiteral("/F"), QStringLiteral("/PID"), QString::number(pid)}),
             0);
    QTRY_VERIFY_WITH_TIMEOUT(m_sup->state() != State::Running, 10000);
    QVERIFY(waitForState(State::Running));
    QCOMPARE(m_sup->status().value(QStringLiteral("restartCount")).toInt(), 1);
    QVERIFY(m_sup->runtimePid() != pid);
    QCOMPARE(readAnswer(kPortA).toInt(), 1);
}

void RuntimeSupervisorTest::permanentFailureDoesNotLoop()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));

    // Corrupt the deployed project after it proved itself (what a changed validator would look like).
    QFile file(currentProjectFile(m_slot));
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("{ not a project");
    file.close();

    m_sup->restart();
    QVERIFY(waitForState(State::Failed));
    QVERIFY(!m_sup->status().value(QStringLiteral("lastError")).toString().isEmpty());

    QSignalSpy changed(m_sup.get(), &RuntimeSupervisor::statusChanged);
    QTest::qWait(1000);
    QCOMPARE(m_sup->state(), State::Failed);
    QCOMPARE(changed.size(), 0);
}

void RuntimeSupervisorTest::busyPortBacksOffThenRecovers()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running)); // proven now
    stopSupervisor();
    QCOMPARE(m_sup->state(), State::Stopped);

    PortHolder blocker;
    QVERIFY(blocker.hold(kPortA));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Backoff));
    QVERIFY(!m_sup->status().value(QStringLiteral("lastError")).toString().isEmpty());
    QVERIFY(!m_sup->status().value(QStringLiteral("nextRestartAt")).isNull());

    blocker.release();
    QVERIFY(waitForState(State::Running, 8000));
    QVERIFY(m_sup->status().value(QStringLiteral("restartCount")).toInt() >= 1);
    QCOMPARE(readAnswer(kPortA).toInt(), 1);
}

void RuntimeSupervisorTest::twinSurvivesSourceSnapshotDeletion()
{
    QTemporaryDir source;
    QVERIFY(source.isValid());
    const QString snapshot = source.filePath(QStringLiteral("plc.uasnapshot.json"));
    QFile file(snapshot);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArray(R"({"format":"opcuamanager.addressspace-snapshot","formatVersion":2,
"namespaces":[{"index":0,"uri":"http://opcfoundation.org/UA/"},{"index":1,"uri":"urn:twin:app"}],
"scope":{"kind":"Node","rootNodeId":"ns=1;s=Root","includeValues":true},
"completion":{"complete":true,"reasons":[]},"server":{},"dataTypes":[],
"nodes":[{"nodeId":"ns=1;s=Root","nodeClass":"Object","browseName":{"namespaceIndex":1,"name":"Root"}}]})"));
    file.close();

    ServerProject::ProjectData twin;
    twin.displayName = QStringLiteral("Twin");
    twin.server.endpoint.port = kPortA;
    twin.twin.snapshotPath = snapshot;
    QVERIFY(stageAndCommit(twin));
    QVERIFY(QFile::remove(snapshot));

    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running, 30000));
    QVERIFY(m_sup->status().value(QStringLiteral("project")).toObject().value(QStringLiteral("isTwin")).toBool());
}

void RuntimeSupervisorTest::gracefulStop()
{
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Running));

    QSignalSpy stopped(m_sup.get(), &RuntimeSupervisor::stopped);
    m_sup->stop();
    QCOMPARE(m_sup->state(), State::Stopping);
    QVERIFY(stopped.wait(8000) || !stopped.isEmpty());
    QCOMPARE(m_sup->state(), State::Stopped);
    QCOMPARE(m_sup->runtimePid(), qint64(0));

    QFile log(QDir(m_slot).filePath(QStringLiteral("logs/runtime.log")));
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray content = log.readAll();
    QVERIFY2(content.contains("STOPPED"), content.constData());
}

void RuntimeSupervisorTest::freshFirstProjectFailureIsFailed()
{
    PortHolder blocker;
    QVERIFY(blocker.hold(kPortA));
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    m_sup->startCurrent();
    QVERIFY(waitForState(State::Failed));
    QVERIFY(m_sup->status().value(QStringLiteral("lastError")).toString().contains(QStringLiteral("48441")));
}

void RuntimeSupervisorTest::unprovenFallbackBacksOff()
{
    // A is swapped in while the host is down and never runs; B is deployed and fails; A is
    // restored on a port that is still busy.
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    PortHolder blocker;
    QVERIFY(blocker.hold(kPortA));

    const StageResult staged = stageProject(m_slot, makeProject(QStringLiteral("B"), kPortA, 2), QString());
    QVERIFY2(staged.ok, qPrintable(staged.error));
    QSignalSpy finished(m_sup.get(), &RuntimeSupervisor::deployFinished);
    m_sup->deploy(staged);
    QVERIFY(finished.wait(kWaitMs) || !finished.isEmpty());
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.at(0).at(0).toBool(), false);
    QCOMPARE(finished.at(0).at(1).toBool(), true);
    QVERIFY(waitForState(State::Backoff));
    QCOMPARE(loadSlotState(m_slot).current->name, QStringLiteral("A"));
    QVERIFY(loadSlotState(m_slot).warning);

    blocker.release();
    QVERIFY(waitForState(State::Running, 10000));
    QCOMPARE(readAnswer(kPortA).toInt(), 1);
    QVERIFY(m_sup->status().value(QStringLiteral("warning")).isObject());
}

void RuntimeSupervisorTest::restartOfUnprovenFallbackKeepsBackoff()
{
    // Same start as unprovenFallbackBacksOff: A is restored by a rollback and never ran.
    QVERIFY(stageAndCommit(makeProject(QStringLiteral("A"), kPortA, 1)));
    PortHolder blocker;
    QVERIFY(blocker.hold(kPortA));

    const StageResult staged = stageProject(m_slot, makeProject(QStringLiteral("B"), kPortA, 2), QString());
    QVERIFY2(staged.ok, qPrintable(staged.error));
    QSignalSpy finished(m_sup.get(), &RuntimeSupervisor::deployFinished);
    m_sup->deploy(staged);
    QVERIFY(finished.wait(kWaitMs) || !finished.isEmpty());
    QVERIFY(waitForState(State::Backoff));

    // A manual restart while the port is still busy must keep the proven policy of the fallback:
    // the next failure backs off again instead of attempting a rollback that cannot work.
    m_sup->setBackoffDelaysForTest({60000});
    m_sup->restart();
    QTRY_VERIFY_WITH_TIMEOUT(m_sup->state() == State::Backoff || m_sup->state() == State::Failed, kWaitMs);
    QCOMPARE(RuntimeSupervisor::stateName(m_sup->state()), RuntimeSupervisor::stateName(State::Backoff));
    QCOMPARE(loadSlotState(m_slot).current->name, QStringLiteral("A"));
}

QTEST_GUILESS_MAIN(RuntimeSupervisorTest)

#include "tst_runtimesupervisor.moc"
