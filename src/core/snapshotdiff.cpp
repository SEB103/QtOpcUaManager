#include "snapshotdiff.h"

#include <QHash>
#include <QJsonArray>
#include <QSet>

#include <algorithm>
#include <functional>

/*!
    \headerfile snapshotdiff.h
    \inmodule OpcUaManager
    \title Snapshot diff
    \brief Compares two address-space snapshots by namespace URI.

    Two snapshots of the same address space may number their namespaces
    differently, for example a PLC and its Server Studio clone. Nodes are
    therefore matched by uriNodeKey(), the namespace URI plus the identifier,
    and every node-id-valued member is compared in that form too.

    Compared members: \c nodeClass, \c browseName.name, the browse-name
    namespace as URI, \c displayName, \c parentNodeId, \c referenceTypeId,
    \c typeDefinition, \c variable.dataType.nodeId, \c variable.valueRank,
    \c variable.arrayDimensions, \c variable.accessLevel,
    \c variable.userAccessLevel, \c variable.value.variantType and
    \c variable.value.data (only when both sides carry \c data),
    \c browseIndex (only when both sides carry it, so snapshots of format
    version 1 and template copies stay comparable), and \c attributeErrors.
    Browse paths, timestamps and DataType names are not
    compared: paths follow from the parents, timestamps change with every
    read, and names follow from the DataType ids.

    When both snapshots say which type dictionaries their server has, the
    dictionary nodes are compared like the captured ones, with their
    \c descriptionOf references.
*/

namespace {

/*!
 * \internal
 * \brief Reads one compared member of a node object, in comparable form.
 */
using FieldReader = std::function<QJsonValue(const QJsonObject &node, const QStringList &uris)>;

/*!
 * \internal
 * \brief Returns the member at the dotted \a path of \a node, or undefined.
 */
QJsonValue member(const QJsonObject &node, const QString &path)
{
    QJsonValue current = node;
    for (const QStringView part : QStringView(path).split(QLatin1Char('.'))) {
        if (!current.isObject())
            return QJsonValue(QJsonValue::Undefined);
        current = current.toObject().value(part);
    }
    return current;
}

/*!
 * \internal
 * \brief Returns a reader of the plain member at \a path.
 */
FieldReader plain(const QString &path)
{
    return [path](const QJsonObject &node, const QStringList &) { return member(node, path); };
}

/*!
 * \internal
 * \brief Returns a reader of the node-id member at \a path, in uriNodeKey() form.
 */
FieldReader nodeIdMember(const QString &path)
{
    return [path](const QJsonObject &node, const QStringList &uris) {
        const QJsonValue value = member(node, path);
        return value.isString() ? QJsonValue(uriNodeKey(value.toString(), uris)) : value;
    };
}

/*!
 * \internal
 * \brief Returns the \c descriptionOf ids of a node in uriNodeKey() form, sorted, or undefined.
 */
QJsonValue descriptionOf(const QJsonObject &node, const QStringList &uris)
{
    const QJsonValue value = node.value(QStringLiteral("descriptionOf"));
    if (!value.isArray())
        return value;
    QStringList keys;
    for (const QJsonValue &id : value.toArray())
        keys.append(uriNodeKey(id.toString(), uris));
    keys.sort();
    return QJsonArray::fromStringList(keys);
}

/*!
 * \internal
 * \brief Returns the URI of the browse-name namespace of a node, or undefined.
 */
QJsonValue browseNameNamespace(const QJsonObject &node, const QStringList &uris)
{
    const QJsonValue index = member(node, QStringLiteral("browseName.namespaceIndex"));
    if (!index.isDouble())
        return index;
    const int ns = index.toInt();
    return ns >= 0 && ns < uris.size() ? QJsonValue(uris.at(ns))
                                       : QJsonValue(QStringLiteral("ns=%1").arg(ns));
}

/*!
 * \internal
 * \brief Returns the compared members in report order.
 */
const QList<std::pair<QString, FieldReader>> &comparedFields()
{
    static const QList<std::pair<QString, FieldReader>> fields{
        {QStringLiteral("nodeClass"), plain(QStringLiteral("nodeClass"))},
        {QStringLiteral("browseName.name"), plain(QStringLiteral("browseName.name"))},
        {QStringLiteral("browseName.namespaceUri"), browseNameNamespace},
        {QStringLiteral("displayName"), plain(QStringLiteral("displayName"))},
        {QStringLiteral("parentNodeId"), nodeIdMember(QStringLiteral("parentNodeId"))},
        {QStringLiteral("referenceTypeId"), nodeIdMember(QStringLiteral("referenceTypeId"))},
        {QStringLiteral("typeDefinition"), nodeIdMember(QStringLiteral("typeDefinition"))},
        {QStringLiteral("variable.dataType.nodeId"),
         nodeIdMember(QStringLiteral("variable.dataType.nodeId"))},
        {QStringLiteral("variable.valueRank"), plain(QStringLiteral("variable.valueRank"))},
        {QStringLiteral("variable.arrayDimensions"),
         plain(QStringLiteral("variable.arrayDimensions"))},
        {QStringLiteral("variable.accessLevel"), plain(QStringLiteral("variable.accessLevel"))},
        {QStringLiteral("variable.userAccessLevel"),
         plain(QStringLiteral("variable.userAccessLevel"))},
        {QStringLiteral("attributeErrors"), plain(QStringLiteral("attributeErrors"))},
        {QStringLiteral("descriptionOf"), descriptionOf},
    };
    return fields;
}

/*!
 * \internal
 * \brief Returns the index of every node of \a nodes by its uriNodeKey().
 */
QHash<QString, qsizetype> indexByKey(const QList<QJsonObject> &nodes, const QStringList &uris)
{
    QHash<QString, qsizetype> index;
    index.reserve(nodes.size());
    for (qsizetype i = 0; i < nodes.size(); ++i)
        index.insert(uriNodeKey(nodes.at(i).value(QStringLiteral("nodeId")).toString(), uris), i);
    return index;
}

/*!
 * \internal
 * \brief Returns the nodes of \a snapshot and of its type dictionaries.
 *
 * A dictionary node that was also captured appears once, as the dictionaries
 * list it: always with its value, and with the encodings it describes.
 */
QList<QJsonObject> withDictionaries(const AddressSpaceSnapshot::LoadedSnapshot &snapshot)
{
    QList<QJsonObject> nodes = snapshot.nodes;
    const QHash<QString, qsizetype> index = indexByKey(nodes, snapshot.namespaceUris);
    for (const QJsonValue &entry :
         snapshot.header.value(QStringLiteral("typeDictionaries")).toArray()) {
        const QJsonObject node = entry.toObject();
        const qsizetype at = index.value(
            uriNodeKey(node.value(QStringLiteral("nodeId")).toString(), snapshot.namespaceUris), -1);
        if (at >= 0)
            nodes[at] = node;
        else
            nodes.append(node);
    }
    return nodes;
}

/*!
 * \internal
 * \brief Returns the members of \a left and \a right that differ.
 */
QList<SnapshotFieldDiff> differences(const QJsonObject &left, const QStringList &leftUris,
                                     const QJsonObject &right, const QStringList &rightUris,
                                     bool compareOutcomes)
{
    QList<SnapshotFieldDiff> result;
    // Outcome members exist from format version 2 on; a missing member there means Good.
    if (compareOutcomes) {
        for (const char *name : {"browse", "attributes"}) {
            const QString field = QLatin1String(name);
            if (left.value(field) != right.value(field))
                result.append({field, left.value(field), right.value(field)});
        }
    }
    for (const auto &[name, read] : comparedFields()) {
        const QJsonValue a = read(left, leftUris);
        const QJsonValue b = read(right, rightUris);
        if (a != b)
            result.append({name, a, b});
    }
    // The position among the siblings is compared only when both sides captured it.
    const QJsonValue leftIndex = left.value(QStringLiteral("browseIndex"));
    const QJsonValue rightIndex = right.value(QStringLiteral("browseIndex"));
    if (!leftIndex.isUndefined() && !rightIndex.isUndefined() && leftIndex != rightIndex)
        result.append({QStringLiteral("browseIndex"), leftIndex, rightIndex});
    // A value is compared only when both sides read one.
    const QJsonValue leftData = member(left, QStringLiteral("variable.value.data"));
    const QJsonValue rightData = member(right, QStringLiteral("variable.value.data"));
    if (!leftData.isUndefined() && !rightData.isUndefined()) {
        const QString typePath = QStringLiteral("variable.value.variantType");
        const QJsonValue leftType = member(left, typePath);
        const QJsonValue rightType = member(right, typePath);
        if (leftType != rightType)
            result.append({typePath, leftType, rightType});
        if (leftData != rightData)
            result.append({QStringLiteral("variable.value.data"), leftData, rightData});
    }
    return result;
}

/*!
 * \internal
 * \brief Sorts \a nodes by key.
 */
void sortByKey(QList<SnapshotNodeDiff> &nodes)
{
    std::sort(nodes.begin(), nodes.end(),
              [](const SnapshotNodeDiff &a, const SnapshotNodeDiff &b) { return a.key < b.key; });
}

/*!
 * \internal
 * \brief Returns \a value with an undefined value written as JSON null.
 */
QJsonValue defined(const QJsonValue &value)
{
    return value.isUndefined() ? QJsonValue(QJsonValue::Null) : value;
}

/*!
 * \internal
 * \brief Returns the JSON entry of \a node.
 */
QJsonObject entryObject(const SnapshotNodeDiff &node)
{
    QJsonObject entry{{QStringLiteral("key"), node.key},
                      {QStringLiteral("browsePath"), node.browsePath}};
    if (!node.leftNodeId.isEmpty())
        entry.insert(QStringLiteral("leftNodeId"), node.leftNodeId);
    if (!node.rightNodeId.isEmpty())
        entry.insert(QStringLiteral("rightNodeId"), node.rightNodeId);
    if (!node.fields.isEmpty()) {
        QJsonArray fields;
        for (const SnapshotFieldDiff &field : node.fields) {
            fields.append(QJsonObject{{QStringLiteral("field"), field.field},
                                      {QStringLiteral("left"), defined(field.left)},
                                      {QStringLiteral("right"), defined(field.right)}});
        }
        entry.insert(QStringLiteral("fields"), fields);
    }
    return entry;
}

} // namespace

/*!
    \relates SnapshotDiffResult
    \brief Returns \a nodeId in namespace-URI form.
    \param nodeId Node id in the "ns=<index>;<identifier>" or "<identifier>" form.
    \param namespaceUris NamespaceArray the index refers to.

    Namespace 0 ids, written as \c{i=85} or \c{ns=0;i=85}, both give
    \c{i=85}. An index with a URI gives \c{nsu=<uri>;<identifier>}; an index
    beyond \a namespaceUris, an empty id or an id already in \c nsu form is
    returned unchanged.
*/
QString uriNodeKey(const QString &nodeId, const QStringList &namespaceUris)
{
    if (!nodeId.startsWith(QLatin1String("ns=")))
        return nodeId;
    const qsizetype separator = nodeId.indexOf(QLatin1Char(';'));
    if (separator < 0)
        return nodeId;
    bool ok = false;
    const int ns = QStringView(nodeId).mid(3, separator - 3).toInt(&ok);
    if (!ok)
        return nodeId;
    const QString identifier = nodeId.mid(separator + 1);
    if (ns == 0)
        return identifier;
    if (ns < 0 || ns >= namespaceUris.size())
        return nodeId;
    return QStringLiteral("nsu=%1;%2").arg(namespaceUris.at(ns), identifier);
}

/*!
    \relates SnapshotDiffResult
    \brief Compares \a left with \a right node by node.
    \param left First snapshot, e.g. of the PLC.
    \param right Second snapshot, e.g. of its clone.

    The type dictionaries take part when both snapshots hold them; the node
    counts are those of the captured nodes.
*/
SnapshotDiffResult diffSnapshots(const AddressSpaceSnapshot::LoadedSnapshot &left,
                                 const AddressSpaceSnapshot::LoadedSnapshot &right)
{
    SnapshotDiffResult result;
    result.leftNodes = int(left.nodes.size());
    result.rightNodes = int(right.nodes.size());
    const QString key = QStringLiteral("typeDictionaries");
    const bool dictionaries = left.header.contains(key) && right.header.contains(key);
    const QList<QJsonObject> leftNodes = dictionaries ? withDictionaries(left) : left.nodes;
    const QList<QJsonObject> rightNodes = dictionaries ? withDictionaries(right) : right.nodes;
    const QHash<QString, qsizetype> rightIndex = indexByKey(rightNodes, right.namespaceUris);
    const auto version = [](const AddressSpaceSnapshot::LoadedSnapshot &snapshot) {
        return snapshot.header.value(QStringLiteral("formatVersion")).toInt();
    };
    const bool compareOutcomes = version(left) >= 2 && version(right) >= 2;
    QSet<QString> matched;

    for (const QJsonObject &node : leftNodes) {
        SnapshotNodeDiff entry;
        entry.leftNodeId = node.value(QStringLiteral("nodeId")).toString();
        entry.key = uriNodeKey(entry.leftNodeId, left.namespaceUris);
        entry.browsePath = node.value(QStringLiteral("browsePath")).toString();
        const auto other = rightIndex.constFind(entry.key);
        if (other == rightIndex.constEnd()) {
            result.onlyLeft.append(entry);
            continue;
        }
        matched.insert(entry.key);
        const QJsonObject &rightNode = rightNodes.at(other.value());
        entry.rightNodeId = rightNode.value(QStringLiteral("nodeId")).toString();
        entry.fields = differences(node, left.namespaceUris, rightNode, right.namespaceUris,
                                   compareOutcomes);
        if (!entry.fields.isEmpty())
            result.changed.append(entry);
    }
    for (const QJsonObject &node : rightNodes) {
        SnapshotNodeDiff entry;
        entry.rightNodeId = node.value(QStringLiteral("nodeId")).toString();
        entry.key = uriNodeKey(entry.rightNodeId, right.namespaceUris);
        if (matched.contains(entry.key))
            continue;
        entry.browsePath = node.value(QStringLiteral("browsePath")).toString();
        result.onlyRight.append(entry);
    }

    sortByKey(result.onlyLeft);
    sortByKey(result.onlyRight);
    sortByKey(result.changed);
    return result;
}

/*!
    \relates SnapshotDiffResult
    \brief Returns the diff document of \a diff.
    \param diff Result of diffSnapshots().
    \param entryLimit Entries listed per list; 0 lists all.

    The document carries \c format \c{opcuamanager.snapshot-diff},
    \c formatVersion 1, a \c summary with the node counts and the full list
    sizes, the lists \c onlyLeft, \c onlyRight and \c changed, and
    \c truncated, which is true when a list was shortened to \a entryLimit.
*/
QJsonObject snapshotDiffToJson(const SnapshotDiffResult &diff, int entryLimit)
{
    bool truncated = false;
    const auto list = [entryLimit, &truncated](const QList<SnapshotNodeDiff> &nodes) {
        QJsonArray array;
        for (const SnapshotNodeDiff &node : nodes) {
            if (entryLimit > 0 && array.size() >= entryLimit) {
                truncated = true;
                break;
            }
            array.append(entryObject(node));
        }
        return array;
    };

    QJsonObject document{
        {QStringLiteral("format"), QStringLiteral("opcuamanager.snapshot-diff")},
        {QStringLiteral("formatVersion"), 1},
        {QStringLiteral("summary"),
         QJsonObject{{QStringLiteral("leftNodes"), diff.leftNodes},
                     {QStringLiteral("rightNodes"), diff.rightNodes},
                     {QStringLiteral("onlyLeft"), int(diff.onlyLeft.size())},
                     {QStringLiteral("onlyRight"), int(diff.onlyRight.size())},
                     {QStringLiteral("changed"), int(diff.changed.size())}}},
    };
    document.insert(QStringLiteral("onlyLeft"), list(diff.onlyLeft));
    document.insert(QStringLiteral("onlyRight"), list(diff.onlyRight));
    document.insert(QStringLiteral("changed"), list(diff.changed));
    document.insert(QStringLiteral("truncated"), truncated);
    return document;
}
