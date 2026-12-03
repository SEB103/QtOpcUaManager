#include "twinfactsreader.h"

#include <QLoggingCategory>
#include <QOpcUaBrowseRequest>
#include <QOpcUaClient>
#include <QOpcUaLocalizedText>
#include <QOpcUaNode>
#include <QOpcUaQualifiedName>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QOpcUaReferenceDescription>
#include <QSet>
#include <QTimer>
#include <QtOpcUa/qopcuatype.h>

#include <algorithm>

Q_LOGGING_CATEGORY(lcTwinFacts, "opcua.clone.facts", QtInfoMsg)

/*!
    \class TwinFactsReader
    \inmodule OpcUaManager
    \brief Reads the ancestors of a snapshot root and the server's operation limits.

    A static twin of a server needs, besides the captured nodes, the path that
    leads to them from the Objects folder (so clients that resolve browse paths
    find the nodes) and the limits the server enforces (so a client that sends
    too many nodes per request fails on the twin as it does on the server).

    The ancestors are found with inverse Browse requests (HierarchicalReferences
    with subtypes) from the root upwards until the Objects folder, taking the
    first parent of each step; the root's own TypeDefinition is browsed forward.
    The limits are one batched Value read. Only Read and Browse are used. The
    whole reader gives up after kTimeoutMs and reports what it has.
*/

namespace {

/*!
 * \internal
 * \brief NodeId of the Objects folder, where the ancestor search ends.
 */
const QString kObjectsFolder = QStringLiteral("ns=0;i=85");

/*!
 * \internal
 * \brief Most inverse Browse steps from the root to the Objects folder.
 */
constexpr int kMaxSteps = 32;

/*!
 * \internal
 * \brief Time in milliseconds after which the reader reports what it has.
 */
constexpr int kTimeoutMs = 10000;

/*!
 * \internal
 * \brief A server variable read for the twin: NodeId, BrowseName and group.
 */
struct LimitVariable
{
    const char *nodeId;        //!< NodeId of the variable.
    const char *name;          //!< Its BrowseName.
    bool operationLimit;       //!< OperationLimits (true) or ServerCapabilities (false).
};

/*!
 * \internal
 * \brief The OperationLimits and ServerCapabilities variables of namespace 0.
 */
constexpr LimitVariable kLimitVariables[] = {
    {"ns=0;i=11705", "MaxNodesPerRead", true},
    {"ns=0;i=12165", "MaxNodesPerHistoryReadData", true},
    {"ns=0;i=12166", "MaxNodesPerHistoryReadEvents", true},
    {"ns=0;i=11707", "MaxNodesPerWrite", true},
    {"ns=0;i=12167", "MaxNodesPerHistoryUpdateData", true},
    {"ns=0;i=12168", "MaxNodesPerHistoryUpdateEvents", true},
    {"ns=0;i=11709", "MaxNodesPerMethodCall", true},
    {"ns=0;i=11710", "MaxNodesPerBrowse", true},
    {"ns=0;i=11711", "MaxNodesPerRegisterNodes", true},
    {"ns=0;i=11712", "MaxNodesPerTranslateBrowsePathsToNodeIds", true},
    {"ns=0;i=11713", "MaxNodesPerNodeManagement", true},
    {"ns=0;i=11714", "MaxMonitoredItemsPerCall", true},
    {"ns=0;i=2735", "MaxBrowseContinuationPoints", false},
    {"ns=0;i=2736", "MaxQueryContinuationPoints", false},
    {"ns=0;i=2737", "MaxHistoryContinuationPoints", false},
    {"ns=0;i=11702", "MaxArrayLength", false},
    {"ns=0;i=11703", "MaxStringLength", false},
    {"ns=0;i=12911", "MaxByteStringLength", false},
};

} // namespace

/*!
 * \brief Creates a reader for the root \a rootNodeId.
 * \param client Connected client; must live in the calling thread.
 * \param rootNodeId Snapshot root whose ancestors are searched.
 * \param parent Owning QObject.
 */
TwinFactsReader::TwinFactsReader(QOpcUaClient *client, const QString &rootNodeId,
                                 QObject *parent)
    : QObject(parent)
    , m_client(client)
    , m_rootNodeId(rootNodeId)
{
}

/*!
 * \brief Starts the limits read and the ancestor search.
 *
 * A root that is the Objects folder itself has no ancestors.
 */
void TwinFactsReader::start()
{
    if (!m_client) {
        settle();
        return;
    }
    QTimer::singleShot(kTimeoutMs, this, [this]() {
        // An unfinished search gives no ancestors rather than a broken chain.
        if (m_ancestorsPending)
            dropAncestors(QStringLiteral("timed out after %1 step(s)").arg(m_steps));
        m_limitsPending = false;
        m_ancestorsPending = false;
        settle();
    });
    startLimitsRead();
    if (m_rootNodeId.isEmpty() || m_rootNodeId == kObjectsFolder) {
        settle();
        return;
    }
    m_ancestorsPending = true;
    m_ancestors.append(AncestorNode{m_rootNodeId, {}, 0, {}, 0, {}, {}});
    readRootTypeDefinition();
}

/*!
 * \internal
 * \brief Reads all limit variables in one request; the shared result signal is
 * claimed by the requested node-id set.
 */
void TwinFactsReader::startLimitsRead()
{
    QList<QOpcUaReadItem> items;
    QSet<QString> ids;
    for (const LimitVariable &variable : kLimitVariables) {
        items.append(QOpcUaReadItem(QLatin1String(variable.nodeId), QOpcUa::NodeAttribute::Value));
        ids.insert(QLatin1String(variable.nodeId));
    }
    m_limitsPending = true;
    m_limitsConnection = connect(
        m_client, &QOpcUaClient::readNodeAttributesFinished, this,
        [this, ids](const QList<QOpcUaReadResult> &results, QOpcUa::UaStatusCode) {
            QSet<QString> answered;
            for (const QOpcUaReadResult &result : results)
                answered.insert(result.nodeId());
            if (!m_limitsPending || answered != ids)
                return;
            m_limitsPending = false;
            disconnect(m_limitsConnection);
            for (const QOpcUaReadResult &result : results) {
                if (result.statusCode() != QOpcUa::UaStatusCode::Good || !result.value().isValid())
                    continue;
                bool ok = false;
                const quint32 value = result.value().toUInt(&ok);
                if (!ok)
                    continue;
                for (const LimitVariable &variable : kLimitVariables) {
                    if (result.nodeId() != QLatin1String(variable.nodeId))
                        continue;
                    (variable.operationLimit ? m_operationLimits
                                             : m_serverCapabilities)[QLatin1String(variable.name)] =
                        value;
                }
            }
            settle();
        });
    if (!m_client->readNodeAttributes(items)) {
        m_limitsPending = false;
        disconnect(m_limitsConnection);
    }
}

/*!
 * \internal
 * \brief Browses the root forward for its TypeDefinition, then starts the
 * inverse search.
 */
void TwinFactsReader::readRootTypeDefinition()
{
    QOpcUaNode *node = m_client->node(m_rootNodeId);
    if (!node) {
        finishAncestors();
        return;
    }
    node->setParent(this);
    connect(node, &QOpcUaNode::browseFinished, this,
            [this, node](const QList<QOpcUaReferenceDescription> &references,
                         QOpcUa::UaStatusCode status) {
                node->deleteLater();
                if (!m_ancestorsPending)
                    return;
                if (status == QOpcUa::UaStatusCode::Good && !references.isEmpty())
                    m_ancestors.first().typeDefinitionId = references.first().targetNodeId().nodeId();
                browseParentOf(m_rootNodeId);
            },
            Qt::SingleShotConnection);
    QOpcUaBrowseRequest request;
    request.setBrowseDirection(QOpcUaBrowseRequest::BrowseDirection::Forward);
    request.setReferenceTypeId(QOpcUa::ReferenceTypeId::HasTypeDefinition);
    request.setIncludeSubtypes(false);
    request.setNodeClassMask(QOpcUa::NodeClass::ObjectType | QOpcUa::NodeClass::VariableType);
    if (!node->browse(request)) {
        node->deleteLater();
        browseParentOf(m_rootNodeId);
    }
}

/*!
 * \internal
 * \brief Browses the hierarchical parent of \a nodeId (inverse direction).
 * \param nodeId The node whose parent is searched; the last entry of m_ancestors.
 *
 * The first inverse reference names the parent and, as its reference type,
 * how the parent references \a nodeId. The search ends at the Objects folder,
 * after kMaxSteps, or when a step fails; a failed search leaves no ancestors.
 */
void TwinFactsReader::browseParentOf(const QString &nodeId)
{
    QOpcUaNode *node = ++m_steps <= kMaxSteps ? m_client->node(nodeId) : nullptr;
    if (!node) {
        dropAncestors(m_steps > kMaxSteps
                          ? QStringLiteral("Objects not reached in %1 steps").arg(kMaxSteps)
                          : QStringLiteral("no protocol node for %1").arg(nodeId));
        return;
    }
    node->setParent(this);
    connect(node, &QOpcUaNode::browseFinished, this,
            [this, node, nodeId](const QList<QOpcUaReferenceDescription> &references,
                                 QOpcUa::UaStatusCode status) {
                node->deleteLater();
                if (!m_ancestorsPending)
                    return;
                if (status != QOpcUa::UaStatusCode::Good || references.isEmpty()) {
                    dropAncestors(QStringLiteral("inverse Browse of %1: %2, %3 reference(s)")
                                      .arg(nodeId, QOpcUa::statusToString(status))
                                      .arg(references.size()));
                    return;
                }
                const QOpcUaReferenceDescription &reference = references.first();
                m_ancestors.last().referenceTypeId = reference.refTypeId();
                const QString parentId = reference.targetNodeId().nodeId();
                if (parentId == kObjectsFolder) {
                    finishAncestors();
                    return;
                }
                AncestorNode parent;
                parent.nodeId = parentId;
                parent.browseName = reference.browseName().name();
                parent.browseNameNamespace = reference.browseName().namespaceIndex();
                parent.displayName = reference.displayName().text();
                parent.nodeClass = static_cast<int>(reference.nodeClass());
                parent.typeDefinitionId = reference.typeDefinition().nodeId();
                m_ancestors.append(parent);
                browseParentOf(parentId);
            },
            Qt::SingleShotConnection);
    QOpcUaBrowseRequest request;
    request.setBrowseDirection(QOpcUaBrowseRequest::BrowseDirection::Inverse);
    request.setReferenceTypeId(QOpcUa::ReferenceTypeId::HierarchicalReferences);
    request.setIncludeSubtypes(true);
    request.setNodeClassMask(QOpcUa::NodeClass::Object | QOpcUa::NodeClass::Variable);
    if (!node->browse(request)) {
        node->deleteLater();
        dropAncestors(QStringLiteral("inverse Browse of %1 could not be started").arg(nodeId));
    }
}

/*!
 * \internal
 * \brief Ends the ancestor search without ancestors and logs why.
 * \param reason What stopped the search.
 *
 * A partial chain would place the root wrongly, so none is kept.
 */
void TwinFactsReader::dropAncestors(const QString &reason)
{
    if (!m_ancestorsPending)
        return;
    qCWarning(lcTwinFacts).noquote() << "no ancestors captured for" << m_rootNodeId << "-" << reason;
    m_ancestors.clear();
    finishAncestors();
}

/*!
 * \internal
 * \brief Ends the ancestor search; the list is turned to Objects-child-first order.
 */
void TwinFactsReader::finishAncestors()
{
    if (!m_ancestorsPending)
        return;
    m_ancestorsPending = false;
    std::reverse(m_ancestors.begin(), m_ancestors.end());
    settle();
}

/*!
 * \internal
 * \brief Emits finished() once nothing is pending (or after the timeout).
 */
void TwinFactsReader::settle()
{
    if (m_finished || m_limitsPending || m_ancestorsPending)
        return;
    m_finished = true;
    if (m_limitsConnection)
        disconnect(m_limitsConnection);
    emit finished();
}
