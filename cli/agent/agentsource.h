#ifndef AGENT_AGENTSOURCE_H
#define AGENT_AGENTSOURCE_H

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>

#include "nodequeries.h"

namespace Agent {

/** Delivers a tool result, or an \a error with \a detail (result then ignored). */
using Reply = std::function<void(const QJsonObject &result, const QString &error, const QString &detail)>;

/** Reports progress of a long operation: \a done of \a total, with a short message. */
using Progress = std::function<void(double done, double total, const QString &message)>;

/** Set to true when the client cancelled the call; long operations poll it. */
using CancelToken = std::shared_ptr<std::atomic_bool>;

/**
 * A named place the agent asks questions about: a live server session or a
 * loaded snapshot. Every operation answers through its Reply exactly once,
 * on the source's thread, possibly later.
 */
class AgentSource : public QObject
{
    Q_OBJECT

public:
    /** Creates a source called \a name. */
    explicit AgentSource(const QString &name, QObject *parent = nullptr)
        : QObject(parent), m_name(name)
    {
    }

    /** Name the tools use to address the source. */
    QString name() const { return m_name; }
    /** "live" or "snapshot". */
    virtual QString kind() const = 0;
    /** Short state for the \c servers tool (kind, origin, root, node count). */
    virtual QJsonObject status() const = 0;

    /** Answers namespaces, build info, limits and capabilities of the server. */
    virtual void serverInfo(CancelToken cancel, Reply reply) = 0;
    /** Answers the children of \a ref (the root when empty) down to \a depth levels. */
    virtual void browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply) = 0;
    /** Answers the nodes below \a rootRef (the root when empty) that match \a filter, with coverage. */
    virtual void find(const FindFilter &filter, const QString &rootRef, int budget, CancelToken cancel,
                      Progress progress, Reply reply) = 0;
    /** Makes the subtree below \a rootRef fully known, up to \a maxNodes nodes. */
    virtual void index(const QString &rootRef, int maxNodes, CancelToken cancel, Progress progress,
                       Reply reply) = 0;
    /** Answers everything known about the node \a ref. */
    virtual void describeNode(const QString &ref, CancelToken cancel, Reply reply) = 0;
    /** Answers everything known about the type \a ref (NodeId or name). */
    virtual void describeType(const QString &ref, CancelToken cancel, Reply reply) = 0;
    /** Answers the values of \a refs; structures decoded by field when \a decode. */
    virtual void read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply) = 0;
    /** Writes the subtree below \a rootRef as a snapshot file \a filePath. */
    virtual void exportSubtree(const QString &rootRef, const QString &filePath, bool values,
                               int maxNodes, CancelToken cancel, Progress progress, Reply reply) = 0;

private:
    QString m_name; //!< Name the tools use.
};

} // namespace Agent

#endif // AGENT_AGENTSOURCE_H
