#ifndef ADDRESSSPACESNAPSHOT_H
#define ADDRESSSPACESNAPSHOT_H

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include "clonebrowser.h"

/** What an address-space snapshot covers. */
struct SnapshotScope
{
    /** Scope kind: "Objects", "Node" or "Server". */
    QString kind;
    /** Node id of the browse root. */
    QString rootNodeId;
    /** Browse path of the root, put in front of every node path; empty when the root is captured. */
    QString rootBrowsePath;
    /** Whether variable values were read. */
    bool includeValues = true;
    /** Traversal strategy of the snapshot: "strict", "fast", or empty when not set. */
    QString strategy;
};

/** Everything one snapshot file is built from. */
struct SnapshotInput
{
    /** Name of the application that wrote the snapshot. */
    QString application;
    /** Version of that application. */
    QString applicationVersion;
    /** Time the snapshot was taken. */
    QDateTime created;
    /** What the snapshot covers. */
    SnapshotScope scope;
    /** Captured nodes, parents before children. */
    QList<CloneNode> nodes;
    /** NamespaceArray of the server. */
    QStringList namespaceUris;
    /** Outcome of the traversal, including the server identity. */
    CloneCompletion completion;
};

/**
 * Builds and writes the JSON address-space snapshot (`*.uasnapshot.json`).
 *
 * A snapshot is a faithful, read-only record of a server's address space:
 * original NodeIds and namespaces, DataTypes with their base types, ValueRank,
 * ArrayDimensions, access levels, typed values with status and timestamps, and
 * whether the traversal was complete. Nodes are sorted by browse path, so two
 * snapshots of the same server compare cleanly with a text diff.
 */
namespace AddressSpaceSnapshot {

/** Version of the snapshot file format written by toJson(). */
inline constexpr int kFormatVersion = 2;

/** Returns the format identifier stored in every snapshot. */
QString formatName();

/** Returns the snapshot document for \a input. */
QJsonObject toJson(const SnapshotInput &input);

/** Returns the \c completion member that toJson() writes for \a input. */
QJsonObject completionJson(const SnapshotInput &input);

/** Outcome of write(). */
struct WriteResult
{
    /** Whether the file was written completely. */
    bool ok = false;
    /** Reason of a failure; empty on success. */
    QString errorString;
    /** Size of the written file in bytes. */
    qint64 bytes = 0;
};

/** Writes the snapshot of \a input to \a filePath atomically, as indented JSON. */
WriteResult write(const QString &filePath, const SnapshotInput &input);

/** Contents of a snapshot file as read by read(). */
struct LoadedSnapshot
{
    /** Every top-level member of the document except \c nodes and \c diagnostics. */
    QJsonObject header;
    /** NamespaceArray of the source server; index i is the URI of namespace i. */
    QStringList namespaceUris;
    /** Node objects in file order, as written by toJson(). */
    QList<QJsonObject> nodes;
};

/** Outcome of read(). */
struct ReadResult
{
    /** Whether the file is a snapshot this version can read. */
    bool ok = false;
    /** Reason of a failure; empty on success. */
    QString errorString;
    /** The file contents; empty on failure. */
    LoadedSnapshot snapshot;
};

/** Reads the snapshot file \a filePath, rejecting foreign formats and newer format versions. */
ReadResult read(const QString &filePath);

} // namespace AddressSpaceSnapshot

#endif // ADDRESSSPACESNAPSHOT_H
