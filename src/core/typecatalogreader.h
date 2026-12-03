#ifndef TYPECATALOGREADER_H
#define TYPECATALOGREADER_H

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

class QOpcUaClient;
class QOpcUaNode;

/** Description of one ReferenceType, ObjectType, VariableType or DataType of a server. */
struct TypeCatalogEntry
{
    /** NodeId of the type. */
    QString nodeId;
    /** NodeClass as its OPC UA value (8 ObjectType, 16 VariableType, 32 ReferenceType, 64 DataType). */
    int nodeClass = 0;
    /** BrowseName text. */
    QString browseName;
    /** Namespace index of the BrowseName. */
    quint16 browseNameNamespace = 0;
    /** DisplayName text. */
    QString displayName;
    /** Supertype (inverse HasSubtype); empty when not found. */
    QString superTypeId;
    /** IsAbstract attribute. */
    bool isAbstract = false;
    /** InverseName text of a ReferenceType. */
    QString inverseName;
    /** Symmetric attribute of a ReferenceType. */
    bool symmetric = false;
    /** Target of HasEncoding named "Default Binary" of a DataType; empty when none. */
    QString binaryEncodingId;
    /** DataTypeDefinition as JSON; empty when the server did not provide one. */
    QJsonObject definition;
    /** StatusCode of the DataTypeDefinition read of a DataType; 0 when Good. */
    quint32 definitionStatus = 0;
};

/**
 * Describes the types a captured address space references, with Read and
 * Browse only: their attributes, supertypes (followed up to namespace 0) and,
 * for DataTypes, the Default Binary encoding. Emits finished() exactly once.
 */
class TypeCatalogReader : public QObject
{
    Q_OBJECT

public:
    /** Creates a reader for \a typeIds (namespace 0 ids are skipped) using \a client. */
    TypeCatalogReader(QOpcUaClient *client, const QStringList &typeIds, QObject *parent = nullptr);

    /** Starts reading; finished() follows, also on failure or timeout. */
    void start();

    /** Returns the described types in the order they were first requested. */
    QList<TypeCatalogEntry> entries() const;

    /** Returns the number of requested types whose attributes were not read (timeout or error). */
    int missingCount() const { return int(m_order.size()) - int(m_described.size()); }

signals:
    /** Emitted once when every type is described or the reader gave up. */
    void finished();

private:
    /** Reads of one type still running. */
    struct Pending
    {
        QOpcUaNode *node = nullptr;  //!< Protocol node of the type.
        int open = 0;                //!< Requests not answered yet.
    };

    void enqueue(const QString &typeId);
    void pump();
    void startType(const QString &typeId);
    void settleType(const QString &typeId);
    void finish();

    QOpcUaClient *m_client = nullptr;           //!< Client of the live session.
    QStringList m_order;                        //!< Type ids in first-request order.
    QSet<QString> m_known;                      //!< Every id queued so far.
    QStringList m_queue;                        //!< Ids waiting to be read.
    QHash<QString, TypeCatalogEntry> m_entries; //!< Described types by id.
    QHash<QString, Pending> m_pending;          //!< Types being read.
    QSet<QString> m_described;                  //!< Types whose attributes were read.
    class QTimer *m_idle = nullptr;             //!< Gives up when no answer arrives for a while.
    bool m_finished = false;                    //!< finished() was emitted.
};

#endif // TYPECATALOGREADER_H
