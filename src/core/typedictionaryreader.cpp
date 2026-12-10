#include "typedictionaryreader.h"

#include <QOpcUaBrowseRequest>
#include <QOpcUaClient>
#include <QOpcUaLocalizedText>
#include <QOpcUaNode>
#include <QOpcUaQualifiedName>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QOpcUaReferenceDescription>
#include <QTimer>

#include <algorithm>
#include <utility>

#include "cloneattributes.h"

/*!
    \class TypeDictionaryReader
    \inmodule OpcUaManager
    \brief Captures the OPC Binary type dictionaries of a server.

    A server without DataTypeDefinitions, such as a CODESYS PLC, describes its
    structures in type dictionaries below the OPC Binary type system
    (\c{ns=0;i=93}): a ByteString with an XML schema, its properties and one
    description variable per structure, whose value is the name of the structure
    in the schema. The \e{Default Binary} encoding of a DataType names its
    description with a HasDescription reference. A static twin publishes all of
    it unchanged; the schema itself is not parsed here.

    The reader browses the dictionaries outside namespace 0, their children and
    the HasDescription references of the given encodings, a few at a time, then
    reads the attributes and values of the nodes found, whole nodes per request.
    The values are read even when the snapshot has none: they describe types.
    After kTimeoutMs without an answer it reports what it has.
*/

namespace {

/*!
 * \internal
 * \brief NodeId of the OPC Binary type system, the parent of the dictionaries.
 */
const QString kOpcBinary = QStringLiteral("ns=0;i=93");

/*!
 * \internal
 * \brief NodeId of the HasDescription reference type.
 */
const QString kHasDescription = QStringLiteral("ns=0;i=39");

/*!
 * \internal
 * \brief NodeId of the HierarchicalReferences reference type.
 */
const QString kHierarchical = QStringLiteral("ns=0;i=33");

/*!
 * \internal
 * \brief Browses sent at the same time.
 */
constexpr int kConcurrentBrowses = 4;

/*!
 * \internal
 * \brief Most attributes one Read asks for when the server sets no limit.
 */
constexpr quint32 kMaxReadItems = 500;

/*!
 * \internal
 * \brief Time in milliseconds without any answer after which the reader reports what it has.
 */
constexpr int kTimeoutMs = 30000;

/*!
 * \internal
 * \brief Attributes read of every node; its names and class come from the Browse.
 */
constexpr QOpcUa::NodeAttribute kAttributes[] = {
    QOpcUa::NodeAttribute::DataType,    QOpcUa::NodeAttribute::ValueRank,
    QOpcUa::NodeAttribute::ArrayDimensions, QOpcUa::NodeAttribute::AccessLevel,
    QOpcUa::NodeAttribute::UserAccessLevel, QOpcUa::NodeAttribute::Value,
};

} // namespace

/*!
 * \brief Creates a reader.
 * \param client Connected client; must live in the calling thread.
 * \param encodingIds Encodings of the captured DataTypes; empty ids are skipped.
 * \param maxNodesPerRead MaxNodesPerRead of the server; 0 for none.
 * \param parent Owning QObject.
 */
TypeDictionaryReader::TypeDictionaryReader(QOpcUaClient *client, const QStringList &encodingIds,
                                           quint32 maxNodesPerRead, QObject *parent)
    : QObject(parent)
    , m_client(client)
    , m_encodingIds(encodingIds)
{
    m_encodingIds.removeAll(QString());
    m_encodingIds.removeDuplicates();
    const quint32 items =
        maxNodesPerRead == 0 ? kMaxReadItems : std::min(maxNodesPerRead, kMaxReadItems);
    m_nodesPerRead = std::max(1, int(items / std::size(kAttributes)));
}

/*!
 * \brief Starts with the Browse for the dictionaries.
 */
void TypeDictionaryReader::start()
{
    if (!m_client) {
        finish();
        return;
    }
    // Restarted by every answer, like the idle timeout of TypeCatalogReader.
    m_idle = new QTimer(this);
    m_idle->setSingleShot(true);
    connect(m_idle, &QTimer::timeout, this, [this]() {
        m_errors += m_openBrowses + int(m_tasks.size());
        m_errors += int(std::count_if(m_nodes.cbegin(), m_nodes.cend(),
                                      [](const TypeDictionaryNode &entry) {
                                          return !entry.node.attributesRead;
                                      }));
        finish();
    });
    m_idle->start(kTimeoutMs);

    m_tasks.append({kOpcBinary, kHierarchical,
                    [this](const QList<QOpcUaReferenceDescription> &references) {
                        m_captured = true;
                        addNodes(kOpcBinary, references, true);
                    }});
    pump();
}

/*!
 * \internal
 * \brief Sends waiting Browses; starts the Reads once all are answered.
 */
void TypeDictionaryReader::pump()
{
    while (!m_finished && m_openBrowses < kConcurrentBrowses && !m_tasks.isEmpty())
        startBrowse(m_tasks.takeFirst());
    if (m_finished || m_reading || m_openBrowses > 0 || !m_tasks.isEmpty())
        return;
    m_reading = true;
    readNext();
}

/*!
 * \internal
 * \brief Sends the Browse of \a task.
 * \param task What to browse and who takes the references.
 */
void TypeDictionaryReader::startBrowse(const BrowseTask &task)
{
    QOpcUaNode *node = m_client->node(task.nodeId);
    if (!node) {
        ++m_errors;
        return;
    }
    node->setParent(this);
    connect(node, &QOpcUaNode::browseFinished, this,
            [this, node, found = task.found](const QList<QOpcUaReferenceDescription> &references,
                                             QOpcUa::UaStatusCode status) {
                node->deleteLater();
                if (m_finished)
                    return;
                m_idle->start(kTimeoutMs);
                --m_openBrowses;
                if (status == QOpcUa::UaStatusCode::Good)
                    found(references);
                else
                    ++m_errors;
                pump();
            },
            Qt::SingleShotConnection);
    QOpcUaBrowseRequest request;
    request.setBrowseDirection(QOpcUaBrowseRequest::BrowseDirection::Forward);
    request.setReferenceTypeId(task.referenceTypeId);
    request.setIncludeSubtypes(true);
    request.setNodeClassMask(QOpcUa::NodeClass::Variable);
    if (!node->browse(request)) {
        node->deleteLater();
        ++m_errors;
        return;
    }
    ++m_openBrowses;
}

/*!
 * \internal
 * \brief Stores the children \a references of \a parentId.
 * \param parentId NodeId of the browsed node.
 * \param references Variables found below it.
 * \param dictionaries Whether they are dictionaries: those of namespace 0, which
 * every server has, are skipped; of the others the children are browsed too.
 */
void TypeDictionaryReader::addNodes(const QString &parentId,
                                    const QList<QOpcUaReferenceDescription> &references,
                                    bool dictionaries)
{
    for (qsizetype i = 0; i < references.size(); ++i) {
        const QOpcUaReferenceDescription &reference = references.at(i);
        TypeDictionaryNode entry;
        CloneNode &node = entry.node;
        node.nodeId = reference.targetNodeId().nodeId();
        if (node.nodeId.startsWith(QLatin1String("ns=0;"))
            || node.nodeId.startsWith(QLatin1String("i=")) || m_index.contains(node.nodeId))
            continue;
        node.parentNodeId = parentId;
        node.browseName = reference.browseName().name();
        node.browseNameNamespace = reference.browseName().namespaceIndex();
        node.displayName = reference.displayName().text();
        node.nodeClass = static_cast<int>(reference.nodeClass());
        node.isVariable = true;
        node.referenceTypeId = reference.refTypeId();
        node.typeDefinitionId = reference.typeDefinition().nodeId();
        node.browseIndex = int(i);
        // The children of a description are not looked at.
        node.browseOutcome =
            dictionaries ? BrowseOutcome::Browsed : BrowseOutcome::LeafHeuristic;
        m_index.insert(node.nodeId, m_nodes.size());
        m_nodes.append(entry);
        if (!dictionaries)
            continue;
        m_tasks.append({node.nodeId, kHierarchical,
                        [this, dictionary = node.nodeId](
                            const QList<QOpcUaReferenceDescription> &children) {
                            addNodes(dictionary, children, false);
                        }});
    }
    if (!dictionaries || m_nodes.isEmpty())
        return;
    for (const QString &encodingId : std::as_const(m_encodingIds)) {
        m_tasks.append({encodingId, kHasDescription,
                        [this, encodingId](const QList<QOpcUaReferenceDescription> &targets) {
                            for (const QOpcUaReferenceDescription &target : targets)
                                m_descriptions.append({encodingId, target.targetNodeId().nodeId()});
                        }});
    }
}

/*!
 * \internal
 * \brief Reads the attributes of the next nodes; finishes when there are none left.
 *
 * The result signal of the client is shared; the answer is claimed by the set
 * of its node ids.
 */
void TypeDictionaryReader::readNext()
{
    disconnect(m_readConnection);
    if (m_finished || m_nextRead >= m_nodes.size()) {
        finish();
        return;
    }
    QList<QOpcUaReadItem> items;
    m_readIds.clear();
    for (int count = 0; count < m_nodesPerRead && m_nextRead < m_nodes.size(); ++count) {
        CloneNode &node = m_nodes[m_nextRead++].node;
        m_readIds.insert(node.nodeId);
        for (const QOpcUa::NodeAttribute attribute : kAttributes) {
            CloneAttributes::markRequested(node, attribute);
            items.append(QOpcUaReadItem(node.nodeId, attribute));
        }
    }
    m_readConnection = connect(
        m_client, &QOpcUaClient::readNodeAttributesFinished, this,
        [this](const QList<QOpcUaReadResult> &results, QOpcUa::UaStatusCode status) {
            QSet<QString> answered;
            for (const QOpcUaReadResult &result : results)
                answered.insert(result.nodeId());
            if (answered != m_readIds)
                return;
            m_idle->start(kTimeoutMs);
            const bool good = status == QOpcUa::UaStatusCode::Good;
            for (const QOpcUaReadResult &result : results) {
                CloneNode &node = m_nodes[m_index.value(result.nodeId())].node;
                if (!good) {
                    CloneAttributes::markUnanswered(node, result.attribute(), quint32(status));
                    continue;
                }
                const QString error = CloneAttributes::applyResult(
                    node, result.attribute(), quint32(result.statusCode()), result.value(),
                    result.sourceTimestamp(), result.serverTimestamp());
                if (!error.isEmpty())
                    ++m_errors;
            }
            if (!good)
                m_errors += int(m_readIds.size());
            readNext();
        });
    if (!m_client->readNodeAttributes(items)) {
        m_errors += int(m_readIds.size());
        readNext();
    }
}

/*!
 * \internal
 * \brief Assigns the descriptions and emits finished() once; later answers are ignored.
 */
void TypeDictionaryReader::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    disconnect(m_readConnection);
    if (m_idle)
        m_idle->stop();
    for (TypeDictionaryNode &entry : m_nodes)
        entry.node.resolvedDataType = DataTypeIds::resolveLocally(entry.node.dataTypeId);
    for (const auto &[encodingId, descriptionId] : std::as_const(m_descriptions)) {
        const auto it = m_index.constFind(descriptionId);
        if (it != m_index.constEnd())
            m_nodes[it.value()].descriptionOf.append(encodingId);
    }
    emit finished();
}
