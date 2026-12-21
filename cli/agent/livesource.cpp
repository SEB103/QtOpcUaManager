#include "livesource.h"

#include "core/addressspacesnapshot.h"
#include "core/opcuaservice.h"
#include "core/snapshotcompleteness.h"
#include "core/snapshotrequest.h"
#include "core/snapshotvaluecodec.h"
#include "typequeries.h"

#include <algorithm>
#include <QCoreApplication>
#include <QDir>
#include <QThread>
#include <QFileInfo>
#include <QJsonArray>
#include <QLoggingCategory>
#include <QOpcUaClient>
#include <QOpcUaExtensionObject>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QPointer>
#include <QRegularExpression>

Q_DECLARE_LOGGING_CATEGORY(lcAgent)

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Time allowed for one Read request before it counts as failed.
 */
constexpr int kReadTimeoutMs = 30000;

/*!
 * \internal
 * \brief Time allowed for closing a session.
 */
constexpr int kDisconnectTimeoutMs = 5000;

/*!
 * \internal
 * \brief Root of browse paths when the profile names none: the Objects folder.
 */
const QString kObjectsFolder = QStringLiteral("ns=0;i=85");

/*!
 * \internal
 * \brief A namespace 0 variable read as a server fact.
 */
struct FactVariable
{
    const char *nodeId; //!< NodeId of the variable.
    const char *name;   //!< Name in the result.
    const char *group;  //!< Result member: "server", "operationLimits" or "serverCapabilities".
};

/*!
 * \internal
 * \brief The variables connect reads besides the NamespaceArray.
 */
constexpr FactVariable kFactVariables[] = {
    {"ns=0;i=2254", "applicationUri", "server"},
    {"ns=0;i=2261", "productName", "server"},
    {"ns=0;i=2262", "productUri", "server"},
    {"ns=0;i=2263", "manufacturerName", "server"},
    {"ns=0;i=2264", "softwareVersion", "server"},
    {"ns=0;i=2265", "buildNumber", "server"},
    {"ns=0;i=2266", "buildDate", "server"},
    {"ns=0;i=11705", "MaxNodesPerRead", "operationLimits"},
    {"ns=0;i=11707", "MaxNodesPerWrite", "operationLimits"},
    {"ns=0;i=11709", "MaxNodesPerMethodCall", "operationLimits"},
    {"ns=0;i=11710", "MaxNodesPerBrowse", "operationLimits"},
    {"ns=0;i=11711", "MaxNodesPerRegisterNodes", "operationLimits"},
    {"ns=0;i=11712", "MaxNodesPerTranslateBrowsePathsToNodeIds", "operationLimits"},
    {"ns=0;i=11714", "MaxMonitoredItemsPerCall", "operationLimits"},
    {"ns=0;i=2735", "MaxBrowseContinuationPoints", "serverCapabilities"},
    {"ns=0;i=11702", "MaxArrayLength", "serverCapabilities"},
    {"ns=0;i=11703", "MaxStringLength", "serverCapabilities"},
    {"ns=0;i=12911", "MaxByteStringLength", "serverCapabilities"},
};

/*!
 * \internal
 * \brief Depth of a traversal that covers a whole subtree.
 */
constexpr int kFullDepth = 64;

/*!
 * \internal
 * \brief Node limit of a traversal that loads one level of a path.
 */
constexpr int kLevelNodes = 200000;

/*!
 * \internal
 * \brief Interval of the check for a cancelled call while a traversal runs.
 */
constexpr int kCancelPollMs = 100;

/*!
 * \internal
 * \brief Nodes per Read request when the server publishes no MaxNodesPerRead.
 */
constexpr int kReadBatch = 100;

/*!
 * \internal
 * \brief NodeClass value of variables.
 */
constexpr int kVariableClass = 2;

/*!
 * \internal
 * \brief NodeId of the HasProperty reference type.
 */
const QString kHasProperty = QStringLiteral("ns=0;i=46");

/*!
 * \internal
 * \brief Returns \a timestamp as ISO-8601 UTC with milliseconds, or null when it is not set.
 * \param timestamp A timestamp of a read result.
 */
QJsonValue timestampJson(const QDateTime &timestamp)
{
    if (!timestamp.isValid())
        return QJsonValue::Null;
    return timestamp.toUTC().toString(Qt::ISODateWithMs);
}

/*!
 * \internal
 * \brief NodeId of the server's NamespaceArray.
 */
const QString kNamespaceArray = QStringLiteral("ns=0;i=2255");

/*!
 * \internal
 * \brief Returns whether \a results answer exactly the request \a items.
 * \param items The request.
 * \param results Results of some Read on the same client.
 *
 * The read result signal of a client is shared by every reader of that
 * client; a reader claims the results whose nodes and attributes match its
 * request item by item.
 */
bool answers(const QList<QOpcUaReadItem> &items, const QList<QOpcUaReadResult> &results)
{
    if (items.size() != results.size())
        return false;
    for (qsizetype i = 0; i < items.size(); ++i) {
        if (items.at(i).nodeId() != results.at(i).nodeId()
            || items.at(i).attribute() != results.at(i).attribute()) {
            return false;
        }
    }
    return true;
}

/*!
 * \internal
 * \brief Reads \a items with \a client and calls \a done once with the results.
 * \param client Connected client on the calling thread.
 * \param context Ends the read when destroyed; \a done then never runs.
 * \param items Nodes and attributes to read.
 * \param done Called with true and the results, or false after a refused
 *        request or kReadTimeoutMs without an answer.
 */
void readItems(QOpcUaClient *client, QObject *context, const QList<QOpcUaReadItem> &items,
               std::function<void(bool ok, const QList<QOpcUaReadResult> &results)> done)
{
    auto connection = std::make_shared<QMetaObject::Connection>();
    auto finished = std::make_shared<bool>(false);
    *connection = QObject::connect(
        client, &QOpcUaClient::readNodeAttributesFinished, context,
        [items, connection, finished, done](const QList<QOpcUaReadResult> &results, QOpcUa::UaStatusCode) {
            if (*finished || !answers(items, results))
                return;
            *finished = true;
            QObject::disconnect(*connection);
            done(true, results);
        });
    QTimer::singleShot(kReadTimeoutMs, context, [connection, finished, done]() {
        if (*finished)
            return;
        *finished = true;
        QObject::disconnect(*connection);
        done(false, {});
    });
    if (!client->readNodeAttributes(items)) {
        *finished = true;
        QObject::disconnect(*connection);
        done(false, {});
    }
}

/*!
 * \internal
 * \brief Returns the JSON of a server fact value.
 * \param value Value read from the server.
 */
QJsonValue factJson(const QVariant &value)
{
    switch (value.metaType().id()) {
    case QMetaType::QDateTime:
        return value.toDateTime().toUTC().toString(Qt::ISODateWithMs);
    case QMetaType::QStringList: {
        // ServerArray: the first entry is the server's own application URI.
        const QStringList list = value.toStringList();
        return list.isEmpty() ? QString() : list.first();
    }
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Short:
    case QMetaType::UShort:
        return value.toLongLong();
    default:
        return QJsonValue::fromVariant(value);
    }
}

} // namespace

/*!
    \class Agent::LiveSource
    \inmodule OpcUaManager
    \brief Source that answers from a live read-only session to a profiled server.

    The session runs through its own OpcUaService on the source's thread, the
    same service the GUI and the snapshot command use: endpoint discovery,
    the client PKI and the address-space traversal behave as there. The
    endpoint is chosen by the profile's security only (selectEndpoint()); the
    password comes from the environment variable the profile names and never
    appears in a result or a log line.

    Every call that waits for the server is registered as pending. When the
    session closes unexpectedly, every pending call ends with \c{session lost},
    the source changes to SessionLost, and later calls are refused the same
    way until \c connect opens a new session. No call writes to the server.

    find, browse and index share one address-space traversal of the session
    (the CloneBrowser of the service, in its Strict profile, without values).
    These calls queue and run one after another in the order they arrived.
    Everything a traversal captures is merged into the session cache; a root
    whose full-depth traversal was complete is covered, and later calls
    below it answer from the cache without asking the server. A path
    reference loads only the levels it passes that the cache does not know.
    A cancelled call stops its traversal and gets no answer.
*/

/*!
    \brief Creates a disconnected source for \a profile.
    \param profile Server profile; the source takes its name.
    \param parent The QObject parent.
*/
LiveSource::LiveSource(const ServerProfile &profile, QObject *parent)
    : AgentSource(profile.name, parent), m_profile(profile)
{
    m_connectTimer.setSingleShot(true);
    m_cancelPoll.setInterval(kCancelPollMs);
    connect(&m_cancelPoll, &QTimer::timeout, this, [this]() {
        if (m_traversalDone && !m_cancelSent && jobCancelled() && m_service) {
            m_cancelSent = true;
            m_service->cancelClone();
        }
    });
    connect(&m_connectTimer, &QTimer::timeout, this, [this]() {
        failConnect(QStringLiteral("no connection to %1 within %2 s")
                        .arg(m_connection.endpointUrl)
                        .arg(m_connection.connectTimeoutMs / 1000.0));
    });
}

/*!
    \brief Closes an open session; pending calls end with "disconnected".
*/
LiveSource::~LiveSource()
{
    if (m_service)
        dropSession(State::Disconnected, QStringLiteral("disconnected"), QStringLiteral("the source was closed"));
}

/*!
    \brief Returns "live".
*/
QString LiveSource::kind() const
{
    return QStringLiteral("live");
}

/*!
    \brief Returns the source's name, kind, endpoint, state, root and cache size.
*/
QJsonObject LiveSource::status() const
{
    static const char *const states[] = {"disconnected", "connecting", "connected", "sessionLost"};
    return {{QStringLiteral("name"), name()},
            {QStringLiteral("kind"), kind()},
            {QStringLiteral("endpoint"), m_profile.endpoint},
            {QStringLiteral("role"), m_profile.role},
            {QStringLiteral("allowedBy"), m_allowedBy},
            {QStringLiteral("state"), QString::fromLatin1(states[int(m_state)])},
            {QStringLiteral("root"), rootNodeId()},
            {QStringLiteral("cachedNodes"), int(m_cache.nodes.size())}};
}

/*!
    \brief Returns the profile's root, or the Objects folder.
*/
QString LiveSource::rootNodeId() const
{
    if (!m_rootNodeId.isEmpty())
        return m_rootNodeId;
    return m_profile.root.isEmpty() ? kObjectsFolder : m_profile.root;
}

/*!
    \brief Returns \a reply wrapped so a session loss can answer it.
    \param reply The caller's reply.

    The wrapper answers once: either with the server's result or, when the
    session goes first, with the loss.
*/
Reply LiveSource::guard(Reply reply, quint64 *key)
{
    auto answered = std::make_shared<bool>(false);
    const quint64 entry = ++m_nextPending;
    if (key)
        *key = entry;
    m_pending.insert(entry, {answered, reply});
    const QPointer<LiveSource> self(this);
    return [self, entry, answered, reply](const QJsonObject &result, const QString &error,
                                          const QString &detail) {
        if (*answered)
            return;
        *answered = true;
        if (self)
            self->m_pending.remove(entry);
        reply(result, error, detail);
    };
}

/*!
    \brief Drops the pending call \a key without answering it.
    \param key Entry returned by guard().

    A cancelled MCP request gets no response; its guarded reply turns into a
    no-op.
*/
void LiveSource::abandon(quint64 key)
{
    const Pending call = m_pending.take(key);
    if (call.answered)
        *call.answered = true;
}

/*!
    \brief Queues the call \a run, answered through \a reply.
    \param cancel Cancellation of the call; a cancelled queued call is dropped unanswered.
    \param reply The caller's reply; guarded here so a session loss answers it.
    \param run Runs the call once it is its turn and answers through its argument.

    The next call starts from the event loop, so a cancellation set right
    after the call is seen before the call starts.
*/
void LiveSource::enqueue(CancelToken cancel, Reply reply, std::function<void(Reply)> run)
{
    quint64 key = 0;
    Reply guarded = guard(std::move(reply), &key);
    m_jobs.append({std::move(cancel), key, std::move(run), std::move(guarded)});
    if (!m_busy)
        QMetaObject::invokeMethod(this, &LiveSource::runNext, Qt::QueuedConnection);
}

/*!
    \brief Starts the next queued call unless one runs.
*/
void LiveSource::runNext()
{
    while (!m_busy && !m_jobs.isEmpty() && m_state == State::Connected) {
        Job job = m_jobs.takeFirst();
        if (job.cancel && job.cancel->load()) {
            abandon(job.key);
            continue;
        }
        m_busy = true;
        const quint64 serial = ++m_jobSerial;
        m_jobCancel = job.cancel;
        m_jobKey = job.key;
        const QPointer<LiveSource> self(this);
        const Reply reply = job.reply;
        job.run([self, serial, reply](const QJsonObject &result, const QString &error, const QString &detail) {
            reply(result, error, detail);
            if (self)
                self->endJob(serial);
        });
    }
}

/*!
    \brief Ends the running call \a serial and starts the next one.
    \param serial Serial of the call; a stale serial (after a session loss) is ignored.
*/
void LiveSource::endJob(quint64 serial)
{
    if (!m_busy || serial != m_jobSerial)
        return;
    m_busy = false;
    m_jobCancel = {};
    m_jobKey = 0;
    if (!m_jobs.isEmpty())
        QMetaObject::invokeMethod(this, &LiveSource::runNext, Qt::QueuedConnection);
}

/*!
    \brief Returns whether the running call was cancelled.
*/
bool LiveSource::jobCancelled() const
{
    return m_jobCancel && m_jobCancel->load();
}

/*!
    \brief Drops the running call unanswered because it was cancelled.
*/
void LiveSource::dropCancelledJob()
{
    qCInfo(lcAgent).noquote() << "call cancelled on" << name();
    abandon(m_jobKey);
    endJob(m_jobSerial);
}

/*!
    \brief Answers \a reply with the state's error and returns false unless connected.
    \param reply The caller's reply.
*/
bool LiveSource::ensureConnected(const Reply &reply) const
{
    switch (m_state) {
    case State::Connected:
        return true;
    case State::SessionLost:
        reply({}, QStringLiteral("session lost"),
              QStringLiteral("the session to %1 was lost; call connect again").arg(m_profile.endpoint));
        return false;
    case State::Connecting:
        reply({}, QStringLiteral("not connected"),
              QStringLiteral("the connection to %1 is still being opened").arg(m_profile.endpoint));
        return false;
    case State::Disconnected:
        break;
    }
    reply({}, QStringLiteral("not connected"),
          QStringLiteral("source %1 is not connected; call connect").arg(name()));
    return false;
}

/*!
    \brief Opens the read-only session of the profile.
    \param reply Receives the server facts, or the reason of a failure.

    A connected source answers with its facts again; a connect while one is
    being opened is refused.
*/
void LiveSource::connectToServer(Reply reply)
{
    if (m_state == State::Connected) {
        reply(facts(), {}, {});
        return;
    }
    if (m_state == State::Connecting) {
        reply({}, QStringLiteral("busy"),
              QStringLiteral("the connection to %1 is still being opened").arg(m_profile.endpoint));
        return;
    }
    QString error;
    RunnerConnection connection;
    if (!toConnection(m_profile, &connection, &error)) {
        reply({}, QStringLiteral("connection refused"), error);
        return;
    }
    connection.connectTimeoutMs =
        m_profile.limits.value(QStringLiteral("connectTimeoutMs")).toInt(connection.connectTimeoutMs);
    m_connection = connection;
    m_state = State::Connecting;
    m_endpointChosen = false;
    m_facts = {};
    m_namespaces.clear();
    m_cache = {};
    m_coveredRoots.clear();
    m_valueCapturedAt.clear();
    m_rootNodeId.clear();
    m_traversals = 0;
    ++m_session;
    m_connectReply = guard(std::move(reply));

    qCInfo(lcAgent).noquote() << "connecting" << name() << "to" << m_connection.endpointUrl
                              << "security" << wantedSecurity(m_connection) << "user"
                              << (m_connection.userName.isEmpty() ? QStringLiteral("<anonymous>")
                                                                  : m_connection.userName);
    m_service = new OpcUaService(QString(), this);
    connect(m_service, &OpcUaService::endpointDescriptionsChanged, this, &LiveSource::handleEndpoints);
    connect(m_service, &OpcUaService::lastErrorChanged, this, [this](const QString &lastError) {
        if (m_state == State::Connecting && !lastError.isEmpty())
            failConnect(lastError);
    });
    connect(m_service, &OpcUaService::connectedChanged, this, &LiveSource::handleConnected);
    connect(m_service, &OpcUaService::cloneSnapshotReady, this, &LiveSource::handleCloneReady);
    connect(m_service, &OpcUaService::cloneProgress, this,
            [this](quint64 requestId, const CloneProgress &progress) {
                if (requestId == m_traversalId && m_traversalDone && m_traversalProgress)
                    m_traversalProgress(progress.captured, m_traversalMaxNodes,
                                        QStringLiteral("browsing %1: %2 nodes")
                                            .arg(m_traversalRoot)
                                            .arg(progress.captured));
            });
    m_service->initialize();
    m_service->setEndpointUrlRewriteEnabled(m_connection.rewriteEndpointUrl);
    if (m_connection.userName.isEmpty())
        m_service->setAnonymousAuthentication();
    else
        m_service->setUsernameAuthentication(m_connection.userName, m_connection.password);
    // The password stays in the service's authentication only.
    m_connection.password.clear();
    m_connectTimer.start(std::max(1, m_connection.connectTimeoutMs));
    m_service->requestEndpoints(m_connection.endpointUrl);
}

/*!
    \brief Connects to the endpoint of \a endpoints that matches the profile's security.
    \param endpoints Endpoints the server offered.
*/
void LiveSource::handleEndpoints(const QList<QOpcUaEndpointDescription> &endpoints)
{
    if (m_state != State::Connecting || m_endpointChosen || endpoints.isEmpty())
        return;
    QString offered;
    const int index = selectEndpoint(endpoints, m_connection, &offered);
    if (index < 0) {
        failConnect(QStringLiteral("no endpoint with security %1; offered: %2")
                        .arg(wantedSecurity(m_connection), offered));
        return;
    }
    m_endpointChosen = true;
    m_service->connectToEndpoint(index);
}

/*!
    \brief Reacts to the session opening (\a connected) or closing.
    \param connected Whether the session is open.
*/
void LiveSource::handleConnected(bool connected)
{
    if (connected && m_state == State::Connecting) {
        m_connectTimer.stop();
        m_state = State::Connected;
        readServerFacts();
        return;
    }
    if (!connected && m_state == State::Connecting) {
        failConnect(QStringLiteral("the server closed the connection"));
        return;
    }
    if (!connected && m_state == State::Connected) {
        qCWarning(lcAgent).noquote() << "session lost:" << name() << m_profile.endpoint;
        dropSession(State::SessionLost, QStringLiteral("session lost"),
                    QStringLiteral("the session to %1 was lost; call connect again").arg(m_profile.endpoint));
    }
}

/*!
    \brief Ends the running connect call with \a error.
    \param error Why the connection failed.
*/
void LiveSource::failConnect(const QString &error)
{
    if (m_state != State::Connecting)
        return;
    qCWarning(lcAgent).noquote() << "connect failed:" << name() << error;
    dropSession(State::Disconnected, QStringLiteral("connection failed"), error);
}

/*!
    \brief Ends every pending call with \a error and \a detail and drops the service.
    \param next State after the drop.
    \param error Error of the pending calls.
    \param detail Detail of the pending calls.
*/
void LiveSource::dropSession(State next, const QString &error, const QString &detail)
{
    m_connectTimer.stop();
    m_state = next;
    ++m_session;
    if (m_service) {
        m_service->disconnect(this);
        m_service->deleteLater();
        m_service = nullptr;
    }
    m_connectReply = {};
    m_cancelPoll.stop();
    m_traversalDone = {};
    m_traversalProgress = {};
    m_jobs.clear();
    m_busy = false;
    ++m_jobSerial;
    m_jobCancel = {};
    m_jobKey = 0;
    const QHash<quint64, Pending> pending = std::exchange(m_pending, {});
    for (const Pending &call : pending) {
        if (*call.answered)
            continue;
        *call.answered = true;
        call.reply({}, error, detail);
    }
}

/*!
    \brief Closes the session.
    \param reply Receives \c closed once the session is closed (or after kDisconnectTimeoutMs).
*/
void LiveSource::disconnectFromServer(Reply reply)
{
    const QJsonObject closed{{QStringLiteral("source"), name()}, {QStringLiteral("closed"), true}};
    if (!m_service) {
        m_state = State::Disconnected;
        reply(closed, {}, {});
        return;
    }
    OpcUaService *service = m_service;
    const bool wasConnected = m_state == State::Connected;
    m_service = nullptr;
    service->disconnect(this);
    dropSession(State::Disconnected, QStringLiteral("disconnected"), QStringLiteral("the source was closed"));
    if (!wasConnected) {
        service->deleteLater();
        reply(closed, {}, {});
        return;
    }
    auto done = std::make_shared<bool>(false);
    const auto finish = [service, done, reply, closed]() {
        if (*done)
            return;
        *done = true;
        service->deleteLater();
        reply(closed, {}, {});
    };
    connect(service, &OpcUaService::connectedChanged, service, [finish](bool connected) {
        if (!connected)
            finish();
    });
    QTimer::singleShot(kDisconnectTimeoutMs, service, finish);
    service->disconnectFromServer();
}

/*!
    \brief Reads the NamespaceArray, BuildInfo and limits and answers the connect call.
*/
void LiveSource::readServerFacts()
{
    QOpcUaClient *client = m_service ? m_service->client() : nullptr;
    if (!client) {
        dropSession(State::SessionLost, QStringLiteral("session lost"),
                    QStringLiteral("the session closed right after opening"));
        return;
    }
    QList<QOpcUaReadItem> items{QOpcUaReadItem(kNamespaceArray, QOpcUa::NodeAttribute::Value)};
    for (const FactVariable &variable : kFactVariables)
        items.append(QOpcUaReadItem(QLatin1String(variable.nodeId), QOpcUa::NodeAttribute::Value));
    const quint64 session = m_session;
    readItems(client, this, items, [this, session](bool ok, const QList<QOpcUaReadResult> &results) {
        // The answer (or timeout) of an earlier session must not touch a newer one.
        if (session != m_session)
            return;
        QJsonObject server;
        QJsonObject limits;
        QJsonObject capabilities;
        for (const QOpcUaReadResult &result : results) {
            if (result.statusCode() != QOpcUa::UaStatusCode::Good || !result.value().isValid())
                continue;
            if (result.nodeId() == kNamespaceArray) {
                m_namespaces = result.value().toStringList();
                continue;
            }
            for (const FactVariable &variable : kFactVariables) {
                if (result.nodeId() != QLatin1String(variable.nodeId))
                    continue;
                const QString group = QLatin1String(variable.group);
                QJsonObject &target = group == QLatin1String("server") ? server
                                      : group == QLatin1String("operationLimits") ? limits
                                                                                   : capabilities;
                target.insert(QLatin1String(variable.name), factJson(result.value()));
            }
        }
        if (!ok)
            qCWarning(lcAgent).noquote() << "server facts of" << name() << "were not read";
        m_cache.namespaceUris = m_namespaces;
        // A root given in the nsu= form is used in the server's ns= spelling.
        if (!m_profile.root.isEmpty()) {
            QString rootError;
            m_rootNodeId = normalizedNodeId(m_profile.root, &rootError);
            if (m_rootNodeId.isEmpty())
                qCWarning(lcAgent).noquote() << "profile root of" << name() << "kept as written:" << rootError;
        }
        m_cache.rootNodeId = rootNodeId();
        m_facts = {{QStringLiteral("server"), server},
                   {QStringLiteral("operationLimits"), limits},
                   {QStringLiteral("serverCapabilities"), capabilities}};
        qCInfo(lcAgent).noquote() << "connected" << name() << "namespaces:" << m_namespaces.size();
        if (const Reply reply = std::exchange(m_connectReply, {}))
            reply(facts(), {}, {});
    });
}

/*!
    \brief Returns the facts connect and server_info report.
*/
QJsonObject LiveSource::facts() const
{
    QJsonObject result = m_facts;
    result.insert(QStringLiteral("source"), name());
    result.insert(QStringLiteral("kind"), kind());
    result.insert(QStringLiteral("endpoint"), m_profile.endpoint);
    result.insert(QStringLiteral("role"), m_profile.role);
    result.insert(QStringLiteral("allowedBy"), m_allowedBy);
    result.insert(QStringLiteral("root"), rootNodeId());
    result.insert(QStringLiteral("security"),
                  QJsonObject{{QStringLiteral("mode"), m_connection.securityMode},
                              {QStringLiteral("policy"), m_connection.securityPolicy}});
    QJsonObject auth{{QStringLiteral("type"), m_profile.auth}};
    if (!m_profile.user.isEmpty())
        auth.insert(QStringLiteral("user"), m_profile.user);
    result.insert(QStringLiteral("authentication"), auth);
    result.insert(QStringLiteral("namespaces"), QJsonArray::fromStringList(m_namespaces));
    return result;
}

/*!
    \brief Returns attribute-error counts of the nodes seen so far.

    CODESYS answers some attributes of some nodes with Bad status codes; the
    counts by "attribute: status" tell the agent which answers to expect
    before it trips over them.
*/
QJsonObject LiveSource::quirks() const
{
    QHash<QString, int> counts;
    for (const Twin::TwinNode &node : m_cache.nodes) {
        for (const QString &error : node.attributeErrors)
            ++counts[error];
    }
    QJsonObject result;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        result.insert(it.key(), it.value());
    return result;
}

/*!
    \brief Answers the server facts, the cache size and the quirks found so far.
    \param cancel Unused; the facts are cached per session.
    \param reply Receives the facts.
*/
void LiveSource::serverInfo(CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    if (!ensureConnected(reply))
        return;
    QJsonObject info = facts();
    info.insert(QStringLiteral("quirks"), quirks());
    info.insert(QStringLiteral("cachedNodes"), int(m_cache.nodes.size()));
    reply(info, {}, {});
}

/*!
    \brief Browses below \a root into the cache and reports the outcome to \a done.
    \param root NodeId the traversal starts at; it is captured too.
    \param maxDepth Levels below \a root that are browsed (1 browses \a root only).
    \param maxNodes Most nodes captured.
    \param progress Receives the captured node count; may be empty.
    \param done Receives the outcome; not called when the call was cancelled
           or the session was lost.
    \param values Whether variable values are read too.
    \param dictionaries Whether the type dictionaries of the server are read
           too; only a snapshot file needs them.

    The traversal is the snapshot's Strict traversal without values: the
    same attributes, DataType facts and completeness rule as a snapshot.
*/
void LiveSource::traverse(const QString &root, int maxDepth, int maxNodes, Progress progress, TraversalDone done,
                          bool values, bool dictionaries)
{
    if (jobCancelled()) {
        dropCancelledJob();
        return;
    }
    if (!m_service || m_state != State::Connected)
        return;
    SnapshotRequest request =
        makeSnapshotRequest(SnapshotScopeKind::Node, root, values, maxNodes, 0, SnapshotStrategy::Strict);
    request.options.maxDepth = maxDepth;
    request.options.captureTypeDictionaries = dictionaries;
    m_traversalDone = std::move(done);
    m_traversalProgress = std::move(progress);
    m_traversalMaxNodes = maxNodes;
    m_traversalRoot = root;
    m_traversalValues = values;
    m_traversalStarted = QDateTime::currentDateTimeUtc();
    m_cancelSent = false;
    m_traversalClock.start();
    m_cancelPoll.start();
    qCInfo(lcAgent).noquote() << "traversal" << name() << root << "depth" << maxDepth << "maxNodes" << maxNodes;
    m_service->browseForClone(root, ++m_traversalId, request.options);
}

/*!
    \brief Merges the traversal \a requestId into the cache and reports it.
    \param requestId Request id of the traversal.
    \param nodes Captured nodes.
    \param namespaceUris NamespaceArray of the server.
    \param completion How the traversal ended.

    The captured nodes go into the cache whatever the outcome, so even an
    incomplete or cancelled traversal is not browsed again; only a root the
    server does not know is dropped and reported as missing. A session loss
    ends every pending call instead. The captured nodes are converted to a
    model on a worker thread; the merge and the answer follow on this thread.
*/
void LiveSource::handleCloneReady(quint64 requestId, const QList<CloneNode> &nodes,
                                  const QStringList &namespaceUris, const CloneCompletion &completion)
{
    if (!m_traversalDone || requestId != m_traversalId)
        return;
    m_cancelPoll.stop();
    const TraversalDone done = std::exchange(m_traversalDone, {});
    m_traversalProgress = {};
    if (completion.state == CloneCompletion::State::SessionLost) {
        qCWarning(lcAgent).noquote() << "session lost during traversal:" << name() << m_profile.endpoint;
        dropSession(State::SessionLost, QStringLiteral("session lost"),
                    QStringLiteral("the session to %1 was lost; call connect again").arg(m_profile.endpoint));
        return;
    }

    TraversalResult result;
    result.elapsedMs = m_traversalClock.elapsed();
    // The browser captures the root even when the server does not know it;
    // such a root is not found, and it never enters the cache.
    const bool unknownRoot =
        !nodes.isEmpty()
        && std::any_of(nodes.first().attributeErrors.cbegin(), nodes.first().attributeErrors.cend(),
                       [](const QString &error) {
                           return error.startsWith(QLatin1String("NodeClass:"))
                                  && (error.contains(QLatin1String("BadNodeIdUnknown"))
                                      || error.contains(QLatin1String("BadNodeIdInvalid")));
                       });
    if (!nodes.isEmpty() && !unknownRoot) {
        SnapshotInput &input = result.input;
        input.application = QStringLiteral("opcuamanager-cli");
        input.applicationVersion = QCoreApplication::applicationVersion();
        input.created = m_traversalStarted;
        input.scope.kind = QStringLiteral("Node");
        input.scope.rootNodeId = m_traversalRoot;
        input.scope.includeValues = m_traversalValues;
        input.scope.strategy = QStringLiteral("strict");
        input.nodes = nodes;
        input.namespaceUris = namespaceUris;
        input.completion = completion;
    }
    const CompletenessReport report = assessCompleteness(completion, nodes);
    result.ok = !nodes.isEmpty() && !unknownRoot;
    result.complete = report.complete;
    result.reasons = report.reasons;
    result.nodes = result.ok ? int(nodes.size()) : 0;
    if (unknownRoot)
        result.error = QStringLiteral("the server has no node %1").arg(m_traversalRoot);
    else if (!result.ok)
        result.error = QStringLiteral("the server could not browse %1").arg(m_traversalRoot);
    qCInfo(lcAgent).noquote() << "traversal done" << name() << m_traversalRoot << result.nodes << "nodes"
                              << result.elapsedMs << "ms complete" << result.complete
                              << result.reasons.join(QLatin1Char(','));
    const bool cancelled = completion.state == CloneCompletion::State::Cancelled;
    const quint64 serial = m_jobSerial;
    if (!result.ok) {
        if (cancelled || jobCancelled()) {
            dropCancelledJob();
            return;
        }
        // The service releases its browser only after this signal returns; the
        // call continues (possibly with the next traversal) from the event loop.
        QMetaObject::invokeMethod(
            this,
            [this, serial, done, result]() {
                if (m_busy && serial == m_jobSerial && m_state == State::Connected)
                    done(result);
            },
            Qt::QueuedConnection);
        return;
    }

    // Turning a large traversal into a model takes seconds (about 5 s for
    // 20 000 nodes in a debug build), so it runs on a worker thread and the
    // event loop keeps answering ping, cancellations and other sources. Only
    // the merge into the cache runs here; one job at a time owns the cache.
    struct Converted
    {
        Twin::TwinModel piece;
        QString error;
        bool ok = false;
        qint64 elapsedMs = 0;
    };
    auto converted = std::make_shared<Converted>();
    const SnapshotInput input = result.input;
    QThread *worker = QThread::create([input, converted]() {
        QElapsedTimer timer;
        timer.start();
        converted->ok = Twin::parseModel(AddressSpaceSnapshot::toJson(input), &converted->piece, &converted->error);
        converted->elapsedMs = timer.elapsed();
    });
    // The thread object goes away even when this source is closed first.
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    const QString root = m_traversalRoot;
    const QDateTime captured = m_traversalStarted;
    connect(worker, &QThread::finished, this,
            [this, serial, cancelled, done, result, converted, root, captured]() {
        // A session loss or close in the meantime already ended the job.
        if (!m_busy || serial != m_jobSerial || m_state != State::Connected)
            return;
        QElapsedTimer timer;
        timer.start();
        if (converted->ok) {
            mergeModel(&m_cache, converted->piece);
            m_layoutsDirty = true;
            for (const Twin::TwinNode &node : std::as_const(converted->piece.nodes)) {
                if (node.hasValue)
                    m_valueCapturedAt.insert(node.nodeId, captured);
            }
        } else {
            qCWarning(lcAgent).noquote() << "traversal of" << root << "not merged:" << converted->error;
        }
        ++m_traversals;
        qCInfo(lcAgent).noquote() << "traversal of" << root << "converted in" << converted->elapsedMs
                                  << "ms on a worker, merged in" << timer.elapsed() << "ms";
        if (cancelled || jobCancelled()) {
            dropCancelledJob();
            return;
        }
        done(result);
    });
    worker->start();
}

/*!
    \brief Returns the server spelling of the NodeId reference \a ref.
    \param ref A NodeId ("ns=3;s=...", "i=85") or its "nsu=<uri>;..." form.
    \param error Receives why \a ref is not a NodeId the server can know.

    A node the cache knows keeps its cached spelling; otherwise the namespace
    URI is replaced by its index of the NamespaceArray and a NodeId without
    namespace gets "ns=0;".
*/
QString LiveSource::normalizedNodeId(const QString &ref, QString *error) const
{
    QString ignored;
    const qsizetype known = resolveNode(m_cache, rootNodeId(), ref, &ignored);
    if (known >= 0)
        return m_cache.nodes.at(known).nodeId;
    static const QRegularExpression uriForm(QStringLiteral("^nsu=(.*?);([isgb]=.*)$"),
                                            QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression indexForm(QStringLiteral("^ns=\\d+;[isgb]=.+$"),
                                              QRegularExpression::DotMatchesEverythingOption);
    static const QRegularExpression bareForm(QStringLiteral("^[isgb]=.+$"),
                                             QRegularExpression::DotMatchesEverythingOption);
    if (ref.startsWith(QLatin1String("nsu="))) {
        const QRegularExpressionMatch match = uriForm.match(ref);
        if (!match.hasMatch()) {
            *error = QStringLiteral("malformed node reference %1 (expected nsu=<uri>;<i|s|g|b>=<id>)").arg(ref);
            return {};
        }
        const qsizetype ns = m_namespaces.indexOf(match.captured(1));
        if (ns < 0) {
            *error = QStringLiteral("the server has no namespace %1").arg(match.captured(1));
            return {};
        }
        return QStringLiteral("ns=%1;%2").arg(ns).arg(match.captured(2));
    }
    if (indexForm.match(ref).hasMatch())
        return ref;
    if (bareForm.match(ref).hasMatch())
        return QStringLiteral("ns=0;") + ref;
    *error = QStringLiteral("malformed node reference %1 (use a NodeId, the nsu= form or a /path below the root)")
                 .arg(ref);
    return {};
}

/*!
    \brief Resolves \a ref to a NodeId and passes it to \a done.
    \param ref Empty for the root, a NodeId, its nsu= form, or a /path below the root.
    \param progress Receives the progress of level traversals; may be empty.
    \param done Receives the NodeId, or an error and its detail.
    \param attempts Level traversals still allowed; negative to derive it from the path.

    A path is resolved in the cache. When it leads below a node whose
    children the cache does not know, that one level is browsed and the path
    resolved again; a node whose children are known and that lacks the next
    segment ends the search with "node not found".
*/
void LiveSource::locate(const QString &ref, Progress progress, Located done, int attempts)
{
    const QString trimmed = ref.trimmed();
    if (trimmed.isEmpty()) {
        done(rootNodeId(), {}, {});
        return;
    }
    if (!trimmed.startsWith(QLatin1Char('/'))) {
        QString error;
        const QString nodeId = normalizedNodeId(trimmed, &error);
        if (nodeId.isEmpty())
            done({}, QStringLiteral("node not found"), error);
        else
            done(nodeId, {}, {});
        return;
    }
    QString error;
    const qsizetype found = resolveNode(m_cache, rootNodeId(), trimmed, &error);
    if (found >= 0) {
        done(m_cache.nodes.at(found).nodeId, {}, {});
        return;
    }
    const QStringList segments = trimmed.mid(1).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (attempts < 0)
        attempts = int(segments.size()) + 1;
    // The deepest cached node the path passes; the root when none.
    qsizetype parent = -1;
    for (qsizetype length = segments.size() - 1; length >= 1 && parent < 0; --length) {
        QString ignored;
        parent = resolveNode(m_cache, rootNodeId(),
                             QLatin1Char('/') + segments.first(length).join(QLatin1Char('/')), &ignored);
    }
    if (parent < 0)
        parent = m_cache.indexOf(rootNodeId());
    if ((parent >= 0 && m_cache.nodes.at(parent).browseComplete) || attempts == 0) {
        done({}, QStringLiteral("node not found"), error);
        return;
    }
    const QString level = parent >= 0 ? m_cache.nodes.at(parent).nodeId : rootNodeId();
    traverse(level, 1, kLevelNodes, progress,
             [this, trimmed, progress, done, attempts](const TraversalResult &result) {
                 if (!result.ok) {
                     done({}, QStringLiteral("node not found"), result.error);
                     return;
                 }
                 locate(trimmed, progress, done, attempts - 1);
             });
}

/*!
    \brief Returns whether a complete full-depth traversal covered \a nodeId.
    \param nodeId A cached node.
*/
bool LiveSource::covered(const QString &nodeId) const
{
    qsizetype index = m_cache.indexOf(nodeId);
    // The step bound stops on a parent cycle.
    for (qsizetype steps = 0; index >= 0 && steps <= m_cache.nodes.size(); ++steps) {
        const Twin::TwinNode &node = m_cache.nodes.at(index);
        if (m_coveredRoots.contains(node.nodeId))
            return true;
        if (node.parentNodeId.isEmpty())
            return false;
        index = m_cache.indexOf(node.parentNodeId);
    }
    return false;
}

/*!
    \brief Returns whether the cache knows the node \a index and its descendants down to \a depth levels.
    \param index A cached node.
    \param depth Levels below the node whose children must be known.
*/
bool LiveSource::knownToDepth(qsizetype index, int depth) const
{
    const Twin::TwinNode &node = m_cache.nodes.at(index);
    if (!node.browseComplete)
        return false;
    if (depth <= 1)
        return true;
    for (const qsizetype child : m_cache.childrenOf(node.nodeId)) {
        if (!knownToDepth(child, depth - 1))
            return false;
    }
    return true;
}

/*!
    \brief Returns the coverage member of find and index.
    \param searched Nodes of the subtree examined in the cache.
    \param complete Whether the subtree is completely known.
    \param reasons Gaps of the traversal when not complete.
    \param basis "live" after a traversal of this call, "cache" without one.
    \param rootNodeId Root of the subtree.
    \param maxNodes Node limit the traversal had.
*/
QJsonObject LiveSource::coverageOf(int searched, bool complete, const QStringList &reasons,
                                   const QString &basis, const QString &rootNodeId, int maxNodes) const
{
    QJsonObject coverage{{QStringLiteral("searchedNodes"), searched},
                         {QStringLiteral("complete"), complete},
                         {QStringLiteral("basis"), basis}};
    if (!complete) {
        coverage.insert(QStringLiteral("reasons"), QJsonArray::fromStringList(reasons));
        coverage.insert(QStringLiteral("reason"), reasons.join(QStringLiteral(", ")));
        coverage.insert(QStringLiteral("hint"),
                        QStringLiteral("the subtree was not searched completely; call index with root=%1 "
                                       "and a maxNodes larger than %2, then search again")
                            .arg(nsuForm(m_cache, rootNodeId))
                            .arg(maxNodes));
    }
    return coverage;
}

/*!
    \brief Answers a find below \a rootNodeId from the cache.
    \param filter Match criteria.
    \param rootNodeId Root of the search.
    \param coverage Coverage of the answer; its searchedNodes is filled in here.
    \param done Receives the result.
*/
void LiveSource::answerFind(const FindFilter &filter, const QString &rootNodeId, const QJsonObject &coverage,
                            const Reply &done) const
{
    const qsizetype root = m_cache.indexOf(rootNodeId);
    if (root < 0) {
        done({}, QStringLiteral("node not found"), QStringLiteral("the server has no node %1").arg(rootNodeId));
        return;
    }
    const FindResult result = findNodes(m_cache, root, filter);
    QJsonObject withSearched = coverage;
    withSearched.insert(QStringLiteral("searchedNodes"), result.searched);
    done({{QStringLiteral("source"), name()},
          {QStringLiteral("root"), nodeSummary(m_cache, root).value(QStringLiteral("path"))},
          {QStringLiteral("matches"), result.matches},
          {QStringLiteral("truncated"), result.truncated},
          {QStringLiteral("coverage"), withSearched}},
         {}, {});
}

/*!
    \brief Answers a browse of \a nodeId from the cache.
    \param nodeId The browsed node.
    \param depth Levels to list.
    \param limit Most entries in the answer.
    \param done Receives the result.
*/
void LiveSource::answerBrowse(const QString &nodeId, int depth, int limit, const Reply &done) const
{
    const qsizetype index = m_cache.indexOf(nodeId);
    if (index < 0) {
        done({}, QStringLiteral("node not found"), QStringLiteral("the server has no node %1").arg(nodeId));
        return;
    }
    bool truncated = false;
    const QJsonArray children = browseChildren(m_cache, index, depth, limit, &truncated);
    done({{QStringLiteral("source"), name()},
          {QStringLiteral("node"), nodeSummary(m_cache, index)},
          {QStringLiteral("order"), childOrder(m_cache, index)},
          {QStringLiteral("children"), children},
          {QStringLiteral("truncated"), truncated}},
         {}, {});
}

/*!
    \brief Answers an index of \a rootNodeId from the cache.
    \param rootNodeId Root of the indexed subtree.
    \param result Outcome of the traversal (complete for a covered subtree).
    \param basis "live" or "cache".
    \param maxNodes Node limit of the traversal.
    \param done Receives the result.
*/
void LiveSource::answerIndex(const QString &rootNodeId, const TraversalResult &result, const QString &basis,
                             int maxNodes, const Reply &done) const
{
    const qsizetype root = m_cache.indexOf(rootNodeId);
    if (root < 0) {
        done({}, QStringLiteral("node not found"), QStringLiteral("the server has no node %1").arg(rootNodeId));
        return;
    }
    FindFilter all;
    all.limit = 0;
    const int searched = findNodes(m_cache, root, all).searched;
    done({{QStringLiteral("source"), name()},
          {QStringLiteral("root"), nodeSummary(m_cache, root).value(QStringLiteral("path"))},
          {QStringLiteral("nodes"), searched},
          {QStringLiteral("cachedNodes"), int(m_cache.nodes.size())},
          {QStringLiteral("elapsedMs"), double(result.elapsedMs)},
          {QStringLiteral("coverage"),
           coverageOf(searched, result.complete, result.reasons, basis, rootNodeId, maxNodes)}},
         {}, {});
}

/*!
    \brief Answers the children of \a ref down to \a depth levels.
    \param ref Node reference; the root when empty.
    \param depth Levels to list.
    \param limit Most entries in the answer.
    \param cancel Cancellation of the call.
    \param reply Receives the result.

    While another call runs, levels the cache knows are answered at once
    instead of waiting for it. Levels the cache does not know are browsed first, at most \a limit nodes.
*/
void LiveSource::browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    // While a long call runs, levels the cache already knows are answered at once.
    if (m_busy && !(cancel && cancel->load())) {
        const qsizetype index = cachedIndex(ref);
        if (index >= 0 && knownToDepth(index, depth)) {
            answerBrowse(m_cache.nodes.at(index).nodeId, depth, limit, reply);
            return;
        }
    }
    enqueue(std::move(cancel), std::move(reply), [this, ref, depth, limit](Reply done) {
        locate(ref, {}, [this, depth, limit, done](const QString &nodeId, const QString &error,
                                                   const QString &detail) {
            if (!error.isEmpty()) {
                done({}, error, detail);
                return;
            }
            const qsizetype index = m_cache.indexOf(nodeId);
            if (index >= 0 && knownToDepth(index, depth)) {
                answerBrowse(nodeId, depth, limit, done);
                return;
            }
            traverse(nodeId, depth, limit + 1, {},
                     [this, nodeId, depth, limit, done](const TraversalResult &result) {
                         if (!result.ok) {
                             done({}, QStringLiteral("node not found"), result.error);
                             return;
                         }
                         answerBrowse(nodeId, depth, limit, done);
                     });
        });
    });
}

/*!
    \brief Answers the nodes below \a rootRef that match \a filter.
    \param filter Match criteria.
    \param rootRef Start of the search; the root when empty.
    \param budget Most nodes a traversal of this call captures.
    \param cancel Cancellation of the call.
    \param progress Receives the traversal's progress.
    \param reply Receives the matches and the coverage.

    A covered subtree is searched in the cache. Otherwise the subtree is
    browsed first, up to \a budget nodes; an incomplete traversal is reported
    in the coverage with a hint to index the subtree.
*/
void LiveSource::find(const FindFilter &filter, const QString &rootRef, int budget, CancelToken cancel,
                      Progress progress, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    enqueue(std::move(cancel), std::move(reply), [this, filter, rootRef, budget, progress](Reply done) {
        locate(rootRef, progress, [this, filter, budget, progress, done](const QString &nodeId,
                                                                         const QString &error,
                                                                         const QString &detail) {
            if (!error.isEmpty()) {
                done({}, error, detail);
                return;
            }
            if (covered(nodeId)) {
                answerFind(filter, nodeId, coverageOf(0, true, {}, QStringLiteral("cache"), nodeId, budget), done);
                return;
            }
            traverse(nodeId, kFullDepth, budget, progress,
                     [this, filter, nodeId, budget, done](const TraversalResult &result) {
                         if (!result.ok) {
                             done({}, QStringLiteral("node not found"), result.error);
                             return;
                         }
                         if (result.complete)
                             m_coveredRoots.insert(nodeId);
                         answerFind(filter, nodeId,
                                    coverageOf(0, result.complete, result.reasons, QStringLiteral("live"),
                                               nodeId, budget),
                                    done);
                     });
        });
    });
}

/*!
    \brief Browses the subtree of \a rootRef into the cache.
    \param rootRef Subtree; the root when empty.
    \param maxNodes Most nodes captured.
    \param cancel Cancellation of the call.
    \param progress Receives the traversal's progress.
    \param reply Receives the node count, the cache size and the coverage.

    A covered subtree answers from the cache without a traversal.
*/
void LiveSource::index(const QString &rootRef, int maxNodes, CancelToken cancel, Progress progress,
                       Reply reply)
{
    if (!ensureConnected(reply))
        return;
    enqueue(std::move(cancel), std::move(reply), [this, rootRef, maxNodes, progress](Reply done) {
        locate(rootRef, progress, [this, maxNodes, progress, done](const QString &nodeId, const QString &error,
                                                                   const QString &detail) {
            if (!error.isEmpty()) {
                done({}, error, detail);
                return;
            }
            if (covered(nodeId)) {
                TraversalResult cached;
                cached.ok = true;
                cached.complete = true;
                answerIndex(nodeId, cached, QStringLiteral("cache"), maxNodes, done);
                return;
            }
            traverse(nodeId, kFullDepth, maxNodes, progress,
                     [this, nodeId, maxNodes, done](const TraversalResult &result) {
                         if (!result.ok) {
                             done({}, QStringLiteral("node not found"), result.error);
                             return;
                         }
                         if (result.complete)
                             m_coveredRoots.insert(nodeId);
                         answerIndex(nodeId, result, QStringLiteral("live"), maxNodes, done);
                     });
        });
    });
}

/*!
    \brief Returns the structure layouts derived from the cache, recomputed after a merge.
*/
const QHash<QString, Twin::Layout> &LiveSource::layouts() const
{
    if (m_layoutsDirty) {
        m_layouts = Twin::deriveLayouts(m_cache);
        m_layoutsDirty = false;
    }
    return m_layouts;
}

/*!
    \brief Returns the cache index of \a ref, resolved without asking the server.
    \param ref Empty for the root, a NodeId, its nsu= form, or a /path below the root.

    Returns -1 when the cache does not hold the node.
*/
qsizetype LiveSource::cachedIndex(const QString &ref) const
{
    const QString trimmed = ref.trimmed();
    QString error;
    if (trimmed.isEmpty())
        return m_cache.indexOf(rootNodeId());
    if (!trimmed.startsWith(QLatin1Char('/'))) {
        const QString nodeId = normalizedNodeId(trimmed, &error);
        return nodeId.isEmpty() ? -1 : m_cache.indexOf(nodeId);
    }
    return resolveNode(m_cache, rootNodeId(), trimmed, &error);
}

/*!
    \brief Returns whether the cached node at \a index can be described without browsing.
    \param index Cache index; -1 is never describable.

    Its children must be known and, for a variable, its value.
*/
bool LiveSource::describable(qsizetype index) const
{
    if (index < 0)
        return false;
    const Twin::TwinNode &node = m_cache.nodes.at(index);
    return node.browseComplete && (node.nodeClass != kVariableClass || node.hasValue);
}

/*!
    \brief Returns the description of the cached node at \a index.
    \param index Cache index of the node.

    A value carries \c valueCapturedAt, the start of the traversal that read
    it; read gives a current value.
*/
QJsonObject LiveSource::cachedDescription(qsizetype index) const
{
    QJsonObject description = Agent::describeNode(m_cache, index);
    description.insert(QStringLiteral("source"), name());
    const QDateTime captured = m_valueCapturedAt.value(m_cache.nodes.at(index).nodeId);
    if (captured.isValid() && description.contains(QStringLiteral("value")))
        description.insert(QStringLiteral("valueCapturedAt"), captured.toString(Qt::ISODateWithMs));
    return description;
}

/*!
    \brief Answers everything the session knows about \a ref.
    \param ref Node reference.
    \param cancel Cancellation of the call.
    \param reply Receives the description.

    A node that is not cached, whose children are unknown, or a variable
    without a value is browsed one level with values first. While another
    call runs, a node the cache knows is answered at once instead of waiting.
*/
void LiveSource::describeNode(const QString &ref, CancelToken cancel, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    // While a long call runs, a node the cache already knows is answered at once.
    if (m_busy && !(cancel && cancel->load())) {
        const qsizetype index = cachedIndex(ref);
        if (index >= 0 && describable(index)) {
            reply(cachedDescription(index), {}, {});
            return;
        }
    }
    enqueue(std::move(cancel), std::move(reply), [this, ref](Reply done) {
        locate(ref, {}, [this, done](const QString &nodeId, const QString &error, const QString &detail) {
            if (!error.isEmpty()) {
                done({}, error, detail);
                return;
            }
            const auto answer = [this, nodeId, done]() {
                const qsizetype index = m_cache.indexOf(nodeId);
                if (index < 0) {
                    done({}, QStringLiteral("node not found"), QStringLiteral("the server has no node %1").arg(nodeId));
                    return;
                }
                done(cachedDescription(index), {}, {});
            };
            if (describable(m_cache.indexOf(nodeId))) {
                answer();
                return;
            }
            traverse(nodeId, 1, kLevelNodes, {}, [answer, done](const TraversalResult &result) {
                if (!result.ok) {
                    done({}, QStringLiteral("node not found"), result.error);
                    return;
                }
                answer();
            }, true);
        });
    });
}

/*!
    \brief Answers what the session knows about the type \a ref.
    \param ref NodeId or name of the type.
    \param cancel Cancellation of the call.
    \param reply Receives the description.

    Types are known from the nodes browsed so far. The layout of a structure
    type is derived from the value of one instance: when no verified layout
    is known yet, the first cached instance is browsed whole (nested
    structures included) with values and the layout derived again.
*/
void LiveSource::describeType(const QString &ref, CancelToken cancel, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    enqueue(std::move(cancel), std::move(reply), [this, ref](Reply done) {
        QString error;
        const QString typeId = resolveType(m_cache, ref, &error);
        const QString noInstance = QStringLiteral("no instance of %1 seen yet; find one first").arg(ref);
        if (typeId.isEmpty()) {
            done({}, QStringLiteral("type not found"), QStringLiteral("%1; %2").arg(error, noInstance));
            return;
        }
        const auto answer = [this, typeId, done]() {
            QJsonObject description = Agent::describeType(m_cache, layouts(), typeId);
            description.insert(QStringLiteral("source"), name());
            done(description, {}, {});
        };
        const auto layout = layouts().constFind(typeId);
        if (layout == layouts().constEnd() || layout->verified) {
            answer();
            return;
        }
        QString instance;
        for (const Twin::TwinNode &node : std::as_const(m_cache.nodes)) {
            if (node.nodeClass == kVariableClass && node.dataTypeId == typeId && node.valueRank < 1) {
                instance = node.nodeId;
                break;
            }
        }
        if (instance.isEmpty()) {
            done({}, QStringLiteral("type not found"), noInstance);
            return;
        }
        traverse(instance, kFullDepth, kLevelNodes, {}, [answer](const TraversalResult &) { answer(); }, true);
    });
}

/*!
    \brief State of one read call.
*/
struct LiveSource::ReadCall
{
    QStringList refs;                         //!< References in request order.
    bool decode = true;                       //!< Whether structure values are decoded.
    Reply done;                               //!< The call's reply.
    quint64 serial = 0;                       //!< Serial of the call; stale callbacks are ignored.
    QStringList nodeIds;                      //!< Resolved NodeId per reference; empty when not resolved.
    QStringList errors;                       //!< Resolution or read error per reference.
    QStringList details;                      //!< Detail of the error per reference.
    QList<int> resolved;                      //!< Indexes of resolved references, in order.
    QHash<int, QOpcUaReadResult> results;     //!< Read result per reference index.
    bool learned = false;                     //!< Whether unknown layouts were learned already.
};

/*!
    \brief Reads the current values of \a refs.
    \param refs Node references (at most 100, checked by the tool).
    \param decode Whether structure values are decoded.
    \param cancel Cancellation of the call.
    \param reply Receives one entry per reference.

    The Value attribute is read with status, source and server timestamp, in
    Read requests of at most the server's MaxNodesPerRead nodes (100 when the
    server publishes no limit). A reference that does not resolve, or a node
    the server does not know, is an entry with its error or status; the call
    itself succeeds.

    A structure value is decoded when a layout for its encoding is known.
    With \a decode and no known layout, the structure variable is browsed
    whole with values first so its layout can be derived; when that fails
    too, the body stays raw and the members' values captured by that browse
    are added.
*/
void LiveSource::read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    enqueue(std::move(cancel), std::move(reply), [this, refs, decode](Reply done) {
        auto call = std::make_shared<ReadCall>();
        call->refs = refs;
        call->decode = decode;
        call->done = std::move(done);
        call->serial = m_jobSerial;
        call->nodeIds.resize(refs.size());
        call->errors.resize(refs.size());
        call->details.resize(refs.size());
        resolveReads(call, 0);
    });
}

/*!
    \brief Resolves the references of \a call from \a next on, then reads them.
    \param call The read call.
    \param next Index of the next reference to resolve.
*/
void LiveSource::resolveReads(const std::shared_ptr<ReadCall> &call, int next)
{
    if (next >= call->refs.size()) {
        readBatch(call, 0);
        return;
    }
    locate(call->refs.at(next), {}, [this, call, next](const QString &nodeId, const QString &error,
                                                      const QString &detail) {
        if (error.isEmpty()) {
            call->nodeIds[next] = nodeId;
            call->resolved.append(next);
        } else {
            call->errors[next] = error;
            call->details[next] = detail;
        }
        resolveReads(call, next + 1);
    });
}

/*!
    \brief Reads the resolved references of \a call from position \a start on.
    \param call The read call.
    \param start Position in \c resolved of the first node of this batch.
*/
void LiveSource::readBatch(const std::shared_ptr<ReadCall> &call, int start)
{
    if (!m_busy || call->serial != m_jobSerial || m_state != State::Connected)
        return;
    if (jobCancelled()) {
        dropCancelledJob();
        return;
    }
    if (start >= call->resolved.size()) {
        finishRead(call);
        return;
    }
    QOpcUaClient *client = m_service ? m_service->client() : nullptr;
    if (!client)
        return; // The session is going; dropSession() answers the call.
    const qint64 limit = m_facts.value(QStringLiteral("operationLimits")).toObject()
                             .value(QStringLiteral("MaxNodesPerRead")).toInteger(0);
    const int batch = limit > 0 ? int(std::min<qint64>(limit, kReadBatch)) : kReadBatch;
    const int end = int(std::min<qsizetype>(call->resolved.size(), start + batch));
    QList<QOpcUaReadItem> items;
    for (int position = start; position < end; ++position)
        items.append(QOpcUaReadItem(call->nodeIds.at(call->resolved.at(position)), QOpcUa::NodeAttribute::Value));
    readItems(client, this, items, [this, call, start, end](bool ok, const QList<QOpcUaReadResult> &results) {
        for (int position = start; position < end; ++position) {
            const int index = call->resolved.at(position);
            if (ok) {
                call->results.insert(index, results.at(position - start));
            } else {
                call->errors[index] = QStringLiteral("read failed");
                call->details[index] = QStringLiteral("the server did not answer the Read request within %1 s")
                                           .arg(kReadTimeoutMs / 1000);
            }
        }
        readBatch(call, end);
    });
}

/*!
    \brief Returns the layout whose binary encoding is \a encodingId, or nullptr.
    \param encodingId Encoding NodeId of an ExtensionObject.
*/
const Twin::Layout *LiveSource::layoutForEncoding(const QString &encodingId) const
{
    for (const Twin::Layout &layout : layouts()) {
        if (layout.encodingId == encodingId)
            return &layout;
    }
    return nullptr;
}

/*!
    \brief Builds the answer of \a call, learning unknown structure layouts first.
    \param call The read call.
*/
void LiveSource::finishRead(const std::shared_ptr<ReadCall> &call)
{
    QJsonArray values;
    QHash<QString, QString> toLearn; // encoding -> an instance
    for (int index = 0; index < call->refs.size(); ++index) {
        const QString &ref = call->refs.at(index);
        if (!call->errors.at(index).isEmpty()) {
            QJsonObject entry{{QStringLiteral("ref"), ref},
                              {QStringLiteral("error"), call->errors.at(index)},
                              {QStringLiteral("detail"), call->details.at(index)}};
            if (!call->nodeIds.at(index).isEmpty())
                entry.insert(QStringLiteral("nodeId"), call->nodeIds.at(index));
            values.append(entry);
            continue;
        }
        const QString &nodeId = call->nodeIds.at(index);
        const QOpcUaReadResult result = call->results.value(index);
        const qsizetype cached = m_cache.indexOf(nodeId);
        QJsonObject entry{{QStringLiteral("ref"), ref},
                          {QStringLiteral("nodeId"), nodeId},
                          {QStringLiteral("nsu"), nsuForm(m_cache, nodeId)},
                          {QStringLiteral("status"), QOpcUa::statusToString(result.statusCode())},
                          {QStringLiteral("sourceTimestamp"), timestampJson(result.sourceTimestamp())},
                          {QStringLiteral("serverTimestamp"), timestampJson(result.serverTimestamp())}};
        if (cached >= 0)
            entry.insert(QStringLiteral("path"), pathOf(m_cache, cached));
        const QVariant value = result.value();
        if (!value.isValid()) {
            entry.insert(QStringLiteral("value"), QJsonValue::Null);
            values.append(entry);
            continue;
        }
        entry.insert(QStringLiteral("value"),
                     QJsonObject{{QStringLiteral("variantType"), SnapshotValueCodec::variantTypeName(value)},
                                 {QStringLiteral("data"), SnapshotValueCodec::encode(value)}});
        // An array of structures decodes element by element, like a single structure.
        const auto isStructure = [](const QVariant &element) {
            return element.metaType() == QMetaType::fromType<QOpcUaExtensionObject>();
        };
        const QVariantList elements = value.metaType() == QMetaType::fromType<QVariantList>()
                                          ? value.toList()
                                          : QVariantList();
        if (call->decode && !elements.isEmpty() && std::all_of(elements.cbegin(), elements.cend(), isStructure)) {
            QJsonArray decodedElements;
            QString failure;
            QString missing;
            bool verified = true;
            for (const QVariant &element : elements) {
                const auto object = element.value<QOpcUaExtensionObject>();
                const Twin::Layout *layout = layoutForEncoding(object.encodingTypeId());
                if (!layout || !layout->encodable) {
                    missing = object.encodingTypeId();
                    failure = layout && !layout->reason.isEmpty()
                                  ? layout->reason
                                  : QStringLiteral("no layout for encoding %1").arg(missing);
                    break;
                }
                bool decoded = false;
                decodedElements.append(
                    decodeStructure(m_cache, layouts(), layout->dataTypeId, object.encodedBody(), &decoded));
                verified = verified && layout->verified;
                if (!decoded) {
                    failure = QStringLiteral("element %1 does not match the derived layout")
                                  .arg(decodedElements.size() - 1);
                    break;
                }
            }
            if (!missing.isEmpty() && !call->learned) {
                if (!toLearn.contains(missing))
                    toLearn.insert(missing, nodeId);
            } else if (!failure.isEmpty()) {
                entry.insert(QStringLiteral("decodeError"), failure);
            } else {
                entry.insert(QStringLiteral("decoded"), decodedElements);
                entry.insert(QStringLiteral("layoutVerified"), verified);
            }
        } else if (call->decode && isStructure(value)) {
            const auto object = value.value<QOpcUaExtensionObject>();
            const Twin::Layout *layout = layoutForEncoding(object.encodingTypeId());
            if (layout && layout->encodable) {
                bool decoded = false;
                const QJsonObject fields =
                    decodeStructure(m_cache, layouts(), layout->dataTypeId, object.encodedBody(), &decoded);
                if (decoded) {
                    entry.insert(QStringLiteral("decoded"), fields);
                    entry.insert(QStringLiteral("layoutVerified"), layout->verified);
                } else {
                    entry.insert(QStringLiteral("decodeError"),
                                 QStringLiteral("the body does not match the derived layout"));
                }
            } else if (!call->learned) {
                if (!toLearn.contains(object.encodingTypeId()))
                    toLearn.insert(object.encodingTypeId(), nodeId);
            } else {
                entry.insert(QStringLiteral("decodeError"),
                             layout && !layout->reason.isEmpty()
                                 ? layout->reason
                                 : QStringLiteral("no layout for encoding %1").arg(object.encodingTypeId()));
                QJsonObject members;
                if (cached >= 0) {
                    for (const qsizetype child : m_cache.childrenOf(nodeId)) {
                        const Twin::TwinNode &member = m_cache.nodes.at(child);
                        if (member.nodeClass == kVariableClass && member.hasValue
                            && member.referenceTypeId != kHasProperty)
                            members.insert(member.browseName,
                                           QJsonObject{{QStringLiteral("variantType"), member.variantType},
                                                       {QStringLiteral("data"), valueToJson(member.value)}});
                    }
                }
                if (!members.isEmpty())
                    entry.insert(QStringLiteral("members"), members);
            }
        }
        values.append(entry);
    }
    if (!toLearn.isEmpty()) {
        call->learned = true;
        learnLayouts(call, toLearn.values());
        return;
    }
    call->done({{QStringLiteral("source"), name()}, {QStringLiteral("values"), values}}, {}, {});
}

/*!
    \brief Browses each of \a instances whole with values, then finishes \a call.
    \param call The read call.
    \param instances One structure variable per unknown encoding.
*/
void LiveSource::learnLayouts(const std::shared_ptr<ReadCall> &call, QStringList instances)
{
    if (instances.isEmpty()) {
        finishRead(call);
        return;
    }
    const QString instance = instances.takeFirst();
    traverse(instance, kFullDepth, kLevelNodes, {},
             [this, call, instances](const TraversalResult &) { learnLayouts(call, instances); }, true);
}

/*!
    \brief Browses the subtree of \a rootRef and writes it as a snapshot to \a filePath.
    \param rootRef Subtree; the root when empty.
    \param filePath Absolute path the tool resolved and allowed (resolveWritePath()).
    \param values Whether variable values are captured.
    \param maxNodes Most nodes captured.
    \param cancel Cancellation of the call; a cancelled export writes nothing.
    \param progress Receives the traversal's progress.
    \param reply Receives the path, size, node count and completeness.

    The file is the same v2 snapshot the snapshot command writes (Strict
    traversal), so snapshot_open, the twin and diffs read it. The traversal
    refreshes the session cache as well.
*/
void LiveSource::exportSubtree(const QString &rootRef, const QString &filePath, bool values,
                               int maxNodes, CancelToken cancel, Progress progress, Reply reply)
{
    if (!ensureConnected(reply))
        return;
    enqueue(std::move(cancel), std::move(reply), [this, rootRef, filePath, values, maxNodes, progress](Reply done) {
        locate(rootRef, progress, [this, filePath, values, maxNodes, progress, done](const QString &nodeId,
                                                                                    const QString &error,
                                                                                    const QString &detail) {
            if (!error.isEmpty()) {
                done({}, error, detail);
                return;
            }
            traverse(nodeId, kFullDepth, maxNodes, progress,
                     [this, nodeId, filePath, done](const TraversalResult &result) {
                         if (!result.ok) {
                             done({}, QStringLiteral("node not found"), result.error);
                             return;
                         }
                         if (result.complete)
                             m_coveredRoots.insert(nodeId);
                         QDir().mkpath(QFileInfo(filePath).absolutePath());
                         const AddressSpaceSnapshot::WriteResult written =
                             AddressSpaceSnapshot::write(filePath, result.input);
                         if (!written.ok) {
                             done({}, QStringLiteral("write failed"), written.errorString);
                             return;
                         }
                         qCInfo(lcAgent).noquote() << "exported" << nodeId << "to" << filePath << written.bytes
                                                   << "bytes";
                         done({{QStringLiteral("source"), name()},
                               {QStringLiteral("path"), QDir::toNativeSeparators(filePath)},
                               {QStringLiteral("bytes"), double(written.bytes)},
                               {QStringLiteral("nodeCount"), result.nodes},
                               {QStringLiteral("complete"), result.complete},
                               {QStringLiteral("reasons"), QJsonArray::fromStringList(result.reasons)},
                               {QStringLiteral("elapsedMs"), double(result.elapsedMs)}},
                              {}, {});
                     },
                     values, true);
        });
    });
}

} // namespace Agent
