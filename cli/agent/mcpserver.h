#ifndef AGENT_MCPSERVER_H
#define AGENT_MCPSERVER_H

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace Agent {

class McpServer;

/** Name, title, description and input JSON Schema of one tool. */
struct ToolDefinition
{
    /** Name the client calls the tool by. */
    QString name;
    /** Human-readable title. */
    QString title;
    /** What the tool does, for the model. */
    QString description;
    /** JSON Schema of the arguments (an object schema). */
    QJsonObject inputSchema;
    /** Whether clients may treat the tool as having no side effects (\c readOnlyHint). */
    bool readOnly = true;
};

/** One running tools/call request; the handler answers it once with finish() or fail(). */
class ToolCall
{
public:
    /** Returns the call's arguments. */
    QJsonObject arguments() const;
    /** Reports progress when the request asked for it; values must grow. */
    void progress(double progress, double total, const QString &message);
    /** Answers with \a result as structuredContent and text; ignored after the first answer or a cancel. */
    void finish(const QJsonObject &result);
    /** Answers with a tool error (isError) carrying \a error and \a detail. */
    void fail(const QString &error, const QString &detail = QString());
    /** Returns whether the client cancelled the call. */
    bool isCancelled() const;
    /** Sets the function run once when the client cancels the call. */
    void setCancelHandler(std::function<void()> handler);

private:
    friend class McpServer;

    QPointer<McpServer> m_server;         //!< Server that sends the answer.
    QJsonValue m_id;                      //!< JSON-RPC id of the request.
    QJsonObject m_arguments;              //!< Arguments of the call.
    QJsonValue m_progressToken{QJsonValue::Undefined}; //!< Progress token; undefined when none.
    bool m_revision = false;              //!< Whether the request used revision 2026-07-28.
    bool m_answered = false;              //!< Whether finish() or fail() ran.
    bool m_cancelled = false;             //!< Whether the client cancelled the call.
    double m_lastProgress = -1;           //!< Last progress value sent.
    std::function<void()> m_cancelHandler; //!< Run once on cancellation.
};

/** Handles a tools/call request; answers through the ToolCall, possibly later. */
using ToolHandler = std::function<void(std::shared_ptr<ToolCall> call)>;

/**
 * MCP server core: reads JSON-RPC messages line by line and emits the lines to
 * send. Supports the legacy initialize handshake (2025-11-25, 2025-06-18) and
 * revision 2026-07-28 (server/discover, per-request _meta). Transport-agnostic.
 */
class McpServer : public QObject
{
    Q_OBJECT

public:
    /** Creates a server without tools. */
    explicit McpServer(QObject *parent = nullptr);

    /** Adds the tool \a definition handled by \a handler. */
    void addTool(const ToolDefinition &definition, ToolHandler handler);
    /** Handles one received \a line (one JSON-RPC message). */
    void handleLine(const QByteArray &line);
    /** Returns the protocol versions the server supports, newest first. */
    static QStringList supportedVersions();

signals:
    /** Emitted with one message to send, as a single line without a trailing newline. */
    void messageReady(const QByteArray &line);

private:
    friend class ToolCall;

    /** Answers a JSON-RPC request (initialize, discover, ping, tools/list, tools/call). */
    void handleRequest(const QJsonObject &message);
    /** Handles a notification such as notifications/cancelled; never answers. */
    void handleNotification(const QJsonObject &message);
    /** Starts the tool named in \a params for request \a id. */
    void callTool(const QJsonValue &id, const QJsonObject &params, bool revision);
    /** Sends the result of request \a id in the shape of the request's protocol revision. */
    void sendResult(const QJsonValue &id, QJsonObject result, bool revision);
    /** Sends a JSON-RPC error for request \a id. */
    void sendError(const QJsonValue &id, int code, const QString &message,
                   const QJsonValue &data = QJsonValue());
    /** Emits \a message as one compact line. */
    void send(const QJsonObject &message);
    /** Drops the running call of request \a id. */
    void forget(const QJsonValue &id);
    /** Returns the key of request id \a id in m_calls. */
    static QString keyOf(const QJsonValue &id);

    /** One registered tool. */
    struct Tool
    {
        ToolDefinition definition; //!< What the client sees.
        ToolHandler handler;       //!< What runs on a call.
    };
    QList<Tool> m_tools;                                     //!< Tools in registration order.
    QHash<QString, std::weak_ptr<ToolCall>> m_calls;         //!< Running calls by request id.
};

} // namespace Agent

#endif // AGENT_MCPSERVER_H
