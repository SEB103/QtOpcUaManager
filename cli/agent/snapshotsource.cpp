#include "snapshotsource.h"

#include "typequeries.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QPointer>
#include <QThread>

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Adds the scope root to \a model when the snapshot did not capture it.
 * \param model A loaded snapshot.
 *
 * A snapshot of the Objects scope records the nodes below the Objects folder
 * but not the folder itself, and its top-level nodes may carry no parent.
 * Every query starts at the root, so the root is taken from the recorded
 * ancestors or, when they lack it, added as an Object named by the last
 * segment of the root's browse path; parentless nodes become its children.
 */
void addMissingRoot(Twin::TwinModel *model)
{
    if (model->rootNodeId.isEmpty() || model->indexOf(model->rootNodeId) >= 0)
        return;
    Twin::TwinNode root;
    bool found = false;
    for (const Twin::TwinNode &ancestor : std::as_const(model->ancestors)) {
        if (ancestor.nodeId == model->rootNodeId) {
            root = ancestor;
            found = true;
            break;
        }
    }
    if (!found) {
        root.nodeId = model->rootNodeId;
        const QString name = model->rootBrowsePath.section(QLatin1Char('/'), -1, -1, QString::SectionSkipEmpty);
        root.browseName = name.isEmpty() ? model->rootNodeId : name;
        root.displayName = root.browseName;
        root.nodeClass = 1; // Object
    }
    // The root is browsed by definition: its captured children are all it has.
    root.parentNodeId.clear();
    root.browseComplete = true;
    // Top-level nodes of such a snapshot may carry no parent; they are the root's children.
    for (Twin::TwinNode &node : model->nodes) {
        if (node.parentNodeId.isEmpty())
            node.parentNodeId = root.nodeId;
    }
    Twin::TwinModel piece;
    piece.nodes.append(root);
    mergeModel(model, piece);
}

} // namespace

/*!
    \class Agent::SnapshotSource
    \inmodule OpcUaManager
    \brief Source that answers the agent's questions from a snapshot file.

    The whole snapshot is held in memory as a Twin::TwinModel together with
    the structure layouts derived from it, so every query except open()
    answers at once. read() returns the values the snapshot captured, marked
    \c captured with the snapshot's creation time; nothing is read from a
    server. export is refused: the snapshot already is the export.
*/

/*!
    \brief Loads the snapshot \a path and delivers the new source to \a done.
    \param path Snapshot file.
    \param name Source name.
    \param done Called on the calling thread with the source (owned by the
           caller) or a null source and the error.

    Parsing a large snapshot takes seconds, so Twin::loadModel() and
    Twin::deriveLayouts() run on a worker thread; the calling thread's event
    loop keeps answering other requests meanwhile.
*/
void SnapshotSource::open(const QString &path, const QString &name,
                          std::function<void(SnapshotSource *source, const QString &error)> done)
{
    struct Loaded
    {
        Twin::TwinModel model;
        QHash<QString, Twin::Layout> layouts;
        QString error;
        qint64 elapsedMs = 0;
    };
    auto loaded = std::make_shared<Loaded>();
    QThread *worker = QThread::create([path, loaded]() {
        QElapsedTimer timer;
        timer.start();
        if (Twin::loadModel(path, &loaded->model, &loaded->error)) {
            addMissingRoot(&loaded->model);
            loaded->layouts = Twin::deriveLayouts(loaded->model);
        }
        loaded->elapsedMs = timer.elapsed();
    });
    // The receiver lives on the calling thread, so the result arrives there.
    auto *receiver = new QObject;
    QObject::connect(worker, &QThread::finished, receiver, [=]() {
        worker->deleteLater();
        receiver->deleteLater();
        if (!loaded->error.isEmpty()) {
            done(nullptr, loaded->error);
            return;
        }
        auto *source = new SnapshotSource(name, path, std::move(loaded->model),
                                          std::move(loaded->layouts));
        source->m_loadMs = loaded->elapsedMs;
        done(source, QString());
    });
    worker->start();
}

/*!
    \brief Creates a source called \a name over a loaded model.
    \param name Source name.
    \param path File the model came from.
    \param model The snapshot.
    \param layouts Structure layouts derived from \a model.
    \param parent The QObject parent.
*/
SnapshotSource::SnapshotSource(const QString &name, const QString &path, Twin::TwinModel model,
                               QHash<QString, Twin::Layout> layouts, QObject *parent)
    : AgentSource(name, parent)
    , m_path(path)
    , m_model(std::move(model))
    , m_layouts(std::move(layouts))
{
}

/*!
    \brief Returns "snapshot".
*/
QString SnapshotSource::kind() const
{
    return QStringLiteral("snapshot");
}

/*!
    \brief Returns the source's name, kind, file, root and node count.
*/
QJsonObject SnapshotSource::status() const
{
    return {{QStringLiteral("name"), name()},
            {QStringLiteral("kind"), kind()},
            {QStringLiteral("path"), QFileInfo(m_path).absoluteFilePath()},
            {QStringLiteral("root"), m_model.rootNodeId},
            {QStringLiteral("nodes"), int(m_model.nodes.size())}};
}

/*!
    \brief Returns what snapshot_open reports: scope, completion, counts and load time.
*/
QJsonObject SnapshotSource::openSummary() const
{
    QJsonObject summary = status();
    summary.remove(QStringLiteral("name"));
    summary.insert(QStringLiteral("source"), name());
    summary.insert(QStringLiteral("scope"),
                   QJsonObject{{QStringLiteral("rootNodeId"), m_model.rootNodeId},
                               {QStringLiteral("rootBrowsePath"), m_model.rootBrowsePath},
                               {QStringLiteral("includeValues"), m_model.includeValues}});
    summary.insert(QStringLiteral("completion"), m_model.completion);
    if (m_model.created.isValid())
        summary.insert(QStringLiteral("created"), m_model.created.toString(Qt::ISODateWithMs));
    summary.insert(QStringLiteral("counts"),
                   QJsonObject{{QStringLiteral("nodes"), int(m_model.nodes.size())},
                               {QStringLiteral("dataTypes"), int(m_model.dataTypes.size())},
                               {QStringLiteral("catalogTypes"), int(m_model.catalog.size())},
                               {QStringLiteral("structureLayouts"), int(m_layouts.size())}});
    if (m_loadMs >= 0)
        summary.insert(QStringLiteral("loadMs"), m_loadMs);
    return summary;
}

/*!
    \brief Returns the index of \a ref, or of the root when \a ref is empty.
    \param ref Node reference as resolveNode() accepts it.
    \param error Receives why \a ref did not resolve.
*/
qsizetype SnapshotSource::resolve(const QString &ref, QString *error) const
{
    if (ref.trimmed().isEmpty()) {
        const qsizetype root = m_model.indexOf(m_model.rootNodeId);
        if (root < 0)
            *error = QStringLiteral("the snapshot's root %1 is not among its nodes").arg(m_model.rootNodeId);
        return root;
    }
    return resolveNode(m_model, m_model.rootNodeId, ref, error);
}

/*!
    \brief Returns the coverage of a query that examined \a searched nodes.
    \param searched Nodes examined.

    A snapshot answers for what it captured: the coverage is the snapshot's
    own completeness.
*/
QJsonObject SnapshotSource::coverage(int searched) const
{
    QJsonObject coverage{{QStringLiteral("searchedNodes"), searched},
                         {QStringLiteral("complete"), m_model.complete},
                         {QStringLiteral("basis"), QStringLiteral("snapshot")}};
    if (!m_model.reasons.isEmpty())
        coverage.insert(QStringLiteral("reasons"), QJsonArray::fromStringList(m_model.reasons));
    return coverage;
}

/*!
    \brief Answers the namespaces, server facts and limits recorded in the snapshot.
    \param cancel Unused; the answer is immediate.
    \param reply Receives the result.
*/
void SnapshotSource::serverInfo(CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    QJsonObject limits;
    for (auto it = m_model.operationLimits.cbegin(); it != m_model.operationLimits.cend(); ++it)
        limits.insert(it.key(), qint64(it.value()));
    QJsonObject capabilities;
    for (auto it = m_model.serverCapabilities.cbegin(); it != m_model.serverCapabilities.cend(); ++it)
        capabilities.insert(it.key(), qint64(it.value()));
    QJsonObject info = openSummary();
    info.insert(QStringLiteral("namespaces"), QJsonArray::fromStringList(m_model.namespaceUris));
    info.insert(QStringLiteral("server"), m_model.server);
    info.insert(QStringLiteral("operationLimits"), limits);
    info.insert(QStringLiteral("serverCapabilities"), capabilities);
    reply(info, {}, {});
}

/*!
    \brief Answers the children of \a ref down to \a depth levels.
    \param ref Node reference; the root when empty.
    \param depth Levels to list.
    \param limit Most entries in the answer.
    \param cancel Unused; the answer is immediate.
    \param reply Receives the result.
*/
void SnapshotSource::browse(const QString &ref, int depth, int limit, CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    QString error;
    const qsizetype index = resolve(ref, &error);
    if (index < 0) {
        reply({}, QStringLiteral("node not found"), error);
        return;
    }
    bool truncated = false;
    const QJsonArray children = browseChildren(m_model, index, depth, limit, &truncated);
    reply({{QStringLiteral("source"), name()},
           {QStringLiteral("node"), nodeSummary(m_model, index)},
           {QStringLiteral("order"), childOrder(m_model, index)},
           {QStringLiteral("children"), children},
           {QStringLiteral("truncated"), truncated}},
          {}, {});
}

/*!
    \brief Answers the nodes below \a rootRef that match \a filter.
    \param filter Match criteria.
    \param rootRef Start of the search; the root when empty.
    \param budget Unused; the snapshot is searched whole.
    \param cancel Unused; the answer is immediate.
    \param progress Unused.
    \param reply Receives the matches and the coverage.
*/
void SnapshotSource::find(const FindFilter &filter, const QString &rootRef, int budget,
                          CancelToken cancel, Progress progress, Reply reply)
{
    Q_UNUSED(budget);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    QString error;
    const qsizetype root = resolve(rootRef, &error);
    if (root < 0) {
        reply({}, QStringLiteral("node not found"), error);
        return;
    }
    const FindResult result = findNodes(m_model, root, filter);
    reply({{QStringLiteral("source"), name()},
           {QStringLiteral("root"), nodeSummary(m_model, root).value(QStringLiteral("path"))},
           {QStringLiteral("matches"), result.matches},
           {QStringLiteral("truncated"), result.truncated},
           {QStringLiteral("coverage"), coverage(result.searched)}},
          {}, {});
}

/*!
    \brief Answers at once: a snapshot is fully indexed when it is loaded.
    \param rootRef Subtree; the root when empty.
    \param maxNodes Unused.
    \param cancel Unused.
    \param progress Unused.
    \param reply Receives the node count of the subtree and the coverage.
*/
void SnapshotSource::index(const QString &rootRef, int maxNodes, CancelToken cancel,
                           Progress progress, Reply reply)
{
    Q_UNUSED(maxNodes);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    QString error;
    const qsizetype root = resolve(rootRef, &error);
    if (root < 0) {
        reply({}, QStringLiteral("node not found"), error);
        return;
    }
    FindFilter all;
    all.limit = 0;
    const FindResult result = findNodes(m_model, root, all);
    reply({{QStringLiteral("source"), name()},
           {QStringLiteral("root"), nodeSummary(m_model, root).value(QStringLiteral("path"))},
           {QStringLiteral("nodes"), result.searched},
           {QStringLiteral("coverage"), coverage(result.searched)}},
          {}, {});
}

/*!
    \brief Answers everything the snapshot knows about \a ref.
    \param ref Node reference.
    \param cancel Unused.
    \param reply Receives the description.
*/
void SnapshotSource::describeNode(const QString &ref, CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    QString error;
    const qsizetype index = resolve(ref, &error);
    if (index < 0) {
        reply({}, QStringLiteral("node not found"), error);
        return;
    }
    QJsonObject description = Agent::describeNode(m_model, index);
    description.insert(QStringLiteral("source"), name());
    reply(description, {}, {});
}

/*!
    \brief Answers what the snapshot knows about the type \a ref.
    \param ref NodeId or name of the type.
    \param cancel Unused.
    \param reply Receives the description.
*/
void SnapshotSource::describeType(const QString &ref, CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    QString error;
    const QString typeId = resolveType(m_model, ref, &error);
    if (typeId.isEmpty()) {
        reply({}, QStringLiteral("type not found"), error);
        return;
    }
    QJsonObject description = Agent::describeType(m_model, m_layouts, typeId);
    description.insert(QStringLiteral("source"), name());
    reply(description, {}, {});
}

/*!
    \brief Answers the captured values of \a refs.
    \param refs Node references.
    \param decode Whether structure bodies are decoded by field.
    \param cancel Unused.
    \param reply Receives one entry per reference.

    Every entry carries \c captured and \c capturedAt (the snapshot's
    creation time). A reference that does not resolve gets an entry with
    \c error "node not found" and the reason in \c detail, as a live read
    reports it, instead of failing the whole call. A structure body is decoded when its
    layout is encodable; \c layoutVerified tells whether the layout
    reproduced a captured body.
*/
void SnapshotSource::read(const QStringList &refs, bool decode, CancelToken cancel, Reply reply)
{
    Q_UNUSED(cancel);
    const QString capturedAt =
        m_model.created.isValid() ? m_model.created.toString(Qt::ISODateWithMs) : QString();
    QJsonArray values;
    for (const QString &ref : refs) {
        QString error;
        const qsizetype index = resolve(ref, &error);
        if (index < 0) {
            values.append(QJsonObject{{QStringLiteral("ref"), ref},
                                      {QStringLiteral("error"), QStringLiteral("node not found")},
                                      {QStringLiteral("detail"), error}});
            continue;
        }
        const Twin::TwinNode &node = m_model.nodes.at(index);
        QJsonObject entry{{QStringLiteral("ref"), ref},
                          {QStringLiteral("nodeId"), node.nodeId},
                          {QStringLiteral("nsu"), nsuForm(m_model, node.nodeId)},
                          {QStringLiteral("path"), pathOf(m_model, index)},
                          {QStringLiteral("captured"), true}};
        if (!capturedAt.isEmpty())
            entry.insert(QStringLiteral("capturedAt"), capturedAt);
        if (!node.hasValue) {
            entry.insert(QStringLiteral("value"), QJsonValue::Null);
            entry.insert(QStringLiteral("status"),
                         node.nodeClass == 2 ? QStringLiteral("no value captured")
                                             : QStringLiteral("not a variable"));
            values.append(entry);
            continue;
        }
        entry.insert(QStringLiteral("status"), QStringLiteral("Good"));
        entry.insert(QStringLiteral("value"),
                     QJsonObject{{QStringLiteral("variantType"), node.variantType},
                                 {QStringLiteral("data"), valueToJson(node.value)}});
        if (decode && node.variantType == QLatin1String("ExtensionObject") && node.valueRank < 1) {
            const Twin::Layout layout = m_layouts.value(node.dataTypeId);
            if (layout.encodable) {
                bool ok = false;
                const QJsonObject decoded = decodeStructure(
                    m_model, m_layouts, node.dataTypeId,
                    node.value.toMap().value(QStringLiteral("body")).toByteArray(), &ok);
                if (ok) {
                    entry.insert(QStringLiteral("decoded"), decoded);
                    entry.insert(QStringLiteral("layoutVerified"), layout.verified);
                } else {
                    entry.insert(QStringLiteral("decodeError"),
                                 QStringLiteral("the body does not match the derived layout"));
                }
            } else {
                entry.insert(QStringLiteral("decodeError"),
                             layout.reason.isEmpty() ? QStringLiteral("no layout for %1").arg(node.dataTypeId)
                                                     : layout.reason);
            }
        }
        values.append(entry);
    }
    reply({{QStringLiteral("source"), name()}, {QStringLiteral("values"), values}}, {}, {});
}

/*!
    \brief Refuses: a snapshot source has nothing to export.
    \param rootRef Unused.
    \param filePath Unused.
    \param values Unused.
    \param maxNodes Unused.
    \param cancel Unused.
    \param progress Unused.
    \param reply Receives the refusal.
*/
void SnapshotSource::exportSubtree(const QString &rootRef, const QString &filePath, bool values,
                                   int maxNodes, CancelToken cancel, Progress progress, Reply reply)
{
    Q_UNUSED(rootRef);
    Q_UNUSED(filePath);
    Q_UNUSED(values);
    Q_UNUSED(maxNodes);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    reply({}, QStringLiteral("not supported for snapshot sources"),
          QStringLiteral("export reads a live server; source %1 is the snapshot %2")
              .arg(name(), QFileInfo(m_path).fileName()));
}

} // namespace Agent
