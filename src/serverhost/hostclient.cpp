#include "hostclient.h"

#include "hostprotocol.h"

#include <QElapsedTimer>
#include <QJsonDocument>

namespace ServerHost {

/*!
 * \brief Creates a client for \a pipeName.
 *
 * \param pipeName The control pipe name.
 * \param parent The QObject parent.
 */
HostClient::HostClient(const QString &pipeName, QObject *parent)
    : QObject(parent)
    , m_pipeName(pipeName)
{
    connect(&m_socket, &QLocalSocket::readyRead, this, &HostClient::onReadyRead);
    connect(&m_socket, &QLocalSocket::disconnected, this, &HostClient::disconnected);
}

/*!
 * \brief Sends one request and blocks for the one-line answer.
 *
 * Uses a private socket so it never interferes with a subscription. A negative \a timeoutMs waits
 * until the answer arrives or the connection drops (the connect itself is bounded by 5 s).
 *
 * \param request The request object.
 * \param timeoutMs Maximum wait in milliseconds; negative waits indefinitely.
 * \param error Receives the failure text when nullopt is returned; may be null.
 * \param failure Receives why no answer arrived (None on success); may be null.
 */
std::optional<QJsonObject> HostClient::call(const QJsonObject &request, int timeoutMs, QString *error,
                                            CallFailure *failure)
{
    if (failure)
        *failure = CallFailure::None;
    const auto fail = [error, failure](CallFailure why, const QString &text) -> std::optional<QJsonObject> {
        if (error)
            *error = text;
        if (failure)
            *failure = why;
        return std::nullopt;
    };

    QLocalSocket socket;
    socket.connectToServer(m_pipeName);
    if (!socket.waitForConnected(timeoutMs < 0 ? 5000 : qMin(timeoutMs, 5000)))
        return fail(CallFailure::NotConnected,
                    QStringLiteral("cannot connect to the host: %1").arg(socket.errorString()));

    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer timer;
    timer.start();
    QByteArray buffer;
    while (!buffer.contains('\n')) {
        int slice = 200;
        if (timeoutMs >= 0) {
            const qint64 remaining = timeoutMs - timer.elapsed();
            if (remaining <= 0)
                return fail(CallFailure::Timeout, QStringLiteral("timed out waiting for the host"));
            slice = int(qMin<qint64>(remaining, 200));
        }
        if (socket.waitForReadyRead(slice)) {
            buffer += socket.readAll();
        } else if (socket.state() != QLocalSocket::ConnectedState) {
            buffer += socket.readAll();
            if (!buffer.contains('\n'))
                return fail(CallFailure::Closed, QStringLiteral("the host closed the connection"));
        }
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(buffer.left(buffer.indexOf('\n')), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return fail(CallFailure::InvalidAnswer, QStringLiteral("invalid answer from the host"));
    return document.object();
}

/*!
 * \brief Returns true if \a answer is the host's refusal of a request in another protocol version.
 *
 * \param answer The answer object.
 */
bool isProtocolMismatch(const QJsonObject &answer)
{
    return !answer.value(QStringLiteral("ok")).toBool()
           && answer.value(QStringLiteral("error")).toString() == QLatin1String("protocol mismatch");
}

/*!
 * \brief Asks the host for its status and classifies the result.
 *
 * A host that accepts the connection but does not answer within \a timeoutMs is reported as
 * busy, never as down: it is alive (its event loop is blocked, for example by a deploy commit)
 * and still owns its slot. Only a failed connection means that no host runs.
 *
 * \param timeoutMs Maximum time to wait for the answer in milliseconds.
 * \param pipeName The control pipe name.
 */
HostProbe probeHost(int timeoutMs, const QString &pipeName)
{
    HostProbe result;
    HostClient client(pipeName);
    QString error;
    CallFailure failure = CallFailure::None;
    const QJsonObject request{{QStringLiteral("protocol"), kProtocolVersion},
                              {QStringLiteral("cmd"), QLatin1String(Command::Status)}};
    const std::optional<QJsonObject> answer = client.call(request, timeoutMs, &error, &failure);
    if (!answer) {
        result.busy = failure == CallFailure::Timeout;
        return result;
    }
    if (isProtocolMismatch(*answer)) {
        result.mismatch = true;
        result.hostVersion = answer->value(QStringLiteral("hostVersion")).toString();
        return result;
    }
    result.up = answer->value(QStringLiteral("ok")).toBool();
    result.status = answer->value(QStringLiteral("status")).toObject();
    return result;
}

/*!
 * \brief Connects and sends the subscribe request.
 *
 * Returns false when the connection cannot be made within 3 s.
 */
bool HostClient::subscribe()
{
    m_buffer.clear();
    m_socket.abort();
    m_socket.connectToServer(m_pipeName);
    if (!m_socket.waitForConnected(3000))
        return false;
    const QJsonObject request{{QStringLiteral("protocol"), kProtocolVersion},
                              {QStringLiteral("cmd"), QLatin1String(Command::Subscribe)}};
    m_socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    return true;
}

/*!
 * \brief Splits incoming data into lines and emits the matching signals.
 */
void HostClient::onReadyRead()
{
    m_buffer += m_socket.readAll();
    int newline;
    while ((newline = m_buffer.indexOf('\n')) >= 0) {
        const QByteArray line = m_buffer.left(newline);
        m_buffer.remove(0, newline + 1);
        const QJsonObject object = QJsonDocument::fromJson(line).object();
        const QString type = object.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("diagnostics"))
            emit diagnosticsReceived(object);
        else if (type == QLatin1String("status") || object.contains(QStringLiteral("status")))
            emit statusReceived(object.value(QStringLiteral("status")).toObject());
    }
}

} // namespace ServerHost
