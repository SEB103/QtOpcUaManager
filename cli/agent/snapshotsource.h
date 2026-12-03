#ifndef AGENT_SNAPSHOTSOURCE_H
#define AGENT_SNAPSHOTSOURCE_H

#include <QHash>

#include "agentsource.h"
#include "serverproject/twinmodel.h"
#include "serverproject/twinstructure.h"

namespace Agent {

/** A source answering from a snapshot file loaded into memory. */
class SnapshotSource : public AgentSource
{
    Q_OBJECT

public:
    /**
     * Loads the snapshot \a path on a worker thread and calls \a done on the
     * calling thread with the new source (owned by the caller) or an error.
     */
    static void open(const QString &path, const QString &name,
                     std::function<void(SnapshotSource *source, const QString &error)> done);

    /** Creates a source called \a name over an already loaded \a model. */
    SnapshotSource(const QString &name, const QString &path, Twin::TwinModel model,
                   QHash<QString, Twin::Layout> layouts, QObject *parent = nullptr);

    QString kind() const override;
    QJsonObject status() const override;
    /** Returns the loaded model. */
    const Twin::TwinModel &model() const { return m_model; }
    /** Returns the summary snapshot_open answers with. */
    QJsonObject openSummary() const;

    void serverInfo(CancelToken cancel, Reply reply) override;
    void browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply) override;
    void find(const FindFilter &filter, const QString &rootRef, int budget, CancelToken cancel,
              Progress progress, Reply reply) override;
    void index(const QString &rootRef, int maxNodes, CancelToken cancel, Progress progress,
               Reply reply) override;
    void describeNode(const QString &ref, CancelToken cancel, Reply reply) override;
    void describeType(const QString &ref, CancelToken cancel, Reply reply) override;
    void read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply) override;
    void exportSubtree(const QString &rootRef, const QString &filePath, bool values, int maxNodes,
                       CancelToken cancel, Progress progress, Reply reply) override;

private:
    /** Returns the index of \a ref (the root when empty), or -1 with \a error. */
    qsizetype resolve(const QString &ref, QString *error) const;
    /** Returns the snapshot's completeness as a coverage object. */
    QJsonObject coverage(int searched) const;

    QString m_path;                          //!< File the model came from.
    Twin::TwinModel m_model;                 //!< The loaded snapshot.
    QHash<QString, Twin::Layout> m_layouts;  //!< Structure layouts derived from the model.
    qint64 m_loadMs = -1;                    //!< Time taken by open(); -1 when constructed directly.
};

} // namespace Agent

#endif // AGENT_SNAPSHOTSOURCE_H
