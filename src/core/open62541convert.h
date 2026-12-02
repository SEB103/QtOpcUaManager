#ifndef OPEN62541CONVERT_H
#define OPEN62541CONVERT_H

#include <QOpcUaExpandedNodeId>
#include <QOpcUaReferenceDescription>
#include <QString>

#include <open62541/types.h>

/**
 * Conversions between open62541 types and Qt OPC UA value types, producing the
 * same strings as the Qt OPC UA open62541 backend.
 */
namespace Open62541Convert {

/** Returns \a id in Qt's NodeId string format, e.g. "ns=0;i=47"; empty for an unknown kind. */
QString toQtNodeId(const UA_NodeId &id);

/**
 * Parses the Qt NodeId string \a id into \a out; returns false when \a id cannot
 * be parsed. On success the caller owns \a out and clears it.
 */
bool fromQtNodeId(const QString &id, UA_NodeId *out);

/** Returns \a id as a Qt expanded NodeId (namespace URI and server index kept). */
QOpcUaExpandedNodeId toQtExpandedNodeId(const UA_ExpandedNodeId &id);

/** Returns \a reference as a Qt reference description with all fields converted. */
QOpcUaReferenceDescription toQtReference(const UA_ReferenceDescription &reference);

/** Returns the UTF-8 \a string as a QString. */
QString toQString(const UA_String &string);

} // namespace Open62541Convert

#endif // OPEN62541CONVERT_H
