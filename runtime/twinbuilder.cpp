#include "twinbuilder.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>
#include <cstring>
#include <vector>

#include "serverproject/twinproject.h"
#include "twinvalues.h"

/*!
    \class TwinRuntime
    \inmodule OpcUaManager
    \brief Builds and serves the address space of a static twin.

    A static twin is a server that a client cannot tell apart from the source
    server for the captured part of the address space. The runtime builds it
    from a snapshot model:

    \list
    \li the NamespaceArray of the source (namespace 1 is the source's
        application URI, configured by configure());
    \li the ReferenceTypes, ObjectTypes, VariableTypes and DataTypes of the
        type catalog (DataTypes with their Default Binary encoding node);
    \li the ancestors of the snapshot root with their NodeIds;
    \li the type dictionaries below \e{OPC Binary} byte for byte, with their
        descriptions and the HasDescription references of the encodings;
    \li every captured node with its NodeId, BrowseName, DisplayName, reference
        type from the parent, TypeDefinition (an abstract one such as
        BaseVariableType is set after creation), DataType, ValueRank,
        ArrayDimensions, AccessLevel and UserAccessLevel.
    \endlist

    Every variable is served by a data source over an in-memory value, so the
    values reset on restart. A structure variable of a type that
    Twin::deriveLayouts() made whole-readable is encoded from its members on
    every read and decoded into them on every write; other structure types are
    served by field only. The server's own type check runs before the data
    source, so a value of the wrong type is rejected as on the source.
*/

namespace {

/*!
 * \internal
 * \brief Returns the NodeId parsed from \a text, or \a fallback when \a text is empty or invalid.
 * \param text NodeId in Qt's string format.
 * \param fallback Numeric namespace-0 id used instead.
 */
UA_NodeId nodeIdOr(const QString &text, UA_UInt32 fallback)
{
    UA_NodeId id;
    if (!text.isEmpty() && TwinValues::parseNodeId(text, &id))
        return id;
    return UA_NODEID_NUMERIC(0, fallback);
}

/*!
 * \internal
 * \brief Parses the NodeId \a text that must be valid into \a out.
 * \param text NodeId of a captured node or type.
 * \param out Receives the NodeId.
 * \param error Receives the reason when \a text cannot be parsed.
 *
 * A twin never invents a NodeId: an unparseable one ends the build.
 */
bool requiredNodeId(const QString &text, UA_NodeId *out, QString *error)
{
    if (TwinValues::parseNodeId(text, out))
        return true;
    UA_NodeId_clear(out);
    *error = QStringLiteral("invalid NodeId in the snapshot: %1").arg(text);
    return false;
}

/*!
 * \internal
 * \brief Returns whether \a server has a node \a id.
 */
bool nodeExists(UA_Server *server, const UA_NodeId &id)
{
    UA_NodeClass nodeClass;
    return UA_Server_readNodeClass(server, id, &nodeClass) == UA_STATUSCODE_GOOD;
}

/*!
 * \internal
 * \brief Returns \a text as a localized text (locale empty) allocated for open62541.
 */
UA_LocalizedText localized(const QString &text)
{
    UA_LocalizedText result;
    UA_LocalizedText_init(&result);
    const QByteArray utf8 = text.toUtf8();
    result.text = UA_STRING_ALLOC(utf8.constData());
    return result;
}

/*!
 * \internal
 * \brief Returns the BrowseName \a name in namespace \a ns, allocated for open62541.
 */
UA_QualifiedName qualified(quint16 ns, const QString &name)
{
    const QByteArray utf8 = name.toUtf8();
    return UA_QUALIFIEDNAME_ALLOC(ns, utf8.constData());
}

/*!
 * \internal
 * \brief Replaces the TypeDefinition of \a node from \a from to \a to.
 *
 * open62541 does not create instances of abstract types such as
 * BaseVariableType, which CODESYS uses; the node is created with a concrete
 * type and the reference is changed afterwards.
 */
bool replaceTypeDefinition(UA_Server *server, const UA_NodeId &node, const UA_NodeId &from,
                           const UA_NodeId &to)
{
    UA_ExpandedNodeId oldTarget;
    UA_ExpandedNodeId_init(&oldTarget);
    oldTarget.nodeId = from;
    UA_ExpandedNodeId newTarget;
    UA_ExpandedNodeId_init(&newTarget);
    newTarget.nodeId = to;
    const UA_NodeId hasTypeDefinition = UA_NODEID_NUMERIC(0, UA_NS0ID_HASTYPEDEFINITION);
    return UA_Server_deleteReference(server, node, hasTypeDefinition, true, oldTarget, true)
               == UA_STATUSCODE_GOOD
           && UA_Server_addReference(server, node, hasTypeDefinition, newTarget, true)
                  == UA_STATUSCODE_GOOD;
}

/*!
 * \internal
 * \brief Returns a new encoded ExtensionObject with \a body and the encoding \a encodingId.
 */
UA_ExtensionObject *newExtensionObject(const QString &encodingId, const QByteArray &body)
{
    UA_ExtensionObject *object = UA_ExtensionObject_new();
    object->encoding = UA_EXTENSIONOBJECT_ENCODED_BYTESTRING;
    TwinValues::parseNodeId(encodingId, &object->content.encoded.typeId);
    UA_ByteString_allocBuffer(&object->content.encoded.body, size_t(body.size()));
    if (body.size() > 0)
        std::memcpy(object->content.encoded.body.data, body.constData(), size_t(body.size()));
    return object;
}

/*!
 * \internal
 * \brief Returns the body of the encoded ExtensionObject \a object with \a encodingId, or false.
 */
bool bodyOf(const UA_ExtensionObject &object, const QString &encodingId, QByteArray *body)
{
    if (object.encoding != UA_EXTENSIONOBJECT_ENCODED_BYTESTRING)
        return false;
    UA_NodeId expected;
    if (!TwinValues::parseNodeId(encodingId, &expected))
        return false;
    const bool matches = UA_NodeId_equal(&expected, &object.content.encoded.typeId);
    UA_NodeId_clear(&expected);
    if (!matches)
        return false;
    *body = QByteArray(reinterpret_cast<const char *>(object.content.encoded.body.data),
                       qsizetype(object.content.encoded.body.length));
    return true;
}

/*!
 * \internal
 * \brief Data-source read of a twin variable: the stored value, or a structure
 * encoded from its members.
 */
UA_StatusCode readTwinValue(UA_Server *, const UA_NodeId *, void *, const UA_NodeId *,
                            void *nodeContext, UA_Boolean includeSourceTimeStamp,
                            const UA_NumericRange *range, UA_DataValue *value)
{
    auto *variable = static_cast<TwinRuntime::Variable *>(nodeContext);
    // While the twin is built, open62541 reads each new node once to type-check
    // it. Every variable answers empty then: structure members are not linked
    // yet, and a source may serve values that do not match their own DataType
    // or ValueRank (CODESYS properties: UInt32, ValueRank 0, a scalar Int32),
    // which the twin serves as captured.
    if (!variable->runtime->isReady()) {
        value->hasValue = true;
        return UA_STATUSCODE_GOOD;
    }
    if (!variable->structTypeId.isEmpty()) {
        if (!variable->whole) {
            value->hasStatus = true;
            value->status = UA_STATUSCODE_BADNOTSUPPORTED;
            return UA_STATUSCODE_GOOD;
        }
        const TwinRuntime *runtime = variable->runtime;
        const QString encoding = runtime->encodingOf(variable->structTypeId);
        if (variable->valueRank >= 1) {
            auto *array = static_cast<UA_ExtensionObject *>(
                UA_Array_new(size_t(variable->elements.size()), &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]));
            for (qsizetype i = 0; i < variable->elements.size(); ++i) {
                bool ok = false;
                const QByteArray body = runtime->encodeStructure(variable->elements.at(i), &ok);
                UA_ExtensionObject *object = newExtensionObject(encoding, body);
                array[i] = *object;
                UA_free(object);
                if (!ok) {
                    UA_Array_delete(array, size_t(variable->elements.size()),
                                    &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
                    value->hasStatus = true;
                    value->status = UA_STATUSCODE_BADINTERNALERROR;
                    return UA_STATUSCODE_GOOD;
                }
            }
            UA_Variant_setArray(&value->value, array, size_t(variable->elements.size()),
                                &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
            if (!variable->arrayDimensions.empty()
                && UA_Array_copy(variable->arrayDimensions.data(), variable->arrayDimensions.size(),
                                 reinterpret_cast<void **>(&value->value.arrayDimensions),
                                 &UA_TYPES[UA_TYPES_UINT32])
                       == UA_STATUSCODE_GOOD)
                value->value.arrayDimensionsSize = variable->arrayDimensions.size();
        } else {
            bool ok = false;
            const QByteArray body = runtime->encodeStructure(variable, &ok);
            if (!ok) {
                value->hasStatus = true;
                value->status = UA_STATUSCODE_BADINTERNALERROR;
                return UA_STATUSCODE_GOOD;
            }
            UA_Variant_setScalar(&value->value, newExtensionObject(encoding, body),
                                 &UA_TYPES[UA_TYPES_EXTENSIONOBJECT]);
        }
    } else if (range) {
        const UA_StatusCode status = UA_Variant_copyRange(&variable->value, &value->value, *range);
        if (status != UA_STATUSCODE_GOOD) {
            value->hasStatus = true;
            value->status = status;
            return UA_STATUSCODE_GOOD;
        }
    } else {
        UA_Variant_copy(&variable->value, &value->value);
    }
    value->hasValue = true;
    if (includeSourceTimeStamp) {
        value->hasSourceTimestamp = true;
        value->sourceTimestamp = UA_DateTime_now();
    }
    return UA_STATUSCODE_GOOD;
}

/*!
 * \internal
 * \brief Data-source write of a twin variable: stores the value, or decodes a
 * structure body into the members. The server has already checked the type.
 */
UA_StatusCode writeTwinValue(UA_Server *, const UA_NodeId *, void *, const UA_NodeId *,
                             void *nodeContext, const UA_NumericRange *range,
                             const UA_DataValue *value)
{
    auto *variable = static_cast<TwinRuntime::Variable *>(nodeContext);
    // Writes while the twin is built come from open62541 itself (type
    // defaults); the captured values stay.
    if (!variable->runtime->isReady())
        return UA_STATUSCODE_GOOD;
    if (!value->hasValue)
        return UA_STATUSCODE_BADTYPEMISMATCH;
    if (!variable->structTypeId.isEmpty()) {
        if (!variable->whole)
            return UA_STATUSCODE_BADNOTSUPPORTED;
        if (range || value->value.type != &UA_TYPES[UA_TYPES_EXTENSIONOBJECT])
            return UA_STATUSCODE_BADTYPEMISMATCH;
        TwinRuntime *runtime = variable->runtime;
        const QString encoding = runtime->encodingOf(variable->structTypeId);
        const auto *objects = static_cast<const UA_ExtensionObject *>(value->value.data);
        if (variable->valueRank >= 1) {
            if (UA_Variant_isScalar(&value->value)
                || value->value.arrayLength != size_t(variable->elements.size()))
                return UA_STATUSCODE_BADTYPEMISMATCH;
            if (!variable->arrayDimensions.empty()
                && !std::equal(variable->arrayDimensions.cbegin(), variable->arrayDimensions.cend(),
                               value->value.arrayDimensions,
                               value->value.arrayDimensions + value->value.arrayDimensionsSize))
                return UA_STATUSCODE_BADTYPEMISMATCH;
            QList<QByteArray> bodies;
            for (size_t i = 0; i < value->value.arrayLength; ++i) {
                QByteArray body;
                if (!bodyOf(objects[i], encoding, &body))
                    return UA_STATUSCODE_BADTYPEMISMATCH;
                bodies.append(body);
            }
            return runtime->decodeStructures(variable->elements, bodies)
                       ? UA_STATUSCODE_GOOD
                       : UA_STATUSCODE_BADDECODINGERROR;
        }
        if (!UA_Variant_isScalar(&value->value))
            return UA_STATUSCODE_BADTYPEMISMATCH;
        QByteArray body;
        if (!bodyOf(*objects, encoding, &body))
            return UA_STATUSCODE_BADTYPEMISMATCH;
        return runtime->decodeStructure(variable, body) ? UA_STATUSCODE_GOOD
                                                        : UA_STATUSCODE_BADDECODINGERROR;
    }
    if (range) {
        return UA_Variant_setRangeCopy(&variable->value, value->value.data,
                                       value->value.arrayLength, *range);
    }
    UA_Variant copy;
    const UA_StatusCode status = UA_Variant_copy(&value->value, &copy);
    if (status != UA_STATUSCODE_GOOD)
        return status;
    UA_Variant_clear(&variable->value);
    variable->value = copy;
    return UA_STATUSCODE_GOOD;
}

/*!
 * \internal
 * \brief A type to create from the catalog (or, for older snapshots, from the DataTypes).
 */
struct TypeSpec
{
    Twin::TypeEntry entry;  //!< Names, class, supertype and encoding.
    bool structure = false; //!< A DataType below Structure.
};

/*!
 * \internal
 * \brief Returns the default supertype of a type of \a nodeClass.
 */
UA_UInt32 defaultSuperType(int nodeClass, bool structure)
{
    switch (nodeClass) {
    case 8: return UA_NS0ID_BASEOBJECTTYPE;
    case 16: return UA_NS0ID_BASEDATAVARIABLETYPE;
    case 32: return UA_NS0ID_HIERARCHICALREFERENCES;
    default: return structure ? UA_NS0ID_STRUCTURE : UA_NS0ID_BASEDATATYPE;
    }
}

/*!
 * \internal
 * \brief Creates the type \a spec below its supertype.
 */
UA_StatusCode addType(UA_Server *server, const TypeSpec &spec)
{
    const Twin::TypeEntry &type = spec.entry;
    UA_NodeId id;
    if (!TwinValues::parseNodeId(type.nodeId, &id))
        return UA_STATUSCODE_BADNODEIDINVALID;
    UA_NodeId super = nodeIdOr(type.superTypeId, defaultSuperType(type.nodeClass, spec.structure));
    UA_QualifiedName name = qualified(type.browseNameNamespace, type.browseName);
    const UA_NodeId hasSubtype = UA_NODEID_NUMERIC(0, UA_NS0ID_HASSUBTYPE);
    UA_StatusCode status = UA_STATUSCODE_BADNODECLASSINVALID;
    switch (type.nodeClass) {
    case 8: {
        UA_ObjectTypeAttributes attr = UA_ObjectTypeAttributes_default;
        attr.displayName = localized(type.displayName);
        attr.isAbstract = type.isAbstract;
        status = UA_Server_addObjectTypeNode(server, id, super, hasSubtype, name, attr, nullptr,
                                             nullptr);
        UA_LocalizedText_clear(&attr.displayName);
        break;
    }
    case 16: {
        UA_VariableTypeAttributes attr = UA_VariableTypeAttributes_default;
        attr.displayName = localized(type.displayName);
        attr.isAbstract = type.isAbstract;
        status = UA_Server_addVariableTypeNode(server, id, super, hasSubtype, name,
                                               UA_NODEID_NULL, attr, nullptr, nullptr);
        UA_LocalizedText_clear(&attr.displayName);
        break;
    }
    case 32: {
        UA_ReferenceTypeAttributes attr = UA_ReferenceTypeAttributes_default;
        attr.displayName = localized(type.displayName);
        attr.isAbstract = type.isAbstract;
        attr.symmetric = type.symmetric;
        attr.inverseName = localized(type.inverseName);
        status = UA_Server_addReferenceTypeNode(server, id, super, hasSubtype, name, attr,
                                                nullptr, nullptr);
        UA_LocalizedText_clear(&attr.displayName);
        UA_LocalizedText_clear(&attr.inverseName);
        break;
    }
    case 64:
    default: {
        UA_DataTypeAttributes attr = UA_DataTypeAttributes_default;
        attr.displayName = localized(type.displayName);
        attr.isAbstract = type.isAbstract;
        status = UA_Server_addDataTypeNode(server, id, super, hasSubtype, name, attr, nullptr,
                                           nullptr);
        UA_LocalizedText_clear(&attr.displayName);
        if (status == UA_STATUSCODE_GOOD && !type.binaryEncodingId.isEmpty()) {
            UA_NodeId encoding = nodeIdOr(type.binaryEncodingId, 0);
            UA_ObjectAttributes encodingAttr = UA_ObjectAttributes_default;
            encodingAttr.displayName = localized(QStringLiteral("Default Binary"));
            // The encoding hangs below its DataType (HasComponent), named by HasEncoding.
            status = UA_Server_addObjectNode(server, encoding, id,
                                             UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT),
                                             UA_QUALIFIEDNAME(0, const_cast<char *>("Default Binary")),
                                             UA_NODEID_NUMERIC(0, UA_NS0ID_DATATYPEENCODINGTYPE),
                                             encodingAttr, nullptr, nullptr);
            UA_LocalizedText_clear(&encodingAttr.displayName);
            UA_ExpandedNodeId target;
            UA_ExpandedNodeId_init(&target);
            target.nodeId = encoding;
            if (status == UA_STATUSCODE_GOOD)
                status = UA_Server_addReference(server, id,
                                                UA_NODEID_NUMERIC(0, UA_NS0ID_HASENCODING),
                                                target, true);
            UA_NodeId_clear(&encoding);
        }
        break;
    }
    }
    UA_QualifiedName_clear(&name);
    UA_NodeId_clear(&id);
    UA_NodeId_clear(&super);
    return status;
}

} // namespace

/*!
 * \brief Deletes the stored values.
 */
TwinRuntime::~TwinRuntime()
{
    for (Variable &variable : m_variables)
        UA_Variant_clear(&variable.value);
}

/*!
 * \brief Applies the source's application URI, OperationLimits and BuildInfo to \a config.
 * \param config Server configuration after the security setup.
 * \param model The twin model.
 *
 * open62541 takes namespace 1 from the application URI at start-up, so this
 * makes the twin's namespace 1 the source's.
 */
UA_StatusCode TwinRuntime::configure(UA_ServerConfig *config, const Twin::TwinModel &model)
{
    const QString applicationUri = model.namespaceUris.value(1);
    if (!applicationUri.isEmpty()) {
        const QByteArray uri = applicationUri.toUtf8();
        UA_String_clear(&config->applicationDescription.applicationUri);
        config->applicationDescription.applicationUri = UA_STRING_ALLOC(uri.constData());
        for (size_t i = 0; i < config->endpointsSize; ++i) {
            UA_String_clear(&config->endpoints[i].server.applicationUri);
            config->endpoints[i].server.applicationUri = UA_STRING_ALLOC(uri.constData());
        }
    }

    const auto limit = [&model](const char *name, UA_UInt32 *field) {
        const auto it = model.operationLimits.constFind(QLatin1String(name));
        if (it != model.operationLimits.constEnd())
            *field = it.value();
    };
    limit("MaxNodesPerRead", &config->maxNodesPerRead);
    limit("MaxNodesPerWrite", &config->maxNodesPerWrite);
    limit("MaxNodesPerMethodCall", &config->maxNodesPerMethodCall);
    limit("MaxNodesPerBrowse", &config->maxNodesPerBrowse);
    limit("MaxNodesPerRegisterNodes", &config->maxNodesPerRegisterNodes);
    limit("MaxNodesPerTranslateBrowsePathsToNodeIds",
          &config->maxNodesPerTranslateBrowsePathsToNodeIds);
    limit("MaxNodesPerNodeManagement", &config->maxNodesPerNodeManagement);
    limit("MaxMonitoredItemsPerCall", &config->maxMonitoredItemsPerCall);

    const auto text = [&model](const char *key, UA_String *field) {
        const QString value = model.server.value(QLatin1String(key)).toString();
        if (value.isEmpty())
            return;
        UA_String_clear(field);
        *field = UA_STRING_ALLOC(value.toUtf8().constData());
    };
    text("productUri", &config->buildInfo.productUri);
    text("manufacturerName", &config->buildInfo.manufacturerName);
    text("productName", &config->buildInfo.productName);
    text("softwareVersion", &config->buildInfo.softwareVersion);
    text("buildNumber", &config->buildInfo.buildNumber);
    const QDateTime buildDate =
        QDateTime::fromString(model.server.value(QStringLiteral("buildDate")).toString(),
                              Qt::ISODateWithMs);
    if (buildDate.isValid())
        config->buildInfo.buildDate = buildDate.toMSecsSinceEpoch() * 10000
                                      + UA_DATETIME_UNIX_EPOCH;
    config->allowEmptyVariables = UA_RULEHANDLING_ACCEPT;
    return UA_STATUSCODE_GOOD;
}

/*!
 * \brief Writes the source's ServerCapabilities into the twin's namespace-0 variables.
 * \param server The started server.
 *
 * Only the published values change; open62541 enforces its own limits for
 * continuation points and array lengths (a listed simplification).
 */
void TwinRuntime::applyCapabilities(UA_Server *server) const
{
    struct Capability
    {
        const char *name;   // BrowseName of the variable.
        UA_UInt32 id;       // Its namespace-0 numeric id.
        bool uint16;        // UInt16 (continuation points) or UInt32.
    };
    static const Capability capabilities[] = {
        {"MaxBrowseContinuationPoints", 2735, true},
        {"MaxQueryContinuationPoints", 2736, true},
        {"MaxHistoryContinuationPoints", 2737, true},
        {"MaxArrayLength", 11702, false},
        {"MaxStringLength", 11703, false},
        {"MaxByteStringLength", 12911, false},
    };
    for (const Capability &capability : capabilities) {
        const auto it = m_capabilities.constFind(QLatin1String(capability.name));
        if (it == m_capabilities.constEnd())
            continue;
        UA_Variant value;
        UA_UInt16 narrow = UA_UInt16(it.value());
        UA_UInt32 wide = it.value();
        if (capability.uint16)
            UA_Variant_setScalar(&value, &narrow, &UA_TYPES[UA_TYPES_UINT16]);
        else
            UA_Variant_setScalar(&value, &wide, &UA_TYPES[UA_TYPES_UINT32]);
        UA_Server_writeValue(server, UA_NODEID_NUMERIC(0, capability.id), value);
    }
}

/*!
 * \brief Builds \a model into \a server.
 * \param server Server configured with configure(), not yet started.
 * \param model The twin model.
 * \param report Receives what was built and the simplifications.
 * \param error Receives the reason of a failure.
 */
bool TwinRuntime::build(UA_Server *server, const Twin::TwinModel &model, TwinReport *report,
                        QString *error)
{
    *report = TwinReport();
    report->snapshotComplete = model.complete;
    report->incompleteReasons = model.reasons;
    report->simplifications = Twin::knownSimplifications(model);
    m_layouts = Twin::deriveLayouts(model);
    m_capabilities = model.serverCapabilities;

    // Namespaces: 0 and 1 are the server's (1 = application URI, configure()).
    const QString applicationUri = QString::fromUtf8(
        reinterpret_cast<const char *>(UA_Server_getConfig(server)->applicationDescription.applicationUri.data),
        qsizetype(UA_Server_getConfig(server)->applicationDescription.applicationUri.length));
    if (model.namespaceUris.size() > 1 && model.namespaceUris.at(1) != applicationUri) {
        *error = QStringLiteral("namespace index mismatch: namespace 1 is %1, expected %2")
                     .arg(applicationUri, model.namespaceUris.at(1));
        return false;
    }
    for (qsizetype i = 2; i < model.namespaceUris.size(); ++i) {
        QString uri = model.namespaceUris.at(i);
        if (uri.isEmpty()) {
            uri = QStringLiteral("urn:twin:unused-namespace-%1").arg(i);
            report->simplifications.append(
                QStringLiteral("namespace %1 was empty in the snapshot; a placeholder URI is used").arg(i));
        }
        const UA_UInt16 index = UA_Server_addNamespace(server, uri.toUtf8().constData());
        if (index != i) {
            *error = QStringLiteral("namespace index mismatch: %1 got index %2, expected %3")
                         .arg(uri)
                         .arg(index)
                         .arg(i);
            return false;
        }
    }

    // Types: from the catalog, plus DataTypes of older snapshots.
    QList<TypeSpec> types;
    QSet<QString> typeIds;
    for (const Twin::TypeEntry &entry : model.catalog) {
        TypeSpec spec{entry,
                      model.dataTypes.value(entry.nodeId).builtInBase == QLatin1String("Structure")};
        if (spec.structure && spec.entry.binaryEncodingId.isEmpty())
            spec.entry.binaryEncodingId = m_layouts.value(entry.nodeId).encodingId;
        types.append(spec);
        typeIds.insert(entry.nodeId);
    }
    for (const Twin::DataTypeInfo &info : model.dataTypes) {
        if (info.nodeId.startsWith(QLatin1String("ns=0;")) || typeIds.contains(info.nodeId))
            continue;
        TypeSpec spec;
        spec.entry.nodeId = info.nodeId;
        spec.entry.nodeClass = 64;
        spec.entry.browseName = info.name.section(QLatin1Char('.'), -1);
        spec.entry.displayName = spec.entry.browseName;
        spec.entry.superTypeId = info.superTypes.value(0);
        spec.structure = info.builtInBase == QLatin1String("Structure");
        if (spec.structure)
            spec.entry.binaryEncodingId = m_layouts.value(info.nodeId).encodingId;
        UA_NodeId parsed;
        if (TwinValues::parseNodeId(info.nodeId, &parsed)) {
            spec.entry.browseNameNamespace = parsed.namespaceIndex;
            UA_NodeId_clear(&parsed);
        }
        types.append(spec);
        typeIds.insert(info.nodeId);
        report->simplifications.append(
            QStringLiteral("DataType %1 created without a captured type catalog entry").arg(info.name));
    }
    QSet<QString> created;
    int unknownSupertypes = 0;
    bool progress = true;
    while (progress) {
        progress = false;
        for (const TypeSpec &spec : std::as_const(types)) {
            if (created.contains(spec.entry.nodeId))
                continue;
            const QString &super = spec.entry.superTypeId;
            if (!super.isEmpty() && typeIds.contains(super) && !created.contains(super))
                continue;
            if (spec.entry.superTypeId.isEmpty())
                ++unknownSupertypes;
            UA_StatusCode status = addType(server, spec);
            // A source may name a supertype open62541 cannot derive from (CODESYS
            // reports ObjectTypes below the Enumeration DataType); the type is then
            // created below the standard base type of its NodeClass.
            if (status == UA_STATUSCODE_BADPARENTNODEIDINVALID && !super.isEmpty()) {
                TypeSpec fallback = spec;
                fallback.entry.superTypeId.clear();
                status = addType(server, fallback);
                if (status == UA_STATUSCODE_GOOD) {
                    report->simplifications.append(
                        QStringLiteral("type %1: supertype %2 is rejected; the standard base "
                                       "type is used")
                            .arg(spec.entry.nodeId, super));
                }
            }
            if (status != UA_STATUSCODE_GOOD) {
                *error = QStringLiteral("failed to add type %1: %2")
                             .arg(spec.entry.nodeId, QString::fromLatin1(UA_StatusCode_name(status)));
                return false;
            }
            created.insert(spec.entry.nodeId);
            progress = true;
        }
    }
    if (created.size() != types.size()) {
        *error = QStringLiteral("type catalog has a supertype cycle");
        return false;
    }
    if (unknownSupertypes > 0) {
        report->simplifications.append(
            QStringLiteral("%1 type(s) without a captured supertype use the standard base type")
                .arg(unknownSupertypes));
    }

    QHash<QString, const Twin::TypeEntry *> catalog;
    for (const Twin::TypeEntry &entry : model.catalog)
        catalog.insert(entry.nodeId, &entry);
    // BaseVariableType (i=62) is the abstract type CODESYS gives its variables.
    const auto isAbstractType = [&catalog](const QString &typeId) {
        if (typeId == QLatin1String("ns=0;i=62"))
            return true;
        const Twin::TypeEntry *entry = catalog.value(typeId);
        return entry && entry->isAbstract;
    };

    // Ancestors of the root, then the root's own placement.
    QString rootParent = QStringLiteral("ns=0;i=85");
    int substitutedAncestorTypes = 0;
    int valuelessAncestors = 0;
    QString rootReference = QStringLiteral("ns=0;i=35");
    QString rootTypeDefinition;
    for (qsizetype i = 0; i < model.ancestors.size(); ++i) {
        const Twin::TwinNode &ancestor = model.ancestors.at(i);
        if (i == model.ancestors.size() - 1) {
            if (!ancestor.referenceTypeId.isEmpty())
                rootReference = ancestor.referenceTypeId;
            rootTypeDefinition = ancestor.typeDefinitionId;
            break;
        }
        UA_NodeId id;
        if (!requiredNodeId(ancestor.nodeId, &id, error))
            return false;
        UA_StatusCode status = UA_STATUSCODE_GOOD;
        if (!nodeExists(server, id)) {
            UA_NodeId parent = nodeIdOr(rootParent, UA_NS0ID_OBJECTSFOLDER);
            UA_NodeId reference = nodeIdOr(ancestor.referenceTypeId, UA_NS0ID_ORGANIZES);
            if (!nodeExists(server, reference)) {
                UA_NodeId_clear(&reference);
                reference = UA_NODEID_NUMERIC(0, UA_NS0ID_ORGANIZES);
                ++substitutedAncestorTypes;
            }
            const bool variableAncestor = ancestor.nodeClass == 2;
            const UA_UInt32 concreteId =
                variableAncestor ? UA_NS0ID_BASEDATAVARIABLETYPE : UA_NS0ID_BASEOBJECTTYPE;
            QString typeDefinitionId = ancestor.typeDefinitionId;
            if (!typeDefinitionId.isEmpty()) {
                UA_NodeId probe = nodeIdOr(typeDefinitionId, 0);
                if (!nodeExists(server, probe)) {
                    typeDefinitionId.clear();
                    ++substitutedAncestorTypes;
                }
                UA_NodeId_clear(&probe);
            }
            const bool abstractType = isAbstractType(typeDefinitionId);
            UA_NodeId concrete = UA_NODEID_NUMERIC(0, concreteId);
            UA_NodeId typeDefinition =
                abstractType ? concrete : nodeIdOr(typeDefinitionId, concreteId);
            UA_QualifiedName name = qualified(ancestor.browseNameNamespace, ancestor.browseName);
            UA_LocalizedText display = localized(ancestor.displayName.isEmpty()
                                                     ? ancestor.browseName
                                                     : ancestor.displayName);
            if (variableAncestor) {
                // Only the path is captured for ancestors, not their values.
                UA_VariableAttributes attr = UA_VariableAttributes_default;
                attr.displayName = display;
                status = UA_Server_addVariableNode(server, id, parent, reference, name,
                                                   typeDefinition, attr, nullptr, nullptr);
                ++valuelessAncestors;
            } else {
                UA_ObjectAttributes attr = UA_ObjectAttributes_default;
                attr.displayName = display;
                status = UA_Server_addObjectNode(server, id, parent, reference, name,
                                                 typeDefinition, attr, nullptr, nullptr);
            }
            if (status == UA_STATUSCODE_GOOD && abstractType) {
                UA_NodeId real = nodeIdOr(typeDefinitionId, concreteId);
                if (!replaceTypeDefinition(server, id, concrete, real))
                    status = UA_STATUSCODE_BADTYPEDEFINITIONINVALID;
                UA_NodeId_clear(&real);
            }
            UA_LocalizedText_clear(&display);
            UA_QualifiedName_clear(&name);
            UA_NodeId_clear(&parent);
            UA_NodeId_clear(&reference);
            UA_NodeId_clear(&typeDefinition);
        }
        UA_NodeId_clear(&id);
        if (status != UA_STATUSCODE_GOOD) {
            *error = QStringLiteral("failed to add ancestor %1: %2")
                         .arg(ancestor.nodeId, QString::fromLatin1(UA_StatusCode_name(status)));
            return false;
        }
        rootParent = ancestor.nodeId;
    }

    if (substitutedAncestorTypes > 0) {
        report->simplifications.append(
            QStringLiteral("%1 reference type(s) or TypeDefinition(s) of ancestors were replaced "
                           "by Organizes / the base types")
                .arg(substitutedAncestorTypes));
    }
    if (valuelessAncestors > 0) {
        report->simplifications.append(
            QStringLiteral("%1 ancestor variable(s) are served without a value").arg(valuelessAncestors));
    }

    // Captured nodes and the nodes of the type dictionaries, parents first. A
    // whole-server snapshot may hold the dictionaries among its nodes as well,
    // but without their values when it was taken without values.
    QHash<QString, const Twin::TwinNode *> dictionaryNodes;
    for (const Twin::TwinNode &node : model.dictionaryNodes)
        dictionaryNodes.insert(node.nodeId, &node);
    QList<const Twin::TwinNode *> nodes;
    QSet<QString> nodeIds;
    const auto appendCaptured = [&](const Twin::TwinNode &node) {
        const Twin::TwinNode *dictionaryNode = dictionaryNodes.value(node.nodeId);
        nodes.append(dictionaryNode && dictionaryNode->hasValue ? dictionaryNode : &node);
        nodeIds.insert(node.nodeId);
    };
    // The snapshot file lists its nodes by browse path. open62541 serves the
    // children of a node in the order their references were added (up to 16
    // per reference type), so the nodes are added in a pre-order walk from the
    // root along the captured browse order. Nodes the walk does not reach
    // follow in the file's order.
    QList<bool> reached(model.nodes.size(), false);
    QList<qsizetype> walk;
    const qsizetype rootIndex = model.indexOf(model.rootNodeId);
    if (rootIndex >= 0)
        walk.append(rootIndex);
    while (!walk.isEmpty()) {
        const qsizetype index = walk.takeLast();
        if (reached.at(index))
            continue;
        reached[index] = true;
        appendCaptured(model.nodes.at(index));
        const QList<qsizetype> children = model.orderedChildren(model.nodes.at(index).nodeId);
        for (auto it = children.crbegin(); it != children.crend(); ++it)
            walk.append(*it);
    }
    for (qsizetype i = 0; i < model.nodes.size(); ++i) {
        if (!reached.at(i))
            appendCaptured(model.nodes.at(i));
    }
    for (const Twin::TwinNode &node : model.dictionaryNodes) {
        if (nodeIds.contains(node.nodeId))
            continue;
        nodes.append(&node);
        nodeIds.insert(node.nodeId);
    }
    const UA_DataSource dataSource{readTwinValue, writeTwinValue};
    QHash<QString, Variable *> variables;
    QSet<QString> built;
    QList<qsizetype> pending;
    for (qsizetype i = 0; i < nodes.size(); ++i)
        pending.append(i);
    int providedByServer = 0;
    int unsupportedValues = 0;
    int substitutedTypes = 0;
    progress = true;
    while (!pending.isEmpty() && progress) {
        progress = false;
        for (qsizetype p = 0; p < pending.size();) {
            const Twin::TwinNode &node = *nodes.at(pending.at(p));
            const bool isRoot = node.nodeId == model.rootNodeId;
            QString parentId = node.parentNodeId;
            QString referenceId = node.referenceTypeId;
            QString typeDefinitionId = node.typeDefinitionId;
            if (isRoot) {
                parentId = rootParent;
                if (referenceId.isEmpty())
                    referenceId = rootReference;
                if (typeDefinitionId.isEmpty())
                    typeDefinitionId = rootTypeDefinition;
            } else if (parentId.isEmpty()) {
                parentId = model.rootNodeId;
            }
            const bool parentReady = built.contains(parentId) || !nodeIds.contains(parentId);
            if (!parentReady) {
                ++p;
                continue;
            }
            pending.removeAt(p);
            progress = true;

            UA_NodeId id;
            if (!requiredNodeId(node.nodeId, &id, error))
                return false;
            if (nodeExists(server, id)) {
                ++providedByServer;
                built.insert(node.nodeId);
                UA_NodeId_clear(&id);
                continue;
            }
            UA_NodeId parent = nodeIdOr(parentId, UA_NS0ID_OBJECTSFOLDER);
            UA_NodeId reference = nodeIdOr(referenceId, UA_NS0ID_HASCOMPONENT);
            // Types the snapshot names but does not describe (older snapshots
            // without a type catalog) are replaced by their standard bases.
            if (!nodeExists(server, reference)) {
                UA_NodeId_clear(&reference);
                reference = UA_NODEID_NUMERIC(0, UA_NS0ID_HASCOMPONENT);
                ++substitutedTypes;
            }
            if (!typeDefinitionId.isEmpty()) {
                UA_NodeId probe = nodeIdOr(typeDefinitionId, 0);
                if (!nodeExists(server, probe)) {
                    typeDefinitionId.clear();
                    ++substitutedTypes;
                }
                UA_NodeId_clear(&probe);
            }
            UA_QualifiedName name = qualified(node.browseNameNamespace, node.browseName);
            UA_LocalizedText display =
                localized(node.displayName.isEmpty() ? node.browseName : node.displayName);
            UA_StatusCode status = UA_STATUSCODE_GOOD;
            const bool abstractType = isAbstractType(typeDefinitionId);

            if (node.nodeClass == 2) {
                UA_NodeId concrete = UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATAVARIABLETYPE);
                UA_NodeId typeDefinition =
                    abstractType ? concrete : nodeIdOr(typeDefinitionId, UA_NS0ID_BASEDATAVARIABLETYPE);
                UA_NodeId dataType = nodeIdOr(node.dataTypeId, UA_NS0ID_BASEDATATYPE);
                if (!nodeExists(server, dataType)) {
                    UA_NodeId_clear(&dataType);
                    dataType = UA_NODEID_NUMERIC(0, UA_NS0ID_BASEDATATYPE);
                }
                UA_VariableAttributes attr = UA_VariableAttributes_default;
                attr.displayName = display;
                attr.dataType = dataType;
                attr.valueRank = node.valueRank;
                std::vector<UA_UInt32> dimensions;
                if (node.valueRank >= 1) {
                    for (int d = 0; d < node.valueRank; ++d)
                        dimensions.push_back(d < node.arrayDimensions.size() ? node.arrayDimensions.at(d) : 0);
                    attr.arrayDimensions = dimensions.data();
                    attr.arrayDimensionsSize = dimensions.size();
                }
                attr.accessLevel = node.accessLevel;
                attr.userAccessLevel = node.userAccessLevel;

                Variable &variable = m_variables.emplace_back();
                UA_Variant_init(&variable.value);
                variable.runtime = this;
                variable.valueRank = node.valueRank;
                variable.builtIn = node.builtInBase;
                if (node.builtInBase == QLatin1String("Structure")) {
                    variable.structTypeId = node.dataTypeId;
                    variable.whole = m_layouts.value(node.dataTypeId).wholeReadable;
                    if (node.valueRank >= 1)
                        variable.expectedElements = Twin::elementCount(node);
                    if (node.valueRank > 1 && !node.arrayDimensions.contains(0u)) {
                        variable.arrayDimensions.assign(node.arrayDimensions.cbegin(),
                                                        node.arrayDimensions.cend());
                    }
                } else if (node.hasValue
                           && !TwinValues::toVariant(node.value, node.variantType, &variable.value)) {
                    ++unsupportedValues;
                }
                variables.insert(node.nodeId, &variable);
                status = UA_Server_addDataSourceVariableNode(server, id, parent, reference, name,
                                                             typeDefinition, attr, dataSource,
                                                             &variable, nullptr);
                if (status == UA_STATUSCODE_GOOD && abstractType) {
                    UA_NodeId real = nodeIdOr(typeDefinitionId, UA_NS0ID_BASEVARIABLETYPE);
                    if (!replaceTypeDefinition(server, id, concrete, real))
                        status = UA_STATUSCODE_BADTYPEDEFINITIONINVALID;
                    UA_NodeId_clear(&real);
                }
                UA_NodeId_clear(&typeDefinition);
                UA_NodeId_clear(&dataType);
            } else {
                UA_NodeId concrete = UA_NODEID_NUMERIC(0, UA_NS0ID_BASEOBJECTTYPE);
                UA_NodeId typeDefinition =
                    abstractType ? concrete : nodeIdOr(typeDefinitionId, UA_NS0ID_BASEOBJECTTYPE);
                UA_ObjectAttributes attr = UA_ObjectAttributes_default;
                attr.displayName = display;
                status = UA_Server_addObjectNode(server, id, parent, reference, name,
                                                 typeDefinition, attr, nullptr, nullptr);
                if (status == UA_STATUSCODE_GOOD && abstractType) {
                    UA_NodeId real = nodeIdOr(typeDefinitionId, UA_NS0ID_BASEOBJECTTYPE);
                    if (!replaceTypeDefinition(server, id, concrete, real))
                        status = UA_STATUSCODE_BADTYPEDEFINITIONINVALID;
                    UA_NodeId_clear(&real);
                }
                UA_NodeId_clear(&typeDefinition);
            }
            UA_LocalizedText_clear(&display);
            UA_QualifiedName_clear(&name);
            UA_NodeId_clear(&parent);
            UA_NodeId_clear(&reference);
            UA_NodeId_clear(&id);
            if (status != UA_STATUSCODE_GOOD) {
                *error = QStringLiteral("failed to add node %1: %2")
                             .arg(node.nodeId, QString::fromLatin1(UA_StatusCode_name(status)));
                return false;
            }
            built.insert(node.nodeId);
            if (model.index.contains(node.nodeId))
                ++report->nodes;
        }
    }
    if (!pending.isEmpty()) {
        *error = QStringLiteral("%1 node(s) have no reachable parent").arg(pending.size());
        return false;
    }
    if (providedByServer > 0) {
        report->simplifications.append(
            QStringLiteral("%1 captured node(s) of namespace 0 are the twin server's own").arg(providedByServer));
    }
    if (substitutedTypes > 0) {
        report->simplifications.append(
            QStringLiteral("%1 reference type(s) or TypeDefinition(s) not in the snapshot were "
                           "replaced by HasComponent / the base types")
                .arg(substitutedTypes));
    }
    if (unsupportedValues > 0) {
        report->simplifications.append(
            QStringLiteral("%1 captured value(s) of an unsupported type are served empty").arg(unsupportedValues));
    }

    // Additional parents.
    int skippedParents = 0;
    for (const Twin::TwinNode &node : model.nodes) {
        for (const QString &extra : node.additionalParentIds) {
            UA_NodeId parent;
            UA_ExpandedNodeId target;
            UA_ExpandedNodeId_init(&target);
            if (!TwinValues::parseNodeId(extra, &parent)) {
                ++skippedParents;
                continue;
            }
            TwinValues::parseNodeId(node.nodeId, &target.nodeId);
            UA_NodeId reference = nodeIdOr(node.referenceTypeId, UA_NS0ID_HASCOMPONENT);
            if (UA_Server_addReference(server, parent, reference, target, true) != UA_STATUSCODE_GOOD)
                ++skippedParents;
            UA_NodeId_clear(&parent);
            UA_NodeId_clear(&reference);
            UA_ExpandedNodeId_clear(&target);
        }
    }

    // Which description belongs to which encoding.
    report->dictionaries = model.dictionaryCount();
    report->descriptions = model.descriptionCount();
    int skippedDescriptions = 0;
    for (const auto &[encodingId, descriptionId] : model.descriptions) {
        UA_NodeId encoding;
        UA_ExpandedNodeId description;
        UA_ExpandedNodeId_init(&description);
        const bool parsed = TwinValues::parseNodeId(encodingId, &encoding)
                            && TwinValues::parseNodeId(descriptionId, &description.nodeId);
        if (parsed && nodeExists(server, encoding) && nodeExists(server, description.nodeId)
            && UA_Server_addReference(server, encoding,
                                      UA_NODEID_NUMERIC(0, UA_NS0ID_HASDESCRIPTION), description,
                                      true)
                   == UA_STATUSCODE_GOOD)
            ++report->descriptionReferences;
        else
            ++skippedDescriptions;
        UA_NodeId_clear(&encoding);
        UA_ExpandedNodeId_clear(&description);
    }
    if (skippedDescriptions > 0) {
        report->simplifications.append(
            QStringLiteral("%1 type description reference(s) could not be added")
                .arg(skippedDescriptions));
    }

    if (skippedParents > 0) {
        report->simplifications.append(
            QStringLiteral("%1 additional parent reference(s) could not be added").arg(skippedParents));
    }

    // Structure members and array elements.
    for (const Twin::TwinNode &node : model.nodes) {
        Variable *variable = variables.value(node.nodeId);
        if (!variable || variable->structTypeId.isEmpty())
            continue;
        const QList<qsizetype> children = Twin::memberIndices(model, node.nodeId);
        if (variable->valueRank >= 1) {
            for (const qsizetype index : children) {
                Variable *element = variables.value(model.nodes.at(index).nodeId);
                if (element)
                    variable->elements.append(element);
            }
            continue;
        }
        const Twin::Layout layout = m_layouts.value(variable->structTypeId);
        for (const Twin::Field &field : layout.fields) {
            Variable *member = nullptr;
            for (const qsizetype index : children) {
                if (model.nodes.at(index).browseName == field.name) {
                    member = variables.value(model.nodes.at(index).nodeId);
                    break;
                }
            }
            if (!member) {
                variable->members.clear();
                break;
            }
            variable->members.append(member);
        }
    }
    // An instance is served whole only when all its members (and elements) are there.
    int byFieldInstances = 0;
    for (Variable &variable : m_variables) {
        if (!variable.whole)
            continue;
        if (!usable(&variable)) {
            variable.whole = false;
            ++byFieldInstances;
        }
    }
    if (byFieldInstances > 0) {
        report->simplifications.append(
            QStringLiteral("%1 structure variable(s) of a whole-served type are served by field "
                           "only because members or elements are missing")
                .arg(byFieldInstances));
    }

    for (auto it = m_layouts.constBegin(); it != m_layouts.constEnd(); ++it) {
        const QString name = model.dataTypes.value(it.key()).name.isEmpty()
                                 ? it.key()
                                 : model.dataTypes.value(it.key()).name;
        if (it->wholeReadable)
            report->wholeTypes.insert(name, Twin::verificationText(it.value()));
        else
            report->byFieldTypes.insert(name, it->reason);
    }
    m_ready = true;
    return true;
}

/*!
 * \internal
 * \brief Returns the member values of the whole structure \a variable for the codec.
 */
QVariantList TwinRuntime::fieldValues(const Variable *variable, bool *ok) const
{
    *ok = false;
    const auto layout = m_layouts.constFind(variable->structTypeId);
    if (layout == m_layouts.constEnd() || layout->fields.size() != variable->members.size())
        return {};
    QVariantList values;
    for (qsizetype i = 0; i < layout->fields.size(); ++i) {
        const Twin::Field &field = layout->fields.at(i);
        const Variable *member = variable->members.at(i);
        if (field.builtIn == QLatin1String("Structure")) {
            bool nestedOk = false;
            if (field.valueRank >= 1) {
                QVariantList elements;
                for (const Variable *element : member->elements) {
                    elements.append(QVariant(fieldValues(element, &nestedOk)));
                    if (!nestedOk)
                        return {};
                }
                values.append(QVariant(elements));
            } else {
                values.append(QVariant(fieldValues(member, &nestedOk)));
                if (!nestedOk)
                    return {};
            }
            continue;
        }
        const QVariant value = TwinValues::fromVariant(member->value);
        if (!value.isValid() && field.builtIn != QLatin1String("String")
            && field.builtIn != QLatin1String("ByteString"))
            return {};
        values.append(value);
    }
    *ok = true;
    return values;
}

/*!
 * \brief Returns the body of the whole structure \a variable, encoded from its members.
 * \param variable A structure variable (or array element) of a whole-readable type.
 * \param ok Set to false when a member has no usable value.
 */
QByteArray TwinRuntime::encodeStructure(const Variable *variable, bool *ok) const
{
    const QVariantList values = fieldValues(variable, ok);
    if (!*ok)
        return {};
    return Twin::encode(variable->structTypeId, m_layouts, values, ok);
}

/*!
 * \internal
 * \brief Stores \a values (codec form) into the members of \a variable.
 */
bool TwinRuntime::stageFields(Variable *variable, const QVariantList &values, Staged *staged) const
{
    const auto layout = m_layouts.constFind(variable->structTypeId);
    if (layout == m_layouts.constEnd() || layout->fields.size() != values.size()
        || variable->members.size() != values.size())
        return false;
    for (qsizetype i = 0; i < values.size(); ++i) {
        const Twin::Field &field = layout->fields.at(i);
        Variable *member = variable->members.at(i);
        if (field.builtIn == QLatin1String("Structure")) {
            if (field.valueRank >= 1) {
                const QVariantList elements = values.at(i).toList();
                if (elements.size() != member->elements.size())
                    return false;
                for (qsizetype e = 0; e < elements.size(); ++e) {
                    if (!stageFields(member->elements.at(e), elements.at(e).toList(), staged))
                        return false;
                }
            } else if (!stageFields(member, values.at(i).toList(), staged)) {
                return false;
            }
            continue;
        }
        UA_Variant converted;
        if (!TwinValues::fieldToVariant(field.builtIn, field.valueRank, values.at(i), &converted))
            return false;
        staged->append({member, converted});
    }
    return true;
}

/*!
 * \internal
 * \brief Returns whether the structure \a variable has every member (and element) its
 * layout needs, recursively.
 * \param variable A structure variable or array element.
 * \param depth Recursion depth (nested structures).
 */
bool TwinRuntime::usable(const Variable *variable, int depth) const
{
    if (depth > 32 || variable->structTypeId.isEmpty())
        return false;
    if (!m_layouts.value(variable->structTypeId).encodable)
        return false;
    if (variable->valueRank >= 1) {
        if (variable->expectedElements < 0 || variable->elements.size() != variable->expectedElements)
            return false;
        for (const Variable *element : variable->elements) {
            if (!usable(element, depth + 1))
                return false;
        }
        return true;
    }
    const Twin::Layout layout = m_layouts.value(variable->structTypeId);
    if (variable->members.size() != layout.fields.size())
        return false;
    for (qsizetype i = 0; i < layout.fields.size(); ++i) {
        if (layout.fields.at(i).builtIn == QLatin1String("Structure")
            && !usable(variable->members.at(i), depth + 1))
            return false;
    }
    return true;
}

/*!
 * \brief Decodes \a body into the members of \a variable.
 * \param variable A structure variable (or array element) of a whole-readable type.
 * \param body ExtensionObject body written by a client.
 *
 * The body is decoded completely before any member changes, so a body that
 * does not fit the layout leaves the members as they were.
 */
bool TwinRuntime::decodeStructure(Variable *variable, const QByteArray &body)
{
    return decodeStructures({variable}, {body});
}

/*!
 * \brief Stores \a bodies into the structures \a targets as one change.
 * \param targets Structure variables (or array elements) of a whole-readable type.
 * \param bodies One ExtensionObject body per target.
 *
 * Every body is decoded and every member value converted before any member
 * changes; a failure leaves all members as they were.
 */
bool TwinRuntime::decodeStructures(const QList<Variable *> &targets, const QList<QByteArray> &bodies)
{
    if (targets.size() != bodies.size())
        return false;
    Staged staged;
    bool ok = true;
    for (qsizetype i = 0; ok && i < targets.size(); ++i) {
        const QVariantList values =
            Twin::decode(targets.at(i)->structTypeId, m_layouts, bodies.at(i), &ok);
        ok = ok && stageFields(targets.at(i), values, &staged);
    }
    if (!ok) {
        for (auto &[member, value] : staged)
            UA_Variant_clear(&value);
        return false;
    }
    for (auto &[member, value] : staged) {
        UA_Variant_clear(&member->value);
        member->value = value;
    }
    return true;
}

/*!
 * \brief Returns \a report as "TWIN ..." lines.
 * \param report What the twin serves.
 */
QStringList TwinRuntime::reportLines(const TwinReport &report)
{
    QStringList lines;
    lines.append(QStringLiteral("TWIN nodes %1").arg(report.nodes));
    lines.append(report.snapshotComplete
                     ? QStringLiteral("TWIN snapshot complete")
                     : QStringLiteral("TWIN snapshot incomplete: %1")
                           .arg(report.incompleteReasons.join(QStringLiteral(", "))));
    for (auto it = report.wholeTypes.constBegin(); it != report.wholeTypes.constEnd(); ++it)
        lines.append(QStringLiteral("TWIN whole %1 (%2)").arg(it.key(), it.value()));
    for (auto it = report.byFieldTypes.constBegin(); it != report.byFieldTypes.constEnd(); ++it)
        lines.append(QStringLiteral("TWIN by-field %1: %2").arg(it.key(), it.value()));
    if (report.dictionaries > 0) {
        lines.append(
            QStringLiteral("TWIN dictionaries %1, descriptions %2, description references %3")
                .arg(report.dictionaries)
                .arg(report.descriptions)
                .arg(report.descriptionReferences));
    }
    for (const QString &simplification : report.simplifications)
        lines.append(QStringLiteral("TWIN simplification: %1").arg(simplification));
    return lines;
}
