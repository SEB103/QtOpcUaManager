#include "open62541convert.h"

#include <QByteArray>
#include <QOpcUaLocalizedText>
#include <QOpcUaQualifiedName>
#include <QUuid>
#include <QtOpcUa/qopcuatype.h>

#include <cstring>

/*!
 * \namespace Open62541Convert
 * \inmodule OpcUaManager
 * \brief Converts open62541 values to the Qt OPC UA value types used by the traversal.
 *
 * NodeId strings are built with Qt's own helpers (QOpcUa::nodeIdFromInteger(),
 * nodeIdFromString(), nodeIdFromGuid(), nodeIdFromByteString()), so a node
 * browsed through the direct open62541 session gets exactly the string the Qt
 * OPC UA backend would have produced. Snapshots, clone projects and diffs
 * compare these strings.
 */

namespace Open62541Convert {

/*!
 * \brief Returns \a id in Qt's NodeId string format.
 * \param id The open62541 NodeId.
 *
 * Returns an empty string for an identifier kind Qt does not know either.
 */
QString toQtNodeId(const UA_NodeId &id)
{
    switch (id.identifierType) {
    case UA_NODEIDTYPE_NUMERIC:
        return QOpcUa::nodeIdFromInteger(id.namespaceIndex, id.identifier.numeric);
    case UA_NODEIDTYPE_STRING:
        return QOpcUa::nodeIdFromString(id.namespaceIndex, toQString(id.identifier.string));
    case UA_NODEIDTYPE_GUID: {
        const UA_Guid &guid = id.identifier.guid;
        const QUuid uuid(guid.data1, guid.data2, guid.data3, guid.data4[0], guid.data4[1],
                         guid.data4[2], guid.data4[3], guid.data4[4], guid.data4[5],
                         guid.data4[6], guid.data4[7]);
        return QOpcUa::nodeIdFromGuid(id.namespaceIndex, uuid);
    }
    case UA_NODEIDTYPE_BYTESTRING:
        return QOpcUa::nodeIdFromByteString(
            id.namespaceIndex,
            QByteArray(reinterpret_cast<const char *>(id.identifier.byteString.data),
                       qsizetype(id.identifier.byteString.length)));
    }
    return {};
}

/*!
 * \brief Parses the Qt NodeId string \a id into \a out.
 * \param id NodeId string, e.g. "ns=4;s=|var|PLC.App.X" or "i=85" (namespace 0).
 * \param out Receives the NodeId; owned and cleared by the caller on success.
 *
 * Unlike QOpcUa::nodeIdStringSplit(), a string identifier may itself contain
 * ';': only the first "ns=<index>;" prefix is taken as the namespace.
 * Returns false and leaves \a out untouched when \a id cannot be parsed.
 */
bool fromQtNodeId(const QString &id, UA_NodeId *out)
{
    quint16 namespaceIndex = 0;
    QStringView rest(id);
    if (rest.startsWith(u"ns=")) {
        const qsizetype separator = rest.indexOf(u';');
        if (separator < 0)
            return false;
        bool ok = false;
        const uint ns = rest.mid(3, separator - 3).toUInt(&ok);
        if (!ok || ns > 0xFFFF)
            return false;
        namespaceIndex = quint16(ns);
        rest = rest.mid(separator + 1);
    }
    if (rest.size() < 3 || rest.at(1) != u'=')
        return false;
    const QStringView identifier = rest.mid(2);

    switch (rest.at(0).unicode()) {
    case 'i': {
        bool ok = false;
        const uint numeric = identifier.toUInt(&ok);
        if (!ok)
            return false;
        *out = UA_NODEID_NUMERIC(namespaceIndex, numeric);
        return true;
    }
    case 's': {
        const QByteArray utf8 = identifier.toUtf8();
        UA_NodeId_init(out);
        out->namespaceIndex = namespaceIndex;
        out->identifierType = UA_NODEIDTYPE_STRING;
        if (UA_ByteString_allocBuffer(&out->identifier.string, size_t(utf8.size()))
            != UA_STATUSCODE_GOOD)
            return false;
        std::memcpy(out->identifier.string.data, utf8.constData(), size_t(utf8.size()));
        return true;
    }
    case 'g': {
        const QUuid uuid(identifier);
        if (uuid.isNull())
            return false;
        UA_Guid guid;
        guid.data1 = uuid.data1;
        guid.data2 = uuid.data2;
        guid.data3 = uuid.data3;
        for (int i = 0; i < 8; ++i)
            guid.data4[i] = uuid.data4[i];
        *out = UA_NODEID_GUID(namespaceIndex, guid);
        return true;
    }
    case 'b': {
        const QByteArray bytes = QByteArray::fromBase64(identifier.toLatin1());
        UA_NodeId_init(out);
        out->namespaceIndex = namespaceIndex;
        out->identifierType = UA_NODEIDTYPE_BYTESTRING;
        if (UA_ByteString_allocBuffer(&out->identifier.byteString, size_t(bytes.size()))
            != UA_STATUSCODE_GOOD)
            return false;
        if (!bytes.isEmpty())
            std::memcpy(out->identifier.byteString.data, bytes.constData(), size_t(bytes.size()));
        return true;
    }
    default:
        return false;
    }
}

/*!
 * \brief Returns \a id as a Qt expanded NodeId.
 * \param id The open62541 expanded NodeId.
 */
QOpcUaExpandedNodeId toQtExpandedNodeId(const UA_ExpandedNodeId &id)
{
    QOpcUaExpandedNodeId result;
    result.setServerIndex(id.serverIndex);
    result.setNodeId(toQtNodeId(id.nodeId));
    result.setNamespaceUri(toQString(id.namespaceUri));
    return result;
}

/*!
 * \brief Returns \a reference as a Qt reference description.
 * \param reference The open62541 reference description of a Browse result.
 *
 * Mirrors the field conversion of the Qt OPC UA open62541 backend.
 */
QOpcUaReferenceDescription toQtReference(const UA_ReferenceDescription &reference)
{
    QOpcUaReferenceDescription result;
    result.setTargetNodeId(toQtExpandedNodeId(reference.nodeId));
    result.setTypeDefinition(toQtExpandedNodeId(reference.typeDefinition));
    result.setRefTypeId(toQtNodeId(reference.referenceTypeId));
    result.setNodeClass(static_cast<QOpcUa::NodeClass>(reference.nodeClass));
    result.setBrowseName(QOpcUaQualifiedName(reference.browseName.namespaceIndex,
                                             toQString(reference.browseName.name)));
    result.setDisplayName(QOpcUaLocalizedText(toQString(reference.displayName.locale),
                                              toQString(reference.displayName.text)));
    result.setIsForwardReference(reference.isForward);
    return result;
}

/*!
 * \brief Returns the UTF-8 \a string as a QString.
 * \param string The open62541 string; may be empty or null.
 */
QString toQString(const UA_String &string)
{
    return QString::fromUtf8(reinterpret_cast<const char *>(string.data),
                             qsizetype(string.length));
}

} // namespace Open62541Convert
