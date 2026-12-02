#include "directbrowseprovider.h"

#include <QLoggingCategory>
#include <QThread>
#include <QtOpcUa/qopcuatype.h>

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/client_highlevel.h>
#include <open62541/nodeids.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

#include "open62541convert.h"

Q_LOGGING_CATEGORY(lcDirectBrowse, "opcua.clone.direct", QtInfoMsg)

/*!
    \class DirectBrowseProvider
    \inmodule OpcUaManager
    \brief Answers the traversal's Browse requests through an own open62541 session.

    Qt OPC UA browses one node per request and reports a per-node Browse
    failure without references as Good. This provider keeps a second session to
    the same endpoint, used only for Browse and BrowseNext (and one read of
    MaxNodesPerBrowse), so a traversal gets many nodes per request and the
    StatusCode of every node as the server sent it. Reads, subscriptions and
    everything else stay on Qt OPC UA.

    The \c UA_Client lives on a worker thread and is called synchronously
    there; one browse() call is in flight at a time. open62541's own reconnect
    and new-session behaviour is turned off: a session that is lost is reported
    with lost(), and the traversal continues on Qt OPC UA. cancel() is honoured
    between service calls; open continuation points are released with
    BrowseNext(releaseContinuationPoints) before the session closes.

    The static open62541 library linked into the application is a separate copy
    from the one inside the Qt OPC UA backend plugin; separate modules on
    Windows do not share symbols.
*/

namespace {

/*!
 * \internal
 * \brief Nodes per Browse request when the server reports no MaxNodesPerBrowse.
 */
constexpr int kDefaultBatchSize = 50;

/*!
 * \internal
 * \brief Upper bound of nodes per Browse request, whatever the server reports.
 *
 * Keeps one request well inside the message size limits of embedded servers.
 */
constexpr int kMaxBatchSize = 1000;

/*!
 * \internal
 * \brief Response timeout of the direct Browse and BrowseNext requests in milliseconds.
 */
constexpr UA_UInt32 kRequestTimeoutMs = 15000;

/*!
 * \internal
 * \brief Returns whether the service result \a status means the session is gone.
 * \param status Service result of a Browse or BrowseNext request.
 */
bool isSessionLostStatus(UA_StatusCode status)
{
    switch (status) {
    case UA_STATUSCODE_BADCONNECTIONCLOSED:
    case UA_STATUSCODE_BADSECURECHANNELCLOSED:
    case UA_STATUSCODE_BADSESSIONIDINVALID:
    case UA_STATUSCODE_BADSESSIONCLOSED:
    case UA_STATUSCODE_BADSERVERNOTCONNECTED:
    case UA_STATUSCODE_BADCOMMUNICATIONERROR:
    case UA_STATUSCODE_BADNOTCONNECTED:
    case UA_STATUSCODE_BADDISCONNECT:
        return true;
    default:
        return false;
    }
}

/*!
 * \internal
 * \brief Returns the name of \a status, e.g. "BadUserAccessDenied".
 * \param status An OPC UA StatusCode.
 */
QString statusName(UA_StatusCode status)
{
    return QString::fromLatin1(UA_StatusCode_name(status));
}

/*!
 * \internal
 * \brief open62541 log callback: forwards warnings and errors to the Qt log.
 *
 * \param context Logger context (unused).
 * \param level Severity of the message.
 * \param category open62541 log category (unused).
 * \param msg printf-style format of the message.
 * \param args Arguments of \a msg.
 *
 * open62541's default logger writes to stdout, which the CLI reserves for its
 * JSON result. open62541 never logs the user password.
 */
void forwardLog(void *context, UA_LogLevel level, UA_LogCategory category, const char *msg,
                va_list args)
{
    Q_UNUSED(context);
    Q_UNUSED(category);
    if (level < UA_LOGLEVEL_WARNING)
        return;
    char buffer[512];
    std::vsnprintf(buffer, sizeof(buffer), msg, args);
    qCInfo(lcDirectBrowse).noquote() << "open62541:" << buffer;
}

} // namespace

/*!
    \class DirectBrowseWorker
    \internal
    \inmodule OpcUaManager
    \brief Owns the open62541 client of a DirectBrowseProvider on its worker thread.

    All methods run on the worker thread; results go back as queued signals.
*/
class DirectBrowseWorker : public QObject
{
    Q_OBJECT

public:
    // Creates the worker for connection; cancelled is shared with the provider.
    DirectBrowseWorker(const DirectBrowseConnection &connection,
                       std::shared_ptr<std::atomic<bool>> cancelled)
        : m_connection(connection)
        , m_cancelled(std::move(cancelled))
    {
        m_logger.log = forwardLog;
        m_logger.context = nullptr;
        m_logger.clear = nullptr;
    }

    ~DirectBrowseWorker() override { close(); }

    void open(int timeoutMs);
    void browse(const QStringList &nodeIds);
    void close();

signals:
    void opened(int maxBatchSize);
    void openFailed(const QString &reason);
    void browsed(const QList<BrowseResultItem> &results);
    void serviceRequestSent();
    void lost(const QString &reason);

private:
    bool browseIndexes(const QList<qsizetype> &indexes, const std::vector<UA_NodeId> &ids,
                       QList<BrowseResultItem> &results, QList<qsizetype> *retryAlone);
    bool sessionUsable();
    bool checkSession(UA_StatusCode serviceResult, const char *service);
    bool completeContinuation(const UA_ByteString &continuationPoint, BrowseResultItem &item);
    void releaseContinuationPoints(const std::vector<UA_ByteString> &points);
    int readMaxNodesPerBrowse();
    bool cancelled() const { return m_cancelled->load(); }

    DirectBrowseConnection m_connection;             //!< Endpoint and login.
    std::shared_ptr<std::atomic<bool>> m_cancelled;  //!< Set by the provider.
    UA_Logger m_logger{};                            //!< Outlives m_client.
    UA_Client *m_client = nullptr;                   //!< The direct session.
    bool m_lost = false;                             //!< lost() was emitted.
    int m_requestLimit = kDefaultBatchSize;          //!< Nodes per Browse request that work.
};

/*!
 * \internal
 * \brief Connects and activates the session, then reads MaxNodesPerBrowse.
 * \param timeoutMs Connect timeout in milliseconds.
 *
 * Emits opened() with the batch size, or openFailed() with the reason; the
 * reason never contains the password.
 */
void DirectBrowseWorker::open(int timeoutMs)
{
    if (cancelled()) {
        emit openFailed(QStringLiteral("cancelled"));
        return;
    }
    UA_ClientConfig config;
    std::memset(&config, 0, sizeof(config));
    config.logging = &m_logger;
    if (UA_ClientConfig_setDefault(&config) != UA_STATUSCODE_GOOD) {
        UA_ClientConfig_clear(&config);
        emit openFailed(QStringLiteral("client configuration failed"));
        return;
    }
    config.timeout = UA_UInt32((std::max)(1, timeoutMs));
    config.noReconnect = true;
    config.noNewSession = true;
    config.securityMode = UA_MESSAGESECURITYMODE_NONE;
    UA_String_clear(&config.securityPolicyUri);
    config.securityPolicyUri = UA_STRING_ALLOC("http://opcfoundation.org/UA/SecurityPolicy#None");
    if (!m_connection.userName.isEmpty()) {
        const QByteArray user = m_connection.userName.toUtf8();
        const QByteArray password = m_connection.password.toUtf8();
        UA_ClientConfig_setAuthenticationUsername(&config, user.constData(), password.constData());
    }
    m_client = UA_Client_newWithConfig(&config);
    if (!m_client) {
        UA_ClientConfig_clear(&config);
        emit openFailed(QStringLiteral("client could not be created"));
        return;
    }

    const QByteArray url = m_connection.endpointUrl.toUtf8();
    const UA_StatusCode status = UA_Client_connect(m_client, url.constData());
    // The session is never re-created (noNewSession), so the password is not needed again.
    m_connection.password.clear();
    if (status != UA_STATUSCODE_GOOD) {
        close();
        emit openFailed(QStringLiteral("connect failed: %1").arg(statusName(status)));
        return;
    }
    if (cancelled()) {
        close();
        emit openFailed(QStringLiteral("cancelled"));
        return;
    }
    // The limit is read with the connect timeout, so opening stays bounded by it.
    m_requestLimit = readMaxNodesPerBrowse();
    UA_Client_getConfig(m_client)->timeout = (std::max)(kRequestTimeoutMs, UA_UInt32(timeoutMs));
    emit opened(m_requestLimit);
}

/*!
 * \internal
 * \brief Returns whether the client still holds an open channel and an active session.
 *
 * Checked before every service call: open62541 would otherwise reconnect a
 * dropped channel inside the call (the noReconnect option only applies to its
 * background connection handling), and continuation points do not survive that.
 */
bool DirectBrowseWorker::sessionUsable()
{
    UA_SecureChannelState channel = UA_SECURECHANNELSTATE_CLOSED;
    UA_SessionState session = UA_SESSIONSTATE_CLOSED;
    UA_StatusCode connectStatus = UA_STATUSCODE_GOOD;
    UA_Client_getState(m_client, &channel, &session, &connectStatus);
    return channel == UA_SECURECHANNELSTATE_OPEN && session == UA_SESSIONSTATE_ACTIVATED
           && connectStatus == UA_STATUSCODE_GOOD;
}

/*!
 * \internal
 * \brief Emits lost() when the session is gone after a service call.
 * \param serviceResult Service result of the call.
 * \param service Name of the service for the reason, e.g. "Browse".
 *
 * The session counts as lost when the service result says so or the client
 * no longer holds an open channel with an active session. Returns false then.
 */
bool DirectBrowseWorker::checkSession(UA_StatusCode serviceResult, const char *service)
{
    if (m_lost)
        return false;
    if (!isSessionLostStatus(serviceResult) && sessionUsable())
        return true;
    m_lost = true;
    emit lost(QStringLiteral("%1: %2").arg(QLatin1String(service), statusName(serviceResult)));
    return false;
}

/*!
 * \internal
 * \brief Returns the batch size: the server's MaxNodesPerBrowse when positive,
 * capped at kMaxBatchSize, else kDefaultBatchSize.
 */
int DirectBrowseWorker::readMaxNodesPerBrowse()
{
    UA_Variant value;
    UA_Variant_init(&value);
    int batchSize = kDefaultBatchSize;
    const UA_StatusCode status = UA_Client_readValueAttribute(
        m_client,
        UA_NODEID_NUMERIC(0, UA_NS0ID_SERVER_SERVERCAPABILITIES_OPERATIONLIMITS_MAXNODESPERBROWSE),
        &value);
    if (status == UA_STATUSCODE_GOOD && UA_Variant_hasScalarType(&value, &UA_TYPES[UA_TYPES_UINT32])) {
        const UA_UInt32 limit = *static_cast<const UA_UInt32 *>(value.data);
        if (limit > 0)
            batchSize = int((std::min<UA_UInt32>)(limit, kMaxBatchSize));
    }
    UA_Variant_clear(&value);
    return batchSize;
}

/*!
 * \internal
 * \brief Browses \a nodeIds and emits browsed() with one answer per node.
 * \param nodeIds Nodes in Qt's NodeId string format.
 *
 * A node id that cannot be parsed is answered with BadNodeIdInvalid. A node
 * answered with BadNoContinuationPoints is browsed once more in a request of
 * its own. Nothing is emitted when the call is cancelled or the session is
 * lost (lost() is emitted instead).
 */
void DirectBrowseWorker::browse(const QStringList &nodeIds)
{
    if (!m_client || m_lost || cancelled())
        return;

    QList<BrowseResultItem> results(nodeIds.size());
    std::vector<UA_NodeId> ids(size_t(nodeIds.size()));
    QList<qsizetype> indexes;
    for (qsizetype i = 0; i < nodeIds.size(); ++i) {
        results[i].nodeId = nodeIds.at(i);
        UA_NodeId_init(&ids[size_t(i)]);
        if (Open62541Convert::fromQtNodeId(nodeIds.at(i), &ids[size_t(i)]))
            indexes.append(i);
        else
            results[i].status = UA_STATUSCODE_BADNODEIDINVALID;
    }

    QList<qsizetype> retryAlone;
    bool ok = true;
    for (qsizetype start = 0; ok && start < indexes.size();) {
        const qsizetype count = (std::min)(qsizetype(m_requestLimit), indexes.size() - start);
        ok = browseIndexes(indexes.mid(start, count), ids, results, &retryAlone);
        start += count;
    }
    for (qsizetype i = 0; ok && i < retryAlone.size(); ++i)
        ok = browseIndexes({retryAlone.at(i)}, ids, results, nullptr);

    for (UA_NodeId &id : ids)
        UA_NodeId_clear(&id);
    if (ok)
        emit browsed(results);
}

/*!
 * \internal
 * \brief Sends one Browse request for the nodes at \a indexes of \a ids.
 * \param indexes Positions of the nodes in \a ids and \a results.
 * \param ids Parsed node ids of the whole call.
 * \param results Answers of the whole call; filled at \a indexes.
 * \param retryAlone Receives the nodes answered with BadNoContinuationPoints;
 *        null when this request is already such a retry.
 *
 * Returns false when the call ended without answers: cancelled, or the
 * session was lost (lost() emitted). A service fault that is not a session
 * loss (e.g. BadTooManyOperations from a server whose MaxNodesPerBrowse is
 * unknown, BadResponseTooLarge, BadTimeout) splits a multi-node request in
 * halves and lowers the request size for the rest of the session; only the
 * fault of a single-node request becomes that node's status.
 */
bool DirectBrowseWorker::browseIndexes(const QList<qsizetype> &indexes,
                                       const std::vector<UA_NodeId> &ids,
                                       QList<BrowseResultItem> &results,
                                       QList<qsizetype> *retryAlone)
{
    if (cancelled())
        return false;
    if (!sessionUsable())
        return checkSession(UA_STATUSCODE_BADNOTCONNECTED, "Browse");

    UA_BrowseRequest request;
    UA_BrowseRequest_init(&request);
    request.requestedMaxReferencesPerNode = 0;
    request.nodesToBrowse = static_cast<UA_BrowseDescription *>(
        UA_Array_new(size_t(indexes.size()), &UA_TYPES[UA_TYPES_BROWSEDESCRIPTION]));
    request.nodesToBrowseSize = size_t(indexes.size());
    for (qsizetype j = 0; j < indexes.size(); ++j) {
        UA_BrowseDescription &description = request.nodesToBrowse[j];
        UA_NodeId_copy(&ids[size_t(indexes.at(j))], &description.nodeId);
        description.browseDirection = UA_BROWSEDIRECTION_FORWARD;
        description.referenceTypeId = UA_NODEID_NUMERIC(0, UA_NS0ID_HIERARCHICALREFERENCES);
        description.includeSubtypes = true;
        description.nodeClassMask = UA_NODECLASS_OBJECT | UA_NODECLASS_VARIABLE;
        description.resultMask = UA_BROWSERESULTMASK_ALL;
    }

    UA_BrowseResponse response = UA_Client_Service_browse(m_client, request);
    UA_BrowseRequest_clear(&request);
    emit serviceRequestSent();

    const UA_StatusCode serviceResult = response.responseHeader.serviceResult;
    if (serviceResult != UA_STATUSCODE_GOOD && !checkSession(serviceResult, "Browse")) {
        UA_BrowseResponse_clear(&response);
        return false;
    }
    if (serviceResult != UA_STATUSCODE_GOOD
        || response.resultsSize != size_t(indexes.size())) {
        const UA_StatusCode status =
            serviceResult != UA_STATUSCODE_GOOD ? serviceResult : UA_STATUSCODE_BADUNEXPECTEDERROR;
        std::vector<UA_ByteString> points;
        for (size_t j = 0; j < response.resultsSize; ++j) {
            if (response.results[j].continuationPoint.length > 0)
                points.push_back(response.results[j].continuationPoint);
        }
        releaseContinuationPoints(points);
        UA_BrowseResponse_clear(&response);
        if (m_lost || cancelled())
            return false;
        if (indexes.size() > 1) {
            const qsizetype half = (indexes.size() + 1) / 2;
            m_requestLimit = (std::max)(1, (std::min)(m_requestLimit, int(half)));
            qCInfo(lcDirectBrowse).noquote()
                << "Browse of" << indexes.size() << "nodes failed with" << statusName(status)
                << "- splitting; request size now" << m_requestLimit;
            return browseIndexes(indexes.mid(0, half), ids, results, retryAlone)
                   && browseIndexes(indexes.mid(half), ids, results, retryAlone);
        }
        results[indexes.first()].status = status;
        return true;
    }

    bool ok = true;
    qsizetype j = 0;
    for (; ok && j < indexes.size(); ++j) {
        const UA_BrowseResult &result = response.results[j];
        BrowseResultItem &item = results[indexes.at(j)];
        if (result.statusCode == UA_STATUSCODE_BADNOCONTINUATIONPOINTS && retryAlone) {
            retryAlone->append(indexes.at(j));
            continue;
        }
        item.status = result.statusCode;
        for (size_t r = 0; r < result.referencesSize; ++r)
            item.references.append(Open62541Convert::toQtReference(result.references[r]));
        if (result.statusCode == UA_STATUSCODE_GOOD && result.continuationPoint.length > 0)
            ok = completeContinuation(result.continuationPoint, item);
    }
    if (!ok && !m_lost) {
        // Cancelled while completing a node: the nodes after it in this
        // response may still hold continuation points on the server.
        std::vector<UA_ByteString> points;
        for (; j < indexes.size(); ++j) {
            if (response.results[j].continuationPoint.length > 0)
                points.push_back(response.results[j].continuationPoint);
        }
        releaseContinuationPoints(points);
    }
    UA_BrowseResponse_clear(&response);
    return ok;
}

/*!
 * \internal
 * \brief Follows \a continuationPoint with BrowseNext until \a item is complete.
 * \param continuationPoint Continuation point returned for \a item.
 * \param item Answer of the node; receives the further references and the final status.
 *
 * Returns false when cancelled (the open continuation point is released) or
 * when the session was lost (lost() emitted).
 */
bool DirectBrowseWorker::completeContinuation(const UA_ByteString &continuationPoint,
                                              BrowseResultItem &item)
{
    UA_ByteString current;
    UA_ByteString_copy(&continuationPoint, &current);
    while (current.length > 0) {
        if (cancelled()) {
            releaseContinuationPoints({current});
            UA_ByteString_clear(&current);
            return false;
        }
        if (!sessionUsable()) {
            UA_ByteString_clear(&current);
            return checkSession(UA_STATUSCODE_BADNOTCONNECTED, "BrowseNext");
        }
        UA_BrowseNextRequest request;
        UA_BrowseNextRequest_init(&request);
        request.releaseContinuationPoints = false;
        request.continuationPoints = UA_ByteString_new();
        UA_ByteString_copy(&current, request.continuationPoints);
        request.continuationPointsSize = 1;
        UA_BrowseNextResponse response = UA_Client_Service_browseNext(m_client, request);
        UA_BrowseNextRequest_clear(&request);
        UA_ByteString_clear(&current);
        emit serviceRequestSent();

        const UA_StatusCode serviceResult = response.responseHeader.serviceResult;
        if (serviceResult != UA_STATUSCODE_GOOD && !checkSession(serviceResult, "BrowseNext")) {
            UA_BrowseNextResponse_clear(&response);
            return false;
        }
        if (serviceResult != UA_STATUSCODE_GOOD || response.resultsSize != 1) {
            item.status = serviceResult != UA_STATUSCODE_GOOD ? serviceResult
                                                              : UA_STATUSCODE_BADUNEXPECTEDERROR;
            UA_BrowseNextResponse_clear(&response);
            return true;
        }
        const UA_BrowseResult &result = response.results[0];
        item.status = result.statusCode;
        for (size_t r = 0; r < result.referencesSize; ++r)
            item.references.append(Open62541Convert::toQtReference(result.references[r]));
        if (result.statusCode == UA_STATUSCODE_GOOD)
            UA_ByteString_copy(&result.continuationPoint, &current);
        UA_BrowseNextResponse_clear(&response);
    }
    return true;
}

/*!
 * \internal
 * \brief Releases \a points on the server with BrowseNext(releaseContinuationPoints).
 * \param points Continuation points still held for this session.
 */
void DirectBrowseWorker::releaseContinuationPoints(const std::vector<UA_ByteString> &points)
{
    if (points.empty() || !m_client || m_lost || !sessionUsable())
        return;
    UA_BrowseNextRequest request;
    UA_BrowseNextRequest_init(&request);
    request.releaseContinuationPoints = true;
    request.continuationPoints = static_cast<UA_ByteString *>(
        UA_Array_new(points.size(), &UA_TYPES[UA_TYPES_BYTESTRING]));
    request.continuationPointsSize = points.size();
    for (size_t i = 0; i < points.size(); ++i)
        UA_ByteString_copy(&points[i], &request.continuationPoints[i]);
    UA_BrowseNextResponse response = UA_Client_Service_browseNext(m_client, request);
    UA_BrowseNextRequest_clear(&request);
    emit serviceRequestSent();
    UA_BrowseNextResponse_clear(&response);
}

/*!
 * \internal
 * \brief Closes the session and deletes the client.
 */
void DirectBrowseWorker::close()
{
    if (!m_client)
        return;
    UA_Client_disconnect(m_client);
    UA_Client_delete(m_client);
    m_client = nullptr;
}

/*!
 * \brief Creates the provider for \a connection and starts its worker thread.
 * \param connection Endpoint and login of the direct session; must be usable.
 * \param parent Owning QObject.
 */
DirectBrowseProvider::DirectBrowseProvider(const DirectBrowseConnection &connection,
                                           QObject *parent)
    : BrowseProvider(parent)
    , m_cancelled(std::make_shared<std::atomic<bool>>(false))
{
    m_thread = new QThread;
    m_thread->setObjectName(QStringLiteral("DirectBrowse"));
    m_worker = new DirectBrowseWorker(connection, m_cancelled);
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    connect(m_worker, &DirectBrowseWorker::opened, this, [this](int maxBatchSize) {
        m_maxBatchSize = (std::max)(1, maxBatchSize);
        m_open = !m_cancelled->load();
        qCInfo(lcDirectBrowse).noquote() << "direct browse session open, batch" << m_maxBatchSize;
        emit opened();
    });
    connect(m_worker, &DirectBrowseWorker::openFailed, this, [this](const QString &reason) {
        m_open = false;
        qCInfo(lcDirectBrowse).noquote() << "direct browse session not opened:" << reason;
        emit openFailed(reason);
    });
    connect(m_worker, &DirectBrowseWorker::browsed, this, &BrowseProvider::browsed);
    connect(m_worker, &DirectBrowseWorker::serviceRequestSent, this,
            &BrowseProvider::serviceRequestSent);
    connect(m_worker, &DirectBrowseWorker::lost, this, [this](const QString &reason) {
        m_open = false;
        emit lost(reason);
    });
    m_thread->start();
}

/*!
 * \brief Cancels the worker and lets it close the session and end its thread.
 *
 * Never waits: the traversal's thread also serves the live Qt OPC UA session.
 * A Browse in flight on a slow server returns within the request timeout;
 * then the worker sees the cancel flag, releases open continuation points,
 * closes the session, and the thread and the worker delete themselves.
 */
DirectBrowseProvider::~DirectBrowseProvider()
{
    m_cancelled->store(true);
    disconnect(m_worker, nullptr, this, nullptr);
    DirectBrowseWorker *worker = m_worker;
    QMetaObject::invokeMethod(worker, [worker]() { worker->close(); }, Qt::QueuedConnection);
    // Connected before quit(): the thread cannot finish before this line.
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread->quit();
}

/*!
 * \brief Opens the session on the worker thread.
 * \param timeoutMs Connect timeout in milliseconds.
 */
void DirectBrowseProvider::open(int timeoutMs)
{
    DirectBrowseWorker *worker = m_worker;
    QMetaObject::invokeMethod(
        worker, [worker, timeoutMs]() { worker->open(timeoutMs); }, Qt::QueuedConnection);
}

/*!
 * \brief Returns "open62541".
 */
QString DirectBrowseProvider::name() const
{
    return QStringLiteral("open62541");
}

/*!
 * \brief Returns the nodes per Browse request (the server's MaxNodesPerBrowse or 50).
 */
int DirectBrowseProvider::maxBatchSize() const
{
    return m_maxBatchSize;
}

/*!
 * \brief Returns 1: one Browse call is in flight at a time.
 */
int DirectBrowseProvider::maxInFlight() const
{
    return 1;
}

/*!
 * \brief Queues the Browse of \a nodeIds on the worker thread.
 * \param nodeIds Nodes in Qt's NodeId string format.
 *
 * Returns false when the session is not open (not yet, lost or cancelled).
 */
bool DirectBrowseProvider::browse(const QStringList &nodeIds)
{
    if (!m_open || nodeIds.isEmpty())
        return false;
    DirectBrowseWorker *worker = m_worker;
    QMetaObject::invokeMethod(
        worker, [worker, nodeIds]() { worker->browse(nodeIds); }, Qt::QueuedConnection);
    return true;
}

/*!
 * \brief Stops browsing: the worker stops between service calls, releases open
 * continuation points and closes the session.
 */
void DirectBrowseProvider::cancel()
{
    m_cancelled->store(true);
    m_open = false;
    DirectBrowseWorker *worker = m_worker;
    QMetaObject::invokeMethod(worker, [worker]() { worker->close(); }, Qt::QueuedConnection);
}

#include "directbrowseprovider.moc"
