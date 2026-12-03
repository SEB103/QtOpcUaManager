#ifndef TWINVALUES_H
#define TWINVALUES_H

#include <QString>
#include <QVariant>

#include <open62541/types.h>

/** Conversions between twin-model values (QVariant) and open62541 variants. */
namespace TwinValues {

/**
 * Fills \a out with the snapshot value \a value received as \a variantType
 * (scalars, arrays, multi-dimensional arrays, ExtensionObject bodies); returns
 * false for a type the twin cannot serve.
 */
bool toVariant(const QVariant &value, const QString &variantType, UA_Variant *out);

/**
 * Returns the value of \a variant as the structure codec expects it: integers
 * as qint64/quint64, floating values as double, strings as QString, arrays as
 * QVariantList; an invalid QVariant for an empty variant.
 */
QVariant fromVariant(const UA_Variant &variant);

/**
 * Fills \a out with a structure member value decoded by the codec: \a builtIn
 * is the member's built-in type ("Enumeration" is written as Int32), \a
 * valueRank 1 for a one-dimensional array.
 */
bool fieldToVariant(const QString &builtIn, int valueRank, const QVariant &value, UA_Variant *out);

/** Parses the Qt-format NodeId \a text (i, s, g, b; "ns=" optional) into \a out. */
bool parseNodeId(const QString &text, UA_NodeId *out);

} // namespace TwinValues

#endif // TWINVALUES_H
