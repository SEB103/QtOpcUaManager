#ifndef QTBROWSEPROVIDER_H
#define QTBROWSEPROVIDER_H

#include <QPointer>

#include "browseprovider.h"

class QOpcUaClient;
class QOpcUaNode;

/** Browses through Qt OPC UA, one node per Browse request (QOpcUaNode::browseChildren()). */
class QtBrowseProvider : public BrowseProvider
{
    Q_OBJECT

public:
    /** Creates a provider browsing through \a client with up to \a maxInFlight requests at once. */
    QtBrowseProvider(QOpcUaClient *client, int maxInFlight, QObject *parent = nullptr);

    QString name() const override;
    int maxBatchSize() const override;
    int maxInFlight() const override;
    bool browse(const QStringList &nodeIds) override;
    void cancel() override;

private:
    QPointer<QOpcUaClient> m_client; //!< Client owning the protocol nodes.
    int m_maxInFlight = 1;           //!< Browse requests in flight at once.
    bool m_cancelled = false;        //!< Answers after cancel() are dropped.
};

#endif // QTBROWSEPROVIDER_H
