#ifndef TYPEDICTIONARYREADER_H
#define TYPEDICTIONARYREADER_H

#include <QHash>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QOpcUaReadItem>
#include <QOpcUaReadResult>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <utility>

#include "clonebrowser.h"

class QTimer;

/**
 * Captures the OPC Binary type dictionaries of a server with Read and Browse
 * only: each dictionary outside namespace 0, its properties and descriptions
 * with their values, and which encoding names which description. Emits
 * finished() exactly once.
 */
class TypeDictionaryReader : public QObject
{
    Q_OBJECT

public:
    /**
     * Creates a reader using \a client. HasDescription is browsed from
     * \a encodingIds; one Read asks for at most \a maxNodesPerRead attributes
     * (0: no limit of the server).
     */
    TypeDictionaryReader(QOpcUaClient *client, const QStringList &encodingIds,
                         quint32 maxNodesPerRead, QObject *parent = nullptr);

    /** Starts reading; finished() follows, also on failure or timeout. */
    void start();

    /** Returns whether the server answered which dictionaries it has. */
    bool captured() const { return m_captured; }

    /** Returns the captured nodes: each dictionary followed by its children. */
    QList<TypeDictionaryNode> nodes() const { return m_nodes; }

    /** Returns the number of Browses and attribute reads that failed. */
    int errorCount() const { return m_errors; }

signals:
    /** Emitted once when everything is read or the reader gave up. */
    void finished();

private:
    /** One Browse to send and the handler of its references. */
    struct BrowseTask
    {
        QString nodeId;               //!< Node to browse.
        QString referenceTypeId;      //!< References to follow.
        std::function<void(const QList<QOpcUaReferenceDescription> &)> found; //!< Good answer.
    };

    void pump();
    void startBrowse(const BrowseTask &task);
    void addNodes(const QString &parentId, const QList<QOpcUaReferenceDescription> &references,
                  bool dictionaries);
    void queueReads();
    void readNext();
    void handleRead(const QList<QOpcUaReadResult> &results, QOpcUa::UaStatusCode status);
    void giveUpReads(const QList<QOpcUaReadItem> &items, quint32 status);
    void finish();

    QOpcUaClient *m_client = nullptr;     //!< Client of the live session.
    QStringList m_encodingIds;            //!< Encodings to browse HasDescription from.
    int m_itemsPerRead = 1;               //!< Most attributes one Read asks for.
    QList<BrowseTask> m_tasks;            //!< Browses not sent yet.
    int m_openBrowses = 0;                //!< Browses not answered yet.
    QList<std::pair<QString, QString>> m_descriptions; //!< Encoding and the description it names.
    QList<TypeDictionaryNode> m_nodes;    //!< Nodes found so far.
    QHash<QString, qsizetype> m_index;    //!< Index into m_nodes by NodeId.
    QList<QList<QOpcUaReadItem>> m_reads; //!< Reads not sent yet.
    QList<QOpcUaReadItem> m_openRead;     //!< The Read not answered yet; empty when none is.
    QMetaObject::Connection m_readConnection; //!< Receives the answers to the Reads.
    QTimer *m_idle = nullptr;             //!< Gives up when no answer arrives for a while.
    int m_errors = 0;                     //!< Failed Browses and attribute reads.
    bool m_captured = false;              //!< The Browse for dictionaries was answered Good.
    bool m_reading = false;               //!< The Browses are done; attributes are being read.
    bool m_finished = false;              //!< finished() was emitted.
};

#endif // TYPEDICTIONARYREADER_H
