// Integration test of OpcUaServerHost.exe: the JSON-line control channel, deployment
// through the pipe, single-instance locking, stop and the kill-on-close guarantee.
// Every test starts its own host process with a temporary slot, server PKI and control
// pipe; the real user slot, pipe, PKI and registry are never touched. The runtime
// endpoint port is the fixed 48451.

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSignalSpy>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <QOpcUaClient>
#include <QOpcUaEndpointDescription>
#include <QOpcUaNode>
#include <QOpcUaProvider>
#include <QOpcUaReferenceDescription>

#include <memory>

#ifdef Q_OS_WIN
#  include <windows.h>
#endif

#include "serverhost/hostclient.h"
#include "serverhost/hostprotocol.h"
#include "serverhost/hostslot.h"
#include "serverproject/serverprojectdata.h"

#ifndef OPCUA_SERVER_HOST_PATH
#define OPCUA_SERVER_HOST_PATH ""
#endif
#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

using namespace ServerHost;

namespace {

constexpr quint16 kPort = 48451;

/*!
 * Owns one host process with its temporary slot, PKI directory and pipe name.
 * The destructor always kills a still running host, even when a QVERIFY failed.
 */
class HostFixture
{
public:
    /*! Prepares unique temporary locations; valid() reports whether that worked. */
    HostFixture()
    {
        m_pipe = QStringLiteral("opcuamanager-test-host-%1")
                     .arg(QUuid::createUuid().toString(QUuid::Id128).left(16));
        m_slot = QDir(m_dir.path()).filePath(QStringLiteral("slot"));
        m_pki = QDir(m_dir.path()).filePath(QStringLiteral("pki"));
        QDir().mkpath(m_slot);
    }

    /*! Kills the host process if it is still running. */
    ~HostFixture()
    {
        kill();
    }

    bool valid() const { return m_dir.isValid(); }
    QString slot() const { return m_slot; }
    QString pipe() const { return m_pipe; }

    /*! Starts a host process with \a extraArgs and the test environment on \a slot (default: the fixture slot); true if it started. */
    bool start(const QStringList &extraArgs = {}, const QString &slot = QString())
    {
        auto process = std::make_unique<QProcess>();
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("OPCUAMANAGER_RUNTIME_PATH"), QStringLiteral(OPCUA_SERVER_RUNTIME_PATH));
        env.insert(QStringLiteral("OPCUAMANAGER_SERVER_PKI_DIR"), m_pki);
        process->setProcessEnvironment(env);
        process->setProcessChannelMode(QProcess::MergedChannels);
        process->start(QStringLiteral(OPCUA_SERVER_HOST_PATH),
                       QStringList{QStringLiteral("--slot"), slot.isEmpty() ? m_slot : slot,
                                   QStringLiteral("--pipe"), m_pipe}
                           + extraArgs);
        if (!process->waitForStarted(5000))
            return false;
        m_processes.push_back(std::move(process));
        return true;
    }

    /*! The most recently started host process. */
    QProcess *process() const { return m_processes.empty() ? nullptr : m_processes.back().get(); }

    /*! Kills every started process. */
    void kill()
    {
        for (auto &process : m_processes) {
            if (process->state() != QProcess::NotRunning) {
                process->kill();
                process->waitForFinished(3000);
            }
        }
    }

    /*! Polls until the control pipe answers a status request; true on success. */
    bool waitForPipe(int timeoutMs = 15000) const
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            HostClient client(m_pipe);
            QString error;
            if (client.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("status")}}, 1000, &error))
                return true;
            QTest::qWait(100);
        }
        return false;
    }

    /*! Sends \a request and returns the answer; an empty object (with a warning) on failure. */
    QJsonObject call(const QJsonObject &request, int timeoutMs = 10000) const
    {
        HostClient client(m_pipe);
        QString error;
        const auto answer = client.call(request, timeoutMs, &error);
        if (!answer) {
            qWarning() << "call failed:" << error;
            return {};
        }
        return *answer;
    }

    /*! Returns the status object of a status request. */
    QJsonObject status() const
    {
        return call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("status")}})
            .value(QStringLiteral("status")).toObject();
    }

    /*! Polls until the host reports \a hostState; true on success. */
    bool waitForHostState(const QString &hostState, int timeoutMs = 20000) const
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (status().value(QStringLiteral("hostState")).toString() == hostState)
                return true;
            QTest::qWait(100);
        }
        return false;
    }

private:
    QTemporaryDir m_dir;
    QString m_slot;
    QString m_pki;
    QString m_pipe;
    std::vector<std::unique_ptr<QProcess>> m_processes;
};

/*! Returns true if a process with \a pid still exists (Windows). */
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

/*! Returns true if a TCP connect to 127.0.0.1:\a port is refused. */
bool portRefused(quint16 port)
{
    QTcpSocket socket;
    socket.connectToHost(QStringLiteral("127.0.0.1"), port);
    const bool connected = socket.waitForConnected(1000);
    socket.abort();
    return !connected;
}

/*! Waits until \a pid is gone and the runtime port refuses connections. */
bool waitRuntimeGone(qint64 pid, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (!processAlive(pid) && portRefused(kPort))
            return true;
        QTest::qWait(100);
    }
    return false;
}

} // namespace

/*! Verifies OpcUaServerHost.exe end to end through its control pipe. */
class ServerHostTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Skips the test when host, runtime or client backend are missing. */
    void initTestCase();

    /*! A host without a deployed project reports NoProject and protocol 1. */
    void statusWithoutProject();

    /*! A staged project is deployed through the pipe and served on the runtime port. */
    void deployOverPipe();

    /*! A second host on the same slot exits quietly with code 0. */
    void secondInstanceExits();

    /*! A second host on another slot but the same pipe (the same user) exits quietly with code 0. */
    void secondHostOnOtherSlotExits();

    /*! stop answers, ends the host and takes the runtime down with it. */
    void stopEndsHostAndRuntime();

    /*! Killing the host ends the runtime through the kill-on-close job. */
    void killingHostEndsRuntime();

    /*! A request with a foreign protocol version is rejected. */
    void protocolMismatchIsReported();

    /*! A staging directory outside the slot's staging area is rejected. */
    void stagingOutsideSlotRejected();

    /*! A malformed line and an unknown command are answered and keep the connection. */
    void malformedAndUnknownKeepConnection();

    /*! A subscribed client receives status pushes while a deploy runs. */
    void subscribeReceivesStatus();

private:
    /*! Builds a project with Demo.Answer = \a answer on kPort. */
    static ServerProject::ProjectData makeProject(int answer);

    /*! Stages \a project inside \a slot; returns the staging directory or an empty string. */
    static QString stage(const QString &slot, const ServerProject::ProjectData &project);

    /*! Returns the child of \a parentNodeId named \a name, or an empty string. */
    QString findChild(QOpcUaClient *client, const QString &parentNodeId, const QString &name);

    /*! Reads Demo.Answer from the runtime; invalid variant on failure. */
    QVariant readAnswer();

    QOpcUaProvider m_provider;
};

void ServerHostTest::initTestCase()
{
    if (!QFileInfo::exists(QStringLiteral(OPCUA_SERVER_HOST_PATH)))
        QSKIP("OpcUaServerHost executable is not available.");
    if (!QFileInfo::exists(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH)))
        QSKIP("OpcUaServerRuntime executable is not available.");
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
}

ServerProject::ProjectData ServerHostTest::makeProject(int answer)
{
    using namespace ServerProject;
    ProjectData project;
    project.displayName = QStringLiteral("HostTest");
    project.server.endpoint.port = kPort;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:hosttest")});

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

QString ServerHostTest::stage(const QString &slot, const ServerProject::ProjectData &project)
{
    const StageResult staged = stageProject(slot, project, QString());
    if (!staged.ok) {
        qWarning() << "stage failed:" << staged.error;
        return {};
    }
    return staged.stagingDir;
}

QString ServerHostTest::findChild(QOpcUaClient *client, const QString &parentNodeId, const QString &name)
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

QVariant ServerHostTest::readAnswer()
{
    std::unique_ptr<QOpcUaClient> client(m_provider.createClient(QStringLiteral("open62541")));
    if (!client)
        return {};
    QSignalSpy endpointsSpy(client.get(), &QOpcUaClient::endpointsRequestFinished);
    client->requestEndpoints(QUrl(QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort)));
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

void ServerHostTest::statusWithoutProject()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    const QJsonObject answer = host.call(QJsonObject{{QStringLiteral("protocol"), 1},
                                                     {QStringLiteral("cmd"), QStringLiteral("status")}});
    QVERIFY(answer.value(QStringLiteral("ok")).toBool());
    QCOMPARE(answer.value(QStringLiteral("protocol")).toInt(), 1);
    const QJsonObject status = answer.value(QStringLiteral("status")).toObject();
    QCOMPARE(status.value(QStringLiteral("hostState")).toString(), QStringLiteral("NoProject"));
    QCOMPARE(status.value(QStringLiteral("protocol")).toInt(), 1);
    QCOMPARE(status.value(QStringLiteral("hostPid")).toInteger(), host.process()->processId());
    QCOMPARE(status.value(QStringLiteral("startedBy")).toString(), QStringLiteral("manual"));
    QVERIFY(!status.value(QStringLiteral("hostVersion")).toString().isEmpty());
    QVERIFY(!status.value(QStringLiteral("hostExe")).toString().isEmpty());
}

void ServerHostTest::deployOverPipe()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    const QString staging = stage(host.slot(), makeProject(1));
    QVERIFY(!staging.isEmpty());

    const QJsonObject answer = host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("deploy")},
                                                     {QStringLiteral("staging"), staging}}, 60000);
    QVERIFY2(answer.value(QStringLiteral("ok")).toBool(),
             qPrintable(answer.value(QStringLiteral("error")).toString()));
    QVERIFY(!answer.value(QStringLiteral("fellBack")).toBool());
    QCOMPARE(answer.value(QStringLiteral("status")).toObject().value(QStringLiteral("hostState")).toString(),
             QStringLiteral("Running"));
    QCOMPARE(readAnswer().toInt(), 1);
    QVERIFY(host.status().value(QStringLiteral("runtimePid")).toInteger() > 0);
}

void ServerHostTest::secondInstanceExits()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    QProcess *first = host.process();

    QVERIFY(host.start());
    QProcess *second = host.process();
    QVERIFY(second != first);
    QVERIFY(second->waitForFinished(5000));
    QCOMPARE(second->exitStatus(), QProcess::NormalExit);
    QCOMPARE(second->exitCode(), 0);
    QCOMPARE(first->state(), QProcess::Running);
    QCOMPARE(host.status().value(QStringLiteral("hostState")).toString(), QStringLiteral("NoProject"));
}

void ServerHostTest::secondHostOnOtherSlotExits()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    QProcess *first = host.process();

    QTemporaryDir other;
    QVERIFY(other.isValid());
    QVERIFY(host.start({}, other.filePath(QStringLiteral("slot"))));
    QProcess *second = host.process();
    QVERIFY(second != first);
    QVERIFY(second->waitForFinished(5000));
    QCOMPARE(second->exitStatus(), QProcess::NormalExit);
    QCOMPARE(second->exitCode(), 0);
    QCOMPARE(first->state(), QProcess::Running);
    QCOMPARE(host.status().value(QStringLiteral("slotDir")).toString(), host.slot());
}

void ServerHostTest::stopEndsHostAndRuntime()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    const QString staging = stage(host.slot(), makeProject(1));
    QVERIFY(!staging.isEmpty());
    QVERIFY(host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("deploy")},
                                  {QStringLiteral("staging"), staging}}, 60000)
                .value(QStringLiteral("ok")).toBool());
    const qint64 runtimePid = host.status().value(QStringLiteral("runtimePid")).toInteger();
    QVERIFY(runtimePid > 0);
    QVERIFY(processAlive(runtimePid));

    const QJsonObject answer = host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("stop")}});
    QVERIFY(answer.value(QStringLiteral("ok")).toBool());
    QVERIFY(host.process()->waitForFinished(8000));
    QCOMPARE(host.process()->exitCode(), 0);
    // A QTcpServer is not a reliable freedom check on Windows; check the pid and a refused connect.
    QVERIFY(waitRuntimeGone(runtimePid, 3000));
}

void ServerHostTest::killingHostEndsRuntime()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    const QString staging = stage(host.slot(), makeProject(1));
    QVERIFY(!staging.isEmpty());
    QVERIFY(host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("deploy")},
                                  {QStringLiteral("staging"), staging}}, 60000)
                .value(QStringLiteral("ok")).toBool());
    const qint64 runtimePid = host.status().value(QStringLiteral("runtimePid")).toInteger();
    QVERIFY(runtimePid > 0);

    host.process()->kill();
    QVERIFY(host.process()->waitForFinished(5000));
    QVERIFY(waitRuntimeGone(runtimePid, 5000));
}

void ServerHostTest::protocolMismatchIsReported()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    const QJsonObject answer = host.call(QJsonObject{{QStringLiteral("protocol"), 99},
                                                     {QStringLiteral("cmd"), QStringLiteral("status")}});
    QVERIFY(!answer.value(QStringLiteral("ok")).toBool(true));
    QCOMPARE(answer.value(QStringLiteral("error")).toString(), QStringLiteral("protocol mismatch"));
    QCOMPARE(answer.value(QStringLiteral("protocol")).toInt(), 1);
    QVERIFY(answer.contains(QStringLiteral("hostVersion")));
}

void ServerHostTest::stagingOutsideSlotRejected()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString staging = stage(outside.path(), makeProject(1));
    QVERIFY(!staging.isEmpty());

    const QJsonObject answer = host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("deploy")},
                                                     {QStringLiteral("staging"), staging}});
    QVERIFY(!answer.value(QStringLiteral("ok")).toBool(true));
    QVERIFY(!answer.value(QStringLiteral("error")).toString().isEmpty());
    QCOMPARE(host.status().value(QStringLiteral("hostState")).toString(), QStringLiteral("NoProject"));
}

void ServerHostTest::malformedAndUnknownKeepConnection()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());

    QLocalSocket socket;
    socket.connectToServer(host.pipe());
    QVERIFY(socket.waitForConnected(3000));
    const auto roundTrip = [&socket](const QByteArray &line) {
        socket.write(line + '\n');
        socket.flush();
        QByteArray answer;
        while (!answer.contains('\n') && socket.waitForReadyRead(5000))
            answer += socket.readAll();
        return QJsonDocument::fromJson(answer).object();
    };
    const QJsonObject bad = roundTrip("{not json");
    QVERIFY(!bad.value(QStringLiteral("ok")).toBool(true));
    QVERIFY(!bad.value(QStringLiteral("error")).toString().isEmpty());
    const QJsonObject unknown = roundTrip(R"({"cmd":"bogus"})");
    QVERIFY(!unknown.value(QStringLiteral("ok")).toBool(true));
    const QJsonObject status = roundTrip(R"({"cmd":"status"})");
    QVERIFY(status.value(QStringLiteral("ok")).toBool());
}

void ServerHostTest::subscribeReceivesStatus()
{
    HostFixture host;
    QVERIFY(host.valid());
    QVERIFY(host.start());
    QVERIFY(host.waitForPipe());

    HostClient subscriber(host.pipe());
    QSignalSpy statusSpy(&subscriber, &HostClient::statusReceived);
    QVERIFY(subscriber.subscribe());
    QVERIFY(statusSpy.wait(5000));
    statusSpy.clear();

    const QString staging = stage(host.slot(), makeProject(1));
    QVERIFY(!staging.isEmpty());
    QVERIFY(host.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("deploy")},
                                  {QStringLiteral("staging"), staging}}, 60000)
                .value(QStringLiteral("ok")).toBool());
    QTRY_VERIFY_WITH_TIMEOUT(!statusSpy.isEmpty(), 5000);
    bool sawRunning = false;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            for (const auto &args : std::as_const(statusSpy)) {
                if (args.at(0).toJsonObject().value(QStringLiteral("hostState")).toString()
                    == QStringLiteral("Running"))
                    sawRunning = true;
            }
            return sawRunning;
        }(),
        10000);
}

QTEST_MAIN(ServerHostTest)

#include "tst_serverhost.moc"
