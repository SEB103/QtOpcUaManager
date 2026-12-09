// Integration test that the headless OpcUaServerRuntime binds its endpoint
// port exclusively: a second runtime on a busy port must fail with exit code 5,
// and a runtime restarted right after a clean stop must be able to bind again.

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QtTest>

#include <QOpcUaClient>
#include <QOpcUaEndpointDescription>
#include <QOpcUaProvider>

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

/*! Verifies exclusive port binding of the runtime process. */
class RuntimePortTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A second runtime on a port already in use exits with code 5 and reports the endpoint error. */
    void secondRuntimeOnBusyPortExitsWith5();

    /*! A runtime restarted immediately after a clean stop (with a past client connection) binds again. */
    void restartOnSamePortAfterStopBinds();

    /*! A foreign listener on the port (dual-stack or IPv4 only) makes the runtime exit with code 5. */
    void foreignListenerBlocksRuntime_data();
    void foreignListenerBlocksRuntime();

private:
    /*! Starts a runtime on kPort in \a process; returns whether the process started. */
    bool startRuntime(QProcess &process);

    /*! Reads output of \a process until \a marker appears or \a timeoutMs elapses. */
    bool waitForOutput(QProcess &process, const QString &marker, int timeoutMs, QString &output);

    /*! Stops a running \a process via STOP, killing it if it does not finish. */
    void stopRuntime(QProcess &process);

    /*! Port used by every runtime in this test. */
    static constexpr quint16 kPort = 48431;
};

bool RuntimePortTest::startRuntime(QProcess &process)
{
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH),
                  {QStringLiteral("--port"), QString::number(kPort)},
                  QIODevice::ReadWrite | QIODevice::Text);
    return process.waitForStarted(5000);
}

bool RuntimePortTest::waitForOutput(QProcess &process, const QString &marker, int timeoutMs,
                                    QString &output)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (process.waitForReadyRead(200))
            output += QString::fromUtf8(process.readAllStandardOutput());
        if (output.contains(marker))
            return true;
        if (process.state() == QProcess::NotRunning) {
            output += QString::fromUtf8(process.readAllStandardOutput());
            return output.contains(marker);
        }
    }
    return false;
}

void RuntimePortTest::stopRuntime(QProcess &process)
{
    if (process.state() == QProcess::NotRunning)
        return;
    process.write("STOP\n");
    process.closeWriteChannel();
    if (!process.waitForFinished(5000)) {
        process.kill();
        process.waitForFinished(2000);
    }
}

void RuntimePortTest::secondRuntimeOnBusyPortExitsWith5()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");

    QProcess a;
    QProcess b;
    QString outA;
    QString outB;
    QVERIFY(startRuntime(a));
    QVERIFY2(waitForOutput(a, QStringLiteral("READY endpoint="), 10000, outA),
             qPrintable(outA));

    QVERIFY(startRuntime(b));
    QVERIFY(b.waitForFinished(10000));
    outB += QString::fromUtf8(b.readAllStandardOutput());
    QCOMPARE(b.exitCode(), 5);
    QVERIFY2(outB.contains(QStringLiteral("ERROR failed to start the endpoint on port 48431")),
             qPrintable(outB));
    QVERIFY(!outB.contains(QStringLiteral("READY")));

    QCOMPARE(a.state(), QProcess::Running);
    stopRuntime(a);
}

void RuntimePortTest::restartOnSamePortAfterStopBinds()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");

    QOpcUaProvider provider;
    if (!provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");

    QProcess a;
    QString outA;
    QVERIFY(startRuntime(a));
    QVERIFY2(waitForOutput(a, QStringLiteral("READY endpoint="), 10000, outA),
             qPrintable(outA));

    // Establish and tear down a real TCP connection so the port has lingering socket state.
    {
        QOpcUaClient *client = provider.createClient(QStringLiteral("open62541"));
        QVERIFY(client);
        const QUrl url(QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort));
        QSignalSpy endpointsSpy(client, &QOpcUaClient::endpointsRequestFinished);
        client->requestEndpoints(url);
        QVERIFY(endpointsSpy.wait(10000));
        const auto endpoints =
            endpointsSpy.takeFirst().at(0).value<QList<QOpcUaEndpointDescription>>();
        QVERIFY(!endpoints.isEmpty());
        QSignalSpy connectedSpy(client, &QOpcUaClient::connected);
        client->connectToEndpoint(endpoints.first());
        QVERIFY(connectedSpy.wait(10000));
        QSignalSpy disconnectedSpy(client, &QOpcUaClient::disconnected);
        client->disconnectFromEndpoint();
        QVERIFY(disconnectedSpy.wait(5000));
        delete client;
    }

    a.write("STOP\n");
    a.closeWriteChannel();
    QVERIFY2(waitForOutput(a, QStringLiteral("STOPPED"), 10000, outA), qPrintable(outA));
    QVERIFY(a.waitForFinished(5000));

    QProcess a2;
    QString outA2;
    QVERIFY(startRuntime(a2));
    const bool ready = waitForOutput(a2, QStringLiteral("READY endpoint="), 10000, outA2);
    QVERIFY2(ready, qPrintable(outA2));
    stopRuntime(a2);
}

void RuntimePortTest::foreignListenerBlocksRuntime_data()
{
    QTest::addColumn<QHostAddress>("address");
    QTest::newRow("dual-stack") << QHostAddress(QHostAddress::Any);
    QTest::newRow("IPv4 only") << QHostAddress(QHostAddress::AnyIPv4);
}

void RuntimePortTest::foreignListenerBlocksRuntime()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    QFETCH(QHostAddress, address);

    QTcpServer listener;
    QVERIFY2(listener.listen(address, kPort), qPrintable(listener.errorString()));

    QProcess runtime;
    QString output;
    QVERIFY(startRuntime(runtime));
    if (!runtime.waitForFinished(10000)) {
        stopRuntime(runtime);
        QFAIL("the runtime started although another listener holds the port");
    }
    output += QString::fromUtf8(runtime.readAllStandardOutput());
    QCOMPARE(runtime.exitCode(), 5);
    QVERIFY2(output.contains(QStringLiteral("ERROR failed to start the endpoint on port 48431")),
             qPrintable(output));
    QVERIFY(!output.contains(QStringLiteral("READY")));
}

QTEST_GUILESS_MAIN(RuntimePortTest)

#include "tst_runtimeport.moc"
