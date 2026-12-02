#include "cloneattributes.h"

#include <QList>

/*!
    \namespace CloneAttributes
    \inmodule OpcUaManager
    \brief Records requested attribute reads of captured nodes and their outcomes.

    CloneBrowser marks every attribute it requests. A per-attribute result,
    Good or Bad, makes the outcome answered with its StatusCode; a request
    that fails as a whole (a service-level error, a request that could not be
    started) leaves it unanswered with the service status. An attribute that
    was never requested has no outcome. A snapshot writes a value member only
    for an attribute answered Good, so a missing answer is never written as if
    it were a real ValueRank, access level or value. A Good answer of 0 or an
    empty value is a real value.

    The CloneNode members keep their in-memory fallbacks (for example
    ValueRank -1), which the Server Studio clone builder relies on; readers
    that must tell real values from fallbacks consult the outcome.
*/

namespace {

/*!
 * \internal
 * \brief Returns whether \a status is a Bad StatusCode.
 */
bool isBad(quint32 status)
{
    return (status & 0x80000000u) != 0;
}

/*!
 * \internal
 * \brief Converts an ArrayDimensions attribute value \a value to a list.
 *
 * Qt OPC UA returns a one-element array as a scalar, so both forms are accepted.
 */
QList<quint32> toArrayDimensions(const QVariant &value)
{
    QList<quint32> dimensions;
    if (!value.isValid())
        return dimensions;
    if (value.typeId() == QMetaType::QVariantList) {
        const QVariantList list = value.toList();
        for (const QVariant &entry : list)
            dimensions.append(entry.toUInt());
    } else {
        dimensions.append(value.toUInt());
    }
    return dimensions;
}

/*!
 * \internal
 * \brief Returns the outcome of \a attribute of \a node, creating it when it does not exist.
 */
AttributeOutcome &outcomeFor(CloneNode &node, QOpcUa::NodeAttribute attribute)
{
    for (AttributeOutcome &entry : node.attributeOutcomes) {
        if (entry.attribute == attribute)
            return entry;
    }
    node.attributeOutcomes.append({attribute, false, 0});
    return node.attributeOutcomes.last();
}

} // namespace

/*!
    \brief Records that \a attribute of \a node was requested.
    \param node Captured node.
    \param attribute Requested attribute.

    A repeated request (for example a re-read after a split batch) resets the
    outcome to unanswered.
*/
void CloneAttributes::markRequested(CloneNode &node, QOpcUa::NodeAttribute attribute)
{
    AttributeOutcome &entry = outcomeFor(node, attribute);
    entry.answered = false;
    entry.status = 0;
}

/*!
    \brief Records that the request for \a attribute of \a node failed as a whole.
    \param node Captured node.
    \param attribute Requested attribute.
    \param serviceStatus Service-level StatusCode of the failed request.
*/
void CloneAttributes::markUnanswered(CloneNode &node, QOpcUa::NodeAttribute attribute,
                                     quint32 serviceStatus)
{
    AttributeOutcome &entry = outcomeFor(node, attribute);
    entry.answered = false;
    entry.status = serviceStatus;
}

/*!
    \brief Applies the answer for \a attribute to \a node.
    \param node Captured node.
    \param attribute Answered attribute.
    \param status StatusCode of the answer.
    \param value Value of a Good answer.
    \param sourceTimestamp Source timestamp of a Value answer.
    \param serverTimestamp Server timestamp of a Value answer.
    \return The error text "Attribute: StatusName" of a Bad answer, or an empty string.

    A Good answer updates the matching CloneNode member. A Bad answer leaves
    the member at its fallback and is appended to CloneNode::attributeErrors,
    except for ArrayDimensions, which many servers do not provide for
    scalars; its status is kept in the outcome only, as before the outcomes
    existed.
*/
QString CloneAttributes::applyResult(CloneNode &node, QOpcUa::NodeAttribute attribute,
                                     quint32 status, const QVariant &value,
                                     const QDateTime &sourceTimestamp,
                                     const QDateTime &serverTimestamp)
{
    node.attributesRead = true;
    AttributeOutcome &entry = outcomeFor(node, attribute);
    entry.answered = true;
    entry.status = status;

    if (attribute == QOpcUa::NodeAttribute::Value) {
        node.valueRead = true;
        node.valueStatus = status;
    }

    if (isBad(status)) {
        if (attribute == QOpcUa::NodeAttribute::ArrayDimensions)
            return {};
        const QString error = QStringLiteral("%1: %2").arg(
            attributeName(attribute), QOpcUa::statusToString(QOpcUa::UaStatusCode(status)));
        node.attributeErrors.append(error);
        return error;
    }

    switch (attribute) {
    case QOpcUa::NodeAttribute::Value:
        node.value = value;
        node.sourceTimestamp = sourceTimestamp;
        node.serverTimestamp = serverTimestamp;
        break;
    case QOpcUa::NodeAttribute::DataType:
        node.dataTypeId = value.toString();
        break;
    case QOpcUa::NodeAttribute::ValueRank:
        if (value.isValid())
            node.valueRank = value.toInt();
        break;
    case QOpcUa::NodeAttribute::ArrayDimensions:
        node.arrayDimensions = toArrayDimensions(value);
        break;
    case QOpcUa::NodeAttribute::AccessLevel:
        if (value.isValid())
            node.accessLevel = int(value.toUInt());
        break;
    case QOpcUa::NodeAttribute::UserAccessLevel:
        if (value.isValid())
            node.userAccessLevel = int(value.toUInt());
        break;
    default:
        break;
    }
    return {};
}

/*!
    \brief Returns the outcome of \a attribute of \a node, or nullptr when it was not requested.
    \param node Captured node.
    \param attribute Requested attribute.
*/
const AttributeOutcome *CloneAttributes::outcome(const CloneNode &node,
                                                 QOpcUa::NodeAttribute attribute)
{
    for (const AttributeOutcome &entry : node.attributeOutcomes) {
        if (entry.attribute == attribute)
            return &entry;
    }
    return nullptr;
}

/*!
    \brief Returns whether \a attribute of \a node was answered with a Good status.
    \param node Captured node.
    \param attribute Requested attribute.
*/
bool CloneAttributes::answeredGood(const CloneNode &node, QOpcUa::NodeAttribute attribute)
{
    const AttributeOutcome *entry = outcome(node, attribute);
    return entry && entry->answered && !isBad(entry->status);
}

/*!
    \brief Returns the name of \a attribute used in error texts and snapshots.
    \param attribute Node attribute, e.g. QOpcUa::NodeAttribute::ValueRank.
*/
QString CloneAttributes::attributeName(QOpcUa::NodeAttribute attribute)
{
    switch (attribute) {
    case QOpcUa::NodeAttribute::Value: return QStringLiteral("Value");
    case QOpcUa::NodeAttribute::DataType: return QStringLiteral("DataType");
    case QOpcUa::NodeAttribute::ValueRank: return QStringLiteral("ValueRank");
    case QOpcUa::NodeAttribute::ArrayDimensions: return QStringLiteral("ArrayDimensions");
    case QOpcUa::NodeAttribute::AccessLevel: return QStringLiteral("AccessLevel");
    case QOpcUa::NodeAttribute::UserAccessLevel: return QStringLiteral("UserAccessLevel");
    default: return QStringLiteral("Attribute");
    }
}
