#ifndef TWINFACTSREADER_H
#define TWINFACTSREADER_H

#include <QList>
#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QString>

class QOpcUaClient;

/** One node on the path from the Objects folder down to a snapshot root. */
struct AncestorNode
{
    /** NodeId of the node. */
    QString nodeId;
    /** BrowseName text. */
    QString browseName;
    /** Namespace index of the BrowseName. */
    quint16 browseNameNamespace = 0;
    /** DisplayName text. */
    QString displayName;
    /** NodeClass as its OPC UA value (1 Object, 2 Variable, ...). */
    int nodeClass = 0;
    /** Reference type from the parent to this node. */
    QString referenceTypeId;
    /** TypeDefinition of this node. */
    QString typeDefinitionId;
};

/**
 * Reads, with Read and Browse only, what a static twin needs besides the
 * captured nodes: the ancestors of the snapshot root and the server's
 * OperationLimits and ServerCapabilities. Emits finished() exactly once.
 */
class TwinFactsReader : public QObject
{
    Q_OBJECT

public:
    /** Creates a reader for the root \a rootNodeId using \a client. */
    TwinFactsReader(QOpcUaClient *client, const QString &rootNodeId, QObject *parent = nullptr);

    /** Starts both reads; finished() follows, also on failure or timeout. */
    void start();

    /** Returns the ancestors, the Objects child first and the root last; empty if not found. */
    QList<AncestorNode> ancestors() const { return m_ancestors; }
    /** Returns the OperationLimits answered Good, by BrowseName (e.g. "MaxNodesPerRead"). */
    QMap<QString, quint32> operationLimits() const { return m_operationLimits; }
    /** Returns the ServerCapabilities answered Good, by BrowseName. */
    QMap<QString, quint32> serverCapabilities() const { return m_serverCapabilities; }

signals:
    /** Emitted once when both reads have settled. */
    void finished();

private:
    void startLimitsRead();
    void browseParentOf(const QString &nodeId);
    void readRootTypeDefinition();
    void dropAncestors(const QString &reason);
    void finishAncestors();
    void settle();

    QOpcUaClient *m_client = nullptr;           //!< Client of the live session.
    QString m_rootNodeId;                       //!< Snapshot root.
    QList<AncestorNode> m_ancestors;            //!< Collected from the root upwards.
    QMap<QString, quint32> m_operationLimits;   //!< OperationLimits by name.
    QMap<QString, quint32> m_serverCapabilities; //!< ServerCapabilities by name.
    QMetaObject::Connection m_limitsConnection; //!< Claims the limits read.
    bool m_limitsPending = false;               //!< Limits read in flight.
    bool m_ancestorsPending = false;            //!< Ancestor browses in flight.
    bool m_finished = false;                    //!< finished() was emitted.
    int m_steps = 0;                            //!< Inverse browses done.
};

#endif // TWINFACTSREADER_H
