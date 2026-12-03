#include "twinstructure.h"

#include <QDateTime>
#include <QSet>
#include <QTimeZone>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cstring>

/*!
    \page twin-structure-layouts.html
    \title Static twin structure layouts
    \brief How the twin serves CODESYS-like structures whole and by field.

    A CODESYS server delivers a structure variable as an ExtensionObject whose
    body is the OPC UA binary encoding of its members in declaration order:
    scalars little-endian, Strings and ByteStrings as Int32 length plus bytes,
    arrays as Int32 length plus elements, nested structures inline without a
    header. One deviation: an enumeration member takes the width of its IEC
    base type (often 2 bytes), although it is read as Int32.

    The members of a type are the variables below one of its instances (not
    properties), in browse order, which is the declaration order. Enumeration
    widths are found by encoding the captured probe body of the type with
    widths 4, 2 and 1 for all its enumerations; the layout counts as verified
    when the encoding reproduces the captured body byte for byte. A type is
    served whole only when its layout is complete and either verified or free
    of enumerations; every other type is served by field only, with a reason.
*/

namespace Twin {

namespace {

/*!
 * \internal
 * \brief Reference type HasProperty; properties are not structure members.
 */
const QString kHasProperty = QStringLiteral("ns=0;i=46");

/*!
 * \internal
 * \brief TypeDefinition PropertyType; properties are not structure members.
 */
const QString kPropertyType = QStringLiteral("ns=0;i=68");

/*!
 * \internal
 * \brief Built-in member types the encoder knows.
 */
const QSet<QString> kScalarTypes = {
    QStringLiteral("Boolean"), QStringLiteral("SByte"),  QStringLiteral("Byte"),
    QStringLiteral("Int16"),   QStringLiteral("UInt16"), QStringLiteral("Int32"),
    QStringLiteral("UInt32"),  QStringLiteral("Int64"),  QStringLiteral("UInt64"),
    QStringLiteral("Float"),   QStringLiteral("Double"), QStringLiteral("String"),
    QStringLiteral("DateTime"), QStringLiteral("ByteString"), QStringLiteral("Guid"),
};

/*!
 * \internal
 * \brief Ticks of 100 ns between 1601-01-01 and 1970-01-01 (OPC UA DateTime epoch).
 */
constexpr qint64 kEpochOffsetTicks = 116444736000000000LL;

/*!
 * \internal
 * \brief Appends the little-endian bytes of \a value to \a out.
 */
template<typename T>
void put(QByteArray &out, T value)
{
    T little = qToLittleEndian(value);
    out.append(reinterpret_cast<const char *>(&little), sizeof(T));
}

/*!
 * \internal
 * \brief Reads a little-endian \a T from \a in at \a pos; false when too short.
 */
template<typename T>
bool take(const QByteArray &in, qsizetype &pos, T *value)
{
    if (pos + qsizetype(sizeof(T)) > in.size())
        return false;
    T raw;
    std::memcpy(&raw, in.constData() + pos, sizeof(T));
    *value = qFromLittleEndian(raw);
    pos += sizeof(T);
    return true;
}

/*!
 * \internal
 * \brief Returns \a value as OPC UA DateTime ticks; accepts QDateTime and ISO-8601 text.
 */
qint64 dateTimeTicks(const QVariant &value)
{
    const QDateTime time = value.typeId() == QMetaType::QDateTime
                               ? value.toDateTime()
                               : QDateTime::fromString(value.toString(), Qt::ISODateWithMs);
    if (!time.isValid())
        return 0;
    return time.toMSecsSinceEpoch() * 10000 + kEpochOffsetTicks;
}

/*!
 * \internal
 * \brief Encodes one scalar \a value of \a builtIn (\a width for enumerations) into \a out.
 * \return false when the type is unknown.
 */
bool encodeScalar(QByteArray &out, const QString &builtIn, int width, const QVariant &value)
{
    if (builtIn == QLatin1String("Boolean")) {
        out.append(char(value.toBool() ? 1 : 0));
    } else if (builtIn == QLatin1String("SByte")) {
        put<qint8>(out, qint8(value.toLongLong()));
    } else if (builtIn == QLatin1String("Byte")) {
        put<quint8>(out, quint8(value.toULongLong()));
    } else if (builtIn == QLatin1String("Int16")) {
        put<qint16>(out, qint16(value.toLongLong()));
    } else if (builtIn == QLatin1String("UInt16")) {
        put<quint16>(out, quint16(value.toULongLong()));
    } else if (builtIn == QLatin1String("Int32")) {
        put<qint32>(out, qint32(value.toLongLong()));
    } else if (builtIn == QLatin1String("UInt32")) {
        put<quint32>(out, quint32(value.toULongLong()));
    } else if (builtIn == QLatin1String("Int64")) {
        put<qint64>(out, value.toLongLong());
    } else if (builtIn == QLatin1String("UInt64")) {
        put<quint64>(out, value.toULongLong());
    } else if (builtIn == QLatin1String("Float")) {
        const float f = value.toFloat();
        quint32 bits;
        std::memcpy(&bits, &f, sizeof(bits));
        put<quint32>(out, bits);
    } else if (builtIn == QLatin1String("Double")) {
        const double d = value.toDouble();
        quint64 bits;
        std::memcpy(&bits, &d, sizeof(bits));
        put<quint64>(out, bits);
    } else if (builtIn == QLatin1String("String") || builtIn == QLatin1String("ByteString")) {
        if (!value.isValid() || value.isNull()) {
            put<qint32>(out, -1);
        } else {
            const QByteArray bytes = builtIn == QLatin1String("String")
                                         ? value.toString().toUtf8()
                                         : value.toByteArray();
            put<qint32>(out, qint32(bytes.size()));
            out.append(bytes);
        }
    } else if (builtIn == QLatin1String("DateTime")) {
        put<qint64>(out, dateTimeTicks(value));
    } else if (builtIn == QLatin1String("Guid")) {
        const QUuid uuid(value.toString());
        put<quint32>(out, uuid.data1);
        put<quint16>(out, uuid.data2);
        put<quint16>(out, uuid.data3);
        out.append(reinterpret_cast<const char *>(uuid.data4), 8);
    } else if (builtIn == QLatin1String("Enumeration")) {
        if (width == 1)
            put<qint8>(out, qint8(value.toLongLong()));
        else if (width == 2)
            put<qint16>(out, qint16(value.toLongLong()));
        else if (width == 4)
            put<qint32>(out, qint32(value.toLongLong()));
        else
            return false;
    } else {
        return false;
    }
    return true;
}

/*!
 * \internal
 * \brief Decodes one scalar of \a builtIn (\a width for enumerations) from \a in at \a pos.
 * \return false when the body is too short or the type unknown.
 */
bool decodeScalar(const QByteArray &in, qsizetype &pos, const QString &builtIn, int width,
                  QVariant *value)
{
    const auto signedOf = [&](auto sample) {
        decltype(sample) raw;
        if (!take(in, pos, &raw))
            return false;
        *value = qint64(raw);
        return true;
    };
    const auto unsignedOf = [&](auto sample) {
        decltype(sample) raw;
        if (!take(in, pos, &raw))
            return false;
        *value = quint64(raw);
        return true;
    };
    if (builtIn == QLatin1String("Boolean")) {
        quint8 raw;
        if (!take(in, pos, &raw))
            return false;
        *value = raw != 0;
        return true;
    }
    if (builtIn == QLatin1String("SByte"))
        return signedOf(qint8());
    if (builtIn == QLatin1String("Byte"))
        return unsignedOf(quint8());
    if (builtIn == QLatin1String("Int16"))
        return signedOf(qint16());
    if (builtIn == QLatin1String("UInt16"))
        return unsignedOf(quint16());
    if (builtIn == QLatin1String("Int32"))
        return signedOf(qint32());
    if (builtIn == QLatin1String("UInt32"))
        return unsignedOf(quint32());
    if (builtIn == QLatin1String("Int64"))
        return signedOf(qint64());
    if (builtIn == QLatin1String("UInt64"))
        return unsignedOf(quint64());
    if (builtIn == QLatin1String("Enumeration")) {
        if (width == 1)
            return signedOf(qint8());
        if (width == 2)
            return signedOf(qint16());
        if (width == 4)
            return signedOf(qint32());
        return false;
    }
    if (builtIn == QLatin1String("Float")) {
        quint32 bits;
        if (!take(in, pos, &bits))
            return false;
        float f;
        std::memcpy(&f, &bits, sizeof(f));
        *value = double(f);
        return true;
    }
    if (builtIn == QLatin1String("Double")) {
        quint64 bits;
        if (!take(in, pos, &bits))
            return false;
        double d;
        std::memcpy(&d, &bits, sizeof(d));
        *value = d;
        return true;
    }
    if (builtIn == QLatin1String("String") || builtIn == QLatin1String("ByteString")) {
        qint32 length;
        if (!take(in, pos, &length))
            return false;
        if (length < 0) {
            *value = QVariant();
            return true;
        }
        if (pos + length > in.size())
            return false;
        const QByteArray bytes = in.mid(pos, length);
        pos += length;
        *value = builtIn == QLatin1String("String") ? QVariant(QString::fromUtf8(bytes))
                                                    : QVariant(bytes);
        return true;
    }
    if (builtIn == QLatin1String("DateTime")) {
        qint64 ticks;
        if (!take(in, pos, &ticks))
            return false;
        *value = QDateTime::fromMSecsSinceEpoch((ticks - kEpochOffsetTicks) / 10000,
                                                QTimeZone::UTC);
        return true;
    }
    if (builtIn == QLatin1String("Guid")) {
        quint32 d1;
        quint16 d2;
        quint16 d3;
        if (!take(in, pos, &d1) || !take(in, pos, &d2) || !take(in, pos, &d3)
            || pos + 8 > in.size())
            return false;
        const auto *d4 = reinterpret_cast<const uchar *>(in.constData() + pos);
        pos += 8;
        *value = QUuid(d1, d2, d3, d4[0], d4[1], d4[2], d4[3], d4[4], d4[5], d4[6], d4[7])
                     .toString(QUuid::WithoutBraces);
        return true;
    }
    return false;
}

bool encodeFields(QByteArray &out, const QString &typeId, const QHash<QString, Layout> &layouts,
                  const QVariantList &values, int depth);

/*!
 * \internal
 * \brief Encodes one element of \a field (scalar, enumeration or nested structure).
 */
bool encodeElement(QByteArray &out, const Field &field, const QHash<QString, Layout> &layouts,
                   const QVariant &value, int depth)
{
    if (field.builtIn == QLatin1String("Structure"))
        return encodeFields(out, field.nestedTypeId, layouts, value.toList(), depth + 1);
    return encodeScalar(out, field.builtIn, field.width, value);
}

/*!
 * \internal
 * \brief Encodes \a values as the members of \a typeId into \a out.
 */
bool encodeFields(QByteArray &out, const QString &typeId, const QHash<QString, Layout> &layouts,
                  const QVariantList &values, int depth)
{
    const auto it = layouts.constFind(typeId);
    if (depth > 32 || it == layouts.constEnd() || it->fields.size() != values.size())
        return false;
    for (qsizetype i = 0; i < it->fields.size(); ++i) {
        const Field &field = it->fields.at(i);
        if (field.valueRank >= 1) {
            const QVariantList elements = values.at(i).toList();
            put<qint32>(out, qint32(elements.size()));
            for (const QVariant &element : elements) {
                if (!encodeElement(out, field, layouts, element, depth))
                    return false;
            }
        } else if (!encodeElement(out, field, layouts, values.at(i), depth)) {
            return false;
        }
    }
    return true;
}

bool decodeFields(const QByteArray &in, qsizetype &pos, const QString &typeId,
                  const QHash<QString, Layout> &layouts, QVariantList *values, int depth);

/*!
 * \internal
 * \brief Decodes one element of \a field (scalar, enumeration or nested structure).
 */
bool decodeElement(const QByteArray &in, qsizetype &pos, const Field &field,
                   const QHash<QString, Layout> &layouts, QVariant *value, int depth)
{
    if (field.builtIn == QLatin1String("Structure")) {
        QVariantList nested;
        if (!decodeFields(in, pos, field.nestedTypeId, layouts, &nested, depth + 1))
            return false;
        *value = nested;
        return true;
    }
    return decodeScalar(in, pos, field.builtIn, field.width, value);
}

/*!
 * \internal
 * \brief Decodes the members of \a typeId from \a in at \a pos into \a values.
 */
bool decodeFields(const QByteArray &in, qsizetype &pos, const QString &typeId,
                  const QHash<QString, Layout> &layouts, QVariantList *values, int depth)
{
    const auto it = layouts.constFind(typeId);
    if (depth > 32 || it == layouts.constEnd())
        return false;
    for (const Field &field : it->fields) {
        if (field.valueRank >= 1) {
            qint32 count;
            if (!take(in, pos, &count) || count < -1 || count > in.size())
                return false;
            QVariantList elements;
            for (qint32 e = 0; e < count; ++e) {
                QVariant element;
                if (!decodeElement(in, pos, field, layouts, &element, depth))
                    return false;
                elements.append(element);
            }
            values->append(QVariant(elements));
        } else {
            QVariant value;
            if (!decodeElement(in, pos, field, layouts, &value, depth))
                return false;
            values->append(value);
        }
    }
    return true;
}

/*!
 * \internal
 * \brief Returns the captured body of the structure value of \a node; empty when none.
 */
QByteArray capturedBody(const TwinNode &node)
{
    if (!node.hasValue || node.variantType != QLatin1String("ExtensionObject"))
        return {};
    return node.value.toMap().value(QStringLiteral("body")).toByteArray();
}

/*!
 * \internal
 * \brief Builds the layouts of structure DataTypes, nested types first.
 */
class LayoutBuilder
{
public:
    explicit LayoutBuilder(const TwinModel &model) : m_model(model) {}

    QHash<QString, Layout> build()
    {
        for (const DataTypeInfo &type : m_model.dataTypes) {
            if (type.builtInBase == QLatin1String("Structure"))
                layoutOf(type.nodeId);
        }
        for (auto it = m_layouts.begin(); it != m_layouts.end(); ++it)
            verify(it.key());
        return m_layouts;
    }

private:
    /*! Returns the scalar instance of \a typeId to derive the members from. */
    qsizetype instanceOf(const QString &typeId) const
    {
        const DataTypeInfo type = m_model.dataTypes.value(typeId);
        const qsizetype probe = m_model.indexOf(type.probeNodeId);
        if (probe >= 0)
            return probe;
        qsizetype candidate = -1;
        for (qsizetype i = 0; i < m_model.nodes.size(); ++i) {
            const TwinNode &node = m_model.nodes.at(i);
            if (node.dataTypeId != typeId || node.valueRank >= 1)
                continue;
            if (!memberIndices(m_model, node.nodeId).isEmpty())
                return i;
            if (candidate < 0)
                candidate = i;
        }
        return candidate;
    }

    /*! Derives (once) the layout of \a typeId; nested types are derived first. */
    const Layout &layoutOf(const QString &typeId)
    {
        const auto known = m_layouts.constFind(typeId);
        if (known != m_layouts.constEnd())
            return known.value();
        Layout &layout = m_layouts[typeId];
        layout.dataTypeId = typeId;
        layout.encodingId = m_model.dataTypes.value(typeId).probeEncodingId;
        for (const TypeEntry &entry : m_model.catalog) {
            if (entry.nodeId == typeId && !entry.binaryEncodingId.isEmpty())
                layout.encodingId = entry.binaryEncodingId;
        }
        layout.reason = QStringLiteral("deriving");   // guards against cycles

        const qsizetype instance = instanceOf(typeId);
        if (instance < 0) {
            m_layouts[typeId].reason = QStringLiteral("no instance with members");
            return m_layouts[typeId];
        }
        const TwinNode &node = m_model.nodes.at(instance);
        if (node.childrenTruncated) {
            m_layouts[typeId].reason = QStringLiteral("children cut by node limit");
            return m_layouts[typeId];
        }
        const QList<qsizetype> members = memberIndices(m_model, node.nodeId);
        if (members.isEmpty()) {
            m_layouts[typeId].reason = QStringLiteral("no instance with members");
            return m_layouts[typeId];
        }

        QList<Field> fields;
        QString reason;
        for (const qsizetype index : members) {
            const TwinNode &member = m_model.nodes.at(index);
            if (member.browseIndex < 0) {
                reason = QStringLiteral("no browse order");
                break;
            }
            Field field;
            field.name = member.browseName;
            if (member.valueRank > 1) {
                reason = QStringLiteral("member type unknown: %1 (multi-dimensional)").arg(field.name);
                break;
            }
            field.valueRank = member.valueRank >= 1 ? 1 : -1;
            const DataTypeInfo type = m_model.dataTypes.value(member.dataTypeId);
            if (type.isEnumeration()) {
                field.builtIn = QStringLiteral("Enumeration");
            } else if (type.builtInBase == QLatin1String("Structure")) {
                field.builtIn = QStringLiteral("Structure");
                field.nestedTypeId = member.dataTypeId;
                const Layout &nested = layoutOf(member.dataTypeId);
                if (nested.fields.isEmpty()) {
                    reason = QStringLiteral("nested structure %1: %2").arg(field.name, nested.reason);
                    break;
                }
            } else if (kScalarTypes.contains(type.builtInBase)) {
                field.builtIn = type.builtInBase;
            } else {
                reason = QStringLiteral("member type unknown: %1").arg(field.name);
                break;
            }
            fields.append(field);
        }
        Layout &result = m_layouts[typeId];
        if (!reason.isEmpty()) {
            result.reason = reason;
            return result;
        }
        result.fields = fields;
        result.reason.clear();
        return result;
    }

    /*! Returns the enumeration fields reachable from \a typeId (nested types included). */
    QList<Field *> enumerationFields(const QString &typeId, int depth = 0)
    {
        QList<Field *> result;
        auto it = m_layouts.find(typeId);
        if (depth > 32 || it == m_layouts.end())
            return result;
        for (Field &field : it->fields) {
            if (field.builtIn == QLatin1String("Enumeration"))
                result.append(&field);
            else if (field.builtIn == QLatin1String("Structure"))
                result += enumerationFields(field.nestedTypeId, depth + 1);
        }
        return result;
    }

    /*! Decides whether \a typeId is served whole and fits enumeration widths to its body. */
    void verify(const QString &typeId)
    {
        Layout &layout = m_layouts[typeId];
        if (layout.fields.isEmpty())
            return;
        if (!m_model.includeValues) {
            layout.reason = QStringLiteral("snapshot without values");
            return;
        }
        const QList<Field *> enums = enumerationFields(typeId);
        const qsizetype probe = m_model.indexOf(m_model.dataTypes.value(typeId).probeNodeId);
        const QByteArray body = probe >= 0 ? capturedBody(m_model.nodes.at(probe)) : QByteArray();
        if (body.isEmpty()) {
            if (!enums.isEmpty()) {
                layout.reason = QStringLiteral("enumeration width unknown (no captured body)");
                return;
            }
            layout.wholeReadable = true;
            return;
        }
        bool ok = false;
        const QVariantList values =
            instanceValues(m_model, m_layouts, typeId, m_model.nodes.at(probe).nodeId, &ok);
        if (!ok) {
            m_layouts[typeId].reason = QStringLiteral("member value missing for verification");
            return;
        }
        const QList<int> widths = enums.isEmpty() ? QList<int>{0} : QList<int>{4, 2, 1};
        for (const int width : widths) {
            for (Field *field : enums)
                field->width = width;
            bool encoded = false;
            if (encode(typeId, m_layouts, values, &encoded) == body && encoded) {
                Layout &verified = m_layouts[typeId];
                verified.wholeReadable = true;
                verified.verified = true;
                verified.reason.clear();
                return;
            }
        }
        for (Field *field : enums)
            field->width = 0;
        m_layouts[typeId].reason = QStringLiteral("does not match the captured body");
    }

    const TwinModel &m_model;
    QHash<QString, Layout> m_layouts;
};

} // namespace

/*!
 * \brief Returns the member nodes of the instance \a nodeId in declaration order.
 * \param model The twin model.
 * \param nodeId A structure variable (or array element).
 *
 * Members are the child variables that are not properties (HasProperty or
 * PropertyType), sorted by browse index; members without one keep file order
 * after those with one.
 */
QList<qsizetype> memberIndices(const TwinModel &model, const QString &nodeId)
{
    QList<qsizetype> members;
    for (const qsizetype index : model.childrenOf(nodeId)) {
        const TwinNode &child = model.nodes.at(index);
        if (child.nodeClass != 2 || child.referenceTypeId == kHasProperty
            || child.typeDefinitionId == kPropertyType)
            continue;
        members.append(index);
    }
    std::stable_sort(members.begin(), members.end(), [&model](qsizetype a, qsizetype b) {
        const int left = model.nodes.at(a).browseIndex;
        const int right = model.nodes.at(b).browseIndex;
        if (left < 0 || right < 0)
            return left >= 0 && right < 0;
        return left < right;
    });
    return members;
}

/*!
 * \brief Derives and verifies the layout of every structure DataType of \a model.
 * \param model The twin model.
 */
QHash<QString, Layout> deriveLayouts(const TwinModel &model)
{
    return LayoutBuilder(model).build();
}

/*!
 * \brief Returns the captured member values of the \a typeId instance \a nodeId.
 * \param model The twin model.
 * \param layouts Layouts from deriveLayouts().
 * \param typeId Structure DataType of the instance.
 * \param nodeId The structure variable (or array element).
 * \param ok Set to false when a member or its value is missing.
 */
QVariantList instanceValues(const TwinModel &model, const QHash<QString, Layout> &layouts,
                            const QString &typeId, const QString &nodeId, bool *ok)
{
    *ok = false;
    const auto layout = layouts.constFind(typeId);
    if (layout == layouts.constEnd() || layout->fields.isEmpty())
        return {};
    const QList<qsizetype> members = memberIndices(model, nodeId);
    QVariantList values;
    for (const Field &field : layout->fields) {
        qsizetype found = -1;
        for (const qsizetype index : members) {
            if (model.nodes.at(index).browseName == field.name) {
                found = index;
                break;
            }
        }
        if (found < 0)
            return {};
        const TwinNode &member = model.nodes.at(found);
        if (field.builtIn == QLatin1String("Structure")) {
            if (field.valueRank >= 1) {
                QVariantList elements;
                for (const qsizetype element : memberIndices(model, member.nodeId)) {
                    bool elementOk = false;
                    elements.append(QVariant(instanceValues(model, layouts, field.nestedTypeId,
                                                            model.nodes.at(element).nodeId,
                                                            &elementOk)));
                    if (!elementOk)
                        return {};
                }
                values.append(QVariant(elements));
            } else {
                bool nestedOk = false;
                values.append(QVariant(
                    instanceValues(model, layouts, field.nestedTypeId, member.nodeId, &nestedOk)));
                if (!nestedOk)
                    return {};
            }
            continue;
        }
        if (!member.hasValue)
            return {};
        values.append(member.value);
    }
    *ok = true;
    return values;
}

/*!
 * \brief Returns the body of a \a typeId structure with \a fieldValues.
 * \param typeId Structure DataType.
 * \param layouts Layouts from deriveLayouts().
 * \param fieldValues One value per field; nested structures and arrays as QVariantList.
 * \param ok Set to false when a value does not fit the layout.
 */
QByteArray encode(const QString &typeId, const QHash<QString, Layout> &layouts,
                  const QVariantList &fieldValues, bool *ok)
{
    QByteArray out;
    *ok = encodeFields(out, typeId, layouts, fieldValues, 0);
    return *ok ? out : QByteArray();
}

/*!
 * \brief Returns the field values of the \a typeId \a body.
 * \param typeId Structure DataType.
 * \param layouts Layouts from deriveLayouts().
 * \param body ExtensionObject body.
 * \param ok Set to false when the body is shorter or longer than the layout.
 */
QVariantList decode(const QString &typeId, const QHash<QString, Layout> &layouts,
                    const QByteArray &body, bool *ok)
{
    QVariantList values;
    qsizetype pos = 0;
    *ok = decodeFields(body, pos, typeId, layouts, &values, 0) && pos == body.size();
    return *ok ? values : QVariantList();
}

} // namespace Twin
