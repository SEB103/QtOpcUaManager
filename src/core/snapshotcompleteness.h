#ifndef SNAPSHOTCOMPLETENESS_H
#define SNAPSHOTCOMPLETENESS_H

#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include "clonebrowser.h"

/** Whether a traversal is complete, why not, and what the server reported as findings. */
struct CompletenessReport
{
    /** Whether the traversal left no gap within its scope. */
    bool complete = false;
    /** Gaps of the traversal, in documented order; empty when complete. */
    QStringList reasons;
    /** Bad or Uncertain answers: "<Attribute>: <StatusName>" or "UnresolvedDataType" -> count. */
    QMap<QString, int> findings;
    /** Nodes with at least one finding. */
    int findingNodes = 0;
};

/**
 * Returns the completeness of the traversal described by \a completion and its
 * captured \a nodes: the single rule used by snapshot files, the CLI, the GUI
 * and the log.
 */
CompletenessReport assessCompleteness(const CloneCompletion &completion,
                                      const QList<CloneNode> &nodes);

#endif // SNAPSHOTCOMPLETENESS_H
