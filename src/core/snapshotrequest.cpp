#include "snapshotrequest.h"

#include <algorithm>

/*!
    \fn SnapshotRequest makeSnapshotRequest(SnapshotScopeKind kind, const QString &nodeId, bool includeValues, int maxNodes, int maxArrayElements)
    \relates SnapshotRequest
    \brief Returns the scope and traversal options of a snapshot of \a kind.
    \param kind Part of the address space the snapshot covers.
    \param nodeId Root node of the SnapshotScopeKind::Node scope; ignored otherwise.
    \param includeValues Whether variable values are read.
    \param maxNodes Node limit; 0 or less keeps the CloneOptions default.
    \param maxArrayElements Elements captured per array; 0 or less captures all.

    A snapshot records the attributes as the server reports them, so nodes
    built from template array elements read their full metadata
    (CloneOptions::copyTemplateMetadata is off). The Objects scope puts
    \c /Objects in front of every browse path; the Node scope captures its
    root node, whose own path is then the first path element.
*/
SnapshotRequest makeSnapshotRequest(SnapshotScopeKind kind, const QString &nodeId,
                                    bool includeValues, int maxNodes, int maxArrayElements)
{
    SnapshotRequest request;
    request.scope.includeValues = includeValues;
    request.options.readValues = includeValues;
    if (maxNodes > 0)
        request.options.maxNodes = maxNodes;
    request.options.maxArrayElements = std::max(0, maxArrayElements);
    request.options.copyTemplateMetadata = false;

    switch (kind) {
    case SnapshotScopeKind::Node:
        request.scope.kind = QStringLiteral("Node");
        request.scope.rootNodeId = nodeId;
        request.options.captureRoot = true;
        break;
    case SnapshotScopeKind::Server:
        request.scope.kind = QStringLiteral("Server");
        request.scope.rootNodeId = QStringLiteral("ns=0;i=84");
        break;
    case SnapshotScopeKind::Objects:
        request.scope.kind = QStringLiteral("Objects");
        request.scope.rootNodeId = QStringLiteral("ns=0;i=85");
        request.scope.rootBrowsePath = QStringLiteral("/Objects");
        break;
    }
    return request;
}
