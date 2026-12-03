#include "snapshotrunner.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QMetaEnum>
#include <QOpcUaUserTokenPolicy>

#include <algorithm>

#include "core/addressspacesnapshot.h"
#include "core/opcuaservice.h"
#include "core/snapshotcompleteness.h"

/*!
    \class SnapshotRunner
    \inmodule OpcUaManager
    \brief Runs one headless operation against an OPC UA server.

    The runner owns one OpcUaService in its own thread, the same service the
    GUI uses, so endpoint discovery, the client PKI, the address-space browse
    (CloneBrowser) and the snapshot writer (AddressSpaceSnapshot) behave as in
    the application. It never calls a writing service operation.

    An operation runs in phases: endpoint discovery, endpoint selection and
    connection (both limited by RunnerConnection::connectTimeoutMs), the
    browse, and writing the file. The endpoint is chosen by the requested
    security mode and policy only; if the server offers none, the operation
    fails and names the offered endpoints instead of connecting elsewhere.
    The session is closed before finished() is emitted.

    A snapshot is Complete when assessCompleteness() finds no gap in the
    traversal, the same rule the file and the GUI use; otherwise the written
    file is reported as Incomplete with the reasons of its \c completion
    member. Bad answers of the server are findings, not gaps. A cancelled
    browse writes nothing.
*/

namespace {

/*!
 * \internal
 * \brief Request id of the single browse of a runner.
 */
constexpr quint64 kBrowseRequestId = 1;

/*!
 * \internal
 * \brief Time allowed for the session to close after the operation, in milliseconds.
 */
constexpr int kDisconnectTimeoutMs = 5000;

/*!
 * \internal
 * \brief Returns the enum key of \a value of enum type \a T.
 */
template <typename T>
QString enumKey(T value)
{
    return QString::fromLatin1(QMetaEnum::fromType<T>().valueToKey(int(value)));
}

} // namespace

/*!
    \relates SnapshotRunner
    \brief Returns the description of \a endpoint.
*/
EndpointInfo describeEndpoint(const QOpcUaEndpointDescription &endpoint)
{
    EndpointInfo info;
    info.endpointUrl = endpoint.endpointUrl();
    info.securityMode = enumKey(endpoint.securityMode());
    info.securityPolicy = endpoint.securityPolicy();
    info.securityLevel = endpoint.securityLevel();
    for (const QOpcUaUserTokenPolicy &token : endpoint.userIdentityTokens())
        info.userTokenTypes.append(enumKey(token.tokenType()));
    return info;
}

/*!
    \relates SnapshotRunner
    \brief Returns \a endpoint as a JSON object.
*/
QJsonObject endpointJson(const EndpointInfo &endpoint)
{
    return {{QStringLiteral("endpointUrl"), endpoint.endpointUrl},
            {QStringLiteral("securityMode"), endpoint.securityMode},
            {QStringLiteral("securityPolicy"), endpoint.securityPolicy},
            {QStringLiteral("userTokenTypes"), QJsonArray::fromStringList(endpoint.userTokenTypes)},
            {QStringLiteral("securityLevel"), endpoint.securityLevel}};
}

/*!
    \relates SnapshotRunner
    \brief Returns the index of the endpoint matching the security of \a connection.
    \param endpoints Endpoints the server offered.
    \param connection Requested security mode and policy (suffix of the URI; empty accepts any).
    \param offered Receives the offered endpoints as "url mode/policy; ..." when none matches.
    \return The index into \a endpoints, or -1.

    The endpoint is chosen by security only, never by falling back to another
    mode, so a headless client connects exactly as requested or not at all.
*/
int selectEndpoint(const QList<QOpcUaEndpointDescription> &endpoints,
                   const RunnerConnection &connection, QString *offered)
{
    QStringList list;
    for (qsizetype i = 0; i < endpoints.size(); ++i) {
        const EndpointInfo info = describeEndpoint(endpoints.at(i));
        list.append(QStringLiteral("%1 %2/%3")
                        .arg(info.endpointUrl, info.securityMode,
                             info.securityPolicy.section(QLatin1Char('#'), -1)));
        const bool modeMatches =
            info.securityMode.compare(connection.securityMode, Qt::CaseInsensitive) == 0;
        const bool policyMatches =
            connection.securityPolicy.isEmpty()
            || info.securityPolicy.endsWith(connection.securityPolicy, Qt::CaseInsensitive);
        if (modeMatches && policyMatches)
            return int(i);
    }
    *offered = list.join(QStringLiteral("; "));
    return -1;
}

/*!
    \relates SnapshotRunner
    \brief Returns the requested security of \a connection as "mode" or "mode/policy".
    \param connection Requested security.
*/
QString wantedSecurity(const RunnerConnection &connection)
{
    return connection.securityPolicy.isEmpty()
               ? connection.securityMode
               : connection.securityMode + QLatin1Char('/') + connection.securityPolicy;
}

/*!
    \brief Creates an idle runner with parent \a parent.
*/
SnapshotRunner::SnapshotRunner(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<RunnerResult>();
    m_connectTimer.setSingleShot(true);
    connect(&m_connectTimer, &QTimer::timeout, this, [this] {
        finish(RunnerResult::Outcome::Error,
               QStringLiteral("no connection to %1 within %2 s")
                   .arg(m_connection.endpointUrl)
                   .arg(m_connection.connectTimeoutMs / 1000.0));
    });
    m_disconnectTimer.setSingleShot(true);
    connect(&m_disconnectTimer, &QTimer::timeout, this, &SnapshotRunner::emitFinished);
}

/*!
    \brief Releases the OPC UA service; an open session is closed by its destructor.
*/
SnapshotRunner::~SnapshotRunner() = default;

/*!
    \brief Lists the endpoints of the server at \a connection.
    \param connection Server URL and authentication; the security fields are not used.
*/
void SnapshotRunner::listEndpoints(const RunnerConnection &connection)
{
    m_listOnly = true;
    start(connection);
}

/*!
    \brief Takes the snapshot described by \a request and writes it to \a outputPath.
    \param connection Server URL, required security and authentication.
    \param request Scope and traversal options, see makeSnapshotRequest().
    \param outputPath File the snapshot is written to; an existing file is replaced.
*/
void SnapshotRunner::takeSnapshot(const RunnerConnection &connection,
                                  const SnapshotRequest &request, const QString &outputPath)
{
    m_listOnly = false;
    m_request = request;
    m_outputPath = outputPath;
    start(connection);
}

/*!
    \brief Cancels the running operation.

    During discovery or connection the operation ends at once; during the
    browse it ends when the browse reports Cancelled. Either way no file is
    written.
*/
void SnapshotRunner::cancel()
{
    switch (m_phase) {
    case Phase::Endpoints:
    case Phase::Connecting:
        finish(RunnerResult::Outcome::Cancelled, QStringLiteral("cancelled"));
        break;
    case Phase::Browsing:
        m_service->cancelClone();
        break;
    case Phase::Idle:
    case Phase::Finishing:
        break;
    }
}

/*!
 * \internal
 * \brief Creates the service for \a connection and requests the endpoints.
 */
void SnapshotRunner::start(const RunnerConnection &connection)
{
    if (m_phase != Phase::Idle || m_done || m_service) {
        qWarning("SnapshotRunner runs one operation only.");
        return;
    }
    m_connection = connection;
    m_service = new OpcUaService(QString(), this);
    connect(m_service, &OpcUaService::endpointDescriptionsChanged, this,
            &SnapshotRunner::handleEndpoints);
    connect(m_service, &OpcUaService::lastErrorChanged, this, &SnapshotRunner::handleError);
    connect(m_service, &OpcUaService::connectedChanged, this, &SnapshotRunner::handleConnected);
    connect(m_service, &OpcUaService::cloneSnapshotReady, this, &SnapshotRunner::handleSnapshot);
    connect(m_service, &OpcUaService::cloneProgress, this,
            [this](quint64 requestId, const CloneProgress &browseProgress) {
                if (requestId == kBrowseRequestId && m_phase == Phase::Browsing)
                    emit progress(browseProgress);
            });

    m_service->initialize();
    m_service->setEndpointUrlRewriteEnabled(connection.rewriteEndpointUrl);
    if (connection.userName.isEmpty())
        m_service->setAnonymousAuthentication();
    else
        m_service->setUsernameAuthentication(connection.userName, connection.password);

    m_phase = Phase::Endpoints;
    m_connectTimer.start(std::max(1, connection.connectTimeoutMs));
    m_service->requestEndpoints(connection.endpointUrl);
}

/*!
 * \internal
 * \brief Reports \a endpoints, or connects to the one matching the requested security.
 *
 * Empty lists are the service clearing its previous list and are ignored.
 */
void SnapshotRunner::handleEndpoints(const QList<QOpcUaEndpointDescription> &endpoints)
{
    if (m_phase != Phase::Endpoints || endpoints.isEmpty())
        return;

    if (m_listOnly) {
        QJsonArray list;
        for (const QOpcUaEndpointDescription &endpoint : endpoints)
            list.append(endpointJson(describeEndpoint(endpoint)));
        finish(RunnerResult::Outcome::Complete, QString(),
               {{QStringLiteral("endpoints"), list}});
        return;
    }

    QString offered;
    const int index = selectEndpoint(endpoints, m_connection, &offered);
    if (index >= 0) {
        m_phase = Phase::Connecting;
        m_service->connectToEndpoint(index);
        return;
    }
    finish(RunnerResult::Outcome::Error,
           QStringLiteral("no endpoint with security %1; offered: %2")
               .arg(wantedSecurity(m_connection), offered));
}

/*!
 * \internal
 * \brief Ends discovery or connection with the service error \a error.
 *
 * Errors during the browse are reported by the browse itself.
 */
void SnapshotRunner::handleError(const QString &error)
{
    if (error.isEmpty())
        return;
    if (m_phase == Phase::Endpoints || m_phase == Phase::Connecting)
        finish(RunnerResult::Outcome::Error, error);
}

/*!
 * \internal
 * \brief Starts the browse once connected; finishes once disconnected at the end.
 */
void SnapshotRunner::handleConnected(bool connected)
{
    m_connected = connected;
    if (connected && m_phase == Phase::Connecting) {
        m_connectTimer.stop();
        m_phase = Phase::Browsing;
        m_created = QDateTime::currentDateTimeUtc();
        m_service->browseForClone(m_request.scope.rootNodeId, kBrowseRequestId, m_request.options);
        emit browseStarted();
        return;
    }
    if (!connected && m_phase == Phase::Finishing)
        emitFinished();
}

/*!
 * \internal
 * \brief Writes the snapshot of a finished browse and reports its outcome.
 */
void SnapshotRunner::handleSnapshot(quint64 requestId, const QList<CloneNode> &nodes,
                                    const QStringList &namespaceUris,
                                    const CloneCompletion &completion)
{
    if (m_phase != Phase::Browsing || requestId != kBrowseRequestId)
        return;
    if (completion.state == CloneCompletion::State::Cancelled) {
        finish(RunnerResult::Outcome::Cancelled, QStringLiteral("cancelled"));
        return;
    }
    if (completion.state == CloneCompletion::State::Failed && nodes.isEmpty()) {
        finish(RunnerResult::Outcome::Error,
               QStringLiteral("the snapshot could not be taken: the server could not be browsed"));
        return;
    }

    SnapshotInput input;
    input.application = QStringLiteral("opcuamanager-cli");
    input.applicationVersion = QCoreApplication::applicationVersion();
    input.created = m_created;
    input.scope = m_request.scope;
    input.nodes = nodes;
    input.namespaceUris = namespaceUris;
    input.completion = completion;
    const AddressSpaceSnapshot::WriteResult written = AddressSpaceSnapshot::write(m_outputPath, input);
    if (!written.ok) {
        finish(RunnerResult::Outcome::Error,
               QStringLiteral("the snapshot could not be written: %1").arg(written.errorString));
        return;
    }

    QJsonObject details = AddressSpaceSnapshot::completionJson(input);
    details.insert(QStringLiteral("output"), m_outputPath);
    details.insert(QStringLiteral("bytes"), double(written.bytes));
    // The single completeness rule decides; findings of the server do not.
    const bool complete = assessCompleteness(completion, nodes).complete;
    finish(complete ? RunnerResult::Outcome::Complete : RunnerResult::Outcome::Incomplete,
           QString(), details);
}

/*!
 * \internal
 * \brief Stores the result \a outcome with \a error and \a details and closes the session.
 *
 * finished() follows once the session is closed, after at most
 * kDisconnectTimeoutMs, and always asynchronously.
 */
void SnapshotRunner::finish(RunnerResult::Outcome outcome, const QString &error,
                            const QJsonObject &details)
{
    if (m_phase == Phase::Finishing || m_done)
        return;
    m_connectTimer.stop();
    m_phase = Phase::Finishing;
    m_result.outcome = outcome;
    m_result.error = error;
    m_result.details = details;
    if (m_connected) {
        m_disconnectTimer.start(kDisconnectTimeoutMs);
        m_service->disconnectFromServer();
    } else {
        QTimer::singleShot(0, this, &SnapshotRunner::emitFinished);
    }
}

/*!
 * \internal
 * \brief Emits finished() once.
 */
void SnapshotRunner::emitFinished()
{
    if (m_done)
        return;
    m_done = true;
    m_disconnectTimer.stop();
    m_phase = Phase::Idle;
    emit finished(m_result);
}
