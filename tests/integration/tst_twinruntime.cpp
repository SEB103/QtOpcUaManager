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
#include <QOpcUaNode>
#include <QOpcUaProvider>
#include <QOpcUaReferenceDescription>

#include <open62541/plugin/log_stdout.h>
#include <open62541/server.h>
#include <open62541/server_config_default.h>

#include <atomic>
#include <memory>
#include <thread>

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
constexpr UA_UInt32 kMaxNodesPerRead = 77;

const QString kRoot = QStringLiteral("ns=3;s=V_HMI");
const QString kPanel = QStringLiteral("ns=3;s=V_HMI.Panel");
const QString kStructType = QStringLiteral("ns=3;s=V_HMI.Panel.structType");
const QString kXOn = QStringLiteral("ns=3;s=V_HMI.Panel.xOn");
const QString kEMode = QStringLiteral("ns=3;s=V_HMI.Panel.eMode");
const QString kInnerValue = QStringLiteral("ns=3;s=V_HMI.Panel.stInner.iValue");
const QString kCount = QStringLiteral("ns=3;s=V_HMI.Count");
const QString kPanelEncoding = QStringLiteral("ns=2;i=3001");
const QUuid kGuid(QStringLiteral("{72962b91-fa75-4ae6-8d28-b404dc7daf63}"));

/*!
 * \internal
 * \brief Returns the CODESYS-style body of ST_Panel {structType, xOn, eMode (2 bytes),
 * stInner {iValue}, aiValues Int16[3] = 1, 2, 3, strNote = ""}.
 * \param xOn Value of xOn.
 * \param mode Value of eMode.
 * \param inner Value of stInner.iValue.
 * \param arrayCount Number of aiValues elements written (3 matches the layout).
 */
QByteArray panelBody(bool xOn, qint16 mode, qint16 inner, int arrayCount = 3)
{
    QByteArray body = QByteArray::fromHex("08000000") + QByteArray("ST_Panel");
    body.append(char(xOn ? 1 : 0));
    body.append(char(mode & 0xFF)).append(char((mode >> 8) & 0xFF));
    body.append(char(inner & 0xFF)).append(char((inner >> 8) & 0xFF));
    body.append(char(arrayCount)).append(3, '\0');
    for (int i = 1; i <= arrayCount; ++i)
        body.append(char(i)).append('\0');
    body.append(QByteArray::fromHex("00000000")); // strNote: empty, not null
    return body;
}

const QString kNote = QStringLiteral("ns=3;s=V_HMI.Note");
const QString kPanels = QStringLiteral("ns=3;s=V_HMI.Panels");
const QString kPanels1Value = QStringLiteral("ns=3;s=V_HMI.Panels[1].iValue");
const QString kInnerEncoding = QStringLiteral("ns=2;i=3011");

/*!
 * \internal
 * \brief open62541 server shaped like a CODESYS PLC, running in a background thread.
 */
class PlcFixture
{
public:
    bool start()
    {
        UA_ServerConfig config;
        memset(&config, 0, sizeof(config));
        config.logging = UA_Log_Stdout_new(UA_LOGLEVEL_ERROR);
        if (UA_ServerConfig_setMinimal(&config, kFixturePort, nullptr) != UA_STATUSCODE_GOOD)
            return false;
        UA_String_clear(&config.applicationDescription.applicationUri);
        config.applicationDescription.applicationUri = UA_STRING_ALLOC("urn:fixture:app");
        config.allowEmptyVariables = UA_RULEHANDLING_ACCEPT;
        config.maxNodesPerRead = kMaxNodesPerRead;
        config.maxNodesPerBrowse = 100;
        m_server = UA_Server_newWithConfig(&config);
        if (!m_server)
            return false;
        if (UA_Server_addNamespace(m_server, "urn:fixture:types") != 2
            || UA_Server_addNamespace(m_server, "urn:fixture:vars") != 3)
            return false;
        if (!buildTypes() || !buildNodes())
            return false;
        if (UA_Server_run_startup(m_server) != UA_STATUSCODE_GOOD)
            return false;
        m_running = true;
        m_thread = std::thread([this]() {
            while (m_running)
                UA_Server_run_iterate(m_server, true);
        });
        return true;
    }

    void stop()
    {
        if (m_thread.joinable()) {
            m_running = false;
            m_thread.join();
            UA_Server_run_shutdown(m_server);
        }
        if (m_server) {
            UA_Server_delete(m_server);
            m_server = nullptr;
        }
    }

    ~PlcFixture() { stop(); }

private:
    static UA_LocalizedText text(const char *value)
    {
        return UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>(value));
    }

    bool addStructType(UA_UInt32 id, UA_UInt32 encodingId, const char *name)
    {
        UA_DataTypeAttributes attr = UA_DataTypeAttributes_default;
        attr.displayName = text(name);
        UA_ObjectAttributes encoding = UA_ObjectAttributes_default;
        encoding.displayName = text("Default Binary");
        return UA_Server_addDataTypeNode(m_server, UA_NODEID_NUMERIC(2, id),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_STRUCTURE),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                         UA_QUALIFIEDNAME(2, const_cast<char *>(name)), attr,
                                         nullptr, nullptr)
                   == UA_STATUSCODE_GOOD
               && UA_Server_addObjectNode(m_server, UA_NODEID_NUMERIC(2, encodingId),
                                          UA_NODEID_NUMERIC(2, id),
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                                          UA_QUALIFIEDNAME(0, const_cast<char *>("Default Binary")),
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_DATATYPEENCODINGTYPE),
                                          encoding, nullptr, nullptr)
                      == UA_STATUSCODE_GOOD
               && UA_Server_addReference(m_server, UA_NODEID_NUMERIC(2, id),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_HASENCODING),
                                         UA_EXPANDEDNODEID_NUMERIC(2, encodingId), true)
                      == UA_STATUSCODE_GOOD;
    }

    bool buildTypes()
    {
        UA_ReferenceTypeAttributes refAttr = UA_ReferenceTypeAttributes_default;
        refAttr.displayName = text("HasLocalVar");
        refAttr.inverseName = text("LocalVarOf");
        UA_ObjectTypeAttributes fbAttr = UA_ObjectTypeAttributes_default;
        fbAttr.displayName = text("FB_Panel");
        UA_ObjectTypeAttributes abstractAttr = UA_ObjectTypeAttributes_default;
        abstractAttr.displayName = text("FB_Base");
        abstractAttr.isAbstract = true;
        UA_DataTypeAttributes enumAttr = UA_DataTypeAttributes_default;
        enumAttr.displayName = text("E_Mode");
        return UA_Server_addReferenceTypeNode(m_server, UA_NODEID_NUMERIC(2, 4004),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                              UA_QUALIFIEDNAME(2, const_cast<char *>("HasLocalVar")),
                                              refAttr, nullptr, nullptr)
                   == UA_STATUSCODE_GOOD
               && UA_Server_addObjectTypeNode(m_server, UA_NODEID_NUMERIC(2, 5000),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                              UA_QUALIFIEDNAME(2, const_cast<char *>("FB_Panel")),
                                              fbAttr, nullptr, nullptr)
                      == UA_STATUSCODE_GOOD
               && UA_Server_addDataTypeNode(m_server, UA_NODEID_NUMERIC(2, 3100),
                                            UA_NODEID_NUMERIC(0, UA_NS0ID_ENUMERATION),
                                            UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                            UA_QUALIFIEDNAME(2, const_cast<char *>("E_Mode")),
                                            enumAttr, nullptr, nullptr)
                      == UA_STATUSCODE_GOOD
               && UA_Server_addObjectTypeNode(m_server, UA_NODEID_NUMERIC(2, 5001),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE),
                                              UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                              UA_QUALIFIEDNAME(2, const_cast<char *>("FB_Base")),
                                              abstractAttr, nullptr, nullptr)
                      == UA_STATUSCODE_GOOD
               && addStructType(3000, 3001, "ST_Panel") && addStructType(3010, 3011, "ST_Inner");
    }

    bool addVariable(const UA_NodeId &id, const UA_NodeId &parent, const UA_NodeId &reference,
                     const char *name, const UA_NodeId &dataType, const UA_Variant &value,
                     UA_Byte access, const UA_NodeId &typeDefinition =
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE))
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text(name);
        attr.dataType = dataType;
        attr.valueRank = UA_VALUERANK_SCALAR;
        attr.accessLevel = access;
        attr.userAccessLevel = access;
        attr.value = value;
        return UA_Server_addVariableNode(m_server, id, parent, reference,
                                         UA_QUALIFIEDNAME(3, const_cast<char *>(name)),
                                         typeDefinition, attr, nullptr, nullptr)
               == UA_STATUSCODE_GOOD;
    }

    bool addArray(const UA_NodeId &id, const UA_NodeId &parent, const char *name,
                  const UA_NodeId &dataType, const UA_Variant &value, UA_UInt32 length)
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text(name);
        attr.dataType = dataType;
        attr.valueRank = UA_VALUERANK_ONE_DIMENSION;
        attr.arrayDimensions = &length;
        attr.arrayDimensionsSize = 1;
        attr.accessLevel = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
        attr.userAccessLevel = attr.accessLevel;
        attr.value = value;
        return UA_Server_addVariableNode(m_server, id, parent,
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                                         UA_QUALIFIEDNAME(3, const_cast<char *>(name)),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr,
                                         nullptr, nullptr)
               == UA_STATUSCODE_GOOD;
    }

    static UA_Variant structValue(UA_UInt32 encodingId, const QByteArray &body,
                                  UA_ExtensionObject *holder)
    {
        UA_ExtensionObject_init(holder);
        holder->encoding = UA_EXTENSIONOBJECT_ENCODED_BYTESTRING;
        holder->content.encoded.typeId = UA_NODEID_NUMERIC(2, encodingId);
        holder->content.encoded.body.length = size_t(body.size());
        holder->content.encoded.body.data =
            reinterpret_cast<UA_Byte *>(const_cast<char *>(body.constData()));
        UA_Variant variant;
        UA_Variant_setScalar(&variant, holder, &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
        return variant;
    }

    bool buildNodes()
    {
        const UA_Byte rw = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        const UA_NodeId root = UA_NODEID_STRING(3, const_cast<char *>("V_HMI"));
        const UA_NodeId panel = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel"));
        const UA_NodeId inner = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.stInner"));

        UA_ObjectAttributes appAttr = UA_ObjectAttributes_default;
        appAttr.displayName = text("App");
        UA_ObjectAttributes rootAttr = UA_ObjectAttributes_default;
        rootAttr.displayName = text("V_HMI");
        bool ok = UA_Server_addObjectNode(m_server, UA_NODEID_STRING(3, const_cast<char *>("App")),
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER),
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                                          UA_QUALIFIEDNAME(3, const_cast<char *>("App")),
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), appAttr,
                                          nullptr, nullptr)
                      == UA_STATUSCODE_GOOD
                  // The ancestor's type is abstract, like many PLC function block bases.
                  && UA_Server_deleteReference(m_server, UA_NODEID_STRING(3, const_cast<char *>("App")),
                                               UA_NODEID_NUMERIC(0, UA_NS0ID_HASTYPEDEFINITION), true,
                                               UA_EXPANDEDNODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), true)
                         == UA_STATUSCODE_GOOD
                  && UA_Server_addReference(m_server, UA_NODEID_STRING(3, const_cast<char *>("App")),
                                            UA_NODEID_NUMERIC(0, UA_NS0ID_HASTYPEDEFINITION),
                                            UA_EXPANDEDNODEID_NUMERIC(2, 5001), true)
                         == UA_STATUSCODE_GOOD
                  && UA_Server_addObjectNode(m_server, root,
                                             UA_NODEID_STRING(3, const_cast<char *>("App")),
                                             hasComponent,
                                             UA_QUALIFIEDNAME(3, const_cast<char *>("V_HMI")),
                                             UA_NODEID_NUMERIC(2, 5000), rootAttr, nullptr, nullptr)
                         == UA_STATUSCODE_GOOD;

        UA_ExtensionObject panelHolder;
        const QByteArray body = panelBody(true, 2, 7);
        ok = ok && addVariable(panel, root, UA_NODEID_NUMERIC(2, 4004), "Panel",
                               UA_NODEID_NUMERIC(2, 3000), structValue(3001, body, &panelHolder),
                               rw);
        // CODESYS gives variables the abstract BaseVariableType, which
        // open62541 only allows by replacing the reference after the fact.
        ok = ok
             && UA_Server_deleteReference(m_server, panel,
                                          UA_NODEID_NUMERIC(0, UA_NS0ID_HASTYPEDEFINITION), true,
                                          UA_EXPANDEDNODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE),
                                          true)
                    == UA_STATUSCODE_GOOD
             && UA_Server_addReference(m_server, panel,
                                       UA_NODEID_NUMERIC(0, UA_NS0ID_HASTYPEDEFINITION),
                                       UA_EXPANDEDNODEID_NUMERIC(0, UA_NS0ID_BASEVARIABLETYPE), true)
                    == UA_STATUSCODE_GOOD;

        UA_String structType = UA_STRING(const_cast<char *>("ST_Panel"));
        UA_Boolean xOn = true;
        UA_Int32 mode = 2;
        UA_Int16 innerValue = 7;
        UA_Variant v;
        UA_Variant_setScalar(&v, &structType, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.structType")),
                               panel, hasComponent, "structType",
                               UA_TYPES[UA_TYPES_STRING].typeId, v, rw);
        UA_Variant_setScalar(&v, &xOn, &UA_TYPES[UA_TYPES_BOOLEAN]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.xOn")), panel,
                               hasComponent, "xOn", UA_TYPES[UA_TYPES_BOOLEAN].typeId, v, rw);
        UA_Variant_setScalar(&v, &mode, &UA_TYPES[UA_TYPES_INT32]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.eMode")), panel,
                               hasComponent, "eMode", UA_NODEID_NUMERIC(2, 3100), v, rw);
        UA_ExtensionObject innerHolder;
        ok = ok && addVariable(inner, panel, hasComponent, "stInner", UA_NODEID_NUMERIC(2, 3010),
                               structValue(3011, QByteArray::fromHex("0700"), &innerHolder), rw);
        UA_Variant_setScalar(&v, &innerValue, &UA_TYPES[UA_TYPES_INT16]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.stInner.iValue")),
                               inner, hasComponent, "iValue", UA_TYPES[UA_TYPES_INT16].typeId, v, rw);
        UA_Int16 values[3] = {1, 2, 3};
        UA_Variant_setArray(&v, values, 3, &UA_TYPES[UA_TYPES_INT16]);
        ok = ok && addArray(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.aiValues")), panel,
                            "aiValues", UA_TYPES[UA_TYPES_INT16].typeId, v, 3);
        UA_String empty = UA_STRING(const_cast<char *>(""));
        UA_Variant_setScalar(&v, &empty, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panel.strNote")),
                               panel, hasComponent, "strNote", UA_TYPES[UA_TYPES_STRING].typeId, v, rw);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Note")), root,
                               hasComponent, "Note", UA_TYPES[UA_TYPES_STRING].typeId, v, rw);

        // An array of structures with its elements as child nodes, as CODESYS publishes it.
        const QByteArray first = QByteArray::fromHex("0100");
        const QByteArray second = QByteArray::fromHex("0200");
        UA_ExtensionObject elements[2];
        for (int i = 0; i < 2; ++i) {
            const QByteArray &bytes = i == 0 ? first : second;
            UA_ExtensionObject_init(&elements[i]);
            elements[i].encoding = UA_EXTENSIONOBJECT_ENCODED_BYTESTRING;
            elements[i].content.encoded.typeId = UA_NODEID_NUMERIC(2, 3011);
            elements[i].content.encoded.body.length = size_t(bytes.size());
            elements[i].content.encoded.body.data =
                reinterpret_cast<UA_Byte *>(const_cast<char *>(bytes.constData()));
        }
        UA_Variant_setArray(&v, elements, 2, &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
        const UA_NodeId panels = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Panels"));
        ok = ok && addArray(panels, root, "Panels", UA_NODEID_NUMERIC(2, 3010), v, 2);
        for (int i = 1; ok && i <= 2; ++i) {
            const QByteArray element = "V_HMI.Panels[" + QByteArray::number(i) + "]";
            const QByteArray elementName = "Panels[" + QByteArray::number(i) + "]";
            const QByteArray value = element + ".iValue";
            UA_ExtensionObject holder;
            ok = addVariable(UA_NODEID_STRING(3, const_cast<char *>(element.constData())), panels,
                             hasComponent, elementName.constData(), UA_NODEID_NUMERIC(2, 3010),
                             structValue(3011, i == 1 ? first : second, &holder), rw);
            UA_Int16 elementValue = UA_Int16(i);
            UA_Variant_setScalar(&v, &elementValue, &UA_TYPES[UA_TYPES_INT16]);
            ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>(value.constData())),
                                   UA_NODEID_STRING(3, const_cast<char *>(element.constData())),
                                   hasComponent, "iValue", UA_TYPES[UA_TYPES_INT16].typeId, v, rw);
        }

        UA_UInt16 count = 5;
        UA_Variant_setScalar(&v, &count, &UA_TYPES[UA_TYPES_UINT16]);
        ok = ok && addVariable(UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Count")), root,
                               hasComponent, "Count", UA_TYPES[UA_TYPES_UINT16].typeId, v,
                               UA_ACCESSLEVELMASK_READ);

        UA_Guid guid;
        guid.data1 = kGuid.data1;
        guid.data2 = kGuid.data2;
        guid.data3 = kGuid.data3;
        for (int i = 0; i < 8; ++i)
            guid.data4[i] = kGuid.data4[i];
        UA_Int32 one = 1;
        UA_Variant_setScalar(&v, &one, &UA_TYPES[UA_TYPES_INT32]);
        ok = ok && addVariable(UA_NODEID_GUID(3, guid), root, hasComponent, "ByGuid",
                               UA_TYPES[UA_TYPES_INT32].typeId, v, rw);
        UA_NodeId opaque = UA_NODEID_BYTESTRING_ALLOC(3, "opaque-id");
        UA_Int32 two = 2;
        UA_Variant_setScalar(&v, &two, &UA_TYPES[UA_TYPES_INT32]);
        ok = ok && addVariable(opaque, root, hasComponent, "ByOpaque",
                               UA_TYPES[UA_TYPES_INT32].typeId, v, rw);
        UA_NodeId_clear(&opaque);
        return ok;
    }

    UA_Server *m_server = nullptr;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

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
    /*! Writes the twin project for \a snapshot to \a path. */
    static bool writeProject(const QString &path, const QString &snapshot, quint16 port);

    PlcFixture m_fixture;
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
    QVERIFY2(report.contains(QStringLiteral("browse order")), qPrintable(report));
    QVERIFY2(report.contains(QStringLiteral("whole")), qPrintable(report));
    // The 2-byte enumeration was fitted to the captured body.
    QVERIFY2(report.contains(QStringLiteral("ST_Panel (verified)")), qPrintable(report));
}

void TwinRuntimeTest::buildsFromOldSnapshot()
{
    QFile file(m_snapshot);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    document.remove(QStringLiteral("ancestors"));
    document.remove(QStringLiteral("typeCatalog"));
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
