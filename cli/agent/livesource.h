#ifndef AGENT_LIVESOURCE_H
#define AGENT_LIVESOURCE_H

#include <QHash>
#include <QJsonObject>
#include <QStringList>
#include <QTimer>

#include "agentsource.h"
#include "serverprofiles.h"
#include "snapshotrunner.h"

class OpcUaService;

namespace Agent {

/**
 * A source answering from a live read-only session to a server of the
 * profiles file. Never writes to the server.
 */
class LiveSource : public AgentSource
{
    Q_OBJECT

public:
    /** Life cycle of the session. */
    enum class State { Disconnected, Connecting, Connected, SessionLost };

    /** Creates a disconnected source for \a profile, named like the profile. */
    explicit LiveSource(const ServerProfile &profile, QObject *parent = nullptr);
    /** Closes an open session. */
    ~LiveSource() override;

    QString kind() const override;
    QJsonObject status() const override;
    /** Returns the session state. */
    State state() const { return m_state; }

    /** Opens the session; \a reply gets the server facts or the reason of a failure. */
    void connectToServer(Reply reply);
    /** Closes the session; pending calls end with "disconnected". */
    void disconnectFromServer(Reply reply);

    void serverInfo(CancelToken cancel, Reply reply) override;
    void browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply) override;
    void find(const FindFilter &filter, const QString &rootRef, int budget, CancelToken cancel,
              Progress progress, Reply reply) override;
    void index(const QString &rootRef, int maxNodes, CancelToken cancel, Progress progress,
               Reply reply) override;
    void describeNode(const QString &ref, CancelToken cancel, Reply reply) override;
    void describeType(const QString &ref, CancelToken cancel, Reply reply) override;
    void read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply) override;
    void exportSubtree(const QString &rootRef, const QString &filePath, bool values, int maxNodes,
                       CancelToken cancel, Progress progress, Reply reply) override;

private:
    /** Returns \a reply wrapped so that a session loss answers it once instead. */
    Reply guard(Reply reply);
    /** Answers \a reply with the state's error and returns false unless connected. */
    bool ensureConnected(const Reply &reply) const;
    /** Picks the endpoint matching the profile's security and connects. */
    void handleEndpoints(const QList<QOpcUaEndpointDescription> &endpoints);
    /** Reacts to the session opening or closing. */
    void handleConnected(bool connected);
    /** Ends a connection attempt with \a error. */
    void failConnect(const QString &error);
    /** Ends every pending call with \a error and drops the service. */
    void dropSession(State next, const QString &error, const QString &detail);
    /** Reads namespaces, BuildInfo and limits, then answers the connect call. */
    void readServerFacts();
    /** Returns the facts connect and server_info report. */
    QJsonObject facts() const;
    /** Returns attribute-error counts found so far, by "attribute: status". */
    QJsonObject quirks() const;
    /** Returns the root of browse paths and the default scope of find. */
    QString rootNodeId() const;

    /** A call waiting for the server. */
    struct Pending
    {
        std::shared_ptr<bool> answered; //!< Set once the call was answered.
        Reply reply;                    //!< The caller's reply.
    };

    ServerProfile m_profile;              //!< Profile the source belongs to.
    RunnerConnection m_connection;        //!< Connection settings resolved from the profile.
    OpcUaService *m_service = nullptr;    //!< Session of the source; null when not connected.
    State m_state = State::Disconnected;  //!< Session state.
    bool m_endpointChosen = false;        //!< Whether connectToEndpoint() was called.
    QTimer m_connectTimer;                //!< Limits discovery and connection.
    Reply m_connectReply;                 //!< Reply of the running connect call.
    QJsonObject m_facts;                  //!< Server facts read after connecting.
    QStringList m_namespaces;             //!< NamespaceArray of the server.
    QHash<quint64, Pending> m_pending;    //!< Calls waiting for the server.
    quint64 m_nextPending = 0;            //!< Key of the next pending call.
    Twin::TwinModel m_cache;              //!< Everything browsed in this session.
};

} // namespace Agent

#endif // AGENT_LIVESOURCE_H
