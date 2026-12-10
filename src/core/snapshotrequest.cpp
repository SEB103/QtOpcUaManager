#include "snapshotrequest.h"

#include <algorithm>

/*!
    \fn SnapshotRequest makeSnapshotRequest(SnapshotScopeKind kind, const QString &nodeId, bool includeValues, int maxNodes, int maxArrayElements, SnapshotStrategy strategy)
    \relates SnapshotRequest
    \brief Returns the scope and traversal options of a snapshot of \a kind.
    \param kind Part of the address space the snapshot covers.
    \param nodeId Root node of the SnapshotScopeKind::Node scope; ignored otherwise.
    \param includeValues Whether variable values are read.
    \param maxNodes Node limit; 0 or less keeps the CloneOptions default.
    \param maxArrayElements Elements captured per array with the Fast strategy; 0 or less captures all.
    \param strategy Strict (every node browsed) or Fast (clone heuristics).

    A snapshot records the attributes as the server reports them, so nodes
    built from template array elements read their full metadata
    (CloneOptions::copyTemplateMetadata is off). The Objects scope puts
    \c /Objects in front of every browse path; the Node scope captures its
    root node, whose own path is then the first path element.

    Strict uses the TraversalProfile::Strict profile: leaves are browsed,
    no array is built from a template, no element limit applies. Fast keeps
    today's clone heuristics with template metadata read per node. Both read
    one Value of each structure DataType as its probe.
*/
SnapshotRequest makeSnapshotRequest(SnapshotScopeKind kind, const QString &nodeId,
                                    bool includeValues, int maxNodes, int maxArrayElements,
                                    SnapshotStrategy strategy)
{
    SnapshotRequest request;
    request.scope.includeValues = includeValues;
    request.options.readValues = includeValues;
    if (maxNodes > 0)
        request.options.maxNodes = maxNodes;
    request.options.maxArrayElements = std::max(0, maxArrayElements);
    request.options.copyTemplateMetadata = false;
    request.options.probeStructureValues = true;
    request.options.captureTwinFacts = true;
    request.options.captureTypeDictionaries = true;
    if (strategy == SnapshotStrategy::Strict) {
        request.scope.strategy = QStringLiteral("strict");
        request.options.profile = TraversalProfile::Strict;
        request.options.browseScalarLeaves = true;
        request.options.expandArraysByTemplate = false;
        request.options.maxArrayElements = 0;
    } else {
        request.scope.strategy = QStringLiteral("fast");
    }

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
