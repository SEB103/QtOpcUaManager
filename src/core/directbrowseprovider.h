#ifndef DIRECTBROWSEPROVIDER_H
#define DIRECTBROWSEPROVIDER_H

#include <atomic>
#include <memory>

#include "browseprovider.h"
#include "directbrowseconnection.h"

class QThread;
class DirectBrowseWorker;

/**
 * Browses through an own open62541 client session on a worker thread: many
 * nodes per Browse request, the per-node StatusCode as the server sent it, and
 * continuation points completed with BrowseNext. Performs no write, method
 * call or node management; besides Browse it only reads MaxNodesPerBrowse.
 */
class DirectBrowseProvider : public BrowseProvider
{
    Q_OBJECT

public:
    /** Creates the provider for \a connection; the session opens with open(). */
    explicit DirectBrowseProvider(const DirectBrowseConnection &connection,
                                  QObject *parent = nullptr);
    /** Stops the worker, releases continuation points and closes the session. */
    ~DirectBrowseProvider() override;

    /** Opens the session within \a timeoutMs; emits opened() or openFailed(). */
    void open(int timeoutMs);

    QString name() const override;
    int maxBatchSize() const override;
    int maxInFlight() const override;
    bool browse(const QStringList &nodeIds) override;
    void cancel() override;

signals:
    /** Emitted when the session is open and browse() may be called. */
    void opened();
    /** Emitted when the session cannot be opened, with the \a reason. */
    void openFailed(const QString &reason);

private:
    QThread *m_thread = nullptr;                        //!< Runs the worker.
    DirectBrowseWorker *m_worker = nullptr;             //!< Owns the UA_Client.
    std::shared_ptr<std::atomic<bool>> m_cancelled;     //!< Checked by the worker between calls.
    int m_maxBatchSize = 1;                             //!< Nodes per Browse request.
    bool m_open = false;                                //!< Session open, not lost or cancelled.
};

#endif // DIRECTBROWSEPROVIDER_H
