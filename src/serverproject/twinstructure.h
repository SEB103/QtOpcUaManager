#ifndef TWINSTRUCTURE_H
#define TWINSTRUCTURE_H

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QString>
#include <QVariant>

#include "twinmodel.h"

namespace Twin {

/** One member of a structure body, in declaration order. */
struct Field
{
    /** BrowseName of the member. */
    QString name;
    /** Built-in type of the member (or of its elements): "Int16", "String", ..., "Structure", "Enumeration". */
    QString builtIn;
    /** Bytes of an enumeration member in the body (1, 2 or 4). */
    int width = 0;
    /** -1 scalar, 1 array of any dimension (Int32 total length + elements). */
    int valueRank = -1;
    /** DataType of a nested structure (or of its elements). */
    QString nestedTypeId;
    /** Elements of an array member (ArrayDimensions or captured length); -1 for scalars. */
    int elementCount = -1;
    /** Length of each dimension of a multi-dimensional array member; empty otherwise. */
    QList<quint32> arrayDimensions;
};

/** How a structure DataType is laid out in an ExtensionObject body. */
struct Layout
{
    /** The structure DataType. */
    QString dataTypeId;
    /** Encoding id written into ExtensionObjects of this type. */
    QString encodingId;
    /** Members in declaration order. */
    QList<Field> fields;
    /** Whether bodies of the type can be encoded and decoded (also when nested in another type). */
    bool encodable = false;
    /** Whether the twin serves the structure whole (read and write as one body). */
    bool wholeReadable = false;
    /** Whether the layout reproduced a body captured from the server. */
    bool verified = false;
    /** Values of the captured body that differ from the captured members (changed in between). */
    int changedValues = 0;
    /** Why the type is served by field only; empty when wholeReadable. */
    QString reason;
};

/**
 * Derives the layout of every structure DataType of \a model from the members
 * of its instances (in browse order) and verifies it against the captured
 * probe bodies.
 */
QHash<QString, Layout> deriveLayouts(const TwinModel &model);

/**
 * Returns the values of the members of the structure instance \a nodeId of
 * type \a typeId as captured in \a model: one entry per field, nested
 * structures and arrays as QVariantList. \a ok is false when a value is missing.
 */
QVariantList instanceValues(const TwinModel &model, const QHash<QString, Layout> &layouts,
                            const QString &typeId, const QString &nodeId, bool *ok);

/** Returns the body of a \a typeId structure with \a fieldValues; \a ok is false on a value that does not fit. */
QByteArray encode(const QString &typeId, const QHash<QString, Layout> &layouts,
                  const QVariantList &fieldValues, bool *ok);

/** Returns the field values of the \a typeId \a body; \a ok is false when the body does not match the layout. */
QVariantList decode(const QString &typeId, const QHash<QString, Layout> &layouts,
                    const QByteArray &body, bool *ok);

/**
 * Returns the number of elements of the array variable \a node: the product of
 * its ArrayDimensions or the captured length; -1 when neither is known.
 */
int elementCount(const TwinNode &node);

/** Returns the member nodes of the instance \a nodeId in declaration order (variables, no properties). */
QList<qsizetype> memberIndices(const TwinModel &model, const QString &nodeId);

} // namespace Twin

#endif // TWINSTRUCTURE_H
