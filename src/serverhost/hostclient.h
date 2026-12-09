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

/** Client of the host control pipe: blocking single requests and an asynchronous subscription. */
class HostClient : public QObject
{
    Q_OBJECT

public:
    /** Targets the pipe \a pipeName (default: the per-user host pipe). */
    explicit HostClient(const QString &pipeName = controlPipeName(), QObject *parent = nullptr);

    /** Sends \a request on a private connection and blocks for the one-line answer; waits up to \a timeoutMs (negative: until the connection drops). Returns nullopt and fills \a error on failure. */
    std::optional<QJsonObject> call(const QJsonObject &request, int timeoutMs, QString *error);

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
