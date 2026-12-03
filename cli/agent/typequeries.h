#ifndef AGENT_TYPEQUERIES_H
#define AGENT_TYPEQUERIES_H

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QString>

#include "serverproject/twinmodel.h"
#include "serverproject/twinstructure.h"

namespace Agent {

/**
 * Returns the NodeId of the type \a ref names, or an empty string with \a error.
 * \a ref is a NodeId, an "nsu=<uri>;<id>" form, an exact type name or a
 * dotted CODESYS name ("Application.ST_HMI_Button" or just "ST_HMI_Button").
 * A name that fits several types is an error listing their NodeIds.
 */
QString resolveType(const Twin::TwinModel &model, const QString &ref, QString *error);

/**
 * Returns what the model knows about the type \a typeId: names, supertypes,
 * the published definition and enumeration values, the derived structure
 * fields and layout, and the instances in the model.
 */
QJsonObject describeType(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                         const QString &typeId);

/**
 * Returns the fields of the \a typeId structure \a body as JSON: nested
 * structures as objects, arrays as arrays, enumerations as integers (plus
 * "<field>@name" when the enumeration's names are known). \a ok is false when
 * the body does not match the layout.
 */
QJsonObject decodeStructure(const Twin::TwinModel &model, const QHash<QString, Twin::Layout> &layouts,
                            const QString &typeId, const QByteArray &body, bool *ok);

} // namespace Agent

#endif // AGENT_TYPEQUERIES_H
