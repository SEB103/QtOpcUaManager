#ifndef SNAPSHOTREQUEST_H
#define SNAPSHOTREQUEST_H

#include <QString>

#include "addressspacesnapshot.h"
#include "clonebrowser.h"

/** Part of the address space a snapshot covers. */
enum class SnapshotScopeKind {
    /** The Objects folder (ns=0;i=85) and everything below it. */
    Objects,
    /** One node, captured as the root, and everything below it. */
    Node,
    /** The Root folder (ns=0;i=84) and everything below it. */
    Server
};

/** How thoroughly a snapshot explores its scope. */
enum class SnapshotStrategy {
    /** Every node browsed, no heuristics, no array limit (the default). */
    Strict,
    /** The clone heuristics (leaf probes, template-built arrays); the file says so. */
    Fast
};

/** Scope and traversal options of one snapshot. */
struct SnapshotRequest
{
    /** What the snapshot covers, as written into the file. */
    SnapshotScope scope;
    /** Options of the address-space browse. */
    CloneOptions options;
};

/**
 * Returns the scope and traversal options of a snapshot of \a kind, shared by
 * the GUI and headless callers. \a nodeId is the root of the Node scope,
 * \a maxNodes overrides the node limit when positive, \a maxArrayElements
 * limits the elements per array for the Fast \a strategy (0 or less captures
 * all; Strict always captures all).
 */
SnapshotRequest makeSnapshotRequest(SnapshotScopeKind kind, const QString &nodeId,
                                    bool includeValues, int maxNodes, int maxArrayElements,
                                    SnapshotStrategy strategy);

#endif // SNAPSHOTREQUEST_H
