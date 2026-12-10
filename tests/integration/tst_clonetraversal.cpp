// Integration test for the clone traversal against an in-process open62541
// server whose address space is built for the cases the Server Studio runtime
// cannot produce: more than 5000 nodes, a node reachable through two parents,
// an unreadable variable with a child, a vendor String subtype, and the node
// limit, depth limit, timeout and cancel outcomes.

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMutex>
#include <QPointer>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

#include <QOpcUaClient>
#include <QOpcUaEndpointDescription>
#include <QOpcUaMultiDimensionalArray>
#include <QOpcUaNode>
#include <QOpcUaProvider>
#include <QOpcUaQualifiedName>

#include <open62541/plugin/accesscontrol_default.h>
#include <open62541/plugin/log_stdout.h>
#include <open62541/server.h>
#include <open62541/server_config_default.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

#include "core/addressspacesnapshot.h"
#include "core/browseprovider.h"
#include "core/cloneattributes.h"
#include "core/directbrowseconnection.h"
#include "core/clonebrowser.h"
#include "core/qtbrowseprovider.h"
#include "core/snapshotcompleteness.h"
#include "core/typedictionaryreader.h"
#include "qmlapi/opcuamanager.h"
#include "qmlapi/serversnapshotcontroller.h"
#include "qmlapi/serverstudio.h"
#include "serverproject/serverprojectserializer.h"
#include "serverproject/serverprojectvalidator.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif

using State = CloneCompletion::State;

namespace {

/*!
 * \internal
 * \brief TCP port of the embedded test server.
 */
constexpr UA_UInt16 kPort = 48441;

/*!
 * \internal
 * \brief Number of variables in the Bulk folder; above the former 5000-node cap.
 */
constexpr int kBulkCount = 5200;

/*!
 * \internal
 * \brief Numeric id of the vendor String subtype in the test namespace.
 */
constexpr UA_UInt32 kVendorStringId = 5000;

/*!
 * \internal
 * \brief Numeric id of the structure type ST_Button (no DataTypeDefinition).
 */
constexpr UA_UInt32 kButtonTypeId = 6000;

/*!
 * \internal
 * \brief Numeric id of the Default Binary encoding node of ST_Button.
 */
constexpr UA_UInt32 kButtonEncodingId = 6001;

/*!
 * \internal
 * \brief Numeric id of the type dictionary below OPC Binary.
 */
constexpr UA_UInt32 kDictionaryId = 9000;

/*!
 * \internal
 * \brief Numeric id of the NamespaceUri property of the type dictionary.
 */
constexpr UA_UInt32 kDictionaryUriId = 9001;

/*!
 * \internal
 * \brief Numeric id of the description of ST_Button in the type dictionary.
 */
constexpr UA_UInt32 kDescriptionId = 9002;

/*!
 * \internal
 * \brief Value of the type dictionary: not well-formed, with a NUL byte.
 */
const QByteArray kDictionaryBytes("<broken\0xml", 11);

/*!
 * \internal
 * \brief Makes the server refuse to read the value of the type dictionary.
 */
std::atomic<bool> gDictionaryFails{false};

/*!
 * \internal
 * \brief Makes the server take its time to read the value of the type dictionary.
 */
std::atomic<bool> gDictionarySlow{false};

/*!
 * \internal
 * \brief Set when the server starts to read the value of the type dictionary.
 */
std::atomic<bool> gDictionaryRead{false};

/*!
 * \internal
 * \brief Numeric id of the custom reference type HasLocalVar (a HasComponent subtype).
 */
constexpr UA_UInt32 kLocalVarRefId = 7000;

/*!
 * \internal
 * \brief Numeric id of the custom object type FB_Test.
 */
constexpr UA_UInt32 kFbTypeId = 7100;

/*!
 * \internal
 * \brief TCP port of the Server Studio runtime started from the cloned project.
 */
constexpr quint16 kRuntimePort = 48442;

/*!
 * \internal
 * \brief Returns whether \a nodeId names a node whose Browse the test server denies.
 *
 * Denied: Faults.Denied.
 */
bool isBrowseDenied(const UA_NodeId *nodeId)
{
    if (nodeId->identifierType != UA_NODEIDTYPE_STRING)
        return false;
    const std::string id(reinterpret_cast<const char *>(nodeId->identifier.string.data),
                         nodeId->identifier.string.length);
    return id == "Faults.Denied";
}

/*!
 * \internal
 * \brief User name whose session the test server closes after
 * gDropAfterBrowses Browses of that session.
 */
constexpr const char *kDropUser = "dropper";

/*!
 * \internal
 * \brief Browses of the kDropUser session after which it is closed; 0 disables it.
 */
std::atomic<int> gDropAfterBrowses{0};

/*!
 * \internal
 * \brief Set when the kDropUser session is to be closed by the server loop.
 */
std::atomic<bool> gDropRequested{false};

/*!
 * \internal
 * \brief Session of the last kDropUser login; used on the server thread only.
 */
UA_NodeId gDropSession = UA_NODEID_NULL;

/*!
 * \internal
 * \brief The default activateSession() of the server's access control.
 */
UA_StatusCode (*gDefaultActivateSession)(UA_Server *, UA_AccessControl *,
                                         const UA_EndpointDescription *, const UA_ByteString *,
                                         const UA_NodeId *, const UA_ExtensionObject *,
                                         void **) = nullptr;

/*!
 * \internal
 * \brief Access-control hook: activates the session and remembers a kDropUser session.
 * \param server The server.
 * \param ac Its access control.
 * \param endpoint Endpoint of the session.
 * \param certificate Remote certificate of the SecureChannel.
 * \param sessionId The session being activated.
 * \param token User identity token of the session.
 * \param sessionContext Receives the context of the session.
 */
UA_StatusCode activateSessionRecording(UA_Server *server, UA_AccessControl *ac,
                                       const UA_EndpointDescription *endpoint,
                                       const UA_ByteString *certificate,
                                       const UA_NodeId *sessionId,
                                       const UA_ExtensionObject *token, void **sessionContext)
{
    const UA_StatusCode status = gDefaultActivateSession(server, ac, endpoint, certificate,
                                                         sessionId, token, sessionContext);
    if (status == UA_STATUSCODE_GOOD && token->encoding == UA_EXTENSIONOBJECT_DECODED
        && token->content.decoded.type == &UA_TYPES[UA_TYPES_USERNAMEIDENTITYTOKEN]) {
        const auto *user =
            static_cast<const UA_UserNameIdentityToken *>(token->content.decoded.data);
        const UA_String dropUser = UA_STRING(const_cast<char *>(kDropUser));
        if (UA_String_equal(&user->userName, &dropUser)) {
            UA_NodeId_clear(&gDropSession);
            UA_NodeId_copy(sessionId, &gDropSession);
        }
    }
    return status;
}

/*!
 * \internal
 * \brief Enforced MaxNodesPerRead the server loop applies next; -1 when nothing is pending.
 */
std::atomic<int> gPendingReadLimit{-1};

/*!
 * \internal
 * \brief Enforced MaxNodesPerRead last applied by the server loop.
 */
std::atomic<int> gAppliedReadLimit{-1};

/*!
 * \internal
 * \brief MaxNodesPerBrowse the server loop applies next; -1 when nothing is pending.
 */
std::atomic<int> gPendingBrowseLimit{-1};

/*!
 * \internal
 * \brief MaxNodesPerBrowse last applied by the server loop.
 */
std::atomic<int> gAppliedBrowseLimit{-1};

/*!
 * \internal
 * \brief Whether reading MaxNodesPerBrowse is denied, so a client cannot learn the limit.
 */
std::atomic<bool> gHideBrowseLimit{false};

/*!
 * \internal
 * \brief The default getUserAccessLevel() of the server's access control.
 */
UA_Byte (*gDefaultUserAccessLevel)(UA_Server *, UA_AccessControl *, const UA_NodeId *, void *,
                                   const UA_NodeId *, void *) = nullptr;

/*!
 * \internal
 * \brief Access-control hook: hides MaxNodesPerBrowse while gHideBrowseLimit is set.
 * \param server The server.
 * \param ac Its access control.
 * \param sessionId Session asking.
 * \param sessionContext Context of that session.
 * \param nodeId Node whose access level is asked for.
 * \param nodeContext Context of that node.
 */
UA_Byte userAccessLevel(UA_Server *server, UA_AccessControl *ac, const UA_NodeId *sessionId,
                        void *sessionContext, const UA_NodeId *nodeId, void *nodeContext)
{
    const UA_NodeId limit = UA_NODEID_NUMERIC(
        0, UA_NS0ID_SERVER_SERVERCAPABILITIES_OPERATIONLIMITS_MAXNODESPERBROWSE);
    if (gHideBrowseLimit.load() && UA_NodeId_equal(nodeId, &limit))
        return 0;
    return gDefaultUserAccessLevel(server, ac, sessionId, sessionContext, nodeId, nodeContext);
}

/*!
 * \internal
 * \brief Access-control hook of the test server: denies the Browse of the nodes of isBrowseDenied().
 *
 * open62541 then answers such a Browse with BadUserAccessDenied. Also counts the
 * Browses of the kDropUser session and requests its closing (dropSessionAfter()).
 * \param sessionId Session asking to browse.
 * \param nodeId Node to browse.
 */
UA_Boolean allowBrowseNode(UA_Server *, UA_AccessControl *, const UA_NodeId *sessionId, void *,
                           const UA_NodeId *nodeId, void *)
{
    if (gDropAfterBrowses.load() > 0 && !UA_NodeId_isNull(&gDropSession)
        && UA_NodeId_equal(sessionId, &gDropSession) && --gDropAfterBrowses == 0)
        gDropRequested = true;
    return !isBrowseDenied(nodeId);
}

} // namespace

/*!
 * \internal
 * \brief open62541 server running its event loop in a background thread.
 *
 * Address space in the test namespace:
 * \list
 * \li Objects/Area (folder) with Plant and Other (folders).
 * \li Plant/Shared (folder), also organized by Other.
 * \li Plant/Locked (Int32, AccessLevel 0) with the readable child Locked/Inner.
 * \li Plant/Label (VendorString, a subtype of String, value "abc").
 * \li Objects/Bulk (folder) with kBulkCount Int32 variables.
 * \li Objects/Structs (folder) with Button (ST_Button, members xPressed and
 *     strText), Buttons (ST_Button[2], elements Buttons[1] and Buttons[2]) and
 *     Matrix (Int32[2,3]); ST_Button is a Structure subtype without definition,
 *     like the structures of CODESYS.
 * \endlist
 */
class EmbeddedServer
{
public:
    /*!
     * \brief Creates the server and its address space and starts the event loop.
     */
    bool start()
    {
        // Only errors are logged, so the test output stays readable.
        UA_ServerConfig config;
        memset(&config, 0, sizeof(config));
        config.logging = UA_Log_Stdout_new(UA_LOGLEVEL_ERROR);
        if (UA_ServerConfig_setMinimal(&config, kPort, nullptr) != UA_STATUSCODE_GOOD)
            return false;
        // Structure variables carry no value of their own, like on CODESYS.
        config.allowEmptyVariables = UA_RULEHANDLING_ACCEPT;
        // A user name token on SecurityPolicy None (password sent unencrypted),
        // like the WAGO/CODESYS PLC; anonymous login stays allowed.
        config.allowNonePolicyPassword = true;
        UA_UsernamePasswordLogin logins[2];
        logins[0].username = UA_STRING_STATIC("operator");
        logins[0].password = UA_STRING_STATIC("secret");
        logins[1].username = UA_STRING(const_cast<char *>(kDropUser));
        logins[1].password = UA_STRING_STATIC("drop");
        if (UA_AccessControl_default(&config, true, nullptr, 2, logins) != UA_STATUSCODE_GOOD)
            return false;
        config.accessControl.allowBrowseNode = allowBrowseNode;
        gDefaultActivateSession = config.accessControl.activateSession;
        config.accessControl.activateSession = activateSessionRecording;
        gDefaultUserAccessLevel = config.accessControl.getUserAccessLevel;
        config.accessControl.getUserAccessLevel = userAccessLevel;
        // The Bulk folder (5201 children) needs continuation points; a Browse
        // request carries at most 100 nodes, like on the PLC.
        config.maxReferencesPerNode = 1000;
        config.maxNodesPerBrowse = 100;
        // Published as OperationLimits/MaxNodesPerRead for the twin facts.
        config.maxNodesPerRead = 200;
        m_server = UA_Server_newWithConfig(&config);
        if (!m_server)
            return false;
        m_ns = UA_Server_addNamespace(m_server, "urn:opcuamanager:clonetraversal");
        if (!buildAddressSpace())
            return false;
        if (UA_Server_run_startup(m_server) != UA_STATUSCODE_GOOD)
            return false;
        m_running = true;
        m_thread = std::thread([this]() {
            while (m_running) {
                UA_Server_run_iterate(m_server, true);
                if (gDropRequested.exchange(false))
                    UA_Server_closeSession(m_server, &gDropSession);
                if (const int limit = gPendingBrowseLimit.exchange(-1); limit >= 0) {
                    UA_Server_getConfig(m_server)->maxNodesPerBrowse = UA_UInt32(limit);
                    gAppliedBrowseLimit = limit;
                }
                if (const int limit = gPendingReadLimit.exchange(-1); limit >= 0) {
                    UA_Server_getConfig(m_server)->maxNodesPerRead = UA_UInt32(limit);
                    gAppliedReadLimit = limit;
                }
                // An artificial delay after each iteration makes every request
                // wait, like a busy embedded PLC.
                if (const int delay = m_delayMs.load())
                    std::this_thread::sleep_for(std::chrono::milliseconds(delay));
            }
        });
        return true;
    }

    /*!
     * \brief Stops the event loop and deletes the server.
     */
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

    /*!
     * \brief Closes the next session of the user "dropper" after \a browses of
     * its Browse checks; 0 turns it off.
     */
    void dropSessionAfter(int browses) { gDropAfterBrowses = browses; }

    /*!
     * \brief Sets the enforced MaxNodesPerBrowse to \a limit and, with \a hidden,
     * denies reading it; returns once the server loop applied it.
     * \param limit Nodes per Browse request the server accepts; 0 is no limit.
     * \param hidden Whether reading MaxNodesPerBrowse is denied.
     */
    bool setBrowseLimit(int limit, bool hidden)
    {
        gHideBrowseLimit = hidden;
        gPendingBrowseLimit = limit;
        QElapsedTimer timer;
        timer.start();
        while (gAppliedBrowseLimit.load() != limit && timer.elapsed() < 5000)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return gAppliedBrowseLimit.load() == limit;
    }

    /*!
     * \brief Makes the server refuse Reads of more than \a limit attributes;
     * returns once the server loop applied it.
     * \param limit Attributes per Read request the server accepts; 0 is no limit.
     */
    bool setReadLimit(int limit)
    {
        gPendingReadLimit = limit;
        QElapsedTimer timer;
        timer.start();
        while (gAppliedReadLimit.load() != limit && timer.elapsed() < 5000)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return gAppliedReadLimit.load() == limit;
    }

    /*!
     * \brief Delays every server iteration by \a delayMs milliseconds; 0 turns it off.
     */
    void setDelayMs(int delayMs) { m_delayMs = delayMs; }

    /*!
     * \brief Returns the Qt OPC UA node id string of \a name in the test namespace.
     */
    QString nodeId(const char *name) const
    {
        return QStringLiteral("ns=%1;s=%2").arg(m_ns).arg(QString::fromLatin1(name));
    }

    /*!
     * \brief Returns the test namespace index.
     */
    UA_UInt16 ns() const { return m_ns; }

private:
    /*!
     * \brief Adds a folder \a name under \a parent.
     */
    bool addFolder(const char *name, const UA_NodeId &parent)
    {
        UA_ObjectAttributes attr = UA_ObjectAttributes_default;
        attr.displayName = UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>(name));
        return UA_Server_addObjectNode(
                   m_server, UA_NODEID_STRING(m_ns, const_cast<char *>(name)), parent,
                   UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                   UA_QUALIFIEDNAME(m_ns, const_cast<char *>(name)),
                   UA_NODEID_NUMERIC(0, UA_NS0ID_FOLDERTYPE), attr, nullptr, nullptr)
               == UA_STATUSCODE_GOOD;
    }

    /*!
     * \brief Adds the Int32 variable \a name with \a value and \a accessLevel under \a parent.
     */
    bool addInt32(const char *name, const UA_NodeId &parent, UA_Int32 value,
                  UA_Byte accessLevel, const UA_NodeId &referenceType)
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>(name));
        attr.dataType = UA_TYPES[UA_TYPES_INT32].typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        attr.accessLevel = accessLevel;
        attr.userAccessLevel = accessLevel;
        UA_Variant_setScalar(&attr.value, &value, &UA_TYPES[UA_TYPES_INT32]);
        return UA_Server_addVariableNode(
                   m_server, UA_NODEID_STRING(m_ns, const_cast<char *>(name)), parent,
                   referenceType, UA_QUALIFIEDNAME(m_ns, const_cast<char *>(name)),
                   UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, nullptr, nullptr)
               == UA_STATUSCODE_GOOD;
    }

    /*!
     * \brief Builds the address space described in the class documentation.
     */
    bool buildAddressSpace()
    {
        const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
        const UA_NodeId area = UA_NODEID_STRING(m_ns, const_cast<char *>("Area"));
        const UA_NodeId plant = UA_NODEID_STRING(m_ns, const_cast<char *>("Plant"));
        const UA_NodeId other = UA_NODEID_STRING(m_ns, const_cast<char *>("Other"));
        const UA_NodeId shared = UA_NODEID_STRING(m_ns, const_cast<char *>("Shared"));
        const UA_NodeId locked = UA_NODEID_STRING(m_ns, const_cast<char *>("Locked"));
        const UA_NodeId bulk = UA_NODEID_STRING(m_ns, const_cast<char *>("Bulk"));
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        const UA_Byte readWrite = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;

        bool ok = addFolder("Area", objects) && addFolder("Plant", area)
                  && addFolder("Other", area) && addFolder("Shared", plant)
                  && addFolder("Bulk", objects);
        // Second hierarchical reference: Other also organizes Shared.
        ok = ok
             && UA_Server_addReference(m_server, other, UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES),
                                       UA_EXPANDEDNODEID_STRING(m_ns, const_cast<char *>("Shared")),
                                       true)
                    == UA_STATUSCODE_GOOD;
        // Unreadable value with a readable child.
        ok = ok && addInt32("Locked", plant, 1, 0, hasComponent)
             && addInt32("Inner", locked, 5, readWrite, hasComponent);

        // Vendor String subtype and a variable of that type.
        UA_DataTypeAttributes typeAttr = UA_DataTypeAttributes_default;
        typeAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("VendorString"));
        ok = ok
             && UA_Server_addDataTypeNode(
                    m_server, UA_NODEID_NUMERIC(m_ns, kVendorStringId),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_STRING),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                    UA_QUALIFIEDNAME(m_ns, const_cast<char *>("VendorString")), typeAttr,
                    nullptr, nullptr)
                    == UA_STATUSCODE_GOOD;
        UA_VariableAttributes labelAttr = UA_VariableAttributes_default;
        labelAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Label"));
        labelAttr.dataType = UA_NODEID_NUMERIC(m_ns, kVendorStringId);
        labelAttr.valueRank = UA_VALUERANK_SCALAR;
        labelAttr.accessLevel = readWrite;
        UA_String label = UA_STRING(const_cast<char *>("abc"));
        UA_Variant_setScalar(&labelAttr.value, &label, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok
             && UA_Server_addVariableNode(
                    m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Label")), plant,
                    hasComponent, UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Label")),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), labelAttr, nullptr,
                    nullptr)
                    == UA_STATUSCODE_GOOD;

        ok = ok && buildStructures() && buildTables() && buildFaults() && buildLeaks()
             && buildCatalog() && buildDictionary();

        // Children added in an order that differs from the alphabetical one.
        const UA_NodeId order = UA_NODEID_STRING(m_ns, const_cast<char *>("Order"));
        ok = ok && addFolder("Order", objects)
             && addInt32("Order.Zeta", order, 1, readWrite, hasComponent)
             && addInt32("Order.Alpha", order, 2, readWrite, hasComponent)
             && addInt32("Order.Mid", order, 3, readWrite, hasComponent);

        for (int i = 0; ok && i < kBulkCount; ++i) {
            const QByteArray name = QByteArrayLiteral("Bulk.V") + QByteArray::number(i);
            ok = addInt32(name.constData(), bulk, i, readWrite, hasComponent);
        }
        // A child of the last scalar, behind the leaf probes: only a strict
        // traversal (or browseScalarLeaves) finds it.
        const QByteArray last = QByteArrayLiteral("Bulk.V") + QByteArray::number(kBulkCount - 1);
        ok = ok
             && addInt32((last + ".Note").constData(),
                         UA_NODEID_STRING(m_ns, const_cast<char *>(last.constData())), 1,
                         readWrite, hasComponent);
        return ok;
    }

    /*!
     * \brief Adds a variable \a name of \a dataType and \a valueRank without a value.
     */
    bool addEmptyVariable(const char *name, const UA_NodeId &parent, const UA_NodeId &dataType,
                          UA_Int32 valueRank, UA_UInt32 length)
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>(name));
        attr.dataType = dataType;
        attr.valueRank = valueRank;
        UA_UInt32 dimensions[1] = {length};
        if (valueRank == 1) {
            attr.arrayDimensions = dimensions;
            attr.arrayDimensionsSize = 1;
        }
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        const UA_StatusCode status = UA_Server_addVariableNode(
            m_server, UA_NODEID_STRING(m_ns, const_cast<char *>(name)), parent,
            UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
            UA_QUALIFIEDNAME(m_ns, const_cast<char *>(name)),
            UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, nullptr, nullptr);
        if (status != UA_STATUSCODE_GOOD)
            qWarning("adding %s failed: %s", name, UA_StatusCode_name(status));
        return status == UA_STATUSCODE_GOOD;
    }

    /*!
     * \brief Adds the Structs folder: a structure, an array of structures and a 2-D array.
     */
    /*!
     * \brief Adds the Catalog folder: types a twin must recreate, used by its nodes.
     *
     * HasLocalVar (ReferenceType, subtype of HasComponent, inverse LocalVarOf),
     * FB_Test (ObjectType), the Default Binary encoding of ST_Button, and the
     * nodes Catalog.Fb (FB_Test, referenced by HasLocalVar), Catalog.Label2
     * (VendorString) and Catalog.Button2 (ST_Button).
     */
    bool buildCatalog()
    {
        const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
        const UA_NodeId catalog = UA_NODEID_STRING(m_ns, const_cast<char *>("Catalog"));
        const UA_NodeId localVar = UA_NODEID_NUMERIC(m_ns, kLocalVarRefId);
        const UA_NodeId fbType = UA_NODEID_NUMERIC(m_ns, kFbTypeId);
        if (!addFolder("Catalog", objects))
            return false;

        UA_ReferenceTypeAttributes refAttr = UA_ReferenceTypeAttributes_default;
        refAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("HasLocalVar"));
        refAttr.inverseName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("LocalVarOf"));
        UA_ObjectTypeAttributes fbAttr = UA_ObjectTypeAttributes_default;
        fbAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("FB_Test"));
        UA_ObjectAttributes encodingAttr = UA_ObjectAttributes_default;
        encodingAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Default Binary"));
        UA_ObjectAttributes instanceAttr = UA_ObjectAttributes_default;
        instanceAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Fb"));
        const UA_NodeId buttonType = UA_NODEID_NUMERIC(m_ns, kButtonTypeId);
        const UA_NodeId encoding = UA_NODEID_NUMERIC(m_ns, kButtonEncodingId);
        bool ok =
            UA_Server_addReferenceTypeNode(
                m_server, localVar, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                UA_QUALIFIEDNAME(m_ns, const_cast<char *>("HasLocalVar")), refAttr, nullptr,
                nullptr)
                == UA_STATUSCODE_GOOD
            && UA_Server_addObjectTypeNode(
                   m_server, fbType, UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE),
                   UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                   UA_QUALIFIEDNAME(m_ns, const_cast<char *>("FB_Test")), fbAttr, nullptr, nullptr)
                   == UA_STATUSCODE_GOOD
            // The encoding object hangs below the type; HasEncoding names it.
            && UA_Server_addObjectNode(
                   m_server, encoding, buttonType, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                   UA_QUALIFIEDNAME(0, const_cast<char *>("Default Binary")),
                   UA_NODEID_NUMERIC(0, UA_NS0ID_DATATYPEENCODINGTYPE), encodingAttr, nullptr,
                   nullptr)
                   == UA_STATUSCODE_GOOD
            && UA_Server_addReference(m_server, buttonType,
                                      UA_NODEID_NUMERIC(0, UA_NS0ID_HASENCODING),
                                      UA_EXPANDEDNODEID_NUMERIC(m_ns, kButtonEncodingId), true)
                   == UA_STATUSCODE_GOOD
            && UA_Server_addObjectNode(
                   m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Catalog.Fb")), catalog,
                   localVar, UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Fb")), fbType,
                   instanceAttr, nullptr, nullptr)
                   == UA_STATUSCODE_GOOD;

        UA_VariableAttributes labelAttr = UA_VariableAttributes_default;
        labelAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Label2"));
        labelAttr.dataType = UA_NODEID_NUMERIC(m_ns, kVendorStringId);
        labelAttr.valueRank = UA_VALUERANK_SCALAR;
        UA_String label = UA_STRING(const_cast<char *>("xyz"));
        UA_Variant_setScalar(&labelAttr.value, &label, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok
             && UA_Server_addVariableNode(
                    m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Catalog.Label2")),
                    catalog, UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                    UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Label2")),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), labelAttr, nullptr,
                    nullptr)
                    == UA_STATUSCODE_GOOD;
        return ok
               && addEmptyVariable("Catalog.Button2", catalog, buttonType, UA_VALUERANK_SCALAR, 0);
    }

    /*!
     * \brief Data-source read of the type dictionary; fails while gDictionaryFails is set.
     */
    static UA_StatusCode readDictionary(UA_Server *, const UA_NodeId *, void *, const UA_NodeId *,
                                        void *, UA_Boolean, const UA_NumericRange *,
                                        UA_DataValue *value)
    {
        gDictionaryRead = true;
        if (gDictionarySlow)
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (gDictionaryFails) {
            value->hasStatus = true;
            value->status = UA_STATUSCODE_BADRESPONSETOOLARGE;
            return UA_STATUSCODE_GOOD;
        }
        UA_ByteString bytes;
        bytes.length = size_t(kDictionaryBytes.size());
        bytes.data = reinterpret_cast<UA_Byte *>(const_cast<char *>(kDictionaryBytes.constData()));
        value->hasValue = true;
        return UA_Variant_setScalarCopy(&value->value, &bytes, &UA_TYPES[UA_TYPES_BYTESTRING]);
    }

    /*!
     * \brief Adds a type dictionary below OPC Binary: its NamespaceUri and the
     * description of ST_Button, which the Default Binary encoding names.
     */
    bool buildDictionary()
    {
        const auto text = [](const char *value) {
            return UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>(value));
        };
        const UA_NodeId dictionary = UA_NODEID_NUMERIC(m_ns, kDictionaryId);
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = text("TestDictionary");
        attr.dataType = UA_TYPES[UA_TYPES_BYTESTRING].typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        bool ok = UA_Server_addDataSourceVariableNode(
                      m_server, dictionary, UA_NODEID_NUMERIC(0, UA_NS0ID_OPCBINARYSCHEMA_TYPESYSTEM),
                      UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                      UA_QUALIFIEDNAME(m_ns, const_cast<char *>("TestDictionary")),
                      UA_NODEID_NUMERIC(0, UA_NS0ID_DATATYPEDICTIONARYTYPE), attr,
                      UA_DataSource{readDictionary, nullptr}, nullptr, nullptr)
                  == UA_STATUSCODE_GOOD;

        attr = UA_VariableAttributes_default;
        attr.displayName = text("NamespaceUri");
        attr.dataType = UA_TYPES[UA_TYPES_STRING].typeId;
        attr.valueRank = UA_VALUERANK_SCALAR;
        UA_String uri = UA_STRING(const_cast<char *>("urn:test:dictionary"));
        UA_Variant_setScalar(&attr.value, &uri, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok
             && UA_Server_addVariableNode(
                    m_server, UA_NODEID_NUMERIC(m_ns, kDictionaryUriId), dictionary,
                    UA_NODEID_NUMERIC(0, UA_NS0ID_HASPROPERTY),
                    UA_QUALIFIEDNAME(0, const_cast<char *>("NamespaceUri")),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_PROPERTYTYPE), attr, nullptr, nullptr)
                    == UA_STATUSCODE_GOOD;

        attr.displayName = text("ST_Button");
        UA_String description = UA_STRING(const_cast<char *>("ST_Button"));
        UA_Variant_setScalar(&attr.value, &description, &UA_TYPES[UA_TYPES_STRING]);
        return ok
               && UA_Server_addVariableNode(
                      m_server, UA_NODEID_NUMERIC(m_ns, kDescriptionId), dictionary,
                      UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                      UA_QUALIFIEDNAME(m_ns, const_cast<char *>("ST_Button")),
                      UA_NODEID_NUMERIC(0, UA_NS0ID_DATATYPEDESCRIPTIONTYPE), attr, nullptr,
                      nullptr)
                      == UA_STATUSCODE_GOOD
               && UA_Server_addReference(m_server, UA_NODEID_NUMERIC(m_ns, kButtonEncodingId),
                                         UA_NODEID_NUMERIC(0, UA_NS0ID_HASDESCRIPTION),
                                         UA_EXPANDEDNODEID_NUMERIC(m_ns, kDescriptionId), true)
                      == UA_STATUSCODE_GOOD;
    }

    bool buildStructures()
    {
        const UA_NodeId structs = UA_NODEID_STRING(m_ns, const_cast<char *>("Structs"));
        const UA_NodeId buttonType = UA_NODEID_NUMERIC(m_ns, kButtonTypeId);
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        if (!addFolder("Structs", UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER)))
            return false;

        UA_DataTypeAttributes typeAttr = UA_DataTypeAttributes_default;
        typeAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("ST_Button"));
        if (UA_Server_addDataTypeNode(m_server, buttonType,
                                      UA_NODEID_NUMERIC(0, UA_NS0ID_STRUCTURE),
                                      UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE),
                                      UA_QUALIFIEDNAME(m_ns, const_cast<char *>("ST_Button")),
                                      typeAttr, nullptr, nullptr)
            != UA_STATUSCODE_GOOD)
            return false;

        const UA_Byte readOnly = UA_ACCESSLEVELMASK_READ;
        bool ok = addEmptyVariable("Button", structs, buttonType, UA_VALUERANK_SCALAR, 0);
        const UA_NodeId button = UA_NODEID_STRING(m_ns, const_cast<char *>("Button"));
        ok = ok && addInt32("Button.Count", button, 3, readOnly, hasComponent);
        // A function block instance inside the structure, as CODESYS publishes
        // fbProduct inside stRecipe: an Object below a Variable.
        if (ok) {
            UA_ObjectAttributes fbAttr = UA_ObjectAttributes_default;
            fbAttr.displayName =
                UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Fb"));
            const UA_StatusCode fbStatus = UA_Server_addObjectNode(
                m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Button.Fb")), button,
                hasComponent, UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Fb")),
                UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), fbAttr, nullptr, nullptr);
            if (fbStatus != UA_STATUSCODE_GOOD)
                qWarning("adding Button.Fb failed: %s", UA_StatusCode_name(fbStatus));
            ok = fbStatus == UA_STATUSCODE_GOOD
                 && addInt32("Button.Fb.Speed",
                             UA_NODEID_STRING(m_ns, const_cast<char *>("Button.Fb")), 7,
                             readOnly, hasComponent);
        }

        UA_VariableAttributes textAttr = UA_VariableAttributes_default;
        textAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("strText"));
        textAttr.dataType = UA_TYPES[UA_TYPES_STRING].typeId;
        textAttr.valueRank = UA_VALUERANK_SCALAR;
        textAttr.accessLevel = readOnly;
        UA_String text = UA_STRING(const_cast<char *>("HMI Btn"));
        UA_Variant_setScalar(&textAttr.value, &text, &UA_TYPES[UA_TYPES_STRING]);
        ok = ok
             && UA_Server_addVariableNode(
                    m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Button.strText")),
                    button, hasComponent, UA_QUALIFIEDNAME(m_ns, const_cast<char *>("strText")),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), textAttr, nullptr,
                    nullptr)
                    == UA_STATUSCODE_GOOD;

        ok = ok && addEmptyVariable("Buttons", structs, buttonType, 1, 2);
        const UA_NodeId buttons = UA_NODEID_STRING(m_ns, const_cast<char *>("Buttons"));
        ok = ok && addEmptyVariable("Buttons[1]", buttons, buttonType, UA_VALUERANK_SCALAR, 0)
             && addEmptyVariable("Buttons[2]", buttons, buttonType, UA_VALUERANK_SCALAR, 0);

        // Int32[2,3] with ArrayDimensions on both the node and the value.
        UA_VariableAttributes matrixAttr = UA_VariableAttributes_default;
        matrixAttr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Matrix"));
        matrixAttr.dataType = UA_TYPES[UA_TYPES_INT32].typeId;
        matrixAttr.valueRank = 2;
        UA_UInt32 dimensions[2] = {2, 3};
        matrixAttr.arrayDimensions = dimensions;
        matrixAttr.arrayDimensionsSize = 2;
        matrixAttr.accessLevel = readOnly;
        UA_Int32 values[6] = {1, 2, 3, 4, 5, 6};
        UA_Variant_setArray(&matrixAttr.value, values, 6, &UA_TYPES[UA_TYPES_INT32]);
        matrixAttr.value.arrayDimensions = dimensions;
        matrixAttr.value.arrayDimensionsSize = 2;
        ok = ok
             && UA_Server_addVariableNode(
                    m_server, UA_NODEID_STRING(m_ns, const_cast<char *>("Matrix")), structs,
                    hasComponent, UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Matrix")),
                    UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), matrixAttr, nullptr,
                    nullptr)
                    == UA_STATUSCODE_GOOD;
        return ok;
    }

    /*!
     * \brief Adds the variable \a id named \a browseName below \a parent.
     *
     * A \a dataType of Int32 gets \a value; any other type (a structure) has no
     * value. \a length > 0 makes it a one-dimensional array of that length.
     */
    bool addNamed(const std::string &id, const std::string &browseName, const UA_NodeId &parent,
                  const UA_NodeId &dataType, UA_Int32 value = 0, UA_UInt32 length = 0)
    {
        UA_VariableAttributes attr = UA_VariableAttributes_default;
        attr.displayName = UA_LOCALIZEDTEXT(const_cast<char *>("en-US"),
                                            const_cast<char *>(browseName.c_str()));
        attr.dataType = dataType;
        attr.valueRank = length > 0 ? UA_VALUERANK_ONE_DIMENSION : UA_VALUERANK_SCALAR;
        UA_UInt32 dimensions[1] = {length};
        if (length > 0) {
            attr.arrayDimensions = dimensions;
            attr.arrayDimensionsSize = 1;
        }
        attr.accessLevel = UA_ACCESSLEVELMASK_READ;
        if (UA_NodeId_equal(&dataType, &UA_TYPES[UA_TYPES_INT32].typeId))
            UA_Variant_setScalar(&attr.value, &value, &UA_TYPES[UA_TYPES_INT32]);
        const UA_StatusCode status = UA_Server_addVariableNode(
            m_server, UA_NODEID_STRING(m_ns, const_cast<char *>(id.c_str())), parent,
            UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
            UA_QUALIFIEDNAME(m_ns, const_cast<char *>(browseName.c_str())),
            UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE), attr, nullptr, nullptr);
        if (status != UA_STATUSCODE_GOOD)
            qWarning("adding %s failed: %s", id.c_str(), UA_StatusCode_name(status));
        return status == UA_STATUSCODE_GOOD;
    }

    /*!
     * \brief Adds the Faults folder with the object Faults.Denied and its child
     *        Faults.Denied.Child.
     *
     * The Browse of Faults.Denied is denied by allowBrowseNode().
     */
    bool buildFaults()
    {
        const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
        const UA_NodeId faults = UA_NODEID_STRING(m_ns, const_cast<char *>("Faults"));
        const UA_NodeId denied = UA_NODEID_STRING(m_ns, const_cast<char *>("Faults.Denied"));
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        const UA_Byte readWrite = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
        if (!addFolder("Faults", objects))
            return false;
        UA_ObjectAttributes attr = UA_ObjectAttributes_default;
        attr.displayName =
            UA_LOCALIZEDTEXT(const_cast<char *>("en-US"), const_cast<char *>("Faults.Denied"));
        bool ok = UA_Server_addObjectNode(
                      m_server, denied, faults, hasComponent,
                      UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Faults.Denied")),
                      UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE), attr, nullptr, nullptr)
                  == UA_STATUSCODE_GOOD;
        ok = ok && addInt32("Faults.Denied.Child", denied, 1, readWrite, hasComponent);
        return ok;
    }

    /*!
     * \brief Adds the Leaks folder: the array Leaks.Ints (Int32[3], elements
     *        Leaks.Ints[1..3]) and, three folders deeper, the scalars Leaks.S0 .. Leaks.S9.
     *
     * The array elements are scalars that settle before the deep scalars, so
     * with a small leaf probe count they would take every probe slot.
     */
    bool buildLeaks()
    {
        const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
        const UA_NodeId hasComponent = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
        const UA_Byte readWrite = UA_ACCESSLEVELMASK_READ | UA_ACCESSLEVELMASK_WRITE;
        const auto id = [this](const char *name) {
            return UA_NODEID_STRING(m_ns, const_cast<char *>(name));
        };
        bool ok = addFolder("Leaks", objects) && addFolder("Leaks.A", id("Leaks"))
                  && addFolder("Leaks.B", id("Leaks.A")) && addFolder("Leaks.C", id("Leaks.B"));
        ok = ok && addEmptyVariable("Leaks.Ints", id("Leaks"), UA_TYPES[UA_TYPES_INT32].typeId, 1, 3);
        for (int i = 1; ok && i <= 3; ++i) {
            const QByteArray name = QByteArrayLiteral("Leaks.Ints[") + QByteArray::number(i) + "]";
            ok = addInt32(name.constData(), id("Leaks.Ints"), i, readWrite, hasComponent);
        }
        for (int i = 0; ok && i < 10; ++i) {
            const QByteArray name = QByteArrayLiteral("Leaks.S") + QByteArray::number(i);
            ok = addInt32(name.constData(), id("Leaks.C"), i, readWrite, hasComponent);
        }
        return ok;
    }

    /*!
     * \brief Adds the Tables folder with arrays of structures named like CODESYS publishes them.
     *
     * Rows[1..50] (ST_Button) each have Count (= index) and Cells[1..3] with Flag
     * (= index); Rows[7] has no Count, so a copy of the template differs from the
     * server. Odd[1..3] has element NodeIds outside the "<array>[i]" pattern, and
     * Fbs[1..3] elements contain an Object.
     */
    bool buildTables()
    {
        const UA_NodeId objects = UA_NODEID_NUMERIC(0, UA_NS0ID_OBJECTSFOLDER);
        const UA_NodeId buttonType = UA_NODEID_NUMERIC(m_ns, kButtonTypeId);
        const UA_NodeId int32Type = UA_TYPES[UA_TYPES_INT32].typeId;
        const auto id = [this](const std::string &text) {
            return UA_NODEID_STRING(m_ns, const_cast<char *>(text.c_str()));
        };
        if (!addFolder("Tables", objects))
            return false;
        const std::string tables = "Tables";

        bool ok = addNamed("Rows", "Rows", id(tables), buttonType, 0, 50);
        for (int i = 1; ok && i <= 50; ++i) {
            const std::string row = "Rows[" + std::to_string(i) + "]";
            ok = addNamed(row, row, id("Rows"), buttonType);
            if (ok && i != 7)
                ok = addNamed(row + ".Count", "Count", id(row), int32Type, i);
            ok = ok && addNamed(row + ".Cells", "Cells", id(row), buttonType, 0, 3);
            // CODESYS publishes array properties with a "|vprop|" NodeId prefix.
            ok = ok && addNamed("|vprop|" + row + ".Cells.Dimensions", "Dimensions",
                                id(row + ".Cells"), int32Type, 1);
            for (int j = 1; ok && j <= 3; ++j) {
                const std::string cell = row + ".Cells[" + std::to_string(j) + "]";
                ok = addNamed(cell, "Cells[" + std::to_string(j) + "]", id(row + ".Cells"),
                              buttonType)
                     && addNamed(cell + ".Flag", "Flag", id(cell), int32Type, j);
            }
        }

        ok = ok && addNamed("Odd", "Odd", id(tables), buttonType, 0, 3);
        for (int i = 1; ok && i <= 3; ++i) {
            const std::string element = "OddElement" + std::to_string(i);
            ok = addNamed(element, "Odd[" + std::to_string(i) + "]", id("Odd"), buttonType)
                 && addNamed(element + ".X", "X", id(element), int32Type, i);
        }

        ok = ok && addNamed("Fbs", "Fbs", id(tables), buttonType, 0, 3);
        for (int i = 1; ok && i <= 3; ++i) {
            const std::string element = "Fbs[" + std::to_string(i) + "]";
            ok = addNamed(element, element, id("Fbs"), buttonType);
            UA_ObjectAttributes fbAttr = UA_ObjectAttributes_default;
            fbAttr.displayName = UA_LOCALIZEDTEXT(const_cast<char *>("en-US"),
                                                  const_cast<char *>("Fb"));
            ok = ok
                 && UA_Server_addObjectNode(m_server, id(element + ".Fb"), id(element),
                                            UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                                            UA_QUALIFIEDNAME(m_ns, const_cast<char *>("Fb")),
                                            UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE),
                                            fbAttr, nullptr, nullptr)
                        == UA_STATUSCODE_GOOD
                 && addNamed(element + ".Fb.Speed", "Speed", id(element + ".Fb"), int32Type, i);
        }
        return ok;
    }

    UA_Server *m_server = nullptr;      //!< The embedded server.
    UA_UInt16 m_ns = 0;                 //!< Index of the test namespace.
    std::atomic<bool> m_running{false}; //!< Keeps the event loop running.
    std::atomic<int> m_delayMs{0};      //!< Artificial delay per iteration.
    std::thread m_thread;               //!< Runs the event loop.
};

/*!
    \internal
    \brief Browse provider that loses its connection on the first request.

    Delivers nothing: the first browse() call is answered with lost(), so the
    traversal must switch to the Qt provider and re-issue the request there.
*/
class LosingBrowseProvider : public BrowseProvider
{
    Q_OBJECT

public:
    using BrowseProvider::BrowseProvider;

    QString name() const override { return QStringLiteral("fake"); }
    int maxBatchSize() const override { return 8; }
    int maxInFlight() const override { return 1; }

    bool browse(const QStringList &nodeIds) override
    {
        Q_UNUSED(nodeIds);
        QMetaObject::invokeMethod(
            this, [this]() { emit lost(QStringLiteral("test")); }, Qt::QueuedConnection);
        return true;
    }

    void cancel() override {}
};

/*!
    \internal
    \brief Browse provider that forwards to the Qt provider and records the read backlog.

    Samples the traversal's read backlog (variables queued for a read or in
    one) at every browse() call, so a test can check that Browse waits for reads.
*/
class RecordingBrowseProvider : public BrowseProvider
{
    Q_OBJECT

public:
    /*! Creates a provider that browses through \a client. */
    explicit RecordingBrowseProvider(QOpcUaClient *client)
        : m_inner(new QtBrowseProvider(client, 4, this))
    {
        connect(m_inner, &BrowseProvider::browsed, this, &BrowseProvider::browsed);
        connect(m_inner, &BrowseProvider::serviceRequestSent, this,
                &BrowseProvider::serviceRequestSent);
        connect(m_inner, &BrowseProvider::lost, this, &BrowseProvider::lost);
    }

    /*! Sets the traversal whose read backlog is sampled to \a browser. */
    void setBrowser(const CloneBrowser *browser) { m_browser = browser; }

    QString name() const override { return QStringLiteral("recording"); }
    int maxBatchSize() const override { return m_inner->maxBatchSize(); }
    int maxInFlight() const override { return m_inner->maxInFlight(); }

    bool browse(const QStringList &nodeIds) override
    {
        if (m_browser) {
            const CloneProgress progress = m_browser->progressSnapshot();
            backlogs.append(progress.metadataQueued + progress.valuesQueued + progress.reading);
        }
        return m_inner->browse(nodeIds);
    }

    void cancel() override { m_inner->cancel(); }

    QList<int> backlogs; //!< Read backlog at each browse() call.

private:
    QtBrowseProvider *m_inner = nullptr;   //!< Answers the requests.
    const CloneBrowser *m_browser = nullptr; //!< Traversal whose backlog is sampled.
};

/*!
    \internal
    \brief Browse provider that never answers.

    Keeps a traversal running with its Browse in flight, so a test can end the
    read session underneath it.
*/
class StallingBrowseProvider : public BrowseProvider
{
    Q_OBJECT

public:
    using BrowseProvider::BrowseProvider;

    QString name() const override { return QStringLiteral("stalling"); }
    int maxBatchSize() const override { return 8; }
    int maxInFlight() const override { return 1; }

    bool browse(const QStringList &nodeIds) override
    {
        Q_UNUSED(nodeIds);
        ++calls;
        return true;
    }

    void cancel() override {}

    int calls = 0; //!< browse() calls so far.
};

/*! Verifies completeness reporting and node capture of CloneBrowser. */
class CloneTraversalTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    /*! More than 5000 nodes are captured completely with the default limits. */
    void capturesLargeAddressSpace();

    /*! A node with two hierarchical parents is captured once with both recorded. */
    void recordsAdditionalParents();

    /*!
        Scalar variables of a simple type are no longer browsed once the probe
        of their TypeDefinition found no children; every variable is still
        captured with its value, in about one read request per 16 variables.
    */
    void skipsLeafBrowsesAfterProbe();

    /*!
        Arrays of structures that follow the CODESYS NodeId pattern are built
        from their first element and verified by reading; an element that differs
        from the template is browsed instead.
    */
    void expandsArraysFromTemplate();

    /*!
        Built nodes that copy their template's metadata end with the same
        attributes as built nodes whose metadata is read, in fewer read requests,
        and a node missing on the server is still found by its Value or DataType.
    */
    void copiesTemplateMetadata();

    /*! Arrays outside the NodeId pattern or with an Object in the template are browsed. */
    void browsesArraysThatCannotBeExpanded();

    /*! maxArrayElements captures only the first elements of an array and reports the rest. */
    void limitsArrayElements();

    /*! browseScalarLeaves browses every variable, as before. */
    void browsesAllLeavesWhenRequested();

    /*!
        A probe that finds children of a scalar variable makes its
        TypeDefinition "always browse"; without a probe such children are lost.
    */
    void probeKeepsChildrenOfScalars();

    /*! A variable whose value cannot be read is still browsed for its children. */
    void browsesChildrenOfUnreadableVariable();

    /*! A vendor subtype of String resolves to String and keeps its id and name. */
    void resolvesVendorStringSubtype();

    /*! Structure variables get no Value read; their members and other variables do. */
    void skipsValueOfStructures();

    /*! captureRoot captures an object root first and records reference types. */
    void capturesObjectRoot();

    /*! captureRoot on a variable reads the root's own metadata as well. */
    void capturesVariableRoot();

    /*! readValues off captures metadata only and reads no value at all. */
    void skipsAllValuesWhenDisabled();

    /*! The completion carries the endpoint and the server's BuildInfo. */
    void readsServerIdentity();

    /*!
        Characterizes a Qt OPC UA limitation: the server denies the Browse of
        Faults.Denied (BadUserAccessDenied), but the open62541 backend reports a
        result without references as Good, so the node looks browsed without
        children. If this test fails, Qt reports the status now and the browse
        outcome should become Failed.
    */
    void deniedBrowseLooksEmptyThroughQt();

    /*! Every captured node ends with a browse outcome other than Pending. */
    void everyNodeHasABrowseOutcome();

    /*! Nodes built from a template element name the node they were copied from. */
    void templateNodesNameTheirTemplate();

    /*! Strict browses every variable, so a child behind the leaf probes is found. */
    void strictBrowsesEveryVariable();

    /*! The Clone profile keeps its leaf probes and misses that child. */
    void cloneProfileStillProbes();

    /*! Strict builds no node from a template; every element is browsed. */
    void strictBuildsNoTemplates();

    /*! Strict ignores maxArrayElements and captures every element. */
    void strictIgnoresArrayLimit();

    /*! One structure Value per DataType is read as its probe, even without values. */
    void probesOneStructureValuePerType();

    /*! Template-deferred array elements never take a leaf probe slot, so nothing stays undecided. */
    void deferredElementsDoNotLeakProbes();

    /*! A provider that is lost is replaced by the Qt provider without losing nodes. */
    void switchesProviderWhenLost();

    /*!
        No Browse call starts while CloneOptions::browsePauseReadBacklog
        variables wait for reads, and the paced traversal still captures everything.
    */
    void pausesBrowseWhileReadsBacklog();

    /*! A traversal whose read session is lost ends at once as SessionLost. */
    void endsWhenReadSessionIsLost();

    /*! Every captured node records its position in its parent's Browse result. */
    void recordsBrowseOrder();

    /*! A node whose children the node limit dropped is marked. */
    void marksChildrenCutByNodeLimit();

    /*! With twin facts, the server's operation limits are captured. */
    void capturesServerFacts();

    /*! With twin facts, the path from Objects to the root is captured. */
    void capturesAncestors();

    /*! The session's authentication is recorded without a password. */
    void recordsSessionAuthentication();

    /*! With twin facts, every non-standard type the nodes reference is described. */
    void capturesTypeCatalog();

    /*! With twin facts, the type dictionaries are captured with their values. */
    void capturesTypeDictionaries();

    /*! The dictionaries depend neither on the values nor on the node limit of the snapshot. */
    void dictionaryIndependentOfValuesAndLimit();

    /*! A dictionary the server refuses to read is counted and changes nothing else. */
    void dictionaryReadErrorIsCounted();

    /*! Reads the server refuses as too large are repeated in smaller parts. */
    void dictionaryReadIsSplit();

    /*! A dictionary too large to send costs its own value only. */
    void dictionaryTooLargeKeepsTheRest();

    /*! Without twin facts, or with facts alone, no dictionary is captured. */
    void noTwinFactsNoDictionary();

    /*! A reader without a client finishes at once. */
    void readerWithoutClient();

    /*! The direct session reports a refused Browse as Failed with its status. */
    void directBrowseRecordsDeniedBrowse();

    /*! The direct session captures the same nodes and references as Qt OPC UA. */
    void directMatchesQtResults_data();
    /*! The direct session captures the same nodes and references as Qt OPC UA. */
    void directMatchesQtResults();

    /*! The direct session browses many nodes per Browse request. */
    void directBatchesBrowseRequests();

    /*! A Browse answered with a continuation point is completed with BrowseNext. */
    void directCompletesContinuationPoints();

    /*! An unreachable direct session falls back to Qt OPC UA. */
    void directFallsBackWhenUnreachable();

    /*! The direct session logs in with a plain user name; a wrong password falls back. */
    void directUserNameSession();

    /*! Cancel during a direct traversal ends it promptly. */
    void directCancelEndsPromptly();

    /*! A direct session lost mid-traversal is replaced by Qt OPC UA without losing nodes. */
    void directSwitchesToQtWhenSessionLost();

    /*! The password of a direct user name session appears neither in the log nor in the snapshot. */
    void directPasswordNotInSnapshotOrLog();

    /*! A multi-node Browse the server refuses as a whole is split, not failed. */
    void directSplitsRequestsOnServiceFault();

    /*! Every answered Browse service request keeps a long direct call from timing out. */
    void directLongCallKeepsTraversalAlive();

    /*! Deleting a cancelled traversal does not wait for a slow direct request. */
    void directCancelDoesNotBlockOnSlowServer();


    /*! On a slow server, structures still get no Value read and members do. */
    void skipsStructureValuesOnSlowServer();

    /*!
        A DataType whose lookups keep timing out leaves its variables without a
        value and with an error instead of reading a possible structure value.
    */
    void leavesValueUnreadWhenTypeLookupTimesOut();

    /*! The node limit ends the traversal as Truncated. */
    void reportsNodeLimit();

    /*! The depth limit leaves deep nodes unbrowsed and reports Truncated. */
    void reportsDepthLimit();

    /*! The overall timeout ends the traversal as TimedOut with pending work. */
    void reportsTimeout();

    /*! cancel() ends the traversal as Cancelled. */
    void reportsCancel();

    /*!
        Structures, arrays of structures and a 2-D array are cloned with their
        types and shapes, and the cloned project runs in the Server Studio runtime.
    */
    void clonesStructuresIntoRuntime();

    /*!
        A snapshot of the Objects folder taken through ServerSnapshotController
        is written as a complete document with typed values and reported as
        incomplete because one variable is not readable.
    */
    void writesSnapshotThroughController();

    /*!
        The controller ignores results of other requests, writes nothing for a
        cancelled browse, and needs a selected node for the node scope.
    */
    void snapshotControllerGuards();

    void cleanupTestCase();

private:
    /*! Result of one traversal. */
    struct Result
    {
        QList<CloneNode> nodes;     //!< Captured nodes.
        CloneCompletion completion; //!< Outcome.
        bool finished = false;      //!< Whether finished() arrived.
    };

    /*! Runs a traversal of \a rootNodeId with \a options; \a cancel cancels right after start. */
    Result run(const QString &rootNodeId, const CloneOptions &options = CloneOptions(),
               bool cancel = false, BrowseProvider *provider = nullptr);

    /*!
        Runs a traversal of \a rootNodeId with \a options through the direct
        session \a connection; \a cancel cancels right after start.
    */
    Result runDirect(const QString &rootNodeId, const CloneOptions &options,
                     const DirectBrowseConnection &connection, bool cancel = false);

    /*! Returns the direct connection to the embedded server as \a user with \a password. */
    static DirectBrowseConnection directConnection(const QString &user = QString(),
                                                   const QString &password = QString());

    /*! Returns the captured node \a nodeId, or a default node. */
    static CloneNode find(const QList<CloneNode> &nodes, const QString &nodeId);

    /*! Returns a new client connected to the embedded server, or nullptr. */
    QOpcUaClient *connectClient();

    EmbeddedServer m_server;
    QOpcUaProvider m_provider;
    QOpcUaClient *m_client = nullptr;
};

CloneTraversalTest::Result CloneTraversalTest::run(const QString &rootNodeId,
                                                   const CloneOptions &options, bool cancel,
                                                   BrowseProvider *provider)
{
    Result result;
    auto *browser = new CloneBrowser(m_client, rootNodeId, 1, options);
    if (provider)
        browser->setBrowseProvider(provider);
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    if (cancel)
        browser->cancel();
    if (finishedSpy.isEmpty() && !finishedSpy.wait(120000))
        return result;
    const QList<QVariant> args = finishedSpy.takeFirst();
    result.nodes = args.at(1).value<QList<CloneNode>>();
    result.completion = args.at(3).value<CloneCompletion>();
    result.finished = true;
    return result;
}

CloneTraversalTest::Result CloneTraversalTest::runDirect(const QString &rootNodeId,
                                                         const CloneOptions &options,
                                                         const DirectBrowseConnection &connection,
                                                         bool cancel)
{
    Result result;
    auto *browser = new CloneBrowser(m_client, rootNodeId, 1, options);
    browser->setDirectBrowse(connection);
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    if (cancel)
        browser->cancel();
    if (finishedSpy.isEmpty() && !finishedSpy.wait(120000)) {
        delete browser;
        return result;
    }
    const QList<QVariant> args = finishedSpy.takeFirst();
    result.nodes = args.at(1).value<QList<CloneNode>>();
    result.completion = args.at(3).value<CloneCompletion>();
    result.finished = true;
    // Closes the direct session before the next test.
    delete browser;
    return result;
}

DirectBrowseConnection CloneTraversalTest::directConnection(const QString &user,
                                                            const QString &password)
{
    DirectBrowseConnection connection;
    connection.endpointUrl = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
    connection.userName = user;
    connection.password = password;
    connection.usable = true;
    return connection;
}

CloneNode CloneTraversalTest::find(const QList<CloneNode> &nodes, const QString &nodeId)
{
    for (const CloneNode &node : nodes) {
        if (node.nodeId == nodeId)
            return node;
    }
    return {};
}

void CloneTraversalTest::initTestCase()
{
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
    QVERIFY2(m_server.start(), "embedded open62541 server failed to start");

    m_client = connectClient();
    QVERIFY2(m_client, "client did not connect");
    m_client->updateNamespaceArray();
    QTRY_VERIFY(!m_client->namespaceArray().isEmpty());
}

QOpcUaClient *CloneTraversalTest::connectClient()
{
    QOpcUaClient *client = m_provider.createClient(QStringLiteral("open62541"));
    if (!client)
        return nullptr;
    const QString url = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
    QSignalSpy endpointsSpy(client, &QOpcUaClient::endpointsRequestFinished);
    client->requestEndpoints(QUrl(url));
    if (!endpointsSpy.wait(10000)) {
        delete client;
        return nullptr;
    }
    const auto endpoints =
        endpointsSpy.takeFirst().at(0).value<QList<QOpcUaEndpointDescription>>();
    QSignalSpy connectedSpy(client, &QOpcUaClient::connected);
    if (!endpoints.isEmpty())
        client->connectToEndpoint(endpoints.first());
    if (endpoints.isEmpty() || !connectedSpy.wait(10000)) {
        delete client;
        return nullptr;
    }
    return client;
}

void CloneTraversalTest::capturesLargeAddressSpace()
{
    const Result result = run(m_server.nodeId("Bulk"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.nodeCount, kBulkCount);
    QCOMPARE(result.completion.pendingRequests, 0);
    QCOMPARE(result.completion.failedReads, 0);
    QCOMPARE(int(result.nodes.size()), kBulkCount);

    const CloneNode last = find(result.nodes, m_server.nodeId("Bulk.V5199"));
    QVERIFY(last.attributesRead);
    QCOMPARE(last.value.toInt(), 5199);
    QCOMPARE(last.resolvedDataType.builtInBase, QStringLiteral("Int32"));
    QVERIFY(last.accessLevel > 0);
}

void CloneTraversalTest::skipsLeafBrowsesAfterProbe()
{
    const Result result = run(m_server.nodeId("Bulk"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.nodeCount, kBulkCount);
    QVERIFY(result.completion.leafVariablesNotBrowsed > 0);
    QCOMPARE(result.completion.browseRequests + result.completion.leafVariablesNotBrowsed,
             kBulkCount + 1); // every variable plus the root is browsed or counted
    // One combined request per 16 variables, plus a few for the leftover values.
    QVERIFY2(result.completion.readRequests <= kBulkCount / 16 + 8,
             qPrintable(QString::number(result.completion.readRequests)));
    for (const CloneNode &node : result.nodes)
        QVERIFY2(node.value.isValid(), qPrintable(node.nodeId));
}

void CloneTraversalTest::expandsArraysFromTemplate()
{
    const Result result = run(m_server.nodeId("Tables"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.failedReads, 0);
    QCOMPARE(result.completion.templateMisses, 1); // Rows[7] has no Count
    QVERIFY(result.completion.expandedArrays >= 2); // Rows and a nested Cells
    QVERIFY(result.completion.synthesizedNodes > 300);

    const auto nodeAt = [&](const std::string &name) {
        return find(result.nodes, m_server.nodeId(name.c_str()));
    };
    for (int i = 1; i <= 50; ++i) {
        const std::string row = "Rows[" + std::to_string(i) + "]";
        if (i == 7) {
            QVERIFY(nodeAt(row + ".Count").nodeId.isEmpty());
        } else {
            const CloneNode count = nodeAt(row + ".Count");
            QVERIFY2(!count.nodeId.isEmpty(), row.c_str());
            QCOMPARE(count.value.toInt(), i);
            QCOMPARE(count.browseName, QStringLiteral("Count"));
            QCOMPARE(count.resolvedDataType.builtInBase, QStringLiteral("Int32"));
        }
        for (int j = 1; j <= 3; ++j) {
            const CloneNode flag =
                nodeAt(row + ".Cells[" + std::to_string(j) + "].Flag");
            QVERIFY2(!flag.nodeId.isEmpty(), row.c_str());
            QCOMPARE(flag.value.toInt(), j);
            QCOMPARE(flag.parentNodeId,
                     m_server.nodeId((row + ".Cells[" + std::to_string(j) + "]").c_str()));
        }
    }
    QVERIFY(nodeAt("Rows[50].Cells[3].Flag").synthesized);
    // The "|vprop|" property of a nested array maps to every element.
    for (int i = 1; i <= 50; ++i) {
        const CloneNode dims = nodeAt("|vprop|Rows[" + std::to_string(i) + "].Cells.Dimensions");
        QVERIFY2(!dims.nodeId.isEmpty(), std::to_string(i).c_str());
        QCOMPARE(dims.value.toInt(), 1);
    }
    // Only the templates and the fallback element were browsed, not 50 rows.
    QVERIFY2(result.completion.browseRequests < 60,
             qPrintable(QString::number(result.completion.browseRequests)));

    CloneOptions noTemplate;
    noTemplate.expandArraysByTemplate = false;
    const Result browsed = run(m_server.nodeId("Tables"), noTemplate);
    QCOMPARE(browsed.completion.synthesizedNodes, 0);
    QCOMPARE(browsed.nodes.size(), result.nodes.size());
}

void CloneTraversalTest::copiesTemplateMetadata()
{
    const Result copied = run(m_server.nodeId("Tables"));
    CloneOptions fullRead;
    fullRead.copyTemplateMetadata = false;
    const Result read = run(m_server.nodeId("Tables"), fullRead);
    QVERIFY(copied.finished && read.finished);
    QCOMPARE(copied.completion.state, State::Complete);
    QCOMPARE(copied.completion.failedReads, 0);
    QCOMPARE(copied.completion.templateMisses, 1);
    QCOMPARE(read.completion.templateMisses, 1);
    QCOMPARE(read.completion.templateMetadataNodes, 0);
    QVERIFY(copied.completion.templateMetadataNodes > 300);
    QCOMPARE(copied.nodes.size(), read.nodes.size());
    QVERIFY2(copied.completion.readRequests < read.completion.readRequests,
             qPrintable(QStringLiteral("%1 vs %2").arg(copied.completion.readRequests)
                            .arg(read.completion.readRequests)));

    int compared = 0;
    for (const CloneNode &node : copied.nodes) {
        if (!node.metadataFromTemplate)
            continue;
        const CloneNode other = find(read.nodes, node.nodeId);
        QVERIFY2(!other.nodeId.isEmpty(), qPrintable(node.nodeId));
        QCOMPARE(node.dataTypeId, other.dataTypeId);
        QCOMPARE(node.resolvedDataType.builtInBase, other.resolvedDataType.builtInBase);
        QCOMPARE(node.valueRank, other.valueRank);
        QCOMPARE(node.arrayDimensions, other.arrayDimensions);
        QCOMPARE(node.accessLevel, other.accessLevel);
        QCOMPARE(node.userAccessLevel, other.userAccessLevel);
        QCOMPARE(node.valueSkipped, other.valueSkipped);
        QCOMPARE(node.value, other.value);
        QVERIFY(node.attributeErrors.isEmpty());
        ++compared;
    }
    QCOMPARE(compared, copied.completion.templateMetadataNodes);

    // Without values the built nodes are confirmed by their DataType.
    CloneOptions noValues;
    noValues.readValues = false;
    const Result checked = run(m_server.nodeId("Tables"), noValues);
    QVERIFY(checked.finished);
    QCOMPARE(checked.completion.templateMisses, 1);
    QCOMPARE(checked.completion.failedReads, 0);
    QCOMPARE(checked.nodes.size(), copied.nodes.size());
    QVERIFY(find(checked.nodes, m_server.nodeId("Rows[7].Count")).nodeId.isEmpty());
}

void CloneTraversalTest::browsesArraysThatCannotBeExpanded()
{
    const Result result = run(m_server.nodeId("Tables"));
    QVERIFY(result.finished);
    for (int i = 1; i <= 3; ++i) {
        const std::string odd = "OddElement" + std::to_string(i) + ".X";
        QCOMPARE(find(result.nodes, m_server.nodeId(odd.c_str())).value.toInt(), i);
        QVERIFY(!find(result.nodes, m_server.nodeId(odd.c_str())).synthesized);
        const std::string speed = "Fbs[" + std::to_string(i) + "].Fb.Speed";
        const CloneNode fbSpeed = find(result.nodes, m_server.nodeId(speed.c_str()));
        QCOMPARE(fbSpeed.value.toInt(), i);
        QVERIFY(!fbSpeed.synthesized);
    }
}

void CloneTraversalTest::limitsArrayElements()
{
    CloneOptions options;
    options.maxArrayElements = 1;
    const Result result = run(m_server.nodeId("Structs"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QVERIFY(!find(result.nodes, m_server.nodeId("Buttons[1]")).nodeId.isEmpty());
    QVERIFY(find(result.nodes, m_server.nodeId("Buttons[2]")).nodeId.isEmpty());
    QCOMPARE(result.completion.limitedArrays, 1);
    QCOMPARE(result.completion.arrayElementsSkipped, 1);

    const Result full = run(m_server.nodeId("Structs"));
    QVERIFY(!find(full.nodes, m_server.nodeId("Buttons[2]")).nodeId.isEmpty());
    QCOMPARE(full.completion.limitedArrays, 0);
}

void CloneTraversalTest::browsesAllLeavesWhenRequested()
{
    CloneOptions options;
    options.browseScalarLeaves = true;
    const Result result = run(m_server.nodeId("Bulk"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.leafVariablesNotBrowsed, 0);
    // Every variable, its child Note and the root are browsed.
    QCOMPARE(result.completion.browseRequests, kBulkCount + 2);
}

void CloneTraversalTest::probeKeepsChildrenOfScalars()
{
    // Locked is a scalar Int32 with the child Inner.
    const Result probed = run(m_server.nodeId("Area"));
    QVERIFY(probed.finished);
    QVERIFY(!find(probed.nodes, m_server.nodeId("Inner")).nodeId.isEmpty());
    QCOMPARE(probed.completion.leafVariablesNotBrowsed, 0);

    CloneOptions noProbe;
    noProbe.leafProbeCount = 0;
    const Result skipped = run(m_server.nodeId("Area"), noProbe);
    QVERIFY(skipped.finished);
    QVERIFY(find(skipped.nodes, m_server.nodeId("Inner")).nodeId.isEmpty());
    QVERIFY(skipped.completion.leafVariablesNotBrowsed > 0);
}

void CloneTraversalTest::recordsAdditionalParents()
{
    const Result result = run(m_server.nodeId("Area"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);

    int sharedCount = 0;
    for (const CloneNode &node : result.nodes) {
        if (node.nodeId == m_server.nodeId("Shared"))
            ++sharedCount;
    }
    QCOMPARE(sharedCount, 1);

    const CloneNode shared = find(result.nodes, m_server.nodeId("Shared"));
    QStringList parents = shared.additionalParentIds;
    parents.append(shared.parentNodeId);
    QVERIFY(parents.contains(m_server.nodeId("Plant")));
    QVERIFY(parents.contains(m_server.nodeId("Other")));
}

void CloneTraversalTest::browsesChildrenOfUnreadableVariable()
{
    const Result result = run(m_server.nodeId("Area"));
    QVERIFY(result.finished);

    const CloneNode locked = find(result.nodes, m_server.nodeId("Locked"));
    QVERIFY(locked.isVariable);
    QVERIFY(locked.attributesRead);
    QVERIFY(!locked.value.isValid());
    QVERIFY(locked.valueStatus != 0);
    QVERIFY2(!locked.attributeErrors.filter(QStringLiteral("Value:")).isEmpty(),
             qPrintable(locked.attributeErrors.join(QStringLiteral("; "))));
    QVERIFY(result.completion.failedReads >= 1);

    const CloneNode inner = find(result.nodes, m_server.nodeId("Inner"));
    QVERIFY(inner.isVariable);
    QCOMPARE(inner.parentNodeId, locked.nodeId);
    QCOMPARE(inner.value.toInt(), 5);
}

void CloneTraversalTest::resolvesVendorStringSubtype()
{
    const Result result = run(m_server.nodeId("Area"));
    QVERIFY(result.finished);

    const CloneNode label = find(result.nodes, m_server.nodeId("Label"));
    QVERIFY(label.isVariable);
    QCOMPARE(label.dataTypeId, QStringLiteral("ns=%1;i=%2").arg(m_server.ns()).arg(kVendorStringId));
    QCOMPARE(label.resolvedDataType.resolution, ResolvedDataType::Resolution::Hierarchy);
    QCOMPARE(label.resolvedDataType.typeName, QStringLiteral("VendorString"));
    QCOMPARE(label.resolvedDataType.builtInBase, QStringLiteral("String"));
    QCOMPARE(label.value.toString(), QStringLiteral("abc"));
    QCOMPARE(label.browseNameNamespace, m_server.ns());
}

void CloneTraversalTest::skipsValueOfStructures()
{
    QCOMPARE(CloneOptions().overallTimeoutMs, 0); // no overall limit by default

    const Result result = run(m_server.nodeId("Structs"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.failedReads, 0);

    for (const char *name : {"Button", "Buttons"}) {
        const CloneNode structure = find(result.nodes, m_server.nodeId(name));
        QVERIFY2(structure.valueSkipped, name);
        QVERIFY(!structure.value.isValid());
        QVERIFY(structure.attributeErrors.isEmpty());
        QCOMPARE(structure.resolvedDataType.builtInBase, QStringLiteral("Structure"));
    }

    const CloneNode count = find(result.nodes, m_server.nodeId("Button.Count"));
    QVERIFY(!count.valueSkipped);
    QCOMPARE(count.value.toInt(), 3);

    const CloneNode matrix = find(result.nodes, m_server.nodeId("Matrix"));
    QVERIFY(!matrix.valueSkipped);
    QVERIFY(matrix.value.isValid());
}

void CloneTraversalTest::capturesObjectRoot()
{
    CloneOptions options;
    options.captureRoot = true;
    const QString structs = m_server.nodeId("Structs");
    const Result result = run(structs, options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);

    const CloneNode root = result.nodes.first();
    QCOMPARE(root.nodeId, structs);
    QCOMPARE(root.browseName, QStringLiteral("Structs"));
    QCOMPARE(root.displayName, QStringLiteral("Structs"));
    QCOMPARE(root.nodeClass, int(QOpcUa::NodeClass::Object));
    QVERIFY(!root.isVariable);
    QVERIFY(root.parentNodeId.isEmpty());
    QVERIFY(root.referenceTypeId.isEmpty());

    const CloneNode button = find(result.nodes, m_server.nodeId("Button"));
    QCOMPARE(button.parentNodeId, structs);
    QCOMPARE(button.referenceTypeId, QStringLiteral("ns=0;i=47")); // HasComponent
}

void CloneTraversalTest::capturesVariableRoot()
{
    CloneOptions options;
    options.captureRoot = true;
    const QString buttonId = m_server.nodeId("Button");
    const Result result = run(buttonId, options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);

    const CloneNode root = result.nodes.first();
    QCOMPARE(root.nodeId, buttonId);
    QVERIFY(root.isVariable);
    QCOMPARE(root.resolvedDataType.builtInBase, QStringLiteral("Structure"));
    QVERIFY(root.valueSkipped);

    const CloneNode count = find(result.nodes, m_server.nodeId("Button.Count"));
    QCOMPARE(count.parentNodeId, buttonId);
    QCOMPARE(count.value.toInt(), 3);
}

void CloneTraversalTest::skipsAllValuesWhenDisabled()
{
    CloneOptions options;
    options.readValues = false;
    const Result result = run(m_server.nodeId("Area"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    // Locked is not readable; without Value reads it is no longer a failure.
    QCOMPARE(result.completion.failedReads, 0);

    const CloneNode label = find(result.nodes, m_server.nodeId("Label"));
    QVERIFY(label.isVariable);
    QVERIFY(!label.value.isValid());
    QVERIFY(!label.valueSkipped);
    QCOMPARE(label.resolvedDataType.builtInBase, QStringLiteral("String"));
}

void CloneTraversalTest::readsServerIdentity()
{
    const Result result = run(m_server.nodeId("Area"));
    QVERIFY(result.finished);
    const ServerIdentity &server = result.completion.server;
    QVERIFY2(server.endpointUrl.startsWith(QLatin1String("opc.tcp://")),
             qPrintable(server.endpointUrl));
    QCOMPARE(server.securityMode, QStringLiteral("None"));
    QVERIFY(!server.securityPolicy.isEmpty());
    QVERIFY(!server.applicationUri.isEmpty());
    QVERIFY(!server.productName.isEmpty());
    QVERIFY(!server.softwareVersion.isEmpty());
    QVERIFY(server.buildDate.isValid());
}

void CloneTraversalTest::skipsStructureValuesOnSlowServer()
{
    m_server.setDelayMs(30);
    const Result result = run(m_server.nodeId("Structs"));
    m_server.setDelayMs(0);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QCOMPARE(result.completion.failedReads, 0);

    const CloneNode button = find(result.nodes, m_server.nodeId("Button"));
    QVERIFY(button.valueSkipped);
    QCOMPARE(button.resolvedDataType.builtInBase, QStringLiteral("Structure"));
    QCOMPARE(find(result.nodes, m_server.nodeId("Button.Count")).value.toInt(), 3);
}

void CloneTraversalTest::leavesValueUnreadWhenTypeLookupTimesOut()
{
    CloneOptions options;
    options.typeLookupTimeoutMs = 20; // far below the server's response time
    options.typeLookupAttempts = 2;
    m_server.setDelayMs(100);
    const Result result = run(m_server.nodeId("Structs"), options);
    m_server.setDelayMs(0);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);
    QVERIFY(result.completion.failedReads > 0);

    for (const char *name : {"Button", "Buttons"}) {
        const CloneNode structure = find(result.nodes, m_server.nodeId(name));
        QVERIFY2(!structure.value.isValid(), name);
        QVERIFY2(!structure.valueSkipped, name);
        QVERIFY2(structure.attributeErrors.join(QLatin1Char(';'))
                     .contains(QLatin1String("DataType lookup timed out")),
                 name);
    }

    // Variables of namespace-0 types need no lookup and keep their values.
    QCOMPARE(find(result.nodes, m_server.nodeId("Button.Count")).value.toInt(), 3);
    QVERIFY(find(result.nodes, m_server.nodeId("Matrix")).value.isValid());
}

void CloneTraversalTest::reportsNodeLimit()
{
    CloneOptions options;
    options.maxNodes = 50;
    const Result result = run(m_server.nodeId("Bulk"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Truncated);
    QVERIFY(result.completion.nodeLimitReached);
    QCOMPARE(result.completion.nodeCount, 50);
}

void CloneTraversalTest::reportsDepthLimit()
{
    CloneOptions options;
    options.maxDepth = 1;
    const Result result = run(m_server.nodeId("Area"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Truncated);
    QCOMPARE(result.completion.depthLimitedNodes, 2); // Plant and Other
    QVERIFY(find(result.nodes, m_server.nodeId("Shared")).nodeId.isEmpty());
}

void CloneTraversalTest::reportsTimeout()
{
    CloneOptions options;
    options.overallTimeoutMs = 1;
    const Result result = run(m_server.nodeId("Bulk"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::TimedOut);
    QVERIFY(result.completion.pendingRequests > 0);
}

void CloneTraversalTest::reportsCancel()
{
    const Result result = run(m_server.nodeId("Bulk"), CloneOptions(), true);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Cancelled);
}

void CloneTraversalTest::clonesStructuresIntoRuntime()
{
    const Result result = run(m_server.nodeId("Structs"));
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, State::Complete);

    // Build the Server Studio project from the clone result.
    OpcUaManager manager;
    ServerStudio studio;
    studio.setOpcUaManager(&manager);
    QSignalSpy requestSpy(&manager, &OpcUaManager::cloneBrowseRequested);
    QVERIFY(studio.cloneFromClient(false));
    QCOMPARE(requestSpy.size(), 1);
    emit manager.cloneSnapshotReady(requestSpy.first().at(1).toULongLong(), result.nodes,
                                    m_client->namespaceArray(), result.completion);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("structs.uaserver"));
    QVERIFY(studio.saveProjectAs(path));
    ServerProject::Serializer::LoadResult loaded = ServerProject::Serializer::load(path);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));
    ServerProject::ProjectData &project = loaded.data;
    const auto validation = ServerProject::Validator::validate(project);
    QVERIFY2(validation.errors.isEmpty(), qPrintable(validation.errors.join(QStringLiteral("; "))));

    const auto findNode = [&project](const QString &browseName) -> const ServerProject::Node * {
        for (const ServerProject::Node &node : project.nodes) {
            if (node.browseName == browseName)
                return &node;
        }
        return nullptr;
    };
    QCOMPARE(project.structTypes.size(), 1);
    QCOMPARE(project.structTypes.first().name, QStringLiteral("ST_Button"));

    const ServerProject::Node *button = findNode(QStringLiteral("Button"));
    QVERIFY(button && button->isStructure());
    QCOMPARE(findNode(QStringLiteral("strText"))->dataType, QStringLiteral("String"));
    const ServerProject::Node *buttons = findNode(QStringLiteral("Buttons"));
    QVERIFY(buttons && buttons->isStructure());
    QCOMPARE(buttons->valueRank, 1);
    QCOMPARE(buttons->arrayDimensions, QList<quint32>{2});
    QVERIFY(findNode(QStringLiteral("Buttons[1]"))->isStructure());
    const ServerProject::Node *matrix = findNode(QStringLiteral("Matrix"));
    QVERIFY(matrix);
    QCOMPARE(matrix->dataType, QStringLiteral("Int32"));
    QCOMPARE(matrix->valueRank, 2);
    QCOMPARE(matrix->arrayDimensions, (QList<quint32>{2, 3}));
    QCOMPARE(matrix->initialValue.toList().size(), 6);

    // Run the cloned project in the Server Studio runtime and read it back.
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    project.server.endpoint.port = kRuntimePort;
    QVERIFY(ServerProject::Serializer::save(path, project).ok);

    QProcess runtime;
    runtime.setProcessChannelMode(QProcess::MergedChannels);
    runtime.start(runtimePath, {QStringLiteral("--project"), path, QStringLiteral("--port"),
                                QString::number(kRuntimePort)});
    QVERIFY2(runtime.waitForStarted(5000), "runtime failed to start");
    QString output;
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 10000 && !output.contains(QLatin1String("READY endpoint="))
           && runtime.state() == QProcess::Running) {
        if (runtime.waitForReadyRead(500))
            output += QString::fromUtf8(runtime.readAll());
    }
    QVERIFY2(output.contains(QLatin1String("READY endpoint=")), qPrintable(output));

    QOpcUaClient *client = m_provider.createClient(QStringLiteral("open62541"));
    QVERIFY(client);
    QSignalSpy endpointsSpy(client, &QOpcUaClient::endpointsRequestFinished);
    client->requestEndpoints(QUrl(QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kRuntimePort)));
    QVERIFY(endpointsSpy.wait(10000));
    const auto endpoints = endpointsSpy.takeFirst().at(0).value<QList<QOpcUaEndpointDescription>>();
    QVERIFY(!endpoints.isEmpty());
    QSignalSpy connectedSpy(client, &QOpcUaClient::connected);
    client->connectToEndpoint(endpoints.first());
    QVERIFY(connectedSpy.wait(10000));
    client->updateNamespaceArray();
    QTRY_VERIFY(client->namespaceArray().size() > 1);
    const int ns = int(client->namespaceArray().indexOf(project.namespaces.first().uri));
    QVERIFY(ns > 0);

    // Reads attributes of the runtime node for project node id projectId.
    const auto read = [client, ns](const QString &projectId, QOpcUa::NodeAttributes attributes) {
        const QString runtimeId =
            QStringLiteral("ns=%1;%2").arg(ns).arg(projectId.section(QLatin1Char(';'), 1));
        QOpcUaNode *node = client->node(runtimeId);
        QSignalSpy readSpy(node, &QOpcUaNode::attributeRead);
        node->readAttributes(attributes);
        readSpy.wait(5000);
        return node;
    };

    QOpcUaNode *buttonsNode = read(buttons->nodeId, QOpcUa::NodeAttribute::DataType
                                                         | QOpcUa::NodeAttribute::ValueRank
                                                         | QOpcUa::NodeAttribute::ArrayDimensions);
    QCOMPARE(buttonsNode->attribute(QOpcUa::NodeAttribute::ValueRank).toInt(), 1);
    const QString typeId = buttonsNode->attribute(QOpcUa::NodeAttribute::DataType).toString();
    QOpcUaNode *typeNode = client->node(typeId);
    QSignalSpy typeSpy(typeNode, &QOpcUaNode::attributeRead);
    typeNode->readAttributes(QOpcUa::NodeAttribute::BrowseName);
    QVERIFY(typeSpy.wait(5000));
    QCOMPARE(typeNode->attribute(QOpcUa::NodeAttribute::BrowseName)
                 .value<QOpcUaQualifiedName>()
                 .name(),
             QStringLiteral("ST_Button"));

    // The function block object below the structure variable runs in the runtime too.
    const ServerProject::Node *speed = findNode(QStringLiteral("Button.Fb.Speed"));
    QVERIFY(speed);
    QOpcUaNode *speedNode = read(speed->nodeId, QOpcUa::NodeAttribute::Value);
    QCOMPARE(speedNode->attribute(QOpcUa::NodeAttribute::Value).toInt(), 7);
    delete speedNode;

    QOpcUaNode *matrixNode = read(matrix->nodeId, QOpcUa::NodeAttribute::Value
                                                       | QOpcUa::NodeAttribute::ValueRank);
    QCOMPARE(matrixNode->attribute(QOpcUa::NodeAttribute::ValueRank).toInt(), 2);
    const auto matrixValue =
        matrixNode->attribute(QOpcUa::NodeAttribute::Value).value<QOpcUaMultiDimensionalArray>();
    QCOMPARE(matrixValue.arrayDimensions(), (QList<quint32>{2, 3}));
    QCOMPARE(matrixValue.valueArray().value(5).toInt(), 6);

    delete buttonsNode;
    delete typeNode;
    delete matrixNode;
    QSignalSpy disconnectedSpy(client, &QOpcUaClient::disconnected);
    client->disconnectFromEndpoint();
    disconnectedSpy.wait(5000);
    delete client;
    runtime.kill();
    runtime.waitForFinished(5000);
}

void CloneTraversalTest::writesSnapshotThroughController()
{
    OpcUaManager manager;
    ServerSnapshotController controller;
    controller.setOpcUaManager(&manager);
    QSignalSpy requestSpy(&manager, &OpcUaManager::cloneBrowseRequested);
    QSignalSpy incompleteSpy(&controller, &ServerSnapshotController::snapshotIncomplete);
    QSignalSpy notificationSpy(&controller, &ServerSnapshotController::notification);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    // A name without a .json suffix gets .uasnapshot.json.
    const QString path = dir.filePath(QStringLiteral("plant.uasnapshot.json"));
    QVERIFY(controller.start(ServerSnapshotController::ObjectsScope, true, 0,
                             QUrl::fromLocalFile(dir.filePath(QStringLiteral("plant"))).toString(),
                             0, ServerSnapshotController::StrictStrategy));
    QVERIFY(controller.inProgress());
    QCOMPARE(requestSpy.size(), 1);
    const QString root = requestSpy.first().at(0).toString();
    const quint64 requestId = requestSpy.first().at(1).toULongLong();
    const CloneOptions options = requestSpy.first().at(2).value<CloneOptions>();
    QCOMPARE(root, QStringLiteral("ns=0;i=85"));
    QVERIFY(options.readValues);
    QVERIFY(!options.captureRoot);
    QCOMPARE(options.profile, TraversalProfile::Strict);

    // The browse the worker runs for this request, here on the test client.
    const Result result = run(root, options);
    QVERIFY(result.finished);
    emit manager.cloneSnapshotReady(requestId, result.nodes, m_client->namespaceArray(),
                                    result.completion);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.inProgress(), 30000);

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("format")).toString(), AddressSpaceSnapshot::formatName());
    QVERIFY(document.value(QStringLiteral("server")).toObject()
                .value(QStringLiteral("endpointUrl")).toString().startsWith(QLatin1String("opc.tcp://")));
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("kind")),
             QJsonValue(QStringLiteral("Objects")));

    QHash<QString, QJsonObject> byPath;
    for (const QJsonValue &node : document.value(QStringLiteral("nodes")).toArray())
        byPath.insert(node.toObject().value(QStringLiteral("browsePath")).toString(), node.toObject());
    const auto valueAt = [&byPath](const char *browsePath) {
        return byPath.value(QLatin1String(browsePath))
            .value(QStringLiteral("variable")).toObject()
            .value(QStringLiteral("value")).toObject();
    };
    QCOMPARE(valueAt("/Objects/Area/Plant/Label").value(QStringLiteral("data")).toString(),
             QStringLiteral("abc"));
    // One ST_Button instance is its type's value probe; the others keep no value.
    int probed = 0;
    for (const char *path : {"/Objects/Structs/Button", "/Objects/Structs/Buttons",
                             "/Objects/Structs/Buttons/Buttons[1]",
                             "/Objects/Structs/Buttons/Buttons[2]"}) {
        const QJsonObject value = valueAt(path);
        if (value.value(QStringLiteral("skipped")).toString() != QLatin1String("structure"))
            ++probed;
    }
    QCOMPARE(probed, 1);
    QCOMPARE(valueAt("/Objects/Structs/Matrix").value(QStringLiteral("data")).toObject()
                 .value(QStringLiteral("dimensions")).toArray(),
             (QJsonArray{2, 3}));
    QVERIFY(valueAt("/Objects/Area/Plant/Locked").value(QStringLiteral("status")).toString()
                .startsWith(QLatin1String("Bad")));

    bool vendorType = false;
    for (const QJsonValue &type : document.value(QStringLiteral("dataTypes")).toArray()) {
        const QJsonObject object = type.toObject();
        if (object.value(QStringLiteral("name")).toString() == QLatin1String("VendorString"))
            vendorType = object.value(QStringLiteral("builtInBase")).toString() == QLatin1String("String");
    }
    QVERIFY(vendorType);

    // Locked cannot be read: a finding about the server, not a gap of the strict
    // traversal, so the snapshot is complete and lists the finding.
    QCOMPARE(incompleteSpy.size(), 0);
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    QVERIFY(completion.value(QStringLiteral("complete")).toBool());
    QVERIFY(completion.value(QStringLiteral("serverFindings")).toObject()
                .value(QStringLiteral("byStatus")).toObject()
                .contains(QStringLiteral("Value: BadNotReadable")));
    QVERIFY(notificationSpy.last().at(1).toString().contains(path));
    QVERIFY(!manager.addressSpaceBrowseInProgress());
}

void CloneTraversalTest::snapshotControllerGuards()
{
    OpcUaManager manager;
    ServerSnapshotController controller;
    controller.setOpcUaManager(&manager);
    QSignalSpy requestSpy(&manager, &OpcUaManager::cloneBrowseRequested);
    QSignalSpy notificationSpy(&controller, &ServerSnapshotController::notification);

    // The node scope needs a node selected in the client tree.
    QVERIFY(!controller.start(ServerSnapshotController::SelectedNodeScope, true, 0,
                              QStringLiteral("x.uasnapshot.json")));
    QVERIFY(requestSpy.isEmpty());
    QVERIFY(controller.suggestedFileName().endsWith(QLatin1String(".uasnapshot.json")));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("server.uasnapshot.json"));
    QVERIFY(controller.start(ServerSnapshotController::WholeServerScope, false, 1000, path, 5,
                             ServerSnapshotController::FastStrategy));
    QCOMPARE(requestSpy.size(), 1);
    QCOMPARE(requestSpy.first().at(0).toString(), QStringLiteral("ns=0;i=84"));
    const quint64 requestId = requestSpy.first().at(1).toULongLong();
    const CloneOptions options = requestSpy.first().at(2).value<CloneOptions>();
    QVERIFY(!options.readValues);
    QCOMPARE(options.maxNodes, 1000);
    QCOMPARE(options.maxArrayElements, 5);
    QCOMPARE(options.profile, TraversalProfile::Clone);
    QVERIFY(controller.suggestedFileUrl().isLocalFile());
    QVERIFY(controller.suggestedFileUrl().toLocalFile().endsWith(QLatin1String(".uasnapshot.json")));

    // A second snapshot is refused while the first one runs.
    QVERIFY(!controller.start(ServerSnapshotController::ObjectsScope, true, 0, path));

    CloneCompletion cancelled;
    cancelled.state = CloneCompletion::State::Cancelled;
    emit manager.cloneSnapshotReady(requestId + 100, {}, {}, cancelled); // another request
    QVERIFY(controller.inProgress());
    emit manager.cloneSnapshotReady(requestId, {}, {}, cancelled);
    QVERIFY(!controller.inProgress());
    QVERIFY(!QFile::exists(path));
    QVERIFY(notificationSpy.last().at(1).toString().contains(QLatin1String("cancelled")));
}

void CloneTraversalTest::deniedBrowseLooksEmptyThroughQt()
{
    const Result result = run(m_server.nodeId("Faults"));
    QVERIFY(result.finished);
    const CloneNode denied = find(result.nodes, m_server.nodeId("Faults.Denied"));
    QCOMPARE(denied.nodeId, m_server.nodeId("Faults.Denied"));
    // The server answered BadUserAccessDenied; Qt OPC UA 6.11 reports Good.
    QCOMPARE(denied.browseOutcome, BrowseOutcome::Browsed);
    QCOMPARE(denied.browseStatus, quint32(0));
    QCOMPARE(result.completion.failedBrowses, 0);
    QVERIFY(find(result.nodes, m_server.nodeId("Faults.Denied.Child")).nodeId.isEmpty());
}

void CloneTraversalTest::everyNodeHasABrowseOutcome()
{
    const Result result = run(m_server.nodeId("Bulk"));
    QVERIFY(result.finished);
    int browsed = 0;
    int skipped = 0;
    for (const CloneNode &node : result.nodes) {
        QVERIFY2(node.browseOutcome != BrowseOutcome::Pending, qPrintable(node.nodeId));
        browsed += node.browseOutcome == BrowseOutcome::Browsed;
        skipped += node.browseOutcome == BrowseOutcome::LeafHeuristic;
    }
    QCOMPARE(browsed + skipped, kBulkCount);
    QCOMPARE(skipped, result.completion.leafVariablesNotBrowsed);
}

void CloneTraversalTest::templateNodesNameTheirTemplate()
{
    const Result result = run(m_server.nodeId("Tables"));
    QVERIFY(result.finished);
    int synthesized = 0;
    for (const CloneNode &node : result.nodes) {
        if (!node.synthesized)
            continue;
        ++synthesized;
        QCOMPARE(node.browseOutcome, BrowseOutcome::Template);
        QVERIFY2(!node.templateNodeId.isEmpty(), qPrintable(node.nodeId));
    }
    QVERIFY(synthesized > 0);
}

void CloneTraversalTest::strictBrowsesEveryVariable()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const Result result = run(m_server.nodeId("Bulk"), options);
    QVERIFY(result.finished);
    const QByteArray note =
        QByteArrayLiteral("Bulk.V") + QByteArray::number(kBulkCount - 1) + ".Note";
    QVERIFY(!find(result.nodes, m_server.nodeId(note.constData())).nodeId.isEmpty());
    QCOMPARE(result.completion.leafVariablesNotBrowsed, 0);
    for (const CloneNode &node : result.nodes)
        QVERIFY2(node.browseOutcome == BrowseOutcome::Browsed, qPrintable(node.nodeId));
    QVERIFY(result.completion.browseRequests >= result.completion.nodeCount);
}

void CloneTraversalTest::cloneProfileStillProbes()
{
    const Result result = run(m_server.nodeId("Bulk"));
    QVERIFY(result.finished);
    const QByteArray note =
        QByteArrayLiteral("Bulk.V") + QByteArray::number(kBulkCount - 1) + ".Note";
    QVERIFY(find(result.nodes, m_server.nodeId(note.constData())).nodeId.isEmpty());
    QVERIFY(result.completion.leafVariablesNotBrowsed > 0);
}

void CloneTraversalTest::strictBuildsNoTemplates()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const Result result = run(m_server.nodeId("Tables"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.synthesizedNodes, 0);
    QCOMPARE(result.completion.expandedArrays, 0);
    for (const CloneNode &node : result.nodes)
        QVERIFY2(!node.synthesized, qPrintable(node.nodeId));
    QVERIFY(!find(result.nodes, m_server.nodeId("Rows[7]")).nodeId.isEmpty());
    QVERIFY(find(result.nodes, m_server.nodeId("Rows[7].Count")).nodeId.isEmpty());
    QVERIFY(!find(result.nodes, m_server.nodeId("Rows[8].Count")).nodeId.isEmpty());
}

void CloneTraversalTest::strictIgnoresArrayLimit()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    options.maxArrayElements = 1;
    const Result result = run(m_server.nodeId("Structs"), options);
    QVERIFY(result.finished);
    QVERIFY(!find(result.nodes, m_server.nodeId("Buttons[1]")).nodeId.isEmpty());
    QVERIFY(!find(result.nodes, m_server.nodeId("Buttons[2]")).nodeId.isEmpty());
    QCOMPARE(result.completion.limitedArrays, 0);
}

void CloneTraversalTest::probesOneStructureValuePerType()
{
    CloneOptions options;
    options.readValues = false;
    options.probeStructureValues = true;
    const Result result = run(m_server.nodeId("Structs"), options);
    QVERIFY(result.finished);
    const QString buttonType = QStringLiteral("ns=%1;i=%2").arg(m_server.ns()).arg(kButtonTypeId);
    int probes = 0;
    int skipped = 0;
    for (const CloneNode &node : result.nodes) {
        if (!node.isVariable)
            continue;
        if (node.dataTypeId == buttonType) {
            if (node.structureProbe) {
                ++probes;
                QVERIFY2(node.valueRead, qPrintable(node.nodeId));
            } else {
                ++skipped;
                QVERIFY2(node.valueSkipped, qPrintable(node.nodeId));
            }
        } else {
            QVERIFY2(!node.valueRead, qPrintable(node.nodeId));
        }
    }
    QCOMPARE(probes, 1);
    QVERIFY(skipped >= 1);
    QCOMPARE(result.completion.structureProbes, 1);
}

void CloneTraversalTest::deferredElementsDoNotLeakProbes()
{
    CloneOptions options;
    options.leafProbeCount = 2;
    const Result result = run(m_server.nodeId("Leaks"), options);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.undecidedBrowses, 0);
    for (const CloneNode &node : result.nodes)
        QVERIFY2(node.browseOutcome != BrowseOutcome::Pending, qPrintable(node.nodeId));
    QVERIFY(result.completion.leafVariablesNotBrowsed > 0);
}

void CloneTraversalTest::switchesProviderWhenLost()
{
    const auto nodeIds = [](const QList<CloneNode> &nodes) {
        QStringList ids;
        for (const CloneNode &node : nodes)
            ids.append(node.nodeId);
        ids.sort();
        return ids;
    };
    const Result plain = run(m_server.nodeId("Bulk"));
    QVERIFY(plain.finished);
    QCOMPARE(plain.completion.browseProvider, QStringLiteral("qt"));

    const Result switched =
        run(m_server.nodeId("Bulk"), CloneOptions(), false, new LosingBrowseProvider);
    QVERIFY(switched.finished);
    QCOMPARE(switched.completion.state, CloneCompletion::State::Complete);
    QCOMPARE(switched.completion.browseProvider, QStringLiteral("fake+qt"));
    QCOMPARE(switched.completion.browseProviderReason, QStringLiteral("test"));
    QCOMPARE(switched.completion.nodesBrowsedBeforeSwitch, 0);
    QCOMPARE(nodeIds(switched.nodes), nodeIds(plain.nodes));
    QCOMPARE(switched.completion.browseRequests, plain.completion.browseRequests);
}

void CloneTraversalTest::pausesBrowseWhileReadsBacklog()
{
    constexpr int kBacklog = 40;
    CloneOptions options;
    options.browsePauseReadBacklog = kBacklog;
    options.browsePauseReadAgeMs = 0;
    // The browser deletes itself and its provider after finished().
    QPointer<RecordingBrowseProvider> provider = new RecordingBrowseProvider(m_client);
    QPointer<CloneBrowser> browser = new CloneBrowser(m_client, m_server.nodeId("Bulk"), 1, options);
    provider->setBrowser(browser);
    browser->setBrowseProvider(provider);
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    QVERIFY(finishedSpy.wait(120000));
    const auto completion = finishedSpy.takeFirst().at(3).value<CloneCompletion>();
    QCOMPARE(completion.state, CloneCompletion::State::Complete);
    QCOMPARE(completion.nodeCount, kBulkCount);

    // The root and the leaf probes were browsed, each only while few reads waited.
    QVERIFY(provider);
    const QList<int> backlogs = provider->backlogs;
    delete browser.data();
    QVERIFY2(backlogs.size() > 100, qPrintable(QString::number(backlogs.size())));
    const int largest = *std::max_element(backlogs.cbegin(), backlogs.cend());
    QVERIFY2(largest < kBacklog, qPrintable(QString::number(largest)));
}

void CloneTraversalTest::endsWhenReadSessionIsLost()
{
    QOpcUaClient *client = connectClient();
    QVERIFY2(client, "client did not connect");
    CloneOptions options;
    options.idleTimeoutMs = 60000;
    auto *provider = new StallingBrowseProvider;
    // The browser deletes itself after finished(); a guard tells whether it still lives.
    QPointer<CloneBrowser> browser = new CloneBrowser(client, m_server.nodeId("Bulk"), 1, options);
    browser->setBrowseProvider(provider);
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    QTRY_VERIFY(provider->calls > 0);

    QSignalSpy disconnectedSpy(client, &QOpcUaClient::disconnected);
    client->disconnectFromEndpoint();
    const bool ended = !finishedSpy.isEmpty() || finishedSpy.wait(10000);
    CloneCompletion completion;
    if (ended)
        completion = finishedSpy.takeFirst().at(3).value<CloneCompletion>();
    // The client is deleted only once its backend has closed the session.
    if (disconnectedSpy.isEmpty())
        disconnectedSpy.wait(5000);
    delete browser.data();
    delete client;
    QVERIFY2(ended, "the traversal did not end when its read session was lost");
    QCOMPARE(completion.state, CloneCompletion::State::SessionLost);
}

namespace {

/*!
 * \internal
 * \brief Returns the captured tree of \a nodes as comparable lines.
 * \param nodes Captured nodes.
 *
 * One line per node: node id, parent, browse name, reference type, type
 * definition and node class.
 */
QStringList treeLines(const QList<CloneNode> &nodes)
{
    QStringList lines;
    for (const CloneNode &node : nodes) {
        lines.append(QStringList{node.nodeId, node.parentNodeId, node.browseName,
                                 node.referenceTypeId, node.typeDefinitionId,
                                 QString::number(node.nodeClass)}
                         .join(QLatin1Char('|')));
    }
    lines.sort();
    return lines;
}

} // namespace

void CloneTraversalTest::directBrowseRecordsDeniedBrowse()
{
    const Result result = runDirect(m_server.nodeId("Faults"), CloneOptions(), directConnection());
    QVERIFY(result.finished);
    QCOMPARE(result.completion.browseProvider, QStringLiteral("open62541"));
    const CloneNode denied = find(result.nodes, m_server.nodeId("Faults.Denied"));
    QCOMPARE(denied.nodeId, m_server.nodeId("Faults.Denied"));
    QCOMPARE(denied.browseOutcome, BrowseOutcome::Failed);
    QCOMPARE(denied.browseStatus, quint32(QOpcUa::UaStatusCode::BadUserAccessDenied));
    QCOMPARE(result.completion.failedBrowses, 1);
}

void CloneTraversalTest::directMatchesQtResults_data()
{
    QTest::addColumn<QString>("root");
    QTest::newRow("Bulk") << "Bulk";
    QTest::newRow("Tables") << "Tables";
    QTest::newRow("Structs") << "Structs";
    QTest::newRow("Leaks") << "Leaks";
}

void CloneTraversalTest::directMatchesQtResults()
{
    QFETCH(QString, root);
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const QString rootId = m_server.nodeId(root.toUtf8().constData());
    const Result qt = run(rootId, options);
    const Result direct = runDirect(rootId, options, directConnection());
    QVERIFY(qt.finished);
    QVERIFY(direct.finished);
    QCOMPARE(qt.completion.browseProvider, QStringLiteral("qt"));
    QCOMPARE(direct.completion.browseProvider, QStringLiteral("open62541"));
    QCOMPARE(direct.completion.state, qt.completion.state);
    QCOMPARE(treeLines(direct.nodes), treeLines(qt.nodes));
}

void CloneTraversalTest::directBatchesBrowseRequests()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const Result result = runDirect(m_server.nodeId("Bulk"), options, directConnection());
    QVERIFY(result.finished);
    QCOMPARE(result.completion.browseProvider, QStringLiteral("open62541"));
    QVERIFY(result.completion.browseServiceRequests > 0);
    QVERIFY2(result.completion.browseServiceRequests * 20 <= result.completion.nodeCount,
             qPrintable(QStringLiteral("%1 requests for %2 nodes")
                            .arg(result.completion.browseServiceRequests)
                            .arg(result.completion.nodeCount)));
}

void CloneTraversalTest::directCompletesContinuationPoints()
{
    const Result qt = run(m_server.nodeId("Bulk"));
    const Result direct = runDirect(m_server.nodeId("Bulk"), CloneOptions(), directConnection());
    QVERIFY(qt.finished);
    QVERIFY(direct.finished);
    QCOMPARE(direct.completion.browseProvider, QStringLiteral("open62541"));
    QCOMPARE(direct.completion.nodeCount, qt.completion.nodeCount);
    QCOMPARE(direct.completion.nodeCount, kBulkCount);
    // The Bulk folder alone needs at least five BrowseNext calls (1000 references each).
    const int browseCalls = (direct.completion.browseRequests + 99) / 100;
    QVERIFY2(direct.completion.browseServiceRequests >= browseCalls + 5,
             qPrintable(QString::number(direct.completion.browseServiceRequests)));
}

void CloneTraversalTest::directFallsBackWhenUnreachable()
{
    DirectBrowseConnection unreachable = directConnection();
    unreachable.endpointUrl = QStringLiteral("opc.tcp://127.0.0.1:1");
    const Result qt = run(m_server.nodeId("Area"));
    const Result fallback = runDirect(m_server.nodeId("Area"), CloneOptions(), unreachable);
    QVERIFY(fallback.finished);
    QCOMPARE(fallback.completion.browseProvider, QStringLiteral("qt"));
    QVERIFY(!fallback.completion.browseProviderReason.isEmpty());
    QCOMPARE(treeLines(fallback.nodes), treeLines(qt.nodes));

    DirectBrowseConnection unusable = directConnection();
    unusable.usable = false;
    unusable.reason = QStringLiteral("security mode is not None");
    const Result skipped = runDirect(m_server.nodeId("Area"), CloneOptions(), unusable);
    QVERIFY(skipped.finished);
    QCOMPARE(skipped.completion.browseProvider, QStringLiteral("qt"));
    QCOMPARE(skipped.completion.browseProviderReason, QStringLiteral("security mode is not None"));

    CloneOptions forced;
    forced.useDirectBrowse = false;
    const Result forcedQt = runDirect(m_server.nodeId("Area"), forced, directConnection());
    QVERIFY(forcedQt.finished);
    QCOMPARE(forcedQt.completion.browseProvider, QStringLiteral("qt"));
}

void CloneTraversalTest::directUserNameSession()
{
    const Result user = runDirect(m_server.nodeId("Area"), CloneOptions(),
                                  directConnection(QStringLiteral("operator"),
                                                   QStringLiteral("secret")));
    QVERIFY(user.finished);
    QCOMPARE(user.completion.browseProvider, QStringLiteral("open62541"));
    QVERIFY(user.completion.browseProviderReason.isEmpty());

    const Result wrong = runDirect(m_server.nodeId("Area"), CloneOptions(),
                                   directConnection(QStringLiteral("operator"),
                                                    QStringLiteral("wrong")));
    QVERIFY(wrong.finished);
    QCOMPARE(wrong.completion.browseProvider, QStringLiteral("qt"));
    QVERIFY(!wrong.completion.browseProviderReason.isEmpty());
    QVERIFY(!wrong.completion.browseProviderReason.contains(QStringLiteral("wrong")));
    QCOMPARE(wrong.completion.state, State::Complete);
}

void CloneTraversalTest::directCancelEndsPromptly()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    QElapsedTimer timer;
    timer.start();
    const Result early = runDirect(m_server.nodeId("Bulk"), options, directConnection(), true);
    QVERIFY(early.finished);
    QCOMPARE(early.completion.state, State::Cancelled);
    QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));

    // Cancel while direct Browse requests are running, then delete the
    // browser: the session must close without blocking for long. The server
    // is slowed down so the traversal is still running at the first progress
    // tick (500 ms); an optimized build otherwise finishes Bulk before it.
    m_server.setDelayMs(30);
    const auto resetDelay = qScopeGuard([this] { m_server.setDelayMs(0); });
    auto *browser = new CloneBrowser(m_client, m_server.nodeId("Bulk"), 1, options);
    browser->setDirectBrowse(directConnection());
    QSignalSpy progressSpy(browser, &CloneBrowser::progress);
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    QVERIFY2(progressSpy.wait(10000), finishedSpy.isEmpty() ? "no progress within 10 s"
                                                            : "finished before the first progress");
    QVERIFY(finishedSpy.isEmpty());
    timer.restart();
    browser->cancel();
    QVERIFY(!finishedSpy.isEmpty() || finishedSpy.wait(5000));
    QCOMPARE(finishedSpy.takeFirst().at(3).value<CloneCompletion>().state, State::Cancelled);
    delete browser;
    QVERIFY2(timer.elapsed() < 5000, qPrintable(QString::number(timer.elapsed())));
}

void CloneTraversalTest::directSwitchesToQtWhenSessionLost()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const Result qt = run(m_server.nodeId("Bulk"), options);
    QVERIFY(qt.finished);

    m_server.dropSessionAfter(300);
    const Result switched =
        runDirect(m_server.nodeId("Bulk"), options,
                  directConnection(QStringLiteral("dropper"), QStringLiteral("drop")));
    m_server.dropSessionAfter(0);
    QVERIFY(switched.finished);
    QCOMPARE(switched.completion.browseProvider, QStringLiteral("open62541+qt"));
    QVERIFY(!switched.completion.browseProviderReason.isEmpty());
    QVERIFY2(switched.completion.nodesBrowsedBeforeSwitch > 0,
             qPrintable(QString::number(switched.completion.nodesBrowsedBeforeSwitch)));
    QVERIFY(switched.completion.nodesBrowsedBeforeSwitch < switched.completion.nodeCount);
    QCOMPARE(switched.completion.state, State::Complete);
    QCOMPARE(switched.completion.failedBrowses, 0);
    QCOMPARE(treeLines(switched.nodes), treeLines(qt.nodes));
}

namespace {

/*!
 * \internal
 * \brief Log messages captured by captureMessage().
 */
QStringList gCapturedMessages;

QMutex gCapturedMutex; // Messages arrive from the worker threads, too.

/*!
 * \internal
 * \brief Message handler that records every log message in gCapturedMessages.
 * \param type Message type (unused).
 * \param context Message context (unused).
 * \param message The message text.
 */
void captureMessage(QtMsgType, const QMessageLogContext &, const QString &message)
{
    const QMutexLocker locker(&gCapturedMutex);
    gCapturedMessages.append(message);
}

} // namespace

void CloneTraversalTest::directPasswordNotInSnapshotOrLog()
{
    const QString password = QStringLiteral("secret");
    gCapturedMessages.clear();
    QLoggingCategory::setFilterRules(QStringLiteral("*.debug=true"));
    const QtMessageHandler previous = qInstallMessageHandler(captureMessage);
    const Result result = runDirect(m_server.nodeId("Area"), CloneOptions(),
                                    directConnection(QStringLiteral("operator"), password));
    qInstallMessageHandler(previous);
    QLoggingCategory::setFilterRules(QString());
    QVERIFY(result.finished);
    QCOMPARE(result.completion.browseProvider, QStringLiteral("open62541"));
    QVERIFY(!gCapturedMessages.isEmpty());
    const QMutexLocker locker(&gCapturedMutex);
    for (const QString &message : std::as_const(gCapturedMessages))
        QVERIFY2(!message.contains(password), qPrintable(message));

    SnapshotInput input;
    input.nodes = result.nodes;
    input.completion = result.completion;
    const QByteArray json =
        QJsonDocument(AddressSpaceSnapshot::toJson(input)).toJson(QJsonDocument::Compact);
    QVERIFY(!json.contains(password.toUtf8()));
}

void CloneTraversalTest::directSplitsRequestsOnServiceFault()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    const Result qt = run(m_server.nodeId("Tables"), options);
    QVERIFY(qt.finished);

    // The client cannot read the limit and starts with 50 nodes per request;
    // the server refuses anything above 20 with BadTooManyOperations.
    QVERIFY(m_server.setBrowseLimit(20, true));
    const Result direct = runDirect(m_server.nodeId("Tables"), options, directConnection());
    QVERIFY(m_server.setBrowseLimit(100, false));
    QVERIFY(direct.finished);
    QCOMPARE(direct.completion.browseProvider, QStringLiteral("open62541"));
    QCOMPARE(direct.completion.failedBrowses, 0);
    QCOMPARE(direct.completion.state, qt.completion.state);
    QCOMPARE(treeLines(direct.nodes), treeLines(qt.nodes));
}

void CloneTraversalTest::directLongCallKeepsTraversalAlive()
{
    // The first call browses the Bulk folder: one Browse and five BrowseNext
    // requests, each slower than half the idle timeout.
    CloneOptions options;
    options.idleTimeoutMs = 1500;
    options.maxNodes = 50;
    m_server.setDelayMs(350);
    const Result result = runDirect(m_server.nodeId("Bulk"), options, directConnection());
    m_server.setDelayMs(0);
    QVERIFY(result.finished);
    QCOMPARE(result.completion.browseProvider, QStringLiteral("open62541"));
    QVERIFY2(result.completion.state != State::TimedOut,
             qPrintable(QString::number(int(result.completion.state))));
}

void CloneTraversalTest::directCancelDoesNotBlockOnSlowServer()
{
    CloneOptions options;
    options.profile = TraversalProfile::Strict;
    auto *browser = new CloneBrowser(m_client, m_server.nodeId("Bulk"), 1, options);
    browser->setDirectBrowse(directConnection());
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    // A local Browse call is answered within milliseconds, so the work is
    // checked after every event rather than at the progress reports.
    bool browsing = false;
    QElapsedTimer waited;
    waited.start();
    while (!browsing && finishedSpy.isEmpty() && waited.elapsed() < 20000) {
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
        browsing = browser->progressSnapshot().browsing > 0;
    }
    QVERIFY(browsing);

    // From now on every request waits about three seconds for the server.
    m_server.setDelayMs(3000);
    QTest::qWait(200);
    QElapsedTimer timer;
    timer.start();
    browser->cancel();
    QVERIFY(!finishedSpy.isEmpty() || finishedSpy.wait(2000));
    delete browser;
    const qint64 elapsed = timer.elapsed();
    m_server.setDelayMs(0);
    QVERIFY2(elapsed < 1000, qPrintable(QString::number(elapsed)));
}

void CloneTraversalTest::recordsBrowseOrder()
{
    const Result result = run(m_server.nodeId("Order"));
    QVERIFY(result.finished);
    QCOMPARE(find(result.nodes, m_server.nodeId("Order.Zeta")).browseIndex, 0);
    QCOMPARE(find(result.nodes, m_server.nodeId("Order.Alpha")).browseIndex, 1);
    QCOMPARE(find(result.nodes, m_server.nodeId("Order.Mid")).browseIndex, 2);
}

void CloneTraversalTest::marksChildrenCutByNodeLimit()
{
    CloneOptions options;
    options.captureRoot = true;
    options.maxNodes = 10;
    const Result result = run(m_server.nodeId("Bulk"), options);
    QVERIFY(result.finished);
    QVERIFY(result.completion.nodeLimitReached);
    const CloneNode bulk = find(result.nodes, m_server.nodeId("Bulk"));
    QCOMPARE(bulk.nodeId, m_server.nodeId("Bulk"));
    QVERIFY(bulk.childrenTruncated);
    int marked = 0;
    for (const CloneNode &node : result.nodes)
        marked += node.childrenTruncated ? 1 : 0;
    QCOMPARE(marked, 1);
}

void CloneTraversalTest::capturesServerFacts()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    const Result result = run(m_server.nodeId("Order"), options);
    QVERIFY(result.finished);
    const ServerIdentity &server = result.completion.server;
    QCOMPARE(server.operationLimits.value(QStringLiteral("MaxNodesPerBrowse")), quint32(100));
    QCOMPARE(server.operationLimits.value(QStringLiteral("MaxNodesPerRead")), quint32(200));
    QVERIFY(server.serverCapabilities.contains(QStringLiteral("MaxBrowseContinuationPoints")));
}

void CloneTraversalTest::capturesAncestors()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    options.captureRoot = true;
    const Result result = run(m_server.nodeId("Plant"), options);
    QVERIFY(result.finished);
    const QList<AncestorNode> &ancestors = result.completion.ancestors;
    QCOMPARE(ancestors.size(), 2);
    QCOMPARE(ancestors.at(0).nodeId, m_server.nodeId("Area"));
    QCOMPARE(ancestors.at(0).browseName, QStringLiteral("Area"));
    QCOMPARE(ancestors.at(0).nodeClass, 1);
    QCOMPARE(ancestors.at(1).nodeId, m_server.nodeId("Plant"));
    for (const AncestorNode &ancestor : ancestors) {
        QCOMPARE(ancestor.referenceTypeId, QStringLiteral("ns=0;i=35"));
        QCOMPARE(ancestor.typeDefinitionId, QStringLiteral("ns=0;i=61"));
    }
}

void CloneTraversalTest::recordsSessionAuthentication()
{
    auto *browser = new CloneBrowser(m_client, m_server.nodeId("Order"), 1, CloneOptions());
    browser->setSessionAuthentication(QStringLiteral("UserName"), QStringLiteral("operator"));
    QSignalSpy finishedSpy(browser, &CloneBrowser::finished);
    browser->start();
    QVERIFY(finishedSpy.wait(30000));
    const CloneCompletion completion = finishedSpy.takeFirst().at(3).value<CloneCompletion>();
    QCOMPARE(completion.server.authentication, QStringLiteral("UserName"));
    QCOMPARE(completion.server.userName, QStringLiteral("operator"));
    delete browser;
}

void CloneTraversalTest::capturesTypeCatalog()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    const Result result = run(m_server.nodeId("Catalog"), options);
    QVERIFY(result.finished);
    const auto entry = [&result](UA_UInt32 id, quint16 ns) {
        const QString nodeId = QStringLiteral("ns=%1;i=%2").arg(ns).arg(id);
        for (const TypeCatalogEntry &candidate : result.completion.typeCatalog) {
            if (candidate.nodeId == nodeId)
                return candidate;
        }
        return TypeCatalogEntry();
    };
    const quint16 ns = m_server.ns();

    const TypeCatalogEntry localVar = entry(kLocalVarRefId, ns);
    QCOMPARE(localVar.nodeClass, 32); // ReferenceType
    QCOMPARE(localVar.browseName, QStringLiteral("HasLocalVar"));
    QCOMPARE(localVar.superTypeId, QStringLiteral("ns=0;i=47"));
    QCOMPARE(localVar.inverseName, QStringLiteral("LocalVarOf"));
    QVERIFY(!localVar.symmetric);

    const TypeCatalogEntry fbType = entry(kFbTypeId, ns);
    QCOMPARE(fbType.nodeClass, 8); // ObjectType
    QCOMPARE(fbType.superTypeId, QStringLiteral("ns=0;i=58"));

    const TypeCatalogEntry button = entry(kButtonTypeId, ns);
    QCOMPARE(button.nodeClass, 64); // DataType
    QCOMPARE(button.superTypeId, QStringLiteral("ns=0;i=22"));
    QCOMPARE(button.binaryEncodingId, QStringLiteral("ns=%1;i=%2").arg(ns).arg(kButtonEncodingId));
    QVERIFY(button.definition.isEmpty());

    const TypeCatalogEntry vendor = entry(kVendorStringId, ns);
    QCOMPARE(vendor.superTypeId, QStringLiteral("ns=0;i=12"));

    for (const TypeCatalogEntry &candidate : result.completion.typeCatalog)
        QVERIFY2(!candidate.nodeId.startsWith(QLatin1String("ns=0;")), qPrintable(candidate.nodeId));
}

namespace {

/*!
 * \internal
 * \brief Returns the captured dictionary node \a id of namespace \a ns, or a default one.
 */
TypeDictionaryNode dictionaryNode(const CloneCompletion &completion, quint16 ns, UA_UInt32 id)
{
    const QString nodeId = QStringLiteral("ns=%1;i=%2").arg(ns).arg(id);
    for (const TypeDictionaryNode &candidate : completion.typeDictionaries) {
        if (candidate.node.nodeId == nodeId)
            return candidate;
    }
    return {};
}

} // namespace

void CloneTraversalTest::capturesTypeDictionaries()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    options.captureTypeDictionaries = true;
    const Result result = run(m_server.nodeId("Catalog"), options);
    QVERIFY(result.finished);
    const CloneCompletion &completion = result.completion;
    const quint16 ns = m_server.ns();
    QVERIFY(completion.typeDictionariesCaptured);
    QCOMPARE(completion.typeDictionaryErrors, 0);
    QCOMPARE(completion.typeDictionaries.size(), 3);

    const CloneNode dictionary = dictionaryNode(completion, ns, kDictionaryId).node;
    QCOMPARE(completion.typeDictionaries.first().node.nodeId, dictionary.nodeId);
    QCOMPARE(dictionary.browseName, QStringLiteral("TestDictionary"));
    QCOMPARE(dictionary.browseNameNamespace, ns);
    QCOMPARE(dictionary.displayName, QStringLiteral("TestDictionary"));
    QCOMPARE(dictionary.nodeClass, 2);
    QVERIFY(dictionary.isVariable);
    QCOMPARE(dictionary.parentNodeId, QStringLiteral("ns=0;i=93"));
    QCOMPARE(dictionary.referenceTypeId, QStringLiteral("ns=0;i=47"));
    QCOMPARE(dictionary.typeDefinitionId, QStringLiteral("ns=0;i=72"));
    QCOMPARE(dictionary.dataTypeId, QStringLiteral("ns=0;i=15"));
    QCOMPARE(dictionary.valueRank, -1);
    QCOMPARE(dictionary.accessLevel, 1);
    QCOMPARE(dictionary.value.toByteArray(), kDictionaryBytes);

    const CloneNode uri = dictionaryNode(completion, ns, kDictionaryUriId).node;
    QCOMPARE(uri.parentNodeId, dictionary.nodeId);
    QCOMPARE(uri.referenceTypeId, QStringLiteral("ns=0;i=46"));
    QCOMPARE(uri.value.toString(), QStringLiteral("urn:test:dictionary"));

    const TypeDictionaryNode description = dictionaryNode(completion, ns, kDescriptionId);
    QCOMPARE(description.node.typeDefinitionId, QStringLiteral("ns=0;i=69"));
    QCOMPARE(description.node.value.toString(), QStringLiteral("ST_Button"));
    QCOMPARE(description.descriptionOf,
             QStringList{QStringLiteral("ns=%1;i=%2").arg(ns).arg(kButtonEncodingId)});
}

void CloneTraversalTest::dictionaryIndependentOfValuesAndLimit()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    options.captureTypeDictionaries = true;
    options.readValues = false;
    options.maxNodes = 1;
    const Result result = run(m_server.nodeId("Catalog"), options);
    QVERIFY(result.finished);
    QVERIFY(result.completion.nodeLimitReached);
    QCOMPARE(result.completion.typeDictionaries.size(), 3);
    QCOMPARE(dictionaryNode(result.completion, m_server.ns(), kDictionaryId).node.value.toByteArray(),
             kDictionaryBytes);
}

void CloneTraversalTest::dictionaryReadErrorIsCounted()
{
    CloneOptions options;
    options.captureTwinFacts = true;
    options.captureTypeDictionaries = true;
    gDictionaryFails = true;
    const Result result = run(m_server.nodeId("Catalog"), options);
    gDictionaryFails = false;
    QVERIFY(result.finished);
    QCOMPARE(result.completion.state, CloneCompletion::State::Complete);
    QVERIFY(result.completion.typeDictionariesCaptured);
    QCOMPARE(result.completion.typeDictionaryErrors, 1);
    QCOMPARE(result.completion.typeDictionaries.size(), 3);
    const CloneNode dictionary =
        dictionaryNode(result.completion, m_server.ns(), kDictionaryId).node;
    QVERIFY(dictionary.valueRead);
    QCOMPARE(dictionary.valueStatus, quint32(UA_STATUSCODE_BADRESPONSETOOLARGE));
    QCOMPARE(dictionary.dataTypeId, QStringLiteral("ns=0;i=15"));
}

void CloneTraversalTest::dictionaryReadIsSplit()
{
    // The server does not say what it accepts: the reader asks for too much.
    QVERIFY(m_server.setReadLimit(4));
    TypeDictionaryReader reader(
        m_client, {QStringLiteral("ns=%1;i=%2").arg(m_server.ns()).arg(kButtonEncodingId)}, 0);
    QSignalSpy finishedSpy(&reader, &TypeDictionaryReader::finished);
    reader.start();
    const bool finished = finishedSpy.wait(10000);
    QVERIFY(m_server.setReadLimit(200));
    QVERIFY(finished);
    QVERIFY(reader.captured());
    QCOMPARE(reader.errorCount(), 0);
    QCOMPARE(reader.nodes().size(), 3);
    for (const TypeDictionaryNode &entry : reader.nodes())
        QVERIFY2(!entry.node.value.toString().isEmpty(), qPrintable(entry.node.nodeId));
    QCOMPARE(reader.nodes().first().node.value.toByteArray(), kDictionaryBytes);
}

void CloneTraversalTest::dictionaryTooLargeKeepsTheRest()
{
    TypeDictionaryReader reader(
        m_client, {QStringLiteral("ns=%1;i=%2").arg(m_server.ns()).arg(kButtonEncodingId)}, 0);
    QSignalSpy finishedSpy(&reader, &TypeDictionaryReader::finished);
    gDictionaryRead = false;
    gDictionarySlow = true;
    reader.start();
    // A fault of the whole request, as the backend reports it: without results.
    const bool reading = QTest::qWaitFor([]() { return gDictionaryRead.load(); }, 5000);
    emit m_client->readNodeAttributesFinished({}, QOpcUa::UaStatusCode::BadResponseTooLarge);
    const bool finished = !finishedSpy.isEmpty() || finishedSpy.wait(5000);
    gDictionarySlow = false;
    QVERIFY(reading);
    QVERIFY(finished);
    QCOMPARE(finishedSpy.size(), 1);
    QVERIFY(reader.captured());
    QCOMPARE(reader.errorCount(), 1);
    QCOMPARE(reader.nodes().size(), 3);
    const CloneNode dictionary = reader.nodes().first().node;
    QVERIFY(!dictionary.value.isValid());
    QVERIFY(!CloneAttributes::answeredGood(dictionary, QOpcUa::NodeAttribute::Value));
    QCOMPARE(dictionary.dataTypeId, QStringLiteral("ns=0;i=15"));
    for (qsizetype i = 1; i < reader.nodes().size(); ++i)
        QVERIFY(!reader.nodes().at(i).node.value.toString().isEmpty());
    // The late answer of the server is nobody's any more.
    QTest::qWait(700);
    QCOMPARE(finishedSpy.size(), 1);
}

void CloneTraversalTest::noTwinFactsNoDictionary()
{
    const Result result = run(m_server.nodeId("Catalog"));
    QVERIFY(result.finished);
    QVERIFY(!result.completion.typeDictionariesCaptured);
    QVERIFY(result.completion.typeDictionaries.isEmpty());

    CloneOptions options;
    options.captureTwinFacts = true;
    const Result facts = run(m_server.nodeId("Catalog"), options);
    QVERIFY(facts.finished);
    QVERIFY(!facts.completion.typeCatalog.isEmpty());
    QVERIFY(!facts.completion.typeDictionariesCaptured);
    QVERIFY(facts.completion.typeDictionaries.isEmpty());
}

void CloneTraversalTest::readerWithoutClient()
{
    TypeDictionaryReader reader(nullptr, {}, 0);
    QSignalSpy finishedSpy(&reader, &TypeDictionaryReader::finished);
    reader.start();
    QCOMPARE(finishedSpy.size(), 1);
    QVERIFY(!reader.captured());
    QCOMPARE(reader.errorCount(), 0);
}

void CloneTraversalTest::cleanupTestCase()
{
    if (m_client) {
        if (m_client->state() == QOpcUaClient::ClientState::Connected) {
            QSignalSpy disconnectedSpy(m_client, &QOpcUaClient::disconnected);
            m_client->disconnectFromEndpoint();
            disconnectedSpy.wait(5000);
        }
        delete m_client;
        m_client = nullptr;
    }
    m_server.stop();
}

QTEST_GUILESS_MAIN(CloneTraversalTest)

#include "tst_clonetraversal.moc"
