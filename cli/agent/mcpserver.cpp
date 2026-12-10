#include "mcpserver.h"

#include <QJsonArray>
#include <QJsonDocument>

#include "productinfo.h"

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Revision that moved version negotiation into per-request \c _meta.
 */
const QString kRevision = QStringLiteral("2026-07-28");

/*!
 * \internal
 * \brief Newest version negotiated with the legacy initialize handshake.
 */
const QString kLatestLegacy = QStringLiteral("2025-11-25");

/*!
 * \internal
 * \brief Key of the protocol version in a request's \c _meta (revision 2026-07-28).
 */
const QString kMetaVersion = QStringLiteral("io.modelcontextprotocol/protocolVersion");

/*!
 * \internal
 * \brief Key of the server information in a result's \c _meta (revision 2026-07-28).
 */
const QString kMetaServerInfo = QStringLiteral("io.modelcontextprotocol/serverInfo");

/*!
 * \internal
 * \brief Milliseconds a client may keep the tool list and discovery result (tools never change).
 */
constexpr double kListTtlMs = 3600000.0;

/*!
 * \internal
 * \brief Returns the name and version the server reports.
 */
QJsonObject serverInfo()
{
    return {{QStringLiteral("name"), QStringLiteral("opcuamanager-cli")},
            {QStringLiteral("title"), QStringLiteral(PRODUCT_DISPLAY_NAME)},
            {QStringLiteral("version"), QStringLiteral(PRODUCT_VERSION)}};
}

/*!
 * \internal
 * \brief Returns the capabilities the server announces: tools only.
 */
QJsonObject capabilities()
{
    return {{QStringLiteral("tools"), QJsonObject()}};
}

} // namespace

/*!
    \class Agent::ToolCall
    \inmodule OpcUaManager
    \brief One running \c tools/call request.

    The tool handler answers exactly once with finish() or fail(), at once or
    later from the event loop. After the client cancelled the call
    (\c notifications/cancelled) no answer is sent, as the protocol requires.
*/

/*!
    \brief Returns the call's arguments.
*/
QJsonObject ToolCall::arguments() const
{
    return m_arguments;
}

/*!
    \brief Sends a progress notification.
    \param progress Work done so far; values that do not grow are dropped.
    \param total Total work, or 0 when unknown.
    \param message Short description of the current step.

    Nothing is sent when the request carried no \c progressToken, after the
    answer or after a cancel.
*/
void ToolCall::progress(double progress, double total, const QString &message)
{
    if (!m_server || m_answered || m_cancelled || m_progressToken.isUndefined()
        || progress <= m_lastProgress)
        return;
    m_lastProgress = progress;
    QJsonObject params{{QStringLiteral("progressToken"), m_progressToken},
                       {QStringLiteral("progress"), progress}};
    if (total > 0)
        params.insert(QStringLiteral("total"), total);
    if (!message.isEmpty())
        params.insert(QStringLiteral("message"), message);
    m_server->send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                    {QStringLiteral("method"), QStringLiteral("notifications/progress")},
                    {QStringLiteral("params"), params}});
}

/*!
    \brief Answers the call with \a result.
    \param result The tool's result object.

    The result goes out as \c structuredContent and, serialized, as a single
    \c text content block. Ignored after the first answer or a cancel.
*/
void ToolCall::finish(const QJsonObject &result)
{
    if (!m_server || m_answered || m_cancelled)
        return;
    m_answered = true;
    const QString text = QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    m_server->sendResult(m_id,
                         {{QStringLiteral("content"),
                           QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                  {QStringLiteral("text"), text}}}},
                          {QStringLiteral("structuredContent"), result},
                          {QStringLiteral("isError"), false}},
                         m_revision);
    m_server->forget(m_id);
}

/*!
    \brief Answers the call with a tool error.
    \param error Short reason, e.g. "not connected".
    \param detail Further explanation; omitted when empty.

    Tool errors are results with \c isError, so the model sees them; protocol
    errors are JSON-RPC errors instead.
*/
void ToolCall::fail(const QString &error, const QString &detail)
{
    if (!m_server || m_answered || m_cancelled)
        return;
    m_answered = true;
    QJsonObject body{{QStringLiteral("error"), error}};
    if (!detail.isEmpty())
        body.insert(QStringLiteral("detail"), detail);
    const QString text = QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_server->sendResult(m_id,
                         {{QStringLiteral("content"),
                           QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                  {QStringLiteral("text"), text}}}},
                          {QStringLiteral("structuredContent"), body},
                          {QStringLiteral("isError"), true}},
                         m_revision);
    m_server->forget(m_id);
}

/*!
    \brief Returns whether the client cancelled the call.
*/
bool ToolCall::isCancelled() const
{
    return m_cancelled;
}

/*!
    \brief Sets the function run once when the client cancels the call.
    \param handler The function; it should stop the work behind the call.
*/
void ToolCall::setCancelHandler(std::function<void()> handler)
{
    m_cancelHandler = std::move(handler);
}

/*!
    \class Agent::McpServer
    \inmodule OpcUaManager
    \brief MCP server core over line-delimited JSON-RPC 2.0.

    handleLine() takes one received message; messageReady() carries each
    message to send as one line. The class knows nothing about stdio, so tests
    drive it directly.

    Two protocol generations are served. Legacy clients send \c initialize
    with a \c protocolVersion: a supported version (2025-11-25, 2025-06-18) is
    echoed, any other is answered with 2025-11-25. Revision 2026-07-28 clients
    send \c server/discover and put the version into every request's
    \c _meta; such requests get \c resultType and the server information in
    the result's \c _meta, and an unsupported version is error -32022.
    Missing \c clientCapabilities in \c _meta are tolerated.

    Only tools are offered. No tool changes a server; a tool with another
    effect (ToolDefinition::readOnly) says so in its annotations. Batches (JSON
    arrays) are not supported.
*/

/*!
    \brief Creates a server without tools.
    \param parent The QObject parent.
*/
McpServer::McpServer(QObject *parent)
    : QObject(parent)
{
}

/*!
    \brief Adds a tool.
    \param definition Name, title, description and input schema.
    \param handler Runs on each call of the tool.
*/
void McpServer::addTool(const ToolDefinition &definition, ToolHandler handler)
{
    m_tools.append({definition, std::move(handler)});
}

/*!
    \brief Returns the protocol versions the server supports, newest first.
*/
QStringList McpServer::supportedVersions()
{
    return {kRevision, kLatestLegacy, QStringLiteral("2025-06-18")};
}

/*!
    \brief Handles one received \a line.
    \param line One JSON-RPC message without the line break.

    Requests are answered through messageReady(), at once or, for tool calls,
    when the tool answers. Responses sent by the client are ignored.
*/
void McpServer::handleLine(const QByteArray &line)
{
    if (line.trimmed().isEmpty())
        return;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        sendError(QJsonValue::Null, -32700, QStringLiteral("Parse error: %1").arg(parseError.errorString()));
        return;
    }
    if (!document.isObject()) {
        sendError(QJsonValue::Null, -32600, QStringLiteral("Invalid Request: batches are not supported"));
        return;
    }
    const QJsonObject message = document.object();
    const bool hasId = message.contains(QStringLiteral("id"));
    if (!message.contains(QStringLiteral("method"))) {
        // A response from the client (result or error) needs no answer.
        if (hasId && (message.contains(QStringLiteral("result")) || message.contains(QStringLiteral("error"))))
            return;
        sendError(hasId ? message.value(QStringLiteral("id")) : QJsonValue(QJsonValue::Null), -32600,
                  QStringLiteral("Invalid Request: no method"));
        return;
    }
    if (hasId)
        handleRequest(message);
    else
        handleNotification(message);
}

/*!
 * \internal
 * \brief Answers the request \a message.
 * \param message A JSON-RPC request.
 */
void McpServer::handleRequest(const QJsonObject &message)
{
    const QJsonValue id = message.value(QStringLiteral("id"));
    const QString method = message.value(QStringLiteral("method")).toString();
    const QJsonObject params = message.value(QStringLiteral("params")).toObject();
    const QJsonObject meta = params.value(QStringLiteral("_meta")).toObject();
    const bool revision = meta.contains(kMetaVersion);
    if (revision) {
        const QString requested = meta.value(kMetaVersion).toString();
        if (requested != kRevision) {
            sendError(id, -32022, QStringLiteral("Unsupported protocol version"),
                      QJsonObject{{QStringLiteral("supported"), QJsonArray{kRevision}},
                                  {QStringLiteral("requested"), requested}});
            return;
        }
    }

    if (method == QLatin1String("initialize")) {
        const QString requested = params.value(QStringLiteral("protocolVersion")).toString();
        const QString version =
            supportedVersions().mid(1).contains(requested) ? requested : kLatestLegacy;
        sendResult(id,
                   {{QStringLiteral("protocolVersion"), version},
                    {QStringLiteral("capabilities"), capabilities()},
                    {QStringLiteral("serverInfo"), serverInfo()}},
                   false);
    } else if (method == QLatin1String("server/discover")) {
        sendResult(id,
                   {{QStringLiteral("supportedVersions"), QJsonArray{kRevision}},
                    {QStringLiteral("capabilities"), capabilities()},
                    {QStringLiteral("ttlMs"), kListTtlMs},
                    {QStringLiteral("cacheScope"), QStringLiteral("public")}},
                   true);
    } else if (method == QLatin1String("ping")) {
        sendResult(id, QJsonObject(), revision);
    } else if (method == QLatin1String("tools/list")) {
        QJsonArray tools;
        for (const Tool &tool : std::as_const(m_tools)) {
            tools.append(QJsonObject{
                {QStringLiteral("name"), tool.definition.name},
                {QStringLiteral("title"), tool.definition.title},
                {QStringLiteral("description"), tool.definition.description},
                {QStringLiteral("inputSchema"), tool.definition.inputSchema},
                {QStringLiteral("annotations"),
                 QJsonObject{{QStringLiteral("title"), tool.definition.title},
                             {QStringLiteral("readOnlyHint"), tool.definition.readOnly},
                             {QStringLiteral("destructiveHint"), false},
                             {QStringLiteral("openWorldHint"), false}}}});
        }
        QJsonObject result{{QStringLiteral("tools"), tools}};
        if (revision) {
            result.insert(QStringLiteral("ttlMs"), kListTtlMs);
            result.insert(QStringLiteral("cacheScope"), QStringLiteral("public"));
        }
        sendResult(id, result, revision);
    } else if (method == QLatin1String("tools/call")) {
        callTool(id, params, revision);
    } else {
        sendError(id, -32601, QStringLiteral("Method not found: %1").arg(method));
    }
}

/*!
 * \internal
 * \brief Handles the notification \a message (no answer is ever sent).
 * \param message A JSON-RPC notification.
 *
 * \c notifications/cancelled marks the running call cancelled and runs its
 * cancel handler; unknown or finished request ids are ignored.
 */
void McpServer::handleNotification(const QJsonObject &message)
{
    if (message.value(QStringLiteral("method")).toString() != QLatin1String("notifications/cancelled"))
        return;
    const QJsonValue requestId =
        message.value(QStringLiteral("params")).toObject().value(QStringLiteral("requestId"));
    const std::shared_ptr<ToolCall> call = m_calls.value(keyOf(requestId)).lock();
    forget(requestId);
    if (!call || call->m_answered || call->m_cancelled)
        return;
    call->m_cancelled = true;
    if (call->m_cancelHandler)
        call->m_cancelHandler();
}

/*!
 * \internal
 * \brief Starts the tools/call request \a id.
 * \param id JSON-RPC id of the request.
 * \param params The request's params (name, arguments, _meta).
 * \param revision Whether the request used revision 2026-07-28.
 */
void McpServer::callTool(const QJsonValue &id, const QJsonObject &params, bool revision)
{
    const QString name = params.value(QStringLiteral("name")).toString();
    for (const Tool &tool : std::as_const(m_tools)) {
        if (tool.definition.name != name)
            continue;
        auto call = std::make_shared<ToolCall>();
        call->m_server = this;
        call->m_id = id;
        call->m_arguments = params.value(QStringLiteral("arguments")).toObject();
        call->m_revision = revision;
        const QJsonObject meta = params.value(QStringLiteral("_meta")).toObject();
        if (meta.contains(QStringLiteral("progressToken")))
            call->m_progressToken = meta.value(QStringLiteral("progressToken"));
        m_calls.insert(keyOf(id), call);
        tool.handler(call);
        return;
    }
    sendError(id, -32602, QStringLiteral("Unknown tool: %1").arg(name));
}

/*!
 * \internal
 * \brief Sends \a result for request \a id.
 * \param id JSON-RPC id of the request.
 * \param result The result object.
 * \param revision Whether to add \c resultType and the server information (2026-07-28).
 */
void McpServer::sendResult(const QJsonValue &id, QJsonObject result, bool revision)
{
    if (revision) {
        result.insert(QStringLiteral("resultType"), QStringLiteral("complete"));
        QJsonObject meta = result.value(QStringLiteral("_meta")).toObject();
        meta.insert(kMetaServerInfo, serverInfo());
        result.insert(QStringLiteral("_meta"), meta);
    }
    send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
          {QStringLiteral("id"), id},
          {QStringLiteral("result"), result}});
}

/*!
 * \internal
 * \brief Sends a JSON-RPC error for request \a id.
 * \param id JSON-RPC id of the request, null when unknown.
 * \param code JSON-RPC error code.
 * \param message Error message.
 * \param data Optional error data; omitted when undefined.
 */
void McpServer::sendError(const QJsonValue &id, int code, const QString &message, const QJsonValue &data)
{
    QJsonObject error{{QStringLiteral("code"), code}, {QStringLiteral("message"), message}};
    if (!data.isUndefined() && !data.isNull())
        error.insert(QStringLiteral("data"), data);
    send({{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
          {QStringLiteral("id"), id},
          {QStringLiteral("error"), error}});
}

/*!
 * \internal
 * \brief Emits \a message as one compact line.
 * \param message The message.
 *
 * Compact JSON escapes line breaks inside strings, so the line never contains
 * a raw newline.
 */
void McpServer::send(const QJsonObject &message)
{
    emit messageReady(QJsonDocument(message).toJson(QJsonDocument::Compact));
}

/*!
 * \internal
 * \brief Forgets the running call of request \a id.
 * \param id JSON-RPC id of the request.
 */
void McpServer::forget(const QJsonValue &id)
{
    m_calls.remove(keyOf(id));
}

/*!
 * \internal
 * \brief Returns a hash key for the JSON-RPC \a id (string and number ids stay distinct).
 * \param id The id.
 */
QString McpServer::keyOf(const QJsonValue &id)
{
    return QString::fromUtf8(QJsonDocument(QJsonArray{id}).toJson(QJsonDocument::Compact));
}

} // namespace Agent
