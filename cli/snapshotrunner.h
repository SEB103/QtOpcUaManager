#ifndef SNAPSHOTRUNNER_H
#define SNAPSHOTRUNNER_H

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QOpcUaEndpointDescription>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "core/clonebrowser.h"
#include "core/snapshotrequest.h"

class OpcUaService;

/** Where and how the runner connects. */
struct RunnerConnection
{
    /** Discovery URL of the server, e.g. "opc.tcp://10.10.1.2:4840". */
    QString endpointUrl;
    /** Required message security mode: "None", "Sign" or "SignAndEncrypt" (any case). */
    QString securityMode = QStringLiteral("None");
    /** Required security policy URI suffix, e.g. "Basic256Sha256"; empty accepts any. */
    QString securityPolicy;
    /** User name for username authentication; empty selects anonymous authentication. */
    QString userName;
    /** Password for username authentication; never logged or reported. */
    QString password;
    /** Whether advertised endpoint URLs are moved to the host of endpointUrl. */
    bool rewriteEndpointUrl = true;
    /** Time allowed for endpoint discovery and connection, in milliseconds. */
    int connectTimeoutMs = 30000;
};

/** One endpoint offered by a server. */
struct EndpointInfo
{
    /** Endpoint URL as advertised (or rewritten). */
    QString endpointUrl;
    /** Message security mode name, e.g. "None". */
    QString securityMode;
    /** Security policy URI. */
    QString securityPolicy;
    /** Accepted user token types, e.g. "Anonymous", "UserName". */
    QStringList userTokenTypes;
    /** Relative security level reported by the server. */
    int securityLevel = 0;
};

/** Outcome of one runner operation. */
struct RunnerResult
{
    /** How the operation ended. */
    enum class Outcome {
        /** Finished with a complete result. */
        Complete,
        /** A result was written, but it is incomplete (see details). */
        Incomplete,
        /** Cancelled; nothing was written. */
        Cancelled,
        /** Failed; nothing was written. */
        Error
    };
    /** How the operation ended. */
    Outcome outcome = Outcome::Error;
    /** Reason of an error; empty otherwise. */
    QString error;
    /** Operation-specific result members (endpoints, completion counters, output path). */
    QJsonObject details;
};

Q_DECLARE_METATYPE(RunnerResult)

/** Returns the description of \a endpoint. */
EndpointInfo describeEndpoint(const QOpcUaEndpointDescription &endpoint);

/** Returns \a endpoint as a JSON object. */
QJsonObject endpointJson(const EndpointInfo &endpoint);

/**
 * Returns the index of the first of \a endpoints whose security mode and
 * policy match \a connection, or -1 with \a offered listing what the server
 * offers ("url mode/policy; ...").
 */
int selectEndpoint(const QList<QOpcUaEndpointDescription> &endpoints,
                   const RunnerConnection &connection, QString *offered);

/** Returns the requested security of \a connection as "mode" or "mode/policy". */
QString wantedSecurity(const RunnerConnection &connection);

/**
 * Runs one headless operation against an OPC UA server through OpcUaService:
 * listing its endpoints or taking an address-space snapshot into a file.
 * Read-only: no operation writes to the server. One runner runs one operation.
 */
class SnapshotRunner : public QObject
{
    Q_OBJECT

public:
    /** Creates an idle runner. */
    explicit SnapshotRunner(QObject *parent = nullptr);
    /** Releases the OPC UA service. */
    ~SnapshotRunner() override;

    /** Lists the endpoints of the server at \a connection; finished() carries details["endpoints"]. */
    void listEndpoints(const RunnerConnection &connection);
    /** Takes the snapshot described by \a request and writes it to \a outputPath. */
    void takeSnapshot(const RunnerConnection &connection, const SnapshotRequest &request,
                      const QString &outputPath);
    /** Cancels the running operation; it finishes as Cancelled without writing. */
    void cancel();

signals:
    /** Emitted when the address-space browse has been requested. */
    void browseStarted();
    /** Emitted periodically during the browse with its \a progress. */
    void progress(const CloneProgress &progress);
    /** Emitted once when the operation has ended, after the session was closed. */
    void finished(const RunnerResult &result);

private:
    /** Phase of the running operation. */
    enum class Phase { Idle, Endpoints, Connecting, Browsing, Finishing };

    /** Creates the service for \a connection and requests the endpoints. */
    void start(const RunnerConnection &connection);
    /** Reports \a endpoints or connects to the one matching the requested security. */
    void handleEndpoints(const QList<QOpcUaEndpointDescription> &endpoints);
    /** Ends discovery or connection with the service error \a error. */
    void handleError(const QString &error);
    /** Starts the browse once \a connected; finishes once disconnected at the end. */
    void handleConnected(bool connected);
    /** Writes the snapshot of a finished browse and reports its outcome. */
    void handleSnapshot(quint64 requestId, const QList<CloneNode> &nodes,
                        const QStringList &namespaceUris, const CloneCompletion &completion);
    /** Stores the result and closes the session; finished() follows asynchronously. */
    void finish(RunnerResult::Outcome outcome, const QString &error = QString(),
                const QJsonObject &details = QJsonObject());
    /** Emits finished() once. */
    void emitFinished();

    OpcUaService *m_service = nullptr; //!< Owned service of this operation.
    QTimer m_connectTimer;             //!< Limits discovery and connection.
    QTimer m_disconnectTimer;          //!< Limits waiting for the session to close.
    Phase m_phase = Phase::Idle;       //!< Phase of the running operation.
    bool m_listOnly = false;           //!< listEndpoints() rather than takeSnapshot().
    bool m_connected = false;          //!< Whether the session is open.
    bool m_done = false;               //!< Whether finished() was emitted.
    RunnerConnection m_connection;     //!< Connection of the running operation.
    SnapshotRequest m_request;         //!< Scope and options of the snapshot.
    QString m_outputPath;              //!< File the snapshot is written to.
    QDateTime m_created;               //!< Time the browse started, written into the file.
    RunnerResult m_result;             //!< Result reported by finished().
};

#endif // SNAPSHOTRUNNER_H
