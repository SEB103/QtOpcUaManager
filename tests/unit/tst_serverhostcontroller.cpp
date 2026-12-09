// Unit test of the Server Studio side of the autostart host: the host dialog controller,
// the port-conflict check before Studio starts its own runtime and the "port in use" text.
// The test starts the real OpcUaServerHost and OpcUaServerRuntime executables; every seam
// (slot directory, pipe name, autostart key, server PKI) points at private locations, so
// the real slot, pipe, PKI and Run key are never touched. The runtime port is 48471.

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#ifdef Q_OS_WIN
#  include <windows.h>
#endif

#include "qmlapi/serverhostcontroller.h"
#include "qmlapi/serverstudio.h"
#include "serverhost/hostclient.h"
#include "serverhost/hoststate.h"
#include "serverproject/serverprojectserializer.h"

#ifndef OPCUA_SERVER_HOST_PATH
#define OPCUA_SERVER_HOST_PATH ""
#endif
#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

namespace {

constexpr quint16 kPort = 48471;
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

    /*! Stops the held runtime so the port becomes free. */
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

    ~PortHolder() { release(); }

private:
    QProcess m_process;
};

} // namespace

/*! Verifies ServerHostController and the host-related behaviour of ServerStudio. */
class ServerHostControllerTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Skips the test when the host or runtime executable is missing. */
    void initTestCase();

    /*! Points every seam at private locations. */
    void init();

    /*! Ends every host the test started and removes the private locations. */
    void cleanup();

    /*! Deploying the (edited, unsaved) open project starts the host serving it. */
    void deployUnsavedProjectStartsHost();

    /*! Studio refuses to start its runtime on the port the host serves and says so. */
    void portConflictSignal();

    /*! A runtime that exits with code 5 is reported as "port in use". */
    void exitCode5StateText();

    /*! A deploy is refused only when Studio's running server uses the deployed project's port. */
    void deployGuardComparesRunningPort();

    /*! The firewall command names this installation's runtime executable. */
    void firewallCommandContainsRuntimePath();

    /*! The netsh listing is judged defensively: English rules, disabled rules, localized output. */
    void firewallOutputParsing();

    /*! Without a running host the warning text does not claim that the previous project runs. */
    void warningTextWithoutHost();

private:
    /*! Saves a project named \a name on kPort and opens it in \a studio. */
    bool openProjectOn(ServerStudio &studio, const QString &name, quint16 port = kPort);

    /*! Terminates the host (if any) listening on the test pipe and its runtime. */
    void killHost();

    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_pipe;
    QString m_keyName;
    QByteArray m_oldEnv[6];
    bool m_hadEnv[6] = {};
};

namespace {
const char *const kSeams[6] = {"OPCUAMANAGER_HOST_DIR",     "OPCUAMANAGER_HOST_PIPE",
                               "OPCUAMANAGER_AUTOSTART_KEY", "OPCUAMANAGER_HOST_PATH",
                               "OPCUAMANAGER_RUNTIME_PATH",  "OPCUAMANAGER_SERVER_PKI_DIR"};
} // namespace

void ServerHostControllerTest::initTestCase()
{
    for (const QString &path : {QStringLiteral(OPCUA_SERVER_HOST_PATH), QStringLiteral(OPCUA_SERVER_RUNTIME_PATH)}) {
        if (path.isEmpty() || !QFileInfo::exists(path))
            QSKIP("OpcUaServerHost / OpcUaServerRuntime executables are not available.");
    }
}

void ServerHostControllerTest::init()
{
    m_dir = std::make_unique<QTemporaryDir>();
    QVERIFY(m_dir->isValid());
    m_pipe = QStringLiteral("opcuamanager-test-ctrl-%1")
                 .arg(QUuid::createUuid().toString(QUuid::Id128).left(16));
    m_keyName = QStringLiteral("Run-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (int i = 0; i < 6; ++i) {
        m_hadEnv[i] = qEnvironmentVariableIsSet(kSeams[i]);
        m_oldEnv[i] = qgetenv(kSeams[i]);
    }
    const QString base = m_dir->path();
    qputenv(kSeams[0], QDir(base).filePath(QStringLiteral("slot")).toLocal8Bit());
    qputenv(kSeams[1], m_pipe.toLocal8Bit());
    qputenv(kSeams[2],
            (QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest\\") + m_keyName).toLocal8Bit());
    qputenv(kSeams[3], QByteArray(OPCUA_SERVER_HOST_PATH));
    qputenv(kSeams[4], QByteArray(OPCUA_SERVER_RUNTIME_PATH));
    qputenv(kSeams[5], QDir(base).filePath(QStringLiteral("pki")).toLocal8Bit());
}

void ServerHostControllerTest::killHost()
{
    ServerHost::HostClient client(m_pipe);
    QString error;
    const auto answer = client.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("status")}}, 500, &error);
    if (!answer)
        return;
    const qint64 pid = answer->value(QStringLiteral("status")).toObject().value(QStringLiteral("hostPid")).toInteger();
    client.call(QJsonObject{{QStringLiteral("cmd"), QStringLiteral("stop")}}, 3000, &error);
#ifdef Q_OS_WIN
    if (pid > 0) {
        // The job object ends the runtime together with the host.
        if (HANDLE handle = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, DWORD(pid))) {
            if (WaitForSingleObject(handle, 6000) != WAIT_OBJECT_0)
                TerminateProcess(handle, 1);
            WaitForSingleObject(handle, 3000);
            CloseHandle(handle);
        }
    }
#endif
}

void ServerHostControllerTest::cleanup()
{
    killHost();
    QSettings parent(QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest"), QSettings::NativeFormat);
    parent.remove(m_keyName);
    parent.sync();
    if (parent.childKeys().isEmpty() && parent.childGroups().isEmpty()) {
        QSettings root(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
        root.remove(QStringLiteral("OpcUaManagerTest"));
        root.sync();
    }
    for (int i = 0; i < 6; ++i) {
        if (m_hadEnv[i])
            qputenv(kSeams[i], m_oldEnv[i]);
        else
            qunsetenv(kSeams[i]);
    }
    m_dir.reset();
}

bool ServerHostControllerTest::openProjectOn(ServerStudio &studio, const QString &name, quint16 port)
{
    ServerProject::ProjectData project;
    project.displayName = name;
    project.server.endpoint.port = port;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:hostctrl")});
    const QString file = QDir(m_dir->path()).filePath(name + QStringLiteral(".uaserver"));
    return ServerProject::Serializer::save(file, project).ok && studio.openProject(file);
}

void ServerHostControllerTest::deployUnsavedProjectStartsHost()
{
    ServerStudio studio;
    ServerHostController controller(&studio);
    QVERIFY(openProjectOn(studio, QStringLiteral("HostCtrlA")));
    // An edit that is not saved: the deployment must use the in-memory project.
    studio.addFolder(QString(), QStringLiteral("Unsaved"));
    QVERIFY(studio.dirty());

    controller.open();
    QVERIFY(!controller.hostRunning());
    controller.deployCurrentProject();

    QTRY_VERIFY_WITH_TIMEOUT(controller.hostRunning(), kWaitMs);
    QTRY_COMPARE_WITH_TIMEOUT(controller.projectName(), QStringLiteral("HostCtrlA"), kWaitMs);
    QTRY_COMPARE_WITH_TIMEOUT(controller.stateText(), QStringLiteral("Running"), kWaitMs);
    QVERIFY(!controller.busy());
    controller.close();
}

void ServerHostControllerTest::portConflictSignal()
{
    ServerStudio studio;
    ServerHostController controller(&studio);
    QVERIFY(openProjectOn(studio, QStringLiteral("HostCtrlB")));

    controller.open();
    controller.deployCurrentProject();
    QTRY_COMPARE_WITH_TIMEOUT(controller.stateText(), QStringLiteral("Running"), kWaitMs);

    QSignalSpy spy(&studio, &ServerStudio::hostPortConflict);
    studio.startServer();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.first().at(0).toInt(), int(kPort));
    QCOMPARE(spy.first().at(1).toString(), QStringLiteral("HostCtrlB"));
    QVERIFY(!studio.running());
    QVERIFY(!studio.busy());
    QCOMPARE(studio.state(), ServerRuntimeController::State::Stopped);
    controller.close();
}

void ServerHostControllerTest::exitCode5StateText()
{
    // Deviation from the task brief: the port is held by a second runtime, not a QTcpServer
    // (a dual-stack QTcpServer does not reliably block the runtime's exclusive bind).
    PortHolder holder;
    QVERIFY(holder.hold(kPort));

    ServerStudio studio;
    QVERIFY(openProjectOn(studio, QStringLiteral("HostCtrlC")));
    QSignalSpy conflict(&studio, &ServerStudio::hostPortConflict);
    studio.startServer();
    QTRY_VERIFY_WITH_TIMEOUT(studio.crashed(), kWaitMs);
    QVERIFY(studio.stateText().contains(QStringLiteral("48471")));
    QVERIFY(studio.stateText().contains(QStringLiteral("already in use")));
    QCOMPARE(conflict.count(), 0); // no host runs, so this is a plain bind failure
}

void ServerHostControllerTest::deployGuardComparesRunningPort()
{
    constexpr quint16 kOtherPort = 48472;
    ServerStudio studio;
    ServerHostController controller(&studio);
    QVERIFY(openProjectOn(studio, QStringLiteral("GuardRun")));
    controller.open(); // keeps the status live through the subscription
    studio.startServer();
    QTRY_VERIFY_WITH_TIMEOUT(studio.running(), kWaitMs);
    QCOMPARE(studio.runtimePort(), int(kPort));

    // Another port than the one Studio serves: not refused, the host takes the project.
    QVERIFY(openProjectOn(studio, QStringLiteral("GuardOther"), kOtherPort));
    QSignalSpy notes(&studio, &ServerStudio::notification);
    controller.deployCurrentProject();
    QTRY_COMPARE_WITH_TIMEOUT(controller.projectName(), QStringLiteral("GuardOther"), kWaitMs);
    QTRY_COMPARE_WITH_TIMEOUT(controller.stateText(), QStringLiteral("Running"), kWaitMs);

    // The port Studio serves: refused with a warning naming it; the host keeps its project.
    QVERIFY(openProjectOn(studio, QStringLiteral("GuardSame"), kPort));
    notes.clear();
    controller.deployCurrentProject();
    QCOMPARE(controller.projectName(), QStringLiteral("GuardOther"));
    QVERIFY(!notes.isEmpty());
    QVERIFY(notes.last().at(1).toString().contains(QStringLiteral("48471")));
    studio.stop();
    QTRY_VERIFY_WITH_TIMEOUT(!studio.running() && !studio.busy(), kWaitMs);
    controller.close();
}

void ServerHostControllerTest::firewallCommandContainsRuntimePath()
{
    ServerStudio studio;
    ServerHostController controller(&studio);
    const QString command = controller.firewallCommand();
    QVERIFY(command.startsWith(QStringLiteral("New-NetFirewallRule -DisplayName \"OpcUaManager OPC UA Server\"")));
    QVERIFY(command.contains(QDir::toNativeSeparators(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH)),
                             Qt::CaseInsensitive));
    QVERIFY(command.contains(QStringLiteral("-Profile Domain,Private")));
}

void ServerHostControllerTest::firewallOutputParsing()
{
    using Check = ServerHostController::FirewallCheck;
    const QString program = QStringLiteral("C:\\Apps\\Opc\\OpcUaServerRuntime.exe");
    const auto rule = [&](const QString &enabled, const QString &direction, const QString &action,
                          const QString &path) {
        return QStringLiteral("Rule Name:                            Test\r\n"
                              "----------------------------------------------------------------------\r\n"
                              "Enabled:                              %1\r\n"
                              "Direction:                            %2\r\n"
                              "Profiles:                             Domain,Private\r\n"
                              "Action:                               %3\r\n"
                              "Program:                              %4\r\n\r\n")
            .arg(enabled, direction, action, path);
    };
    const QString other = rule(QStringLiteral("Yes"), QStringLiteral("In"), QStringLiteral("Allow"),
                               QStringLiteral("C:\\Other\\app.exe"));

    // An enabled inbound allow rule (path compared case-insensitively).
    QCOMPARE(ServerHostController::evaluateFirewallOutput(
                 other + rule(QStringLiteral("Yes"), QStringLiteral("In"), QStringLiteral("Allow"),
                              QStringLiteral("c:\\apps\\opc\\opcuaserverruntime.EXE")),
                 program),
             Check::RulePresent);
    // Disabled, outbound or blocking rules do not count.
    QCOMPARE(ServerHostController::evaluateFirewallOutput(
                 other + rule(QStringLiteral("No"), QStringLiteral("In"), QStringLiteral("Allow"), program),
                 program),
             Check::NoRule);
    QCOMPARE(ServerHostController::evaluateFirewallOutput(
                 other + rule(QStringLiteral("Yes"), QStringLiteral("Out"), QStringLiteral("Allow"), program),
                 program),
             Check::NoRule);
    QCOMPARE(ServerHostController::evaluateFirewallOutput(
                 other + rule(QStringLiteral("Yes"), QStringLiteral("In"), QStringLiteral("Block"), program),
                 program),
             Check::NoRule);
    // No rule for the program in an understood listing.
    QCOMPARE(ServerHostController::evaluateFirewallOutput(other, program), Check::NoRule);
    // A localized listing without a match cannot be judged; a localized match counts as present.
    const QString german = QStringLiteral("Regelname:   Test\r\nAktiviert:   Ja\r\nRichtung:   Eingehend\r\n"
                                          "Programm:   C:\\Other\\app.exe\r\n");
    QCOMPARE(ServerHostController::evaluateFirewallOutput(german, program), Check::Unknown);
    QCOMPARE(ServerHostController::evaluateFirewallOutput(german + QStringLiteral("Programm:   ") + program,
                                                          program),
             Check::RulePresent);
    QCOMPARE(ServerHostController::evaluateFirewallOutput(QString(), program), Check::Unknown);
}

void ServerHostControllerTest::warningTextWithoutHost()
{
    const QString slot = QDir(m_dir->path()).filePath(QStringLiteral("slot"));
    QVERIFY(QDir().mkpath(slot));
    ServerHost::SlotState state;
    state.warning = ServerHost::DeployWarning{QStringLiteral("Broken"), QStringLiteral("C:/x.uaserver"),
                                              QStringLiteral("port in use"),
                                              QDateTime::currentDateTimeUtc()};
    QString error;
    QVERIFY2(ServerHost::saveSlotState(slot, state, &error), qPrintable(error));

    ServerStudio studio;
    ServerHostController controller(&studio);
    controller.open();
    QVERIFY(!controller.hostRunning());
    const QString text = controller.warningText();
    controller.close();
    QVERIFY2(text.contains(QStringLiteral("Broken")) && text.contains(QStringLiteral("port in use")),
             qPrintable(text));
    QVERIFY2(!text.contains(QStringLiteral("Running the previous project")), qPrintable(text));
}

QTEST_GUILESS_MAIN(ServerHostControllerTest)

#include "tst_serverhostcontroller.moc"
