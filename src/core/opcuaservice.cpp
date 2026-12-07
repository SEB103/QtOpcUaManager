#include "opcuaservice.h"

#include "apppaths.h"
#include "clonebrowser.h"
#include "opcuaendpointaddress.h"
#include "opcuavaluetext.h"
#include "structurednodereader.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QLoggingCategory>
#include <QMetaEnum>
#include <QMetaObject>
#include <QOpcUaEnumDefinition>
#include <QOpcUaEnumField>
#include <QOpcUaExtensionObject>
#include <QOpcUaGenericStructValue>
#include <QOpcUaLocalizedText>
#include <QOpcUaMonitoringParameters>
#include <QOpcUaNode>
#include <QOpcUaQualifiedName>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QOpcUaStructureDefinition>
#include <QOpcUaStructureField>
#include <QPointer>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <algorithm>
#include <functional>
#include <memory>

using namespace Qt::Literals::StringLiterals;

/*!
 * \internal
 * \brief Logging category for structured-value decoding diagnostics.
 *
 * Disabled by default. Enable with QT_LOGGING_RULES="opcua.struct.debug=true"
 * to trace generic-struct-handler initialization and ExtensionObject decoding.
 */
Q_LOGGING_CATEGORY(lcOpcUaStruct, "opcua.struct")

/*!
 * \internal
 * \brief Returns the OPC UA provider shared by the services of the calling thread.
 *
 * QOpcUaProvider deletes the backend plugins it loaded in its destructor, but a
 * plugin is one process-wide instance shared by every provider. Services that
 * each deleted their own provider deleted the plugin twice as soon as two of
 * them had existed at once (closing the second of two concurrent sessions
 * crashed). The provider is therefore never deleted. It is not shared across
 * threads because QOpcUaProvider::createClient() updates its plugin table
 * without locking.
 */
static QOpcUaProvider *threadProvider()
{
    thread_local QOpcUaProvider *provider = nullptr;
    if (!provider)
        provider = new QOpcUaProvider;
    return provider;
}

/*!
 * \internal
 * \brief Returns whether \a node or any descendant failed to decode.
 *
 * A decode error marks an ExtensionObject the generic struct handler could not
 * decode; it signals that the browse-based structured reader should be used.
 */
static bool treeHasDecodeError(const OpcUaValueTreeNode &node)
{
    if (node.decodeError)
        return true;
    for (const OpcUaValueTreeNode &child : node.children) {
        if (treeHasDecodeError(child))
            return true;
    }
    return false;
}

/*!
 * \internal
 * \brief Copies missing files and child directories from \a from to \a to.
 */
static bool copyDirRecursively(const QString &from, const QString &to)
{
    const QDir srcDir(from);
    const QDir dstDir(to);

    if (!srcDir.exists())
        return false;
    if (!QDir().mkpath(to))
        return false;

    const QFileInfoList infos = srcDir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &info : infos) {
        const QString srcItemPath = info.absoluteFilePath();
        const QString dstItemPath = dstDir.absoluteFilePath(info.fileName());
        if (info.isDir()) {
            if (!copyDirRecursively(srcItemPath, dstItemPath))
                return false;
        } else if (info.isFile()) {
            if (QFile::exists(dstItemPath))
                continue;
            if (!QFile::copy(srcItemPath, dstItemPath))
                return false;
        }
    }
    return true;
}

/*!
 * \internal
 * \brief Returns a human-readable type name for the OPC UA value \a value.
 *
 * Qt OPC UA maps server values to native QVariant types, so the QVariant type is
 * a good proxy for the displayed data type. Empty variants yield an empty string.
 */
static QString opcUaValueTypeName(const QVariant &value)
{
    if (!value.isValid())
        return {};

    switch (value.typeId()) {
    case QMetaType::QString: return QStringLiteral("String");
    case QMetaType::Bool: return QStringLiteral("Boolean");
    case QMetaType::Double: return QStringLiteral("Double");
    case QMetaType::Float: return QStringLiteral("Float");
    case QMetaType::Int: return QStringLiteral("Int32");
    case QMetaType::UInt: return QStringLiteral("UInt32");
    case QMetaType::LongLong: return QStringLiteral("Int64");
    case QMetaType::ULongLong: return QStringLiteral("UInt64");
    case QMetaType::Short: return QStringLiteral("Int16");
    case QMetaType::UShort: return QStringLiteral("UInt16");
    case QMetaType::SChar: return QStringLiteral("SByte");
    case QMetaType::UChar: return QStringLiteral("Byte");
    case QMetaType::QDateTime: return QStringLiteral("DateTime");
    default: return QString::fromLatin1(value.typeName());
    }
}

/*!
 * \internal
 * \brief Formats the OPC UA value \a value as display text.
 *
 * Scalar values use QVariant string conversion. Array values are joined with
 * commas so the table can show a compact representation on a single line.
 */
static QString formatOpcUaValue(const QVariant &value)
{
    if (!value.isValid())
        return {};

    const QStringList parts = opcUaArrayElementTexts(value);
    if (!parts.isEmpty())
        return parts.join(QStringLiteral(", "));

    return value.toString();
}

/*!
 * \internal
 * \brief Formats \a dateTime as ISO text, or an empty string when invalid.
 */
static QString formatTimestamp(const QDateTime &dateTime)
{
    return dateTime.isValid() ? dateTime.toString(Qt::ISODateWithMs) : QString();
}

/*!
 * \internal
 * \brief Returns an error suffix suggesting the IP address when \a url uses a host name.
 * \param url The URL of the failed request.
 *
 * An unresolvable host name surfaces from the backend only as a generic
 * connection failure such as \c BadConnectionClosed. Returns an empty string
 * for IP address literals and \c localhost.
 */
static QString hostNameResolutionHint(const QUrl &url)
{
    if (!OpcUaEndpointAddress::isHostName(url.host()))
        return {};
    return QStringLiteral(". The host name '%1' may not be resolvable from this PC;"
                          " enter the server IP address instead.")
        .arg(url.host());
}

/*!
 * \internal
 * \brief Converts \a s into a safe token for stable OPC UA URN components.
 */
static QString sanitizeUrnToken(QString s)
{
    s = s.trimmed();
    if (s.isEmpty())
        return QStringLiteral("unknown");

    for (QChar &ch : s) {
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_') || ch == QLatin1Char('.');
        if (!ok)
            ch = QLatin1Char('-');
    }

    while (s.contains(QStringLiteral("--")))
        s.replace(QStringLiteral("--"), QStringLiteral("-"));

    return s;
}

/*!
 * \internal
 * \brief Loads or creates the stable application URI used by non-certificate authentication.
 * The generated URI is persisted in QSettings so servers can recognize
 * the same client application identity across restarts.
 */
static QString loadOrCreateStableApplicationUri()
{
    QSettings settings;
    const QString key = QStringLiteral("opcua/clientApplicationUri");

    const QString savedUri = settings.value(key).toString().trimmed();
    if (!savedUri.isEmpty())
        return savedUri;

    QString orgDomain = QCoreApplication::organizationDomain().trimmed();
    if (orgDomain.isEmpty())
        orgDomain = QStringLiteral("local");
    orgDomain = sanitizeUrnToken(orgDomain);

    QString appName = QCoreApplication::applicationName().trimmed();
    if (appName.isEmpty())
        appName = QStringLiteral("OpcUaBrowser");
    const QString appNameUrn = sanitizeUrnToken(appName);

    const QString host = sanitizeUrnToken(QHostInfo::localHostName());
    const QString installId = QUuid::createUuid().toString(QUuid::WithoutBraces);

#ifdef Q_OS_WIN
    const QString osTag = QStringLiteral("win");
#else
    const QString osTag = QStringLiteral("linux");
#endif

    const QString uri = QStringLiteral("urn:%1:%2:%3-%4-%5").arg(orgDomain, appNameUrn, osTag, host, installId);
    settings.setValue(key, uri);
    settings.sync();
    return uri;
}

/*!
 * \brief Creates the OPC UA service.
 * The object is expected to be moved to the OPC UA worker thread
 * before initialization. All Qt OPC UA operations remain asynchronous and
 * report results through signals.
 */
OpcUaService::OpcUaService(const QString &initialUrl, QObject *parent)
    : QObject(parent)
    , m_initialUrl(initialUrl)
{
}

/*!
 * \brief Returns the client of the open session, or nullptr when not connected.
 *
 * Headless readers (the agent's live sources) use it for their own Read
 * requests. They must run on the service's thread, like every other user of
 * the client, and must not keep the pointer across a disconnect.
 */
QOpcUaClient *OpcUaService::client() const
{
    return m_clientConnected ? m_client : nullptr;
}

/*!
 * \brief Releases OPC UA runtime objects owned by the service.
 * Timers, QOpcUaClient, and protocol helper objects are created and destroyed
 * in the same thread as the service. The QOpcUaProvider is shared by the
 * thread's services and is never deleted (see threadProvider()).
 */
OpcUaService::~OpcUaService()
{
    m_genericStructHandler.reset();

    if (m_findServersTimeoutTimer) {
        m_findServersTimeoutTimer->stop();
        delete m_findServersTimeoutTimer;
        m_findServersTimeoutTimer = nullptr;
    }

    if (m_endpointsTimeoutTimer) {
        m_endpointsTimeoutTimer->stop();
        delete m_endpointsTimeoutTimer;
        m_endpointsTimeoutTimer = nullptr;
    }

    if (m_client) {
        m_genericStructHandler.reset();
        m_client->disconnectFromEndpoint();
        delete m_client;
        m_client = nullptr;
    }

    m_provider = nullptr;
}

bool OpcUaService::isInObjectThread() const
{
    return thread() == QThread::currentThread();
}

/*!
 * \brief Initializes backend discovery, PKI paths, timers, and authentication.
 * This method is idempotent. It selects the first available Qt OPC UA
 * backend but delays QOpcUaClient creation until an operation needs it.
 */
void OpcUaService::initialize()
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this, &OpcUaService::initialize, Qt::BlockingQueuedConnection);
        return;
    }

    if (m_initialized) {
        qInfo() << "OpcUaService initialization skipped because it already completed.";
        return;
    }

    qInfo() << "OpcUaService initialization started in OpcUaThread.";

    m_provider = threadProvider();
    m_availableBackends = m_provider->availableBackends();
    qInfo() << "Available OPC UA backends:" << m_availableBackends;
    emit availableBackendsChanged(m_availableBackends);

    m_backendProperties.clear();

    setupPkiConfiguration();

    m_findServersTimeoutTimer = new QTimer;
    m_findServersTimeoutTimer->setSingleShot(true);
    m_findServersTimeoutTimer->setTimerType(Qt::PreciseTimer);
    connect(m_findServersTimeoutTimer, &QTimer::timeout, m_findServersTimeoutTimer, [this]() {
        handleFindServersTimeout();
    });

    m_endpointsTimeoutTimer = new QTimer;
    m_endpointsTimeoutTimer->setSingleShot(true);
    m_endpointsTimeoutTimer->setTimerType(Qt::PreciseTimer);

    connect(m_endpointsTimeoutTimer,
            &QTimer::timeout,
            this,
            &OpcUaService::handleEndpointsTimeout);

    m_initialized = true;
    emit operationStateChanged(int(m_operationState));
    emit clientStateChanged(int(QOpcUaClient::ClientState::Disconnected));
    emit endpointUrlRewriteEnabledChanged(m_endpointUrlRewriteEnabled);

    setAnonymousAuthentication();

    if (!m_availableBackends.isEmpty()) {
        m_backend = m_availableBackends.first();
        emit backendChanged(m_backend);
        qInfo() << "Default OPC UA backend selected without creating a client:" << m_backend;
    } else {
        qWarning() << "No OPC UA backends are available. Check QtOpcUa plugin deployment.";
        setLastError(QStringLiteral("No OPC UA backends available. Check QtOpcUa plugins installation."));
    }

    qInfo() << "OpcUaService initialization finished.";
}

/*!
 * \brief Selects a Qt OPC UA backend.
 * \param backend The backend plugin name to select.
 * Changing the backend tears down the current client and clears
 * pending discovery/endpoint requests before a new client is created.
 */
void OpcUaService::setBackend(const QString &backend)
{
    initialize();

    const QString selectedBackend = backend.trimmed();
    if (selectedBackend.isEmpty() || selectedBackend == m_backend)
        return;

    m_findServersRequestPending = false;
    m_endpointsRequestPending = false;
    if (m_findServersTimeoutTimer)
        m_findServersTimeoutTimer->stop();
    if (m_endpointsTimeoutTimer)
        m_endpointsTimeoutTimer->stop();
    setOperationState(OperationState::Idle);

    if (m_client) {
        m_genericStructHandler.reset();
        m_client->disconnectFromEndpoint();
        delete m_client;
        m_client = nullptr;
        m_identityApplied = false;
        if (m_clientConnected) {
            m_clientConnected = false;
            emit connectedChanged(m_clientConnected);
        }
        emit clientStateChanged(int(QOpcUaClient::ClientState::Disconnected));
    }

    invalidateEndpointCache();
    m_endpointList.clear();
    m_endpointsDisplay.clear();
    emit endpointsChanged(m_endpointsDisplay);
    emit endpointDescriptionsChanged(m_endpointList);

    m_backend = selectedBackend;
    emit backendChanged(m_backend);
    createClient();
}

/*!
 * \brief Configures anonymous authentication for future endpoint requests.
 */
void OpcUaService::setAnonymousAuthentication()
{
    initialize();
    QOpcUaAuthenticationInformation info;
    m_authInfo = info;
    m_identityApplied = false;
    invalidateEndpointCache();
    setLastError(QString());
    emit authModeChanged(int(m_authInfo.authenticationType()));
    if (m_client)
        queueClientSecurityConfiguration();
}

/*!
 * \brief Configures username/password authentication.
 * \param userName The user name sent to username/password endpoints.
 * \param password The password sent with \a userName.
 */
void OpcUaService::setUsernameAuthentication(const QString &userName, const QString &password)
{
    initialize();

    if (userName.trimmed().isEmpty()) {
        setLastError(QStringLiteral("Username authentication requires a user name."));
        return;
    }

    QOpcUaAuthenticationInformation info;
    info.setUsernameAuthentication(userName, password);
    m_authInfo = info;
    m_identityApplied = false;
    invalidateEndpointCache();
    setLastError(QString());
    emit authModeChanged(int(m_authInfo.authenticationType()));
    if (m_client)
        queueClientSecurityConfiguration();
}

/*!
 * \brief Configures certificate authentication.
 */
void OpcUaService::setCertificateAuthentication()
{
    initialize();

    // Select the requested mode before validation. A subsequently queued
    // endpoint or connect request will therefore fail closed instead of
    // silently continuing with the previously selected authentication mode.
    QOpcUaAuthenticationInformation info;
    info.setCertificateAuthentication();
    m_authInfo = info;
    m_identityApplied = false;
    invalidateEndpointCache();
    emit authModeChanged(int(m_authInfo.authenticationType()));

    QString validationError;
    if (!validateCertificateConfiguration(&validationError)) {
        setLastError(validationError);
        return;
    }

    setLastError(QString());
    if (m_client)
        queueClientSecurityConfiguration();
}

/*!
 * \brief Stores the password used when the configured private key is encrypted.
 * \param password The private-key password to use for certificate authentication.
 */
void OpcUaService::setCertificatePrivateKeyPassword(const QString &password)
{
    m_certificatePrivateKeyPassword = password;
}

/*!
 * \brief Enables the optional endpoint host and port rewrite workaround.
 * \param enabled Whether endpoint URL rewriting should be enabled.
 */
void OpcUaService::setEndpointUrlRewriteEnabled(bool enabled)
{
    if (m_endpointUrlRewriteEnabled == enabled)
        return;

    m_endpointUrlRewriteEnabled = enabled;
    invalidateEndpointCache();
    emit endpointUrlRewriteEnabledChanged(m_endpointUrlRewriteEnabled);
}

/*!
 * \brief Starts asynchronous OPC UA server discovery for \a hostOrUrl.
 * The service keeps a timeout around FindServers because some
 * backends or server configurations dispatch the request without later
 * emitting findServersFinished. Endpoint lookup remains disabled until an
 * actual FindServers result is received and published.
 */
void OpcUaService::discoverServers(const QString &hostOrUrl)
{
    initialize();
    m_findServersRequestPending = false;
    if (m_findServersTimeoutTimer)
        m_findServersTimeoutTimer->stop();
    setOperationState(OperationState::DiscoveringServers);
    m_servers.clear();
    emit serversChanged(m_servers);
    m_endpointList.clear();
    m_endpointsDisplay.clear();
    emit endpointsChanged(m_endpointsDisplay);
    emit endpointDescriptionsChanged(m_endpointList);
    m_serverCandidateUrls.clear();
    setLastError(QString());

    const QString input = hostOrUrl.trimmed().isEmpty() ? m_initialUrl : hostOrUrl;
    const QUrl url = normalizeDiscoveryUrl(input);
    qInfo() << "OpcUaService discoverServers started."
            << "input:" << input
            << "normalized URL:" << url;
    if (!url.isValid()) {
        qWarning() << "OpcUaService discoverServers rejected invalid URL:" << input;
        setLastError(QStringLiteral("Invalid discovery URL: %1").arg(input));
        setOperationState(OperationState::Idle);
        return;
    }

    createClient();
    if (!m_client) {
        setOperationState(OperationState::Idle);
        return;
    }

    m_lastFindServersRequestUrl = url;
    m_serverDescriptions.clear();

    m_findServersRequestPending = true;
    if (m_findServersTimeoutTimer)
        m_findServersTimeoutTimer->start(m_findServersRequestTimeoutMs);

    const QPointer<QOpcUaClient> client(m_client);
    const QPointer<OpcUaService> service(this);
    const bool queued = QMetaObject::invokeMethod(m_client,
                                                  [client, service, url]() {
                                                      if (!client || !service)
                                                          return;

                                                      qInfo() << "OpcUaService findServers dispatch executing."
                                                              << "current thread:" << QThread::currentThread()
                                                              << "client thread:" << client->thread();
                                                      const bool dispatched = client->findServers(url);
                                                      QMetaObject::invokeMethod(service,
                                                                                [service, dispatched, url]() {
                                                                                    if (service)
                                                                                        service->handleFindServersDispatchResult(dispatched, url);
                                                                                },
                                                                                Qt::QueuedConnection);
                                                  },
                                                  Qt::QueuedConnection);
    qInfo() << "OpcUaService findServers dispatch queued:" << queued
            << "url:" << url
            << "client thread:" << m_client->thread()
            << "service thread:" << thread();
    if (!queued) {
        m_findServersRequestPending = false;
        if (m_findServersTimeoutTimer)
            m_findServersTimeoutTimer->stop();
        setLastError(QStringLiteral("findServers() failed to queue for %1").arg(url.toString()));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Starts asynchronous GetEndpoints for \a serverUrl.
 * Endpoint results are cached by discovery URL and authentication
 * mode so repeated requests can update the UI without another network round
 * trip when the same endpoint is still valid.
 */
void OpcUaService::requestEndpoints(const QString &serverUrl)
{
    initialize();
    m_endpointsRequestPending = false;
    if (m_endpointsTimeoutTimer)
        m_endpointsTimeoutTimer->stop();
    setOperationState(OperationState::RequestingEndpoints);
    m_endpointList.clear();
    if (!m_endpointsDisplay.isEmpty()) {
        m_endpointsDisplay.clear();
        emit endpointsChanged(m_endpointsDisplay);
        emit endpointDescriptionsChanged(m_endpointList);
    }
    setLastError(QString());

    const QUrl url = normalizeDiscoveryUrl(serverUrl);
    qInfo() << "OpcUaService requestEndpoints started."
            << "input:" << serverUrl
            << "normalized URL:" << url;
    if (!url.isValid()) {
        qWarning() << "OpcUaService requestEndpoints rejected invalid URL:" << serverUrl;
        setLastError(QStringLiteral("Invalid server URL: %1").arg(serverUrl));
        setOperationState(OperationState::Idle);
        return;
    }

    createClient();
    if (!m_client) {
        setOperationState(OperationState::Idle);
        return;
    }

    if (!queueClientSecurityConfiguration()) {
        setOperationState(OperationState::Idle);
        return;
    }
    m_lastEndpointsRequestUrl = url;
    m_endpointsRequestPending = true;

    if (m_endpointCacheValid
        && m_endpointCacheDiscoveryUrl == url
        && m_endpointCacheAuthType == m_authInfo.authenticationType()) {
        getEndpointsComplete(m_cachedEndpoints, QOpcUa::UaStatusCode::Good, url);
        return;
    }

    if (m_endpointsTimeoutTimer)
        m_endpointsTimeoutTimer->start(m_endpointsRequestTimeoutMs);

    const QPointer<QOpcUaClient> client(m_client);
    const QPointer<OpcUaService> service(this);
    const bool queued = QMetaObject::invokeMethod(m_client,
                                                  [client, service, url]() {
                                                      if (!client || !service)
                                                          return;

                                                      qInfo() << "OpcUaService requestEndpoints dispatch executing."
                                                              << "current thread:" << QThread::currentThread()
                                                              << "client thread:" << client->thread();
                                                      const bool dispatched = client->requestEndpoints(url);
                                                      QMetaObject::invokeMethod(service,
                                                                                [service, dispatched, url]() {
                                                                                    if (service)
                                                                                        service->handleEndpointsDispatchResult(dispatched, url);
                                                                                },
                                                                                Qt::QueuedConnection);
                                                  },
                                                  Qt::QueuedConnection);
    qInfo() << "OpcUaService requestEndpoints dispatch queued:" << queued
            << "url:" << url
            << "client thread:" << m_client->thread()
            << "service thread:" << thread();
    if (!queued) {
        m_endpointsRequestPending = false;
        if (m_endpointsTimeoutTimer)
            m_endpointsTimeoutTimer->stop();
        setLastError(QStringLiteral("requestEndpoints() failed to queue for %1").arg(url.toString()));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Starts endpoint discovery for a server selected by UI index.
 * \param serverIndex The index in the current discovered server list.
 */
void OpcUaService::requestEndpointsForServer(int serverIndex)
{
    const QString url = serverUrlAt(serverIndex);
    qInfo() << "OpcUaService requestEndpointsForServer."
            << "index:" << serverIndex
            << "url:" << url
            << "known server count:" << m_serverCandidateUrls.size();
    if (url.isEmpty()) {
        setLastError(QStringLiteral("Selected server has no usable discovery URL."));
        return;
    }
    requestEndpoints(url);
}

/*!
 * \brief Connects to the selected endpoint or disconnects an active session.
 * \param endpointIndex The index in the current endpoint list.
 */
void OpcUaService::connectToEndpoint(int endpointIndex)
{
    initialize();
    setLastError(QString());
    setOperationState(OperationState::Connecting);

    if (!m_client)
        createClient();
    if (!m_client) {
        setOperationState(OperationState::Idle);
        return;
    }
    if (m_clientConnected) {
        disconnectFromServer();
        return;
    }
    if (endpointIndex < 0 || endpointIndex >= m_endpointList.size()) {
        qWarning() << "OpcUaService connectToEndpoint rejected invalid index."
                   << "index:" << endpointIndex
                   << "endpoint count:" << m_endpointList.size();
        setLastError(QStringLiteral("Endpoint index out of range: %1").arg(endpointIndex));
        setOperationState(OperationState::Idle);
        return;
    }
    const QOpcUaEndpointDescription endpoint = m_endpointList.at(endpointIndex);
    qInfo() << "OpcUaService connectToEndpoint."
            << "index:" << endpointIndex
            << "url:" << endpoint.endpointUrl()
            << "security policy:" << endpoint.securityPolicy()
            << "security mode:" << int(endpoint.securityMode())
            << "auth modes:" << endpointAuthModesToString(endpoint);
    if (!endpointSupportsAuth(endpoint)) {
        setLastError(QStringLiteral("Selected endpoint does not support current authentication mode."));
        setOperationState(OperationState::Idle);
        return;
    }
    m_genericStructHandler.reset();
    if (!queueClientSecurityConfiguration()) {
        setOperationState(OperationState::Idle);
        return;
    }

    const QPointer<QOpcUaClient> client(m_client);
    const bool queued = QMetaObject::invokeMethod(m_client,
                                                  [client, endpoint]() {
                                                      if (client)
                                                          client->connectToEndpoint(endpoint);
                                                  },
                                                  Qt::QueuedConnection);
    if (!queued) {
        setLastError(QStringLiteral("connectToEndpoint() failed to queue for %1").arg(endpoint.endpointUrl()));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Requests asynchronous disconnect from the current endpoint.
 */
void OpcUaService::disconnectFromServer()
{
    qInfo() << "OpcUaService disconnectFromServer requested.";
    if (!m_client) {
        setOperationState(OperationState::Idle);
        return;
    }

    setOperationState(OperationState::Disconnecting);
    const QPointer<QOpcUaClient> client(m_client);
    const bool queued = QMetaObject::invokeMethod(m_client,
                                                  [client]() {
                                                      if (client)
                                                          client->disconnectFromEndpoint();
                                                  },
                                                  Qt::QueuedConnection);
    if (!queued) {
        setLastError(QStringLiteral("disconnectFromEndpoint() failed to queue."));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Browses direct children for \a parentNodeId.
 * \param requestId The GUI model request identifier echoed in browseChildrenReady().
 * The result is converted into OpcUaNodeData snapshots before being
 * emitted to the GUI model. QOpcUaNode instances remain private to this
 * service and are deleted after the browse completes.
 */
void OpcUaService::browseChildren(const QString &parentNodeId, quint64 requestId)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, parentNodeId, requestId]() { browseChildren(parentNodeId, requestId); },
                                  Qt::QueuedConnection);
        return;
    }

    initialize();
    const QString effectiveParentNodeId = parentNodeId.trimmed().isEmpty()
        ? QStringLiteral("ns=0;i=84")
        : parentNodeId;

    if (!m_clientConnected || !m_client) {
        setLastError(QStringLiteral("Browse requires an active OPC UA connection."));
        emit browseChildrenReady(effectiveParentNodeId, requestId, {}, false);
        return;
    }

    QOpcUaNode *node = m_client->node(effectiveParentNodeId);
    if (!node) {
        setLastError(QStringLiteral("Failed to create node for %1").arg(effectiveParentNodeId));
        emit browseChildrenReady(effectiveParentNodeId, requestId, {}, false);
        return;
    }

    if (node->thread() != thread())
        node->moveToThread(thread());

    node->setParent(this);

    connect(node,
            &QOpcUaNode::browseFinished,
            this,
            [this, node, effectiveParentNodeId, requestId](const QList<QOpcUaReferenceDescription> &children,
                                                           QOpcUa::UaStatusCode statusCode) {
                QList<OpcUaNodeData> snapshotChildren;
                const bool success = statusCode == QOpcUa::UaStatusCode::Good;
                if (success) {
                    snapshotChildren.reserve(children.size());
                    for (const auto &ref : children) {
                        OpcUaNodeData child;
                        child.nodeId = ref.targetNodeId().nodeId();
                        child.browseName = ref.browseName().name();
                        child.displayName = ref.displayName().text();
                        child.nodeClass = int(ref.nodeClass());
                        child.hasChildren = ref.nodeClass() != QOpcUa::NodeClass::Method;
                        // The TypeDefinition distinguishes a FolderType object from a
                        // structured object and is available from the browse reference
                        // without an extra request.
                        child.typeDefinitionId = ref.typeDefinition().nodeId();
                        snapshotChildren.push_back(child);
                    }
                } else {
                    setLastError(QStringLiteral("Browse failed for %1: %2")
                                     .arg(effectiveParentNodeId,
                                          QOpcUa::statusToString(statusCode)));
                }

                // The browse node is only needed for the browse itself; the follow-up
                // DataType/ValueRank enrichment uses the client-level batch read API.
                node->deleteLater();

                if (!success) {
                    emit browseChildrenReady(effectiveParentNodeId, requestId, snapshotChildren, false);
                    return;
                }

                // Enrich the variable children with DataType/ValueRank/AccessLevel and
                // deliver the result. The read is chunked and failure-tolerant so a node
                // with many members does not overflow the server's read limit.
                enrichAndEmitBrowseChildren(effectiveParentNodeId, requestId, snapshotChildren);
            });

    if (!node->browseChildren()) {
        setLastError(QStringLiteral("browseChildren() failed to dispatch for %1")
                         .arg(effectiveParentNodeId));
        node->deleteLater();
        emit browseChildrenReady(effectiveParentNodeId, requestId, {}, false);
    }
}

/*!
 * \brief Recursively browses the subtree under \a rootNodeId for a clone.
 *
 * \a options sets the limits and what is captured; \a requestId is echoed in
 * the result.
 *
 * Runs a CloneBrowser in this worker thread and relays its result through
 * cloneSnapshotReady(). The browser owns its lifetime (it deletes itself once
 * finished), so no bookkeeping is needed here. Only one browse runs at a time;
 * a second request is answered at once with a Failed completion.
 */
void OpcUaService::browseForClone(const QString &rootNodeId, quint64 requestId,
                                  const CloneOptions &options)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(
            this,
            [this, rootNodeId, requestId, options]() {
                browseForClone(rootNodeId, requestId, options);
            },
            Qt::QueuedConnection);
        return;
    }

    if (!m_clientConnected || !m_client) {
        setLastError(QStringLiteral("Clone requires an active OPC UA connection."));
        emit cloneSnapshotReady(requestId, {}, {}, CloneCompletion());
        return;
    }

    if (m_cloneBrowser) {
        setLastError(QStringLiteral("An address-space browse is already running."));
        emit cloneSnapshotReady(requestId, {}, {}, CloneCompletion());
        return;
    }

    auto *browser = new CloneBrowser(m_client, rootNodeId, requestId, options, this);
    // Browse/BrowseNext over an own open62541 session when the live session is
    // None with anonymous or plain user-name login; otherwise Qt OPC UA browses.
    browser->setDirectBrowse(directBrowseConnectionFor(m_client->endpoint(), m_authInfo));
    switch (m_authInfo.authenticationType()) {
    case QOpcUaUserTokenPolicy::TokenType::Username:
        browser->setSessionAuthentication(
            QStringLiteral("UserName"),
            m_authInfo.authenticationData().value<std::pair<QString, QString>>().first);
        break;
    case QOpcUaUserTokenPolicy::TokenType::Certificate:
        browser->setSessionAuthentication(QStringLiteral("Certificate"), QString());
        break;
    default:
        browser->setSessionAuthentication(QStringLiteral("Anonymous"), QString());
        break;
    }
    m_cloneBrowser = browser;
    connect(browser, &CloneBrowser::progress, this, &OpcUaService::cloneProgress);
    connect(browser, &CloneBrowser::finished, this, &OpcUaService::cloneSnapshotReady);
    browser->start();
}

/*!
 * \brief Cancels the clone browse in progress, if any.
 *
 * The browser reports the nodes captured so far through cloneSnapshotReady()
 * with CloneCompletion::State::Cancelled.
 */
void OpcUaService::cancelClone()
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this, [this]() { cancelClone(); }, Qt::QueuedConnection);
        return;
    }
    if (m_cloneBrowser)
        m_cloneBrowser->cancel();
}

/*!
 * \brief Enriches the variable children and emits the browse result.
 * \param parentNodeId The parent node whose children were browsed.
 * \param requestId The GUI model request identifier echoed in browseChildrenReady().
 * \param children The browsed children to enrich and deliver.
 *
 * Reading every variable's attributes in one Read service call overflows the
 * per-request operation limit of servers with many members under one node: the
 * server answers with a ServiceFault (BadTooManyOperations) and the whole browse
 * result would be lost. The read is therefore split into chunks small enough for
 * any conformant server and issued sequentially, so at most one read from this
 * browse is in flight and its result can be correlated by node id.
 *
 * Enrichment never blocks delivery. A chunk whose read fails at the service level
 * is skipped and its variables keep their default type and access level, so the
 * children are always emitted and the tree never stays stuck fetching.
 */
void OpcUaService::enrichAndEmitBrowseChildren(const QString &parentNodeId,
                                               quint64 requestId,
                                               QList<OpcUaNodeData> children)
{
    QStringList variableNodeIds;
    for (const auto &child : std::as_const(children)) {
        if (child.nodeClass == int(QOpcUa::NodeClass::Variable))
            variableNodeIds.append(child.nodeId);
    }

    if (variableNodeIds.isEmpty() || !m_client) {
        emit browseChildrenReady(parentNodeId, requestId, children, true);
        return;
    }

    // Three attributes per variable, kept well under the read limits that even
    // conservative servers advertise (CODESYS rejected a single full-node read of
    // a large HMI structure with BadTooManyOperations).
    constexpr int kMaxVariablesPerRead = 20;

    struct EnrichState {
        QString parentNodeId;
        quint64 requestId {0};
        QList<OpcUaNodeData> children;
        QStringList variableNodeIds;
        int nextIndex {0};
        QHash<QString, QString> dataTypeById;
        QHash<QString, int> valueRankById;
        QHash<QString, int> accessLevelById;
    };

    auto state = std::make_shared<EnrichState>();
    state->parentNodeId = parentNodeId;
    state->requestId = requestId;
    state->children = std::move(children);
    state->variableNodeIds = std::move(variableNodeIds);

    auto finish = [this, state]() {
        for (auto &child : state->children) {
            const auto typeIt = state->dataTypeById.constFind(child.nodeId);
            if (typeIt != state->dataTypeById.constEnd())
                child.dataTypeId = typeIt.value();
            const auto rankIt = state->valueRankById.constFind(child.nodeId);
            if (rankIt != state->valueRankById.constEnd())
                child.valueRank = rankIt.value();
            const auto accessIt = state->accessLevelById.constFind(child.nodeId);
            if (accessIt != state->accessLevelById.constEnd())
                child.accessLevel = accessIt.value();
        }
        emit browseChildrenReady(state->parentNodeId, state->requestId, state->children, true);
    };

    // Recursive step held on the heap; the outer functor keeps only a weak
    // reference so the chain does not own itself, while each in-flight read keeps
    // it alive through the connection lambda until the chunk completes.
    auto readNext = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> weakNext = readNext;

    *readNext = [this, state, finish, weakNext]() mutable {
        if (state->nextIndex >= state->variableNodeIds.size() || !m_client) {
            finish();
            return;
        }

        const int begin = state->nextIndex;
        const int end = std::min(begin + kMaxVariablesPerRead,
                                 int(state->variableNodeIds.size()));
        state->nextIndex = end;

        QSet<QString> chunkNodeIds;
        QList<QOpcUaReadItem> readItems;
        readItems.reserve((end - begin) * 3);
        for (int i = begin; i < end; ++i) {
            const QString &id = state->variableNodeIds.at(i);
            chunkNodeIds.insert(id);
            readItems.append(QOpcUaReadItem(id, QOpcUa::NodeAttribute::DataType));
            readItems.append(QOpcUaReadItem(id, QOpcUa::NodeAttribute::ValueRank));
            readItems.append(QOpcUaReadItem(id, QOpcUa::NodeAttribute::AccessLevel));
        }

        const auto self = weakNext.lock();
        auto connection = std::make_shared<QMetaObject::Connection>();
        *connection = connect(
            m_client,
            &QOpcUaClient::readNodeAttributesFinished,
            this,
            [this, connection, state, chunkNodeIds, self](
                const QList<QOpcUaReadResult> &results,
                QOpcUa::UaStatusCode serviceResult) mutable {
                if (serviceResult == QOpcUa::UaStatusCode::Good) {
                    // Claim the read only when its node-id set matches this chunk, so a
                    // concurrent browse's read is left for its own handler.
                    QSet<QString> resultNodeIds;
                    for (const auto &result : results)
                        resultNodeIds.insert(result.nodeId());
                    if (resultNodeIds != chunkNodeIds)
                        return;

                    QObject::disconnect(*connection);
                    for (const auto &result : results) {
                        if (result.statusCode() != QOpcUa::UaStatusCode::Good)
                            continue;
                        if (result.attribute() == QOpcUa::NodeAttribute::DataType)
                            state->dataTypeById.insert(result.nodeId(), result.value().toString());
                        else if (result.attribute() == QOpcUa::NodeAttribute::ValueRank)
                            state->valueRankById.insert(result.nodeId(), result.value().toInt());
                        else if (result.attribute() == QOpcUa::NodeAttribute::AccessLevel)
                            state->accessLevelById.insert(result.nodeId(), result.value().toInt());
                    }
                } else {
                    // A service-level failure carries no per-node results to match on.
                    // Skip enrichment for this chunk rather than stalling the browse.
                    QObject::disconnect(*connection);
                    setLastError(QStringLiteral("Attribute read failed while browsing %1: %2")
                                     .arg(state->parentNodeId,
                                          QOpcUa::statusToString(serviceResult)));
                }

                if (self)
                    (*self)();
            });

        if (!m_client->readNodeAttributes(readItems)) {
            QObject::disconnect(*connection);
            // Could not dispatch this chunk; continue so delivery is not blocked.
            if (self)
                (*self)();
        }
    };

    (*readNext)();
}


/*!
 * \brief Reads the main attributes of \a nodeId for GUI request \a requestId.
 *
 * A transient QOpcUaNode reads a fixed attribute set and, once the results are
 * cached, an OpcUaAttributeData snapshot is emitted to the GUI thread. The node
 * is released afterwards so no protocol object leaves this service.
 */
void OpcUaService::readNodeAttributes(const QString &nodeId, quint64 requestId)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, nodeId, requestId]() { readNodeAttributes(nodeId, requestId); },
                                  Qt::QueuedConnection);
        return;
    }

    if (!m_clientConnected || !m_client) {
        emit nodeAttributesReady(requestId, {}, false);
        return;
    }

    QOpcUaNode *node = m_client->node(nodeId);
    if (!node) {
        emit nodeAttributesReady(requestId, {}, false);
        return;
    }

    if (node->thread() != thread())
        node->moveToThread(thread());
    node->setParent(this);

    connect(node, &QOpcUaNode::attributeRead, this,
            [this, node, nodeId, requestId](const QOpcUa::NodeAttributes &attributes) {
                Q_UNUSED(attributes)
                OpcUaAttributeData data;
                data.nodeId = nodeId;

                const QVariant nodeClassValue = node->attribute(QOpcUa::NodeAttribute::NodeClass);
                data.nodeClass = nodeClassValue.toInt();
                const QMetaEnum nodeClassEnum = QMetaEnum::fromType<QOpcUa::NodeClass>();
                const char *nodeClassName = nodeClassEnum.valueToKey(data.nodeClass);
                data.nodeClassName = nodeClassName ? QString::fromLatin1(nodeClassName)
                                                   : QStringLiteral("Undefined");

                const QVariant browseName = node->attribute(QOpcUa::NodeAttribute::BrowseName);
                if (browseName.canConvert<QOpcUaQualifiedName>())
                    data.browseName = browseName.value<QOpcUaQualifiedName>().name();

                const QVariant displayName = node->attribute(QOpcUa::NodeAttribute::DisplayName);
                if (displayName.canConvert<QOpcUaLocalizedText>())
                    data.displayName = displayName.value<QOpcUaLocalizedText>().text();

                const QVariant description = node->attribute(QOpcUa::NodeAttribute::Description);
                if (description.canConvert<QOpcUaLocalizedText>())
                    data.description = description.value<QOpcUaLocalizedText>().text();

                const QVariant value = node->attribute(QOpcUa::NodeAttribute::Value);
                data.value = formatOpcUaValue(value);
                data.dataType = opcUaValueTypeName(value);
                data.sourceTimestamp =
                    formatTimestamp(node->sourceTimestamp(QOpcUa::NodeAttribute::Value));
                data.serverTimestamp =
                    formatTimestamp(node->serverTimestamp(QOpcUa::NodeAttribute::Value));
                data.statusCode = QOpcUa::statusToString(
                    node->attributeError(QOpcUa::NodeAttribute::Value));

                // An attribute the server does not provide stays at its unknown
                // sentinel so the panel can say "not provided" instead of
                // showing a fabricated zero.
                const auto intAttribute = [node](QOpcUa::NodeAttribute attribute) {
                    const QVariant raw = node->attribute(attribute);
                    return raw.isValid() ? raw.toInt() : -1;
                };

                data.accessLevel = intAttribute(QOpcUa::NodeAttribute::AccessLevel);
                data.userAccessLevel = intAttribute(QOpcUa::NodeAttribute::UserAccessLevel);
                data.valueRank = intAttribute(QOpcUa::NodeAttribute::ValueRank);
                data.writeMask = intAttribute(QOpcUa::NodeAttribute::WriteMask);

                const QVariant historizing = node->attribute(QOpcUa::NodeAttribute::Historizing);
                data.historizing = historizing.isValid() ? int(historizing.toBool()) : -1;

                const QVariant samplingInterval =
                    node->attribute(QOpcUa::NodeAttribute::MinimumSamplingInterval);
                data.minimumSamplingInterval =
                    samplingInterval.isValid() ? samplingInterval.toDouble() : -1.0;

                const QVariant arrayDimensions =
                    node->attribute(QOpcUa::NodeAttribute::ArrayDimensions);
                if (arrayDimensions.isValid()) {
                    QStringList dimensions;
                    const QVariantList raw = arrayDimensions.toList();
                    for (const QVariant &dimension : raw)
                        dimensions.append(QString::number(dimension.toUInt()));
                    data.arrayDimensions = dimensions.join(QStringLiteral(" x "));
                }

                const QVariant dataTypeId = node->attribute(QOpcUa::NodeAttribute::DataType);
                data.enumOptions = enumOptionsForTypeId(dataTypeId.toString());

                emit nodeAttributesReady(requestId, data, true);
                node->deleteLater();
            });

    const QOpcUa::NodeAttributes attributesToRead =
        QOpcUa::NodeAttribute::NodeClass | QOpcUa::NodeAttribute::BrowseName
        | QOpcUa::NodeAttribute::DisplayName | QOpcUa::NodeAttribute::Description
        | QOpcUa::NodeAttribute::Value | QOpcUa::NodeAttribute::DataType
        | QOpcUa::NodeAttribute::AccessLevel | QOpcUa::NodeAttribute::UserAccessLevel
        | QOpcUa::NodeAttribute::ValueRank | QOpcUa::NodeAttribute::ArrayDimensions
        | QOpcUa::NodeAttribute::Historizing
        | QOpcUa::NodeAttribute::MinimumSamplingInterval
        | QOpcUa::NodeAttribute::WriteMask;

    if (!node->readAttributes(attributesToRead)) {
        emit nodeAttributesReady(requestId, {}, false);
        node->deleteLater();
    }
}

/*!
 * \brief Returns the symbolic names of the enumeration data type \a dataTypeId.
 *
 * Returns an empty list when the handler is not ready, when the type is not an
 * enumeration, or when the server describes no fields for it. The names let the
 * value editor offer a choice instead of asking for a raw integer.
 */
QList<QPair<qint64, QString>> OpcUaService::enumOptionsForTypeId(const QString &dataTypeId) const
{
    if (dataTypeId.isEmpty() || !m_genericStructHandler
        || !m_genericStructHandler->initialized()) {
        return {};
    }

    if (m_genericStructHandler->dataTypeKindForTypeId(dataTypeId)
        != QOpcUaGenericStructHandler::DataTypeKind::Enum) {
        return {};
    }

    QList<QPair<qint64, QString>> options;
    const QOpcUaEnumDefinition definition =
        m_genericStructHandler->enumDefinitionForTypeId(dataTypeId);
    const QList<QOpcUaEnumField> fields = definition.fields();
    options.reserve(fields.size());
    for (const QOpcUaEnumField &field : fields) {
        const QString displayName = field.displayName().text();
        options.append({field.value(), displayName.isEmpty() ? field.name() : displayName});
    }

    return options;
}

/*!
 * \brief Recursively decodes \a value into a value tree node named \a name.
 *
 * Detection order is array, then structure, then scalar. Arrays iterate their
 * elements; structures use the generic struct handler to decode an extension
 * object and iterate the fields declared by the structure definition, so nested
 * arrays of structures, structures of arrays, and structures of structures are
 * reconstructed by recursion. When a structured value cannot be decoded (for
 * example the handler has not finished initializing), the node degrades to a
 * scalar text node with \c decodeError set.
 *
 * \param name Field name for a structure member, or empty for arrays and root.
 * \param value The raw value read from the server.
 * \param dataTypeId DataType node id guiding structure/type-name resolution.
 * \param valueRank OPC UA ValueRank; a value of 1 or more forces array handling.
 */
OpcUaValueTreeNode OpcUaService::buildValueTree(const QString &name,
                                                const QVariant &value,
                                                const QString &dataTypeId,
                                                int valueRank) const
{
    OpcUaValueTreeNode node;
    node.name = name;
    node.typeId = dataTypeId;
    node.valueRank = valueRank;

    const bool handlerReady = m_genericStructHandler && m_genericStructHandler->initialized();

    // Array: an explicit array ValueRank, or a list-like value that is not a string.
    const bool looksLikeArray = value.isValid() && value.typeId() != QMetaType::QString
        && value.canConvert<QVariantList>();
    if (valueRank >= 1 || looksLikeArray) {
        node.kind = OpcUaValueTreeNode::Kind::Array;
        const QVariantList list = value.toList();
        node.children.reserve(list.size());
        for (const QVariant &element : list)
            node.children.push_back(buildValueTree(QString(), element, dataTypeId, -1));

        if (handlerReady && !dataTypeId.isEmpty())
            node.typeName = m_genericStructHandler->typeNameForTypeId(dataTypeId);
        if (node.typeName.isEmpty() && !node.children.isEmpty())
            node.typeName = node.children.first().typeName;
        return node;
    }

    // Structure: an extension object the generic struct handler can decode.
    if (value.canConvert<QOpcUaExtensionObject>()) {
        const QOpcUaExtensionObject extensionObject = value.value<QOpcUaExtensionObject>();
        const std::optional<QOpcUaGenericStructValue> decoded =
            handlerReady ? m_genericStructHandler->decode(extensionObject) : std::nullopt;
        if (decoded) {
            const QOpcUaGenericStructValue &structValue = *decoded;
            node.kind = OpcUaValueTreeNode::Kind::Struct;
            node.typeName = structValue.typeName();

            const QHash<QString, QVariant> fieldValues = structValue.fields();
            const QList<QOpcUaStructureField> fields = structValue.structureDefinition().fields();
            node.children.reserve(fields.size());
            for (const QOpcUaStructureField &field : fields) {
                node.children.push_back(buildValueTree(field.name(),
                                                       fieldValues.value(field.name()),
                                                       field.dataType(),
                                                       field.valueRank()));
            }
            return node;
        }
        // Handler not ready or decoding failed: mark so the caller can fall back
        // to the browse-based structured reader.
        node.decodeError = true;
    }

    // Undecodable structure: show a clear marker instead of the raw QVariant type
    // name (which would render as "QOpcUaExtensionObject"/"QtObject").
    if (node.decodeError && value.canConvert<QOpcUaExtensionObject>()) {
        node.kind = OpcUaValueTreeNode::Kind::Scalar;
        node.scalarValue = value;
        QString typeName;
        if (handlerReady && !dataTypeId.isEmpty())
            typeName = m_genericStructHandler->typeNameForTypeId(dataTypeId);
        node.typeName = typeName.isEmpty() ? QStringLiteral("Structure") : typeName;
        node.scalarText = QStringLiteral("<undecoded structure>");
        return node;
    }

    // Scalar, or an undecodable value rendered as text.
    node.kind = OpcUaValueTreeNode::Kind::Scalar;
    node.scalarValue = value;
    node.scalarText = formatOpcUaValue(value);
    node.typeName = opcUaValueTypeName(value);
    if (node.typeName.isEmpty() && handlerReady && !dataTypeId.isEmpty())
        node.typeName = m_genericStructHandler->typeNameForTypeId(dataTypeId);
    return node;
}

/*!
 * \brief Reads and decodes the value of \a nodeId for GUI request \a requestId.
 *
 * A transient QOpcUaNode reads the Value, DataType, and ValueRank attributes. The
 * value is decoded into an OpcUaValueTreeNode tree and emitted to the GUI thread.
 * The node is released afterwards so no protocol object leaves this service.
 */
void OpcUaService::readStructuredValue(const QString &nodeId, quint64 requestId)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, nodeId, requestId]() { readStructuredValue(nodeId, requestId); },
                                  Qt::QueuedConnection);
        return;
    }

    // Remember the request so the value can be re-decoded once the generic struct
    // handler finishes initializing (a struct may be selected before it is ready).
    m_lastStructuredNodeId = nodeId;
    m_lastStructuredRequestId = requestId;

    if (!m_clientConnected || !m_client) {
        emit structuredValueReady(requestId, nodeId, {}, false);
        return;
    }

    QOpcUaNode *node = m_client->node(nodeId);
    if (!node) {
        emit structuredValueReady(requestId, nodeId, {}, false);
        return;
    }

    if (node->thread() != thread())
        node->moveToThread(thread());
    node->setParent(this);

    connect(node, &QOpcUaNode::attributeRead, this,
            [this, node, nodeId, requestId](const QOpcUa::NodeAttributes &attributes) {
                Q_UNUSED(attributes)
                const QVariant value = node->attribute(QOpcUa::NodeAttribute::Value);
                const QString dataTypeId =
                    node->attribute(QOpcUa::NodeAttribute::DataType).toString();
                const QVariant valueRankValue = node->attribute(QOpcUa::NodeAttribute::ValueRank);
                const int valueRank = valueRankValue.isValid() ? valueRankValue.toInt() : -1;

                const OpcUaValueTreeNode root = buildValueTree(QString(), value, dataTypeId, valueRank);
                node->deleteLater();

                // When the generic struct handler could not decode the value (for
                // example the server does not expose DataTypeDefinition), fall back
                // to resolving the structure by browsing the instance subtree.
                if (treeHasDecodeError(root)) {
                    qCDebug(lcOpcUaStruct) << "decode incomplete for" << nodeId
                                           << "- using browse-based structured reader.";
                    startStructuredBrowseRead(nodeId, requestId);
                    return;
                }

                emit structuredValueReady(requestId, nodeId, root, true);
            });

    const QOpcUa::NodeAttributes attributesToRead = QOpcUa::NodeAttribute::Value
        | QOpcUa::NodeAttribute::DataType | QOpcUa::NodeAttribute::ValueRank;

    if (!node->readAttributes(attributesToRead)) {
        emit structuredValueReady(requestId, nodeId, {}, false);
        node->deleteLater();
    }
}

/*!
 * \brief Resolves the structured value of \a nodeId by browsing its subtree.
 *
 * Used as a fallback for servers whose ExtensionObject values the generic struct
 * handler cannot decode. A StructuredNodeReader browses the instance subtree and
 * reads each member; its finished() result is forwarded as structuredValueReady
 * for \a requestId. Any previous in-flight reader is discarded.
 */
void OpcUaService::startStructuredBrowseRead(const QString &nodeId, quint64 requestId)
{
    if (!m_clientConnected || !m_client) {
        emit structuredValueReady(requestId, nodeId, {}, false);
        return;
    }

    if (m_structReader)
        m_structReader->deleteLater();

    m_structReader = new StructuredNodeReader(m_client, nodeId, requestId, this);
    connect(m_structReader.data(), &StructuredNodeReader::finished, this,
            [this](quint64 rid, const QString &nid, const OpcUaValueTreeNode &root, bool ok) {
                emit structuredValueReady(rid, nid, root, ok);
            });
    m_structReader->start();
}

/*!
 * \brief Starts value-attribute monitoring for \a nodeId.
 * \param nodeId The node whose Value attribute is monitored.
 * \param intervalMs The requested sampling interval in milliseconds; a
 *        non-positive value selects the service-wide default interval.
 *
 * The monitored QOpcUaNode is kept alive in this service and reused for writes.
 * Duplicate requests for an already monitored node are ignored. Each data change
 * is converted into an OpcUaValueUpdate and emitted to the GUI thread.
 */
void OpcUaService::subscribeNode(const QString &nodeId, double intervalMs)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, nodeId, intervalMs]() {
                                      subscribeNode(nodeId, intervalMs);
                                  },
                                  Qt::QueuedConnection);
        return;
    }

    if (nodeId.isEmpty() || m_monitoredNodes.contains(nodeId))
        return;

    if (!m_clientConnected || !m_client)
        return;

    QOpcUaNode *node = m_client->node(nodeId);
    if (!node)
        return;

    if (node->thread() != thread())
        node->moveToThread(thread());
    node->setParent(this);
    m_monitoredNodes.insert(nodeId, node);

    connect(node, &QOpcUaNode::dataChangeOccurred, this,
            [this, node, nodeId](QOpcUa::NodeAttribute attribute, const QVariant &value) {
                Q_UNUSED(attribute)
                Q_UNUSED(value)
                emit monitoredValueChanged(buildValueUpdate(nodeId, node));
            });

    // A non-positive request means "no per-node override", so the node falls back
    // to the service-wide default publishing interval.
    const double effectiveInterval = intervalMs > 0.0 ? intervalMs : m_monitoringIntervalMs;
    node->enableMonitoring(QOpcUa::NodeAttribute::Value,
                           QOpcUaMonitoringParameters(effectiveInterval));
}

/*!
 * \brief Stops value-attribute monitoring for \a nodeId.
 */
void OpcUaService::unsubscribeNode(const QString &nodeId)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, nodeId]() { unsubscribeNode(nodeId); },
                                  Qt::QueuedConnection);
        return;
    }

    QOpcUaNode *node = m_monitoredNodes.take(nodeId);
    if (!node)
        return;

    node->disconnect(this);
    node->disableMonitoring(QOpcUa::NodeAttribute::Value);
    node->deleteLater();
}

/*!
 * \brief Writes \a value to the value attribute of \a nodeId.
 *
 * When the node is currently monitored, the incoming value is converted to the
 * type of the last observed value so that string input from the UI is written
 * with the correct OPC UA type. The updated value is reported through the active
 * subscription.
 */
void OpcUaService::writeNodeValue(const QString &nodeId, const QVariant &value)
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this,
                                  [this, nodeId, value]() { writeNodeValue(nodeId, value); },
                                  Qt::QueuedConnection);
        return;
    }

    if (!m_clientConnected || !m_client) {
        emit writeCompleted(nodeId, false,
                            QStringLiteral("Write requires an active OPC UA connection."));
        return;
    }

    QOpcUaNode *monitoredNode = m_monitoredNodes.value(nodeId, nullptr);
    QOpcUaNode *node = monitoredNode ? monitoredNode : m_client->node(nodeId);
    const bool transientNode = monitoredNode == nullptr;
    if (!node) {
        emit writeCompleted(nodeId, false,
                            QStringLiteral("Failed to create node for %1").arg(nodeId));
        return;
    }

    if (transientNode) {
        if (node->thread() != thread())
            node->moveToThread(thread());
        node->setParent(this);
    }

    QVariant converted = value;
    if (monitoredNode) {
        const QVariant current = monitoredNode->attribute(QOpcUa::NodeAttribute::Value);
        if (current.isValid()) {
            QVariant candidate = value;
            if (candidate.convert(current.metaType()))
                converted = candidate;
        }
    }

    connect(node, &QOpcUaNode::attributeWritten, this,
            [this, node, nodeId, transientNode](QOpcUa::NodeAttribute attribute,
                                                QOpcUa::UaStatusCode statusCode) {
                if (attribute != QOpcUa::NodeAttribute::Value)
                    return;
                const bool success = statusCode == QOpcUa::UaStatusCode::Good;
                emit writeCompleted(nodeId, success,
                                    success ? QString() : QOpcUa::statusToString(statusCode));
                if (transientNode)
                    node->deleteLater();
                else
                    node->disconnect(node, &QOpcUaNode::attributeWritten, this, nullptr);
            });

    if (!node->writeValueAttribute(converted)) {
        emit writeCompleted(nodeId, false,
                            QStringLiteral("writeValueAttribute() failed to dispatch for %1")
                                .arg(nodeId));
        if (transientNode)
            node->deleteLater();
    }
}

/*!
 * \brief Stops all active monitored-node subscriptions and releases their nodes.
 */
void OpcUaService::clearMonitoredNodes()
{
    for (QOpcUaNode *node : std::as_const(m_monitoredNodes)) {
        if (!node)
            continue;
        node->disconnect(this);
        node->deleteLater();
    }
    m_monitoredNodes.clear();
}

/*!
 * \brief Builds a value-attribute update snapshot for \a nodeId from \a node.
 */
OpcUaValueUpdate OpcUaService::buildValueUpdate(const QString &nodeId, QOpcUaNode *node) const
{
    OpcUaValueUpdate update;
    update.nodeId = nodeId;
    if (!node)
        return update;

    const QVariant value = node->attribute(QOpcUa::NodeAttribute::Value);
    update.value = formatOpcUaValue(value);
    update.valueKind = opcUaValueKind(value);
    update.arrayElements = opcUaArrayElementTexts(value);
    update.dataType = opcUaValueTypeName(value);
    update.sourceTimestamp = formatTimestamp(node->sourceTimestamp(QOpcUa::NodeAttribute::Value));
    update.serverTimestamp = formatTimestamp(node->serverTimestamp(QOpcUa::NodeAttribute::Value));
    update.statusCode = QOpcUa::statusToString(node->attributeError(QOpcUa::NodeAttribute::Value));
    return update;
}

/*!
 * \brief Normalizes a host or URL input into an OPC UA discovery URL.
 * Missing schemes are treated as \c opc.tcp and missing ports default
 * to \c 4840, matching the common local OPC UA endpoint convention.
 */
QUrl OpcUaService::normalizeDiscoveryUrl(const QString &hostOrUrl)
{
    return OpcUaEndpointAddress::normalizeDiscoveryUrl(hostOrUrl);
}

/*!
 * \brief Prepares the writable OPC UA PKI directory layout.
 * The application-bundled \c pki directory is copied once as initial
 * material, while runtime trust and certificate state live under the writable
 * application data directory.
 */
void OpcUaService::setupPkiConfiguration()
{
    const QString pkiSource = QCoreApplication::applicationDirPath() + QLatin1String("/pki");
    m_pkiBaseDirectory = AppPaths::instance().pkiDir();
    qInfo() << "OPC UA runtime PKI directory:" << m_pkiBaseDirectory;

    const QStringList requiredDirectories {
        m_pkiBaseDirectory + QLatin1String("/own/certs"),
        m_pkiBaseDirectory + QLatin1String("/own/private"),
        m_pkiBaseDirectory + QLatin1String("/trusted/certs"),
        m_pkiBaseDirectory + QLatin1String("/trusted/crl"),
        m_pkiBaseDirectory + QLatin1String("/issuers/certs"),
        m_pkiBaseDirectory + QLatin1String("/issuers/crl")
    };

    for (const QString &directory : requiredDirectories) {
        if (!QDir().mkpath(directory))
            qWarning() << "Failed to create PKI directory:" << directory;
    }

    if (QDir(pkiSource).exists() && !copyDirRecursively(pkiSource, m_pkiBaseDirectory))
        qWarning() << "Failed to copy the initial PKI directory to" << m_pkiBaseDirectory;

    m_pkiConfig.setClientCertificateFile(
        m_pkiBaseDirectory + QLatin1String("/own/certs/client.der"));
    m_pkiConfig.setPrivateKeyFile(
        m_pkiBaseDirectory + QLatin1String("/own/private/client.pem"));
    m_pkiConfig.setTrustListDirectory(
        m_pkiBaseDirectory + QLatin1String("/trusted/certs"));
    m_pkiConfig.setRevocationListDirectory(
        m_pkiBaseDirectory + QLatin1String("/trusted/crl"));
    m_pkiConfig.setIssuerListDirectory(
        m_pkiBaseDirectory + QLatin1String("/issuers/certs"));
    m_pkiConfig.setIssuerRevocationListDirectory(
        m_pkiBaseDirectory + QLatin1String("/issuers/crl"));
}

/*!
 * \brief Validates files required for certificate-based authentication.
 */
bool OpcUaService::validateCertificateConfiguration(QString *errorMessage) const
{
    const QFileInfo certificateInfo(m_pkiConfig.clientCertificateFile());
    const QFileInfo privateKeyInfo(m_pkiConfig.privateKeyFile());

    if (!certificateInfo.isFile() || !certificateInfo.isReadable()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Client certificate is missing or unreadable: %1")
                                .arg(certificateInfo.absoluteFilePath());
        }
        return false;
    }

    if (!privateKeyInfo.isFile() || !privateKeyInfo.isReadable()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral("Client private key is missing or unreadable: %1")
                                .arg(privateKeyInfo.absoluteFilePath());
        }
        return false;
    }

    if (!m_pkiConfig.isPkiValid()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral(
                "The OPC UA PKI directories are incomplete or invalid under %1")
                                .arg(m_pkiBaseDirectory);
        }
        return false;
    }

    const QOpcUaApplicationIdentity certificateIdentity = m_pkiConfig.applicationIdentity();
    if (!certificateIdentity.isValid() || certificateIdentity.applicationUri().trimmed().isEmpty()) {
        if (errorMessage) {
            *errorMessage = QStringLiteral(
                "The client certificate does not contain a valid OPC UA application identity.");
        }
        return false;
    }

    return true;
}

/*!
 * \brief Builds an identity that matches the selected authentication mode.
 */
QOpcUaApplicationIdentity OpcUaService::buildApplicationIdentity() const
{
    if (m_authInfo.authenticationType() == QOpcUaUserTokenPolicy::TokenType::Certificate)
        return m_pkiConfig.applicationIdentity();

    QString organizationDomain = QCoreApplication::organizationDomain().trimmed();
    if (organizationDomain.isEmpty())
        organizationDomain = QStringLiteral("local");
    organizationDomain = sanitizeUrnToken(organizationDomain);

    QString applicationName = QCoreApplication::applicationName().trimmed();
    if (applicationName.isEmpty())
        applicationName = QStringLiteral("OpcUaManager");

    QOpcUaApplicationIdentity identity;
    identity.setApplicationName(applicationName);
    identity.setApplicationUri(loadOrCreateStableApplicationUri());
    identity.setProductUri(QStringLiteral("urn:%1:products:%2")
                               .arg(organizationDomain, sanitizeUrnToken(applicationName)));
    identity.setApplicationType(QOpcUaApplicationDescription::Client);
    return identity;
}

/*!
 * \brief Stores and emits the latest user-visible OPC UA error text.
 */
void OpcUaService::setLastError(const QString &err)
{
    const QString e = err.trimmed();
    if (m_lastError == e)
        return;
    m_lastError = e;
    if (m_lastError.isEmpty())
        qInfo() << "OpcUaService lastError cleared.";
    else
        qWarning() << "OpcUaService lastError:" << m_lastError;
    emit lastErrorChanged(m_lastError);
}

/*!
 * \brief Updates the operation state exposed to the GUI.
 */
void OpcUaService::setOperationState(OperationState state)
{
    if (m_operationState == state)
        return;

    m_operationState = state;
    emit operationStateChanged(int(m_operationState));
}

/*!
 * \brief Resolves a UI server row to a discovery URL.
 */
QString OpcUaService::serverUrlAt(int index) const
{
    if (index < 0 || index >= m_serverCandidateUrls.size())
        return {};
    const QUrl candidate = normalizeDiscoveryUrl(m_serverCandidateUrls.at(index));
    if (candidate.isValid())
        return candidate.toString();

    if (index >= m_serverDescriptions.size())
        return {};
    const auto &server = m_serverDescriptions.at(index);
    for (const auto &u : server.discoveryUrls()) {
        const QUrl url = normalizeDiscoveryUrl(u);
        if (url.isValid())
            return OpcUaEndpointAddress::reachableUrl(url, m_lastFindServersRequestUrl).toString();
    }
    return m_lastFindServersRequestUrl.isValid() ? m_lastFindServersRequestUrl.toString() : QString{};
}

/*!
 * \brief Applies the client identity required by Qt OPC UA.
 */
bool OpcUaService::applyOpcUaIdentity()
{
    if (m_identityApplied)
        return true;
    if (!m_client)
        return false;

    if (m_authInfo.authenticationType() == QOpcUaUserTokenPolicy::TokenType::Certificate) {
        QString validationError;
        if (!validateCertificateConfiguration(&validationError)) {
            setLastError(validationError);
            return false;
        }
    }

    const QOpcUaApplicationIdentity identity = buildApplicationIdentity();
    if (!identity.isValid()) {
        setLastError(QStringLiteral("The OPC UA application identity is invalid."));
        return false;
    }

    m_identity = identity;
    m_client->setApplicationIdentity(m_identity);
    m_identityApplied = true;
    return true;
}

/*!
 * \brief Applies authentication and PKI settings to the active client.
 */
bool OpcUaService::applyClientSecurityConfiguration()
{
    if (!m_client)
        return false;
    if (!applyOpcUaIdentity())
        return false;

    m_client->setAuthenticationInformation(m_authInfo);
    if (m_authInfo.authenticationType() == QOpcUaUserTokenPolicy::TokenType::Certificate)
        m_client->setPkiConfiguration(m_pkiConfig);
    return true;
}

/*!
 * \brief Applies client security settings in the QOpcUaClient object's thread.
 */
bool OpcUaService::queueClientSecurityConfiguration()
{
    if (!m_client)
        return false;

    if (m_authInfo.authenticationType() == QOpcUaUserTokenPolicy::TokenType::Certificate) {
        QString validationError;
        if (!validateCertificateConfiguration(&validationError)) {
            setLastError(validationError);
            return false;
        }
    }

    const QOpcUaApplicationIdentity identity = buildApplicationIdentity();
    if (!identity.isValid()) {
        setLastError(QStringLiteral("The OPC UA application identity is invalid."));
        return false;
    }

    m_identity = identity;
    m_identityApplied = true;

    if (m_client->thread() == QThread::currentThread())
        return applyClientSecurityConfiguration();

    const QOpcUaAuthenticationInformation authInfo = m_authInfo;
    const QOpcUaPkiConfiguration pkiConfig = m_pkiConfig;
    const auto authType = m_authInfo.authenticationType();
    const QPointer<QOpcUaClient> client(m_client);

    const bool queued = QMetaObject::invokeMethod(m_client,
                                                  [client, identity, authInfo, pkiConfig, authType]() {
                                                      if (!client)
                                                          return;

                                                      qInfo() << "OpcUaService applying client security configuration."
                                                              << "current thread:" << QThread::currentThread()
                                                              << "client thread:" << client->thread();
                                                      client->setApplicationIdentity(identity);
                                                      client->setAuthenticationInformation(authInfo);
                                                      if (authType == QOpcUaUserTokenPolicy::TokenType::Certificate)
                                                          client->setPkiConfiguration(pkiConfig);
                                                  },
                                                  Qt::QueuedConnection);
    if (!queued)
        setLastError(QStringLiteral("Failed to queue OPC UA client security configuration."));
    return queued;
}

/*!
 * \brief Handles the result of queueing and executing FindServers in the client thread.
 */
void OpcUaService::handleFindServersDispatchResult(bool dispatched, const QUrl &url)
{
    qInfo() << "OpcUaService findServers dispatched:" << dispatched << "url:" << url;
    if (url != m_lastFindServersRequestUrl)
        return;

    if (!dispatched) {
        m_findServersRequestPending = false;
        if (m_findServersTimeoutTimer)
            m_findServersTimeoutTimer->stop();
        setLastError(QStringLiteral("findServers() failed to dispatch for %1").arg(url.toString()));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Handles the result of queueing and executing GetEndpoints in the client thread.
 */
void OpcUaService::handleEndpointsDispatchResult(bool dispatched, const QUrl &url)
{
    qInfo() << "OpcUaService requestEndpoints dispatched:" << dispatched << "url:" << url;
    if (url != m_lastEndpointsRequestUrl)
        return;

    if (!dispatched) {
        m_endpointsRequestPending = false;
        if (m_endpointsTimeoutTimer)
            m_endpointsTimeoutTimer->stop();
        setLastError(QStringLiteral("requestEndpoints() failed to dispatch for %1").arg(url.toString()));
        setOperationState(OperationState::Idle);
    }
}

/*!
 * \brief Returns whether \a ep accepts the selected authentication mode.
 */
bool OpcUaService::endpointSupportsAuth(const QOpcUaEndpointDescription &ep) const
{
    const auto desired = m_authInfo.authenticationType();
    const auto tokens = ep.userIdentityTokens();
    if (tokens.isEmpty())
        return (desired == QOpcUaUserTokenPolicy::TokenType::Anonymous);
    for (const auto &t : tokens) {
        if (t.tokenType() == desired)
            return true;
    }
    return false;
}

/*!
 * \brief Returns whether \a ep uses no message security.
 */
bool OpcUaService::endpointIsNoSecurity(const QOpcUaEndpointDescription &ep)
{
    const QString pol = ep.securityPolicy();
    const bool policyNone = pol.isEmpty() || pol.endsWith(QStringLiteral("#None"));
    const bool modeNone = (ep.securityMode() == QOpcUaEndpointDescription::MessageSecurityMode::None);
    return policyNone && modeNone;
}

/*!
 * \brief Chooses the preferred endpoint from \a endpoints.
 * Anonymous no-security endpoints are preferred for the default UI
 * flow; otherwise the first endpoint compatible with the selected
 * authentication mode is selected.
 */
QOpcUaEndpointDescription OpcUaService::chooseEndpoint(const QList<QOpcUaEndpointDescription> &endpoints) const
{
    for (const auto &ep : endpoints) {
        if (endpointIsNoSecurity(ep) && endpointSupportsAuth(ep))
            return ep;
    }
    for (const auto &ep : endpoints) {
        if (endpointSupportsAuth(ep))
            return ep;
    }
    return endpoints.isEmpty() ? QOpcUaEndpointDescription() : endpoints.first();
}

/*!
 * \brief Formats supported authentication token modes for logging and display.
 */
QString OpcUaService::endpointAuthModesToString(const QOpcUaEndpointDescription &ep)
{
    QStringList parts;
    for (const auto &t : ep.userIdentityTokens()) {
        switch (t.tokenType()) {
        case QOpcUaUserTokenPolicy::TokenType::Anonymous: parts << QStringLiteral("Anonymous"); break;
        case QOpcUaUserTokenPolicy::TokenType::Username: parts << QStringLiteral("Username"); break;
        case QOpcUaUserTokenPolicy::TokenType::Certificate: parts << QStringLiteral("Certificate"); break;
        case QOpcUaUserTokenPolicy::TokenType::IssuedToken: parts << QStringLiteral("IssuedToken"); break;
        default: parts << QStringLiteral("Unknown"); break;
        }
    }
    parts.removeDuplicates();
    return parts.join(QStringLiteral(","));
}

/*!
 * \brief Rewrites an endpoint URL host/port to match the discovery URL.
 * Some servers advertise host names that are not reachable from the
 * current client. Preserving the selected discovery host keeps local direct
 * connections practical.
 */
QOpcUaEndpointDescription OpcUaService::patchEndpointForDiscoveryUrl(
    const QOpcUaEndpointDescription &ep,
    const QUrl &discoveryUrl) const
{
    if (!m_endpointUrlRewriteEnabled || !discoveryUrl.isValid())
        return ep;

    QOpcUaEndpointDescription patchedEndpoint = ep;
    QUrl endpointUrl(patchedEndpoint.endpointUrl());
    if (!endpointUrl.isValid())
        return ep;

    endpointUrl.setHost(discoveryUrl.host());
    if (discoveryUrl.port() > 0)
        endpointUrl.setPort(discoveryUrl.port());
    patchedEndpoint.setEndpointUrl(endpointUrl.toString());
    return patchedEndpoint;
}

/*!
 * \brief Clears cached endpoint selection state.
 */
void OpcUaService::invalidateEndpointCache()
{
    m_endpointCacheValid = false;
    m_endpointCacheDiscoveryUrl = QUrl();
    m_endpointCacheAuthType = m_authInfo.authenticationType();
    m_cachedEndpoints.clear();
}

/*!
 * \brief Creates and wires the QOpcUaClient if it does not already exist.
 * This is the client used for discovery, endpoint lookup, connect,
 * and browse operations.
 */
void OpcUaService::createClient()
{
    if (!isInObjectThread()) {
        QMetaObject::invokeMethod(this, &OpcUaService::createClient, Qt::BlockingQueuedConnection);
        return;
    }

    initialize();
    if (m_client || !m_provider)
        return;
    const QString backendToUse = !m_backend.isEmpty() ? m_backend : (m_availableBackends.isEmpty() ? QString() : m_availableBackends.first());
    if (backendToUse.isEmpty()) {
        qWarning() << "Cannot create OPC UA client because no backend is selected.";
        setLastError(QStringLiteral("No backend selected."));
        return;
    }

    qInfo() << "Creating QOpcUaClient for backend" << backendToUse
            << "in OpcUaThread.";
    m_client = m_provider->createClient(backendToUse, m_backendProperties);
    m_identityApplied = false;
    if (!m_client) {
        qCritical() << "Failed to create QOpcUaClient for backend" << backendToUse;
        setLastError(QStringLiteral("Failed to create QOpcUaClient for backend '%1'.").arg(backendToUse));
        return;
    }

    if (m_client->thread() != QThread::currentThread()) {
        qWarning() << "QOpcUaClient was created with unexpected thread affinity. Keeping explicit lifetime management.";
    }

    qInfo() << "QOpcUaClient created for backend" << backendToUse;
    connect(m_client, &QOpcUaClient::connected, this, &OpcUaService::onClientConnected, Qt::QueuedConnection);
    connect(m_client, &QOpcUaClient::disconnected, this, &OpcUaService::onClientDisconnected, Qt::QueuedConnection);
    connect(m_client, &QOpcUaClient::stateChanged, this, &OpcUaService::onClientStateChanged, Qt::QueuedConnection);
    connect(m_client, &QOpcUaClient::errorChanged, this, &OpcUaService::onClientErrorChanged, Qt::QueuedConnection);
    // QOpcUaClient waits for connectError handlers to return. Handle the
    // temporary QOpcUaErrorState synchronously and never keep its pointer.
    connect(m_client,
            &QOpcUaClient::connectError,
            this,
            &OpcUaService::onConnectError,
            Qt::DirectConnection);
    connect(m_client, &QOpcUaClient::findServersFinished, this, &OpcUaService::findServersComplete, Qt::QueuedConnection);
    connect(m_client, &QOpcUaClient::endpointsRequestFinished, this, &OpcUaService::getEndpointsComplete, Qt::QueuedConnection);
    connect(m_client,
            &QOpcUaClient::passwordForPrivateKeyRequired,
            this,
            [this](const QString &keyFilePath, QString *password, bool previousTryWasInvalid) {
                if (!password)
                    return;
                QString errorText;
                if (previousTryWasInvalid) {
                    errorText = QStringLiteral("The password for private key %1 is invalid.")
                                    .arg(keyFilePath);
                    password->clear();
                } else {
                    *password = m_certificatePrivateKeyPassword;
                    if (password->isEmpty()) {
                        errorText = QStringLiteral(
                            "Private key %1 is encrypted. Enter its password and retry.")
                                        .arg(keyFilePath);
                    }
                }

                if (!errorText.isEmpty()) {
                    const auto applyError = [this, errorText]() { setLastError(errorText); };
                    if (isInObjectThread())
                        applyError();
                    else
                        QMetaObject::invokeMethod(this, applyError, Qt::QueuedConnection);
                }
            },
            Qt::DirectConnection);
    queueClientSecurityConfiguration();
}

/*!
 * \brief Applies the asynchronous FindServers result.
 * Server descriptions are converted into display rows and matching
 * candidate URLs. Candidate URLs keep the host that answered the request,
 * because remote servers often advertise a host name the client cannot
 * resolve. Stale callbacks are ignored, and failed or empty results
 * leave the server list empty so endpoint lookup stays disabled.
 */
void OpcUaService::findServersComplete(const QList<QOpcUaApplicationDescription> &servers, QOpcUa::UaStatusCode statusCode, const QUrl &requestUrl)
{
    qInfo() << "OpcUaService findServersComplete."
            << "status:" << QOpcUa::statusToString(statusCode)
            << "server count:" << servers.size()
            << "request URL:" << requestUrl;
    const QUrl effectiveRequestUrl = requestUrl.isValid() ? requestUrl : m_lastFindServersRequestUrl;
    if (!m_findServersRequestPending) {
        qWarning() << "Ignoring late FindServers result after request completion or timeout."
                   << "request URL:" << requestUrl;
        return;
    }
    if (requestUrl.isValid() && requestUrl != m_lastFindServersRequestUrl) {
        qWarning() << "Ignoring stale FindServers result."
                   << "request URL:" << requestUrl
                   << "last request URL:" << m_lastFindServersRequestUrl;
        return;
    }
    m_findServersRequestPending = false;
    if (m_findServersTimeoutTimer)
        m_findServersTimeoutTimer->stop();
    setOperationState(OperationState::Idle);

    if (statusCode != QOpcUa::UaStatusCode::Good) {
        setLastError(QStringLiteral("FindServers failed: %1%2")
                         .arg(QOpcUa::statusToString(statusCode),
                              hostNameResolutionHint(effectiveRequestUrl)));
        return;
    }

    if (servers.isEmpty()) {
        setLastError(QStringLiteral("FindServers returned 0 servers for %1.")
                         .arg(effectiveRequestUrl.toString()));
        return;
    }

    m_lastFindServersRequestUrl = effectiveRequestUrl;
    const QMetaEnum typeEnum = QMetaEnum::fromType<QOpcUaApplicationDescription::ApplicationType>();
    QStringList display;
    QList<QOpcUaApplicationDescription> discoveredServers;
    QStringList discoveredCandidateUrls;
    for (const auto &server : servers) {
        // Servers advertise their own host name, which remote clients often cannot
        // resolve. Keep using the host that answered FindServers instead.
        QStringList validUrls;
        QStringList advertisedElsewhere;
        for (const auto &u : server.discoveryUrls()) {
            const QUrl normalized = normalizeDiscoveryUrl(u);
            if (!normalized.isValid())
                continue;
            const QUrl reachable = OpcUaEndpointAddress::reachableUrl(normalized, effectiveRequestUrl);
            if (reachable != normalized)
                advertisedElsewhere << normalized.toString();
            if (!validUrls.contains(reachable.toString()))
                validUrls << reachable.toString();
        }
        const QString appName = server.applicationName().text().trimmed();
        const QString appUri = server.applicationUri().trimmed();
        const QString appType = QString::fromLatin1(typeEnum.valueToKey(int(server.applicationType())));
        const QString primaryUrl = !validUrls.isEmpty() ? validUrls.first() : effectiveRequestUrl.toString();
        QString line = QStringLiteral("%1 | %2 | %3").arg(appName.isEmpty() ? QStringLiteral("<no applicationName>") : appName, primaryUrl.isEmpty() ? QStringLiteral("<no discovery URL>") : primaryUrl, appType.isEmpty() ? QStringLiteral("<unknown type>") : appType);
        if (appUri.isEmpty())
            line += QStringLiteral(" | appUri:<empty>");
        else
            line += QStringLiteral(" | appUri:%1").arg(appUri);
        if (validUrls.isEmpty())
            line += QStringLiteral(" | discoveryUrls:<empty, fallback=requestUrl>");
        if (!advertisedElsewhere.isEmpty())
            line += QStringLiteral(" | advertised:%1").arg(advertisedElsewhere.join(QLatin1Char(',')));
        display << line;
        discoveredServers.push_back(server);
        discoveredCandidateUrls << primaryUrl;
        qInfo() << "OpcUaService discovered server."
                << "application name:" << appName
                << "application URI:" << appUri
                << "application type:" << appType
                << "discovery URLs:" << server.discoveryUrls();
    }

    m_serverDescriptions = discoveredServers;
    m_serverCandidateUrls = discoveredCandidateUrls;
    m_servers = display;
    emit serversChanged(m_servers);
}

/*!
 * \brief Applies the asynchronous GetEndpoints result.
 * The endpoint list is patched, sorted by the current authentication
 * preference, cached, and exposed as display text for QML.
 */
void OpcUaService::getEndpointsComplete(const QList<QOpcUaEndpointDescription> &endpoints,
                                        QOpcUa::UaStatusCode statusCode,
                                        const QUrl &requestUrl)
{
    qInfo() << "OpcUaService getEndpointsComplete."
            << "status:" << QOpcUa::statusToString(statusCode)
            << "endpoint count:" << endpoints.size()
            << "request URL:" << requestUrl;

    if (!m_endpointsRequestPending) {
        qWarning() << "Ignoring late GetEndpoints result after request completion or timeout."
                   << "request URL:" << requestUrl;
        return;
    }

    if (requestUrl != m_lastEndpointsRequestUrl) {
        qWarning() << "Ignoring stale GetEndpoints result."
                   << "request URL:" << requestUrl
                   << "last request URL:" << m_lastEndpointsRequestUrl;
        return;
    }

    m_endpointsRequestPending = false;
    if (m_endpointsTimeoutTimer)
        m_endpointsTimeoutTimer->stop();
    setOperationState(OperationState::Idle);

    m_endpointList.clear();
    if (!m_endpointsDisplay.isEmpty()) {
        m_endpointsDisplay.clear();
        emit endpointsChanged(m_endpointsDisplay);
        emit endpointDescriptionsChanged(m_endpointList);
    }
    if (statusCode != QOpcUa::UaStatusCode::Good) {
        setLastError(QStringLiteral("GetEndpoints failed: %1%2")
                         .arg(QOpcUa::statusToString(statusCode),
                              hostNameResolutionHint(requestUrl)));
        return;
    }
    if (endpoints.isEmpty()) {
        setLastError(QStringLiteral("GetEndpoints returned 0 endpoints for %1")
                         .arg(requestUrl.toString()));
        return;
    }

    // Endpoints advertised under the server's own host name are moved to the host
    // that answered GetEndpoints, so connecting does not depend on name resolution.
    QList<QOpcUaEndpointDescription> displayEndpoints;
    displayEndpoints.reserve(endpoints.size());
    for (const auto &endpoint : OpcUaEndpointAddress::reachableEndpoints(endpoints, requestUrl))
        displayEndpoints << patchEndpointForDiscoveryUrl(endpoint, requestUrl);

    std::stable_sort(displayEndpoints.begin(),
                     displayEndpoints.end(),
                     [this](const QOpcUaEndpointDescription &left,
                            const QOpcUaEndpointDescription &right) {
                         const bool leftPreferred = endpointIsNoSecurity(left)
                             && endpointSupportsAuth(left);
                         const bool rightPreferred = endpointIsNoSecurity(right)
                             && endpointSupportsAuth(right);
                         if (leftPreferred != rightPreferred)
                             return leftPreferred > rightPreferred;
                         const bool leftSupported = endpointSupportsAuth(left);
                         const bool rightSupported = endpointSupportsAuth(right);
                         if (leftSupported != rightSupported)
                             return leftSupported > rightSupported;
                         return left.endpointUrl() < right.endpointUrl();
                     });

    m_endpointList = displayEndpoints;
    m_cachedEndpoints = endpoints;
    m_endpointCacheValid = true;
    m_endpointCacheDiscoveryUrl = requestUrl;
    m_endpointCacheAuthType = m_authInfo.authenticationType();

    const QMetaEnum modeEnum =
        QMetaEnum::fromType<QOpcUaEndpointDescription::MessageSecurityMode>();
    for (const auto &endpoint : m_endpointList) {
        const QString mode = QString::fromLatin1(
            modeEnum.valueToKey(int(endpoint.securityMode())));
        const QString auth = endpointAuthModesToString(endpoint);
        m_endpointsDisplay.push_back(
            QStringLiteral("%1 | %2 | %3 | auth:%4")
                .arg(endpoint.endpointUrl(),
                     endpoint.securityPolicy(),
                     mode,
                     auth.isEmpty() ? QStringLiteral("<none>") : auth));
    }

    emit endpointsChanged(m_endpointsDisplay);
    emit endpointDescriptionsChanged(m_endpointList);
}

/*!
 * \brief Handles successful session connection.
 */
void OpcUaService::onClientConnected()
{
    qInfo() << "OpcUaService client connected.";
    m_clientConnected = true;
    setOperationState(OperationState::Idle);
    setLastError(QString());
    emit connectedChanged(m_clientConnected);
    connect(m_client,
            &QOpcUaClient::namespaceArrayUpdated,
            this,
            &OpcUaService::namespacesArrayUpdated,
            Qt::UniqueConnection);
    m_client->updateNamespaceArray();
}

/*!
 * \brief Handles session disconnection and clears protocol helpers.
 */
void OpcUaService::onClientDisconnected()
{
    qInfo() << "OpcUaService client disconnected.";
    m_clientConnected = false;
    setOperationState(OperationState::Idle);
    emit connectedChanged(m_clientConnected);
    clearMonitoredNodes();
    if (m_client) {
        disconnect(m_client,
                   &QOpcUaClient::namespaceArrayUpdated,
                   this,
                   &OpcUaService::namespacesArrayUpdated);
    }
    m_genericStructHandler.reset();
    if (m_structReader)
        m_structReader->deleteLater();
    m_lastStructuredNodeId.clear();
    m_lastStructuredRequestId = 0;
}

/*!
 * \brief Logs client state changes.
 */
void OpcUaService::onClientStateChanged(QOpcUaClient::ClientState state)
{
    qInfo() << "OpcUaService client state changed:" << int(state);
    emit clientStateChanged(int(state));

    switch (state) {
    case QOpcUaClient::ClientState::Connecting:
        setOperationState(OperationState::Connecting);
        break;
    case QOpcUaClient::ClientState::Closing:
        setOperationState(OperationState::Disconnecting);
        break;
    case QOpcUaClient::ClientState::Connected:
    case QOpcUaClient::ClientState::Disconnected:
        setOperationState(OperationState::Idle);
        break;
    }
}

/*!
 * \brief Converts client error changes into user-visible error text.
 */
void OpcUaService::onClientErrorChanged(QOpcUaClient::ClientError error)
{
    qInfo() << "OpcUaService client error changed:" << int(error);
    if (error == QOpcUaClient::ClientError::NoError)
        return;

    setOperationState(OperationState::Idle);
    setLastError(QStringLiteral("ClientError: %1").arg(int(error)));
}

/*!
 * \brief Converts connect errors into user-visible error text.
 */
void OpcUaService::onConnectError(QOpcUaErrorState *errorState)
{
    if (!errorState)
        return;

    qWarning() << "OpcUaService connect error."
               << "status:" << QOpcUa::statusToString(errorState->errorCode())
               << "connection step:" << int(errorState->connectionStep())
               << "client side:" << errorState->isClientSideError();

    // Security errors are intentionally not ignored. Trust is established by
    // placing the server DER certificate in pki/trusted/certs and reconnecting.
    const QString trustHint = errorState->connectionStep()
            == QOpcUaErrorState::ConnectionStep::CertificateValidation
        ? QStringLiteral(" Add the verified server certificate to %1/trusted/certs and retry.")
              .arg(m_pkiBaseDirectory)
        : QString();

    const QString errorText = QStringLiteral("Connect error (%1, step %2, %3).%4")
                                  .arg(QOpcUa::statusToString(errorState->errorCode()))
                                  .arg(int(errorState->connectionStep()))
                                  .arg(errorState->isClientSideError()
                                           ? QStringLiteral("client")
                                           : QStringLiteral("server"),
                                       trustHint);

    const auto applyError = [this, errorText]() {
        setOperationState(OperationState::Idle);
        setLastError(errorText);
    };
    if (isInObjectThread())
        applyError();
    else
        QMetaObject::invokeMethod(this, applyError, Qt::QueuedConnection);
}

/*!
 * \brief Handles a FindServers request that did not complete in time.
 */
void OpcUaService::handleFindServersTimeout()
{
    if (!m_findServersRequestPending)
        return;

    m_findServersRequestPending = false;
    setOperationState(OperationState::Idle);
    qWarning() << "FindServers timeout."
               << "url:" << m_lastFindServersRequestUrl
               << "timeout ms:" << m_findServersRequestTimeoutMs;
    setLastError(QStringLiteral("FindServers timeout for %1.")
                     .arg(m_lastFindServersRequestUrl.toString()));
}

/*!
 * \brief Handles a GetEndpoints request that did not complete in time.
 */
void OpcUaService::handleEndpointsTimeout()
{
    if (!m_endpointsRequestPending)
        return;

    m_endpointsRequestPending = false;
    setOperationState(OperationState::Idle);
    qWarning() << "GetEndpoints timeout."
               << "url:" << m_lastEndpointsRequestUrl
               << "timeout ms:" << m_endpointsRequestTimeoutMs;
    setLastError(QStringLiteral("GetEndpoints timeout for %1.")
                     .arg(m_lastEndpointsRequestUrl.toString()));
}

/*!
 * \brief Initializes support for custom structured OPC UA types after connect.
 */
void OpcUaService::namespacesArrayUpdated(const QStringList &namespaceArray)
{
    if (!m_client || namespaceArray.isEmpty())
        return;
    qCDebug(lcOpcUaStruct) << "namespaceArray received, count:" << namespaceArray.size()
                           << "- constructing QOpcUaGenericStructHandler and initializing.";
    disconnect(m_client, &QOpcUaClient::namespaceArrayUpdated, this, &OpcUaService::namespacesArrayUpdated);
    m_genericStructHandler.reset(new QOpcUaGenericStructHandler(m_client));
    connect(m_genericStructHandler.get(), &QOpcUaGenericStructHandler::initializedChanged, this, &OpcUaService::handleGenericStructHandlerInitFinished);
    m_genericStructHandler->initialize();
}

/*!
 * \brief Reports generic structure handler initialization failure.
 */
void OpcUaService::handleGenericStructHandlerInitFinished(bool success)
{
    qCDebug(lcOpcUaStruct) << "GenericStructHandler init finished, success:" << success
                           << "initialized:"
                           << (m_genericStructHandler && m_genericStructHandler->initialized());
    if (!success) {
        setLastError(QStringLiteral("GenericStructHandler initialization failed."));
        return;
    }

    // The handler is now ready. Re-decode the currently selected node so a structure
    // selected before initialization completed is populated without a manual refresh.
    if (m_clientConnected && !m_lastStructuredNodeId.isEmpty()) {
        qCDebug(lcOpcUaStruct) << "Re-decoding last structured node after handler init:"
                               << m_lastStructuredNodeId;
        readStructuredValue(m_lastStructuredNodeId, m_lastStructuredRequestId);
    }
}
