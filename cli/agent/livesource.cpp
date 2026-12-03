#include "livesource.h"

#include "core/opcuaservice.h"

#include <QJsonArray>
#include <QLoggingCategory>
#include <QOpcUaClient>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QPointer>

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
            {QStringLiteral("state"), QString::fromLatin1(states[int(m_state)])},
            {QStringLiteral("root"), rootNodeId()},
            {QStringLiteral("cachedNodes"), int(m_cache.nodes.size())}};
}

/*!
    \brief Returns the profile's root, or the Objects folder.
*/
QString LiveSource::rootNodeId() const
{
    return m_profile.root.isEmpty() ? kObjectsFolder : m_profile.root;
}

/*!
    \brief Returns \a reply wrapped so a session loss can answer it.
    \param reply The caller's reply.

    The wrapper answers once: either with the server's result or, when the
    session goes first, with the loss.
*/
Reply LiveSource::guard(Reply reply)
{
    auto answered = std::make_shared<bool>(false);
    const quint64 key = ++m_nextPending;
    m_pending.insert(key, {answered, reply});
    const QPointer<LiveSource> self(this);
    return [self, key, answered, reply](const QJsonObject &result, const QString &error,
                                        const QString &detail) {
        if (*answered)
            return;
        *answered = true;
        if (self)
            self->m_pending.remove(key);
        reply(result, error, detail);
    };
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
    if (m_service) {
        m_service->disconnect(this);
        m_service->deleteLater();
        m_service = nullptr;
    }
    m_connectReply = {};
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
    readItems(client, this, items, [this](bool ok, const QList<QOpcUaReadResult> &results) {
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
    \brief Not available yet.
    \param ref Unused.
    \param depth Unused.
    \param limit Unused.
    \param cancel Unused.
    \param reply Receives the refusal.
*/
void LiveSource::browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply)
{
    Q_UNUSED(ref);
    Q_UNUSED(depth);
    Q_UNUSED(limit);
    Q_UNUSED(cancel);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live browse arrives in Task 10"));
}

/*!
    \brief Not available yet.
    \param filter Unused.
    \param rootRef Unused.
    \param budget Unused.
    \param cancel Unused.
    \param progress Unused.
    \param reply Receives the refusal.
*/
void LiveSource::find(const FindFilter &filter, const QString &rootRef, int budget, CancelToken cancel,
                      Progress progress, Reply reply)
{
    Q_UNUSED(filter);
    Q_UNUSED(rootRef);
    Q_UNUSED(budget);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live find arrives in Task 10"));
}

/*!
    \brief Not available yet.
    \param rootRef Unused.
    \param maxNodes Unused.
    \param cancel Unused.
    \param progress Unused.
    \param reply Receives the refusal.
*/
void LiveSource::index(const QString &rootRef, int maxNodes, CancelToken cancel, Progress progress,
                       Reply reply)
{
    Q_UNUSED(rootRef);
    Q_UNUSED(maxNodes);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live index arrives in Task 10"));
}

/*!
    \brief Not available yet.
    \param ref Unused.
    \param cancel Unused.
    \param reply Receives the refusal.
*/
void LiveSource::describeNode(const QString &ref, CancelToken cancel, Reply reply)
{
    Q_UNUSED(ref);
    Q_UNUSED(cancel);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live describe arrives in Task 11"));
}

/*!
    \brief Not available yet.
    \param ref Unused.
    \param cancel Unused.
    \param reply Receives the refusal.
*/
void LiveSource::describeType(const QString &ref, CancelToken cancel, Reply reply)
{
    Q_UNUSED(ref);
    Q_UNUSED(cancel);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live describe arrives in Task 11"));
}

/*!
    \brief Not available yet.
    \param refs Unused.
    \param decode Unused.
    \param cancel Unused.
    \param reply Receives the refusal.
*/
void LiveSource::read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply)
{
    Q_UNUSED(refs);
    Q_UNUSED(decode);
    Q_UNUSED(cancel);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live read arrives in Task 11"));
}

/*!
    \brief Not available yet.
    \param rootRef Unused.
    \param filePath Unused.
    \param values Unused.
    \param maxNodes Unused.
    \param cancel Unused.
    \param progress Unused.
    \param reply Receives the refusal.
*/
void LiveSource::exportSubtree(const QString &rootRef, const QString &filePath, bool values,
                               int maxNodes, CancelToken cancel, Progress progress, Reply reply)
{
    Q_UNUSED(rootRef);
    Q_UNUSED(filePath);
    Q_UNUSED(values);
    Q_UNUSED(maxNodes);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    if (ensureConnected(reply))
        reply({}, QStringLiteral("not available"), QStringLiteral("live export arrives in Task 12"));
}

} // namespace Agent
