#ifndef BROWSEPROVIDER_H
#define BROWSEPROVIDER_H

#include <QList>
#include <QMetaType>
#include <QObject>
#include <QOpcUaReferenceDescription>
#include <QString>
#include <QStringList>

/** Browse answer for one requested node. */
struct BrowseResultItem
{
    /** The browsed node. */
    QString nodeId;
    /** Its forward hierarchical Object and Variable references. */
    QList<QOpcUaReferenceDescription> references;
    /** StatusCode of the Browse of this node (QOpcUa::UaStatusCode); 0 is Good. */
    quint32 status = 0;
};

Q_DECLARE_METATYPE(BrowseResultItem)

/**
 * Answers the Browse requests of a traversal: forward HierarchicalReferences
 * including subtypes, NodeClass mask Object | Variable, all result fields.
 * Lives in the traversal's thread.
 */
class BrowseProvider : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;

    /** Returns the provider name recorded in snapshots: "qt" or "open62541". */
    virtual QString name() const = 0;
    /** Returns the maximum number of nodes per browse() call. */
    virtual int maxBatchSize() const = 0;
    /** Returns the maximum number of browse() calls in flight at once. */
    virtual int maxInFlight() const = 0;
    /** Starts the Browse of \a nodeIds; returns false when the request could not be started. */
    virtual bool browse(const QStringList &nodeIds) = 0;
    /** Drops pending work and releases the server resources held for it. */
    virtual void cancel() = 0;

signals:
    /** Emitted once per browse() call with the answers for all its nodes. */
    void browsed(const QList<BrowseResultItem> &results);
    /** Emitted for every Browse or BrowseNext service request sent. */
    void serviceRequestSent();
    /** Emitted when the provider can no longer browse; calls in flight get no answer. */
    void lost(const QString &reason);
};

#endif // BROWSEPROVIDER_H
