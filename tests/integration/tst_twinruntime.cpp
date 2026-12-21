// Integration test of the static twin: an in-process open62541 server shaped
// like a CODESYS PLC (own reference and object types, a structure whose value
// is an ExtensionObject body with a 2-byte enumeration, members in declaration
// order, an abstract variable TypeDefinition, GUID and opaque NodeIds) is
// captured with the CLI, served by OpcUaServerRuntime from a twin project, and
// read and written through a Qt OPC UA client.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#include <QOpcUaBrowseRequest>
#include <QOpcUaClient>
#include <QOpcUaEndpointDescription>
#include <QOpcUaExtensionObject>
#include <QOpcUaMultiDimensionalArray>
#include <QOpcUaNode>
#include <QOpcUaProvider>
#include <QOpcUaReferenceDescription>

#include <open62541/client.h>
#include <open62541/client_config_default.h>
#include <open62541/plugin/log_stdout.h>
#include <open62541/server.h>
#include <open62541/server_config_default.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

#include "plcfixture.h"
#include "serverproject/serverprojectdata.h"
#include "serverproject/serverprojectserializer.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif
#ifndef OPCUA_CLI_PATH
#define OPCUA_CLI_PATH ""
#endif

using namespace ServerProject;

namespace {

constexpr UA_UInt16 kFixturePort = 48451;
constexpr quint16 kTwinPort = 48452;
constexpr quint16 kOldTwinPort = 48453;
constexpr quint16 kSupertypeTwinPort = 48455;
constexpr quint16 kInconsistentTwinPort = 48456;
constexpr quint16 kChangedTwinPort = 48457;
constexpr UA_UInt32 kMaxNodesPerRead = 77;

/*!
 * \internal
 * \brief Returns the ExtensionObject with \a encodingId and \a body.
 */
QOpcUaExtensionObject extensionObject(const QString &encodingId, const QByteArray &body)
{
    QOpcUaExtensionObject object;
    object.setEncodingTypeId(encodingId);
    object.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    object.setEncodedBody(body);
    return object;
}

/*!
 * \internal
 * \brief Returns four ST_Inner values as an array with \a dimensions.
 * \param values iValue of the elements, row by row.
 * \param dimensions ArrayDimensions of the array.
 */
QVariant cellsValue(const QList<qint16> &values, const QList<quint32> &dimensions)
{
    QVariantList elements;
    for (const qint16 value : values) {
        elements.append(QVariant::fromValue(extensionObject(
            kInnerEncoding, QByteArray(1, char(value)) + QByteArray(1, '\0'))));
    }
    return QVariant::fromValue(QOpcUaMultiDimensionalArray(elements, dimensions));
}

} // namespace

/*! Verifies a static twin served by OpcUaServerRuntime against its source server. */
class TwinRuntimeTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    /*! The twin's NamespaceArray equals the source's. */
    void namespaceArrayMatches();
    /*! NodeIds of all kinds, reference types and TypeDefinitions are the source's. */
    void nodeIdsAndReferencesMatch();
    /*! A structure read whole returns the source's body and encoding. */
    void wholeReadEqualsSourceBody();
    /*! A whole-structure write updates the members. */
    void wholeWriteUpdatesMembers();
    /*! A member write shows in the next whole read. */
    void memberWriteVisibleInWholeRead();
    /*! A body that does not fit the layout is rejected and changes nothing. */
    void rejectsBadStructureBody();
    /*! A read-only variable refuses writes. */
    void readOnlyRejectsWrite();
    /*! A value of the wrong type is rejected. */
    void wrongTypeRejected();
    /*! An Int32 is accepted for an enumeration variable, as on the PLC. */
    void enumWriteAccepted();
    /*! The source's OperationLimits apply to the twin. */
    void operationLimitsApplied();
    /*! The runtime reports the twin and its simplifications. */
    void reportListsSimplifications();
    /*! A snapshot without twin facts still runs; structures are served by field only. */
    void buildsFromOldSnapshot();

    /*! Empty strings stay empty (not null), alone and inside a structure body. */
    void emptyStringsStayEmpty();
    /*! An ancestor with an abstract TypeDefinition is built with that type. */
    void ancestorsMatch();
    /*! An array of structures reads as one ExtensionObject per element node. */
    void arrayOfStructuresWholeRead();
    /*! A structure with a two-dimensional array of structures reads as one body. */
    void gridWholeRead();
    /*! A two-dimensional array of structures reads with its dimensions. */
    void multiDimensionalArrayRead();
    /*! Writing the structure updates every element of its two-dimensional array. */
    void gridWholeWrite();
    /*! Writing the two-dimensional array updates its elements. */
    void multiDimensionalArrayWrite();
    /*! An array with other dimensions is rejected and changes nothing. */
    void wrongDimensionsRejected();
    /*! An array of which an element node is missing is served by field; the twin starts. */
    void missingGridElementServedByField();

    /*! The type dictionary is published byte for byte, with its descriptions. */
    void dictionaryServedVerbatim();
    /*! The type dictionary cannot be written, as on the source. */
    void dictionaryIsReadOnly();
    /*! The report counts the dictionaries, descriptions and references. */
    void reportListsDictionary();
    /*! A dictionary that is also among the captured nodes is built once, with its value. */
    void dictionaryCapturedTwice_data();
    void dictionaryCapturedTwice();
    /*! A description of an encoding the twin does not have leaves no dangling reference. */
    void danglingDescription();

    /*! A write of an array of structures with one bad element changes nothing. */
    void partialArrayWriteRejected();
    /*! A body whose array member has another length than the layout is rejected. */
    void wrongArrayLengthRejected();
    /*! A body with another encoding id is rejected. */
    void rejectsWrongEncoding();
    /*! A snapshot NodeId that cannot be parsed stops the twin instead of inventing an id. */
    void invalidNodeIdStopsTwin();
    /*!
        A type whose captured supertype open62541 rejects (a CODESYS ObjectType
        below the Enumeration DataType) is created below its standard base type
        and reported, instead of stopping the twin.
    */
    void rejectedSupertypeFallsBack();
    /*!
        A value that does not match its own DataType and ValueRank (a CODESYS
        property: UInt32 with ValueRank 0 holding a scalar) is served as captured
        instead of stopping the twin.
    */
    void inconsistentValueServedAsCaptured();

    /*!
        A snapshot of the twin differs from the source snapshot only by listed
        simplifications (the M3 acceptance check).
    */
    void twinSnapshotDiffsOnlyBySimplifications();
    /*! Children are served in the source's browse order, also in pages of BrowseNext. */
    void servesChildrenInBrowseOrder();

    void cleanupTestCase();

private:
    /*! Starts the runtime with \a project on \a port; collects its TWIN lines. */
    bool startRuntime(QProcess &process, const QString &projectPath, quint16 port,
                      QStringList *twinLines);
    /*! Connects a new client to \a port anonymously. */
    std::unique_ptr<QOpcUaClient> connectTo(quint16 port);
    /*! Reads the Value of \a nodeId through \a client. */
    QVariant readValue(QOpcUaClient *client, const QString &nodeId,
                       QOpcUa::UaStatusCode *status = nullptr);
    /*! Writes \a value as \a type to \a nodeId through \a client; returns the status. */
    QOpcUa::UaStatusCode writeValue(QOpcUaClient *client, const QString &nodeId,
                                    const QVariant &value, QOpcUa::Types type);
    /*! Returns the targets of the \a referenceTypeId references of \a nodeId, subtypes included. */
    QStringList browseTargets(QOpcUaClient *client, const QString &nodeId,
                              const QString &referenceTypeId);
    /*!
        Browses the Object and Variable children of \a nodeId on \a port with
        \a maxReferences per Browse/BrowseNext page; returns the targets in the
        order received, or an empty list on failure.
    */
    static QStringList browseInPages(quint16 port, const QString &nodeId, quint32 maxReferences);
    /*! Returns the document of the fixture's snapshot. */
    QJsonObject snapshotDocument() const;
    /*!
        Serves the snapshot \a document on kChangedTwinPort, calls \a check with a
        connected client and stops the twin; returns whether the twin was ready.
    */
    bool withTwinOf(const QJsonObject &document, const std::function<void(QOpcUaClient *)> &check,
                    QStringList *twinLines = nullptr);
    /*! Writes the twin project for \a snapshot to \a path. */
    static bool writeProject(const QString &path, const QString &snapshot, quint16 port);

    PlcFixture m_fixture{kFixturePort, kMaxNodesPerRead};
    QTemporaryDir m_dir;
    QOpcUaProvider m_provider;
    QProcess m_twin;
    QStringList m_twinLines;
    QString m_snapshot;
    std::unique_ptr<QOpcUaClient> m_client;
};

bool TwinRuntimeTest::writeProject(const QString &path, const QString &snapshot, quint16 port)
{
    ProjectData project;
    project.displayName = QStringLiteral("Twin");
    project.server.endpoint.port = port;
    project.twin.snapshotPath = snapshot;
    project.security.allowAnonymous = true;
    return Serializer::save(path, project).ok;
}

bool TwinRuntimeTest::startRuntime(QProcess &process, const QString &projectPath, quint16 port,
                                   QStringList *twinLines)
{
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH),
                  {QStringLiteral("--project"), projectPath, QStringLiteral("--port"),
                   QString::number(port), QStringLiteral("--pki"),
                   m_dir.filePath(QStringLiteral("pki-%1").arg(port))});
    if (!process.waitForStarted(5000))
        return false;
    QByteArray output;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 30000) {
        if (process.waitForReadyRead(1000))
            output += process.readAll();
        if (output.contains("READY endpoint=")) {
            for (const QByteArray &line : output.split('\n')) {
                if (line.startsWith("TWIN "))
                    twinLines->append(QString::fromUtf8(line.trimmed()));
            }
            return true;
        }
        if (process.state() == QProcess::NotRunning)
            break;
    }
    qWarning("runtime output: %s", output.constData());
    return false;
}

QStringList TwinRuntimeTest::browseTargets(QOpcUaClient *client, const QString &nodeId,
                                           const QString &referenceTypeId)
{
    std::unique_ptr<QOpcUaNode> node(client->node(nodeId));
    QSignalSpy spy(node.get(), &QOpcUaNode::browseFinished);
    QOpcUaBrowseRequest request;
    request.setReferenceTypeId(referenceTypeId);
    request.setIncludeSubtypes(true);
    node->browse(request);
    if (!spy.wait(5000))
        return {};
    QStringList targets;
    for (const auto &reference :
         spy.takeFirst().at(0).value<QList<QOpcUaReferenceDescription>>())
        targets.append(reference.targetNodeId().nodeId());
    return targets;
}

QStringList TwinRuntimeTest::browseInPages(quint16 port, const QString &nodeId, quint32 maxReferences)
{
    UA_Client *client = UA_Client_new();
    UA_ClientConfig_setDefault(UA_Client_getConfig(client));
    const QByteArray url = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(port).toUtf8();
    if (UA_Client_connect(client, url.constData()) != UA_STATUSCODE_GOOD) {
        UA_Client_delete(client);
        return {};
    }
    const QByteArray id = nodeId.toUtf8();
    UA_BrowseDescription description;
    UA_BrowseDescription_init(&description);
    UA_NodeId_parse(&description.nodeId, UA_STRING(const_cast<char *>(id.constData())));
    description.browseDirection = UA_BROWSEDIRECTION_FORWARD;
    description.referenceTypeId = UA_NODEID_NUMERIC(0, UA_NS0ID_HIERARCHICALREFERENCES);
    description.includeSubtypes = true;
    description.nodeClassMask = UA_NODECLASS_OBJECT | UA_NODECLASS_VARIABLE;
    description.resultMask = UA_BROWSERESULTMASK_ALL;
    UA_BrowseRequest request;
    UA_BrowseRequest_init(&request);
    request.requestedMaxReferencesPerNode = maxReferences;
    request.nodesToBrowse = &description;
    request.nodesToBrowseSize = 1;

    QStringList targets;
    UA_ByteString continuation = UA_BYTESTRING_NULL;
    bool ok = true;
    // Appends the targets of one page and keeps its continuation point.
    const auto collect = [&](const UA_BrowseResult &result) {
        if (result.statusCode != UA_STATUSCODE_GOOD) {
            ok = false;
            return;
        }
        for (size_t i = 0; i < result.referencesSize; ++i) {
            UA_String printed = UA_STRING_NULL;
            UA_NodeId_print(&result.references[i].nodeId.nodeId, &printed);
            targets.append(QString::fromUtf8(reinterpret_cast<const char *>(printed.data),
                                              qsizetype(printed.length)));
            UA_String_clear(&printed);
        }
        UA_ByteString_clear(&continuation);
        UA_ByteString_copy(&result.continuationPoint, &continuation);
    };
    UA_BrowseResponse response = UA_Client_Service_browse(client, request);
    if (response.resultsSize == 1)
        collect(response.results[0]);
    else
        ok = false;
    UA_BrowseResponse_clear(&response);
    for (int page = 0; ok && continuation.length > 0 && page < 1000; ++page) {
        UA_BrowseNextRequest next;
        UA_BrowseNextRequest_init(&next);
        next.continuationPoints = &continuation;
        next.continuationPointsSize = 1;
        UA_BrowseNextResponse nextResponse = UA_Client_Service_browseNext(client, next);
        if (nextResponse.resultsSize == 1)
            collect(nextResponse.results[0]);
        else
            ok = false;
        UA_BrowseNextResponse_clear(&nextResponse);
    }
    UA_ByteString_clear(&continuation);
    UA_NodeId_clear(&description.nodeId);
    UA_Client_disconnect(client);
    UA_Client_delete(client);
    return ok ? targets : QStringList();
}

QJsonObject TwinRuntimeTest::snapshotDocument() const
{
    QFile file(m_snapshot);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool TwinRuntimeTest::withTwinOf(const QJsonObject &document,
                                 const std::function<void(QOpcUaClient *)> &check,
                                 QStringList *twinLines)
{
    const QString snapshot = m_dir.filePath(QStringLiteral("changed.uasnapshot.json"));
    const QString project = m_dir.filePath(QStringLiteral("changed.uaserver"));
    QFile out(snapshot);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    out.write(QJsonDocument(document).toJson());
    out.close();
    QProcess runtime;
    QStringList lines;
    if (!writeProject(project, snapshot, kChangedTwinPort)
        || !startRuntime(runtime, project, kChangedTwinPort, &lines))
        return false;
    if (twinLines)
        *twinLines = lines;
    std::unique_ptr<QOpcUaClient> client = connectTo(kChangedTwinPort);
    if (client) {
        check(client.get());
        client->disconnectFromEndpoint();
    }
    runtime.write("STOP\n");
    runtime.closeWriteChannel();
    if (!runtime.waitForFinished(5000)) {
        runtime.kill();
        runtime.waitForFinished(5000);
    }
    return client != nullptr;
}

std::unique_ptr<QOpcUaClient> TwinRuntimeTest::connectTo(quint16 port)
{
    std::unique_ptr<QOpcUaClient> client(m_provider.createClient(QStringLiteral("open62541")));
    if (!client)
        return {};
    QSignalSpy endpointsSpy(client.get(), &QOpcUaClient::endpointsRequestFinished);
    client->requestEndpoints(QUrl(QStringLiteral("opc.tcp://127.0.0.1:%1").arg(port)));
    if (!endpointsSpy.wait(10000))
        return {};
    const auto endpoints = endpointsSpy.takeFirst().at(0).value<QList<QOpcUaEndpointDescription>>();
    if (endpoints.isEmpty())
        return {};
    QSignalSpy connectedSpy(client.get(), &QOpcUaClient::connected);
    client->connectToEndpoint(endpoints.first());
    if (!connectedSpy.wait(10000))
        return {};
    QSignalSpy namespacesSpy(client.get(), &QOpcUaClient::namespaceArrayUpdated);
    client->updateNamespaceArray();
    if (client->namespaceArray().isEmpty() && !namespacesSpy.wait(5000))
        return {};
    return client;
}

QVariant TwinRuntimeTest::readValue(QOpcUaClient *client, const QString &nodeId,
                                    QOpcUa::UaStatusCode *status)
{
    std::unique_ptr<QOpcUaNode> node(client->node(nodeId));
    if (!node)
        return {};
    QSignalSpy spy(node.get(), &QOpcUaNode::attributeRead);
    node->readAttributes(QOpcUa::NodeAttribute::Value);
    if (!spy.wait(5000))
        return {};
    if (status)
        *status = node->attributeError(QOpcUa::NodeAttribute::Value);
    return node->attribute(QOpcUa::NodeAttribute::Value);
}

QOpcUa::UaStatusCode TwinRuntimeTest::writeValue(QOpcUaClient *client, const QString &nodeId,
                                                 const QVariant &value, QOpcUa::Types type)
{
    std::unique_ptr<QOpcUaNode> node(client->node(nodeId));
    if (!node)
        return QOpcUa::UaStatusCode::BadNodeIdInvalid;
    QSignalSpy spy(node.get(), &QOpcUaNode::attributeWritten);
    node->writeValueAttribute(value, type);
    if (!spy.wait(5000))
        return QOpcUa::UaStatusCode::BadTimeout;
    return spy.takeFirst().at(1).value<QOpcUa::UaStatusCode>();
}

void TwinRuntimeTest::initTestCase()
{
    if (!QFileInfo::exists(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH))
        || !QFileInfo::exists(QStringLiteral(OPCUA_CLI_PATH))
        || !m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("runtime, CLI or open62541 client backend not available");
    QVERIFY(m_dir.isValid());
    m_fixture.setGrid(true);
    m_fixture.setTypeDictionary(true);
    QVERIFY2(m_fixture.start(), "fixture server failed to start");

    m_snapshot = m_dir.filePath(QStringLiteral("plc.uasnapshot.json"));
    QProcess cli;
    cli.start(QStringLiteral(OPCUA_CLI_PATH),
              {QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
               QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kFixturePort), QStringLiteral("--scope"),
               QStringLiteral("node"), QStringLiteral("--node"), kRoot, QStringLiteral("--values"),
               QStringLiteral("--output"), m_snapshot});
    QVERIFY(cli.waitForFinished(120000));
    QVERIFY2(cli.exitCode() == 0, cli.readAllStandardOutput().constData());

    const QString project = m_dir.filePath(QStringLiteral("twin.uaserver"));
    QVERIFY(writeProject(project, m_snapshot, kTwinPort));
    QVERIFY2(startRuntime(m_twin, project, kTwinPort, &m_twinLines), "twin runtime not ready");
    m_client = connectTo(kTwinPort);
    QVERIFY(m_client);
}

void TwinRuntimeTest::namespaceArrayMatches()
{
    QCOMPARE(m_client->namespaceArray(),
             (QStringList{QStringLiteral("http://opcfoundation.org/UA/"),
                          QStringLiteral("urn:fixture:app"), QStringLiteral("urn:fixture:types"),
                          QStringLiteral("urn:fixture:vars")}));
}

void TwinRuntimeTest::nodeIdsAndReferencesMatch()
{
    std::unique_ptr<QOpcUaNode> root(m_client->node(kRoot));
    QSignalSpy spy(root.get(), &QOpcUaNode::browseFinished);
    root->browseChildren(QOpcUa::ReferenceTypeId::HierarchicalReferences,
                         QOpcUa::NodeClass::Variable);
    QVERIFY(spy.wait(5000));
    const auto references = spy.takeFirst().at(0).value<QList<QOpcUaReferenceDescription>>();
    QStringList ids;
    for (const QOpcUaReferenceDescription &reference : references) {
        ids.append(reference.targetNodeId().nodeId());
        if (reference.targetNodeId().nodeId() == kPanel) {
            QCOMPARE(reference.refTypeId(), QStringLiteral("ns=2;i=4004"));
            QCOMPARE(reference.typeDefinition().nodeId(), QStringLiteral("ns=0;i=62"));
        }
    }
    QVERIFY(ids.contains(kPanel));
    QVERIFY(ids.contains(kCount));
    QVERIFY(ids.contains(QOpcUa::nodeIdFromGuid(3, kGuid)));
    QVERIFY(ids.contains(QOpcUa::nodeIdFromByteString(3, QByteArray("opaque-id"))));

    std::unique_ptr<QOpcUaNode> panel(m_client->node(kPanel));
    QSignalSpy readSpy(panel.get(), &QOpcUaNode::attributeRead);
    panel->readAttributes(QOpcUa::NodeAttribute::DataType);
    QVERIFY(readSpy.wait(5000));
    QCOMPARE(panel->attribute(QOpcUa::NodeAttribute::DataType).toString(),
             QStringLiteral("ns=2;i=3000"));
}

void TwinRuntimeTest::wholeReadEqualsSourceBody()
{
    QOpcUa::UaStatusCode status = QOpcUa::UaStatusCode::BadInternalError;
    const auto value = readValue(m_client.get(), kPanel, &status).value<QOpcUaExtensionObject>();
    QCOMPARE(status, QOpcUa::UaStatusCode::Good);
    QCOMPARE(value.encodingTypeId(), kPanelEncoding);
    QCOMPARE(value.encodedBody(), panelBody(true, 2, 7));
}

void TwinRuntimeTest::wholeWriteUpdatesMembers()
{
    QOpcUaExtensionObject object;
    object.setEncodingTypeId(kPanelEncoding);
    object.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    object.setEncodedBody(panelBody(false, 1, 9));
    QCOMPARE(writeValue(m_client.get(), kPanel, QVariant::fromValue(object),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(readValue(m_client.get(), kXOn).toBool(), false);
    QCOMPARE(readValue(m_client.get(), kEMode).toInt(), 1);
    QCOMPARE(readValue(m_client.get(), kInnerValue).toInt(), 9);
    QCOMPARE(readValue(m_client.get(), kPanel).value<QOpcUaExtensionObject>().encodedBody(),
             panelBody(false, 1, 9));
}

void TwinRuntimeTest::memberWriteVisibleInWholeRead()
{
    QCOMPARE(writeValue(m_client.get(), kXOn, true, QOpcUa::Types::Boolean),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(writeValue(m_client.get(), kInnerValue, 7, QOpcUa::Types::Int16),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(writeValue(m_client.get(), kEMode, 2, QOpcUa::Types::Int32),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(readValue(m_client.get(), kPanel).value<QOpcUaExtensionObject>().encodedBody(),
             panelBody(true, 2, 7));
}

void TwinRuntimeTest::rejectsBadStructureBody()
{
    QOpcUaExtensionObject object;
    object.setEncodingTypeId(kPanelEncoding);
    object.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    object.setEncodedBody(panelBody(false, 3, 3).left(10));
    const QOpcUa::UaStatusCode status = writeValue(m_client.get(), kPanel,
                                                   QVariant::fromValue(object),
                                                   QOpcUa::Types::ExtensionObject);
    QVERIFY2(QOpcUa::isSuccessStatus(status) == false, qPrintable(QOpcUa::statusToString(status)));
    QCOMPARE(readValue(m_client.get(), kXOn).toBool(), true);
    QCOMPARE(readValue(m_client.get(), kPanel).value<QOpcUaExtensionObject>().encodedBody(),
             panelBody(true, 2, 7));
}

void TwinRuntimeTest::readOnlyRejectsWrite()
{
    const QOpcUa::UaStatusCode status =
        writeValue(m_client.get(), kCount, 9, QOpcUa::Types::UInt16);
    QVERIFY2(status == QOpcUa::UaStatusCode::BadNotWritable
                 || status == QOpcUa::UaStatusCode::BadUserAccessDenied,
             qPrintable(QOpcUa::statusToString(status)));
    QCOMPARE(readValue(m_client.get(), kCount).toUInt(), 5u);
}

void TwinRuntimeTest::wrongTypeRejected()
{
    QCOMPARE(writeValue(m_client.get(), kXOn, QStringLiteral("yes"), QOpcUa::Types::String),
             QOpcUa::UaStatusCode::BadTypeMismatch);
}

void TwinRuntimeTest::enumWriteAccepted()
{
    QCOMPARE(writeValue(m_client.get(), kEMode, 3, QOpcUa::Types::Int32),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(readValue(m_client.get(), kEMode).toInt(), 3);
    QCOMPARE(writeValue(m_client.get(), kEMode, 2, QOpcUa::Types::Int32),
             QOpcUa::UaStatusCode::Good);
}

void TwinRuntimeTest::operationLimitsApplied()
{
    QCOMPARE(readValue(m_client.get(), QStringLiteral("ns=0;i=11705")).toUInt(), kMaxNodesPerRead);
}

void TwinRuntimeTest::reportListsSimplifications()
{
    const QString report = m_twinLines.join(QLatin1Char('\n'));
    // Every captured node has its browse position, so the order is reproduced.
    QVERIFY2(!report.contains(QStringLiteral("no captured browse index")), qPrintable(report));
    QVERIFY2(report.contains(QStringLiteral("whole")), qPrintable(report));
    // The 2-byte enumeration was fitted to the captured body.
    QVERIFY2(report.contains(QStringLiteral("ST_Panel (verified)")), qPrintable(report));
    QVERIFY2(report.contains(QStringLiteral("ST_Grid (verified)")), qPrintable(report));
}

void TwinRuntimeTest::buildsFromOldSnapshot()
{
    QFile file(m_snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    document.remove(QStringLiteral("ancestors"));
    document.remove(QStringLiteral("typeCatalog"));
    document.remove(QStringLiteral("typeDictionaries"));
    QJsonArray nodes;
    for (const QJsonValue &value : document.value(QStringLiteral("nodes")).toArray()) {
        QJsonObject node = value.toObject();
        node.remove(QStringLiteral("browseIndex"));
        nodes.append(node);
    }
    document.insert(QStringLiteral("nodes"), nodes);
    const QString oldSnapshot = m_dir.filePath(QStringLiteral("old.uasnapshot.json"));
    QFile out(oldSnapshot);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(QJsonDocument(document).toJson());
    out.close();

    const QString project = m_dir.filePath(QStringLiteral("old.uaserver"));
    QVERIFY(writeProject(project, oldSnapshot, kOldTwinPort));
    QProcess runtime;
    QStringList lines;
    QVERIFY2(startRuntime(runtime, project, kOldTwinPort, &lines), "old-snapshot twin not ready");
    QVERIFY2(lines.join(QLatin1Char('\n')).contains(QStringLiteral("no captured browse index")),
             qPrintable(lines.join(QLatin1Char('\n'))));
    {
        std::unique_ptr<QOpcUaClient> client = connectTo(kOldTwinPort);
        QVERIFY(client);
        QCOMPARE(readValue(client.get(), kXOn).toBool(), true);
        QOpcUa::UaStatusCode status = QOpcUa::UaStatusCode::Good;
        readValue(client.get(), kPanel, &status);
        QVERIFY(!QOpcUa::isSuccessStatus(status));
        client->disconnectFromEndpoint();
    }
    runtime.write("STOP\n");
    runtime.closeWriteChannel();
    if (!runtime.waitForFinished(5000))
        runtime.kill();
}

void TwinRuntimeTest::twinSnapshotDiffsOnlyBySimplifications()
{
    const QString twinSnapshot = m_dir.filePath(QStringLiteral("twin.uasnapshot.json"));
    QProcess snapshot;
    snapshot.start(QStringLiteral(OPCUA_CLI_PATH),
                   {QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                    QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kTwinPort), QStringLiteral("--scope"),
                    QStringLiteral("node"), QStringLiteral("--node"), kRoot,
                    QStringLiteral("--values"), QStringLiteral("--output"), twinSnapshot});
    QVERIFY(snapshot.waitForFinished(120000));
    QVERIFY2(snapshot.exitCode() == 0, snapshot.readAllStandardOutput().constData());

    // The twin hands its type dictionary to a snapshot as the source does.
    QFile file(twinSnapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonArray dictionaries = QJsonDocument::fromJson(file.readAll()).object()
                                        .value(QStringLiteral("typeDictionaries")).toArray();
    QCOMPARE(dictionaries.size(), 3);
    QVERIFY(std::any_of(dictionaries.cbegin(), dictionaries.cend(), [](const QJsonValue &node) {
        return node.toObject().value(QStringLiteral("descriptionOf")).toArray().contains(kPanelEncoding);
    }));

    QProcess diff;
    diff.start(QStringLiteral(OPCUA_CLI_PATH), {QStringLiteral("diff"), m_snapshot, twinSnapshot});
    QVERIFY(diff.waitForFinished(60000));
    const QJsonObject result = QJsonDocument::fromJson(diff.readAllStandardOutput()).object();
    QVERIFY2(!result.isEmpty(), "diff printed no JSON");
    QCOMPARE(result.value(QStringLiteral("summary")).toObject().value(QStringLiteral("onlyLeft")).toInt(), 0);
    QCOMPARE(result.value(QStringLiteral("summary")).toObject().value(QStringLiteral("onlyRight")).toInt(), 0);

    // Differences a twin is allowed to have; everything else is a fidelity defect.
    const QStringList allowed = {};
    QStringList defects;
    for (const QJsonValue &change : result.value(QStringLiteral("changed")).toArray()) {
        const QJsonObject node = change.toObject();
        for (const QJsonValue &field : node.value(QStringLiteral("fields")).toArray()) {
            const QJsonObject entry = field.toObject();
            const QString name = entry.value(QStringLiteral("field")).toString();
            if (allowed.contains(name))
                continue;
            defects.append(QStringLiteral("%1 %2: %3 -> %4")
                               .arg(node.value(QStringLiteral("browsePath")).toString(), name,
                                    QString::fromUtf8(QJsonDocument(QJsonArray{entry.value(QStringLiteral("left"))})
                                                          .toJson(QJsonDocument::Compact)),
                                    QString::fromUtf8(QJsonDocument(QJsonArray{entry.value(QStringLiteral("right"))})
                                                          .toJson(QJsonDocument::Compact))));
        }
    }
    QVERIFY2(defects.isEmpty(), qPrintable(defects.join(QLatin1Char('\n'))));
}

void TwinRuntimeTest::servesChildrenInBrowseOrder()
{
    // The members of Panel as captured, by their position in the source's Browse.
    QList<std::pair<int, QString>> captured;
    for (const QJsonValue &value : snapshotDocument().value(QStringLiteral("nodes")).toArray()) {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("parentNodeId")).toString() != kPanel)
            continue;
        captured.append({node.value(QStringLiteral("browseIndex")).toInt(-1),
                         node.value(QStringLiteral("nodeId")).toString()});
    }
    std::sort(captured.begin(), captured.end());
    QStringList expected;
    for (const auto &[index, nodeId] : captured) {
        QVERIFY2(index >= 0, qPrintable(nodeId));
        expected.append(nodeId);
    }
    QVERIFY(expected.size() >= 3);
    // The declaration order is not the order of the names.
    QVERIFY(expected != [&] {
        QStringList ids = expected;
        ids.sort();
        return ids;
    }());

    QCOMPARE(browseInPages(kFixturePort, kPanel, 0), expected);
    QCOMPARE(browseInPages(kTwinPort, kPanel, 0), expected);
    QCOMPARE(browseInPages(kTwinPort, kPanel, 2), expected);
    QCOMPARE(browseInPages(kTwinPort, kPanel, 3), expected);
}

void TwinRuntimeTest::emptyStringsStayEmpty()
{
    const QVariant note = readValue(m_client.get(), kNote);
    QVERIFY(note.isValid());
    QVERIFY2(!note.toString().isNull(), "empty string served as null");
    QVERIFY(note.toString().isEmpty());
    QCOMPARE(readValue(m_client.get(), kPanel).value<QOpcUaExtensionObject>().encodedBody().right(4),
             QByteArray::fromHex("00000000"));
}

void TwinRuntimeTest::ancestorsMatch()
{
    std::unique_ptr<QOpcUaNode> app(m_client->node(QStringLiteral("ns=3;s=App")));
    QSignalSpy spy(app.get(), &QOpcUaNode::browseFinished);
    QOpcUaBrowseRequest request;
    request.setReferenceTypeId(QOpcUa::ReferenceTypeId::HasTypeDefinition);
    request.setIncludeSubtypes(false);
    app->browse(request);
    QVERIFY(spy.wait(5000));
    const auto references = spy.takeFirst().at(0).value<QList<QOpcUaReferenceDescription>>();
    QCOMPARE(references.size(), 1);
    QCOMPARE(references.first().targetNodeId().nodeId(), QStringLiteral("ns=2;i=5001"));
}

void TwinRuntimeTest::arrayOfStructuresWholeRead()
{
    QOpcUa::UaStatusCode status = QOpcUa::UaStatusCode::BadInternalError;
    const QVariantList values = readValue(m_client.get(), kPanels, &status).toList();
    QCOMPARE(status, QOpcUa::UaStatusCode::Good);
    QCOMPARE(values.size(), 2);
    QCOMPARE(values.at(0).value<QOpcUaExtensionObject>().encodedBody(), QByteArray::fromHex("0100"));
    QCOMPARE(values.at(1).value<QOpcUaExtensionObject>().encodedBody(), QByteArray::fromHex("0200"));
    QCOMPARE(values.at(1).value<QOpcUaExtensionObject>().encodingTypeId(), kInnerEncoding);
}

void TwinRuntimeTest::gridWholeRead()
{
    QOpcUa::UaStatusCode status = QOpcUa::UaStatusCode::BadInternalError;
    const auto grid = readValue(m_client.get(), kGrid, &status).value<QOpcUaExtensionObject>();
    QCOMPARE(status, QOpcUa::UaStatusCode::Good);
    QCOMPARE(grid.encodingTypeId(), kGridEncoding);
    QCOMPARE(grid.encodedBody(), gridBody({1, 2, 3, 4}));
}

void TwinRuntimeTest::multiDimensionalArrayRead()
{
    const auto cells = readValue(m_client.get(), kCells).value<QOpcUaMultiDimensionalArray>();
    QCOMPARE(cells.arrayDimensions(), (QList<quint32>{2, 2}));
    QCOMPARE(cells.valueArray().size(), 4);
    QCOMPARE(cells.valueArray().at(2).value<QOpcUaExtensionObject>().encodedBody(),
             QByteArray::fromHex("0300"));
}

void TwinRuntimeTest::gridWholeWrite()
{
    QCOMPARE(writeValue(m_client.get(), kGrid,
                        QVariant::fromValue(extensionObject(kGridEncoding, gridBody({5, 6, 7, 8}))),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(readValue(m_client.get(), cellId(2, 1) + QStringLiteral(".iValue")).toInt(), 7);
    QCOMPARE(writeValue(m_client.get(), kGrid,
                        QVariant::fromValue(extensionObject(kGridEncoding, gridBody({1, 2, 3, 4}))),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::Good);
}

void TwinRuntimeTest::multiDimensionalArrayWrite()
{
    QCOMPARE(writeValue(m_client.get(), kCells, cellsValue({1, 9, 3, 4}, {2, 2}),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::Good);
    QCOMPARE(readValue(m_client.get(), cellId(1, 2) + QStringLiteral(".iValue")).toInt(), 9);
    QCOMPARE(readValue(m_client.get(), kGrid).value<QOpcUaExtensionObject>().encodedBody(),
             gridBody({1, 9, 3, 4}));
    QCOMPARE(writeValue(m_client.get(), kCells, cellsValue({1, 2, 3, 4}, {2, 2}),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::Good);
}

void TwinRuntimeTest::wrongDimensionsRejected()
{
    QVERIFY(!QOpcUa::isSuccessStatus(writeValue(m_client.get(), kCells,
                                                cellsValue({5, 6, 7, 8}, {4, 1}),
                                                QOpcUa::Types::ExtensionObject)));
    const QVariantList plain =
        cellsValue({5, 6, 7, 8}, {2, 2}).value<QOpcUaMultiDimensionalArray>().valueArray();
    QVERIFY(!QOpcUa::isSuccessStatus(
        writeValue(m_client.get(), kCells, plain, QOpcUa::Types::ExtensionObject)));
    QCOMPARE(readValue(m_client.get(), kGrid).value<QOpcUaExtensionObject>().encodedBody(),
             gridBody({1, 2, 3, 4}));
}

void TwinRuntimeTest::missingGridElementServedByField()
{
    QJsonObject document = snapshotDocument();
    QJsonArray nodes;
    for (const QJsonValue &node : document.value(QStringLiteral("nodes")).toArray()) {
        if (!node.toObject().value(QStringLiteral("nodeId")).toString().startsWith(cellId(2, 2)))
            nodes.append(node);
    }
    document.insert(QStringLiteral("nodes"), nodes);
    QOpcUa::UaStatusCode status = QOpcUa::UaStatusCode::Good;
    int member = 0;
    QVERIFY(withTwinOf(document, [&](QOpcUaClient *client) {
        readValue(client, kGrid, &status);
        member = readValue(client, cellId(1, 1) + QStringLiteral(".iValue")).toInt();
    }));
    QVERIFY2(!QOpcUa::isSuccessStatus(status), qPrintable(QOpcUa::statusToString(status)));
    QCOMPARE(member, 1);
}

void TwinRuntimeTest::dictionaryServedVerbatim()
{
    QCOMPARE(readValue(m_client.get(), kDictionary).toByteArray(), kDictionaryBytes);
    QCOMPARE(readValue(m_client.get(), kDictionaryUri).toString(),
             QStringLiteral("urn:fixture:dictionary"));
    QCOMPARE(readValue(m_client.get(), kDescription).toString(), QStringLiteral("ST_Panel"));
    const QString hierarchical = QStringLiteral("ns=0;i=33");
    QVERIFY(browseTargets(m_client.get(), QStringLiteral("ns=0;i=93"), hierarchical)
                .contains(kDictionary));
    QStringList children = browseTargets(m_client.get(), kDictionary, hierarchical);
    children.sort();
    QCOMPARE(children, (QStringList{kDictionaryUri, kDescription}));
    QCOMPARE(browseTargets(m_client.get(), kDictionary, QStringLiteral("ns=0;i=40")),
             QStringList{QStringLiteral("ns=0;i=72")});
    QCOMPARE(browseTargets(m_client.get(), kPanelEncoding, QStringLiteral("ns=0;i=39")),
             QStringList{kDescription});
}

void TwinRuntimeTest::dictionaryIsReadOnly()
{
    QVERIFY(!QOpcUa::isSuccessStatus(writeValue(m_client.get(), kDictionary, QByteArray("x"),
                                                QOpcUa::Types::ByteString)));
    QCOMPARE(readValue(m_client.get(), kDictionary).toByteArray(), kDictionaryBytes);
}

void TwinRuntimeTest::reportListsDictionary()
{
    QVERIFY2(m_twinLines.contains(
                 QStringLiteral("TWIN dictionaries 1, descriptions 1, description references 1")),
             qPrintable(m_twinLines.join(QLatin1Char('\n'))));
}

void TwinRuntimeTest::dictionaryCapturedTwice_data()
{
    QTest::addColumn<bool>("values");
    QTest::newRow("with values") << true;
    // The values are read for the dictionaries only.
    QTest::newRow("without values") << false;
}

void TwinRuntimeTest::dictionaryCapturedTwice()
{
    QFETCH(bool, values);
    QJsonObject document = snapshotDocument();
    QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    const QJsonArray dictionaries = document.value(QStringLiteral("typeDictionaries")).toArray();
    QCOMPARE(dictionaries.size(), 3);
    for (const QJsonValue &entry : dictionaries) {
        QJsonObject node = entry.toObject();
        if (!values) {
            QJsonObject variable = node.value(QStringLiteral("variable")).toObject();
            variable.remove(QStringLiteral("value"));
            node.insert(QStringLiteral("variable"), variable);
        }
        nodes.append(node);
    }
    document.insert(QStringLiteral("nodes"), nodes);
    QByteArray bytes;
    QStringList described;
    QVERIFY(withTwinOf(document, [&](QOpcUaClient *client) {
        bytes = readValue(client, kDictionary).toByteArray();
        described = browseTargets(client, kPanelEncoding, QStringLiteral("ns=0;i=39"));
    }));
    QCOMPARE(bytes, kDictionaryBytes);
    QCOMPARE(described, QStringList{kDescription});
}

void TwinRuntimeTest::danglingDescription()
{
    QJsonObject document = snapshotDocument();
    QJsonArray dictionaries = document.value(QStringLiteral("typeDictionaries")).toArray();
    for (qsizetype i = 0; i < dictionaries.size(); ++i) {
        QJsonObject node = dictionaries.at(i).toObject();
        if (!node.contains(QStringLiteral("descriptionOf")))
            continue;
        node.insert(QStringLiteral("descriptionOf"),
                    QJsonArray{kPanelEncoding, QStringLiteral("ns=2;i=3999")});
        dictionaries.replace(i, node);
    }
    document.insert(QStringLiteral("typeDictionaries"), dictionaries);
    QStringList lines;
    QVERIFY(withTwinOf(document, [](QOpcUaClient *) {}, &lines));
    const QString report = lines.join(QLatin1Char('\n'));
    QVERIFY2(lines.contains(QStringLiteral(
                 "TWIN dictionaries 1, descriptions 1, description references 1")),
             qPrintable(report));
    QVERIFY2(lines.contains(QStringLiteral(
                 "TWIN simplification: 1 type description reference(s) could not be added")),
             qPrintable(report));
}

void TwinRuntimeTest::partialArrayWriteRejected()
{
    QOpcUaExtensionObject good;
    good.setEncodingTypeId(kInnerEncoding);
    good.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    good.setEncodedBody(QByteArray::fromHex("0900"));
    QOpcUaExtensionObject bad = good;
    bad.setEncodedBody(QByteArray::fromHex("09"));
    const QOpcUa::UaStatusCode status =
        writeValue(m_client.get(), kPanels,
                   QVariantList{QVariant::fromValue(good), QVariant::fromValue(bad)},
                   QOpcUa::Types::ExtensionObject);
    QVERIFY2(!QOpcUa::isSuccessStatus(status), qPrintable(QOpcUa::statusToString(status)));
    QCOMPARE(readValue(m_client.get(), kPanels1Value).toInt(), 1);
}

void TwinRuntimeTest::wrongArrayLengthRejected()
{
    QOpcUaExtensionObject object;
    object.setEncodingTypeId(kPanelEncoding);
    object.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    object.setEncodedBody(panelBody(false, 1, 9, 2));
    const QOpcUa::UaStatusCode status = writeValue(m_client.get(), kPanel,
                                                   QVariant::fromValue(object),
                                                   QOpcUa::Types::ExtensionObject);
    QVERIFY2(!QOpcUa::isSuccessStatus(status), qPrintable(QOpcUa::statusToString(status)));
    QCOMPARE(readValue(m_client.get(), kXOn).toBool(), true);
    QCOMPARE(readValue(m_client.get(), kPanel).value<QOpcUaExtensionObject>().encodedBody(),
             panelBody(true, 2, 7));
}

void TwinRuntimeTest::rejectsWrongEncoding()
{
    QOpcUaExtensionObject object;
    object.setEncodingTypeId(kInnerEncoding);
    object.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    object.setEncodedBody(panelBody(false, 1, 9));
    QCOMPARE(writeValue(m_client.get(), kPanel, QVariant::fromValue(object),
                        QOpcUa::Types::ExtensionObject),
             QOpcUa::UaStatusCode::BadTypeMismatch);
    QCOMPARE(readValue(m_client.get(), kXOn).toBool(), true);
}

void TwinRuntimeTest::invalidNodeIdStopsTwin()
{
    QFile file(m_snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QByteArray json = file.readAll();
    file.close();
    // An identifier kind the twin does not know ("x=").
    json.replace("\"ns=3;s=V_HMI.Count\"", "\"ns=3;x=V_HMI.Count\"");
    const QString broken = m_dir.filePath(QStringLiteral("broken.uasnapshot.json"));
    QFile out(broken);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(json);
    out.close();
    const QString project = m_dir.filePath(QStringLiteral("broken.uaserver"));
    QVERIFY(writeProject(project, broken, 48454));
    QProcess runtime;
    runtime.setProcessChannelMode(QProcess::MergedChannels);
    runtime.start(QStringLiteral(OPCUA_SERVER_RUNTIME_PATH),
                  {QStringLiteral("--project"), project, QStringLiteral("--port"),
                   QStringLiteral("48454"), QStringLiteral("--pki"),
                   m_dir.filePath(QStringLiteral("pki-broken"))});
    QVERIFY(runtime.waitForStarted(5000));
    if (!runtime.waitForFinished(30000)) {
        runtime.kill();
        runtime.waitForFinished(5000);
        QFAIL("runtime started a twin with an unparseable NodeId");
    }
    const QByteArray output = runtime.readAll();
    QVERIFY2(!output.contains("READY"), output.constData());
    QVERIFY2(output.contains("ns=3;x=V_HMI.Count"), output.constData());
}

void TwinRuntimeTest::rejectedSupertypeFallsBack()
{
    QFile file(m_snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QJsonArray catalog = document.value(QStringLiteral("typeCatalog")).toArray();
    QString changedType;
    for (qsizetype i = 0; i < catalog.size() && changedType.isEmpty(); ++i) {
        QJsonObject entry = catalog.at(i).toObject();
        if (entry.value(QStringLiteral("nodeClass")).toString() != QLatin1String("ObjectType"))
            continue;
        changedType = entry.value(QStringLiteral("nodeId")).toString();
        entry.insert(QStringLiteral("superTypeId"), QStringLiteral("ns=0;i=29"));
        catalog.replace(i, entry);
    }
    QVERIFY2(!changedType.isEmpty(), "the fixture snapshot has no ObjectType in its catalog");
    document.insert(QStringLiteral("typeCatalog"), catalog);
    const QString snapshot = m_dir.filePath(QStringLiteral("supertype.uasnapshot.json"));
    QFile out(snapshot);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(QJsonDocument(document).toJson());
    out.close();

    const QString project = m_dir.filePath(QStringLiteral("supertype.uaserver"));
    QVERIFY(writeProject(project, snapshot, kSupertypeTwinPort));
    QProcess runtime;
    QStringList lines;
    const bool ready = startRuntime(runtime, project, kSupertypeTwinPort, &lines);
    const QString report = lines.join(QLatin1Char('\n'));
    if (ready) {
        std::unique_ptr<QOpcUaClient> client = connectTo(kSupertypeTwinPort);
        QVERIFY(client);
        QCOMPARE(readValue(client.get(), kXOn).toBool(), true);
        client->disconnectFromEndpoint();
        runtime.write("STOP\n");
        runtime.closeWriteChannel();
        if (!runtime.waitForFinished(5000))
            runtime.kill();
    }
    QVERIFY2(ready, qPrintable(report));
    QVERIFY2(report.contains(changedType) && report.contains(QStringLiteral("ns=0;i=29")),
             qPrintable(report));
}

void TwinRuntimeTest::inconsistentValueServedAsCaptured()
{
    QFile file(m_snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    bool changed = false;
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        QJsonObject node = nodes.at(i).toObject();
        if (node.value(QStringLiteral("nodeId")).toString() != kCount)
            continue;
        QJsonObject variable = node.value(QStringLiteral("variable")).toObject();
        variable.insert(QStringLiteral("dataType"),
                        QJsonObject{{QStringLiteral("name"), QStringLiteral("UInt32")},
                                    {QStringLiteral("nodeId"), QStringLiteral("ns=0;i=7")}});
        variable.insert(QStringLiteral("valueRank"), 0);
        node.insert(QStringLiteral("variable"), variable);
        nodes.replace(i, node);
        changed = true;
    }
    QVERIFY2(changed, "the fixture snapshot has no Count variable");
    document.insert(QStringLiteral("nodes"), nodes);
    const QString snapshot = m_dir.filePath(QStringLiteral("inconsistent.uasnapshot.json"));
    QFile out(snapshot);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(QJsonDocument(document).toJson());
    out.close();

    const QString project = m_dir.filePath(QStringLiteral("inconsistent.uaserver"));
    QVERIFY(writeProject(project, snapshot, kInconsistentTwinPort));
    QProcess runtime;
    QStringList lines;
    const bool ready = startRuntime(runtime, project, kInconsistentTwinPort, &lines);
    QVariant count;
    if (ready) {
        std::unique_ptr<QOpcUaClient> client = connectTo(kInconsistentTwinPort);
        QVERIFY(client);
        count = readValue(client.get(), kCount);
        client->disconnectFromEndpoint();
        runtime.write("STOP\n");
        runtime.closeWriteChannel();
        if (!runtime.waitForFinished(5000))
            runtime.kill();
    }
    QVERIFY2(ready, "twin with an inconsistent value did not start");
    QCOMPARE(count.toUInt(), 5u);
}

void TwinRuntimeTest::cleanupTestCase()
{
    if (m_client)
        m_client->disconnectFromEndpoint();
    m_client.reset();
    if (m_twin.state() != QProcess::NotRunning) {
        m_twin.write("STOP\n");
        m_twin.closeWriteChannel();
        if (!m_twin.waitForFinished(5000))
            m_twin.kill();
    }
    m_fixture.stop();
}

QTEST_GUILESS_MAIN(TwinRuntimeTest)

#include "tst_twinruntime.moc"
