#ifndef AGENT_NODEQUERIES_H
#define AGENT_NODEQUERIES_H

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <optional>

#include "serverproject/twinmodel.h"

namespace Agent {

/**
 * Returns the index of the node \a ref in \a model, or -1 with \a error.
 * \a ref is a NodeId ("ns=4;s=..." or "i=85"), an "nsu=<uri>;<id>" form, or a
 * browse path "/A/B" relative to \a rootNodeId (whose own name may lead).
 */
qsizetype resolveNode(const Twin::TwinModel &model, const QString &rootNodeId, const QString &ref,
                      QString *error);

/** Returns \a nodeId as "nsu=<uri>;<identifier>" (unchanged for namespace 0). */
QString nsuForm(const Twin::TwinModel &model, const QString &nodeId);

/** Returns the browse path of the node at \a index (the model's root path + names from the root). */
QString pathOf(const Twin::TwinModel &model, qsizetype index);

/** Returns the names of the AccessLevel bits set in \a mask, e.g. {"read", "write"}. */
QStringList accessWords(quint8 mask);

/** Returns the name of the OPC UA \a nodeClass value, e.g. "Variable". */
QString nodeClassName(int nodeClass);

/** Returns \a value (as Twin::valueFromJson() decodes it) as JSON; bytes become Base64. */
QJsonValue valueToJson(const QVariant &value);

/** Returns the essentials of the node at \a index: names, ids, path, type and access. */
QJsonObject nodeSummary(const Twin::TwinModel &model, qsizetype index);

/**
 * Returns "browse" when the children of the node at \a index are listed in the
 * server's browse order, or "file" when some lack a captured browse index and
 * follow in browse-path order instead.
 */
QString childOrder(const Twin::TwinModel &model, qsizetype index);

/** Returns the children of the node at \a index in browse order, nested up to \a depth levels. */
QJsonArray browseChildren(const Twin::TwinModel &model, qsizetype index, int depth, int limit,
                          bool *truncated);

/** Criteria of findNodes(). */
struct FindFilter
{
    /** Glob ('*', '?'; everything else literal) on BrowseName or the path below the root. */
    QString pattern = QStringLiteral("*");
    /** NodeClass name ("Variable", "Object", ...); empty matches all. */
    QString nodeClass;
    /** DataType NodeId or name; empty matches all. */
    QString dataType;
    /** TypeDefinition NodeId, type name or its dotted tail (e.g. FB_Axis); empty matches all. */
    QString typeDefinition;
    /** Whether the session's user may (true) or may not (false) write the value; unset matches all. */
    std::optional<bool> writable;
    /** Most matches returned. */
    int limit = 200;
};

/** Outcome of findNodes(). */
struct FindResult
{
    /** nodeSummary() of each match, in browse order. */
    QJsonArray matches;
    /** Nodes of the subtree that were examined. */
    int searched = 0;
    /** Whether more nodes matched than \c limit. */
    bool truncated = false;
};

/** Searches the subtree of the node at \a rootIndex for nodes matching \a filter. */
FindResult findNodes(const Twin::TwinModel &model, qsizetype rootIndex, const FindFilter &filter);

/** Returns everything the model knows about the node at \a index, with its members. */
QJsonObject describeNode(const Twin::TwinModel &model, qsizetype index);

/** Adds the nodes, types and facts of \a piece to \a cache; newer facts replace older ones. */
void mergeModel(Twin::TwinModel *cache, const Twin::TwinModel &piece);

} // namespace Agent

#endif // AGENT_NODEQUERIES_H
