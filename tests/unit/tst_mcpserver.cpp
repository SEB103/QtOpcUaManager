// Unit test for the MCP protocol core: JSON-RPC framing, version handling,
// tool listing and calls, cancellation and progress.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

#include <memory>

#include "agent/mcpserver.h"

using namespace Agent;

/*! Drives Agent::McpServer line by line and checks the lines it sends. */
class McpServerTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Creates a server with an echo tool, a failing tool and a deferred tool. */
    void init();
    /*! Destroys the server of the test. */
    void cleanup();
    /*! A supported requested version is echoed with the tool capability and server info. */
    void initializeEchoesSupportedVersion();
    /*! An unknown requested version is answered with the latest legacy version. */
    void initializeAnswersLatestLegacyForUnknown();
    /*! notifications/initialized gets no reply. */
    void initializedNotificationGetsNoReply();
    /*! server/discover of revision 2026-07-28 lists versions and capabilities. */
    void discoverWithMetaVersion();
    /*! An unknown _meta version is error -32022 with supported and requested versions. */
    void unknownMetaVersionIsMinus32022();
    /*! tools/list shows titles, schemas and read-only annotations. */
    void toolsListShowsReadOnlyAnnotations();
    /*! A finished call carries structuredContent and the same JSON as text. */
    void callReturnsStructuredAndText();
    /*! A failed call is a result with isError. */
    void failIsIsErrorResult();
    /*! An unknown tool is error -32602. */
    void unknownToolIsMinus32602();
    /*! A line that is not JSON is error -32700. */
    void malformedJsonIsMinus32700();
    /*! An object without method is error -32600. */
    void missingMethodIsMinus32600();
    /*! An unknown method is error -32601. */
    void unknownMethodIsMinus32601();
    /*! A cancelled call runs its cancel handler and sends nothing afterwards. */
    void cancelledCallSendsNothing();
    /*! Progress is sent only when the request carried a progress token. */
    void progressNeedsToken();
    /*! ping is answered with an empty result. */
    void pingAnswersEmptyResult();
    /*! A JSON array (batch) is rejected. */
    void batchArrayIsRejected();
    /*! Every message is a single line. */
    void outputHasNoNewlines();

private:
    /*! Sends \a message as one line and returns the lines sent in reply. */
    QList<QJsonObject> send(const QJsonObject &message);
    /*! Returns a request \a method with \a id and \a params. */
    static QJsonObject request(int id, const QString &method, const QJsonObject &params = {});

    std::unique_ptr<McpServer> m_server;            //!< Server under test.
    QList<QByteArray> m_lines;                      //!< Lines sent since the last send().
    std::shared_ptr<ToolCall> m_deferred;           //!< Pending call of the deferred tool.
    bool m_cancelled = false;                       //!< Whether the cancel handler ran.
};

QJsonObject McpServerTest::request(int id, const QString &method, const QJsonObject &params)
{
    QJsonObject object{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("method"), method}};
    if (!params.isEmpty())
        object.insert(QStringLiteral("params"), params);
    return object;
}

QList<QJsonObject> McpServerTest::send(const QJsonObject &message)
{
    m_lines.clear();
    m_server->handleLine(QJsonDocument(message).toJson(QJsonDocument::Compact));
    QList<QJsonObject> replies;
    for (const QByteArray &line : std::as_const(m_lines))
        replies.append(QJsonDocument::fromJson(line).object());
    return replies;
}

void McpServerTest::init()
{
    m_server = std::make_unique<McpServer>();
    m_lines.clear();
    m_deferred.reset();
    m_cancelled = false;
    connect(m_server.get(), &McpServer::messageReady, this,
            [this](const QByteArray &line) { m_lines.append(line); });
    m_server->addTool({QStringLiteral("echo"), QStringLiteral("Echo"),
                       QStringLiteral("Returns its arguments."),
                       QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
                      [](std::shared_ptr<ToolCall> call) { call->finish(call->arguments()); });
    m_server->addTool({QStringLiteral("broken"), QStringLiteral("Broken"),
                       QStringLiteral("Always fails."),
                       QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
                      [](std::shared_ptr<ToolCall> call) {
                          call->fail(QStringLiteral("not connected"), QStringLiteral("detail"));
                      });
    m_server->addTool({QStringLiteral("slow"), QStringLiteral("Slow"),
                       QStringLiteral("Finishes later."),
                       QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}}},
                      [this](std::shared_ptr<ToolCall> call) {
                          call->setCancelHandler([this]() { m_cancelled = true; });
                          m_deferred = call;
                      });
}

void McpServerTest::cleanup()
{
    m_deferred.reset();
    m_server.reset();
}

void McpServerTest::initializeEchoesSupportedVersion()
{
    const QList<QJsonObject> replies = send(request(
        1, QStringLiteral("initialize"),
        {{QStringLiteral("protocolVersion"), QStringLiteral("2025-06-18")},
         {QStringLiteral("capabilities"), QJsonObject()},
         {QStringLiteral("clientInfo"), QJsonObject{{QStringLiteral("name"), QStringLiteral("t")}}}}));
    QCOMPARE(replies.size(), 1);
    const QJsonObject result = replies.first().value(QStringLiteral("result")).toObject();
    QCOMPARE(replies.first().value(QStringLiteral("id")).toInt(), 1);
    QCOMPARE(result.value(QStringLiteral("protocolVersion")).toString(), QStringLiteral("2025-06-18"));
    QVERIFY(result.value(QStringLiteral("capabilities")).toObject().contains(QStringLiteral("tools")));
    QCOMPARE(result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("opcuamanager-cli"));
    QVERIFY(!result.value(QStringLiteral("serverInfo")).toObject().value(QStringLiteral("version")).toString().isEmpty());
}

void McpServerTest::initializeAnswersLatestLegacyForUnknown()
{
    const QList<QJsonObject> replies =
        send(request(1, QStringLiteral("initialize"),
                     {{QStringLiteral("protocolVersion"), QStringLiteral("1999-01-01")}}));
    QCOMPARE(replies.size(), 1);
    QCOMPARE(replies.first().value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("protocolVersion")).toString(),
             QStringLiteral("2025-11-25"));
}

void McpServerTest::initializedNotificationGetsNoReply()
{
    const QList<QJsonObject> replies =
        send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
              {QStringLiteral("method"), QStringLiteral("notifications/initialized")}});
    QVERIFY(replies.isEmpty());
}

void McpServerTest::discoverWithMetaVersion()
{
    const QJsonObject meta{{QStringLiteral("io.modelcontextprotocol/protocolVersion"),
                            QStringLiteral("2026-07-28")},
                           {QStringLiteral("io.modelcontextprotocol/clientCapabilities"), QJsonObject()}};
    const QList<QJsonObject> replies = send(
        request(3, QStringLiteral("server/discover"), {{QStringLiteral("_meta"), meta}}));
    QCOMPARE(replies.size(), 1);
    const QJsonObject result = replies.first().value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("resultType")).toString(), QStringLiteral("complete"));
    QVERIFY(result.value(QStringLiteral("supportedVersions")).toArray()
                .contains(QJsonValue(QStringLiteral("2026-07-28"))));
    QVERIFY(result.value(QStringLiteral("capabilities")).toObject().contains(QStringLiteral("tools")));
    QVERIFY(result.contains(QStringLiteral("ttlMs")));
    QCOMPARE(result.value(QStringLiteral("cacheScope")).toString(), QStringLiteral("public"));
    QVERIFY(result.value(QStringLiteral("_meta")).toObject()
                .contains(QStringLiteral("io.modelcontextprotocol/serverInfo")));

    // A tool call of that revision also carries resultType.
    const QList<QJsonObject> call = send(request(
        4, QStringLiteral("tools/call"),
        {{QStringLiteral("name"), QStringLiteral("echo")},
         {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("a"), 1}}},
         {QStringLiteral("_meta"), meta}}));
    QCOMPARE(call.size(), 1);
    QCOMPARE(call.first().value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("resultType")).toString(),
             QStringLiteral("complete"));
}

void McpServerTest::unknownMetaVersionIsMinus32022()
{
    const QJsonObject meta{{QStringLiteral("io.modelcontextprotocol/protocolVersion"),
                            QStringLiteral("2099-01-01")}};
    const QList<QJsonObject> replies = send(
        request(5, QStringLiteral("server/discover"), {{QStringLiteral("_meta"), meta}}));
    QCOMPARE(replies.size(), 1);
    const QJsonObject error = replies.first().value(QStringLiteral("error")).toObject();
    QCOMPARE(error.value(QStringLiteral("code")).toInt(), -32022);
    const QJsonObject data = error.value(QStringLiteral("data")).toObject();
    QVERIFY(data.value(QStringLiteral("supported")).toArray()
                .contains(QJsonValue(QStringLiteral("2026-07-28"))));
    QCOMPARE(data.value(QStringLiteral("requested")).toString(), QStringLiteral("2099-01-01"));
}

void McpServerTest::toolsListShowsReadOnlyAnnotations()
{
    const QList<QJsonObject> replies = send(request(2, QStringLiteral("tools/list")));
    QCOMPARE(replies.size(), 1);
    const QJsonArray tools =
        replies.first().value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray();
    QCOMPARE(tools.size(), 3);
    const QJsonObject echo = tools.first().toObject();
    QCOMPARE(echo.value(QStringLiteral("name")).toString(), QStringLiteral("echo"));
    QCOMPARE(echo.value(QStringLiteral("title")).toString(), QStringLiteral("Echo"));
    QCOMPARE(echo.value(QStringLiteral("inputSchema")).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("object"));
    QCOMPARE(echo.value(QStringLiteral("annotations")).toObject().value(QStringLiteral("readOnlyHint")).toBool(),
             true);
}

void McpServerTest::callReturnsStructuredAndText()
{
    const QJsonObject arguments{{QStringLiteral("value"), 42}, {QStringLiteral("text"), QStringLiteral("x")}};
    const QList<QJsonObject> replies = send(request(
        7, QStringLiteral("tools/call"),
        {{QStringLiteral("name"), QStringLiteral("echo")}, {QStringLiteral("arguments"), arguments}}));
    QCOMPARE(replies.size(), 1);
    const QJsonObject result = replies.first().value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("structuredContent")).toObject(), arguments);
    QCOMPARE(result.value(QStringLiteral("isError")).toBool(true), false);
    const QJsonObject text = result.value(QStringLiteral("content")).toArray().first().toObject();
    QCOMPARE(text.value(QStringLiteral("type")).toString(), QStringLiteral("text"));
    QCOMPARE(QJsonDocument::fromJson(text.value(QStringLiteral("text")).toString().toUtf8()).object(),
             arguments);
    QVERIFY(!result.contains(QStringLiteral("resultType")));
}

void McpServerTest::failIsIsErrorResult()
{
    const QList<QJsonObject> replies =
        send(request(8, QStringLiteral("tools/call"), {{QStringLiteral("name"), QStringLiteral("broken")}}));
    QCOMPARE(replies.size(), 1);
    const QJsonObject result = replies.first().value(QStringLiteral("result")).toObject();
    QCOMPARE(result.value(QStringLiteral("isError")).toBool(), true);
    QCOMPARE(result.value(QStringLiteral("structuredContent")).toObject()
                 .value(QStringLiteral("error")).toString(),
             QStringLiteral("not connected"));
}

void McpServerTest::unknownToolIsMinus32602()
{
    const QList<QJsonObject> replies =
        send(request(9, QStringLiteral("tools/call"), {{QStringLiteral("name"), QStringLiteral("nope")}}));
    QCOMPARE(replies.size(), 1);
    QCOMPARE(replies.first().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
             -32602);
}

void McpServerTest::malformedJsonIsMinus32700()
{
    m_lines.clear();
    m_server->handleLine("{not json");
    QCOMPARE(m_lines.size(), 1);
    const QJsonObject reply = QJsonDocument::fromJson(m_lines.first()).object();
    QCOMPARE(reply.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(), -32700);
    QVERIFY(reply.value(QStringLiteral("id")).isNull());
}

void McpServerTest::missingMethodIsMinus32600()
{
    const QList<QJsonObject> replies =
        send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")}, {QStringLiteral("id"), 10}});
    QCOMPARE(replies.size(), 1);
    QCOMPARE(replies.first().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
             -32600);
    QCOMPARE(replies.first().value(QStringLiteral("id")).toInt(), 10);
}

void McpServerTest::unknownMethodIsMinus32601()
{
    const QList<QJsonObject> replies = send(request(11, QStringLiteral("resources/list")));
    QCOMPARE(replies.size(), 1);
    QCOMPARE(replies.first().value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
             -32601);
}

void McpServerTest::cancelledCallSendsNothing()
{
    QVERIFY(send(request(12, QStringLiteral("tools/call"), {{QStringLiteral("name"), QStringLiteral("slow")}}))
                .isEmpty());
    QVERIFY(m_deferred);
    QVERIFY(send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                  {QStringLiteral("method"), QStringLiteral("notifications/cancelled")},
                  {QStringLiteral("params"), QJsonObject{{QStringLiteral("requestId"), 12},
                                                         {QStringLiteral("reason"), QStringLiteral("t")}}}})
                .isEmpty());
    QVERIFY(m_cancelled);
    QVERIFY(m_deferred->isCancelled());
    m_lines.clear();
    m_deferred->finish(QJsonObject{{QStringLiteral("late"), true}});
    QVERIFY(m_lines.isEmpty());
}

void McpServerTest::progressNeedsToken()
{
    send(request(13, QStringLiteral("tools/call"),
                 {{QStringLiteral("name"), QStringLiteral("slow")},
                  {QStringLiteral("_meta"), QJsonObject{{QStringLiteral("progressToken"), 7}}}}));
    QVERIFY(m_deferred);
    m_lines.clear();
    m_deferred->progress(1, 4, QStringLiteral("one"));
    QCOMPARE(m_lines.size(), 1);
    const QJsonObject note = QJsonDocument::fromJson(m_lines.first()).object();
    QCOMPARE(note.value(QStringLiteral("method")).toString(), QStringLiteral("notifications/progress"));
    const QJsonObject params = note.value(QStringLiteral("params")).toObject();
    QCOMPARE(params.value(QStringLiteral("progressToken")).toInt(), 7);
    QCOMPARE(params.value(QStringLiteral("progress")).toDouble(), 1.0);
    QCOMPARE(params.value(QStringLiteral("total")).toDouble(), 4.0);
    QCOMPARE(params.value(QStringLiteral("message")).toString(), QStringLiteral("one"));
    m_deferred->finish({});

    send(request(14, QStringLiteral("tools/call"), {{QStringLiteral("name"), QStringLiteral("slow")}}));
    m_lines.clear();
    m_deferred->progress(1, 4, QStringLiteral("one"));
    QVERIFY(m_lines.isEmpty());
}

void McpServerTest::pingAnswersEmptyResult()
{
    const QList<QJsonObject> replies = send(request(15, QStringLiteral("ping")));
    QCOMPARE(replies.size(), 1);
    QVERIFY(replies.first().value(QStringLiteral("result")).isObject());
    QVERIFY(replies.first().value(QStringLiteral("result")).toObject().isEmpty());
}

void McpServerTest::batchArrayIsRejected()
{
    m_lines.clear();
    m_server->handleLine(QJsonDocument(QJsonArray{request(16, QStringLiteral("ping"))})
                             .toJson(QJsonDocument::Compact));
    QCOMPARE(m_lines.size(), 1);
    QCOMPARE(QJsonDocument::fromJson(m_lines.first()).object().value(QStringLiteral("error")).toObject()
                 .value(QStringLiteral("code")).toInt(),
             -32600);
}

void McpServerTest::outputHasNoNewlines()
{
    send(request(17, QStringLiteral("tools/call"),
                 {{QStringLiteral("name"), QStringLiteral("echo")},
                  {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("t"), QStringLiteral("a\nb")}}}}));
    QCOMPARE(m_lines.size(), 1);
    QVERIFY(!m_lines.first().contains('\n'));
    QVERIFY(!m_lines.first().contains('\r'));
}

QTEST_GUILESS_MAIN(McpServerTest)

#include "tst_mcpserver.moc"
