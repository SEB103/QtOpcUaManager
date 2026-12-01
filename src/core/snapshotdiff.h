#ifndef SNAPSHOTDIFF_H
#define SNAPSHOTDIFF_H

#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QStringList>

#include "addressspacesnapshot.h"

/**
 * Returns \a nodeId as "nsu=<uri>;<identifier>" using \a namespaceUris, the
 * identifier alone for namespace 0, or \a nodeId unchanged for an index
 * without a URI.
 */
QString uriNodeKey(const QString &nodeId, const QStringList &namespaceUris);

/** One attribute that differs between the two sides of a node. */
struct SnapshotFieldDiff
{
    /** Dotted name of the compared member, e.g. "variable.valueRank". */
    QString field;
    /** Value in the left snapshot; undefined when the member is absent. */
    QJsonValue left;
    /** Value in the right snapshot; undefined when the member is absent. */
    QJsonValue right;
};

/** One node of a diff: present on one side only, or present on both with differences. */
struct SnapshotNodeDiff
{
    /** Namespace-URI identity of the node (see uriNodeKey()). */
    QString key;
    /** NodeId in the left snapshot; empty when the node is only on the right. */
    QString leftNodeId;
    /** NodeId in the right snapshot; empty when the node is only on the left. */
    QString rightNodeId;
    /** Browse path, taken from the left side when present. */
    QString browsePath;
    /** Differing members; empty for nodes present on one side only. */
    QList<SnapshotFieldDiff> fields;
};

/** Result of diffSnapshots(); every list is sorted by key. */
struct SnapshotDiffResult
{
    /** Number of nodes in the left snapshot. */
    int leftNodes = 0;
    /** Number of nodes in the right snapshot. */
    int rightNodes = 0;
    /** Nodes of the left snapshot missing on the right. */
    QList<SnapshotNodeDiff> onlyLeft;
    /** Nodes of the right snapshot missing on the left. */
    QList<SnapshotNodeDiff> onlyRight;
    /** Nodes on both sides whose compared members differ. */
    QList<SnapshotNodeDiff> changed;
};

/** Compares \a left with \a right node by node, matching nodes by namespace URI and identifier. */
SnapshotDiffResult diffSnapshots(const AddressSpaceSnapshot::LoadedSnapshot &left,
                                 const AddressSpaceSnapshot::LoadedSnapshot &right);

/**
 * Returns the diff document of \a diff, listing at most \a entryLimit entries
 * per list (0 lists all) and marking a shortened document as truncated.
 */
QJsonObject snapshotDiffToJson(const SnapshotDiffResult &diff, int entryLimit);

#endif // SNAPSHOTDIFF_H
