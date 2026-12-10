// Unit test for the agent's tool set over snapshot sources, driven through an
// in-process MCP server: source selection, limits, asynchronous loading and
// the file policy of writing tools.

#include <QtTest>

#include <QJsonDocument>
#include <QTemporaryDir>

#include "agent/agenttools.h"
#include "agent/mcpserver.h"
#include "core/apppaths.h"
#include "core/networkscanresult.h"
#include "twintestdocument.h"

using namespace Agent;
using namespace TwinTest;

namespace {

QStringList g_log; //!< Lines captured by captureLog().

/*!
 * \internal
 * \brief Keeps \a message for the secret checks.
 * \param message Message text.
 */
void captureLog(QtMsgType, const QMessageLogContext &, const QString &message)
{
    g_log.append(message);
}

const QString kV = QStringLiteral("ns=2;s=|var|PLC 1.App.V");
const QString kCount = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Count");
const QString kS = QStringLiteral("ns=2;s=|var|PLC 1.App.V.S");
const QString kSType = QStringLiteral("ns=1;s=|type|PLC 1.Application.ST_S");
const QString kSEncoding = QStringLiteral("ns=1;i=5001");
const QString kCreated = QStringLiteral("2026-12-03T10:00:00.000Z");

/*!
 * \internal
 * \brief Returns a small CODESYS-like snapshot document.
 *
 * V holds Count (Int32 5) and S of structure ST_S {a Boolean, b Int16}
 * whose captured body verifies the layout.
 */
QJsonObject smallDocument()
{
    QJsonObject root{{QStringLiteral("nodeId"), kV},
                     {QStringLiteral("browseName"),
                      QJsonObject{{QStringLiteral("namespaceIndex"), 2}, {QStringLiteral("name"), QStringLiteral("V")}}},
                     {QStringLiteral("displayName"), QStringLiteral("V")},
                     {QStringLiteral("nodeClass"), QStringLiteral("Object")}};
    QJsonObject document = TwinTest::document(
        {root,
         variable(kCount, kV, QStringLiteral("Count"), QStringLiteral("ns=0;i=6"), 0,
                  value(5, QStringLiteral("Int32"))),
         variable(kS, kV, QStringLiteral("S"), kSType, 1, body(QByteArray::fromHex("01" "0500"), kSEncoding)),
         variable(kS + QStringLiteral(".a"), kS, QStringLiteral("a"), QStringLiteral("ns=0;i=1"), 0,
                  value(true, QStringLiteral("Boolean"))),
         variable(kS + QStringLiteral(".b"), kS, QStringLiteral("b"), QStringLiteral("ns=0;i=4"), 1,
                  value(5, QStringLiteral("Int16")))},
        {dataType(QStringLiteral("ns=0;i=1"), QStringLiteral("Boolean"), QStringLiteral("Boolean")),
         dataType(QStringLiteral("ns=0;i=4"), QStringLiteral("Int16"), QStringLiteral("Int16")),
         dataType(QStringLiteral("ns=0;i=6"), QStringLiteral("Int32"), QStringLiteral("Int32")),
         dataType(kSType, QStringLiteral("ST_S"), QStringLiteral("Structure"), {QStringLiteral("ns=0;i=22")},
                  kS, kSEncoding)});
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootNodeId"), kV);
    document.insert(QStringLiteral("scope"), scope);
    document.insert(QStringLiteral("created"), kCreated);
    return document;
}

/*!
 * \internal
 * \brief Returns a snapshot document with \a count Int32 variables below V.
 * \param count Number of variables.
 */
QJsonObject largeDocument(int count)
{
    QJsonArray nodes{QJsonObject{{QStringLiteral("nodeId"), kV},
                                 {QStringLiteral("browseName"),
                                  QJsonObject{{QStringLiteral("namespaceIndex"), 2},
                                              {QStringLiteral("name"), QStringLiteral("V")}}},
                                 {QStringLiteral("nodeClass"), QStringLiteral("Object")}}};
    for (int i = 0; i < count; ++i) {
        nodes.append(variable(kV + QStringLiteral(".n%1").arg(i), kV, QStringLiteral("n%1").arg(i),
                              QStringLiteral("ns=0;i=6"), i, value(i, QStringLiteral("Int32"))));
    }
    QJsonObject document = TwinTest::document(
        nodes, {dataType(QStringLiteral("ns=0;i=6"), QStringLiteral("Int32"), QStringLiteral("Int32"))});
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootNodeId"), kV);
    document.insert(QStringLiteral("scope"), scope);
    return document;
}

/*!
 * \internal
 * \brief Writes \a document to \a path.
 * \param path Target file.
 * \param document Snapshot document.
 */
bool writeDocument(const QString &path, const QJsonObject &document)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly)
           && file.write(QJsonDocument(document).toJson(QJsonDocument::Compact)) > 0;
}

} // namespace

/*! Verifies AgentTools over snapshot sources through an in-process McpServer. */
class AgentToolsTest : public QObject
{
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    /*! snapshot_open loads a file; find returns the node with the snapshot's coverage. */
    void snapshotOpenThenFind();
    /*! A snapshot whose scope root was not captured (Objects scope) is still searchable from the root. */
    void snapshotWithoutRootNodeIsSearchable();
    /*! With one open source the source argument may be omitted. */
    void sourceOptionalWithOneSource();
    /*! With two open sources the source argument is required. */
    void sourceRequiredWithTwo();
    /*! describe_type reports fields and the verified layout. */
    void describeTypeThroughTool();
    /*! read returns the captured values with their time and decoded structures. */
    void readReturnsCapturedValues();
    /*! read of more than 100 nodes is refused naming the limit. */
    void readOverLimitIsError();
    /*! browse deeper than 3 levels is refused naming the limit. */
    void depthOverLimitIsError();
    /*! A ping sent while a large snapshot loads is answered first. */
    void snapshotOpenIsAsynchronous();
    /*! export is not offered by snapshot sources. */
    void exportRefusedForSnapshot();
    /*! Writing tools resolve file names under the data directory or writeDirs only. */
    void writePathPolicy();
    /*! An absolute path in the data directory but outside exports/ is refused. */
    void writePathRefusesDataDirOutsideExports();
    /*! servers lists the profiles without password values. */
    void serversListsProfilesWithoutSecrets();
    /*! Clients see the discover tool with its optional arguments. */
    void toolListHasDiscover();
    /*! A scan of more than 4096 address/port pairs is refused before it starts. */
    void discoverRejectsOversizedRange();
    /*! A range or port list that cannot be parsed is refused. */
    void discoverRejectsBadInput();
    /*! connect needs exactly one of server, candidate and endpoint. */
    void connectNeedsExactlyOneTarget();
    /*! An endpoint or number no discovery returned is refused with a hint. */
    void connectRefusesUndiscovered();
    /*! A discovered server without anonymous login is not connected to. */
    void connectLoginRequiredWithoutAnonymous();
    /*! The name of a profile cannot be given to a discovered server. */
    void connectNameCollidesWithProfile();
    /*! Only the known security modes are accepted. */
    void connectRejectsUnknownSecurityMode();
    /*! A discovered server connects anonymously, unsecured only when it offers that. */
    void transientProfileDefaults();
    /*! remember and login arguments are refused unless they belong together. */
    void connectChecksRememberArguments();
    /*! Only environment variables meant for OPC UA passwords can be named by the agent. */
    void connectRefusesForeignPasswordVariable();
    /*! The password variable of one server is not sent to another one. */
    void connectRefusesPasswordVariableOfOtherServer();
    /*! An argument connect does not have, such as a password, is refused. */
    void connectRefusesUnknownArgument();
    /*! A password passed by mistake does not reach the log. */
    void misplacedPasswordIsNotLogged();
    /*! The hint for an unknown endpoint names its port; a host name is no range. */
    void undiscoveredHintIsUsable();
    /*! A security policy without a mode asks for a secured session. */
    void policyImpliesSecuredMode();
    /*! The refusal of a server that needs a login names its profile. */
    void loginRequiredNamesProfile();

private:
    /*!
     * \brief Sends a tools/call request and waits for its response.
     * \param tool Tool name.
     * \param arguments Tool arguments.
     * \return The result object of the response.
     */
    QJsonObject callTool(const QString &tool, const QJsonObject &arguments = {});
    /*!
     * \brief Returns the structuredContent of a call that must succeed.
     * \param tool Tool name.
     * \param arguments Tool arguments.
     */
    QJsonObject ok(const QString &tool, const QJsonObject &arguments = {});
    /*!
     * \brief Returns the response with \a id among the lines sent so far, or an empty object.
     * \param id JSON-RPC id.
     */
    QJsonObject responseTo(int id) const;
    /*!
     * \brief Writes the small snapshot as \a fileName in the temporary directory.
     * \param fileName File name.
     * \return The file's path.
     */
    QString smallSnapshot(const QString &fileName);
    /*!
     * \brief Makes one server at 10.9.0.1:4840 the only discovered candidate.
     * \param auth Its user token types, as the scanner reports them.
     */
    void discovered(const QString &auth);
    /*!
     * \brief Checks that connect with \a arguments fails with \a error.
     * \param arguments Arguments of connect.
     * \param error Expected error.
     * \param detail Text the answer must contain.
     */
    void connectFails(const QJsonObject &arguments, const QByteArray &error, const QByteArray &detail = {});

    QTemporaryDir m_dir;                         //!< Snapshot and export files.
    std::unique_ptr<McpServer> m_server;         //!< Protocol under test.
    std::unique_ptr<AgentTools> m_tools;         //!< Tools under test.
    QList<QByteArray> m_lines;                   //!< Every line the server sent.
    int m_nextId = 1;                            //!< Next request id.
};

void AgentToolsTest::init()
{
    QVERIFY(m_dir.isValid());
    m_lines.clear();
    m_server = std::make_unique<McpServer>();
    ProfileSet profiles;
    ServerProfile profile;
    profile.name = QStringLiteral("test-plc");
    profile.endpoint = QStringLiteral("opc.tcp://127.0.0.1:4840");
    profile.auth = QStringLiteral("username");
    profile.user = QStringLiteral("hmi");
    profile.passwordEnv = QStringLiteral("M4_TOOLS_TEST_PW");
    profiles.profiles.append(profile);
    profiles.writeDirs.append(m_dir.path());
    m_tools = std::make_unique<AgentTools>(profiles);
    m_tools->registerTools(m_server.get());
    connect(m_server.get(), &McpServer::messageReady, this,
            [this](const QByteArray &line) { m_lines.append(line); });
}

void AgentToolsTest::cleanup()
{
    m_tools.reset();
    m_server.reset();
}

QJsonObject AgentToolsTest::responseTo(int id) const
{
    for (const QByteArray &line : m_lines) {
        const QJsonObject message = QJsonDocument::fromJson(line).object();
        if (message.value(QStringLiteral("id")).toInt(-1) == id)
            return message;
    }
    return {};
}

QJsonObject AgentToolsTest::callTool(const QString &tool, const QJsonObject &arguments)
{
    const int id = m_nextId++;
    const QJsonObject request{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                              {QStringLiteral("id"), id},
                              {QStringLiteral("method"), QStringLiteral("tools/call")},
                              {QStringLiteral("params"),
                               QJsonObject{{QStringLiteral("name"), tool},
                                           {QStringLiteral("arguments"), arguments}}}};
    m_server->handleLine(QJsonDocument(request).toJson(QJsonDocument::Compact));
    if (!QTest::qWaitFor([&]() { return !responseTo(id).isEmpty(); }, 60000))
        return {};
    return responseTo(id).value(QStringLiteral("result")).toObject();
}

QJsonObject AgentToolsTest::ok(const QString &tool, const QJsonObject &arguments)
{
    const QJsonObject result = callTool(tool, arguments);
    if (result.value(QStringLiteral("isError")).toBool(true)) {
        qWarning().noquote() << tool << "failed:" << QJsonDocument(result).toJson(QJsonDocument::Compact);
        return {};
    }
    return result.value(QStringLiteral("structuredContent")).toObject();
}

QString AgentToolsTest::smallSnapshot(const QString &fileName)
{
    const QString path = m_dir.filePath(fileName);
    if (!QFile::exists(path))
        writeDocument(path, smallDocument());
    return path;
}

void AgentToolsTest::snapshotOpenThenFind()
{
    const QJsonObject opened =
        ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("plc1.uasnapshot.json"))}});
    QCOMPARE(opened.value(QStringLiteral("source")).toString(), QStringLiteral("plc1"));
    QCOMPARE(opened.value(QStringLiteral("counts")).toObject().value(QStringLiteral("nodes")).toInt(), 5);

    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    const QJsonArray matches = found.value(QStringLiteral("matches")).toArray();
    QCOMPARE(matches.size(), 1);
    QCOMPARE(matches.first().toObject().value(QStringLiteral("nodeId")).toString(), kCount);
    const QJsonObject coverage = found.value(QStringLiteral("coverage")).toObject();
    QVERIFY(coverage.value(QStringLiteral("complete")).toBool());
    QCOMPARE(coverage.value(QStringLiteral("searchedNodes")).toInt(), 5);
}

void AgentToolsTest::snapshotWithoutRootNodeIsSearchable()
{
    QJsonObject document = smallDocument();
    QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        if (nodes.at(i).toObject().value(QStringLiteral("nodeId")).toString() == kV) {
            nodes.removeAt(i);
            break;
        }
    }
    // Like an Objects-scope snapshot: a top-level node may carry no parent at all.
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        QJsonObject node = nodes.at(i).toObject();
        if (node.value(QStringLiteral("nodeId")).toString() == kCount) {
            node.remove(QStringLiteral("parentNodeId"));
            nodes.replace(i, node);
        }
    }
    document.insert(QStringLiteral("nodes"), nodes);
    const QString path = m_dir.filePath(QStringLiteral("rootless.uasnapshot.json"));
    QVERIFY(writeDocument(path, document));
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), path}});
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    QCOMPARE(found.value(QStringLiteral("matches")).toArray().size(), 1);
    QCOMPARE(found.value(QStringLiteral("matches")).toArray().first().toObject()
                 .value(QStringLiteral("nodeId")).toString(),
             kCount);
    const QJsonObject browsed = ok(QStringLiteral("browse"));
    QCOMPARE(browsed.value(QStringLiteral("children")).toArray().size(), 2);
}

void AgentToolsTest::sourceOptionalWithOneSource()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("one.uasnapshot.json"))}});
    const QJsonObject node = ok(QStringLiteral("describe_node"), {{QStringLiteral("node"), QStringLiteral("/Count")}});
    QCOMPARE(node.value(QStringLiteral("nodeId")).toString(), kCount);
}

void AgentToolsTest::sourceRequiredWithTwo()
{
    const QString path = smallSnapshot(QStringLiteral("two.uasnapshot.json"));
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), path}, {QStringLiteral("name"), QStringLiteral("a")}});
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), path}, {QStringLiteral("name"), QStringLiteral("b")}});
    const QJsonObject refused = callTool(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*")}});
    QVERIFY(refused.value(QStringLiteral("isError")).toBool());
    const QString text = QJsonDocument(refused.value(QStringLiteral("structuredContent")).toObject()).toJson();
    QVERIFY2(text.contains(QStringLiteral("source")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("\"a\"")) || text.contains(QStringLiteral("a, b")), qPrintable(text));

    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("source"), QStringLiteral("b")},
                                                          {QStringLiteral("pattern"), QStringLiteral("Count")}});
    QCOMPARE(found.value(QStringLiteral("matches")).toArray().size(), 1);
    const QJsonObject duplicate = callTool(QStringLiteral("snapshot_open"),
                                           {{QStringLiteral("path"), path}, {QStringLiteral("name"), QStringLiteral("a")}});
    QVERIFY(duplicate.value(QStringLiteral("isError")).toBool());
}

void AgentToolsTest::describeTypeThroughTool()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("t.uasnapshot.json"))}});
    const QJsonObject type = ok(QStringLiteral("describe_type"), {{QStringLiteral("type"), QStringLiteral("ST_S")}});
    QCOMPARE(type.value(QStringLiteral("nodeId")).toString(), kSType);
    const QJsonArray fields = type.value(QStringLiteral("fields")).toArray();
    QCOMPARE(fields.size(), 2);
    QCOMPARE(fields.at(1).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("b"));
    QVERIFY(type.value(QStringLiteral("layout")).toObject().value(QStringLiteral("verified")).toBool());
}

void AgentToolsTest::readReturnsCapturedValues()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("r.uasnapshot.json"))}});
    const QJsonObject read = ok(QStringLiteral("read"),
                                {{QStringLiteral("nodes"), QJsonArray{QStringLiteral("/Count"), kS, QStringLiteral("/Nope")}}});
    const QJsonArray values = read.value(QStringLiteral("values")).toArray();
    QCOMPARE(values.size(), 3);
    const QJsonObject count = values.at(0).toObject();
    QVERIFY(count.value(QStringLiteral("captured")).toBool());
    QCOMPARE(count.value(QStringLiteral("capturedAt")).toString(), kCreated);
    QCOMPARE(count.value(QStringLiteral("value")).toObject().value(QStringLiteral("data")).toInt(), 5);
    const QJsonObject s = values.at(1).toObject().value(QStringLiteral("decoded")).toObject();
    QCOMPARE(s.value(QStringLiteral("a")).toBool(), true);
    QCOMPARE(s.value(QStringLiteral("b")).toInt(), 5);
    const QJsonObject missing = values.at(2).toObject();
    QCOMPARE(missing.value(QStringLiteral("error")).toString(), QStringLiteral("node not found"));
    QVERIFY2(missing.value(QStringLiteral("detail")).toString().contains(QStringLiteral("Nope")),
             QJsonDocument(missing).toJson().constData());
}

void AgentToolsTest::readOverLimitIsError()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("l.uasnapshot.json"))}});
    QJsonArray nodes;
    for (int i = 0; i < 101; ++i)
        nodes.append(QStringLiteral("/Count"));
    const QJsonObject refused = callTool(QStringLiteral("read"), {{QStringLiteral("nodes"), nodes}});
    QVERIFY(refused.value(QStringLiteral("isError")).toBool());
    const QString detail = refused.value(QStringLiteral("structuredContent")).toObject()
                               .value(QStringLiteral("detail")).toString();
    QVERIFY2(detail.contains(QStringLiteral("100")), qPrintable(detail));
}

void AgentToolsTest::depthOverLimitIsError()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("d.uasnapshot.json"))}});
    const QJsonObject refused = callTool(QStringLiteral("browse"), {{QStringLiteral("depth"), 4}});
    QVERIFY(refused.value(QStringLiteral("isError")).toBool());
    const QString detail = refused.value(QStringLiteral("structuredContent")).toObject()
                               .value(QStringLiteral("detail")).toString();
    QVERIFY2(detail.contains(QStringLiteral("3")), qPrintable(detail));
    const QJsonObject browsed = ok(QStringLiteral("browse"), {{QStringLiteral("depth"), 2}});
    QCOMPARE(browsed.value(QStringLiteral("children")).toArray().size(), 2);
}

void AgentToolsTest::snapshotOpenIsAsynchronous()
{
    const QString path = m_dir.filePath(QStringLiteral("large.uasnapshot.json"));
    QVERIFY(writeDocument(path, largeDocument(50000)));
    const QJsonObject open{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                           {QStringLiteral("id"), 900},
                           {QStringLiteral("method"), QStringLiteral("tools/call")},
                           {QStringLiteral("params"),
                            QJsonObject{{QStringLiteral("name"), QStringLiteral("snapshot_open")},
                                        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("path"), path}}}}}};
    const QJsonObject ping{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                           {QStringLiteral("id"), 901},
                           {QStringLiteral("method"), QStringLiteral("ping")}};
    m_server->handleLine(QJsonDocument(open).toJson(QJsonDocument::Compact));
    m_server->handleLine(QJsonDocument(ping).toJson(QJsonDocument::Compact));
    QVERIFY(QTest::qWaitFor([&]() { return !responseTo(900).isEmpty(); }, 120000));
    qsizetype pingAt = -1;
    qsizetype openAt = -1;
    for (qsizetype i = 0; i < m_lines.size(); ++i) {
        const int id = QJsonDocument::fromJson(m_lines.at(i)).object().value(QStringLiteral("id")).toInt(-1);
        if (id == 901)
            pingAt = i;
        if (id == 900)
            openAt = i;
    }
    QVERIFY(pingAt >= 0);
    QVERIFY(pingAt < openAt);
    QVERIFY(!responseTo(900).value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool());
}

void AgentToolsTest::exportRefusedForSnapshot()
{
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("e.uasnapshot.json"))}});
    const QJsonObject refused = callTool(QStringLiteral("export"), {{QStringLiteral("path"), QStringLiteral("out.json")}});
    QVERIFY(refused.value(QStringLiteral("isError")).toBool());
    const QString text = QJsonDocument(refused.value(QStringLiteral("structuredContent")).toObject()).toJson();
    QVERIFY2(text.contains(QStringLiteral("snapshot")), qPrintable(text));
}

void AgentToolsTest::writePathPolicy()
{
    ProfileSet profiles;
    profiles.writeDirs.append(m_dir.path());
    QString absolute;
    QString error;
    QVERIFY2(resolveWritePath(profiles, QStringLiteral("part.uasnapshot.json"), false, &absolute, &error),
             qPrintable(error));
    QCOMPARE(QDir::cleanPath(absolute),
             QDir::cleanPath(AppPaths::instance().dataDir() + QStringLiteral("/exports/part.uasnapshot.json")));

    QVERIFY(!resolveWritePath(profiles, QStringLiteral("../escape.json"), false, &absolute, &error));
    QVERIFY(!resolveWritePath(profiles, QDir::rootPath() + QStringLiteral("outside/x.json"), false, &absolute, &error));
    QVERIFY2(error.contains(QStringLiteral("writeDirs")), qPrintable(error));

    const QString inside = m_dir.filePath(QStringLiteral("inside.json"));
    QVERIFY(resolveWritePath(profiles, inside, false, &absolute, &error));
    QCOMPARE(QDir::cleanPath(absolute), QDir::cleanPath(inside));
    QVERIFY(writeDocument(inside, QJsonObject{{QStringLiteral("x"), 1}}));
    QVERIFY(!resolveWritePath(profiles, inside, false, &absolute, &error));
    QVERIFY2(error.contains(QStringLiteral("overwrite")), qPrintable(error));
    QVERIFY(resolveWritePath(profiles, inside, true, &absolute, &error));
}

void AgentToolsTest::writePathRefusesDataDirOutsideExports()
{
    ProfileSet profiles;
    QString absolute;
    QString error;
    const QString dataDir = AppPaths::instance().dataDir();
    QVERIFY(!resolveWritePath(profiles, dataDir + QStringLiteral("/servers.json"), true, &absolute, &error));
    QVERIFY2(error.contains(QStringLiteral("exports")), qPrintable(error));
    QVERIFY(!resolveWritePath(profiles, dataDir + QStringLiteral("/pki/own/private/key.pem"), true, &absolute,
                              &error));
    const QString exported = dataDir + QStringLiteral("/exports/part.uasnapshot.json");
    QVERIFY2(resolveWritePath(profiles, exported, true, &absolute, &error), qPrintable(error));
    QCOMPARE(QDir::cleanPath(absolute), QDir::cleanPath(exported));
}

void AgentToolsTest::serversListsProfilesWithoutSecrets()
{
    qputenv("M4_TOOLS_TEST_PW", "topsecret-value");
    const QJsonObject servers = ok(QStringLiteral("servers"));
    const QString text = QString::fromUtf8(QJsonDocument(servers).toJson());
    qunsetenv("M4_TOOLS_TEST_PW");
    QVERIFY2(text.contains(QStringLiteral("test-plc")), qPrintable(text));
    QVERIFY2(!text.contains(QStringLiteral("topsecret-value")), qPrintable(text));
    QCOMPARE(servers.value(QStringLiteral("sources")).toArray().size(), 0);
}

void AgentToolsTest::toolListHasDiscover()
{
    const int id = m_nextId++;
    m_server->handleLine(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                                   {QStringLiteral("id"), id},
                                                   {QStringLiteral("method"), QStringLiteral("tools/list")}})
                             .toJson(QJsonDocument::Compact));
    QTRY_VERIFY(!responseTo(id).isEmpty());
    const QJsonArray tools = responseTo(id).value(QStringLiteral("result")).toObject()
                                 .value(QStringLiteral("tools")).toArray();
    QJsonObject discover;
    for (const QJsonValue &tool : tools) {
        if (tool.toObject().value(QStringLiteral("name")).toString() == QLatin1String("discover"))
            discover = tool.toObject();
    }
    QVERIFY(!discover.isEmpty());
    const QJsonObject inputSchema = discover.value(QStringLiteral("inputSchema")).toObject();
    QCOMPARE(inputSchema.value(QStringLiteral("properties")).toObject().keys(),
             (QStringList{QStringLiteral("ports"), QStringLiteral("range")}));
    QVERIFY(!inputSchema.contains(QStringLiteral("required")));
}

void AgentToolsTest::discoverRejectsOversizedRange()
{
    // 1022 addresses and 5 ports are each allowed, but not their 5110 pairs.
    const QJsonObject pairs = callTool(QStringLiteral("discover"),
                                       {{QStringLiteral("range"), QStringLiteral("10.0.0.0/22")},
                                        {QStringLiteral("ports"), QStringLiteral("4840-4844")}});
    QVERIFY(pairs.value(QStringLiteral("isError")).toBool());
    const QByteArray text = QJsonDocument(pairs).toJson(QJsonDocument::Compact);
    QVERIFY2(text.contains("limit exceeded"), text.constData());
    QVERIFY2(text.contains("5110") && text.contains("4096"), text.constData());
    QVERIFY(callTool(QStringLiteral("discover"), {{QStringLiteral("range"), QStringLiteral("10.0.0.0/16")}})
                .value(QStringLiteral("isError"))
                .toBool());
}

void AgentToolsTest::discoverRejectsBadInput()
{
    const QList<QJsonObject> inputs{
        {{QStringLiteral("range"), QStringLiteral("127.0.0.1")}, {QStringLiteral("ports"), QStringLiteral("abc")}},
        {{QStringLiteral("range"), QStringLiteral("999.1.1.1")}},
        {{QStringLiteral("range"), 5}}};
    for (const QJsonObject &arguments : inputs) {
        const QJsonObject result = callTool(QStringLiteral("discover"), arguments);
        const QByteArray text = QJsonDocument(result).toJson(QJsonDocument::Compact);
        QVERIFY2(result.value(QStringLiteral("isError")).toBool(), text.constData());
        QVERIFY2(text.contains("invalid arguments"), text.constData());
    }
}

void AgentToolsTest::discovered(const QString &auth)
{
    NetworkScanResult row;
    row.address = QStringLiteral("10.9.0.1");
    row.port = 4840;
    row.status = NetworkScanStatus::OpcUa;
    row.securitySummary = QStringLiteral("None");
    row.authSummary = auth;
    m_tools->discovery().replace({row});
}

void AgentToolsTest::connectFails(const QJsonObject &arguments, const QByteArray &error, const QByteArray &detail)
{
    const QJsonObject result = callTool(QStringLiteral("connect"), arguments);
    const QByteArray text = QJsonDocument(result).toJson(QJsonDocument::Compact);
    QVERIFY2(result.value(QStringLiteral("isError")).toBool(), text.constData());
    QVERIFY2(text.contains(error), text.constData());
    QVERIFY2(text.contains(detail), text.constData());
}

void AgentToolsTest::connectNeedsExactlyOneTarget()
{
    discovered(QStringLiteral("Anonymous"));
    const QByteArray rule = "exactly one of server, candidate, endpoint";
    connectFails({}, "invalid arguments", rule);
    connectFails({{QStringLiteral("server"), QStringLiteral("test-plc")}, {QStringLiteral("candidate"), 1}},
                 "invalid arguments", rule);
    connectFails({{QStringLiteral("candidate"), 1},
                  {QStringLiteral("endpoint"), QStringLiteral("opc.tcp://10.9.0.1:4840")}},
                 "invalid arguments", rule);
    // A profile fixes its own name and security.
    connectFails({{QStringLiteral("server"), QStringLiteral("test-plc")},
                  {QStringLiteral("name"), QStringLiteral("other")}},
                 "invalid arguments");
}

void AgentToolsTest::connectRefusesUndiscovered()
{
    connectFails({{QStringLiteral("endpoint"), QStringLiteral("opc.tcp://10.9.9.9:4840")}}, "unknown server",
                 "range=10.9.9.9");
    connectFails({{QStringLiteral("candidate"), 1}}, "unknown server", "discover");
    discovered(QStringLiteral("Anonymous"));
    connectFails({{QStringLiteral("candidate"), 2}}, "unknown server");
    // Another port of a discovered host was not discovered.
    connectFails({{QStringLiteral("endpoint"), QStringLiteral("opc.tcp://10.9.0.1:4841")}}, "unknown server");
    QVERIFY(ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray().isEmpty());
}

void AgentToolsTest::connectLoginRequiredWithoutAnonymous()
{
    discovered(QStringLiteral("Username"));
    connectFails({{QStringLiteral("candidate"), 1}}, "login required", "passwordEnv");
}

void AgentToolsTest::connectNameCollidesWithProfile()
{
    discovered(QStringLiteral("Anonymous"));
    connectFails({{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("test-plc")}},
                 "name in use");
    ok(QStringLiteral("snapshot_open"), {{QStringLiteral("path"), smallSnapshot(QStringLiteral("c.uasnapshot.json"))},
                                         {QStringLiteral("name"), QStringLiteral("10.9.0.1-4840")}});
    connectFails({{QStringLiteral("candidate"), 1}}, "name in use");
}

void AgentToolsTest::connectRejectsUnknownSecurityMode()
{
    discovered(QStringLiteral("Anonymous"));
    connectFails({{QStringLiteral("candidate"), 1}, {QStringLiteral("securityMode"), QStringLiteral("Encrypt")}},
                 "invalid arguments", "securityMode");
}

void AgentToolsTest::transientProfileDefaults()
{
    DiscoveredServer server;
    server.endpoint = QStringLiteral("opc.tcp://10.9.0.1:4840");
    server.address = QStringLiteral("10.9.0.1");
    server.port = 4840;
    server.security = {QStringLiteral("Basic256Sha256")};
    QCOMPARE(AgentTools::defaultSourceName(server), QStringLiteral("10.9.0.1-4840"));
    const ServerProfile secured = AgentTools::transientProfile(server, QStringLiteral("x"), {}, {});
    QCOMPARE(secured.name, QStringLiteral("x"));
    QCOMPARE(secured.endpoint, server.endpoint);
    QCOMPARE(secured.securityMode, QStringLiteral("SignAndEncrypt"));
    QVERIFY(secured.securityPolicy.isEmpty());
    QCOMPARE(secured.role, QStringLiteral("plc"));
    QCOMPARE(secured.auth, QStringLiteral("anonymous"));
    QVERIFY(secured.root.isEmpty());

    server.security = {QStringLiteral("None"), QStringLiteral("Basic256Sha256")};
    QCOMPARE(AgentTools::transientProfile(server, QStringLiteral("x"), {}, {}).securityMode, QStringLiteral("None"));
    const ServerProfile chosen = AgentTools::transientProfile(server, QStringLiteral("x"), QStringLiteral("Sign"),
                                                              QStringLiteral("Basic256Sha256"));
    QCOMPARE(chosen.securityMode, QStringLiteral("Sign"));
    QCOMPARE(chosen.securityPolicy, QStringLiteral("Basic256Sha256"));
}

void AgentToolsTest::connectChecksRememberArguments()
{
    discovered(QStringLiteral("Anonymous"));
    const QJsonObject candidate{{QStringLiteral("candidate"), 1}};
    const auto with = [&candidate](const QJsonObject &more) {
        QJsonObject arguments = candidate;
        for (auto it = more.begin(); it != more.end(); ++it)
            arguments.insert(it.key(), it.value());
        return arguments;
    };
    const QJsonObject login{{QStringLiteral("user"), QStringLiteral("hmi")},
                            {QStringLiteral("passwordEnv"), QStringLiteral("OPCUA_TEST_PW")}};
    connectFails(with({{QStringLiteral("remember"), true}}), "invalid arguments", "name");
    connectFails(with(login), "invalid arguments", "remember");
    connectFails(with({{QStringLiteral("remember"), true}, {QStringLiteral("name"), QStringLiteral("x")},
                       {QStringLiteral("user"), QStringLiteral("hmi")}}),
                 "invalid arguments", "passwordEnv");
    connectFails(with({{QStringLiteral("remember"), true}, {QStringLiteral("name"), QStringLiteral("x")},
                       {QStringLiteral("passwordEnv"), QStringLiteral("OPCUA_TEST_PW")}}),
                 "invalid arguments", "user");
    connectFails({{QStringLiteral("server"), QStringLiteral("test-plc")}, {QStringLiteral("remember"), true}},
                 "invalid arguments", "remember");
    connectFails(with({{QStringLiteral("remember"), QStringLiteral("yes")}}), "invalid arguments", "remember");
}

void AgentToolsTest::connectRefusesForeignPasswordVariable()
{
    discovered(QStringLiteral("Username"));
    connectFails({{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("x")},
                  {QStringLiteral("remember"), true}, {QStringLiteral("user"), QStringLiteral("hmi")},
                  {QStringLiteral("passwordEnv"), QStringLiteral("GITHUB_TOKEN")}},
                 "invalid arguments", "OPCUA_");
}

void AgentToolsTest::connectRefusesPasswordVariableOfOtherServer()
{
    ProfileSet profiles;
    ServerProfile other;
    other.name = QStringLiteral("other-plc");
    other.endpoint = QStringLiteral("opc.tcp://10.9.0.9:4840");
    other.auth = QStringLiteral("username");
    other.user = QStringLiteral("hmi");
    other.passwordEnv = QStringLiteral("OPCUA_OTHER_PW");
    profiles.profiles.append(other);
    AgentTools tools(profiles);
    NetworkScanResult row;
    row.address = QStringLiteral("10.9.0.1");
    row.port = 4840;
    row.status = NetworkScanStatus::OpcUa;
    row.authSummary = QStringLiteral("Username");
    tools.discovery().replace({row});
    QString error;
    QString detail;
    tools.call(QStringLiteral("connect"),
               {{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("x")},
                {QStringLiteral("remember"), true}, {QStringLiteral("user"), QStringLiteral("hmi")},
                {QStringLiteral("passwordEnv"), QStringLiteral("OPCUA_OTHER_PW")}},
               [&error, &detail](const QJsonObject &, const QString &e, const QString &d) {
                   error = e;
                   detail = d;
               });
    QCOMPARE(error, QStringLiteral("invalid arguments"));
    QVERIFY2(detail.contains(QStringLiteral("other-plc")), qPrintable(detail));
}

void AgentToolsTest::connectRefusesUnknownArgument()
{
    discovered(QStringLiteral("Anonymous"));
    connectFails({{QStringLiteral("candidate"), 1}, {QStringLiteral("password"), QStringLiteral("geheim")}},
                 "invalid arguments", "password");
}

void AgentToolsTest::misplacedPasswordIsNotLogged()
{
    discovered(QStringLiteral("Username"));
    g_log.clear();
    const QtMessageHandler previous = qInstallMessageHandler(captureLog);
    const QJsonObject invented = callTool(QStringLiteral("connect"),
                                          {{QStringLiteral("candidate"), 1},
                                           {QStringLiteral("password"), QStringLiteral("geheim-1")}});
    const QJsonObject misplaced = callTool(QStringLiteral("connect"),
                                           {{QStringLiteral("candidate"), 1},
                                            {QStringLiteral("user"), QStringLiteral("hmi")},
                                            {QStringLiteral("passwordEnv"), QStringLiteral("geheim-2")}});
    qInstallMessageHandler(previous);
    QVERIFY(invented.value(QStringLiteral("isError")).toBool());
    QVERIFY(misplaced.value(QStringLiteral("isError")).toBool());
    const QString log = g_log.join(QLatin1Char('\n'));
    QVERIFY(log.contains(QStringLiteral("candidate")));
    QVERIFY2(!log.contains(QStringLiteral("geheim")), qPrintable(log));
    QVERIFY(!QJsonDocument(misplaced).toJson().contains("geheim"));
}

void AgentToolsTest::undiscoveredHintIsUsable()
{
    connectFails({{QStringLiteral("endpoint"), QStringLiteral("opc.tcp://10.9.9.9:48010")}}, "unknown server",
                 "range=10.9.9.9 ports=48010");
    connectFails({{QStringLiteral("endpoint"), QStringLiteral("10.9.9.9")}}, "unknown server", "range=10.9.9.9");
    connectFails({{QStringLiteral("endpoint"), QStringLiteral("opc.tcp://plc-host:4840")}}, "unknown server",
                 "IPv4 address");
}

void AgentToolsTest::policyImpliesSecuredMode()
{
    DiscoveredServer server;
    server.endpoint = QStringLiteral("opc.tcp://10.9.0.1:4840");
    server.security = {QStringLiteral("None"), QStringLiteral("Basic256Sha256")};
    QCOMPARE(AgentTools::transientProfile(server, QStringLiteral("x"), {}, QStringLiteral("Basic256Sha256"))
                 .securityMode,
             QStringLiteral("SignAndEncrypt"));
    QCOMPARE(AgentTools::transientProfile(server, QStringLiteral("x"), {}, QStringLiteral("None")).securityMode,
             QStringLiteral("None"));
}

void AgentToolsTest::loginRequiredNamesProfile()
{
    NetworkScanResult row;
    row.address = QStringLiteral("127.0.0.1");
    row.port = 4840;
    row.status = NetworkScanStatus::OpcUa;
    row.authSummary = QStringLiteral("Username");
    m_tools->discovery().replace({row});
    connectFails({{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("x")}},
                 "login required", "server=test-plc");
}

QTEST_GUILESS_MAIN(AgentToolsTest)

#include "tst_agenttools.moc"
