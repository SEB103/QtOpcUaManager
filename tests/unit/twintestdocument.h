#ifndef TWINTESTDOCUMENT_H
#define TWINTESTDOCUMENT_H

// Builds small synthetic snapshot documents for the twin unit tests.

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace TwinTest {

/** A snapshot document with \a nodes and \a dataTypes and the usual header. */
inline QJsonObject document(const QJsonArray &nodes, const QJsonArray &dataTypes = {},
                            bool includeValues = true)
{
    return {
        {QStringLiteral("format"), QStringLiteral("opcuamanager.addressspace-snapshot")},
        {QStringLiteral("formatVersion"), 2},
        {QStringLiteral("namespaces"),
         QJsonArray{QJsonObject{{QStringLiteral("index"), 0},
                                {QStringLiteral("uri"), QStringLiteral("http://opcfoundation.org/UA/")}},
                    QJsonObject{{QStringLiteral("index"), 1},
                                {QStringLiteral("uri"), QStringLiteral("urn:test:app")}},
                    QJsonObject{{QStringLiteral("index"), 2},
                                {QStringLiteral("uri"), QStringLiteral("urn:test:vars")}}}},
        {QStringLiteral("scope"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("Node")},
                     {QStringLiteral("rootNodeId"), QStringLiteral("ns=2;s=Root")},
                     {QStringLiteral("includeValues"), includeValues}}},
        {QStringLiteral("completion"),
         QJsonObject{{QStringLiteral("complete"), true}, {QStringLiteral("reasons"), QJsonArray()}}},
        {QStringLiteral("server"),
         QJsonObject{{QStringLiteral("applicationUri"), QStringLiteral("urn:test:app")}}},
        {QStringLiteral("dataTypes"), dataTypes},
        {QStringLiteral("nodes"), nodes},
    };
}

/** A DataType entry with \a builtInBase, \a superTypes and an optional probe. */
inline QJsonObject dataType(const QString &nodeId, const QString &name, const QString &builtInBase,
                            const QJsonArray &superTypes = {}, const QString &probeNodeId = {},
                            const QString &encodingId = {})
{
    QJsonObject type{{QStringLiteral("nodeId"), nodeId},
                     {QStringLiteral("name"), name},
                     {QStringLiteral("builtInBase"), builtInBase},
                     {QStringLiteral("superTypes"), superTypes}};
    if (!probeNodeId.isEmpty()) {
        type.insert(QStringLiteral("valueProbe"),
                    QJsonObject{{QStringLiteral("nodeId"), probeNodeId},
                                {QStringLiteral("encodingTypeId"), encodingId}});
    }
    return type;
}

/**
 * A variable node \a nodeId below \a parent with \a dataTypeId, a JSON \a value
 * object and, for arrays, \a valueRank and \a arrayDimensions.
 */
inline QJsonObject variable(const QString &nodeId, const QString &parent, const QString &name,
                            const QString &dataTypeId, int browseIndex, const QJsonObject &value,
                            int valueRank = -1, const QJsonArray &arrayDimensions = {})
{
    QJsonObject node{
        {QStringLiteral("nodeId"), nodeId},
        {QStringLiteral("browseName"),
         QJsonObject{{QStringLiteral("namespaceIndex"), 2}, {QStringLiteral("name"), name}}},
        {QStringLiteral("displayName"), name},
        {QStringLiteral("nodeClass"), QStringLiteral("Variable")},
        {QStringLiteral("referenceTypeId"), QStringLiteral("ns=0;i=47")},
        {QStringLiteral("typeDefinition"), QStringLiteral("ns=0;i=63")},
        {QStringLiteral("variable"),
         QJsonObject{{QStringLiteral("dataType"), QJsonObject{{QStringLiteral("nodeId"), dataTypeId}}},
                     {QStringLiteral("valueRank"), valueRank},
                     {QStringLiteral("accessLevel"),
                      QJsonArray{QStringLiteral("CurrentRead"), QStringLiteral("CurrentWrite")}},
                     {QStringLiteral("userAccessLevel"), QJsonArray{QStringLiteral("CurrentRead")}},
                     {QStringLiteral("value"), value}}}};
    if (!arrayDimensions.isEmpty()) {
        QJsonObject attributes = node.value(QStringLiteral("variable")).toObject();
        attributes.insert(QStringLiteral("arrayDimensions"), arrayDimensions);
        node.insert(QStringLiteral("variable"), attributes);
    }
    if (!parent.isEmpty())
        node.insert(QStringLiteral("parentNodeId"), parent);
    if (browseIndex >= 0)
        node.insert(QStringLiteral("browseIndex"), browseIndex);
    return node;
}

/** A snapshot value object with \a data received as \a variantType. */
inline QJsonObject value(const QJsonValue &data, const QString &variantType)
{
    return {{QStringLiteral("data"), data},
            {QStringLiteral("variantType"), variantType},
            {QStringLiteral("status"), QStringLiteral("Good")}};
}

/** An ExtensionObject value with the Base64 \a body and \a encodingId. */
inline QJsonObject body(const QByteArray &bytes, const QString &encodingId)
{
    return value(QJsonObject{{QStringLiteral("body"), QString::fromLatin1(bytes.toBase64())},
                             {QStringLiteral("encoding"), QStringLiteral("ByteString")},
                             {QStringLiteral("encodingTypeId"), encodingId}},
                 QStringLiteral("ExtensionObject"));
}

} // namespace TwinTest

#endif // TWINTESTDOCUMENT_H
