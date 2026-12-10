#include "twinstructure.h"

#include <QDateTime>
#include <QSet>
#include <QTimeZone>
#include <QUuid>
#include <QtEndian>

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>

/*!
    \page twin-structure-layouts.html
    \title Static twin structure layouts
    \brief How the twin serves CODESYS-like structures whole and by field.

    A CODESYS server delivers a structure variable as an ExtensionObject whose
    body is the OPC UA binary encoding of its members in declaration order:
    scalars little-endian, Strings and ByteStrings as Int32 length plus bytes,
    arrays as Int32 length plus elements, nested structures inline without a
    header. A multi-dimensional array of structures is one Int32 with the total
    number of elements plus the elements in browse order (\c{[1,1] [1,2] ...});
    its dimensions are not in the body. One deviation: an enumeration member takes the width of its IEC
    base type (often 2 bytes), although it is read as Int32.

    The members of a type are the variables below one of its instances (not
    properties), in browse order, which is the declaration order. Enumeration
    widths are found by encoding the captured probe body of the type with
    widths 4, 2 and 1 for all its enumerations; the layout counts as verified
    when the encoding reproduces the captured body byte for byte. Values that
    changed between reading the members and reading the body are tolerated: a
    layout also counts as verified when it consumes the body exactly, its
    decoded values encode to the body again and at least 90 % of them equal the
    captured members. A type is served whole only when its layout is complete
    and either verified or free of enumerations and multi-dimensional arrays;
    every other type is served by field only, with a reason.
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
        const bool null = !value.isValid()
                          || (value.typeId() == QMetaType::QString && value.toString().isNull())
                          || (value.typeId() == QMetaType::QByteArray && value.toByteArray().isNull());
        if (null) {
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
        // An empty value stays empty (not null), like a zero-length string on the wire.
        if (builtIn == QLatin1String("String"))
            *value = length == 0 ? QVariant(QStringLiteral("")) : QVariant(QString::fromUtf8(bytes));
        else
            *value = length == 0 ? QVariant(QByteArray("")) : QVariant(bytes);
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
            if (field.elementCount >= 0 && elements.size() != field.elementCount)
                return false;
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
            if (!take(in, pos, &count) || count < 0 || count > in.size()
                || (field.elementCount >= 0 && count != field.elementCount))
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
 * \brief Counts the scalar values of two structures of \a typeId and how many are equal.
 * \param typeId Structure DataType of both.
 * \param layouts Layouts with the fields of the type.
 * \param left Field values of the first structure.
 * \param right Field values of the second structure.
 * \param total Receives the added number of values.
 * \param equal Receives the added number of values with the same encoding.
 * \param depth Recursion depth (nested structures).
 * \return false when the structures do not have the same shape.
 */
bool countEqualValues(const QString &typeId, const QHash<QString, Layout> &layouts,
                      const QVariantList &left, const QVariantList &right, int *total, int *equal,
                      int depth = 0)
{
    const auto it = layouts.constFind(typeId);
    if (depth > 32 || it == layouts.constEnd() || left.size() != it->fields.size()
        || right.size() != it->fields.size())
        return false;
    for (qsizetype i = 0; i < it->fields.size(); ++i) {
        const Field &field = it->fields.at(i);
        const bool array = field.valueRank >= 1;
        const QVariantList a = array ? left.at(i).toList() : QVariantList{left.at(i)};
        const QVariantList b = array ? right.at(i).toList() : QVariantList{right.at(i)};
        if (a.size() != b.size())
            return false;
        for (qsizetype e = 0; e < a.size(); ++e) {
            if (field.builtIn == QLatin1String("Structure")) {
                if (!countEqualValues(field.nestedTypeId, layouts, a.at(e).toList(),
                                      b.at(e).toList(), total, equal, depth + 1))
                    return false;
                continue;
            }
            QByteArray first;
            QByteArray second;
            if (!encodeScalar(first, field.builtIn, field.width, a.at(e))
                || !encodeScalar(second, field.builtIn, field.width, b.at(e)))
                return false;
            ++*total;
            if (first == second)
                ++*equal;
        }
    }
    return true;
}

/*!
 * \internal
 * \brief Returns the elements of the array value \a value (a list or a multi-dimensional map).
 */
QVariantList arrayElements(const QVariant &value)
{
    if (value.typeId() == QMetaType::QVariantMap)
        return value.toMap().value(QStringLiteral("elements")).toList();
    return value.toList();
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
 * \brief Builds and verifies the layouts of structure DataTypes.
 *
 * Fields are derived first for every type. Each type is then decided once,
 * after the types nested in it: it is served whole only when every nested type
 * is, its encoding id is known and its own enumeration widths reproduce its
 * captured body (or, without a body, it has no enumeration of its own). A type
 * only ever changes its own fields, so the result does not depend on the order
 * in which types are visited.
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
        const QStringList types = m_layouts.keys();
        for (const QString &typeId : types)
            decide(typeId);
        return m_layouts;
    }

private:
    /*!
     * \internal
     * \brief Returns the scalar instance of \a typeId to derive the members from, or -1.
     * \param typeId Structure DataType.
     */
    qsizetype instanceOf(const QString &typeId) const
    {
        // The probe may be an array of structures; its elements are the instances.
        const qsizetype probe = verification(typeId).first;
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

    /*!
     * \internal
     * \brief Returns the instance and the captured body to verify \a typeId with.
     * \param typeId Structure DataType.
     *
     * A scalar probe verifies with its own body; an array probe (an array of
     * structures read whole) with the body of its first element and the
     * members of the first element node. Returns -1 and an empty body when the
     * type has no usable probe.
     */
    std::pair<qsizetype, QByteArray> verification(const QString &typeId) const
    {
        const qsizetype probe = m_model.indexOf(m_model.dataTypes.value(typeId).probeNodeId);
        if (probe < 0)
            return {-1, {}};
        const TwinNode &node = m_model.nodes.at(probe);
        if (node.valueRank < 1)
            return {probe, capturedBody(node)};
        const QList<qsizetype> elements = memberIndices(m_model, node.nodeId);
        const QVariantList bodies = node.hasValue ? arrayElements(node.value) : QVariantList();
        if (elements.isEmpty() || bodies.isEmpty())
            return {-1, {}};
        return {elements.first(), bodies.first().toMap().value(QStringLiteral("body")).toByteArray()};
    }

    /*!
     * \internal
     * \brief Returns why the members of \a node are not all known, or an empty string.
     * \param node A structure instance or one of its members.
     */
    static QString incompleteReason(const TwinNode &node)
    {
        if (node.childrenTruncated)
            return QStringLiteral("members incomplete: children cut by node limit");
        if (!node.browseComplete)
            return QStringLiteral("members incomplete: Browse of %1 failed or was skipped")
                .arg(node.browseName);
        return {};
    }

    /*!
     * \internal
     * \brief Returns the number of elements of the array member \a member, or -1 when unknown.
     */
    int elementCountOf(const TwinNode &member) const
    {
        if (const int count = elementCount(member); count >= 0)
            return count;
        const QList<qsizetype> elements = memberIndices(m_model, member.nodeId);
        return elements.isEmpty() ? -1 : int(elements.size());
    }

    /*!
     * \internal
     * \brief Derives (once) the fields of \a typeId from one of its instances.
     * \param typeId Structure DataType.
     */
    void layoutOf(const QString &typeId)
    {
        if (m_layouts.contains(typeId))
            return;
        Layout layout;
        layout.dataTypeId = typeId;
        layout.encodingId = m_model.dataTypes.value(typeId).probeEncodingId;
        for (const TypeEntry &entry : m_model.catalog) {
            if (entry.nodeId == typeId && !entry.binaryEncodingId.isEmpty())
                layout.encodingId = entry.binaryEncodingId;
        }
        m_layouts.insert(typeId, layout);

        const qsizetype instance = instanceOf(typeId);
        if (instance < 0) {
            m_layouts[typeId].reason = QStringLiteral("no instance with members");
            return;
        }
        const TwinNode &node = m_model.nodes.at(instance);
        if (const QString incomplete = incompleteReason(node); !incomplete.isEmpty()) {
            m_layouts[typeId].reason = incomplete;
            return;
        }
        const QList<qsizetype> members = memberIndices(m_model, node.nodeId);
        if (members.isEmpty()) {
            m_layouts[typeId].reason = QStringLiteral("no instance with members");
            return;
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
            field.valueRank = member.valueRank >= 1 ? 1 : -1;
            const DataTypeInfo type = m_model.dataTypes.value(member.dataTypeId);
            if (member.valueRank > 1) {
                // Only arrays of structures are known to be encoded element by element.
                if (type.builtInBase != QLatin1String("Structure") || type.isEnumeration()) {
                    reason =
                        QStringLiteral("member type unknown: %1 (multi-dimensional)").arg(field.name);
                    break;
                }
                field.arrayDimensions = member.arrayDimensions;
                // Marks the member as multi-dimensional when the server gave no dimensions.
                if (field.arrayDimensions.isEmpty())
                    field.arrayDimensions.fill(0, member.valueRank);
            }
            if (type.isEnumeration()) {
                field.builtIn = QStringLiteral("Enumeration");
            } else if (type.builtInBase == QLatin1String("Structure")) {
                field.builtIn = QStringLiteral("Structure");
                field.nestedTypeId = member.dataTypeId;
                if (const QString incomplete = incompleteReason(member); !incomplete.isEmpty()) {
                    reason = incomplete;
                    break;
                }
                layoutOf(member.dataTypeId);
            } else if (kScalarTypes.contains(type.builtInBase)) {
                field.builtIn = type.builtInBase;
            } else {
                reason = QStringLiteral("member type unknown: %1").arg(field.name);
                break;
            }
            if (field.valueRank >= 1) {
                field.elementCount = elementCountOf(member);
                if (field.elementCount < 0) {
                    reason = QStringLiteral("array length unknown: %1").arg(field.name);
                    break;
                }
            }
            fields.append(field);
        }
        Layout &result = m_layouts[typeId];
        if (!reason.isEmpty()) {
            result.reason = reason;
            return;
        }
        result.fields = fields;
    }

    /*!
     * \internal
     * \brief Decides whether \a typeId is served whole; nested types are decided first.
     * \param typeId Structure DataType.
     *
     * Only the fields of \a typeId change: its own enumeration widths are fitted
     * to its captured body, nested types keep the widths they decided.
     */
    void decide(const QString &typeId)
    {
        if (m_decided.contains(typeId))
            return;
        if (m_deciding.contains(typeId)) {
            m_layouts[typeId].reason = QStringLiteral("nested structure cycle");
            return;
        }
        m_deciding.insert(typeId);
        decideNow(typeId);
        m_deciding.remove(typeId);
        m_decided.insert(typeId);
    }

    void decideNow(const QString &typeId)
    {
        if (m_layouts.value(typeId).fields.isEmpty())
            return;
        for (const Field &field : m_layouts.value(typeId).fields) {
            if (field.builtIn != QLatin1String("Structure"))
                continue;
            decide(field.nestedTypeId);
            if (!m_layouts.value(field.nestedTypeId).encodable) {
                m_layouts[typeId].reason =
                    QStringLiteral("nested structure %1 is not served whole: %2")
                        .arg(field.name, m_layouts.value(field.nestedTypeId).reason);
                return;
            }
        }
        if (!m_model.includeValues) {
            m_layouts[typeId].reason = QStringLiteral("snapshot without values");
            return;
        }
        QList<qsizetype> ownEnums;
        for (qsizetype i = 0; i < m_layouts.value(typeId).fields.size(); ++i) {
            if (m_layouts.value(typeId).fields.at(i).builtIn == QLatin1String("Enumeration"))
                ownEnums.append(i);
        }
        const auto [probe, body] = verification(typeId);
        if (body.isEmpty()) {
            if (!ownEnums.isEmpty()) {
                m_layouts[typeId].reason =
                    QStringLiteral("enumeration width unknown (no captured body)");
                return;
            }
            for (const Field &field : m_layouts.value(typeId).fields) {
                if (field.arrayDimensions.isEmpty())
                    continue;
                m_layouts[typeId].reason =
                    QStringLiteral("multi-dimensional member not verified (no captured body): %1")
                        .arg(field.name);
                return;
            }
            markEncodable(typeId, false);
            return;
        }
        bool ok = false;
        const QVariantList values =
            instanceValues(m_model, m_layouts, typeId, m_model.nodes.at(probe).nodeId, &ok);
        if (!ok) {
            m_layouts[typeId].reason = QStringLiteral("member value missing for verification");
            return;
        }
        const QList<int> widths = ownEnums.isEmpty() ? QList<int>{0} : QList<int>{4, 2, 1};
        for (const bool tolerant : {false, true}) {
            for (const int width : widths) {
                for (const qsizetype index : ownEnums)
                    m_layouts[typeId].fields[index].width = width;
                const int changed = changedValues(typeId, values, body, tolerant);
                if (changed >= 0) {
                    markEncodable(typeId, true);
                    m_layouts[typeId].changedValues = changed;
                    return;
                }
            }
        }
        for (const qsizetype index : ownEnums)
            m_layouts[typeId].fields[index].width = 0;
        m_layouts[typeId].reason = QStringLiteral("does not match the captured body");
    }

    /*!
     * \internal
     * \brief Returns how many values of \a body differ from \a values, or -1 when the
     * layout of \a typeId does not fit \a body.
     * \param typeId Structure DataType whose layout is tried.
     * \param values Captured member values.
     * \param body Captured body.
     * \param tolerant Whether a tenth of the values may differ: the members and the
     * body are read one after the other, and a running server changes values in between.
     */
    int changedValues(const QString &typeId, const QVariantList &values, const QByteArray &body,
                      bool tolerant) const
    {
        bool ok = false;
        if (!tolerant)
            return encode(typeId, m_layouts, values, &ok) == body && ok ? 0 : -1;
        const QVariantList decoded = decode(typeId, m_layouts, body, &ok);
        if (!ok || encode(typeId, m_layouts, decoded, &ok) != body || !ok)
            return -1;
        int total = 0;
        int equal = 0;
        if (!countEqualValues(typeId, m_layouts, values, decoded, &total, &equal))
            return -1;
        return equal * 10LL >= total * 9LL ? total - equal : -1;
    }

    /*!
     * \internal
     * \brief Marks \a typeId encodable (\a verified against a captured body); it is
     * served whole only with a known encoding id.
     */
    void markEncodable(const QString &typeId, bool verified)
    {
        Layout &layout = m_layouts[typeId];
        layout.encodable = true;
        layout.verified = verified;
        layout.reason.clear();
        if (layout.encodingId.isEmpty()) {
            layout.reason = QStringLiteral("no encoding id known");
            return;
        }
        layout.wholeReadable = true;
    }

    const TwinModel &m_model;
    QHash<QString, Layout> m_layouts;
    QSet<QString> m_decided;
    QSet<QString> m_deciding;
};

} // namespace

/*!
 * \brief Returns the number of elements of the array variable \a node.
 * \param node An array of any dimension.
 *
 * The product of the ArrayDimensions when every length is known, otherwise
 * the length of the captured value; -1 when neither is known.
 */
int elementCount(const TwinNode &node)
{
    qint64 product = node.arrayDimensions.isEmpty() ? 0 : 1;
    for (const quint32 length : node.arrayDimensions)
        product = std::min<qint64>(product * length, std::numeric_limits<int>::max());
    if (product > 0)
        return int(product);
    if (!node.hasValue)
        return -1;
    if (node.value.typeId() == QMetaType::QVariantList
        || (node.value.typeId() == QMetaType::QVariantMap
            && node.value.toMap().contains(QStringLiteral("elements"))))
        return int(arrayElements(node.value).size());
    return -1;
}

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
