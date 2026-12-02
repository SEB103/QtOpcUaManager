#include "qtbrowseprovider.h"

#include <QOpcUaClient>
#include <QOpcUaNode>
#include <QtOpcUa/qopcuatype.h>

#include <memory>

/*!
    \class QtBrowseProvider
    \inmodule OpcUaManager
    \brief Answers the traversal's Browse requests through Qt OPC UA.

    Every node is browsed with its own QOpcUaNode::browseChildren() request;
    Qt OPC UA follows continuation points itself. Qt OPC UA 6.11 reports a
    per-node Browse failure without references as Good, so a refused Browse
    looks like a node without children on this path (see the snapshot's
    knownLimitations).
*/

namespace {

/*!
 * \internal
 * \brief Answers of one browse() call, filled as the per-node requests finish.
 */
struct PendingCall
{
    QList<BrowseResultItem> results; //!< One answer per requested node, in request order.
    int remaining = 0;               //!< Requests still unanswered.
};

} // namespace

/*!
 * \brief Creates a provider browsing through \a client.
 * \param client Connected client; must live in the calling thread.
 * \param maxInFlight Browse requests in flight at once (at least 1).
 * \param parent Owning QObject.
 */
QtBrowseProvider::QtBrowseProvider(QOpcUaClient *client, int maxInFlight, QObject *parent)
    : BrowseProvider(parent)
    , m_client(client)
    , m_maxInFlight(std::max(1, maxInFlight))
{
}

/*!
 * \brief Returns "qt".
 */
QString QtBrowseProvider::name() const
{
    return QStringLiteral("qt");
}

/*!
 * \brief Returns 1: Qt OPC UA browses one node per request.
 */
int QtBrowseProvider::maxBatchSize() const
{
    return 1;
}

/*!
 * \brief Returns the number of Browse requests allowed in flight at once.
 */
int QtBrowseProvider::maxInFlight() const
{
    return m_maxInFlight;
}

/*!
 * \brief Starts one QOpcUaNode::browseChildren() request per node of \a nodeIds.
 * \param nodeIds Nodes to browse.
 *
 * browsed() is emitted once all requests of the call have answered. A node id
 * Qt cannot create a node for is answered with BadNodeIdInvalid; a request Qt
 * cannot start is answered with BadInternalError. Returns false when no
 * request of the call could be started at all, so the caller records the
 * failure itself.
 */
bool QtBrowseProvider::browse(const QStringList &nodeIds)
{
    if (!m_client || nodeIds.isEmpty())
        return false;

    auto call = std::make_shared<PendingCall>();
    call->results.resize(nodeIds.size());
    call->remaining = int(nodeIds.size());
    bool notStartedOnly = true;

    for (qsizetype i = 0; i < nodeIds.size(); ++i) {
        BrowseResultItem &result = call->results[i];
        result.nodeId = nodeIds.at(i);
        QOpcUaNode *node = m_client->node(result.nodeId);
        if (!node) {
            result.status = quint32(QOpcUa::UaStatusCode::BadNodeIdInvalid);
            --call->remaining;
            notStartedOnly = false;
            continue;
        }
        node->setParent(this);
        connect(node, &QOpcUaNode::browseFinished, this,
                [this, call, i, node](const QList<QOpcUaReferenceDescription> &references,
                                      QOpcUa::UaStatusCode status) {
                    node->deleteLater();
                    if (m_cancelled)
                        return;
                    call->results[i].references = references;
                    call->results[i].status = quint32(status);
                    if (--call->remaining == 0)
                        emit browsed(call->results);
                },
                Qt::SingleShotConnection);
        if (!node->browseChildren(QOpcUa::ReferenceTypeId::HierarchicalReferences,
                                  QOpcUa::NodeClass::Object | QOpcUa::NodeClass::Variable)) {
            delete node;
            result.status = quint32(QOpcUa::UaStatusCode::BadInternalError);
            --call->remaining;
            continue;
        }
        notStartedOnly = false;
        emit serviceRequestSent();
    }

    if (call->remaining == 0) {
        if (notStartedOnly)
            return false;
        // Answer asynchronously like a real request, never from inside browse().
        QMetaObject::invokeMethod(
            this,
            [this, call]() {
                if (!m_cancelled)
                    emit browsed(call->results);
            },
            Qt::QueuedConnection);
    }
    return true;
}

/*!
 * \brief Drops the answers of requests still in flight.
 */
void QtBrowseProvider::cancel()
{
    m_cancelled = true;
}
