#include "twinvalues.h"

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QTimeZone>
#include <QUuid>
#include <QVariantList>
#include <QVariantMap>

#include <cstring>
#include <vector>

/*!
    \namespace TwinValues
    \inmodule OpcUaManager
    \brief Converts values between the twin model and open62541.

    Snapshot values arrive as QVariant decoded from the snapshot JSON (see
    Twin::valueFromJson()); the runtime keeps them as UA_Variant. Structure
    members travel through the structure codec as plain QVariant values.
*/

namespace TwinValues {

namespace {

/*!
 * \internal
 * \brief Ticks of 100 ns between 1601-01-01 and 1970-01-01 (OPC UA DateTime epoch).
 */
constexpr qint64 kEpochOffsetTicks = 116444736000000000LL;

/*!
 * \internal
 * \brief Returns the UA_TYPES index of the built-in type \a name, or -1.
 * \param name Built-in type name, e.g. "Int16".
 */
int typeIndex(const QString &name)
{
    static const QHash<QString, int> types = {
        {QStringLiteral("Boolean"), UA_TYPES_BOOLEAN},
        {QStringLiteral("SByte"), UA_TYPES_SBYTE},
        {QStringLiteral("Byte"), UA_TYPES_BYTE},
        {QStringLiteral("Int16"), UA_TYPES_INT16},
        {QStringLiteral("UInt16"), UA_TYPES_UINT16},
        {QStringLiteral("Int32"), UA_TYPES_INT32},
        {QStringLiteral("Enumeration"), UA_TYPES_INT32},
        {QStringLiteral("UInt32"), UA_TYPES_UINT32},
        {QStringLiteral("Int64"), UA_TYPES_INT64},
        {QStringLiteral("UInt64"), UA_TYPES_UINT64},
        {QStringLiteral("Float"), UA_TYPES_FLOAT},
        {QStringLiteral("Double"), UA_TYPES_DOUBLE},
        {QStringLiteral("String"), UA_TYPES_STRING},
        {QStringLiteral("DateTime"), UA_TYPES_DATETIME},
        {QStringLiteral("ByteString"), UA_TYPES_BYTESTRING},
        {QStringLiteral("Guid"), UA_TYPES_GUID},
        {QStringLiteral("LocalizedText"), UA_TYPES_LOCALIZEDTEXT},
        {QStringLiteral("QualifiedName"), UA_TYPES_QUALIFIEDNAME},
        {QStringLiteral("NodeId"), UA_TYPES_NODEID},
        {QStringLiteral("ExtensionObject"), UA_TYPES_EXTENSIONOBJECT},
    };
    return types.value(name, -1);
}

/*!
 * \internal
 * \brief Returns \a text as a newly allocated UA_String (UTF-8).
 */
UA_String allocString(const QString &text)
{
    UA_String out = UA_STRING_NULL;
    if (text.isNull())
        return out;
    const QByteArray utf8 = text.toUtf8();
    if (utf8.isEmpty()) {
        // An empty string is not a null string: on the wire length 0, not -1.
        out.data = static_cast<UA_Byte *>(UA_EMPTY_ARRAY_SENTINEL);
        return out;
    }
    UA_ByteString_allocBuffer(&out, size_t(utf8.size()));
    std::memcpy(out.data, utf8.constData(), size_t(utf8.size()));
    return out;
}

/*!
 * \internal
 * \brief Writes one scalar \a value of \a index into the element memory \a target.
 * \return false when \a value does not convert.
 */
bool setElement(int index, const QVariant &value, void *target)
{
    switch (index) {
    case UA_TYPES_BOOLEAN: *static_cast<UA_Boolean *>(target) = value.toBool(); return true;
    case UA_TYPES_SBYTE: *static_cast<UA_SByte *>(target) = UA_SByte(value.toLongLong()); return true;
    case UA_TYPES_BYTE: *static_cast<UA_Byte *>(target) = UA_Byte(value.toULongLong()); return true;
    case UA_TYPES_INT16: *static_cast<UA_Int16 *>(target) = UA_Int16(value.toLongLong()); return true;
    case UA_TYPES_UINT16: *static_cast<UA_UInt16 *>(target) = UA_UInt16(value.toULongLong()); return true;
    case UA_TYPES_INT32: *static_cast<UA_Int32 *>(target) = UA_Int32(value.toLongLong()); return true;
    case UA_TYPES_UINT32: *static_cast<UA_UInt32 *>(target) = UA_UInt32(value.toULongLong()); return true;
    case UA_TYPES_INT64: *static_cast<UA_Int64 *>(target) = value.toLongLong(); return true;
    case UA_TYPES_UINT64: *static_cast<UA_UInt64 *>(target) = value.toULongLong(); return true;
    case UA_TYPES_FLOAT: *static_cast<UA_Float *>(target) = value.toFloat(); return true;
    case UA_TYPES_DOUBLE: *static_cast<UA_Double *>(target) = value.toDouble(); return true;
    case UA_TYPES_STRING:
        *static_cast<UA_String *>(target) = allocString(value.isValid() ? value.toString() : QString());
        return true;
    case UA_TYPES_BYTESTRING: {
        const QByteArray bytes = value.isValid() ? value.toByteArray() : QByteArray();
        UA_ByteString *out = static_cast<UA_ByteString *>(target);
        UA_ByteString_init(out);
        if (bytes.isNull())
            return true;
        if (bytes.isEmpty()) {
            out->data = static_cast<UA_Byte *>(UA_EMPTY_ARRAY_SENTINEL);
            return true;
        }
        UA_ByteString_allocBuffer(out, size_t(bytes.size()));
        std::memcpy(out->data, bytes.constData(), size_t(bytes.size()));
        return true;
    }
    case UA_TYPES_DATETIME: {
        const QDateTime time = value.typeId() == QMetaType::QDateTime
                                   ? value.toDateTime()
                                   : QDateTime::fromString(value.toString(), Qt::ISODateWithMs);
        *static_cast<UA_DateTime *>(target) =
            time.isValid() ? time.toMSecsSinceEpoch() * 10000 + kEpochOffsetTicks : 0;
        return true;
    }
    case UA_TYPES_GUID: {
        const QUuid uuid(value.toString());
        UA_Guid *guid = static_cast<UA_Guid *>(target);
        guid->data1 = uuid.data1;
        guid->data2 = uuid.data2;
        guid->data3 = uuid.data3;
        for (int i = 0; i < 8; ++i)
            guid->data4[i] = uuid.data4[i];
        return true;
    }
    case UA_TYPES_LOCALIZEDTEXT: {
        const QVariantMap map = value.toMap();
        UA_LocalizedText *text = static_cast<UA_LocalizedText *>(target);
        text->locale = allocString(map.value(QStringLiteral("locale")).toString());
        text->text = allocString(map.value(QStringLiteral("text")).toString());
        return true;
    }
    case UA_TYPES_QUALIFIEDNAME: {
        const QVariantMap map = value.toMap();
        UA_QualifiedName *name = static_cast<UA_QualifiedName *>(target);
        name->namespaceIndex = UA_UInt16(map.value(QStringLiteral("namespaceIndex")).toUInt());
        name->name = allocString(map.value(QStringLiteral("name")).toString());
        return true;
    }
    case UA_TYPES_NODEID:
        return parseNodeId(value.toString(), static_cast<UA_NodeId *>(target));
    case UA_TYPES_EXTENSIONOBJECT: {
        const QVariantMap map = value.toMap();
        UA_ExtensionObject *object = static_cast<UA_ExtensionObject *>(target);
        UA_ExtensionObject_init(object);
        object->encoding = UA_EXTENSIONOBJECT_ENCODED_BYTESTRING;
        if (!parseNodeId(map.value(QStringLiteral("encodingTypeId")).toString(),
                         &object->content.encoded.typeId))
            return false;
        const QByteArray body = map.value(QStringLiteral("body")).toByteArray();
        UA_ByteString_allocBuffer(&object->content.encoded.body, size_t(body.size()));
        if (body.size() > 0)
            std::memcpy(object->content.encoded.body.data, body.constData(), size_t(body.size()));
        return true;
    }
    default:
        return false;
    }
}

/*!
 * \internal
 * \brief Returns one element of \a type at \a data as the codec expects it.
 */
QVariant elementValue(const UA_DataType *type, const void *data)
{
    if (type == &UA_TYPES[UA_TYPES_BOOLEAN])
        return bool(*static_cast<const UA_Boolean *>(data));
    if (type == &UA_TYPES[UA_TYPES_SBYTE])
        return qint64(*static_cast<const UA_SByte *>(data));
    if (type == &UA_TYPES[UA_TYPES_BYTE])
        return quint64(*static_cast<const UA_Byte *>(data));
    if (type == &UA_TYPES[UA_TYPES_INT16])
        return qint64(*static_cast<const UA_Int16 *>(data));
    if (type == &UA_TYPES[UA_TYPES_UINT16])
        return quint64(*static_cast<const UA_UInt16 *>(data));
    if (type == &UA_TYPES[UA_TYPES_INT32])
        return qint64(*static_cast<const UA_Int32 *>(data));
    if (type == &UA_TYPES[UA_TYPES_UINT32])
        return quint64(*static_cast<const UA_UInt32 *>(data));
    if (type == &UA_TYPES[UA_TYPES_INT64])
        return qint64(*static_cast<const UA_Int64 *>(data));
    if (type == &UA_TYPES[UA_TYPES_UINT64])
        return quint64(*static_cast<const UA_UInt64 *>(data));
    if (type == &UA_TYPES[UA_TYPES_FLOAT])
        return double(*static_cast<const UA_Float *>(data));
    if (type == &UA_TYPES[UA_TYPES_DOUBLE])
        return *static_cast<const UA_Double *>(data);
    if (type == &UA_TYPES[UA_TYPES_STRING]) {
        const UA_String *s = static_cast<const UA_String *>(data);
        if (!s->data)
            return QVariant();
        if (s->length == 0)
            return QStringLiteral("");
        return QString::fromUtf8(reinterpret_cast<const char *>(s->data), qsizetype(s->length));
    }
    if (type == &UA_TYPES[UA_TYPES_BYTESTRING]) {
        const UA_ByteString *s = static_cast<const UA_ByteString *>(data);
        if (!s->data)
            return QVariant();
        if (s->length == 0)
            return QByteArray("");
        return QByteArray(reinterpret_cast<const char *>(s->data), qsizetype(s->length));
    }
    if (type == &UA_TYPES[UA_TYPES_DATETIME]) {
        const UA_DateTime ticks = *static_cast<const UA_DateTime *>(data);
        return QDateTime::fromMSecsSinceEpoch((ticks - kEpochOffsetTicks) / 10000, QTimeZone::UTC);
    }
    if (type == &UA_TYPES[UA_TYPES_GUID]) {
        const UA_Guid *g = static_cast<const UA_Guid *>(data);
        return QUuid(g->data1, g->data2, g->data3, g->data4[0], g->data4[1], g->data4[2],
                     g->data4[3], g->data4[4], g->data4[5], g->data4[6], g->data4[7])
            .toString(QUuid::WithoutBraces);
    }
    return QVariant();
}

/*!
 * \internal
 * \brief Fills \a out with \a list as an array of \a index.
 */
bool setArray(int index, const QVariantList &list, UA_Variant *out)
{
    const UA_DataType *type = &UA_TYPES[index];
    void *array = UA_Array_new(size_t(list.size()), type);
    if (!array && !list.isEmpty())
        return false;
    for (qsizetype i = 0; i < list.size(); ++i) {
        void *element = static_cast<char *>(array) + size_t(i) * type->memSize;
        if (!setElement(index, list.at(i), element)) {
            UA_Array_delete(array, size_t(list.size()), type);
            return false;
        }
    }
    UA_Variant_setArray(out, array, size_t(list.size()), type);
    return true;
}

/*!
 * \internal
 * \brief Fills \a out with one scalar \a value of \a index.
 */
bool setScalar(int index, const QVariant &value, UA_Variant *out)
{
    const UA_DataType *type = &UA_TYPES[index];
    void *data = UA_new(type);
    if (!data || !setElement(index, value, data)) {
        if (data)
            UA_delete(data, type);
        return false;
    }
    UA_Variant_setScalar(out, data, type);
    return true;
}

} // namespace

/*!
 * \brief Fills \a out with the snapshot value \a value received as \a variantType.
 * \param value Value decoded from the snapshot (Twin::valueFromJson()).
 * \param variantType Built-in type name of the received value.
 * \param out Receives the value; untouched on failure.
 */
bool toVariant(const QVariant &value, const QString &variantType, UA_Variant *out)
{
    const int index = typeIndex(variantType);
    if (index < 0)
        return false;
    UA_Variant_init(out);
    if (value.typeId() == QMetaType::QVariantMap
        && value.toMap().contains(QStringLiteral("dimensions"))
        && value.toMap().contains(QStringLiteral("elements"))) {
        const QVariantMap map = value.toMap();
        if (!setArray(index, map.value(QStringLiteral("elements")).toList(), out))
            return false;
        const QVariantList dimensions = map.value(QStringLiteral("dimensions")).toList();
        out->arrayDimensions =
            static_cast<UA_UInt32 *>(UA_Array_new(size_t(dimensions.size()), &UA_TYPES[UA_TYPES_UINT32]));
        out->arrayDimensionsSize = size_t(dimensions.size());
        for (qsizetype i = 0; i < dimensions.size(); ++i)
            out->arrayDimensions[i] = dimensions.at(i).toUInt();
        return true;
    }
    if (value.typeId() == QMetaType::QVariantList)
        return setArray(index, value.toList(), out);
    return setScalar(index, value, out);
}

/*!
 * \brief Returns the value of \a variant as the structure codec expects it.
 * \param variant A scalar or one-dimensional array of a built-in type.
 */
QVariant fromVariant(const UA_Variant &variant)
{
    if (!variant.type || !variant.data)
        return QVariant();
    if (UA_Variant_isScalar(&variant))
        return elementValue(variant.type, variant.data);
    QVariantList list;
    for (size_t i = 0; i < variant.arrayLength; ++i)
        list.append(elementValue(variant.type,
                                 static_cast<const char *>(variant.data) + i * variant.type->memSize));
    return list;
}

/*!
 * \brief Fills \a out with a structure member value decoded by the codec.
 * \param builtIn Built-in type of the member; "Enumeration" becomes Int32.
 * \param valueRank 1 for a one-dimensional array, otherwise scalar.
 * \param value The decoded value (QVariantList for arrays).
 * \param out Receives the value.
 */
bool fieldToVariant(const QString &builtIn, int valueRank, const QVariant &value, UA_Variant *out)
{
    const int index = typeIndex(builtIn);
    if (index < 0)
        return false;
    UA_Variant_init(out);
    return valueRank >= 1 ? setArray(index, value.toList(), out) : setScalar(index, value, out);
}

/*!
 * \brief Parses the Qt-format NodeId \a text into \a out.
 * \param text NodeId such as "ns=4;s=|var|A;B", "i=85", "ns=2;g=…" or "ns=3;b=…" (Base64).
 * \param out Receives the NodeId; the caller clears it.
 */
bool parseNodeId(const QString &text, UA_NodeId *out)
{
    UA_NodeId_init(out);
    quint16 ns = 0;
    QStringView rest(text);
    if (rest.startsWith(u"ns=")) {
        const qsizetype separator = rest.indexOf(u';');
        bool ok = false;
        const uint index = separator > 3 ? rest.mid(3, separator - 3).toUInt(&ok) : 0;
        if (!ok || index > 0xFFFF)
            return false;
        ns = quint16(index);
        rest = rest.mid(separator + 1);
    }
    if (rest.size() < 3 || rest.at(1) != u'=')
        return false;
    const QStringView identifier = rest.mid(2);
    out->namespaceIndex = ns;
    switch (rest.at(0).unicode()) {
    case 'i': {
        bool ok = false;
        out->identifierType = UA_NODEIDTYPE_NUMERIC;
        out->identifier.numeric = identifier.toUInt(&ok);
        return ok;
    }
    case 's':
        out->identifierType = UA_NODEIDTYPE_STRING;
        out->identifier.string = allocString(identifier.toString());
        return true;
    case 'g': {
        const QUuid uuid(identifier);
        if (uuid.isNull())
            return false;
        out->identifierType = UA_NODEIDTYPE_GUID;
        return setElement(UA_TYPES_GUID, uuid.toString(), &out->identifier.guid);
    }
    case 'b':
        out->identifierType = UA_NODEIDTYPE_BYTESTRING;
        return setElement(UA_TYPES_BYTESTRING, QByteArray::fromBase64(identifier.toLatin1()),
                          &out->identifier.byteString);
    default:
        return false;
    }
}

} // namespace TwinValues
