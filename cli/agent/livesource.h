#ifndef AGENT_LIVESOURCE_H
#define AGENT_LIVESOURCE_H

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include "core/addressspacesnapshot.h"
#include "core/clonebrowser.h"
#include "serverproject/twinstructure.h"

class QOpcUaReadResult;

#include "agentsource.h"
#include "serverprofiles.h"
#include "snapshotrunner.h"

class OpcUaService;

namespace Agent {

/**
 * A source answering from a live read-only session to a server of the
 * profiles file or one found by discovery. Never writes to the server.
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
    /** Returns the connection settings of the source. */
    const ServerProfile &profile() const { return m_profile; }
    /** Sets why the connection is allowed, reported as \c allowedBy: "profile" or "discovery". */
    void setAllowedBy(const QString &allowedBy) { m_allowedBy = allowedBy; }
    /** Returns the number of address-space traversals this session ran. */
    int traversalCount() const { return m_traversals; }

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
    /** Outcome of one address-space traversal. */
    struct TraversalResult
    {
        bool ok = false;       //!< Whether anything was captured.
        bool complete = false; //!< Whether the traversal left no gap.
        QStringList reasons;   //!< Gaps of an incomplete traversal.
        int nodes = 0;         //!< Captured nodes.
        qint64 elapsedMs = 0;  //!< Duration of the traversal.
        QString error;         //!< Why nothing was captured.
        SnapshotInput input;   //!< What the traversal captured, as a snapshot is built from.
    };
    /** Receives the outcome of a traversal. */
    using TraversalDone = std::function<void(const TraversalResult &result)>;
    /** Receives the NodeId a reference names, or an error and its detail. */
    using Located = std::function<void(const QString &nodeId, const QString &error, const QString &detail)>;

    /** A call that needs the session's traversal; calls run one after another. */
    struct Job
    {
        CancelToken cancel;              //!< Cancellation of the call.
        quint64 key = 0;                 //!< Pending entry of the call's reply.
        std::function<void(Reply)> run;  //!< Runs the call; answers through its argument.
        Reply reply;                     //!< Guarded reply of the call.
    };

    /** Returns \a reply wrapped so that a session loss answers it once instead; \a key receives its entry. */
    Reply guard(Reply reply, quint64 *key = nullptr);
    /** Drops the pending call \a key without answering it (cancelled calls get no answer). */
    void abandon(quint64 key);
    /** Queues \a run for the call answered through \a reply; \a cancel drops it. */
    void enqueue(CancelToken cancel, Reply reply, std::function<void(Reply)> run);
    /** Starts the next queued call unless one runs. */
    void runNext();
    /** Ends the running call \a serial and starts the next one. */
    void endJob(quint64 serial);
    /** Returns whether the running call was cancelled. */
    bool jobCancelled() const;
    /** Drops the running call unanswered because it was cancelled. */
    void dropCancelledJob();
    /** Browses below \a root down to \a maxDepth levels and at most \a maxNodes nodes into the cache, with \a values and \a dictionaries. */
    void traverse(const QString &root, int maxDepth, int maxNodes, Progress progress, TraversalDone done,
                  bool values = false, bool dictionaries = false);
    /** Merges a finished traversal into the cache and reports it. */
    void handleCloneReady(quint64 requestId, const QList<CloneNode> &nodes, const QStringList &namespaceUris,
                          const CloneCompletion &completion);
    /** Resolves \a ref, browsing unknown levels of a path; \a attempts bounds the traversals. */
    void locate(const QString &ref, Progress progress, Located done, int attempts = -1);
    /** Returns the server spelling of the NodeId \a ref, or an empty string with \a error. */
    QString normalizedNodeId(const QString &ref, QString *error) const;
    /** Returns the cache index of \a ref resolved without the server, or -1. */
    qsizetype cachedIndex(const QString &ref) const;
    /** Returns whether describe_node can answer the cached node at \a index without browsing. */
    bool describable(qsizetype index) const;
    /** Returns the description of the cached node at \a index. */
    QJsonObject cachedDescription(qsizetype index) const;
    /** Returns whether a complete traversal covered \a nodeId. */
    bool covered(const QString &nodeId) const;
    /** Returns whether the cache knows \a index and its descendants down to \a depth levels. */
    bool knownToDepth(qsizetype index, int depth) const;
    /** Returns the coverage member of find and index. */
    QJsonObject coverageOf(int searched, bool complete, const QStringList &reasons, const QString &basis,
                           const QString &rootNodeId, int maxNodes) const;
    /** Answers a find below \a rootNodeId from the cache. */
    void answerFind(const FindFilter &filter, const QString &rootNodeId, const QJsonObject &coverage,
                    const Reply &done) const;
    /** Answers a browse of \a nodeId from the cache. */
    void answerBrowse(const QString &nodeId, int depth, int limit, const Reply &done) const;
    /** Returns the structure layouts of the cache, derived again after a merge. */
    const QHash<QString, Twin::Layout> &layouts() const;
    /** Returns the layout whose binary encoding is \a encodingId, or nullptr. */
    const Twin::Layout *layoutForEncoding(const QString &encodingId) const;

    struct ReadCall;
    /** Resolves the references of \a call from \a next on, then reads them. */
    void resolveReads(const std::shared_ptr<ReadCall> &call, int next);
    /** Reads the resolved references of \a call from position \a start on. */
    void readBatch(const std::shared_ptr<ReadCall> &call, int start);
    /** Builds the answer of \a call, learning unknown structure layouts first. */
    void finishRead(const std::shared_ptr<ReadCall> &call);
    /** Browses each of \a instances whole with values, then finishes \a call. */
    void learnLayouts(const std::shared_ptr<ReadCall> &call, QStringList instances);

    /** Answers an index of \a rootNodeId from the cache. */
    void answerIndex(const QString &rootNodeId, const TraversalResult &result, const QString &basis,
                     int maxNodes, const Reply &done) const;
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
    QString m_allowedBy = QStringLiteral("profile"); //!< What allows the connection.
    RunnerConnection m_connection;        //!< Connection settings resolved from the profile.
    OpcUaService *m_service = nullptr;    //!< Session of the source; null when not connected.
    State m_state = State::Disconnected;  //!< Session state.
    bool m_endpointChosen = false;        //!< Whether connectToEndpoint() was called.
    QTimer m_connectTimer;                //!< Limits discovery and connection.
    Reply m_connectReply;                 //!< Reply of the running connect call.
    QJsonObject m_facts;                  //!< Server facts read after connecting.
    QString m_rootNodeId;                 //!< The profile root in the server's ns= spelling, once connected.
    quint64 m_session = 0;                //!< Counts connects and losses; stale callbacks compare it.
    QHash<QString, QDateTime> m_valueCapturedAt; //!< When each cached value was read.
    QStringList m_namespaces;             //!< NamespaceArray of the server.
    QHash<quint64, Pending> m_pending;    //!< Calls waiting for the server.
    quint64 m_nextPending = 0;            //!< Key of the next pending call.
    Twin::TwinModel m_cache;              //!< Everything browsed in this session.
    int m_traversals = 0;                 //!< Traversals run in this session.
    QSet<QString> m_coveredRoots;         //!< Roots of complete full-depth traversals.
    QList<Job> m_jobs;                    //!< Calls waiting for the traversal.
    bool m_busy = false;                  //!< Whether a call runs.
    quint64 m_jobSerial = 0;              //!< Serial of the running call.
    CancelToken m_jobCancel;              //!< Cancellation of the running call.
    quint64 m_jobKey = 0;                 //!< Pending entry of the running call.
    quint64 m_traversalId = 0;            //!< Request id of the running traversal.
    TraversalDone m_traversalDone;        //!< Receiver of the running traversal; empty when none runs.
    Progress m_traversalProgress;         //!< Progress receiver of the running traversal.
    int m_traversalMaxNodes = 0;          //!< Node limit of the running traversal.
    QString m_traversalRoot;              //!< Root of the running traversal.
    QDateTime m_traversalStarted;         //!< Start time of the running traversal.
    bool m_traversalValues = false;       //!< Whether the running traversal reads values.
    QElapsedTimer m_traversalClock;       //!< Duration of the running traversal.
    bool m_cancelSent = false;            //!< Whether the running traversal was told to stop.
    QTimer m_cancelPoll;                  //!< Watches the running call's cancellation.
    mutable QHash<QString, Twin::Layout> m_layouts; //!< Structure layouts derived from the cache.
    mutable bool m_layoutsDirty = true;   //!< Whether the cache changed since the layouts were derived.
};

} // namespace Agent

#endif // AGENT_LIVESOURCE_H
