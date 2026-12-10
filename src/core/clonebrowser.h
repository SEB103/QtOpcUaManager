#ifndef CLONEBROWSER_H
#define CLONEBROWSER_H

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMetaType>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <QOpcUaReadResult>
#include <QOpcUaReferenceDescription>
#include <QtOpcUa/qopcuatype.h>

#include "datatyperesolver.h"
#include "directbrowseconnection.h"
#include "twinfactsreader.h"
#include "typecatalogreader.h"

class BrowseProvider;
struct BrowseResultItem;
class QOpcUaClient;
class QOpcUaNode;
class QTimer;

/** Outcome of one requested attribute read of a captured node. */
struct AttributeOutcome
{
    /** The requested attribute. */
    QOpcUa::NodeAttribute attribute = QOpcUa::NodeAttribute::None;
    /** Whether a per-attribute result arrived; false while pending or after a failed request. */
    bool answered = false;
    /** StatusCode of the result, or the service-level status when the request failed. */
    quint32 status = 0;
};

/** What became of the Browse of a captured node. */
enum class BrowseOutcome {
    /** Not decided yet (or the traversal ended before the Browse ran). */
    Pending,
    /** Browsed; its children are the server's answer. */
    Browsed,
    /** The Browse failed; CloneNode::browseStatus holds its StatusCode. */
    Failed,
    /** Not browsed: a scalar of a simple type skipped by the leaf-probe heuristic. */
    LeafHeuristic,
    /** Not browsed: the node lies at the depth limit. */
    DepthLimit,
    /** Not browsed: built from (or expanded by) a template array element. */
    Template
};

/**
 * One browsed node captured for an address-space clone.
 *
 * A neutral value type carried from the OPC UA worker thread to the GUI so the
 * server-project builder can recreate the node. It keeps the attributes as
 * read from the server, together with the status of each read, so a missing
 * value is never mistaken for a real one.
 */
struct CloneNode
{
    /** Original server node id. */
    QString nodeId;

    /** Original parent node id; empty for a direct child of the browse root. */
    QString parentNodeId;

    /** Further hierarchical parents referencing this node; it is captured only once. */
    QStringList additionalParentIds;

    /** Browse name reported by the server. */
    QString browseName;

    /** Namespace index of the browse name. */
    quint16 browseNameNamespace = 0;

    /** Display name reported by the server. */
    QString displayName;

    /** Integer value of QOpcUa::NodeClass. */
    int nodeClass = 0;

    /** Reference type of the parent reference, e.g. "ns=0;i=47" (HasComponent); empty for a captured root. */
    QString referenceTypeId;

    /** TypeDefinition node id from the browse reference, e.g. "ns=0;i=63". */
    QString typeDefinitionId;

    /** Variable DataType node id as read from the server, e.g. "ns=0;i=6"; empty for non-variables. */
    QString dataTypeId;

    /** Name and OPC UA base type of \c dataTypeId; unresolved when not determinable. */
    ResolvedDataType resolvedDataType;

    /** OPC UA ValueRank: -1 scalar, >=1 array. */
    int valueRank = -1;

    /** ArrayDimensions attribute; empty when not provided. */
    QList<quint32> arrayDimensions;

    /** AccessLevel attribute bits, or -1 when not read. */
    int accessLevel = -1;

    /** UserAccessLevel attribute bits, or -1 when not read. */
    int userAccessLevel = -1;

    /** Current value for variables: a scalar QVariant or a QVariantList array; invalid when not read. */
    QVariant value;

    /** Status code of the Value read (QOpcUa::UaStatusCode); Good when read successfully. */
    quint32 valueStatus = 0;

    /** Source timestamp of the value, when provided. */
    QDateTime sourceTimestamp;

    /** Server timestamp of the value, when provided. */
    QDateTime serverTimestamp;

    /** Whether a response to the Value read arrived; valueStatus is meaningful only then. */
    bool valueRead = false;

    /** Whether the Value was deliberately not read because the DataType is a structure. */
    bool valueSkipped = false;

    /** Whether the node was built from a template array element instead of being browsed. */
    bool synthesized = false;

    /** For a synthesized variable: whether its metadata was copied from its template node. */
    bool metadataFromTemplate = false;

    /** For a synthesized node: the array element whose subtree it belongs to. */
    QString expansionElementId;

    /** Set while traversing for a synthesized node the server does not have; never published. */
    bool missing = false;

    /**
     * Whether the server does not provide the DataType of this variable although
     * its members are browsable, e.g. a CODESYS structure that contains a
     * function block instance. Such a container is not a failed read.
     */
    bool dataTypeNotProvided = false;

    /** Whether a read response for this variable arrived. */
    bool attributesRead = false;

    /** Failed reads as "Attribute: Status" texts, e.g. "Value: BadNotReadable". */
    QStringList attributeErrors;

    /** Outcome of every requested attribute read, in request order; see CloneAttributes. */
    QList<AttributeOutcome> attributeOutcomes;

    /** What became of the Browse of this node. */
    BrowseOutcome browseOutcome = BrowseOutcome::Pending;

    /** StatusCode of a failed Browse; 0 otherwise. */
    quint32 browseStatus = 0;

    /** Position among the references of the parent's Browse, in server order; -1 when unknown. */
    int browseIndex = -1;

    /** Whether the node limit dropped children of this node. */
    bool childrenTruncated = false;

    /** For a node built or expanded from a template: the template node it follows. */
    QString templateNodeId;

    /** Whether this node's Value was read as the probe of its structure DataType. */
    bool structureProbe = false;

    /** Browse failure of this node ("Status" text); empty when browsed or not browsed. */
    QString browseError;

    /** Whether the node is a FolderType object. */
    bool isFolder = false;

    /** Whether the node is a variable. */
    bool isVariable = false;
};

Q_DECLARE_METATYPE(CloneNode)
Q_DECLARE_METATYPE(QList<CloneNode>)

/** One node of a captured type dictionary: the dictionary, a property or a description. */
struct TypeDictionaryNode
{
    /** The node with its attributes and value, as a captured node. */
    CloneNode node;
    /** Encodings whose HasDescription reference names this node. */
    QStringList descriptionOf;
};

/** How thoroughly a traversal explores the address space. */
enum class TraversalProfile {
    /** Fast, for Server Studio clones: leaf probes and template-built arrays allowed. */
    Clone,
    /**
     * Every node in scope is browsed as soon as it is found, independently of
     * its attributes; no leaf probes, no template-built nodes, no array limit.
     */
    Strict
};

/** Limits of one clone traversal. */
struct CloneOptions
{
    /** How thoroughly the address space is explored; Strict overrides the heuristic options. */
    TraversalProfile profile = TraversalProfile::Clone;
    /**
     * Whether one Value of each structure DataType is read as its probe, even
     * when readValues is off; the other instances keep no Value.
     */
    bool probeStructureValues = false;
    /**
     * Whether Browse runs over an own open62541 session when setDirectBrowse()
     * provided a usable connection; false forces Qt OPC UA.
     */
    bool useDirectBrowse = true;
    /** Maximum number of captured nodes; reaching it marks the result Truncated. */
    int maxNodes = 200000;
    /** Maximum depth below the root; deeper nodes are captured but not browsed. */
    int maxDepth = 64;
    /** Overall time limit in milliseconds, 0 for none; reaching it marks the result TimedOut. */
    int overallTimeoutMs = 0;
    /** Time without any response in milliseconds after which the result is TimedOut. */
    int idleTimeoutMs = 30000;
    /** Browse requests in flight at the same time. */
    int maxConcurrentBrowses = 4;
    /** Attribute read requests in flight at the same time. */
    int maxConcurrentReads = 2;
    /**
     * No Browse call starts while at least this many variables wait for a read
     * or are in one, so Browse does not outrun the reads; 0 never pauses.
     */
    int browsePauseReadBacklog = 2000;
    /**
     * No Browse call starts while a read has been in flight for at least this
     * many milliseconds, so a busy server answers the read first; 0 never pauses.
     */
    int browsePauseReadAgeMs = 2000;
    /** Variables per metadata read request (5 attributes each, so 16 stay below 100 items). */
    int variablesPerRead = 16;
    /** Variables per Value read request. */
    int valuesPerRead = 64;
    /** Timeout of one DataType lookup round during the traversal, in milliseconds. */
    int typeLookupTimeoutMs = 120000;
    /** Lookup rounds per DataType before its variables are left without a value. */
    int typeLookupAttempts = 3;
    /** Whether scalar variables of simple types are browsed for children too. */
    bool browseScalarLeaves = false;
    /**
     * Scalar variables of simple types browsed per TypeDefinition before the
     * others of that TypeDefinition are left unbrowsed; 0 skips them at once.
     */
    int leafProbeCount = 200;
    /**
     * Elements captured per array (children named like "name[3]" below an
     * array variable); 0 captures all. Further elements are counted as skipped.
     */
    int maxArrayElements = 0;
    /**
     * Whether the elements of an array of structures are built from its first
     * element (by the NodeId pattern) and verified by reading them, instead of
     * browsing every element.
     */
    bool expandArraysByTemplate = true;
    /**
     * Whether a node built from a template element takes DataType, ValueRank,
     * ArrayDimensions and access levels from its template node. It is then
     * confirmed by reading its Value alone (its DataType when no Value is read),
     * many nodes per request, instead of reading all its metadata.
     */
    bool copyTemplateMetadata = true;
    /** Upper bound of variables per metadata read once the server's MaxNodesPerRead is known. */
    int maxVariablesPerRead = 64;
    /** Upper bound of variables per Value read once the server's MaxNodesPerRead is known. */
    int maxValuesPerRead = 256;
    /** Whether variable values are read; false captures structure and metadata only. */
    bool readValues = true;
    /** Whether the root node itself is captured as the first node. */
    bool captureRoot = false;
    /**
     * Whether the facts a static twin needs are read after the traversal: the
     * ancestors of the root and the server's operation limits (Read and Browse only).
     */
    bool captureTwinFacts = false;
    /** Whether the server's type dictionaries are read with the twin facts. */
    bool captureTypeDictionaries = false;
};

Q_DECLARE_METATYPE(CloneOptions)

/** Identity of the server a traversal ran against; empty fields were not available. */
struct ServerIdentity
{
    /** Endpoint URL of the session. */
    QString endpointUrl;
    /** Message security mode of the session: "None", "Sign" or "SignAndEncrypt". */
    QString securityMode;
    /** Security policy URI of the session. */
    QString securityPolicy;
    /** First entry of the ServerArray: the server's application URI. */
    QString applicationUri;
    /** BuildInfo ProductUri. */
    QString productUri;
    /** BuildInfo ProductName. */
    QString productName;
    /** BuildInfo ManufacturerName. */
    QString manufacturerName;
    /** BuildInfo SoftwareVersion. */
    QString softwareVersion;
    /** BuildInfo BuildNumber. */
    QString buildNumber;
    /** BuildInfo BuildDate; invalid when not read. */
    QDateTime buildDate;
    /** OperationLimits answered Good, by BrowseName; read only with twin facts. */
    QMap<QString, quint32> operationLimits;
    /** ServerCapabilities limits answered Good, by BrowseName; read only with twin facts. */
    QMap<QString, quint32> serverCapabilities;
    /** Authentication of the session: "Anonymous", "UserName" or "Certificate"; empty when unknown. */
    QString authentication;
    /** User name of a "UserName" session; never the password. */
    QString userName;
};

/** Breakdown of the work of a running clone traversal. */
struct CloneProgress
{
    /** Captured nodes. */
    int captured = 0;
    /** Nodes waiting to be browsed. */
    int browseQueued = 0;
    /** Browse requests in flight. */
    int browsing = 0;
    /** Variables waiting for the metadata read. */
    int metadataQueued = 0;
    /** Variables waiting for the Value read. */
    int valuesQueued = 0;
    /** Variables waiting for a DataType lookup. */
    int waitingForType = 0;
    /** Variables in read requests in flight. */
    int reading = 0;
    /** Read requests in flight. */
    int readRequests = 0;
    /** DataType ids in the running lookup round; 0 when none runs. */
    int typeLookups = 0;
    /** Array elements waiting to be built from their template element. */
    int waitingForTemplate = 0;

    /** Returns the number of nodes whose browse or read is queued or in flight. */
    int pending() const
    {
        return browseQueued + browsing + metadataQueued + valuesQueued + waitingForType + reading
               + waitingForTemplate;
    }
};

Q_DECLARE_METATYPE(CloneProgress)

/** Outcome of one clone traversal. */
struct CloneCompletion
{
    /** How the traversal ended. */
    enum class State {
        /** Every reachable node within the limits was browsed and read. */
        Complete = 0,
        /** A node or depth limit stopped part of the traversal. */
        Truncated,
        /** The overall or idle timeout ended the traversal with requests pending. */
        TimedOut,
        /** The traversal was cancelled. */
        Cancelled,
        /** Nothing could be captured (no client, root not browsable). */
        Failed,
        /** The read session closed during the traversal; the nodes captured so far are kept. */
        SessionLost
    };

    /** How the traversal ended. */
    State state = State::Failed;
    /** Number of captured nodes. */
    int nodeCount = 0;
    /** Whether the node limit was reached. */
    bool nodeLimitReached = false;
    /** Nodes at the depth limit that were not browsed. */
    int depthLimitedNodes = 0;
    /** Browse and read requests still unanswered when the traversal ended. */
    int pendingRequests = 0;
    /** Nodes whose browse failed. */
    int failedBrowses = 0;
    /** Variables with at least one failed attribute read. */
    int failedReads = 0;
    /** Scalar variables of simple types that were not browsed for children. */
    int leafVariablesNotBrowsed = 0;
    /** Captured nodes whose Browse was never decided although the traversal finished normally. */
    int undecidedBrowses = 0;
    /** DataTypes whose lookup was given up after its timeout; their variables got no Value. */
    int typeLookupTimeouts = 0;
    /** Structure DataTypes whose probe Value was read. */
    int structureProbes = 0;
    /** Arrays whose elements were cut at CloneOptions::maxArrayElements. */
    int limitedArrays = 0;
    /** Array elements not captured because of CloneOptions::maxArrayElements. */
    int arrayElementsSkipped = 0;
    /** Arrays whose elements were built from a template element. */
    int expandedArrays = 0;
    /** Nodes built from template elements and confirmed by reading them. */
    int synthesizedNodes = 0;
    /** Elements whose built nodes did not exist on the server; they were browsed instead. */
    int templateMisses = 0;
    /** Synthesized variables whose metadata was copied from their template node. */
    int templateMetadataNodes = 0;
    /** The server's MaxNodesPerRead (0: no limit), or -1 when it could not be read. */
    int serverMaxNodesPerRead = -1;
    /** Nodes whose Browse was sent (a retry counts again). */
    int browseRequests = 0;
    /** Browse and BrowseNext service requests sent. */
    int browseServiceRequests = 0;
    /** Browse provider that ran: "qt", "open62541", or "open62541+qt" after a switch. */
    QString browseProvider;
    /** Why the direct provider was not used or was given up; empty otherwise. */
    QString browseProviderReason;
    /** Nodes browsed before the switch to the Qt provider; 0 without a switch. */
    int nodesBrowsedBeforeSwitch = 0;
    /** Read requests sent (metadata, values or both). */
    int readRequests = 0;
    /** Limits the traversal ran with. */
    CloneOptions options;
    /** Duration of the traversal in milliseconds. */
    qint64 elapsedMs = 0;
    /** Server the traversal ran against; not read for a cancelled traversal. */
    ServerIdentity server;
    /** Path from the Objects folder to the root (Objects child first, root last); twin facts only. */
    QList<AncestorNode> ancestors;
    /** Types outside namespace 0 referenced by the nodes and ancestors; twin facts only. */
    QList<TypeCatalogEntry> typeCatalog;
    /** Referenced types the catalog could not describe (timeout or error); twin facts only. */
    int typeCatalogMissing = 0;
    /** Whether the server's type dictionaries were looked for and the server answered; twin facts only. */
    bool typeDictionariesCaptured = false;
    /** Type dictionaries outside namespace 0, parents before children; twin facts only. */
    QList<TypeDictionaryNode> typeDictionaries;
    /** Browses and attribute reads of the type dictionaries that failed. */
    int typeDictionaryErrors = 0;

    /** Returns whether the traversal finished within its limits. */
    bool isComplete() const { return state == State::Complete; }
};

Q_DECLARE_METATYPE(CloneCompletion)

/**
 * Recursively browses a server subtree and reads its variables for a clone.
 *
 * Runs in the OPC UA worker thread that owns \a client. Starting at a root node
 * (typically the Objects folder), it walks the hierarchical Object/Variable
 * children breadth-first with a bounded number of requests in flight. Every
 * node is browsed whether or not its attributes could be read. Variable
 * metadata is read first; the Value is read afterwards, only for variables
 * whose DataType is not a structure. Before emitting, the remaining DataType
 * ids are resolved through DataTypeResolver. finished()
 * reports the nodes with a CloneCompletion that states whether the result is
 * complete, truncated, timed out or cancelled.
 */
class CloneBrowser : public QObject
{
    Q_OBJECT

public:
    /** Creates a browser for \a rootNodeId using \a client for request \a requestId. */
    CloneBrowser(QOpcUaClient *client, const QString &rootNodeId, quint64 requestId,
                 const CloneOptions &options = CloneOptions(), QObject *parent = nullptr);
    ~CloneBrowser() override;

    /**
     * Sets the provider that answers the Browse requests; call before start().
     * Takes ownership of \a provider. Without one, Qt OPC UA browses.
     */
    void setBrowseProvider(BrowseProvider *provider);

    /**
     * Sets the connection for the direct open62541 Browse session; call before
     * start(). Used when CloneOptions::useDirectBrowse is set and \a connection
     * is usable; otherwise, or when the session cannot be opened, Qt OPC UA browses.
     */
    void setDirectBrowse(const DirectBrowseConnection &connection);

    /**
     * Records the authentication of the session (\a authentication: "Anonymous",
     * "UserName" or "Certificate", and \a userName) in the completion; never a password.
     */
    void setSessionAuthentication(const QString &authentication, const QString &userName);

    /** Starts the traversal; finished() reports the result. */
    void start();

    /** Returns whether a Browse that failed with \a status is retried once. */
    static bool isTransientBrowseStatus(QOpcUa::UaStatusCode status);

    /** Returns whether a read that failed with service status \a status means the session is gone. */
    static bool isSessionLossStatus(QOpcUa::UaStatusCode status);

    /**
     * Returns whether a Browse call may start while \a readBacklog variables
     * wait for or are in reads and the oldest read in flight is
     * \a oldestReadAgeMs old (-1 when none is), under the pauses of \a options.
     */
    static bool mayStartBrowse(qsizetype readBacklog, qint64 oldestReadAgeMs,
                               const CloneOptions &options);

    /** Returns the current breakdown of the work, as reported by progress(). */
    CloneProgress progressSnapshot() const;

    /** Stops the traversal; finished() reports the nodes captured so far as Cancelled. */
    void cancel();

    /**
     * Marks the variables in \a nodes whose only failure is an unreadable
     * DataType but which have captured children as containers
     * (CloneNode::dataTypeNotProvided); returns how many were marked.
     */
    static int markContainersWithoutDataType(QList<CloneNode> &nodes);

signals:
    /** Emitted about twice a second with the breakdown of the work in \a progress. */
    void progress(quint64 requestId, const CloneProgress &progress);

    /**
     * Emitted once at the end. \a nodes lists every captured node, parents before
     * children; \a namespaceUris is the server's NamespaceArray; \a completion
     * tells whether the result is complete.
     */
    void finished(quint64 requestId, const QList<CloneNode> &nodes,
                  const QStringList &namespaceUris, const CloneCompletion &completion);

private:
    /** One node waiting to be browsed. */
    struct BrowseItem
    {
        QString nodeId;       //!< Node to browse.
        int depth = 0;        //!< Depth below the root (root = 0).
        bool retried = false; //!< Whether this Browse is the retry of a transient failure.
    };

    /** One attribute read request in flight. */
    struct ReadBatch
    {
        QStringList metadataIds; //!< Variables whose metadata attributes are read.
        QStringList valueIds;    //!< Variables whose Value is read.
        QStringList checkIds;    //!< Built variables whose DataType is read to confirm them.
        QSet<QString> keySet;    //!< All lists, used to claim the shared result signal.
        qint64 startedMs = 0;    //!< Traversal time when the request was sent.
        bool probe = false;      //!< Whether this is the single Value read of a structure probe.
    };

    /** Probe of whether scalar variables of one TypeDefinition have children. */
    struct LeafProbe
    {
        int issued = 0;           //!< Probe browses sent.
        int answered = 0;         //!< Probe browses answered.
        bool hasChildren = false; //!< A probe found children: always browse this kind.
        QStringList waiting;      //!< Variables waiting for the probe's outcome.
    };

    /** Array whose other elements are built from its template element. */
    struct ExpansionJob
    {
        QString arrayId;          //!< The array variable.
        QString templateId;       //!< Element that is browsed and copied.
        QStringList elementIds;   //!< Elements built from the template.
        int depth = 0;            //!< Depth of the elements.
    };

    /** Request statistics of one kind over a time window. */
    struct RequestStats
    {
        int count = 0;       //!< Answered requests.
        qint64 totalMs = 0;  //!< Sum of their latencies.
        int items = 0;       //!< Nodes or read operations they carried.
        int empty = 0;       //!< Browses that returned no children.
    };

    /** A node whose Browse is in flight. */
    struct InFlightBrowse
    {
        BrowseItem item;        //!< The node and its depth.
        qint64 startedMs = 0;   //!< Traversal time when its call was sent.
    };

    void pump();
    void connectBrowseProvider();
    void useQtBrowseProvider();
    void startBrowseCall(const QList<BrowseItem> &items);
    void handleBrowsed(const QList<BrowseResultItem> &results);
    void handleBrowseProviderLost(const QString &reason);
    void handleBrowse(const BrowseItem &item,
                      const QList<QOpcUaReferenceDescription> &references,
                      QOpcUa::UaStatusCode status);
    void markBrowseError(const QString &nodeId, quint32 status, const QString &reason);
    void releaseProbe(const QString &nodeId);
    void setBrowseOutcome(const QString &nodeId, BrowseOutcome outcome);
    void startRead(const QStringList &metadataIds, const QStringList &valueIds,
                   const QStringList &checkIds, bool probe = false);
    void routeVariable(const QString &nodeId);
    void settleVariable(CloneNode &node, const ResolvedDataType &type);
    bool isScalarLeaf(const CloneNode &node, const ResolvedDataType &type) const;
    void browseVariable(const QString &nodeId);
    void recordProbe(const QString &nodeId, bool hasChildren);
    void logProgress();
    void planExpansion(const BrowseItem &item, const QList<qsizetype> &elementIndices);
    void expandJobs();
    void expandJob(const ExpansionJob &job);
    void handleTemplateMiss(const CloneNode &node);
    void appendNode(const CloneNode &node);
    qsizetype liveNodeCount() const { return m_nodes.size() - m_missingNodes; }
    void startLimitsRead();
    void applyLimits(const QList<QOpcUaReadResult> &results);
    void startRootInfoRead();
    void applyRootInfo(const QList<QOpcUaReadResult> &results);
    void startTypeLookup();
    void handleTypeLookupFinished();
    void logReadFailure(const QString &nodeId, const QString &what);
    void handleReadResults(const QList<QOpcUaReadResult> &results,
                           QOpcUa::UaStatusCode serviceResult);
    void failRead(const QStringList &nodeIds, const QString &reason, quint32 serviceStatus);
    void applyReadResult(CloneNode &node, const QOpcUaReadResult &result);
    void touch();
    void finishIfIdle();
    void finish(CloneCompletion::State state);
    void endSessionLost(const QString &reason);
    qsizetype readBacklog() const;
    qint64 oldestReadAgeMs() const;
    void startIdentityRead();
    void startTypeCatalog();
    void startTypeDictionaries();
    void applyIdentity(const QList<QOpcUaReadResult> &results);
    void publishIfReady();
    void publishResult();
    int pendingCount() const;
    void failTypeLookup(const QString &typeId);

    QOpcUaClient *m_client = nullptr;         //!< Client owning the protocol nodes.
    QString m_rootNodeId;                     //!< Node id of the browse root.
    quint64 m_requestId = 0;                  //!< GUI request id echoed in the signals.
    CloneOptions m_options;                   //!< Traversal limits.

    QList<CloneNode> m_nodes;                 //!< Captured nodes, parents first.
    QHash<QString, qsizetype> m_index;        //!< Node id -> index in m_nodes.
    QQueue<BrowseItem> m_browseQueue;         //!< Nodes waiting to be browsed.
    BrowseProvider *m_browseProvider = nullptr; //!< Answers the Browse requests (owned).
    QHash<QString, QList<InFlightBrowse>> m_browseInFlight; //!< Browses in flight by node id.
    int m_browseInFlightCount = 0;            //!< Nodes in m_browseInFlight.
    int m_browseCalls = 0;                    //!< browse() calls of the provider in flight.
    DirectBrowseConnection m_directConnection; //!< Set by setDirectBrowse(); password cleared at start.
    bool m_hasDirectConnection = false;       //!< setDirectBrowse() was called.
    BrowseProvider *m_openingProvider = nullptr; //!< Direct provider whose session is opening.
    QStringList m_readQueue;                  //!< Variables waiting for the metadata read.
    QStringList m_valueQueue;                 //!< Variables waiting for the Value read.
    QStringList m_probeQueue;                 //!< Structure probes waiting for their own Value read.
    QStringList m_checkQueue;                 //!< Built variables waiting for the DataType check.
    QHash<QString, ResolvedDataType> m_typeCache;    //!< Resolved DataTypes by normalized id.
    QHash<QString, QStringList> m_waitingForType;    //!< Variables waiting for a type lookup.
    QStringList m_typeQueue;                  //!< DataType ids waiting for a lookup.
    QStringList m_typeLookupIds;              //!< DataType ids of the running lookup.
    DataTypeResolver *m_typeLookup = nullptr; //!< Type lookup running during the traversal.
    int m_loggedReadFailures = 0;             //!< Read failures written to the log so far.
    QHash<QString, int> m_typeLookupRounds;   //!< Lookup rounds that timed out, per DataType id.
    QSet<QString> m_probedStructureTypes;     //!< Structure DataTypes that already have a probe.
    QSet<QString> m_typeLookupGivenUp;        //!< DataType ids whose lookups kept timing out.
    int m_progressTicks = 0;                  //!< Progress reports since the last log line.
    QHash<QString, int> m_pendingBrowseDepth; //!< Variables whose browse waits for their metadata.
    QHash<QString, LeafProbe> m_leafProbes;   //!< Leaf probes per TypeDefinition id.
    QHash<QString, QString> m_probeNodes;     //!< Probe browses in flight: node -> TypeDefinition.
    RequestStats m_browseWindow;              //!< Browse statistics since the last log line.
    RequestStats m_readWindow;                //!< Read statistics since the last log line.
    QHash<QString, QList<qsizetype>> m_children; //!< Parent node id -> indices of its children.
    QList<ExpansionJob> m_jobs;               //!< Arrays waiting for template expansion.
    QHash<QString, int> m_deferredElements;   //!< Elements waiting for expansion -> depth.
    QHash<QString, int> m_expandedElements;   //!< Expanded elements -> depth, for a fallback browse.
    QSet<QString> m_fallbackElements;         //!< Expanded elements browsed after a miss.
    QMetaObject::Connection m_limitsConnection; //!< Claims the MaxNodesPerRead read.
    QMetaObject::Connection m_rootInfoConnection; //!< Claims the captured root's attribute read.
    bool m_limitsPending = false;             //!< MaxNodesPerRead read in flight.
    qsizetype m_missingNodes = 0;             //!< Built nodes marked missing (not live).
    QList<ReadBatch> m_reading;               //!< Read requests in flight.
    QMetaObject::Connection m_readConnection; //!< Connection to the shared read signal.
    QMetaObject::Connection m_clientStateConnection; //!< Watches the read session for loss.

    CloneCompletion m_completion;             //!< Outcome assembled at the end.
    QStringList m_resultNamespaces;           //!< Namespace array captured at the end.
    DataTypeResolver *m_resolver = nullptr;   //!< Resolves the captured DataType ids.
    QMetaObject::Connection m_identityConnection; //!< Claims the server identity read.
    bool m_resolverPending = false;           //!< Final type resolution still running.
    bool m_identityPending = false;           //!< Server identity read still running.
    bool m_factsPending = false;              //!< Twin facts read still running.
    bool m_published = false;                 //!< finished() was emitted.
    QTimer *m_overallTimer = nullptr;         //!< Overall time limit.
    QTimer *m_idleTimer = nullptr;            //!< Restarted on every response.
    QTimer *m_progressTimer = nullptr;        //!< Periodic progress reports.
    QElapsedTimer m_elapsed;                  //!< Measures the traversal duration.
    bool m_started = false;                   //!< Guards against a second start().
    bool m_rootBrowseFailed = false;          //!< The root itself could not be browsed.
    bool m_finished = false;                  //!< Traversal ended; responses are ignored.
};

#endif // CLONEBROWSER_H
