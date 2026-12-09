#ifndef HOSTCLIENT_H
#define HOSTCLIENT_H

#include <QByteArray>
#include <QJsonObject>
#include <QLocalSocket>
#include <QObject>
#include <QString>

#include <optional>

#include "hostpaths.h"

namespace ServerHost {

/** Why HostClient::call() returned no answer. */
enum class CallFailure {
    None,          /**< An answer arrived. */
    NotConnected,  /**< No host accepted the connection. */
    Timeout,       /**< Connected, but the answer did not arrive in time (the host may be busy). */
    Closed,        /**< The host closed the connection without answering. */
    InvalidAnswer  /**< The answer was not a JSON object. */
};

/** Result of asking the control pipe for the host status. */
struct HostProbe
{
    bool up = false;       /**< A host answered the status request. */
    bool busy = false;     /**< A host accepted the connection but did not answer in time; it is not down. */
    bool mismatch = false; /**< A host answered, but speaks another protocol version. */
    QString hostVersion;   /**< Version reported with a protocol mismatch. */
    QJsonObject status;    /**< The host's status object (valid when up). */
};

/** Returns true if \a answer is the host's protocol-mismatch refusal. */
bool isProtocolMismatch(const QJsonObject &answer);

/** Asks the host on \a pipeName for its status, waiting up to \a timeoutMs for the answer. */
HostProbe probeHost(int timeoutMs, const QString &pipeName = controlPipeName());

/** Client of the host control pipe: blocking single requests and an asynchronous subscription. */
class HostClient : public QObject
{
    Q_OBJECT

public:
    /** Targets the pipe \a pipeName (default: the per-user host pipe). */
    explicit HostClient(const QString &pipeName = controlPipeName(), QObject *parent = nullptr);

    /** Sends \a request on a private connection and blocks for the one-line answer; waits up to \a timeoutMs (negative: until the connection drops). Returns nullopt and fills \a error and \a failure on failure. */
    std::optional<QJsonObject> call(const QJsonObject &request, int timeoutMs, QString *error,
                                    CallFailure *failure = nullptr);

    /** Opens a persistent connection and subscribes; status and diagnostics arrive via the signals. */
    bool subscribe();

signals:
    /** A status object arrived (the subscribe answer or a push). */
    void statusReceived(const QJsonObject &status);

    /** A diagnostics object arrived. */
    void diagnosticsReceived(const QJsonObject &diagnostics);

    /** The subscription connection dropped. */
    void disconnected();

private:
    void onReadyRead();

    QString m_pipeName;
    QLocalSocket m_socket;
    QByteArray m_buffer;
};

} // namespace ServerHost

#endif // HOSTCLIENT_H
