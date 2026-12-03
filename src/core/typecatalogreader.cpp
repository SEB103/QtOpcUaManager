#include "typecatalogreader.h"

#include <QJsonArray>
#include <QOpcUaBrowseRequest>
#include <QOpcUaClient>
#include <QOpcUaEnumDefinition>
#include <QOpcUaEnumField>
#include <QOpcUaLocalizedText>
#include <QOpcUaNode>
#include <QOpcUaQualifiedName>
#include <QOpcUaReferenceDescription>
#include <QOpcUaStructureDefinition>
#include <QOpcUaStructureField>
#include <QTimer>
#include <QtOpcUa/qopcuatype.h>

/*!
    \class TypeCatalogReader
    \inmodule OpcUaManager
    \brief Describes the types referenced by a captured address space.

    A static twin of a server must recreate the ReferenceTypes, ObjectTypes,
    VariableTypes and DataTypes its nodes reference outside namespace 0 (for
    example the PLCopen reference types and the function block types of a
    CODESYS project). For each type the reader reads BrowseName, DisplayName,
    NodeClass, IsAbstract, InverseName, Symmetric and DataTypeDefinition,
    browses its supertype (inverse HasSubtype) and its Default Binary encoding
    (HasEncoding). Supertypes outside namespace 0 are described too. Only Read
    and Browse are used; a few types are read at a time, and after kTimeoutMs
    the reader reports what it has.
*/

namespace {

/*!
 * \internal
 * \brief Types read at the same time.
 */
constexpr int kConcurrentTypes = 4;

/*!
 * \internal
 * \brief Time in milliseconds without any answer after which the reader reports what it has.
 */
constexpr int kTimeoutMs = 30000;

/*!
 * \internal
 * \brief Returns whether \a nodeId lies in namespace 0, which every server provides.
 * \param nodeId NodeId string in Qt's format.
 */
bool isNamespaceZero(const QString &nodeId)
{
    return nodeId.startsWith(QLatin1String("ns=0;")) || nodeId.startsWith(QLatin1String("i="));
}

/*!
 * \internal
 * \brief Returns \a definition as the JSON written into the type catalog.
 * \param definition Value of a DataTypeDefinition attribute.
 *
 * Returns an empty object for a value that is neither a structure nor an
 * enumeration definition.
 */
QJsonObject definitionJson(const QVariant &definition)
{
    if (definition.canConvert<QOpcUaStructureDefinition>()) {
        const auto structure = definition.value<QOpcUaStructureDefinition>();
        QJsonArray fields;
        for (const QOpcUaStructureField &field : structure.fields()) {
            QJsonArray dimensions;
            for (const quint32 length : field.arrayDimensions())
                dimensions.append(double(length));
            fields.append(QJsonObject{{QStringLiteral("name"), field.name()},
                                      {QStringLiteral("dataType"), field.dataType()},
                                      {QStringLiteral("valueRank"), field.valueRank()},
                                      {QStringLiteral("arrayDimensions"), dimensions},
                                      {QStringLiteral("maxStringLength"),
                                       double(field.maxStringLength())},
                                      {QStringLiteral("isOptional"), field.isOptional()}});
        }
        const char *kind = "Structure";
        if (structure.structureType()
            == QOpcUaStructureDefinition::StructureType::StructureWithOptionalFields)
            kind = "StructureWithOptionalFields";
        else if (structure.structureType() == QOpcUaStructureDefinition::StructureType::Union)
            kind = "Union";
        return {{QStringLiteral("structureType"), QLatin1String(kind)},
                {QStringLiteral("baseDataType"), structure.baseDataType()},
                {QStringLiteral("defaultEncodingId"), structure.defaultEncodingId()},
                {QStringLiteral("fields"), fields}};
    }
    if (definition.canConvert<QOpcUaEnumDefinition>()) {
        QJsonArray fields;
        for (const QOpcUaEnumField &field : definition.value<QOpcUaEnumDefinition>().fields()) {
            fields.append(QJsonObject{{QStringLiteral("value"), QString::number(field.value())},
                                      {QStringLiteral("name"), field.name()},
                                      {QStringLiteral("displayName"), field.displayName().text()}});
        }
        return {{QStringLiteral("fields"), fields}};
    }
    return {};
}

} // namespace

/*!
 * \brief Creates a reader for \a typeIds.
 * \param client Connected client; must live in the calling thread.
 * \param typeIds Types to describe; namespace 0 and duplicate ids are skipped.
 * \param parent Owning QObject.
 */
TypeCatalogReader::TypeCatalogReader(QOpcUaClient *client, const QStringList &typeIds,
                                     QObject *parent)
    : QObject(parent)
    , m_client(client)
{
    for (const QString &typeId : typeIds)
        enqueue(typeId);
}

/*!
 * \brief Starts reading the queued types.
 */
void TypeCatalogReader::start()
{
    if (!m_client) {
        finish();
        return;
    }
    // An idle timeout, restarted by every answer: a large catalog on a slow
    // server may take long, a server that stops answering may not.
    m_idle = new QTimer(this);
    m_idle->setSingleShot(true);
    connect(m_idle, &QTimer::timeout, this, [this]() { finish(); });
    m_idle->start(kTimeoutMs);
    pump();
}

/*!
 * \brief Returns the described types in first-request order.
 */
QList<TypeCatalogEntry> TypeCatalogReader::entries() const
{
    QList<TypeCatalogEntry> result;
    for (const QString &typeId : m_order) {
        const auto it = m_entries.constFind(typeId);
        // A type whose attributes never arrived describes nothing.
        if (it != m_entries.constEnd() && m_described.contains(typeId))
            result.append(it.value());
    }
    return result;
}

/*!
 * \internal
 * \brief Queues \a typeId unless it is empty, in namespace 0 or already known.
 * \param typeId NodeId of a type.
 */
void TypeCatalogReader::enqueue(const QString &typeId)
{
    if (typeId.isEmpty() || isNamespaceZero(typeId) || m_known.contains(typeId))
        return;
    m_known.insert(typeId);
    m_order.append(typeId);
    m_queue.append(typeId);
}

/*!
 * \internal
 * \brief Starts queued types up to kConcurrentTypes; finishes when nothing is left.
 */
void TypeCatalogReader::pump()
{
    if (m_finished)
        return;
    while (m_pending.size() < kConcurrentTypes && !m_queue.isEmpty())
        startType(m_queue.takeFirst());
    if (m_pending.isEmpty() && m_queue.isEmpty())
        finish();
}

/*!
 * \internal
 * \brief Reads the attributes of \a typeId and browses its supertype and encoding.
 * \param typeId NodeId of the type.
 */
void TypeCatalogReader::startType(const QString &typeId)
{
    QOpcUaNode *node = m_client->node(typeId);
    if (!node)
        return;
    node->setParent(this);
    TypeCatalogEntry &entry = m_entries[typeId];
    entry.nodeId = typeId;
    m_pending.insert(typeId, Pending{node, 3});

    connect(node, &QOpcUaNode::attributeRead, this,
            [this, typeId, node](QOpcUa::NodeAttributes) {
                TypeCatalogEntry &entry = m_entries[typeId];
                const auto good = [node](QOpcUa::NodeAttribute attribute) {
                    return node->attributeError(attribute) == QOpcUa::UaStatusCode::Good;
                };
                if (good(QOpcUa::NodeAttribute::BrowseName)) {
                    const auto name = node->attribute(QOpcUa::NodeAttribute::BrowseName)
                                          .value<QOpcUaQualifiedName>();
                    entry.browseName = name.name();
                    entry.browseNameNamespace = name.namespaceIndex();
                }
                if (good(QOpcUa::NodeAttribute::DisplayName)) {
                    entry.displayName = node->attribute(QOpcUa::NodeAttribute::DisplayName)
                                            .value<QOpcUaLocalizedText>()
                                            .text();
                }
                if (good(QOpcUa::NodeAttribute::NodeClass)) {
                    entry.nodeClass = static_cast<int>(
                        node->attribute(QOpcUa::NodeAttribute::NodeClass).value<QOpcUa::NodeClass>());
                }
                if (entry.nodeClass != 0 && !entry.browseName.isEmpty())
                    m_described.insert(typeId);
                if (good(QOpcUa::NodeAttribute::IsAbstract))
                    entry.isAbstract = node->attribute(QOpcUa::NodeAttribute::IsAbstract).toBool();
                if (good(QOpcUa::NodeAttribute::InverseName)) {
                    entry.inverseName = node->attribute(QOpcUa::NodeAttribute::InverseName)
                                            .value<QOpcUaLocalizedText>()
                                            .text();
                }
                if (good(QOpcUa::NodeAttribute::Symmetric))
                    entry.symmetric = node->attribute(QOpcUa::NodeAttribute::Symmetric).toBool();
                if (entry.nodeClass == static_cast<int>(QOpcUa::NodeClass::DataType)) {
                    const QOpcUa::UaStatusCode status =
                        node->attributeError(QOpcUa::NodeAttribute::DataTypeDefinition);
                    entry.definitionStatus = quint32(status);
                    if (status == QOpcUa::UaStatusCode::Good)
                        entry.definition = definitionJson(
                            node->attribute(QOpcUa::NodeAttribute::DataTypeDefinition));
                }
                settleType(typeId);
            },
            Qt::SingleShotConnection);
    if (!node->readAttributes(QOpcUa::NodeAttribute::BrowseName | QOpcUa::NodeAttribute::DisplayName
                              | QOpcUa::NodeAttribute::NodeClass | QOpcUa::NodeAttribute::IsAbstract
                              | QOpcUa::NodeAttribute::InverseName
                              | QOpcUa::NodeAttribute::Symmetric
                              | QOpcUa::NodeAttribute::DataTypeDefinition))
        settleType(typeId);

    // Supertype and encoding are browsed through two protocol nodes, so each
    // answer is known by its sender.
    QOpcUaNode *encodingNode = m_client->node(typeId);
    connect(node, &QOpcUaNode::browseFinished, this,
            [this, typeId](const QList<QOpcUaReferenceDescription> &references,
                           QOpcUa::UaStatusCode status) {
                if (status == QOpcUa::UaStatusCode::Good && !references.isEmpty()) {
                    TypeCatalogEntry &entry = m_entries[typeId];
                    entry.superTypeId = references.first().targetNodeId().nodeId();
                    enqueue(entry.superTypeId);
                }
                settleType(typeId);
            },
            Qt::SingleShotConnection);
    if (encodingNode) {
        encodingNode->setParent(this);
        connect(encodingNode, &QOpcUaNode::browseFinished, this,
                [this, typeId, encodingNode](const QList<QOpcUaReferenceDescription> &references,
                                             QOpcUa::UaStatusCode status) {
                    encodingNode->deleteLater();
                    if (status == QOpcUa::UaStatusCode::Good) {
                        for (const QOpcUaReferenceDescription &reference : references) {
                            if (reference.browseName().name() == QLatin1String("Default Binary")) {
                                m_entries[typeId].binaryEncodingId =
                                    reference.targetNodeId().nodeId();
                                break;
                            }
                        }
                    }
                    settleType(typeId);
                },
                Qt::SingleShotConnection);
    }

    QOpcUaBrowseRequest superType;
    superType.setBrowseDirection(QOpcUaBrowseRequest::BrowseDirection::Inverse);
    superType.setReferenceTypeId(QOpcUa::ReferenceTypeId::HasSubtype);
    superType.setIncludeSubtypes(false);
    superType.setNodeClassMask(QOpcUa::NodeClass::ObjectType | QOpcUa::NodeClass::VariableType
                               | QOpcUa::NodeClass::ReferenceType | QOpcUa::NodeClass::DataType);
    QOpcUaBrowseRequest encoding;
    encoding.setBrowseDirection(QOpcUaBrowseRequest::BrowseDirection::Forward);
    encoding.setReferenceTypeId(QOpcUa::ReferenceTypeId::HasEncoding);
    encoding.setIncludeSubtypes(false);
    encoding.setNodeClassMask(QOpcUa::NodeClass::Object);
    if (!node->browse(superType))
        settleType(typeId);
    if (!encodingNode || !encodingNode->browse(encoding)) {
        if (encodingNode)
            encodingNode->deleteLater();
        settleType(typeId);
    }
}

/*!
 * \internal
 * \brief Counts one answered request of \a typeId; a type with all answers is done.
 * \param typeId NodeId of the type.
 */
void TypeCatalogReader::settleType(const QString &typeId)
{
    if (m_idle)
        m_idle->start(kTimeoutMs);
    auto it = m_pending.find(typeId);
    if (it == m_pending.end() || --it->open > 0)
        return;
    QOpcUaNode *node = it->node;
    m_pending.erase(it);
    node->deleteLater();
    pump();
}

/*!
 * \internal
 * \brief Emits finished() once; answers arriving later are ignored.
 */
void TypeCatalogReader::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    if (m_idle)
        m_idle->stop();
    for (const Pending &pending : std::as_const(m_pending))
        pending.node->disconnect(this);
    emit finished();
}
