#ifndef PLCFIXTURE_H
#define PLCFIXTURE_H

// open62541 server shaped like a CODESYS PLC, shared by integration tests.

#include <QByteArray>
#include <QList>
#include <QString>
#include <QUuid>

#include <open62541/plugin/accesscontrol_default.h>
#include <open62541/plugin/log_stdout.h>
#include <open62541/server.h>
#include <open62541/server_config_default.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

/** NodeIds, encodings and body helpers of the CODESYS-like fixture server. */
namespace PlcFixtureData {

inline const QString kRoot = QStringLiteral("ns=3;s=V_HMI");
inline const QString kPanel = QStringLiteral("ns=3;s=V_HMI.Panel");
inline const QString kStructType = QStringLiteral("ns=3;s=V_HMI.Panel.structType");
inline const QString kXOn = QStringLiteral("ns=3;s=V_HMI.Panel.xOn");
inline const QString kEMode = QStringLiteral("ns=3;s=V_HMI.Panel.eMode");
inline const QString kInnerValue = QStringLiteral("ns=3;s=V_HMI.Panel.stInner.iValue");
inline const QString kCount = QStringLiteral("ns=3;s=V_HMI.Count");
inline const QString kPanelEncoding = QStringLiteral("ns=2;i=3001");
inline const QUuid kGuid(QStringLiteral("{72962b91-fa75-4ae6-8d28-b404dc7daf63}"));

/**
 * Returns the CODESYS-style body of ST_Panel {structType, xOn, eMode (2 bytes),
 * stInner {iValue}, aiValues Int16[3] = 1, 2, 3, strNote = ""}.
 * \param xOn Value of xOn.
 * \param mode Value of eMode.
 * \param inner Value of stInner.iValue.
 * \param arrayCount Number of aiValues elements written (3 matches the layout).
 */
inline QByteArray panelBody(bool xOn, qint16 mode, qint16 inner, int arrayCount = 3)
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

inline const QString kNote = QStringLiteral("ns=3;s=V_HMI.Note");
inline const QString kPanels = QStringLiteral("ns=3;s=V_HMI.Panels");
inline const QString kPanels1Value = QStringLiteral("ns=3;s=V_HMI.Panels[1].iValue");
inline const QString kInnerEncoding = QStringLiteral("ns=2;i=3011");
inline const QString kGrid = QStringLiteral("ns=3;s=V_HMI.Grid");
inline const QString kCells = QStringLiteral("ns=3;s=V_HMI.Grid.aCells");
inline const QString kGridEncoding = QStringLiteral("ns=2;i=3021");

inline const QString kDictionary = QStringLiteral("ns=2;i=9000");
inline const QString kDictionaryUri = QStringLiteral("ns=2;i=9001");
inline const QString kDescription = QStringLiteral("ns=2;s=|desc|ST_Panel");
/** Value of the type dictionary: damaged XML, as the PLC delivers it, and a NUL byte. */
inline const QByteArray kDictionaryBytes("<opc:Field Name=\"cut off <\0 broken", 34);

/** Returns the NodeId of the element [\a row, \a column] (from 1) of V_HMI.Grid.aCells. */
inline QString cellId(int row, int column)
{
    return QStringLiteral("%1[%2,%3]").arg(kCells).arg(row).arg(column);
}

/**
 * Returns the body of ST_Grid {aCells ST_Inner[2,2]}: the total element count
 * and the elements row by row, as CODESYS writes it.
 * \param values iValue of the four elements.
 */
inline QByteArray gridBody(const QList<qint16> &values)
{
    QByteArray body;
    body.append(char(values.size())).append(3, '\0');
    for (const qint16 value : values)
        body.append(char(value & 0xFF)).append(char((value >> 8) & 0xFF));
    return body;
}

} // namespace PlcFixtureData

using namespace PlcFixtureData;

/**
 * open62541 server shaped like a CODESYS PLC, running in a background thread.
 */
class PlcFixture
{
public:
    /**
     * Creates a stopped fixture listening on \a port once started.
     * \param port TCP port of the server.
     * \param maxNodesPerRead OperationLimits MaxNodesPerRead of the server.
     */
    explicit PlcFixture(UA_UInt16 port, UA_UInt32 maxNodesPerRead = 77)
        : m_port(port), m_maxNodesPerRead(maxNodesPerRead)
    {
    }

    bool start()
    {
        UA_ServerConfig config;
        memset(&config, 0, sizeof(config));
        config.logging = UA_Log_Stdout_new(UA_LOGLEVEL_ERROR);
        if (UA_ServerConfig_setMinimal(&config, m_port, nullptr) != UA_STATUSCODE_GOOD)
            return false;
        UA_String_clear(&config.applicationDescription.applicationUri);
        config.applicationDescription.applicationUri = UA_STRING_ALLOC("urn:fixture:app");
        config.allowEmptyVariables = UA_RULEHANDLING_ACCEPT;
        config.maxNodesPerRead = m_maxNodesPerRead;
        config.maxNodesPerBrowse = 100;
        if (!m_loginUser.isEmpty()) {
            // A user name token on SecurityPolicy None, like the CODESYS PLC;
            // anonymous login stays allowed. The login list is copied.
            config.allowNonePolicyPassword = true;
            UA_UsernamePasswordLogin login;
            login.username = UA_STRING(m_loginUser.data());
            login.password = UA_STRING(m_loginPassword.data());
            if (UA_AccessControl_default(&config, true, nullptr, 1, &login) != UA_STATUSCODE_GOOD)
                return false;
        }
        m_server = UA_Server_newWithConfig(&config);
        if (!m_server)
            return false;
        if (UA_Server_addNamespace(m_server, "urn:fixture:types") != 2
            || UA_Server_addNamespace(m_server, "urn:fixture:vars") != 3)
            return false;
        if (!buildTypes() || !buildNodes() || (m_dictionary && !buildDictionary()))
            return false;
        if (UA_Server_run_startup(m_server) != UA_STATUSCODE_GOOD)
            return false;
        m_running = true;
        m_thread = std::thread([this]() {
            while (m_running) {
                if (m_paused) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    continue;
                }
                UA_Server_run_iterate(m_server, true);
            }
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

    /**
     * Stops answering requests while keeping every connection open (\a paused
     * true), like a PLC that hangs, or resumes answering.
     */
    void setPaused(bool paused) { m_paused = paused; }

    /**
     * Adds a folder V_HMI.Bulk with \a count Int32 variables (v1..vN) when
     * the server starts; call before start().
     */
    void setBulkNodes(int count) { m_bulkNodes = count; }

    /**
     * Adds V_HMI.Grid, a structure with the two-dimensional array of structures
     * aCells, when \a grid is set; call before start().
     */
    void setGrid(bool grid) { m_grid = grid; }

    /**
     * Adds a type dictionary below OPC Binary with the description of ST_Panel
     * when \a dictionary is set; call before start().
     */
    void setTypeDictionary(bool dictionary) { m_dictionary = dictionary; }

    /** Returns how often the value of the type dictionary was read. */
    int dictionaryReads() const { return m_dictionaryReads; }

    /** Accepts the user name \a user with \a password besides anonymous logins; call before start(). */
    void setLogin(const QByteArray &user, const QByteArray &password)
    {
        m_loginUser = user;
        m_loginPassword = password;
    }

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
               && addStructType(3000, 3001, "ST_Panel") && addStructType(3010, 3011, "ST_Inner")
               && (!m_grid || addStructType(3020, 3021, "ST_Grid"));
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

    /** Adds V_HMI.Grid below \a root: aCells[2,2] with iValue 1 to 4, elements as child nodes. */
    bool buildGrid(const UA_NodeId &root)
    {
        const UA_Byte rw = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        const UA_NodeId grid = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Grid"));
        const UA_NodeId cells = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Grid.aCells"));
        const QByteArray body = gridBody({1, 2, 3, 4});
        UA_ExtensionObject holder;
        if (!addVariable(grid, root, hasComponent, "Grid", UA_NODEID_NUMERIC(2, 3020),
                         structValue(3021, body, &holder), rw))
            return false;

        QByteArray bodies[4];
        UA_ExtensionObject elements[4];
        for (int i = 0; i < 4; ++i) {
            bodies[i] = QByteArray(1, char(i + 1)) + QByteArray(1, '\0');
            structValue(3011, bodies[i], &elements[i]);
        }
        UA_UInt32 dimensions[2] = {2, 2};
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text("aCells");
        attr.dataType = UA_NODEID_NUMERIC(2, 3010);
        attr.valueRank = 2;
        attr.arrayDimensions = dimensions;
        attr.arrayDimensionsSize = 2;
        attr.accessLevel = rw;
        attr.userAccessLevel = rw;
        UA_Variant_setArray(&attr.value, elements, 4, &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
        attr.value.arrayDimensions = dimensions;
        attr.value.arrayDimensionsSize = 2;
        if (UA_Server_addVariableNode(m_server, cells, grid, hasComponent,
                                      UA_QUALIFIEDNAME(3, const_cast<char *>("aCells")),
                                      UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr,
                                      nullptr, nullptr)
            != UA_STATUSCODE_GOOD)
            return false;
        for (int i = 0; i < 4; ++i) {
            const QByteArray element = cellId(i / 2 + 1, i % 2 + 1).mid(7).toUtf8(); // without ns=3;s=
            const QByteArray name = element.mid(int(sizeof("V_HMI.Grid.")) - 1);
            const QByteArray member = element + ".iValue";
            const UA_NodeId elementId = UA_NODEID_STRING(3, const_cast<char *>(element.constData()));
            UA_ExtensionObject elementHolder;
            UA_Int16 value = UA_Int16(i + 1);
            UA_Variant v;
            UA_Variant_setScalar(&v, &value, &UA_TYPES[UA_TYPES_INT16]);
            if (!addVariable(elementId, cells, hasComponent, name.constData(),
                             UA_NODEID_NUMERIC(2, 3010), structValue(3011, bodies[i], &elementHolder),
                             rw)
                || !addVariable(UA_NODEID_STRING(3, const_cast<char *>(member.constData())), elementId,
                                hasComponent, "iValue", UA_TYPES[UA_TYPES_INT16].typeId, v, rw))
                return false;
        }
        return true;
    }

    /** Adds the read-only dictionary variable \a id with \a value below \a parent. */
    bool addDictionaryVariable(const UA_NodeId &id, const UA_NodeId &parent, UA_UInt32 reference,
                               UA_UInt16 nameNamespace, const char *name, UA_UInt32 typeDefinition,
                               const UA_Variant &value)
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text(name);
        attr.dataType = value.type->typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        attr.userAccessLevel = UA_ACCESSLEVELMASK_READ;
        attr.value = value;
        return UA_Server_addVariableNode(m_server, id, parent, UA_NODEID_NUMERIC(0, reference),
                                         UA_QUALIFIEDNAME(nameNamespace, const_cast<char *>(name)),
                                         UA_NODEID_NUMERIC(0, typeDefinition), attr, nullptr, nullptr)
               == UA_STATUSCODE_GOOD;
    }

    /** Counts the reads of the type dictionary in the fixture \a context. */
    static void countDictionaryRead(UA_Server *, const UA_NodeId *, void *, const UA_NodeId *,
                                    void *context, const UA_NumericRange *, const UA_DataValue *)
    {
        ++static_cast<PlcFixture *>(context)->m_dictionaryReads;
    }

    /** Adds the type dictionary, its NamespaceUri and the description of ST_Panel. */
    bool buildDictionary()
    {
        const UA_NodeId dictionary = UA_NODEID_NUMERIC(2, 9000);
        const UA_NodeId description = UA_NODEID_STRING(2, const_cast<char *>("|desc|ST_Panel"));
        UA_ByteString bytes;
        bytes.length = size_t(kDictionaryBytes.size());
        bytes.data = reinterpret_cast<UA_Byte *>(const_cast<char *>(kDictionaryBytes.constData()));
        UA_String uri = UA_STRING(const_cast<char *>("urn:fixture:dictionary"));
        UA_String name = UA_STRING(const_cast<char *>("ST_Panel"));
        UA_Variant bytesValue;
        UA_Variant uriValue;
        UA_Variant nameValue;
        UA_Variant_setScalar(&bytesValue, &bytes, &UA_TYPES[UA_TYPES_BYTESTRING]);
        UA_Variant_setScalar(&uriValue, &uri, &UA_TYPES[UA_TYPES_STRING]);
        UA_Variant_setScalar(&nameValue, &name, &UA_TYPES[UA_TYPES_STRING]);
        UA_ExpandedNodeId target;
        UA_ExpandedNodeId_init(&target);
        target.nodeId = description;
        UA_ValueCallback counter;
        counter.onRead = countDictionaryRead;
        counter.onWrite = nullptr;
        return addDictionaryVariable(dictionary,
                                     UA_NODEID_NUMERIC(0, UA_NS0ID_OPCBINARYSCHEMA_TYPESYSTEM),
                                     UA_NS0ID_HASCOMPONENT, 2, "IecVarAccess",
                                     UA_NS0ID_DATATYPEDICTIONARYTYPE, bytesValue)
               && UA_Server_setNodeContext(m_server, dictionary, this) == UA_STATUSCODE_GOOD
               && UA_Server_setVariableNode_valueCallback(m_server, dictionary, counter)
                      == UA_STATUSCODE_GOOD
               && addDictionaryVariable(UA_NODEID_NUMERIC(2, 9001), dictionary,
                                        UA_NS0ID_HASPROPERTY, 0, "NamespaceUri",
                                        UA_NS0ID_PROPERTYTYPE, uriValue)
               && addDictionaryVariable(description, dictionary, UA_NS0ID_HASCOMPONENT, 2,
                                        "ST_Panel", UA_NS0ID_DATATYPEDESCRIPTIONTYPE, nameValue)
               && UA_Server_addReference(m_server, UA_NODEID_NUMERIC(2, 3001),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_HASDESCRIPTION), target, true)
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

        ok = ok && (!m_grid || buildGrid(root));

        if (ok && m_bulkNodes > 0) {
            const UA_NodeId bulk = UA_NODEID_STRING(3, const_cast<char *>("V_HMI.Bulk"));
            UA_ObjectAttributes folder = UA_ObjectAttributes_default;
            folder.displayName = text("Bulk");
            ok = UA_Server_addObjectNode(m_server, bulk, root, hasComponent,
                                         UA_QUALIFIEDNAME(3, const_cast<char *>("Bulk")),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), folder, nullptr, nullptr)
                 == UA_STATUSCODE_GOOD;
            for (int i = 1; ok && i <= m_bulkNodes; ++i) {
                const QByteArray id = "V_HMI.Bulk.v" + QByteArray::number(i);
                const QByteArray name = "v" + QByteArray::number(i);
                UA_Int32 number = i;
                UA_Variant_setScalar(&v, &number, &UA_TYPES[UA_TYPES_INT32]);
                ok = addVariable(UA_NODEID_STRING(3, const_cast<char *>(id.constData())), bulk, hasComponent,
                                 name.constData(), UA_TYPES[UA_TYPES_INT32].typeId, v, UA_ACCESSLEVELMASK_READ);
            }
        }
        return ok;
    }

    UA_UInt16 m_port = 0;             //!< TCP port of the server.
    UA_UInt32 m_maxNodesPerRead = 77; //!< MaxNodesPerRead of the server.
    UA_Server *m_server = nullptr;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_paused{false};
    int m_bulkNodes = 0; //!< Variables of the V_HMI.Bulk folder; 0 means no folder.
    std::atomic<int> m_dictionaryReads{0}; //!< Reads of the type dictionary's value.
    bool m_dictionary = false;  //!< Whether the type dictionary is added.
    bool m_grid = false;        //!< Whether V_HMI.Grid is added.
    QByteArray m_loginUser;     //!< Accepted user name; empty for anonymous logins only.
    QByteArray m_loginPassword; //!< Password of m_loginUser.
    std::thread m_thread;
};

#endif // PLCFIXTURE_H
