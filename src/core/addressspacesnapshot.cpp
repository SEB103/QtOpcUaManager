#include "addressspacesnapshot.h"

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>

#include <QOpcUaExtensionObject>

#include <QtOpcUa/qopcuatype.h>

#include <algorithm>
#include <numeric>

#include "cloneattributes.h"
#include "snapshotcompleteness.h"
#include "snapshotvaluecodec.h"

/*!
    \namespace AddressSpaceSnapshot
    \inmodule OpcUaManager
    \brief Builds and writes the JSON address-space snapshot (\c{*.uasnapshot.json}).

    The document has these top-level members:

    \list
    \li \c format and \c formatVersion identify the file; \c created and
        \c generator say when and by which application it was written.
    \li \c server holds the endpoint, security and BuildInfo of the source server,
        the session's \c authentication and \c userName (never a password) and,
        for snapshots, the server's \c operationLimits and \c serverCapabilities.
    \li \c ancestors (snapshots of a node) lists the path from the Objects
        folder down to the root: NodeId, names, NodeClass, the reference type
        from the parent and the TypeDefinition of each node; the root is last.
    \li \c typeCatalog (snapshots) describes every ReferenceType, ObjectType,
        VariableType and DataType outside namespace 0 that the nodes or ancestors
        reference: names, NodeClass, \c superTypeId, \c isAbstract, the
        \c inverseName and \c symmetric of reference types, the
        \c binaryEncodingId and \c definition (DataTypeDefinition, when the
        server provides one; otherwise \c definitionStatus) of DataTypes.
    \li \c typeDictionaries (snapshots) holds the server's OPC Binary type
        dictionaries outside namespace 0 as node objects, parents first: each
        dictionary, its properties and its descriptions, always with values. A
        description's \c descriptionOf lists the encodings whose HasDescription
        names it. Empty when the server has none; absent when they were not
        captured. \c completion.typeDictionaryErrors counts failed Browses and
        reads, which do not make the snapshot incomplete.
    \li Each node's \c browseIndex is its position in its parent's Browse
        result (the declaration order on CODESYS); \c browse.childrenTruncated
        marks a node whose children the node limit dropped.
    \li \c namespaces lists the NamespaceArray with each index.
    \li \c scope, \c limits and \c completion describe what was browsed
        (\c scope.strategy: \c strict or \c fast), with which limits and
        traversal profile, and whether the result is complete:
        \c completion.complete and \c completion.reasons follow the single
        completeness rule (see assessCompleteness()); Bad or Uncertain answers
        of the server are counted in \c completion.serverFindings instead.
    \li \c limits.browseProvider says which Browse path ran: \c open62541 (the
        traversal's own open62541 session, per-node Browse StatusCodes as the
        server sent them), \c qt (Qt OPC UA; \c limits.browseProviderReason
        says why the direct session was not used) or \c open62541+qt (the
        direct session was lost and Qt OPC UA browsed the rest;
        \c completion.nodesBrowsedBeforeSwitch). \c completion.browseRequests
        counts browsed nodes, \c completion.browseServiceRequests the Browse and
        BrowseNext service requests.
    \li \c knownLimitations names what the capture cannot see, such as a failed
        Browse of a single node, which Qt OPC UA reports as a node without
        children; it is empty when only the direct open62541 session browsed.
    \li \c dataTypes lists every DataType used by a variable with its name,
        built-in base type, supertype chain and how it was resolved; a
        structure type read as a probe carries \c valueProbe (status, variant
        type, encoding type id, body size, but never the body).
    \li \c nodes lists the nodes sorted by browse path.
    \li \c diagnostics lists the nodes whose attributes or browse failed.
    \endlist

    Since format version 2, a node carries \c browse when it was not browsed
    (state \c failed with its status, or \c notBrowsed with the reason),
    \c capture when it was built from a template element, and \c attributes
    listing every requested attribute that was not answered Good. A browsed
    node whose attributes were all answered Good has none of them, and a
    variable's \c valueRank is written only when it was answered Good.

    A variable's \c value object states its read outcome explicitly: a value
    with \c status, \c variantType, \c data and timestamps; only a \c status
    for a failed read; \c {"read": false} when no answer arrived; or
    \c {"skipped": "structure"} for a structure, whose members are captured as
    nodes of their own. Without values (SnapshotScope::includeValues off) the
    \c value member is absent. A missing value is never written as 0.
*/

namespace {

/*!
 * \internal
 * \brief Returns whether \a status is a Bad status code.
 */
bool isBad(quint32 status)
{
    return (status & 0x80000000u) != 0;
}

/*!
 * \internal
 * \brief Returns the name of OPC UA NodeClass \a nodeClass, or its number when unknown.
 */
QString nodeClassName(int nodeClass)
{
    switch (nodeClass) {
    case 1: return QStringLiteral("Object");
    case 2: return QStringLiteral("Variable");
    case 4: return QStringLiteral("Method");
    case 8: return QStringLiteral("ObjectType");
    case 16: return QStringLiteral("VariableType");
    case 32: return QStringLiteral("ReferenceType");
    case 64: return QStringLiteral("DataType");
    case 128: return QStringLiteral("View");
    default: return QString::number(nodeClass);
    }
}

/*!
 * \internal
 * \brief Returns the names of the bits set in the AccessLevel mask \a accessLevel.
 */
QJsonArray accessLevelNames(int accessLevel)
{
    static const QList<std::pair<int, QString>> bits = {
        {0x01, QStringLiteral("CurrentRead")},   {0x02, QStringLiteral("CurrentWrite")},
        {0x04, QStringLiteral("HistoryRead")},   {0x08, QStringLiteral("HistoryWrite")},
        {0x10, QStringLiteral("SemanticChange")}, {0x20, QStringLiteral("StatusWrite")},
        {0x40, QStringLiteral("TimestampWrite")},
    };
    QJsonArray names;
    for (const auto &[bit, name] : bits) {
        if (accessLevel & bit)
            names.append(name);
    }
    return names;
}

/*!
 * \internal
 * \brief Returns the name of DataType \a resolution.
 */
QString resolutionName(ResolvedDataType::Resolution resolution)
{
    switch (resolution) {
    case ResolvedDataType::Resolution::BuiltIn: return QStringLiteral("BuiltIn");
    case ResolvedDataType::Resolution::KnownSubtype: return QStringLiteral("KnownSubtype");
    case ResolvedDataType::Resolution::Hierarchy: return QStringLiteral("Hierarchy");
    case ResolvedDataType::Resolution::Unresolved: return QStringLiteral("Unresolved");
    case ResolvedDataType::Resolution::None: break;
    }
    return QStringLiteral("None");
}

/*!
 * \internal
 * \brief Returns whether \a type counts as unresolved in the completion counters.
 */
bool isUnresolved(const ResolvedDataType &type)
{
    return type.resolution == ResolvedDataType::Resolution::None
           || type.resolution == ResolvedDataType::Resolution::Unresolved;
}

/*!
 * \internal
 * \brief Returns the name of traversal \a state.
 */
QString stateName(CloneCompletion::State state)
{
    switch (state) {
    case CloneCompletion::State::Complete: return QStringLiteral("Complete");
    case CloneCompletion::State::Truncated: return QStringLiteral("Truncated");
    case CloneCompletion::State::TimedOut: return QStringLiteral("TimedOut");
    case CloneCompletion::State::Cancelled: return QStringLiteral("Cancelled");
    case CloneCompletion::State::SessionLost: return QStringLiteral("SessionLost");
    case CloneCompletion::State::Failed: break;
    }
    return QStringLiteral("Failed");
}

/*!
 * \internal
 * \brief Returns \a dateTime as ISO-8601 UTC with milliseconds.
 */
QString isoUtc(const QDateTime &dateTime)
{
    return dateTime.toUTC().toString(Qt::ISODateWithMs);
}

/*!
 * \internal
 * \brief Returns the \c value object of variable \a node.
 *
 * The read outcome is explicit: skipped structure, no answer, failed read
 * with its status, or the value with status, type, data and timestamps.
 */
QJsonObject valueObject(const CloneNode &node)
{
    if (node.valueSkipped)
        return {{QStringLiteral("skipped"), QStringLiteral("structure")}};

    if (!node.valueRead) {
        QJsonObject notRead{{QStringLiteral("read"), false}};
        for (const QString &error : node.attributeErrors) {
            if (error.startsWith(QLatin1String("Value:"))) {
                notRead.insert(QStringLiteral("reason"), error.mid(6).trimmed());
                break;
            }
        }
        return notRead;
    }

    const QString status = QOpcUa::statusToString(QOpcUa::UaStatusCode(node.valueStatus));
    if (isBad(node.valueStatus))
        return {{QStringLiteral("status"), status}};

    QJsonObject value{{QStringLiteral("status"), status},
                      {QStringLiteral("variantType"),
                       SnapshotValueCodec::variantTypeName(node.value)},
                      {QStringLiteral("data"),
                       SnapshotValueCodec::encodeForValueRank(node.value, node.valueRank)}};
    if (node.sourceTimestamp.isValid())
        value.insert(QStringLiteral("sourceTimestamp"), isoUtc(node.sourceTimestamp));
    if (node.serverTimestamp.isValid())
        value.insert(QStringLiteral("serverTimestamp"), isoUtc(node.serverTimestamp));
    return value;
}

/*!
 * \internal
 * \brief Returns the name and numeric form of \a status as JSON members.
 */
void insertStatus(QJsonObject &object, quint32 status)
{
    object.insert(QStringLiteral("status"),
                  QOpcUa::statusToString(QOpcUa::UaStatusCode(status)));
    object.insert(QStringLiteral("statusCode"), double(status));
}

/*!
 * \internal
 * \brief Returns the outcome part of the \c browse member of \a node; empty for a browsed node.
 * \param node The captured node.
 */
QJsonObject browseOutcomeObject(const CloneNode &node)
{
    const auto notBrowsed = [](const char *reason) {
        return QJsonObject{{QStringLiteral("state"), QStringLiteral("notBrowsed")},
                           {QStringLiteral("reason"), QLatin1String(reason)}};
    };
    switch (node.browseOutcome) {
    case BrowseOutcome::Browsed:
        return {};
    case BrowseOutcome::Failed: {
        QJsonObject failed{{QStringLiteral("state"), QStringLiteral("failed")}};
        insertStatus(failed, node.browseStatus);
        return failed;
    }
    case BrowseOutcome::LeafHeuristic:
        return notBrowsed("leafHeuristic");
    case BrowseOutcome::DepthLimit:
        return notBrowsed("depthLimit");
    case BrowseOutcome::Template: {
        QJsonObject templated = notBrowsed("template");
        if (!node.templateNodeId.isEmpty())
            templated.insert(QStringLiteral("templateNodeId"), node.templateNodeId);
        return templated;
    }
    case BrowseOutcome::Pending:
        break;
    }
    return notBrowsed("undecided");
}

/*!
 * \internal
 * \brief Returns the \c browse member of \a node: its outcome plus
 * \c childrenTruncated when the node limit dropped children.
 * \param node The captured node.
 */
QJsonObject browseObject(const CloneNode &node)
{
    QJsonObject object = browseOutcomeObject(node);
    if (node.childrenTruncated)
        object.insert(QStringLiteral("childrenTruncated"), true);
    return object;
}

/*!
 * \internal
 * \brief Returns every requested attribute of \a node that was not answered Good.
 */
QJsonArray attributeOutcomes(const CloneNode &node)
{
    QJsonArray array;
    for (const AttributeOutcome &outcome : node.attributeOutcomes) {
        if (outcome.answered && !isBad(outcome.status) && (outcome.status & 0x40000000u) == 0)
            continue;
        QJsonObject entry{{QStringLiteral("attribute"),
                           CloneAttributes::attributeName(outcome.attribute)},
                          {QStringLiteral("answered"), outcome.answered}};
        if (outcome.answered || outcome.status != 0)
            insertStatus(entry, outcome.status);
        array.append(entry);
    }
    return array;
}

/*!
 * \internal
 * \brief Returns the \c valueProbe member of the structure probe \a node.
 *
 * Facts only: status, variant type, and for an ExtensionObject its encoding
 * type id and body size; never the body itself.
 */
QJsonObject valueProbeObject(const CloneNode &node)
{
    QJsonObject probe{{QStringLiteral("nodeId"), node.nodeId},
                      {QStringLiteral("answered"), node.valueRead}};
    if (!node.valueRead)
        return probe;
    insertStatus(probe, node.valueStatus);
    if (isBad(node.valueStatus))
        return probe;
    probe.insert(QStringLiteral("variantType"), SnapshotValueCodec::variantTypeName(node.value));
    QVariant first = node.value;
    if (first.typeId() == QMetaType::QVariantList && !first.toList().isEmpty())
        first = first.toList().first();
    if (first.canConvert<QOpcUaExtensionObject>()) {
        const auto object = first.value<QOpcUaExtensionObject>();
        probe.insert(QStringLiteral("encodingTypeId"), object.encodingTypeId());
        probe.insert(QStringLiteral("bodyBytes"), double(object.encodedBody().size()));
    }
    return probe;
}

/*!
 * \internal
 * \brief Returns the JSON object of \a node at \a browsePath.
 * \param node Captured node.
 * \param browsePath Browse path of the node.
 * \param includeValues Whether the \c value member is written for variables.
 */
QJsonObject nodeObject(const CloneNode &node, const QString &browsePath, bool includeValues)
{
    QJsonObject object{
        {QStringLiteral("nodeId"), node.nodeId},
        {QStringLiteral("nodeClass"), nodeClassName(node.nodeClass)},
        {QStringLiteral("browseName"),
         QJsonObject{{QStringLiteral("namespaceIndex"), int(node.browseNameNamespace)},
                     {QStringLiteral("name"), node.browseName}}},
        {QStringLiteral("displayName"), node.displayName},
        {QStringLiteral("browsePath"), browsePath},
    };
    if (!node.parentNodeId.isEmpty())
        object.insert(QStringLiteral("parentNodeId"), node.parentNodeId);
    if (!node.additionalParentIds.isEmpty())
        object.insert(QStringLiteral("additionalParentIds"),
                      QJsonArray::fromStringList(node.additionalParentIds));
    if (!node.referenceTypeId.isEmpty())
        object.insert(QStringLiteral("referenceTypeId"), node.referenceTypeId);
    if (!node.typeDefinitionId.isEmpty())
        object.insert(QStringLiteral("typeDefinition"), node.typeDefinitionId);

    if (node.synthesized) {
        object.insert(QStringLiteral("capture"),
                      QJsonObject{{QStringLiteral("method"), QStringLiteral("template")},
                                  {QStringLiteral("templateNodeId"), node.templateNodeId}});
    }
    const QJsonObject browse = browseObject(node);
    if (!browse.isEmpty())
        object.insert(QStringLiteral("browse"), browse);
    if (node.browseIndex >= 0)
        object.insert(QStringLiteral("browseIndex"), node.browseIndex);
    const QJsonArray attributes = attributeOutcomes(node);
    if (!attributes.isEmpty())
        object.insert(QStringLiteral("attributes"), attributes);

    if (node.isVariable) {
        QJsonObject variable{
            {QStringLiteral("dataType"),
             QJsonObject{{QStringLiteral("nodeId"), node.dataTypeId},
                         {QStringLiteral("name"), node.resolvedDataType.typeName}}},
        };
        // A ValueRank without a Good answer is unknown, not Scalar.
        if (CloneAttributes::answeredGood(node, QOpcUa::NodeAttribute::ValueRank))
            variable.insert(QStringLiteral("valueRank"), node.valueRank);
        if (!node.arrayDimensions.isEmpty()) {
            QJsonArray dimensions;
            for (const quint32 dimension : node.arrayDimensions)
                dimensions.append(double(dimension));
            variable.insert(QStringLiteral("arrayDimensions"), dimensions);
        }
        if (node.accessLevel >= 0)
            variable.insert(QStringLiteral("accessLevel"), accessLevelNames(node.accessLevel));
        if (node.userAccessLevel >= 0)
            variable.insert(QStringLiteral("userAccessLevel"),
                            accessLevelNames(node.userAccessLevel));
        if (includeValues)
            variable.insert(QStringLiteral("value"), valueObject(node));
        object.insert(QStringLiteral("variable"), variable);
    }

    if (!node.attributeErrors.isEmpty())
        object.insert(QStringLiteral("attributeErrors"),
                      QJsonArray::fromStringList(node.attributeErrors));
    if (!node.browseError.isEmpty())
        object.insert(QStringLiteral("browseError"), node.browseError);
    return object;
}

/*!
 * \internal
 * \brief Returns the browse path of every node in \a nodes, in the same order.
 *
 * A node's path is its parent's path plus "/" and its browse name; a node
 * without a captured parent starts at \a rootBrowsePath. Parents precede their
 * children in \a nodes, so one pass suffices.
 */
QStringList browsePaths(const QList<CloneNode> &nodes, const QString &rootBrowsePath)
{
    QHash<QString, qsizetype> index;
    index.reserve(nodes.size());
    QStringList paths;
    paths.reserve(nodes.size());
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        const CloneNode &node = nodes.at(i);
        const auto parent = index.constFind(node.parentNodeId);
        const QString &base = (node.parentNodeId.isEmpty() || parent == index.constEnd())
                                  ? rootBrowsePath
                                  : paths.at(parent.value());
        paths.append(base + QLatin1Char('/') + node.browseName);
        index.insert(node.nodeId, i);
    }
    return paths;
}

/*!
 * \internal
 * \brief Returns the \c typeDictionaries array of \a completion.
 * \param completion Outcome of the traversal.
 */
QJsonArray typeDictionariesArray(const CloneCompletion &completion)
{
    QList<CloneNode> nodes;
    for (const TypeDictionaryNode &entry : completion.typeDictionaries)
        nodes.append(entry.node);
    const QStringList paths = browsePaths(nodes, QStringLiteral("/Types/DataTypes/OPC Binary"));
    QJsonArray array;
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        // The values describe types, so a snapshot without values has them too.
        QJsonObject object = nodeObject(nodes.at(i), paths.at(i), true);
        const QStringList &encodings = completion.typeDictionaries.at(i).descriptionOf;
        if (!encodings.isEmpty())
            object.insert(QStringLiteral("descriptionOf"), QJsonArray::fromStringList(encodings));
        array.append(object);
    }
    return array;
}

/*!
 * \internal
 * \brief Returns the \c dataTypes array and counts the unresolved types into \a unresolved.
 */
QJsonArray dataTypesArray(const QList<CloneNode> &nodes, int &unresolved)
{
    QHash<QString, ResolvedDataType> types;
    QHash<QString, QJsonObject> probes;
    for (const CloneNode &node : nodes) {
        if (node.isVariable && !node.dataTypeId.isEmpty() && !types.contains(node.dataTypeId))
            types.insert(node.dataTypeId, node.resolvedDataType);
        if (node.structureProbe && !node.dataTypeId.isEmpty())
            probes.insert(node.dataTypeId, valueProbeObject(node));
    }
    QStringList ids = types.keys();
    std::sort(ids.begin(), ids.end());

    unresolved = 0;
    QJsonArray array;
    for (const QString &id : std::as_const(ids)) {
        const ResolvedDataType &type = types.value(id);
        QJsonObject object{
            {QStringLiteral("nodeId"), id},
            {QStringLiteral("name"), type.typeName},
            {QStringLiteral("builtInBase"), type.builtInBase},
            {QStringLiteral("superTypes"), QJsonArray::fromStringList(type.superTypeIds)},
            {QStringLiteral("resolution"), resolutionName(type.resolution)},
        };
        if (!type.reason.isEmpty())
            object.insert(QStringLiteral("reason"), type.reason);
        if (probes.contains(id))
            object.insert(QStringLiteral("valueProbe"), probes.value(id));
        if (isUnresolved(type))
            ++unresolved;
        array.append(object);
    }
    return array;
}

/*!
 * \internal
 * \brief Returns the \c completion object of \a completion with \a unresolvedTypes.
 */
QJsonObject completionObject(const CloneCompletion &completion, int unresolvedTypes,
                             const CompletenessReport &report)
{
    QJsonObject byStatus;
    for (auto it = report.findings.cbegin(); it != report.findings.cend(); ++it)
        byStatus.insert(it.key(), it.value());

    return {
        {QStringLiteral("state"), stateName(completion.state)},
        {QStringLiteral("complete"), report.complete},
        {QStringLiteral("reasons"), QJsonArray::fromStringList(report.reasons)},
        {QStringLiteral("serverFindings"),
         QJsonObject{{QStringLiteral("nodes"), report.findingNodes},
                     {QStringLiteral("byStatus"), byStatus}}},
        {QStringLiteral("undecidedBrowses"), completion.undecidedBrowses},
        {QStringLiteral("typeLookupTimeouts"), completion.typeLookupTimeouts},
        {QStringLiteral("structureProbes"), completion.structureProbes},
        {QStringLiteral("leafVariablesNotBrowsed"), completion.leafVariablesNotBrowsed},
        {QStringLiteral("limitedArrays"), completion.limitedArrays},
        {QStringLiteral("arrayElementsSkipped"), completion.arrayElementsSkipped},
        {QStringLiteral("expandedArrays"), completion.expandedArrays},
        {QStringLiteral("synthesizedNodes"), completion.synthesizedNodes},
        {QStringLiteral("templateMisses"), completion.templateMisses},
        {QStringLiteral("templateMetadataNodes"), completion.templateMetadataNodes},
        {QStringLiteral("browseRequests"), completion.browseRequests},
        {QStringLiteral("browseServiceRequests"), completion.browseServiceRequests},
        {QStringLiteral("readRequests"), completion.readRequests},
        {QStringLiteral("nodeCount"), completion.nodeCount},
        {QStringLiteral("pendingRequests"), completion.pendingRequests},
        {QStringLiteral("failedReads"), completion.failedReads},
        {QStringLiteral("failedBrowses"), completion.failedBrowses},
        {QStringLiteral("depthLimitedNodes"), completion.depthLimitedNodes},
        {QStringLiteral("unresolvedTypes"), unresolvedTypes},
        {QStringLiteral("elapsedMs"), double(completion.elapsedMs)},
    };
}

/*!
 * \internal
 * \brief Returns the \c server object of \a server; empty fields are left out.
 */
QJsonObject serverObject(const ServerIdentity &server)
{
    QJsonObject object;
    const auto add = [&object](const char *key, const QString &value) {
        if (!value.isEmpty())
            object.insert(QLatin1String(key), value);
    };
    add("endpointUrl", server.endpointUrl);
    add("securityMode", server.securityMode);
    add("securityPolicy", server.securityPolicy);
    add("applicationUri", server.applicationUri);
    add("productUri", server.productUri);
    add("productName", server.productName);
    add("manufacturerName", server.manufacturerName);
    add("softwareVersion", server.softwareVersion);
    add("buildNumber", server.buildNumber);
    if (server.buildDate.isValid())
        object.insert(QStringLiteral("buildDate"), isoUtc(server.buildDate));
    add("authentication", server.authentication);
    add("userName", server.userName);
    const auto addLimits = [&object](const char *key, const QMap<QString, quint32> &limits) {
        if (limits.isEmpty())
            return;
        QJsonObject values;
        for (auto it = limits.cbegin(); it != limits.cend(); ++it)
            values.insert(it.key(), double(it.value()));
        object.insert(QLatin1String(key), values);
    };
    addLimits("operationLimits", server.operationLimits);
    addLimits("serverCapabilities", server.serverCapabilities);
    return object;
}

} // namespace

namespace {

/*!
 * \internal
 * \brief Returns the name of the traversal \a profile written in \c limits.
 */
QString profileName(TraversalProfile profile)
{
    return profile == TraversalProfile::Strict ? QStringLiteral("Strict")
                                               : QStringLiteral("Clone");
}

/*!
 * \internal
 * \brief Returns the known limitations of the capture, written into every snapshot.
 * \param browseProvider The Browse provider that ran (CloneCompletion::browseProvider).
 *
 * The Qt OPC UA open62541 backend reports the result of a single node's
 * Browse that carries no references with the service status, so a node whose
 * Browse the server refused is indistinguishable from a node without children.
 * The limitation applies when \a browseProvider ("qt", "open62541",
 * "open62541+qt") includes Qt OPC UA or is unknown.
 */
QJsonArray knownLimitations(const QString &browseProvider)
{
    // Unknown (empty) counts as Qt: the limitation is stated unless it is
    // known that only the direct session browsed.
    if (!browseProvider.isEmpty() && !browseProvider.contains(QLatin1String("qt")))
        return {};
    return {QStringLiteral(
        "Qt OPC UA reports a failed Browse of a single node as Good without references; "
        "such a node appears browsed without children.")};
}

/*!
 * \internal
 * \brief Returns the \c completion object for \a completion, plus
 * \c nodesBrowsedBeforeSwitch when the Browse provider was switched.
 * \param completion Outcome of the traversal.
 * \param unresolvedTypes Number of DataTypes that could not be resolved.
 * \param report Result of assessCompleteness() for the traversal.
 */
QJsonObject completionWithSwitch(const CloneCompletion &completion, int unresolvedTypes,
                                 const CompletenessReport &report)
{
    QJsonObject object = completionObject(completion, unresolvedTypes, report);
    if (completion.typeCatalogMissing > 0)
        object.insert(QStringLiteral("typeCatalogMissing"), completion.typeCatalogMissing);
    if (completion.typeDictionaryErrors > 0)
        object.insert(QStringLiteral("typeDictionaryErrors"), completion.typeDictionaryErrors);
    if (completion.browseProvider.contains(QLatin1Char('+')))
        object.insert(QStringLiteral("nodesBrowsedBeforeSwitch"),
                      completion.nodesBrowsedBeforeSwitch);
    return object;
}

} // namespace

/*!
 * \brief Returns the format identifier stored in every snapshot.
 */
QString AddressSpaceSnapshot::formatName()
{
    return QStringLiteral("opcuamanager.addressspace-snapshot");
}

/*!
 * \brief Returns the snapshot document for \a input.
 *
 * The nodes are sorted by browse path and then by node id, so the order does
 * not depend on the order in which the server answered.
 */
QJsonObject AddressSpaceSnapshot::toJson(const SnapshotInput &input)
{
    const QStringList paths = browsePaths(input.nodes, input.scope.rootBrowsePath);
    QList<qsizetype> order(input.nodes.size());
    std::iota(order.begin(), order.end(), qsizetype(0));
    std::stable_sort(order.begin(), order.end(), [&](qsizetype a, qsizetype b) {
        const int byPath = QString::compare(paths.at(a), paths.at(b));
        return byPath != 0 ? byPath < 0 : input.nodes.at(a).nodeId < input.nodes.at(b).nodeId;
    });

    QJsonArray nodes;
    QJsonArray diagnostics;
    for (const qsizetype i : std::as_const(order)) {
        const CloneNode &node = input.nodes.at(i);
        nodes.append(nodeObject(node, paths.at(i), input.scope.includeValues));
        if (!node.attributeErrors.isEmpty() || !node.browseError.isEmpty()) {
            QStringList errors = node.attributeErrors;
            if (!node.browseError.isEmpty())
                errors.append(QStringLiteral("Browse: %1").arg(node.browseError));
            diagnostics.append(QJsonObject{{QStringLiteral("nodeId"), node.nodeId},
                                           {QStringLiteral("browsePath"), paths.at(i)},
                                           {QStringLiteral("errors"),
                                            QJsonArray::fromStringList(errors)}});
        }
    }

    QJsonArray namespaces;
    for (qsizetype i = 0; i < input.namespaceUris.size(); ++i) {
        namespaces.append(QJsonObject{{QStringLiteral("index"), int(i)},
                                      {QStringLiteral("uri"), input.namespaceUris.at(i)}});
    }

    int unresolvedTypes = 0;
    const QJsonArray dataTypes = dataTypesArray(input.nodes, unresolvedTypes);
    const CloneOptions &limits = input.completion.options;
    const CompletenessReport report = assessCompleteness(input.completion, input.nodes);
    QJsonObject limitsObject{
        {QStringLiteral("maxNodes"), limits.maxNodes},
        {QStringLiteral("maxDepth"), limits.maxDepth},
        {QStringLiteral("overallTimeoutMs"), limits.overallTimeoutMs},
        {QStringLiteral("idleTimeoutMs"), limits.idleTimeoutMs},
        {QStringLiteral("typeLookupTimeoutMs"), limits.typeLookupTimeoutMs},
        {QStringLiteral("profile"), profileName(limits.profile)},
        {QStringLiteral("maxArrayElements"), limits.maxArrayElements},
        {QStringLiteral("browseScalarLeaves"), limits.browseScalarLeaves},
        {QStringLiteral("expandArraysByTemplate"), limits.expandArraysByTemplate},
        {QStringLiteral("leafProbeCount"), limits.leafProbeCount},
        {QStringLiteral("probeStructureValues"), limits.probeStructureValues},
        {QStringLiteral("maxConcurrentBrowses"), limits.maxConcurrentBrowses},
        {QStringLiteral("maxConcurrentReads"), limits.maxConcurrentReads},
        {QStringLiteral("browsePauseReadBacklog"), limits.browsePauseReadBacklog},
        {QStringLiteral("browsePauseReadAgeMs"), limits.browsePauseReadAgeMs},
        {QStringLiteral("browseProvider"), input.completion.browseProvider}};
    if (!input.completion.browseProviderReason.isEmpty())
        limitsObject.insert(QStringLiteral("browseProviderReason"),
                            input.completion.browseProviderReason);
    QJsonObject scope{{QStringLiteral("kind"), input.scope.kind},
                      {QStringLiteral("rootNodeId"), input.scope.rootNodeId},
                      {QStringLiteral("rootBrowsePath"), input.scope.rootBrowsePath},
                      {QStringLiteral("includeValues"), input.scope.includeValues}};
    if (!input.scope.strategy.isEmpty())
        scope.insert(QStringLiteral("strategy"), input.scope.strategy);

    QJsonObject document{
        {QStringLiteral("format"), formatName()},
        {QStringLiteral("formatVersion"), kFormatVersion},
        {QStringLiteral("created"), isoUtc(input.created)},
        {QStringLiteral("generator"),
         QJsonObject{{QStringLiteral("application"), input.application},
                     {QStringLiteral("version"), input.applicationVersion}}},
        {QStringLiteral("server"), serverObject(input.completion.server)},
        {QStringLiteral("namespaces"), namespaces},
        {QStringLiteral("scope"), scope},
        {QStringLiteral("limits"), limitsObject},
        {QStringLiteral("completion"),
         completionWithSwitch(input.completion, unresolvedTypes, report)},
        {QStringLiteral("knownLimitations"), knownLimitations(input.completion.browseProvider)},
        {QStringLiteral("dataTypes"), dataTypes},
        {QStringLiteral("nodes"), nodes},
        {QStringLiteral("diagnostics"), diagnostics},
    };
    if (!input.completion.typeCatalog.isEmpty()) {
        QJsonArray catalog;
        for (const TypeCatalogEntry &entry : input.completion.typeCatalog) {
            QJsonObject object{{QStringLiteral("nodeId"), entry.nodeId},
                               {QStringLiteral("nodeClass"), nodeClassName(entry.nodeClass)},
                               {QStringLiteral("browseName"),
                                QJsonObject{{QStringLiteral("namespaceIndex"),
                                             int(entry.browseNameNamespace)},
                                            {QStringLiteral("name"), entry.browseName}}},
                               {QStringLiteral("displayName"), entry.displayName},
                               {QStringLiteral("isAbstract"), entry.isAbstract}};
            if (!entry.superTypeId.isEmpty())
                object.insert(QStringLiteral("superTypeId"), entry.superTypeId);
            if (!entry.inverseName.isEmpty())
                object.insert(QStringLiteral("inverseName"), entry.inverseName);
            if (entry.symmetric)
                object.insert(QStringLiteral("symmetric"), true);
            if (!entry.binaryEncodingId.isEmpty())
                object.insert(QStringLiteral("binaryEncodingId"), entry.binaryEncodingId);
            if (!entry.definition.isEmpty())
                object.insert(QStringLiteral("definition"), entry.definition);
            if (entry.definitionStatus != 0) {
                object.insert(QStringLiteral("definitionStatus"),
                              QOpcUa::statusToString(QOpcUa::UaStatusCode(entry.definitionStatus)));
            }
            catalog.append(object);
        }
        document.insert(QStringLiteral("typeCatalog"), catalog);
    }
    if (input.completion.typeDictionariesCaptured)
        document.insert(QStringLiteral("typeDictionaries"), typeDictionariesArray(input.completion));
    if (!input.completion.ancestors.isEmpty()) {
        QJsonArray ancestors;
        for (const AncestorNode &ancestor : input.completion.ancestors) {
            QJsonObject object{{QStringLiteral("nodeId"), ancestor.nodeId}};
            if (!ancestor.browseName.isEmpty()) {
                object.insert(QStringLiteral("browseName"),
                              QJsonObject{{QStringLiteral("namespaceIndex"),
                                           int(ancestor.browseNameNamespace)},
                                          {QStringLiteral("name"), ancestor.browseName}});
            }
            if (!ancestor.displayName.isEmpty())
                object.insert(QStringLiteral("displayName"), ancestor.displayName);
            if (ancestor.nodeClass != 0)
                object.insert(QStringLiteral("nodeClass"), nodeClassName(ancestor.nodeClass));
            if (!ancestor.referenceTypeId.isEmpty())
                object.insert(QStringLiteral("referenceTypeId"), ancestor.referenceTypeId);
            if (!ancestor.typeDefinitionId.isEmpty())
                object.insert(QStringLiteral("typeDefinition"), ancestor.typeDefinitionId);
            ancestors.append(object);
        }
        document.insert(QStringLiteral("ancestors"), ancestors);
    }
    return document;
}

/*!
 * \brief Writes the snapshot of \a input to \a filePath atomically, as indented JSON.
 *
 * QSaveFile replaces an existing file only after the whole document was
 * written, so a failed write never leaves a truncated snapshot behind.
 */
AddressSpaceSnapshot::WriteResult AddressSpaceSnapshot::write(const QString &filePath,
                                                              const SnapshotInput &input)
{
    WriteResult result;
    const QByteArray data = QJsonDocument(toJson(input)).toJson(QJsonDocument::Indented);

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        result.errorString = file.errorString();
        return result;
    }
    if (file.write(data) != data.size()) {
        result.errorString = file.errorString();
        file.cancelWriting();
        return result;
    }
    if (!file.commit()) {
        result.errorString = file.errorString();
        return result;
    }
    result.ok = true;
    result.bytes = data.size();
    return result;
}

/*!
    \fn QJsonObject AddressSpaceSnapshot::completionJson(const SnapshotInput &input)
    \brief Returns the \c completion member that toJson() writes for \a input.
    \param input Captured nodes and traversal outcome.

    Callers that report the outcome of a written snapshot, such as the
    command-line client, state the same state, reasons and counters as the
    file this way without building the whole document again.
*/
QJsonObject AddressSpaceSnapshot::completionJson(const SnapshotInput &input)
{
    int unresolvedTypes = 0;
    dataTypesArray(input.nodes, unresolvedTypes);
    return completionWithSwitch(input.completion, unresolvedTypes,
                                assessCompleteness(input.completion, input.nodes));
}

/*!
    \fn AddressSpaceSnapshot::ReadResult AddressSpaceSnapshot::read(const QString &filePath)
    \brief Reads the snapshot file \a filePath.
    \param filePath Path of a \c{*.uasnapshot.json} file.

    The whole document is parsed at once. The file is rejected with a reason
    in ReadResult::errorString when it cannot be opened, is not valid JSON,
    carries another \c format than formatName(), was written by a newer
    \c formatVersion than kFormatVersion, or lists a namespace whose \c index
    differs from its position (the NamespaceArray order is what the node ids
    refer to). Nodes are returned as written; the reader does not interpret
    their members.
*/
AddressSpaceSnapshot::ReadResult AddressSpaceSnapshot::read(const QString &filePath)
{
    ReadResult result;
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        result.errorString = file.errorString();
        return result;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        result.errorString = QStringLiteral("not a JSON object: %1 at offset %2")
                                 .arg(parseError.errorString())
                                 .arg(parseError.offset);
        return result;
    }

    QJsonObject root = document.object();
    const QString format = root.value(QStringLiteral("format")).toString();
    if (format != formatName()) {
        result.errorString = QStringLiteral("unknown format '%1', expected '%2'")
                                 .arg(format, formatName());
        return result;
    }
    const int version = root.value(QStringLiteral("formatVersion")).toInt();
    if (version < 1 || version > kFormatVersion) {
        result.errorString = QStringLiteral("unsupported formatVersion %1, this version reads up to %2")
                                 .arg(version)
                                 .arg(kFormatVersion);
        return result;
    }

    LoadedSnapshot &snapshot = result.snapshot;
    const QJsonArray namespaces = root.value(QStringLiteral("namespaces")).toArray();
    for (qsizetype i = 0; i < namespaces.size(); ++i) {
        const QJsonObject entry = namespaces.at(i).toObject();
        if (entry.value(QStringLiteral("index")).toInt(-1) != i) {
            result.errorString = QStringLiteral("namespace entry %1 has index %2")
                                     .arg(i)
                                     .arg(entry.value(QStringLiteral("index")).toInt(-1));
            result.snapshot = LoadedSnapshot();
            return result;
        }
        snapshot.namespaceUris.append(entry.value(QStringLiteral("uri")).toString());
    }

    const QJsonArray nodes = root.take(QStringLiteral("nodes")).toArray();
    snapshot.nodes.reserve(nodes.size());
    for (const QJsonValue &node : nodes)
        snapshot.nodes.append(node.toObject());
    root.remove(QStringLiteral("diagnostics"));
    snapshot.header = root;
    result.ok = true;
    return result;
}
