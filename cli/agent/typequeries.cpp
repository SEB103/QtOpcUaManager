#include "typequeries.h"

#include "nodequeries.h"

#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Most instances describeType() lists by NodeId.
 */
constexpr int kInstanceSample = 20;

/*!
 * \internal
 * \brief Returns the identifier part of \a nodeId ("s=Name" of "ns=2;s=Name").
 * \param nodeId NodeId in Qt's string format.
 */
QString identifierOf(const QString &nodeId)
{
    if (nodeId.startsWith(QLatin1String("ns="))) {
        const qsizetype semicolon = nodeId.indexOf(QLatin1Char(';'));
        if (semicolon > 0)
            return nodeId.mid(semicolon + 1);
    }
    return nodeId;
}

/*!
 * \internal
 * \brief Returns the text after the last '.' of \a name (all of it without a dot).
 * \param name A type name or NodeId identifier.
 */
QString shortName(const QString &name)
{
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot < 0 ? name : name.mid(dot + 1);
}

/*!
 * \internal
 * \brief Returns the types the model knows, NodeId to name.
 * \param model The model.
 *
 * DataTypes used by variables and the entries of the type catalog are united;
 * the catalog's BrowseName wins over the DataType list's name.
 */
QMap<QString, QString> knownTypes(const Twin::TwinModel &model)
{
    QMap<QString, QString> types;
    for (const Twin::DataTypeInfo &info : model.dataTypes)
        types.insert(info.nodeId, info.name);
    for (const Twin::TypeEntry &entry : model.catalog)
        types.insert(entry.nodeId, entry.browseName);
    return types;
}

/*!
 * \internal
 * \brief Returns the catalog entry of \a typeId, or nullptr.
 * \param model The model.
 * \param typeId NodeId of a type.
 */
const Twin::TypeEntry *catalogEntry(const Twin::TwinModel &model, const QString &typeId)
{
    for (const Twin::TypeEntry &entry : model.catalog) {
        if (entry.nodeId == typeId)
            return &entry;
    }
    return nullptr;
}

/*!
 * \internal
 * \brief Returns the known spelling of \a nodeId in \a types, trying the namespace 0 forms.
 * \param types Known types by NodeId.
 * \param nodeId NodeId as given.
 * \return The key in \a types, or an empty string.
 */
QString knownSpelling(const QMap<QString, QString> &types, const QString &nodeId)
{
    if (types.contains(nodeId))
        return nodeId;
    if (nodeId.startsWith(QLatin1String("ns=0;"))) {
        const QString bare = nodeId.mid(5);
        return types.contains(bare) ? bare : QString();
    }
    if (!nodeId.startsWith(QLatin1String("ns="))) {
        const QString full = QStringLiteral("ns=0;") + nodeId;
        return types.contains(full) ? full : QString();
    }
    return {};
}

/*!
 * \internal
 * \brief Returns the single entry of \a matches, or an empty string with \a error.
 * \param matches Candidate NodeIds.
 * \param ref The reference that produced them.
 * \param error Receives the ambiguity listing every candidate.
 */
QString single(const QStringList &matches, const QString &ref, QString *error)
{
    if (matches.size() == 1)
        return matches.first();
    *error = QStringLiteral("type name \"%1\" is ambiguous; use one of the NodeIds: %2")
                 .arg(ref, matches.join(QStringLiteral(", ")));
    return {};
}

/*!
 * \internal
 * \brief Returns the supertype chain of \a typeId, nearest first.
 * \param model The model.
 * \param typeId NodeId of a type.
 *
 * The DataType list records whole chains; otherwise the catalog's supertype
 * links are followed as far as the catalog reaches.
 */
QStringList superTypesOf(const Twin::TwinModel &model, const QString &typeId)
{
    const auto info = model.dataTypes.constFind(typeId);
    if (info != model.dataTypes.cend() && !info->superTypes.isEmpty())
        return info->superTypes;
    QStringList chain;
    QSet<QString> seen{typeId};
    const Twin::TypeEntry *entry = catalogEntry(model, typeId);
    while (entry && !entry->superTypeId.isEmpty() && !seen.contains(entry->superTypeId)) {
        chain.append(entry->superTypeId);
        seen.insert(entry->superTypeId);
        entry = catalogEntry(model, entry->superTypeId);
    }
    return chain;
}

/*!
 * \internal
 * \brief Returns the names of the enumeration \a typeId by value, or an empty map.
 * \param model The model.
 * \param typeId NodeId of an enumeration DataType.
 */
QHash<qint64, QString> enumNames(const Twin::TwinModel &model, const QString &typeId)
{
    QHash<qint64, QString> names;
    const Twin::TypeEntry *entry = catalogEntry(model, typeId);
    if (!entry || !entry->hasDefinition)
        return names;
    for (const QJsonValue &field : entry->definition.value(QStringLiteral("fields")).toArray()) {
        const QJsonObject object = field.toObject();
        bool ok = false;
        const qint64 value = object.value(QStringLiteral("value")).toVariant().toLongLong(&ok);
        if (ok)
            names.insert(value, object.value(QStringLiteral("name")).toString());
    }
    return names;
}

QJsonObject structureJson(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                          const QString &typeId, const QVariantList &values, int depth);

/*!
 * \internal
 * \brief Returns the JSON of one decoded element of \a field.
 * \param model The model.
 * \param layouts Structure layouts.
 * \param field The field the element belongs to.
 * \param value The decoded element.
 * \param depth Nesting depth of the enclosing structure.
 */
QJsonValue elementJson(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                       const Twin::Field &field, const QVariant &value, int depth)
{
    if (field.builtIn == QLatin1String("Structure"))
        return structureJson(model, layouts, field.nestedTypeId, value.toList(), depth + 1);
    return valueToJson(value);
}

/*!
 * \internal
 * \brief Returns the decoded \a values of a \a typeId structure as a JSON object.
 * \param model The model.
 * \param layouts Structure layouts.
 * \param typeId Structure DataType.
 * \param values Field values as Twin::decode() returns them.
 * \param depth Nesting depth, bounded like Twin::decode().
 */
QJsonObject structureJson(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                          const QString &typeId, const QVariantList &values, int depth)
{
    QJsonObject object;
    const auto layout = layouts.constFind(typeId);
    if (depth > 32 || layout == layouts.cend())
        return object;
    for (qsizetype i = 0; i < layout->fields.size() && i < values.size(); ++i) {
        const Twin::Field &field = layout->fields.at(i);
        const QVariant &value = values.at(i);
        const bool isEnum = field.builtIn == QLatin1String("Enumeration");
        const QHash<qint64, QString> names =
            isEnum ? enumNames(model, field.nestedTypeId) : QHash<qint64, QString>();
        if (field.valueRank >= 1) {
            QJsonArray elements;
            QJsonArray elementNames;
            for (const QVariant &element : value.toList()) {
                elements.append(elementJson(model, layouts, field, element, depth));
                if (!names.isEmpty())
                    elementNames.append(names.value(element.toLongLong()));
            }
            object.insert(field.name, elements);
            if (!names.isEmpty())
                object.insert(field.name + QStringLiteral("@name"), elementNames);
        } else {
            object.insert(field.name, elementJson(model, layouts, field, value, depth));
            if (!names.isEmpty())
                object.insert(field.name + QStringLiteral("@name"), names.value(value.toLongLong()));
        }
    }
    return object;
}

/*!
 * \internal
 * \brief Returns the JSON of the structure fields \a fields.
 * \param model The model, for the names of nested types.
 * \param fields Fields of a layout.
 */
QJsonArray fieldsJson(const Twin::TwinModel &model, const QList<Twin::Field> &fields)
{
    const QMap<QString, QString> types = knownTypes(model);
    QJsonArray out;
    for (const Twin::Field &field : fields) {
        QJsonObject object{{QStringLiteral("name"), field.name},
                           {QStringLiteral("builtIn"), field.builtIn},
                           {QStringLiteral("valueRank"), field.valueRank}};
        if (field.builtIn == QLatin1String("Enumeration"))
            object.insert(QStringLiteral("width"), field.width);
        if (field.elementCount >= 0)
            object.insert(QStringLiteral("elementCount"), field.elementCount);
        if (!field.arrayDimensions.isEmpty()) {
            QJsonArray dimensions;
            for (const quint32 length : field.arrayDimensions)
                dimensions.append(double(length));
            object.insert(QStringLiteral("arrayDimensions"), dimensions);
        }
        if (!field.nestedTypeId.isEmpty()) {
            object.insert(QStringLiteral("nestedType"),
                          QJsonObject{{QStringLiteral("nodeId"), field.nestedTypeId},
                                      {QStringLiteral("name"), types.value(field.nestedTypeId)}});
        }
        out.append(object);
    }
    return out;
}

} // namespace

/*!
 * \brief Returns the NodeId of the type \a ref names, or an empty string with \a error.
 * \param model Supplies the DataTypes and the type catalog.
 * \param ref A NodeId, an "nsu=" form, a type name or a dotted CODESYS name.
 * \param error Receives why \a ref did not resolve.
 *
 * Names are tried in this order: the exact name; a dotted name as the tail of
 * a CODESYS NodeId identifier ("Application.ST_X" fits "|type|PLC.Application.ST_X");
 * the text after the last dot, ignoring case. The first step with matches
 * decides; several matches are an error that lists them.
 */
QString resolveType(const Twin::TwinModel &model, const QString &ref, QString *error)
{
    const QString trimmed = ref.trimmed();
    if (trimmed.isEmpty()) {
        *error = QStringLiteral("empty type reference");
        return {};
    }
    const QMap<QString, QString> types = knownTypes(model);

    if (trimmed.startsWith(QLatin1String("nsu="))) {
        static const QRegularExpression form(QStringLiteral("^nsu=(.*?);([isgb]=.*)$"),
                                             QRegularExpression::DotMatchesEverythingOption);
        const QRegularExpressionMatch match = form.match(trimmed);
        const qsizetype ns = match.hasMatch() ? model.namespaceUris.indexOf(match.captured(1)) : -1;
        if (ns < 0) {
            *error = match.hasMatch()
                         ? QStringLiteral("the server has no namespace %1").arg(match.captured(1))
                         : QStringLiteral("malformed type reference %1").arg(trimmed);
            return {};
        }
        const QString known =
            knownSpelling(types, QStringLiteral("ns=%1;%2").arg(ns).arg(match.captured(2)));
        if (known.isEmpty())
            *error = QStringLiteral("type %1 is not in the loaded model").arg(trimmed);
        return known;
    }
    static const QRegularExpression nodeIdForm(QStringLiteral("^(ns=\\d+;)?[isgb]="));
    if (nodeIdForm.match(trimmed).hasMatch()) {
        const QString known = knownSpelling(types, trimmed);
        if (known.isEmpty())
            *error = QStringLiteral("type %1 is not in the loaded model").arg(trimmed);
        return known;
    }

    QStringList exact;
    QStringList tail;
    QStringList shortMatches;
    const QString wantedShort = shortName(trimmed);
    for (auto it = types.cbegin(); it != types.cend(); ++it) {
        if (it.value() == trimmed)
            exact.append(it.key());
        if (trimmed.contains(QLatin1Char('.'))
            && identifierOf(it.key()).endsWith(QLatin1Char('.') + trimmed)) {
            tail.append(it.key());
        }
        if (shortName(it.value()).compare(wantedShort, Qt::CaseInsensitive) == 0
            || shortName(identifierOf(it.key())).compare(wantedShort, Qt::CaseInsensitive) == 0) {
            shortMatches.append(it.key());
        }
    }
    for (const QStringList *matches : {&exact, &tail, &shortMatches}) {
        if (!matches->isEmpty())
            return single(*matches, trimmed, error);
    }
    *error = QStringLiteral("no type named %1 in the loaded model").arg(trimmed);
    return {};
}

/*!
 * \brief Returns what the model knows about the type \a typeId.
 * \param model The model.
 * \param layouts Structure layouts from Twin::deriveLayouts().
 * \param typeId NodeId of the type.
 *
 * Enumerations carry \c enumValues from the published definition; without
 * one the member is null and \c enumValuesSource says "not published".
 * Structures carry \c fields and \c layout. \c instances counts variables of
 * the DataType and objects of the ObjectType and lists the first 20.
 */
QJsonObject describeType(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                         const QString &typeId)
{
    const Twin::TypeEntry *entry = catalogEntry(model, typeId);
    const auto info = model.dataTypes.constFind(typeId);
    const bool isDataType = info != model.dataTypes.cend();

    QJsonObject type{{QStringLiteral("nodeId"), typeId},
                     {QStringLiteral("nsu"), nsuForm(model, typeId)},
                     {QStringLiteral("name"), knownTypes(model).value(typeId)}};
    if (entry) {
        type.insert(QStringLiteral("nodeClass"), nodeClassName(entry->nodeClass));
        type.insert(QStringLiteral("isAbstract"), entry->isAbstract);
        if (!entry->binaryEncodingId.isEmpty())
            type.insert(QStringLiteral("binaryEncodingId"), entry->binaryEncodingId);
        if (entry->hasDefinition)
            type.insert(QStringLiteral("definition"), entry->definition);
    } else if (isDataType) {
        type.insert(QStringLiteral("nodeClass"), QStringLiteral("DataType"));
    } else {
        type.insert(QStringLiteral("known"), false);
    }
    const QStringList superTypes = superTypesOf(model, typeId);
    type.insert(QStringLiteral("superTypes"), QJsonArray::fromStringList(superTypes));
    if (isDataType && !info->builtInBase.isEmpty())
        type.insert(QStringLiteral("builtInBase"), info->builtInBase);

    const bool isEnumeration = superTypes.contains(QStringLiteral("ns=0;i=29"))
                               || superTypes.contains(QStringLiteral("i=29"));
    type.insert(QStringLiteral("isEnumeration"), isEnumeration);
    if (isEnumeration) {
        if (entry && entry->hasDefinition) {
            QJsonArray values;
            for (const QJsonValue &field : entry->definition.value(QStringLiteral("fields")).toArray()) {
                const QJsonObject object = field.toObject();
                QJsonObject value{
                    {QStringLiteral("value"), object.value(QStringLiteral("value")).toVariant().toLongLong()},
                    {QStringLiteral("name"), object.value(QStringLiteral("name")).toString()}};
                const QString displayName = object.value(QStringLiteral("displayName")).toString();
                if (!displayName.isEmpty() && displayName != value.value(QStringLiteral("name")).toString())
                    value.insert(QStringLiteral("displayName"), displayName);
                values.append(value);
            }
            type.insert(QStringLiteral("enumValues"), values);
            type.insert(QStringLiteral("enumValuesSource"), QStringLiteral("definition"));
        } else {
            type.insert(QStringLiteral("enumValues"), QJsonValue::Null);
            type.insert(QStringLiteral("enumValuesSource"), QStringLiteral("not published"));
        }
    }

    const auto layout = layouts.constFind(typeId);
    if (layout != layouts.cend()) {
        type.insert(QStringLiteral("fields"), fieldsJson(model, layout->fields));
        QJsonObject layoutJson{{QStringLiteral("verified"), layout->verified},
                               {QStringLiteral("encodable"), layout->encodable},
                               {QStringLiteral("wholeReadable"), layout->wholeReadable},
                               {QStringLiteral("encodingId"), layout->encodingId}};
        if (!layout->reason.isEmpty())
            layoutJson.insert(QStringLiteral("reason"), layout->reason);
        type.insert(QStringLiteral("layout"), layoutJson);
    }

    int count = 0;
    QJsonArray first;
    for (qsizetype i = 0; i < model.nodes.size(); ++i) {
        const Twin::TwinNode &node = model.nodes.at(i);
        const bool instance = (node.nodeClass == 2 && node.dataTypeId == typeId)
                              || (node.nodeClass == 1 && node.typeDefinitionId == typeId);
        if (!instance)
            continue;
        ++count;
        if (first.size() < kInstanceSample) {
            first.append(QJsonObject{{QStringLiteral("nodeId"), node.nodeId},
                                     {QStringLiteral("path"), pathOf(model, i)}});
        }
    }
    type.insert(QStringLiteral("instances"),
                QJsonObject{{QStringLiteral("count"), count}, {QStringLiteral("first"), first}});
    return type;
}

/*!
 * \brief Returns the fields of the \a typeId structure \a body as JSON.
 * \param model Supplies enumeration names from the type catalog.
 * \param layouts Structure layouts from Twin::deriveLayouts().
 * \param typeId Structure DataType of the body.
 * \param body ExtensionObject body in OPC UA binary encoding.
 * \param ok Set to whether the body matched the layout exactly.
 *
 * JSON objects keep their keys sorted; the declaration order of the fields is
 * the one describeType() lists.
 */
QJsonObject decodeStructure(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                            const QString &typeId, const QByteArray &body, bool *ok)
{
    const QVariantList values = Twin::decode(typeId, layouts, body, ok);
    if (!*ok)
        return {};
    return structureJson(model, layouts, typeId, values, 0);
}

} // namespace Agent
