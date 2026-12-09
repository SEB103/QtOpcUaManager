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
 */
std::optional<QJsonObject> HostClient::call(const QJsonObject &request, int timeoutMs, QString *error)
{
    const auto fail = [error](const QString &text) -> std::optional<QJsonObject> {
        if (error)
            *error = text;
        return std::nullopt;
    };

    QLocalSocket socket;
    socket.connectToServer(m_pipeName);
    if (!socket.waitForConnected(timeoutMs < 0 ? 5000 : qMin(timeoutMs, 5000)))
        return fail(QStringLiteral("cannot connect to the host: %1").arg(socket.errorString()));

    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QElapsedTimer timer;
    timer.start();
    QByteArray buffer;
    while (!buffer.contains('\n')) {
        int slice = 200;
        if (timeoutMs >= 0) {
            const qint64 remaining = timeoutMs - timer.elapsed();
            if (remaining <= 0)
                return fail(QStringLiteral("timed out waiting for the host"));
            slice = int(qMin<qint64>(remaining, 200));
        }
        if (socket.waitForReadyRead(slice)) {
            buffer += socket.readAll();
        } else if (socket.state() != QLocalSocket::ConnectedState) {
            buffer += socket.readAll();
            if (!buffer.contains('\n'))
                return fail(QStringLiteral("the host closed the connection"));
        }
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(buffer.left(buffer.indexOf('\n')), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return fail(QStringLiteral("invalid answer from the host"));
    return document.object();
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
