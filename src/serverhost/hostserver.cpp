#include "hostserver.h"

#include "hostclient.h"
#include "hostprotocol.h"
#include "hostslot.h"
#include "hostpaths.h"
#include "runtimesupervisor.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QLocalSocket>

namespace ServerHost {

/*!
 * \brief Creates the server and wires the supervisor signals.
 *
 * \param supervisor The supervisor to drive; it must outlive the server.
 * \param parent The QObject parent.
 */
HostServer::HostServer(RuntimeSupervisor *supervisor, QObject *parent)
    : QObject(parent)
    , m_supervisor(supervisor)
{
    connect(&m_server, &QLocalServer::newConnection, this, &HostServer::onNewConnection);
    connect(m_supervisor, &RuntimeSupervisor::statusChanged, this, &HostServer::onStatusChanged);
    connect(m_supervisor, &RuntimeSupervisor::diagnosticsReceived, this, &HostServer::onDiagnostics);
    connect(m_supervisor, &RuntimeSupervisor::deployFinished, this, &HostServer::onDeployFinished);
    connect(m_supervisor, &RuntimeSupervisor::stopped, this, [this] {
        if (m_stopRequested)
            emit quitRequested();
    });
}

/*!
 * \brief Starts listening on the per-user pipe.
 *
 * A stale pipe left by a crashed host is removed once and listening is retried. On Windows
 * QLocalServer accepts several pipe instances of one name, so listen() itself does not detect
 * a second host; the caller's per-user instance mutex (named after the pipe) guarantees that
 * no other live host serves it.
 *
 * \param pipeName The local pipe name.
 */
bool HostServer::listen(const QString &pipeName)
{
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    if (m_server.listen(pipeName))
        return true;
    QLocalServer::removeServer(pipeName);
    return m_server.listen(pipeName);
}

/*!
 * \brief Accepts pending connections and starts reading their lines.
 */
void HostServer::onNewConnection()
{
    while (QLocalSocket *socket = m_server.nextPendingConnection()) {
        m_connections.insert(socket, Connection());
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { onReadyRead(socket); });
        connect(socket, &QLocalSocket::disconnected, this, [this, socket] { onDisconnected(socket); });
    }
}

/*!
 * \brief Reads complete lines from \a socket and dispatches them.
 *
 * \param socket The connection that has data.
 */
void HostServer::onReadyRead(QLocalSocket *socket)
{
    auto it = m_connections.find(socket);
    if (it == m_connections.end())
        return;
    it->buffer += socket->readAll();
    int newline;
    while ((it = m_connections.find(socket)) != m_connections.end()
           && (newline = it->buffer.indexOf('\n')) >= 0) {
        const QByteArray line = it->buffer.left(newline).trimmed();
        it->buffer.remove(0, newline + 1);
        if (!line.isEmpty())
            handleLine(socket, line);
    }
}

/*!
 * \brief Forgets \a socket and schedules its deletion.
 *
 * \param socket The disconnected connection.
 */
void HostServer::onDisconnected(QLocalSocket *socket)
{
    m_connections.remove(socket);
    m_subscribers.remove(socket);
    socket->deleteLater();
}

/*!
 * \brief Builds the status object including the host identity fields.
 */
QJsonObject HostServer::fullStatus() const
{
    QJsonObject status = m_supervisor->status();
    status.insert(QStringLiteral("hostPid"), double(QCoreApplication::applicationPid()));
    status.insert(QStringLiteral("hostExe"), QCoreApplication::applicationFilePath());
    status.insert(QStringLiteral("hostVersion"), QCoreApplication::applicationVersion());
    status.insert(QStringLiteral("startedBy"), m_startedBy);
    status.insert(QStringLiteral("protocol"), kProtocolVersion);
    status.insert(QStringLiteral("runtimePid"), double(m_supervisor->runtimePid()));
    return status;
}

/*!
 * \brief Returns an answer with ok=true and the protocol version.
 */
QJsonObject HostServer::okAnswer() const
{
    return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("protocol"), kProtocolVersion}};
}

/*!
 * \brief Returns an answer with ok=false and \a error.
 *
 * \param error The error text.
 */
QJsonObject HostServer::errorAnswer(const QString &error) const
{
    return QJsonObject{{QStringLiteral("ok"), false},
                       {QStringLiteral("error"), error},
                       {QStringLiteral("protocol"), kProtocolVersion}};
}

/*!
 * \brief Writes \a object as one line to \a socket, optionally flushing it to the pipe.
 *
 * \param socket The target connection; ignored when null or not connected.
 * \param object The JSON object to send.
 * \param flush Wait until the bytes are written (used before the host exits).
 */
void HostServer::send(QLocalSocket *socket, const QJsonObject &object, bool flush)
{
    if (!socket || socket->state() != QLocalSocket::ConnectedState)
        return;
    socket->write(QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n');
    if (flush) {
        socket->flush();
        socket->waitForBytesWritten(1000);
    }
}

/*!
 * \brief Parses and executes one request line.
 *
 * \param socket The requesting connection.
 * \param line The request line without the newline.
 */
void HostServer::handleLine(QLocalSocket *socket, const QByteArray &line)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        send(socket, errorAnswer(parseError.error != QJsonParseError::NoError
                                     ? QStringLiteral("malformed JSON: %1").arg(parseError.errorString())
                                     : QStringLiteral("request must be a JSON object")));
        return;
    }
    const QJsonObject request = document.object();

    const QJsonValue protocol = request.value(QStringLiteral("protocol"));
    if (!protocol.isUndefined() && protocol.toInt(-1) != kProtocolVersion) {
        QJsonObject answer = errorAnswer(QStringLiteral("protocol mismatch"));
        answer.insert(QStringLiteral("hostVersion"), QCoreApplication::applicationVersion());
        send(socket, answer);
        return;
    }

    const QString cmd = request.value(QStringLiteral("cmd")).toString();
    if (cmd == QLatin1String(Command::Status)) {
        QJsonObject answer = okAnswer();
        answer.insert(QStringLiteral("status"), fullStatus());
        send(socket, answer);
    } else if (cmd == QLatin1String(Command::Deploy)) {
        handleDeploy(socket, request);
    } else if (cmd == QLatin1String(Command::Restart)) {
        m_supervisor->restart();
        QJsonObject answer = okAnswer();
        answer.insert(QStringLiteral("status"), fullStatus());
        send(socket, answer);
    } else if (cmd == QLatin1String(Command::ClearWarning)) {
        m_supervisor->clearDeployWarning();
        QJsonObject answer = okAnswer();
        answer.insert(QStringLiteral("status"), fullStatus());
        send(socket, answer);
    } else if (cmd == QLatin1String(Command::Subscribe)) {
        m_subscribers.insert(socket);
        QJsonObject answer = okAnswer();
        answer.insert(QStringLiteral("status"), fullStatus());
        send(socket, answer);
    } else if (cmd == QLatin1String(Command::Stop)) {
        // Answer first and flush: the host exits right after the runtime has stopped.
        send(socket, okAnswer(), true);
        m_stopRequested = true;
        m_supervisor->logHostMessage(QStringLiteral("stop requested over the control pipe"));
        m_supervisor->stop();
    } else {
        send(socket, errorAnswer(QStringLiteral("unknown command '%1'").arg(cmd)));
    }
}

/*!
 * \brief Validates the staging directory and hands it to the supervisor.
 *
 * The answer is sent from onDeployFinished(); a second deploy while one is pending is rejected at once.
 *
 * \param socket The requesting connection.
 * \param request The deploy request carrying "staging".
 */
void HostServer::handleDeploy(QLocalSocket *socket, const QJsonObject &request)
{
    if (m_deployPending) {
        send(socket, errorAnswer(QStringLiteral("a deploy is already in progress")));
        return;
    }
    const StageResult staged = loadStaged(slotDir(), request.value(QStringLiteral("staging")).toString());
    if (!staged.ok) {
        send(socket, errorAnswer(staged.error.isEmpty() ? QStringLiteral("invalid staging directory")
                                                         : staged.error));
        return;
    }
    m_deployPending = true;
    m_deployClient = socket;
    m_supervisor->deploy(staged);
}

/*!
 * \brief Answers the pending deploy request once the supervisor finished it.
 *
 * \param ok True when the new project is running.
 * \param fellBack True when the previous project was restored.
 * \param error The failure description, empty on success.
 */
void HostServer::onDeployFinished(bool ok, bool fellBack, const QString &error)
{
    if (!m_deployPending)
        return;
    m_deployPending = false;
    QJsonObject answer = okAnswer();
    answer.insert(QStringLiteral("ok"), ok);
    answer.insert(QStringLiteral("fellBack"), fellBack);
    answer.insert(QStringLiteral("error"), error);
    answer.insert(QStringLiteral("status"), fullStatus());
    // The requester may be gone; the guarded pointer is null then and nothing is written.
    send(m_deployClient.data(), answer);
    m_deployClient.clear();
}

/*!
 * \brief Pushes the new status to every subscriber.
 */
void HostServer::onStatusChanged()
{
    if (m_subscribers.isEmpty())
        return;
    const QJsonObject push{{QStringLiteral("type"), QStringLiteral("status")},
                           {QStringLiteral("status"), fullStatus()}};
    const auto subscribers = m_subscribers;
    for (QLocalSocket *socket : subscribers)
        send(socket, push);
}

/*!
 * \brief Forwards a runtime diagnostics object to every subscriber.
 *
 * \param diagnostics The diagnostics object as emitted by the supervisor.
 */
void HostServer::onDiagnostics(const QJsonObject &diagnostics)
{
    if (m_subscribers.isEmpty())
        return;
    QJsonObject push = diagnostics;
    push.insert(QStringLiteral("type"), QStringLiteral("diagnostics"));
    const auto subscribers = m_subscribers;
    for (QLocalSocket *socket : subscribers)
        send(socket, push);
}

} // namespace ServerHost
