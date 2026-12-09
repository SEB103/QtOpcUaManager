#ifndef HOSTSERVER_H
#define HOSTSERVER_H

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>

class QLocalSocket;

namespace ServerHost {

class RuntimeSupervisor;

/** Serves the JSON-line control protocol of the host over a per-user local pipe and drives the supervisor. */
class HostServer : public QObject
{
    Q_OBJECT

public:
    /** Serves \a supervisor (not owned). */
    explicit HostServer(RuntimeSupervisor *supervisor, QObject *parent = nullptr);

    /** Sets the start origin reported in the status: "manual" (default) or "autostart". */
    void setStartedBy(const QString &startedBy) { m_startedBy = startedBy; }

    /** Starts listening on \a pipeName (current user only); false if the pipe cannot be created. */
    bool listen(const QString &pipeName);

    /** Last listen error text. */
    QString errorString() const { return m_server.errorString(); }

signals:
    /** The host should end: a stop request was answered and the runtime has stopped. */
    void quitRequested();

private:
    struct Connection
    {
        QByteArray buffer;
    };

    void onNewConnection();
    void onReadyRead(QLocalSocket *socket);
    void onDisconnected(QLocalSocket *socket);
    void handleLine(QLocalSocket *socket, const QByteArray &line);
    void handleDeploy(QLocalSocket *socket, const QJsonObject &request);
    void onDeployFinished(bool ok, bool fellBack, const QString &error);
    void onStatusChanged();
    void onDiagnostics(const QJsonObject &diagnostics);
    void send(QLocalSocket *socket, const QJsonObject &object, bool flush = false);
    QJsonObject fullStatus() const;
    QJsonObject okAnswer() const;
    QJsonObject errorAnswer(const QString &error) const;

    RuntimeSupervisor *m_supervisor;
    QString m_startedBy = QStringLiteral("manual");
    QLocalServer m_server;
    QHash<QLocalSocket *, Connection> m_connections;
    QSet<QLocalSocket *> m_subscribers;
    QPointer<QLocalSocket> m_deployClient;
    bool m_deployPending = false;
    bool m_stopRequested = false;
};

} // namespace ServerHost

#endif // HOSTSERVER_H
