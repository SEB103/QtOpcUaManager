// Integration test of "opcuamanager-cli mcp": the MCP server over stdio,
// driven by a scripted client through QProcess.

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "plcfixture.h"

#ifndef OPCUA_CLI_PATH
#define OPCUA_CLI_PATH ""
#endif

namespace {

/*!
 * \internal
 * \brief A running "opcuamanager-cli mcp" process with a line-oriented client.
 */
class McpProcess
{
public:
    /*!
     * \brief Starts the server with \a arguments after "mcp".
     * \param arguments Further arguments, e.g. --config and --log.
     */
    bool start(const QStringList &arguments)
    {
        m_process.start(QStringLiteral(OPCUA_CLI_PATH), QStringList{QStringLiteral("mcp")} + arguments);
        return m_process.waitForStarted(5000);
    }

    /*!
     * \brief Sends \a message as one line.
     * \param message The JSON-RPC message.
     */
    void send(const QJsonObject &message)
    {
        m_process.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
    }

    /*!
     * \brief Returns the response to request \a id, waiting up to \a timeoutMs.
     * \param id The request id.
     * \param timeoutMs Time to wait.
     */
    QJsonObject waitFor(int id, int timeoutMs = 30000)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            readLines();
            for (const QJsonObject &message : std::as_const(m_messages)) {
                if (message.value(QStringLiteral("id")).toInt(-1) == id)
                    return message;
            }
            m_process.waitForReadyRead(100);
        }
        return {};
    }

    /*!
     * \brief Closes stdin and waits up to \a timeoutMs for the exit; returns the exit code or -1.
     * \param timeoutMs Time to wait.
     */
    int closeAndWait(int timeoutMs)
    {
        m_process.closeWriteChannel();
        if (!m_process.waitForFinished(timeoutMs)) {
            m_process.kill();
            m_process.waitForFinished(5000);
            return -1;
        }
        readLines();
        m_stderr += m_process.readAllStandardError();
        return m_process.exitStatus() == QProcess::NormalExit ? m_process.exitCode() : -1;
    }

    /*! \brief Returns every stdout line received so far. */
    QList<QByteArray> lines() const { return m_lines; }
    /*! \brief Returns stderr received so far (complete after closeAndWait()). */
    QByteArray standardError() const { return m_stderr; }

private:
    /*!
     * \brief Splits received stdout into lines and parses them.
     */
    void readLines()
    {
        m_buffer += m_process.readAllStandardOutput();
        qsizetype end = m_buffer.indexOf('\n');
        while (end >= 0) {
            const QByteArray line = m_buffer.left(end);
            m_buffer.remove(0, end + 1);
            m_lines.append(line);
            m_messages.append(QJsonDocument::fromJson(line).object());
            end = m_buffer.indexOf('\n');
        }
    }

    QProcess m_process;            //!< The server process.
    QByteArray m_buffer;           //!< stdout not yet split into lines.
    QByteArray m_stderr;           //!< stderr of the process.
    QList<QByteArray> m_lines;     //!< Every stdout line.
    QList<QJsonObject> m_messages; //!< Every stdout line parsed.
};

/*!
 * \internal
 * \brief Returns a JSON-RPC request \a method with \a id and \a params.
 * \param id The request id.
 * \param method The method.
 * \param params The parameters; omitted when empty.
 */
QJsonObject request(int id, const QString &method, const QJsonObject &params = {})
{
    QJsonObject object{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("method"), method}};
    if (!params.isEmpty())
        object.insert(QStringLiteral("params"), params);
    return object;
}

} // namespace

/*! Verifies the MCP server over stdio. */
class McpTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Skips when the CLI is not built. */
    void initTestCase();
    /*! initialize, initialized and tools/list get their answers in order. */
    void handshakeAndToolsList();
    /*! The server exits with 0 when stdin closes. */
    void exitsOnEndOfInput();
    /*! stdout carries only JSON-RPC; log lines go to stderr and the log file. */
    void stdoutIsOnlyJsonRpc();
    /*! stdout stays JSON-RPC only while a live find browses the fixture server directly. */
    void stdoutCleanDuringDirectBrowse();

private:
    /** Returns the arguments that keep the test away from the user's servers.json. */
    QStringList isolatedArguments() const;

    QTemporaryDir m_dir; //!< Holds the profiles file and logs.
};

void McpTest::initTestCase()
{
    if (!QFileInfo::exists(QStringLiteral(OPCUA_CLI_PATH)))
        QSKIP("opcuamanager-cli executable is not available.");
    QVERIFY(m_dir.isValid());
}

QStringList McpTest::isolatedArguments() const
{
    return {QStringLiteral("--config"), m_dir.filePath(QStringLiteral("servers.json"))};
}

void McpTest::handshakeAndToolsList()
{
    McpProcess mcp;
    QVERIFY(mcp.start(isolatedArguments()));
    mcp.send(request(1, QStringLiteral("initialize"),
                     {{QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18")},
                      {QStringLiteral("capabilities"), QJsonObject()},
                      {QStringLiteral("clientInfo"),
                       QJsonObject{{QStringLiteral("name"), QStringLiteral("tst_mcp")},
                                   {QStringLiteral("version"), QStringLiteral("1")}}}}));
    const QJsonObject initialized = mcp.waitFor(1);
    QCOMPARE(initialized.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("protocolVersion")).toString(),
             QStringLiteral("2025-06-18"));
    mcp.send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
              {QStringLiteral("method"), QStringLiteral("notifications/initialized")}});
    mcp.send(request(2, QStringLiteral("tools/list")));
    const QJsonObject list = mcp.waitFor(2);
    const QJsonArray tools = list.value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
    QStringList names;
    for (const QJsonValue &tool : tools) {
        names.append(tool.toObject().value(QStringLiteral("name")).toString());
        QVERIFY(tool.toObject().value(QStringLiteral("annotations")).toObject()
                    .value(QStringLiteral("readOnlyHint")).toBool());
    }
    for (const char *expected : {"servers", "snapshot_open", "find", "describe_type", "read", "export"})
        QVERIFY2(names.contains(QLatin1String(expected)), expected);
    QCOMPARE(mcp.closeAndWait(5000), 0);
}

void McpTest::exitsOnEndOfInput()
{
    McpProcess mcp;
    QVERIFY(mcp.start(isolatedArguments()));
    QElapsedTimer timer;
    timer.start();
    QCOMPARE(mcp.closeAndWait(5000), 0);
    QVERIFY(timer.elapsed() < 5000);
}

void McpTest::stdoutIsOnlyJsonRpc()
{
    const QString log = m_dir.filePath(QStringLiteral("mcp.log"));
    McpProcess mcp;
    QVERIFY(mcp.start(isolatedArguments() + QStringList{QStringLiteral("--log"), log}));
    mcp.send(request(1, QStringLiteral("ping")));
    QVERIFY(!mcp.waitFor(1).isEmpty());
    QCOMPARE(mcp.closeAndWait(5000), 0);
    QVERIFY(!mcp.lines().isEmpty());
    for (const QByteArray &line : mcp.lines()) {
        QVERIFY2(!line.endsWith('\r'), line.constData());
        const QJsonDocument document = QJsonDocument::fromJson(line);
        QVERIFY2(document.isObject(), line.constData());
        QCOMPARE(document.object().value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
    }
    QVERIFY2(mcp.standardError().contains("mcp server started"), mcp.standardError().constData());
    QFile file(log);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll().contains("mcp server started"));
}

void McpTest::stdoutCleanDuringDirectBrowse()
{
    constexpr UA_UInt16 port = 48461;
    PlcFixture fixture(port);
    QVERIFY(fixture.start());
    const QString config = m_dir.filePath(QStringLiteral("live-servers.json"));
    QFile file(config);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QJsonObject profile{{QStringLiteral("name"), QStringLiteral("fixture")},
                              {QStringLiteral("endpoint"), QStringLiteral("opc.tcp://127.0.0.1:%1").arg(port)},
                              {QStringLiteral("role"), QStringLiteral("test-plc")},
                              {QStringLiteral("root"), kRoot}};
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("servers"), QJsonArray{profile}}}).toJson());
    file.close();

    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), config}));
    const auto callTool = [&mcp](int id, const QString &name, const QJsonObject &arguments) {
        mcp.send(request(id, QStringLiteral("tools/call"),
                         {{QStringLiteral("name"), name}, {QStringLiteral("arguments"), arguments}}));
        return mcp.waitFor(id, 60000).value(QStringLiteral("result")).toObject();
    };
    mcp.send(request(1, QStringLiteral("initialize"),
                     {{QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18")},
                      {QStringLiteral("capabilities"), QJsonObject()},
                      {QStringLiteral("clientInfo"),
                       QJsonObject{{QStringLiteral("name"), QStringLiteral("tst_mcp")},
                                   {QStringLiteral("version"), QStringLiteral("1")}}}}));
    QVERIFY(!mcp.waitFor(1).isEmpty());
    const QJsonObject connected = callTool(2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QVERIFY2(!connected.value(QStringLiteral("isError")).toBool(), QJsonDocument(connected).toJson().constData());
    const QJsonObject found = callTool(3, QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    QVERIFY2(!found.value(QStringLiteral("isError")).toBool(), QJsonDocument(found).toJson().constData());
    QVERIFY2(QJsonDocument(found).toJson().contains("V_HMI.Count"), QJsonDocument(found).toJson().constData());
    QCOMPARE(mcp.closeAndWait(10000), 0);
    for (const QByteArray &line : mcp.lines()) {
        const QJsonDocument document = QJsonDocument::fromJson(line);
        QVERIFY2(document.isObject(), line.constData());
        QCOMPARE(document.object().value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
    }
}

QTEST_GUILESS_MAIN(McpTest)

#include "tst_mcp.moc"
