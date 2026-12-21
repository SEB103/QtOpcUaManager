#include "nodequeries.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Returns whether \a node hangs below its parent by HasProperty.
 * \param node A node of the model.
 */
bool isProperty(const Twin::TwinNode &node)
{
    return node.referenceTypeId == QLatin1String("ns=0;i=46")
           || node.referenceTypeId == QLatin1String("i=46");
}

/*!
 * \internal
 * \brief Returns the case-insensitive, anchored expression of the glob \a pattern.
 * \param pattern Glob where '*' matches any text and '?' one character; every
 *        other character, brackets included, is literal.
 */
QRegularExpression globExpression(const QString &pattern)
{
    QString expression;
    expression.reserve(pattern.size() * 2 + 4);
    for (const QChar c : pattern) {
        if (c == QLatin1Char('*'))
            expression += QStringLiteral(".*");
        else if (c == QLatin1Char('?'))
            expression += QLatin1Char('.');
        else
            expression += QRegularExpression::escape(QString(c));
    }
    return QRegularExpression(QRegularExpression::anchoredPattern(expression),
                              QRegularExpression::CaseInsensitiveOption
                                  | QRegularExpression::DotMatchesEverythingOption);
}

/*!
 * \internal
 * \brief Splits \a nodeId "ns=<n>;<identifier>" into its namespace and identifier.
 * \param nodeId NodeId in Qt's string format.
 * \param identifier Receives the identifier part, e.g. "s=Name".
 * \return The namespace index; 0 when \a nodeId names no namespace.
 */
int splitNodeId(const QString &nodeId, QString *identifier)
{
    if (nodeId.startsWith(QLatin1String("ns="))) {
        const qsizetype semicolon = nodeId.indexOf(QLatin1Char(';'));
        bool ok = false;
        const int ns = nodeId.mid(3, semicolon - 3).toInt(&ok);
        if (semicolon > 3 && ok) {
            *identifier = nodeId.mid(semicolon + 1);
            return ns;
        }
    }
    *identifier = nodeId;
    return 0;
}

/*!
 * \internal
 * \brief Returns the index of \a nodeId in \a model, trying the namespace 0 spellings.
 * \param model The model.
 * \param nodeId NodeId as given, e.g. "i=85" or "ns=0;i=85".
 */
qsizetype indexOfAnySpelling(const Twin::TwinModel &model, const QString &nodeId)
{
    const qsizetype direct = model.indexOf(nodeId);
    if (direct >= 0)
        return direct;
    QString identifier;
    if (splitNodeId(nodeId, &identifier) != 0)
        return -1;
    if (nodeId.startsWith(QLatin1String("ns=0;")))
        return model.indexOf(identifier);
    return model.indexOf(QStringLiteral("ns=0;") + nodeId);
}

/*!
 * \internal
 * \brief Returns the child of \a parentId whose BrowseName is \a name, or -1.
 * \param model The model.
 * \param parentId Parent NodeId.
 * \param name BrowseName text (case-sensitive).
 */
qsizetype childNamed(const Twin::TwinModel &model, const QString &parentId, const QString &name)
{
    for (const qsizetype child : model.orderedChildren(parentId)) {
        if (model.nodes.at(child).browseName == name)
            return child;
    }
    return -1;
}

/*!
 * \internal
 * \brief Follows the path \a segments from \a rootIndex.
 * \param model The model.
 * \param rootIndex Index of the node the path starts below.
 * \param segments BrowseName texts.
 * \param error Receives the missing segment and where it was looked for.
 * \return The index of the last segment's node, or -1.
 */
qsizetype followPath(const Twin::TwinModel &model, qsizetype rootIndex, const QStringList &segments,
                     QString *error)
{
    qsizetype current = rootIndex;
    for (const QString &segment : segments) {
        const qsizetype next = childNamed(model, model.nodes.at(current).nodeId, segment);
        if (next < 0) {
            *error = QStringLiteral("no node \"%1\" below %2 in the loaded model")
                         .arg(segment, pathOf(model, current));
            return -1;
        }
        current = next;
    }
    return current;
}

/*!
 * \internal
 * \brief Returns the path of the node at \a index relative to the node at \a rootIndex.
 * \param model The model.
 * \param index Node below \a rootIndex.
 * \param rootIndex Start of the path; the root's own name is not part of it.
 */
QString relativePath(const Twin::TwinModel &model, qsizetype index, qsizetype rootIndex)
{
    QStringList names;
    qsizetype current = index;
    while (current >= 0 && current != rootIndex) {
        const Twin::TwinNode &node = model.nodes.at(current);
        names.prepend(node.browseName);
        current = node.parentNodeId.isEmpty() ? -1 : model.indexOf(node.parentNodeId);
    }
    return names.join(QLatin1Char('/'));
}

/*!
 * \internal
 * \brief Returns whether the type definition \a typeId is the one \a wanted names.
 * \param model The model; a captured type node supplies its BrowseName.
 * \param typeId TypeDefinition NodeId of a node.
 * \param wanted A NodeId, a type name, or the dotted tail of a CODESYS type
 *        identifier ("FB_Axis", "App.FB_Axis"); names ignore case.
 */
bool typeDefinitionMatches(const Twin::TwinModel &model, const QString &typeId, const QString &wanted)
{
    if (typeId.isEmpty())
        return false;
    if (typeId == wanted)
        return true;
    const qsizetype typeIndex = model.indexOf(typeId);
    if (typeIndex >= 0 && model.nodes.at(typeIndex).browseName.compare(wanted, Qt::CaseInsensitive) == 0)
        return true;
    // CODESYS spells types as ns=<n>;s=|type|<device>.<application>.<name>.
    const qsizetype bar = typeId.lastIndexOf(QLatin1Char('|'));
    const QString identifier = bar >= 0 ? typeId.mid(bar + 1) : typeId.section(QLatin1String(";s="), 1);
    return !identifier.isEmpty()
           && (identifier.compare(wanted, Qt::CaseInsensitive) == 0
               || identifier.endsWith(QLatin1Char('.') + wanted, Qt::CaseInsensitive));
}

/*!
 * \internal
 * \brief Returns whether the node at \a index passes the non-name criteria of \a filter.
 * \param model The model.
 * \param index The node.
 * \param filter The criteria.
 */
bool passesFilter(const Twin::TwinModel &model, qsizetype index, const FindFilter &filter)
{
    const Twin::TwinNode &node = model.nodes.at(index);
    if (!filter.nodeClass.isEmpty()
        && nodeClassName(node.nodeClass).compare(filter.nodeClass, Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!filter.dataType.isEmpty()) {
        if (node.nodeClass != 2)
            return false;
        const QString name = model.dataTypes.value(node.dataTypeId).name;
        if (node.dataTypeId != filter.dataType
            && name.compare(filter.dataType, Qt::CaseInsensitive) != 0) {
            return false;
        }
    }
    if (!filter.typeDefinition.isEmpty()
        && !typeDefinitionMatches(model, node.typeDefinitionId, filter.typeDefinition)) {
        return false;
    }
    if (filter.writable.has_value()) {
        // Writability is a property of variable values only.
        if (node.nodeClass != 2)
            return false;
        if (((node.userAccessLevel & 0x02) != 0) != *filter.writable)
            return false;
    }
    return true;
}

/*!
 * \internal
 * \brief Appends the children of the node at \a index to \a out, recursing up to \a depth.
 * \param model The model.
 * \param index Parent node.
 * \param depth Levels still to list (1 lists the children only).
 * \param budget Entries still allowed; decremented per entry.
 * \param truncated Set when an entry did not fit.
 */
QJsonArray collectChildren(const Twin::TwinModel &model, qsizetype index, int depth, int *budget,
                           bool *truncated)
{
    QJsonArray out;
    for (const qsizetype child : model.orderedChildren(model.nodes.at(index).nodeId)) {
        if (*budget <= 0) {
            *truncated = true;
            break;
        }
        --*budget;
        QJsonObject entry = nodeSummary(model, child);
        const QList<qsizetype> grandChildren = model.childrenOf(model.nodes.at(child).nodeId);
        if (model.nodes.at(child).browseIndex >= 0)
            entry.insert(QStringLiteral("browseIndex"), model.nodes.at(child).browseIndex);
        // A node that was never browsed has an unknown number of children.
        if (grandChildren.isEmpty() && !model.nodes.at(child).browseComplete)
            entry.insert(QStringLiteral("childCount"), QJsonValue::Null);
        else
            entry.insert(QStringLiteral("childCount"), int(grandChildren.size()));
        if (depth > 1 && !grandChildren.isEmpty()) {
            entry.insert(QStringLiteral("order"), childOrder(model, child));
            entry.insert(QStringLiteral("children"),
                         collectChildren(model, child, depth - 1, budget, truncated));
        }
        out.append(entry);
    }
    return out;
}

/*!
 * \internal
 * \brief Returns the snapshot-style JSON of the node's captured value.
 * \param node A variable with a captured value.
 */
QJsonObject valueObject(const Twin::TwinNode &node)
{
    return {{QStringLiteral("variantType"), node.variantType},
            {QStringLiteral("data"), valueToJson(node.value)}};
}

} // namespace

/*!
 * \brief Returns the index of the node \a ref in \a model, or -1 with \a error.
 * \param model The model to search.
 * \param rootNodeId Node a path is relative to.
 * \param ref A NodeId, an "nsu=<uri>;<identifier>" form or a path "/A/B".
 * \param error Receives why \a ref did not resolve.
 *
 * Path segments are BrowseName texts compared exactly; brackets, dots and
 * spaces in CODESYS names need no escaping. The first segment may name the
 * root itself ("/V_HMI/afb" below V_HMI); a child of the root with that name
 * wins over this reading.
 */
qsizetype resolveNode(const Twin::TwinModel &model, const QString &rootNodeId, const QString &ref,
                      QString *error)
{
    const QString trimmed = ref.trimmed();
    if (trimmed.isEmpty()) {
        *error = QStringLiteral("empty node reference");
        return -1;
    }
    if (trimmed.startsWith(QLatin1Char('/'))) {
        const qsizetype rootIndex = model.indexOf(rootNodeId);
        if (rootIndex < 0) {
            *error = QStringLiteral("the root %1 is not in the loaded model").arg(rootNodeId);
            return -1;
        }
        const QStringList segments = trimmed.mid(1).split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (segments.isEmpty())
            return rootIndex;
        QString firstError;
        const qsizetype found = followPath(model, rootIndex, segments, &firstError);
        if (found >= 0)
            return found;
        if (segments.first() == model.nodes.at(rootIndex).browseName) {
            QString secondError;
            const qsizetype again = followPath(model, rootIndex, segments.mid(1), &secondError);
            if (again >= 0)
                return again;
            *error = secondError;
            return -1;
        }
        *error = firstError;
        return -1;
    }
    if (trimmed.startsWith(QLatin1String("nsu="))) {
        static const QRegularExpression form(QStringLiteral("^nsu=(.*?);([isgb]=.*)$"),
                                             QRegularExpression::DotMatchesEverythingOption);
        const QRegularExpressionMatch match = form.match(trimmed);
        if (!match.hasMatch()) {
            *error = QStringLiteral("malformed node reference %1 (expected nsu=<uri>;<i|s|g|b>=<id>)")
                         .arg(trimmed);
            return -1;
        }
        const QString uri = match.captured(1);
        const qsizetype ns = model.namespaceUris.indexOf(uri);
        if (ns < 0) {
            *error = QStringLiteral("the server has no namespace %1").arg(uri);
            return -1;
        }
        const QString nodeId = QStringLiteral("ns=%1;%2").arg(ns).arg(match.captured(2));
        const qsizetype found = indexOfAnySpelling(model, nodeId);
        if (found < 0)
            *error = QStringLiteral("node %1 (%2) is not in the loaded model").arg(trimmed, nodeId);
        return found;
    }
    const qsizetype found = indexOfAnySpelling(model, trimmed);
    if (found < 0)
        *error = QStringLiteral("node %1 is not in the loaded model").arg(trimmed);
    return found;
}

/*!
 * \brief Returns \a nodeId with its namespace written as URI.
 * \param model Supplies the namespace array.
 * \param nodeId NodeId in Qt's string format.
 *
 * Namespace 0 ids and ids with an index the model does not know stay as given.
 */
QString nsuForm(const Twin::TwinModel &model, const QString &nodeId)
{
    QString identifier;
    const int ns = splitNodeId(nodeId, &identifier);
    if (ns <= 0 || ns >= model.namespaceUris.size())
        return nodeId;
    return QStringLiteral("nsu=%1;%2").arg(model.namespaceUris.at(ns), identifier);
}

/*!
 * \brief Returns the browse path of the node at \a index.
 * \param model The model.
 * \param index A node of the model.
 *
 * The path is the model's rootBrowsePath (when recorded, it ends with the
 * root's name) followed by the names below the root; without it the path
 * starts with the root's own name.
 */
QString pathOf(const Twin::TwinModel &model, qsizetype index)
{
    if (index < 0 || index >= model.nodes.size())
        return {};
    QStringList names;
    qsizetype current = index;
    qsizetype top = index;
    while (current >= 0) {
        const Twin::TwinNode &node = model.nodes.at(current);
        top = current;
        if (node.nodeId == model.rootNodeId)
            break;
        names.prepend(node.browseName);
        current = node.parentNodeId.isEmpty() ? -1 : model.indexOf(node.parentNodeId);
    }
    const bool reachedRoot = model.nodes.at(top).nodeId == model.rootNodeId;
    QString prefix;
    if (reachedRoot) {
        prefix = model.rootBrowsePath.isEmpty()
                     ? QLatin1Char('/') + model.nodes.at(top).browseName
                     : model.rootBrowsePath;
    }
    if (names.isEmpty())
        return prefix.isEmpty() ? QStringLiteral("/") : prefix;
    if (prefix.endsWith(QLatin1Char('/')))
        prefix.chop(1);
    return prefix + QLatin1Char('/') + names.join(QLatin1Char('/'));
}

/*!
 * \brief Returns the names of the AccessLevel bits set in \a mask.
 * \param mask AccessLevel or UserAccessLevel bit mask.
 */
QStringList accessWords(quint8 mask)
{
    static const char *const words[] = {"read",           "write",       "historyRead",
                                        "historyWrite",   "semanticChange", "statusWrite",
                                        "timestampWrite"};
    QStringList out;
    for (int bit = 0; bit < 7; ++bit) {
        if (mask & (1u << bit))
            out.append(QString::fromLatin1(words[bit]));
    }
    return out;
}

/*!
 * \brief Returns the name of the OPC UA NodeClass value \a nodeClass.
 * \param nodeClass NodeClass value, e.g. 2.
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
    default: return QStringLiteral("Unspecified");
    }
}

/*!
 * \brief Returns the JSON of a value as Twin::valueFromJson() decodes it.
 * \param value A scalar, QVariantList, or QVariantMap value.
 *
 * Byte strings and ExtensionObject bodies become Base64 text; maps and lists
 * are converted member by member.
 */
QJsonValue valueToJson(const QVariant &value)
{
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    switch (value.typeId()) {
    case QMetaType::QByteArray:
        return QString::fromLatin1(value.toByteArray().toBase64());
    case QMetaType::QVariantList: {
        QJsonArray array;
        for (const QVariant &element : value.toList())
            array.append(valueToJson(element));
        return array;
    }
    case QMetaType::QVariantMap: {
        QJsonObject object;
        const QVariantMap map = value.toMap();
        for (auto it = map.cbegin(); it != map.cend(); ++it)
            object.insert(it.key(), valueToJson(it.value()));
        return object;
    }
    default:
        return QJsonValue::fromVariant(value);
    }
}

/*!
 * \brief Returns the essentials of the node at \a index.
 * \param model The model.
 * \param index A node of the model.
 *
 * DataType, ValueRank, ArrayDimensions and access exist for variables only.
 */
QJsonObject nodeSummary(const Twin::TwinModel &model, qsizetype index)
{
    const Twin::TwinNode &node = model.nodes.at(index);
    QJsonObject summary{{QStringLiteral("name"), node.browseName},
                        {QStringLiteral("nodeClass"), nodeClassName(node.nodeClass)},
                        {QStringLiteral("nodeId"), node.nodeId},
                        {QStringLiteral("nsu"), nsuForm(model, node.nodeId)},
                        {QStringLiteral("path"), pathOf(model, index)}};
    if (node.displayName != node.browseName && !node.displayName.isEmpty())
        summary.insert(QStringLiteral("displayName"), node.displayName);
    if (!node.typeDefinitionId.isEmpty())
        summary.insert(QStringLiteral("typeDefinition"), node.typeDefinitionId);
    if (node.nodeClass != 2)
        return summary;
    QJsonObject dataType{{QStringLiteral("nodeId"), node.dataTypeId}};
    const auto type = model.dataTypes.constFind(node.dataTypeId);
    if (type != model.dataTypes.cend())
        dataType.insert(QStringLiteral("name"), type->name);
    if (!node.builtInBase.isEmpty())
        dataType.insert(QStringLiteral("builtInBase"), node.builtInBase);
    summary.insert(QStringLiteral("dataType"), dataType);
    summary.insert(QStringLiteral("valueRank"), node.valueRank);
    if (!node.arrayDimensions.isEmpty()) {
        QJsonArray dimensions;
        for (const quint32 length : node.arrayDimensions)
            dimensions.append(qint64(length));
        summary.insert(QStringLiteral("arrayDimensions"), dimensions);
    }
    summary.insert(QStringLiteral("access"),
                   QJsonObject{{QStringLiteral("accessLevel"), node.accessLevel},
                               {QStringLiteral("userAccessLevel"), node.userAccessLevel},
                               {QStringLiteral("words"),
                                QJsonArray::fromStringList(accessWords(node.accessLevel))},
                               {QStringLiteral("userWords"),
                                QJsonArray::fromStringList(accessWords(node.userAccessLevel))}});
    return summary;
}

/*!
 * \brief Returns where the order of the children of the node at \a index comes from.
 * \param model The model.
 * \param index Parent node.
 *
 * "browse" when every child carries the browse index the server gave it, so
 * the listed order is the server's; "file" when some child has none (snapshots
 * of format version 1, template copies of the Fast profile): those children
 * follow in browse-path order, which must not be taken for the server's order.
 */
QString childOrder(const Twin::TwinModel &model, qsizetype index)
{
    return model.hasBrowseOrder(model.nodes.at(index).nodeId) ? QStringLiteral("browse")
                                                               : QStringLiteral("file");
}

/*!
 * \brief Returns the children of the node at \a index in browse order.
 * \param model The model.
 * \param index Parent node.
 * \param depth Levels to list; 1 lists the children only, 2 their children too.
 * \param limit Most entries in the whole result.
 * \param truncated Set to whether entries were left out because of \a limit.
 *
 * Every entry is a nodeSummary() with \c browseIndex (when known) and
 * \c childCount, which is null when the child itself was never browsed;
 * nested levels are in \c children, with their childOrder() in \c order.
 */
QJsonArray browseChildren(const Twin::TwinModel &model, qsizetype index, int depth, int limit,
                          bool *truncated)
{
    *truncated = false;
    int budget = std::max(0, limit);
    return collectChildren(model, index, std::max(1, depth), &budget, truncated);
}

/*!
 * \brief Searches the subtree of the node at \a rootIndex for nodes matching \a filter.
 * \param model The model.
 * \param rootIndex First node of the search; it is examined too.
 * \param filter The criteria.
 *
 * The pattern matches either the BrowseName or the path below the root
 * ("afb/afb[1]/x"). The whole subtree is always walked, so \c searched counts
 * every examined node even when the match list stops at the limit.
 */
FindResult findNodes(const Twin::TwinModel &model, qsizetype rootIndex, const FindFilter &filter)
{
    FindResult result;
    if (rootIndex < 0 || rootIndex >= model.nodes.size())
        return result;
    const QRegularExpression pattern =
        globExpression(filter.pattern.isEmpty() ? QStringLiteral("*") : filter.pattern);
    const int limit = std::max(0, filter.limit);
    int matched = 0;

    QList<qsizetype> stack{rootIndex};
    while (!stack.isEmpty()) {
        const qsizetype index = stack.takeLast();
        ++result.searched;
        const Twin::TwinNode &node = model.nodes.at(index);
        const bool nameMatches = pattern.match(node.browseName).hasMatch()
                                 || (index != rootIndex
                                     && pattern.match(relativePath(model, index, rootIndex)).hasMatch());
        if (nameMatches && passesFilter(model, index, filter)) {
            ++matched;
            if (matched <= limit)
                result.matches.append(nodeSummary(model, index));
            else
                result.truncated = true;
        }
        const QList<qsizetype> children = model.orderedChildren(node.nodeId);
        for (auto it = children.crbegin(); it != children.crend(); ++it)
            stack.append(*it);
    }
    return result;
}

/*!
 * \brief Returns everything the model knows about the node at \a index.
 * \param model The model.
 * \param index A node of the model.
 *
 * Adds to nodeSummary() the parent, the reference from it, the browse
 * position, attribute errors, the child count, the childOrder() of the
 * children (\c order, when there are any), the variable children
 * (\c members, without properties), the properties by name and the captured
 * value.
 */
QJsonObject describeNode(const Twin::TwinModel &model, qsizetype index)
{
    const Twin::TwinNode &node = model.nodes.at(index);
    QJsonObject description = nodeSummary(model, index);
    if (!node.parentNodeId.isEmpty())
        description.insert(QStringLiteral("parent"), node.parentNodeId);
    if (!node.referenceTypeId.isEmpty())
        description.insert(QStringLiteral("referenceType"), node.referenceTypeId);
    if (node.browseIndex >= 0)
        description.insert(QStringLiteral("browseIndex"), node.browseIndex);
    if (!node.attributeErrors.isEmpty())
        description.insert(QStringLiteral("attributeErrors"),
                           QJsonArray::fromStringList(node.attributeErrors));
    if (!node.browseComplete)
        description.insert(QStringLiteral("browseComplete"), false);

    const QList<qsizetype> children = model.orderedChildren(node.nodeId);
    description.insert(QStringLiteral("childCount"), int(children.size()));
    if (!children.isEmpty())
        description.insert(QStringLiteral("order"), childOrder(model, index));
    QJsonArray members;
    QJsonArray properties;
    for (const qsizetype child : children) {
        const Twin::TwinNode &childNode = model.nodes.at(child);
        if (isProperty(childNode)) {
            QJsonObject property{{QStringLiteral("name"), childNode.browseName},
                                 {QStringLiteral("nodeId"), childNode.nodeId}};
            if (childNode.hasValue)
                property.insert(QStringLiteral("value"), valueObject(childNode));
            properties.append(property);
        } else if (childNode.nodeClass == 2) {
            members.append(nodeSummary(model, child));
        }
    }
    if (!members.isEmpty())
        description.insert(QStringLiteral("members"), members);
    if (!properties.isEmpty())
        description.insert(QStringLiteral("properties"), properties);
    if (node.hasValue)
        description.insert(QStringLiteral("value"), valueObject(node));
    return description;
}

/*!
 * \brief Adds the nodes, types and facts of \a piece to \a cache.
 * \param cache The model kept across traversals.
 * \param piece A newer traversal result.
 *
 * Unknown nodes are appended in the piece's order (parents before children);
 * a known node takes the piece's facts. Catalog entries and DataTypes are
 * united, the piece winning on equal ids. The cache keeps its root and
 * namespace array unless it has none yet. index and children are rebuilt.
 */
void mergeModel(Twin::TwinModel *cache, const Twin::TwinModel &piece)
{
    if (cache->namespaceUris.isEmpty())
        cache->namespaceUris = piece.namespaceUris;
    if (cache->rootNodeId.isEmpty()) {
        cache->rootNodeId = piece.rootNodeId;
        cache->rootBrowsePath = piece.rootBrowsePath;
    }
    if (cache->server.isEmpty())
        cache->server = piece.server;
    for (auto it = piece.operationLimits.cbegin(); it != piece.operationLimits.cend(); ++it)
        cache->operationLimits.insert(it.key(), it.value());
    for (auto it = piece.serverCapabilities.cbegin(); it != piece.serverCapabilities.cend(); ++it)
        cache->serverCapabilities.insert(it.key(), it.value());
    if (cache->ancestors.isEmpty())
        cache->ancestors = piece.ancestors;
    cache->hasTwinFacts = cache->hasTwinFacts || piece.hasTwinFacts;
    cache->includeValues = cache->includeValues || piece.includeValues;

    for (const Twin::TwinNode &node : piece.nodes) {
        const qsizetype known = cache->indexOf(node.nodeId);
        if (known >= 0) {
            Twin::TwinNode merged = node;
            // A piece rooted at this node does not know its parent link.
            if (merged.parentNodeId.isEmpty())
                merged.parentNodeId = cache->nodes.at(known).parentNodeId;
            if (merged.browseIndex < 0)
                merged.browseIndex = cache->nodes.at(known).browseIndex;
            if (merged.referenceTypeId.isEmpty())
                merged.referenceTypeId = cache->nodes.at(known).referenceTypeId;
            // A shallower piece does not undo an earlier Browse of the node.
            merged.browseComplete = merged.browseComplete || cache->nodes.at(known).browseComplete;
            cache->nodes[known] = merged;
        } else {
            cache->index.insert(node.nodeId, cache->nodes.size());
            cache->nodes.append(node);
        }
    }

    QHash<QString, qsizetype> catalogIndex;
    for (qsizetype i = 0; i < cache->catalog.size(); ++i)
        catalogIndex.insert(cache->catalog.at(i).nodeId, i);
    for (const Twin::TypeEntry &entry : piece.catalog) {
        const qsizetype at = catalogIndex.value(entry.nodeId, -1);
        if (at >= 0) {
            cache->catalog[at] = entry;
        } else {
            catalogIndex.insert(entry.nodeId, cache->catalog.size());
            cache->catalog.append(entry);
        }
    }
    for (auto it = piece.dataTypes.cbegin(); it != piece.dataTypes.cend(); ++it)
        cache->dataTypes.insert(it.key(), it.value());

    cache->index.clear();
    cache->children.clear();
    for (qsizetype i = 0; i < cache->nodes.size(); ++i) {
        const Twin::TwinNode &node = cache->nodes.at(i);
        cache->index.insert(node.nodeId, i);
        if (!node.parentNodeId.isEmpty())
            cache->children[node.parentNodeId].append(i);
    }
}

} // namespace Agent
