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
     * \param environment Environment of the process.
     */
    bool start(const QStringList &arguments,
               const QProcessEnvironment &environment = QProcessEnvironment::systemEnvironment())
    {
        QStringList all = QStringList{QStringLiteral("mcp")} + arguments;
        // Keep the log out of the user's log directory.
        if (!arguments.contains(QStringLiteral("--log")))
            all << QStringLiteral("--log") << m_logDir.filePath(QStringLiteral("mcp.log"));
        m_process.setProcessEnvironment(environment);
        m_process.start(QStringLiteral(OPCUA_CLI_PATH), all);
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

    QTemporaryDir m_logDir;        //!< Log directory of a process started without --log.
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

    /*! A 2025-06-18 session: connect, find, describe_type, decoded read, disconnect. */
    void legacySession();
    /*! A 2026-07-28 session: server/discover, then tools/call with _meta gets resultType. */
    void revision20260728Session();
    /*! connect to a server that is not in the profiles file is refused. */
    void unknownServerRefused();
    /*! An unreadable profiles file ends mcp with exit code 2, the reason on stderr and nothing on stdout. */
    void startupErrorKeepsStdoutEmpty();
    /*! A profile password never reaches stdout, stderr or the log; the log names the tools called. */
    void secretsNeverOnStdoutOrLog();
    /*! A cancelled index gets no response; the server keeps answering. */
    void cancelFind();
    /*! A server remembered in one process is a profile of the next one. */
    void rememberedServerUsableInNewProcess();

private:
    /*! Writes the profiles of the live fixture (port 48470) and returns the file. */
    QString liveProfiles();
    /*! Calls \a tool with \a arguments as request \a id and returns the response (30 s timeout). */
    static QJsonObject callTool(McpProcess &mcp, int id, const QString &tool, const QJsonObject &arguments,
                                const QJsonObject &meta = {});
    /*! Sends initialize with \a version as request 1 and initialized. */
    static bool initialize(McpProcess &mcp, const QString &version = QStringLiteral("2025-06-18"));

    /*! Returns the arguments that keep the test away from the user's servers.json. */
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
        // connect can store a profile and discover scans the network: clients should ask first.
        QCOMPARE(tool.toObject().value(QStringLiteral("annotations")).toObject()
                     .value(QStringLiteral("readOnlyHint")).toBool(),
                 names.last() != QLatin1String("connect") && names.last() != QLatin1String("discover"));
    }
    for (const char *expected : {"servers", "discover", "connect", "snapshot_open", "find", "describe_type", "read", "export"})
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
    // The find really went through the direct open62541 Browse, whose log stays off stdout.
    QVERIFY2(mcp.standardError().contains("direct browse session open"), mcp.standardError().right(3000).constData());
}

namespace {

//! Port of the live fixture of the end-to-end sessions.
constexpr UA_UInt16 kLivePort = 48470;
//! Environment variable of the "locked" profile's password.
const QByteArray kPasswordVariable = "M4_MCP_TEST_PW";
//! The password; it must never appear anywhere.
const QByteArray kPassword = "mcp-pw-4e1b7c-never-shown";

/*!
 * \internal
 * \brief Returns the structured result of a tools/call response.
 * \param response The JSON-RPC response.
 */
QJsonObject structured(const QJsonObject &response)
{
    return response.value(QStringLiteral("result")).toObject().value(QStringLiteral("structuredContent")).toObject();
}

/*!
 * \internal
 * \brief Returns whether a tools/call response is a tool error.
 * \param response The JSON-RPC response.
 */
bool isError(const QJsonObject &response)
{
    return response.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool(true);
}

} // namespace

QString McpTest::liveProfiles()
{
    const QString path = m_dir.filePath(QStringLiteral("e2e-servers.json"));
    const QString endpoint = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kLivePort);
    const QJsonArray servers{
        QJsonObject{{QStringLiteral("name"), QStringLiteral("fixture")},
                    {QStringLiteral("endpoint"), endpoint},
                    {QStringLiteral("role"), QStringLiteral("test-plc")},
                    {QStringLiteral("root"), kRoot}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("locked")},
                    {QStringLiteral("endpoint"), endpoint},
                    {QStringLiteral("role"), QStringLiteral("test-plc")},
                    {QStringLiteral("auth"), QStringLiteral("username")},
                    {QStringLiteral("user"), QStringLiteral("hmi")},
                    {QStringLiteral("passwordEnv"), QString::fromLatin1(kPasswordVariable)}}};
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        file.write(QJsonDocument(QJsonObject{{QStringLiteral("servers"), servers}}).toJson());
    return path;
}

QJsonObject McpTest::callTool(McpProcess &mcp, int id, const QString &tool, const QJsonObject &arguments,
                              const QJsonObject &meta)
{
    QJsonObject params{{QStringLiteral("name"), tool}, {QStringLiteral("arguments"), arguments}};
    if (!meta.isEmpty())
        params.insert(QStringLiteral("_meta"), meta);
    mcp.send(request(id, QStringLiteral("tools/call"), params));
    return mcp.waitFor(id, 30000);
}

bool McpTest::initialize(McpProcess &mcp, const QString &version)
{
    mcp.send(request(1, QStringLiteral("initialize"),
                     {{QStringLiteral("protocolVersion"), version},
                      {QStringLiteral("capabilities"), QJsonObject()},
                      {QStringLiteral("clientInfo"),
                       QJsonObject{{QStringLiteral("name"), QStringLiteral("tst_mcp")},
                                   {QStringLiteral("version"), QStringLiteral("1")}}}}));
    if (mcp.waitFor(1).isEmpty())
        return false;
    mcp.send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
              {QStringLiteral("method"), QStringLiteral("notifications/initialized")}});
    return true;
}

void McpTest::legacySession()
{
    PlcFixture fixture(kLivePort);
    QVERIFY(fixture.start());
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), liveProfiles()}));
    QVERIFY(initialize(mcp));

    const QJsonObject connected = callTool(mcp, 2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QVERIFY2(!isError(connected), QJsonDocument(connected).toJson().constData());
    QVERIFY(structured(connected).value(QStringLiteral("operationLimits")).toObject().contains(QStringLiteral("MaxNodesPerRead")));

    const QJsonObject found = callTool(mcp, 3, QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Panel*")}});
    QVERIFY2(!isError(found), QJsonDocument(found).toJson().constData());
    QStringList ids;
    for (const QJsonValue &match : structured(found).value(QStringLiteral("matches")).toArray())
        ids.append(match.toObject().value(QStringLiteral("nodeId")).toString());
    QVERIFY2(ids.contains(kPanel), qPrintable(ids.join(QLatin1Char(','))));

    const QJsonObject type = callTool(mcp, 4, QStringLiteral("describe_type"), {{QStringLiteral("type"), QStringLiteral("ST_Panel")}});
    QVERIFY2(!isError(type), QJsonDocument(type).toJson().constData());
    QCOMPARE(structured(type).value(QStringLiteral("name")).toString(), QStringLiteral("ST_Panel"));
    QVERIFY(structured(type).value(QStringLiteral("layout")).toObject().value(QStringLiteral("verified")).toBool());

    const QJsonObject read = callTool(mcp, 5, QStringLiteral("read"), {{QStringLiteral("nodes"), QJsonArray{QStringLiteral("/Panel")}}});
    QVERIFY2(!isError(read), QJsonDocument(read).toJson().constData());
    const QJsonObject decoded = structured(read).value(QStringLiteral("values")).toArray().first().toObject()
                                    .value(QStringLiteral("decoded")).toObject();
    QCOMPARE(decoded.value(QStringLiteral("xOn")).toBool(), true);
    QCOMPARE(decoded.value(QStringLiteral("stInner")).toObject().value(QStringLiteral("iValue")).toInt(), 7);

    const QJsonObject closed = callTool(mcp, 6, QStringLiteral("disconnect"), {{QStringLiteral("source"), QStringLiteral("fixture")}});
    QVERIFY2(!isError(closed), QJsonDocument(closed).toJson().constData());
    QCOMPARE(mcp.closeAndWait(10000), 0);
}

void McpTest::revision20260728Session()
{
    PlcFixture fixture(kLivePort);
    QVERIFY(fixture.start());
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), liveProfiles()}));
    const QJsonObject meta{{QStringLiteral("io.modelcontextprotocol/protocolVersion"), QStringLiteral("2026-07-28")},
                           {QStringLiteral("io.modelcontextprotocol/clientCapabilities"), QJsonObject()}};
    mcp.send(request(1, QStringLiteral("server/discover"), {{QStringLiteral("_meta"), meta}}));
    const QJsonObject discovered = mcp.waitFor(1);
    QCOMPARE(discovered.value(QStringLiteral("result")).toObject().value(QStringLiteral("resultType")).toString(),
             QStringLiteral("complete"));

    const QJsonObject connected =
        callTool(mcp, 2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}}, meta);
    QVERIFY2(!isError(connected), QJsonDocument(connected).toJson().constData());
    const QJsonObject found =
        callTool(mcp, 3, QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("Count")}}, meta);
    QVERIFY2(!isError(found), QJsonDocument(found).toJson().constData());
    QCOMPARE(found.value(QStringLiteral("result")).toObject().value(QStringLiteral("resultType")).toString(),
             QStringLiteral("complete"));
    QCOMPARE(structured(found).value(QStringLiteral("matches")).toArray().first().toObject()
                 .value(QStringLiteral("nodeId")).toString(),
             kCount);
    QCOMPARE(mcp.closeAndWait(10000), 0);
}

void McpTest::unknownServerRefused()
{
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), liveProfiles()}));
    QVERIFY(initialize(mcp));
    const QJsonObject refused = callTool(mcp, 2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("other")}});
    QVERIFY(isError(refused));
    const QByteArray text = QJsonDocument(refused).toJson();
    QVERIFY2(text.contains("unknown server"), text.constData());
    QVERIFY2(text.contains("profiles file"), text.constData());
    QCOMPARE(mcp.closeAndWait(10000), 0);
}

void McpTest::startupErrorKeepsStdoutEmpty()
{
    const QString path = m_dir.filePath(QStringLiteral("broken-servers.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("{ not json");
    file.close();
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), path}));
    QCOMPARE(mcp.closeAndWait(10000), 2);
    QVERIFY2(mcp.lines().isEmpty(), mcp.lines().join('\n').constData());
    QVERIFY2(mcp.standardError().contains("broken-servers.json"), mcp.standardError().constData());
}

void McpTest::secretsNeverOnStdoutOrLog()
{
    PlcFixture fixture(kLivePort);
    fixture.setLogin("hmi", kPassword);
    QVERIFY(fixture.start());
    const QString log = m_dir.filePath(QStringLiteral("secrets.log"));
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QString::fromLatin1(kPasswordVariable), QString::fromLatin1(kPassword));
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), liveProfiles(), QStringLiteral("--log"), log}, environment));
    QVERIFY(initialize(mcp));
    // The fixture accepts the profile's user name login, so the password is really sent.
    const QJsonObject locked = callTool(mcp, 2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("locked")}});
    QVERIFY2(!isError(locked), QJsonDocument(locked).toJson().constData());
    const QJsonObject servers = callTool(mcp, 3, QStringLiteral("servers"), {});
    QVERIFY(!servers.isEmpty());
    const QJsonObject connected = callTool(mcp, 4, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QVERIFY2(!isError(connected), QJsonDocument(connected).toJson().constData());
    const QJsonObject found = callTool(mcp, 5, QStringLiteral("find"),
                                       {{QStringLiteral("pattern"), QStringLiteral("Count")},
                                        {QStringLiteral("source"), QStringLiteral("locked")}});
    QVERIFY2(!isError(found), QJsonDocument(found).toJson().constData());
    // Two live sessions are open; the process still exits cleanly.
    const int exitCode = mcp.closeAndWait(10000);
    QVERIFY2(exitCode == 0, mcp.standardError().right(3000).constData());

    for (const QByteArray &line : mcp.lines())
        QVERIFY2(!line.contains(kPassword), line.constData());
    QVERIFY(!mcp.standardError().contains(kPassword));
    QFile file(log);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray logged = file.readAll();
    QVERIFY(!logged.contains(kPassword));
    QVERIFY2(logged.contains("call connect"), logged.right(2000).constData());
    QVERIFY2(logged.contains("call find"), logged.right(2000).constData());
}

void McpTest::cancelFind()
{
    PlcFixture fixture(kLivePort);
    QVERIFY(fixture.start());
    McpProcess mcp;
    QVERIFY(mcp.start({QStringLiteral("--config"), liveProfiles()}));
    QVERIFY(initialize(mcp));
    QVERIFY(!isError(callTool(mcp, 2, QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}})));
    // A hanging server keeps the index running until it is cancelled.
    fixture.setPaused(true);
    mcp.send(request(3, QStringLiteral("tools/call"),
                     {{QStringLiteral("name"), QStringLiteral("index")},
                      {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("maxNodes"), 200000}}}}));
    const QJsonObject early = mcp.waitFor(3, 500);
    QVERIFY2(early.isEmpty(), QJsonDocument(early).toJson().constData());
    mcp.send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
              {QStringLiteral("method"), QStringLiteral("notifications/cancelled")},
              {QStringLiteral("params"), QJsonObject{{QStringLiteral("requestId"), 3},
                                                     {QStringLiteral("reason"), QStringLiteral("test")}}}});
    QTest::qWait(500);
    fixture.setPaused(false);
    QVERIFY(mcp.waitFor(3, 2000).isEmpty());
    mcp.send(request(4, QStringLiteral("ping")));
    QVERIFY(!mcp.waitFor(4).isEmpty());
    const QJsonObject found = callTool(mcp, 5, QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("Count")}});
    QVERIFY2(!isError(found), QJsonDocument(found).toJson().constData());
    QVERIFY(mcp.waitFor(3, 100).isEmpty());
    QCOMPARE(mcp.closeAndWait(10000), 0);
}

void McpTest::rememberedServerUsableInNewProcess()
{
    PlcFixture fixture(kLivePort);
    QVERIFY(fixture.start());
    const QStringList arguments{QStringLiteral("--config"), m_dir.filePath(QStringLiteral("remember-servers.json"))};
    {
        McpProcess mcp;
        QVERIFY(mcp.start(arguments));
        QVERIFY(initialize(mcp));
        const QJsonObject found = callTool(mcp, 2, QStringLiteral("discover"),
                                           {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                                            {QStringLiteral("ports"), QString::number(kLivePort)}});
        QVERIFY2(!isError(found), QJsonDocument(found).toJson().constData());
        const QJsonObject connected = callTool(mcp, 3, QStringLiteral("connect"),
                                               {{QStringLiteral("candidate"), 1},
                                                {QStringLiteral("name"), QStringLiteral("fx")},
                                                {QStringLiteral("remember"), true}});
        QVERIFY2(!isError(connected), QJsonDocument(connected).toJson().constData());
        QCOMPARE(mcp.closeAndWait(10000), 0);
    }
    McpProcess mcp;
    QVERIFY(mcp.start(arguments));
    QVERIFY(initialize(mcp));
    const QJsonObject connected = callTool(mcp, 2, QStringLiteral("connect"),
                                           {{QStringLiteral("server"), QStringLiteral("fx")}});
    QVERIFY2(!isError(connected), QJsonDocument(connected).toJson().constData());
    QCOMPARE(mcp.closeAndWait(10000), 0);
}

QTEST_GUILESS_MAIN(McpTest)

#include "tst_mcp.moc"
