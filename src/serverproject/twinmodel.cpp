#include "twinmodel.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <limits>

/*!
    \namespace Twin
    \inmodule OpcUaManager
    \brief The address space of a static twin, read from a snapshot file.

    A static twin serves the nodes of a snapshot as the source server did. The
    twin model is the snapshot as the twin needs it: nodes with their parents,
    browse order, reference types, type definitions, DataTypes, access levels
    and decoded values, plus the ancestors of the root, the type catalog and the
    server's limits. It depends on Qt Core only, so the headless runtime, the
    CLI and Server Studio share it.
*/

namespace Twin {

namespace {

/*!
 * \internal
 * \brief Format identifier of snapshot files.
 */
const QString kFormat = QStringLiteral("opcuamanager.addressspace-snapshot");

/*!
 * \internal
 * \brief Newest snapshot format version the twin reads.
 */
constexpr int kMaxFormatVersion = 2;

/*!
 * \internal
 * \brief Returns the OPC UA value of the NodeClass named \a name, e.g. 2 for "Variable".
 * \param name NodeClass name as written in snapshots, or its number.
 */
int nodeClassValue(const QString &name)
{
    static const QHash<QString, int> classes = {
        {QStringLiteral("Object"), 1},       {QStringLiteral("Variable"), 2},
        {QStringLiteral("Method"), 4},       {QStringLiteral("ObjectType"), 8},
        {QStringLiteral("VariableType"), 16}, {QStringLiteral("ReferenceType"), 32},
        {QStringLiteral("DataType"), 64},    {QStringLiteral("View"), 128},
    };
    return classes.value(name, name.toInt());
}

/*!
 * \internal
 * \brief Returns the AccessLevel bit mask of the bit \a names.
 * \param names Names as written in snapshots, e.g. ["CurrentRead", "CurrentWrite"].
 */
quint8 accessLevelMask(const QJsonArray &names)
{
    static const QHash<QString, quint8> bits = {
        {QStringLiteral("CurrentRead"), 0x01},   {QStringLiteral("CurrentWrite"), 0x02},
        {QStringLiteral("HistoryRead"), 0x04},   {QStringLiteral("HistoryWrite"), 0x08},
        {QStringLiteral("SemanticChange"), 0x10}, {QStringLiteral("StatusWrite"), 0x20},
        {QStringLiteral("TimestampWrite"), 0x40},
    };
    quint8 mask = 0;
    for (const QJsonValue &name : names)
        mask |= bits.value(name.toString(), 0);
    return mask;
}

/*!
 * \internal
 * \brief Returns the limits object \a object as a name -> value map.
 * \param object An \c operationLimits or \c serverCapabilities object.
 */
QMap<QString, quint32> limitsOf(const QJsonObject &object)
{
    QMap<QString, quint32> limits;
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        limits.insert(it.key(), quint32(it.value().toDouble()));
    return limits;
}

/*!
 * \internal
 * \brief Returns the floating value of \a data, which may be "NaN" or "[-]Infinity".
 * \param data A JSON number or one of the three strings.
 */
double floatingOf(const QJsonValue &data)
{
    if (data.isString()) {
        const QString text = data.toString();
        if (text == QLatin1String("NaN"))
            return std::numeric_limits<double>::quiet_NaN();
        if (text == QLatin1String("Infinity"))
            return std::numeric_limits<double>::infinity();
        if (text == QLatin1String("-Infinity"))
            return -std::numeric_limits<double>::infinity();
        return text.toDouble();
    }
    return data.toDouble();
}

/*!
 * \internal
 * \brief Returns one scalar of \a variantType from its JSON form \a data.
 * \param data JSON form written by SnapshotValueCodec.
 * \param variantType Built-in type name, e.g. "Int16".
 */
QVariant scalarFromJson(const QJsonValue &data, const QString &variantType)
{
    if (variantType == QLatin1String("Boolean"))
        return data.toBool();
    if (variantType == QLatin1String("SByte") || variantType == QLatin1String("Int16")
        || variantType == QLatin1String("Int32") || variantType == QLatin1String("Int64")) {
        return data.isString() ? data.toString().toLongLong() : qint64(data.toDouble());
    }
    if (variantType == QLatin1String("Byte") || variantType == QLatin1String("UInt16")
        || variantType == QLatin1String("UInt32") || variantType == QLatin1String("UInt64")) {
        return data.isString() ? data.toString().toULongLong() : quint64(data.toDouble());
    }
    if (variantType == QLatin1String("Float") || variantType == QLatin1String("Double"))
        return floatingOf(data);
    if (variantType == QLatin1String("ByteString"))
        return QByteArray::fromBase64(data.toString().toLatin1());
    if (variantType == QLatin1String("ExtensionObject")) {
        const QJsonObject object = data.toObject();
        return QVariantMap{
            {QStringLiteral("encodingTypeId"), object.value(QStringLiteral("encodingTypeId")).toString()},
            {QStringLiteral("body"),
             QByteArray::fromBase64(object.value(QStringLiteral("body")).toString().toLatin1())}};
    }
    if (variantType == QLatin1String("String") && data.isString()) {
        // The snapshot writes null and empty strings alike; the twin serves "" (not null).
        const QString text = data.toString();
        return text.isNull() ? QVariant(QStringLiteral("")) : QVariant(text);
    }
    if (data.isObject())
        return data.toObject().toVariantMap();
    // String, DateTime (ISO text), Guid, NodeId, StatusCode name and others stay text.
    return data.toVariant();
}

/*!
 * \internal
 * \brief Returns the TwinNode of the snapshot node object \a object.
 * \param object One entry of the snapshot's \c nodes.
 * \param dataTypes DataTypes of the snapshot, for the built-in base.
 */
TwinNode nodeOf(const QJsonObject &object, const QHash<QString, DataTypeInfo> &dataTypes)
{
    TwinNode node;
    node.nodeId = object.value(QStringLiteral("nodeId")).toString();
    node.parentNodeId = object.value(QStringLiteral("parentNodeId")).toString();
    for (const QJsonValue &parent : object.value(QStringLiteral("additionalParentIds")).toArray())
        node.additionalParentIds.append(parent.toString());
    const QJsonObject browseName = object.value(QStringLiteral("browseName")).toObject();
    node.browseName = browseName.value(QStringLiteral("name")).toString();
    node.browseNameNamespace = quint16(browseName.value(QStringLiteral("namespaceIndex")).toInt());
    node.displayName = object.value(QStringLiteral("displayName")).toString();
    node.nodeClass = nodeClassValue(object.value(QStringLiteral("nodeClass")).toString());
    node.referenceTypeId = object.value(QStringLiteral("referenceTypeId")).toString();
    node.typeDefinitionId = object.value(QStringLiteral("typeDefinition")).toString();
    node.browseIndex = object.value(QStringLiteral("browseIndex")).toInt(-1);
    const QJsonObject browse = object.value(QStringLiteral("browse")).toObject();
    node.childrenTruncated = browse.value(QStringLiteral("childrenTruncated")).toBool();
    // A browse object with a state means the node was not (fully) browsed.
    node.browseComplete = !node.childrenTruncated && !browse.contains(QStringLiteral("state"));

    const QJsonObject variable = object.value(QStringLiteral("variable")).toObject();
    if (variable.isEmpty())
        return node;
    node.dataTypeId = variable.value(QStringLiteral("dataType")).toObject()
                          .value(QStringLiteral("nodeId")).toString();
    node.builtInBase = dataTypes.value(node.dataTypeId).builtInBase;
    node.valueRank = variable.value(QStringLiteral("valueRank")).toInt(-1);
    for (const QJsonValue &length : variable.value(QStringLiteral("arrayDimensions")).toArray())
        node.arrayDimensions.append(quint32(length.toDouble()));
    if (variable.contains(QStringLiteral("accessLevel")))
        node.accessLevel = accessLevelMask(variable.value(QStringLiteral("accessLevel")).toArray());
    if (variable.contains(QStringLiteral("userAccessLevel"))) {
        node.userAccessLevel =
            accessLevelMask(variable.value(QStringLiteral("userAccessLevel")).toArray());
    }
    const QJsonObject value = variable.value(QStringLiteral("value")).toObject();
    const QString status = value.value(QStringLiteral("status")).toString();
    if (value.contains(QStringLiteral("data")) && !status.startsWith(QLatin1String("Bad"))) {
        node.hasValue = true;
        node.variantType = value.value(QStringLiteral("variantType")).toString();
        node.value = valueFromJson(value.value(QStringLiteral("data")), node.variantType);
    }
    return node;
}

} // namespace

/*!
 * \brief Returns whether the DataType's supertype chain reaches Enumeration (ns=0;i=29).
 */
bool DataTypeInfo::isEnumeration() const
{
    return superTypes.contains(QStringLiteral("ns=0;i=29"))
           || superTypes.contains(QStringLiteral("i=29"));
}

/*!
 * \brief Returns the index of \a nodeId in nodes, or -1.
 * \param nodeId NodeId of a captured node.
 */
qsizetype TwinModel::indexOf(const QString &nodeId) const
{
    return index.value(nodeId, -1);
}

/*!
 * \brief Returns the number of type dictionaries (DataTypeDictionaryType, ns=0;i=72).
 */
int TwinModel::dictionaryCount() const
{
    return int(std::count_if(dictionaryNodes.cbegin(), dictionaryNodes.cend(),
                             [](const TwinNode &node) {
                                 return node.typeDefinitionId == QLatin1String("ns=0;i=72");
                             }));
}

/*!
 * \brief Returns the number of type descriptions (DataTypeDescriptionType, ns=0;i=69).
 */
int TwinModel::descriptionCount() const
{
    return int(std::count_if(dictionaryNodes.cbegin(), dictionaryNodes.cend(),
                             [](const TwinNode &node) {
                                 return node.typeDefinitionId == QLatin1String("ns=0;i=69");
                             }));
}

/*!
 * \brief Returns the indices of the captured nodes whose parent is \a nodeId.
 * \param nodeId NodeId of the parent.
 */
QList<qsizetype> TwinModel::childrenOf(const QString &nodeId) const
{
    return children.value(nodeId);
}

/*!
 * \brief Returns the children of \a nodeId in the server's browse order.
 * \param nodeId NodeId of the parent.
 *
 * Children with a captured browse index come first, by that index. Children
 * without one (format 1 snapshots, template copies of the Fast profile) follow
 * in the order of nodes, which is the snapshot file's browse-path order; that
 * order is not the server's and hasBrowseOrder() tells the two cases apart.
 * The sort is stable, so equal indices keep the order of nodes as well.
 */
QList<qsizetype> TwinModel::orderedChildren(const QString &nodeId) const
{
    QList<qsizetype> ordered = childrenOf(nodeId);
    std::stable_sort(ordered.begin(), ordered.end(), [this](qsizetype a, qsizetype b) {
        const int left = nodes.at(a).browseIndex;
        const int right = nodes.at(b).browseIndex;
        if ((left < 0) != (right < 0))
            return left >= 0;
        return left < right;
    });
    return ordered;
}

/*!
 * \brief Returns whether every child of \a nodeId carries a browse index.
 * \param nodeId NodeId of the parent.
 *
 * True as well when the node has no children: there is no order to doubt.
 */
bool TwinModel::hasBrowseOrder(const QString &nodeId) const
{
    const QList<qsizetype> list = childrenOf(nodeId);
    return std::all_of(list.cbegin(), list.cend(),
                       [this](qsizetype child) { return nodes.at(child).browseIndex >= 0; });
}

/*!
 * \brief Reads the snapshot file \a snapshotPath into \a model.
 * \param snapshotPath Path of a \c{*.uasnapshot.json} file.
 * \param model Receives the twin model.
 * \param error Receives the reason of a failure.
 */
bool loadModel(const QString &snapshotPath, TwinModel *model, QString *error)
{
    QFile file(snapshotPath);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot open %1: %2").arg(snapshotPath, file.errorString());
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        *error = QStringLiteral("%1 is not valid JSON: %2").arg(snapshotPath, parseError.errorString());
        return false;
    }
    return parseModel(document.object(), model, error);
}

/*!
 * \brief Builds \a model from the snapshot \a document.
 * \param document A snapshot document as AddressSpaceSnapshot writes it.
 * \param model Receives the twin model.
 * \param error Receives the reason of a failure.
 *
 * Rejects other formats and format versions newer than 2. Older snapshots
 * without browse order, ancestors or type catalog are read with
 * TwinModel::hasTwinFacts false.
 */
bool parseModel(const QJsonObject &document, TwinModel *model, QString *error)
{
    if (document.value(QStringLiteral("format")).toString() != kFormat) {
        *error = QStringLiteral("not an address-space snapshot");
        return false;
    }
    const int version = document.value(QStringLiteral("formatVersion")).toInt();
    if (version < 1 || version > kMaxFormatVersion) {
        *error = QStringLiteral("unsupported snapshot format version %1").arg(version);
        return false;
    }

    *model = TwinModel();
    for (const QJsonValue &entry : document.value(QStringLiteral("namespaces")).toArray()) {
        const QJsonObject ns = entry.toObject();
        const int index = ns.value(QStringLiteral("index")).toInt(-1);
        if (index < 0)
            continue;
        while (model->namespaceUris.size() <= index)
            model->namespaceUris.append(QString());
        model->namespaceUris[index] = ns.value(QStringLiteral("uri")).toString();
    }

    const QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    model->rootNodeId = scope.value(QStringLiteral("rootNodeId")).toString();
    model->includeValues = scope.value(QStringLiteral("includeValues")).toBool();
    model->rootBrowsePath = scope.value(QStringLiteral("rootBrowsePath")).toString();
    model->created = QDateTime::fromString(document.value(QStringLiteral("created")).toString(),
                                           Qt::ISODateWithMs);
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    model->completion = completion;
    model->complete = completion.value(QStringLiteral("complete")).toBool();
    model->typeCatalogMissing = completion.value(QStringLiteral("typeCatalogMissing")).toInt();
    for (const QJsonValue &reason : completion.value(QStringLiteral("reasons")).toArray())
        model->reasons.append(reason.toString());
    model->server = document.value(QStringLiteral("server")).toObject();
    model->operationLimits = limitsOf(model->server.value(QStringLiteral("operationLimits")).toObject());
    model->serverCapabilities =
        limitsOf(model->server.value(QStringLiteral("serverCapabilities")).toObject());

    for (const QJsonValue &entry : document.value(QStringLiteral("dataTypes")).toArray()) {
        const QJsonObject type = entry.toObject();
        DataTypeInfo info;
        info.nodeId = type.value(QStringLiteral("nodeId")).toString();
        info.name = type.value(QStringLiteral("name")).toString();
        info.builtInBase = type.value(QStringLiteral("builtInBase")).toString();
        for (const QJsonValue &super : type.value(QStringLiteral("superTypes")).toArray())
            info.superTypes.append(super.toString());
        const QJsonObject probe = type.value(QStringLiteral("valueProbe")).toObject();
        info.probeNodeId = probe.value(QStringLiteral("nodeId")).toString();
        info.probeEncodingId = probe.value(QStringLiteral("encodingTypeId")).toString();
        model->dataTypes.insert(info.nodeId, info);
    }

    for (const QJsonValue &entry : document.value(QStringLiteral("typeCatalog")).toArray()) {
        const QJsonObject object = entry.toObject();
        TypeEntry type;
        type.nodeId = object.value(QStringLiteral("nodeId")).toString();
        type.nodeClass = nodeClassValue(object.value(QStringLiteral("nodeClass")).toString());
        const QJsonObject name = object.value(QStringLiteral("browseName")).toObject();
        type.browseName = name.value(QStringLiteral("name")).toString();
        type.browseNameNamespace = quint16(name.value(QStringLiteral("namespaceIndex")).toInt());
        type.displayName = object.value(QStringLiteral("displayName")).toString();
        type.superTypeId = object.value(QStringLiteral("superTypeId")).toString();
        type.isAbstract = object.value(QStringLiteral("isAbstract")).toBool();
        type.inverseName = object.value(QStringLiteral("inverseName")).toString();
        type.symmetric = object.value(QStringLiteral("symmetric")).toBool();
        type.binaryEncodingId = object.value(QStringLiteral("binaryEncodingId")).toString();
        type.hasDefinition = object.contains(QStringLiteral("definition"));
        type.definition = object.value(QStringLiteral("definition")).toObject();
        // An entry whose attributes were never read describes nothing.
        if (type.nodeClass == 0 || type.browseName.isEmpty())
            continue;
        model->catalog.append(type);
    }

    QString previous;
    for (const QJsonValue &entry : document.value(QStringLiteral("ancestors")).toArray()) {
        TwinNode ancestor = nodeOf(entry.toObject(), model->dataTypes);
        ancestor.parentNodeId = previous;
        previous = ancestor.nodeId;
        model->ancestors.append(ancestor);
    }

    bool browseOrder = false;
    for (const QJsonValue &entry : document.value(QStringLiteral("nodes")).toArray()) {
        TwinNode node = nodeOf(entry.toObject(), model->dataTypes);
        if (node.nodeId.isEmpty())
            continue;
        browseOrder = browseOrder || node.browseIndex >= 0;
        model->index.insert(node.nodeId, model->nodes.size());
        model->nodes.append(node);
    }
    model->hasTypeDictionaries = document.contains(QStringLiteral("typeDictionaries"));
    model->typeDictionaryErrors =
        completion.value(QStringLiteral("typeDictionaryErrors")).toInt();
    for (const QJsonValue &entry : document.value(QStringLiteral("typeDictionaries")).toArray()) {
        const QJsonObject object = entry.toObject();
        const TwinNode node = nodeOf(object, model->dataTypes);
        if (node.nodeId.isEmpty())
            continue;
        for (const QJsonValue &encoding : object.value(QStringLiteral("descriptionOf")).toArray())
            model->descriptions.append({encoding.toString(), node.nodeId});
        model->dictionaryNodes.append(node);
    }
    // Attribute errors live in the document's diagnostics list, keyed by NodeId.
    for (const QJsonValue &entry : document.value(QStringLiteral("diagnostics")).toArray()) {
        const QJsonObject diagnostic = entry.toObject();
        const qsizetype at =
            model->index.value(diagnostic.value(QStringLiteral("nodeId")).toString(), -1);
        if (at < 0)
            continue;
        for (const QJsonValue &error : diagnostic.value(QStringLiteral("errors")).toArray())
            model->nodes[at].attributeErrors.append(error.toString());
    }
    for (qsizetype i = 0; i < model->nodes.size(); ++i) {
        const QString &parent = model->nodes.at(i).parentNodeId;
        if (!parent.isEmpty())
            model->children[parent].append(i);
    }
    model->hasTwinFacts = browseOrder || !model->ancestors.isEmpty() || !model->catalog.isEmpty();
    return true;
}

/*!
 * \brief Returns the value of the snapshot JSON \a data received as \a variantType.
 * \param data JSON form written by SnapshotValueCodec (scalar, array or
 *        multi-dimensional object).
 * \param variantType Built-in type name of the received value, e.g. "Int16".
 */
QVariant valueFromJson(const QJsonValue &data, const QString &variantType)
{
    if (data.isArray()) {
        QVariantList list;
        for (const QJsonValue &element : data.toArray())
            list.append(scalarFromJson(element, variantType));
        return list;
    }
    if (data.isObject() && data.toObject().contains(QStringLiteral("dimensions"))
        && data.toObject().contains(QStringLiteral("elements"))) {
        const QJsonObject object = data.toObject();
        return QVariantMap{
            {QStringLiteral("dimensions"), object.value(QStringLiteral("dimensions")).toVariant()},
            {QStringLiteral("elements"),
             valueFromJson(object.value(QStringLiteral("elements")), variantType)}};
    }
    return scalarFromJson(data, variantType);
}

} // namespace Twin
