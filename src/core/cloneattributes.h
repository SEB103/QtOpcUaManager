#ifndef CLONEATTRIBUTES_H
#define CLONEATTRIBUTES_H

#include <QDateTime>
#include <QString>
#include <QVariant>

#include <QtOpcUa/qopcuatype.h>

#include "clonebrowser.h"

/**
 * Records requested attribute reads of captured nodes and their outcomes, so a
 * missing answer is never mistaken for a real value.
 */
namespace CloneAttributes {

/** Records that \a attribute of \a node was requested. */
void markRequested(CloneNode &node, QOpcUa::NodeAttribute attribute);

/** Records that the request for \a attribute of \a node failed as a whole with \a serviceStatus. */
void markUnanswered(CloneNode &node, QOpcUa::NodeAttribute attribute, quint32 serviceStatus);

/**
 * Applies the answer \a status / \a value for \a attribute to \a node and
 * returns the error text ("Attribute: StatusName") of a Bad answer, or an
 * empty string.
 */
QString applyResult(CloneNode &node, QOpcUa::NodeAttribute attribute, quint32 status,
                    const QVariant &value, const QDateTime &sourceTimestamp,
                    const QDateTime &serverTimestamp);

/** Returns the outcome of \a attribute of \a node, or nullptr when it was not requested. */
const AttributeOutcome *outcome(const CloneNode &node, QOpcUa::NodeAttribute attribute);

/** Returns whether \a attribute of \a node was answered with a Good status. */
bool answeredGood(const CloneNode &node, QOpcUa::NodeAttribute attribute);

/** Returns the name of \a attribute used in error texts and snapshots, e.g. "ValueRank". */
QString attributeName(QOpcUa::NodeAttribute attribute);

} // namespace CloneAttributes

#endif // CLONEATTRIBUTES_H
