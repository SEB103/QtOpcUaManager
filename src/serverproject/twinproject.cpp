#include "twinproject.h"

#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>

/*!
    \page twin-projects.html
    \title Static twin projects
    \brief A server project that serves a snapshot instead of designed nodes.

    A twin project stores the server settings (port, security, users) and the
    path of a snapshot; the server runtime builds the address space from the
    snapshot. The functions here create such a project and describe what the
    twin will serve, for the command-line client and Server Studio alike.
*/

namespace Twin {

namespace {

/*!
 * \internal
 * \brief Returns the display name of the DataType \a typeId of \a model.
 */
QString typeName(const TwinModel &model, const QString &typeId)
{
    const QString name = model.dataTypes.value(typeId).name;
    return name.isEmpty() ? typeId : name;
}

/*!
 * \internal
 * \brief Returns the number of captured nodes of \a model without a browse index.
 *
 * The root has no siblings, so it never needs one. Snapshots of format 1 and
 * template copies of the Fast profile carry no index.
 */
qsizetype nodesWithoutBrowseIndex(const TwinModel &model)
{
    return std::count_if(model.nodes.cbegin(), model.nodes.cend(), [&model](const TwinNode &node) {
        return node.browseIndex < 0 && node.nodeId != model.rootNodeId;
    });
}

/*!
 * \internal
 * \brief Counts the parents of \a model whose browse order open62541 cannot reproduce.
 * \param model The twin model.
 * \param beyondArray Receives the parents with more than 16 children of one reference type.
 * \param interleaved Receives the parents whose children alternate between reference types.
 *
 * open62541 keeps the references of a node per reference type, the types in
 * the order their first reference was added. Up to 16 references of one type
 * are kept in the order they were added; above that they are ordered by the
 * target's NodeId hash. Browse returns them type by type in that order, so
 * the source's order is kept only when the children of each type are at most
 * 16 and every type's children are contiguous in the browse order.
 */
void countUnreproducibleOrders(const TwinModel &model, qsizetype *beyondArray, qsizetype *interleaved)
{
    constexpr int kArrayLimit = 16;
    *beyondArray = 0;
    *interleaved = 0;
    for (auto it = model.children.cbegin(); it != model.children.cend(); ++it) {
        QHash<QString, int> perReferenceType;
        QStringList runs;
        bool alternates = false;
        for (const qsizetype child : model.orderedChildren(it.key())) {
            const QString &referenceType = model.nodes.at(child).referenceTypeId;
            ++perReferenceType[referenceType];
            if (runs.isEmpty() || runs.constLast() != referenceType) {
                alternates = alternates || runs.contains(referenceType);
                runs.append(referenceType);
            }
        }
        if (std::any_of(perReferenceType.cbegin(), perReferenceType.cend(),
                        [](int count) { return count > kArrayLimit; }))
            ++*beyondArray;
        if (alternates)
            ++*interleaved;
    }
}

} // namespace

/*!
 * \brief Returns a twin project serving \a snapshotPath of \a model on \a port.
 * \param snapshotPath Absolute path of the snapshot file.
 * \param model The snapshot read by loadModel().
 * \param port Endpoint port of the twin.
 *
 * The project is named after the source server's product name (or the
 * snapshot file) and allows anonymous login; user accounts are added in
 * Server Studio.
 */
ServerProject::ProjectData makeTwinProject(const QString &snapshotPath, const TwinModel &model,
                                           quint16 port)
{
    ServerProject::ProjectData project;
    const QString product = model.server.value(QStringLiteral("productName")).toString();
    project.displayName = product.isEmpty() ? QFileInfo(snapshotPath).completeBaseName()
                                            : QStringLiteral("Twin of %1").arg(product);
    project.server.endpoint.port = port;
    project.twin.snapshotPath = QFileInfo(snapshotPath).absoluteFilePath();
    project.security.allowAnonymous = true;
    project.security.allowNone = true;
    return project;
}

/*!
 * \brief Returns the differences from the source that every twin of \a model has.
 * \param model The snapshot model.
 */
QStringList knownSimplifications(const TwinModel &model)
{
    QStringList list;
    if (const qsizetype unordered = nodesWithoutBrowseIndex(model); unordered > 0) {
        list.append(QStringLiteral("%1 node(s) have no captured browse index; they are served after "
                                   "their indexed siblings, in browse-path order")
                        .arg(unordered));
    }
    qsizetype large = 0;
    qsizetype interleaved = 0;
    countUnreproducibleOrders(model, &large, &interleaved);
    if (large > 0) {
        list.append(QStringLiteral("%1 node(s) have more than 16 children of one reference type; "
                                   "the server serves those children in its own order, not the "
                                   "source's browse order")
                        .arg(large));
    }
    if (interleaved > 0) {
        list.append(QStringLiteral("%1 node(s) alternate between reference types among their "
                                   "children; the server lists those children grouped by "
                                   "reference type")
                        .arg(interleaved));
    }
    list += {
        QStringLiteral("STRING(n) capacity and enumeration ranges are not enforced"),
        QStringLiteral("per-attribute errors of the source are not reproduced"),
        QStringLiteral("Description and MinimumSamplingInterval are not captured"),
        QStringLiteral("the message size limit of the source is not reproduced"),
        QStringLiteral("DataTypeDefinition is not published"),
        QStringLiteral("values are static and reset when the twin restarts"),
    };
    if (!model.hasTwinFacts) {
        list.append(QStringLiteral(
            "the snapshot has no browse order, ancestors or type catalog: structures are served "
            "by field only and missing types are replaced by base types"));
    }
    if (model.typeCatalogMissing > 0) {
        list.append(QStringLiteral("type catalog incomplete: %1 type(s) could not be described; "
                                   "their nodes use the standard base types")
                        .arg(model.typeCatalogMissing));
    }
    if (!model.hasTypeDictionaries) {
        // A whole-server snapshot may hold the dictionaries among its nodes.
        const bool captured = std::any_of(
            model.nodes.cbegin(), model.nodes.cend(), [](const TwinNode &node) {
                return node.typeDefinitionId == QLatin1String("ns=0;i=72");
            });
        if (!captured)
            list.append(QStringLiteral("the snapshot holds no type dictionary"));
    } else if (model.descriptionCount() > 0 && model.descriptions.isEmpty()) {
        list.append(QStringLiteral(
            "the source does not say which type description belongs to which encoding"));
    }
    if (model.typeDictionaryErrors > 0) {
        list.append(QStringLiteral("%1 type dictionary node(s) or reference(s) could not be read")
                        .arg(model.typeDictionaryErrors));
    }
    if (model.ancestors.isEmpty())
        list.append(QStringLiteral("no ancestors captured: the snapshot root is placed below Objects"));
    if (!model.serverCapabilities.isEmpty()) {
        list.append(QStringLiteral(
            "ServerCapabilities are published as captured but open62541 enforces its own"));
    }
    for (const TypeEntry &entry : model.catalog) {
        if (entry.hasDefinition) {
            list.append(QStringLiteral("the source publishes a DataTypeDefinition for %1; the twin does not")
                            .arg(entry.browseName));
        }
    }
    return list;
}

/*!
 * \brief Returns how sure the layout of the whole-served type \a layout is.
 * \param layout A layout from deriveLayouts().
 */
QString verificationText(const Layout &layout)
{
    if (!layout.verified)
        return QStringLiteral("unverified");
    if (layout.changedValues == 0)
        return QStringLiteral("verified");
    return QStringLiteral("verified, %1 value(s) changed while capturing").arg(layout.changedValues);
}

/*!
 * \brief Returns what a twin of \a model serves.
 * \param model The snapshot model.
 * \param layouts Layouts from deriveLayouts().
 */
QJsonObject twinReport(const TwinModel &model, const QHash<QString, Layout> &layouts)
{
    QJsonObject whole;
    QJsonObject byField;
    for (auto it = layouts.constBegin(); it != layouts.constEnd(); ++it) {
        const QString name = typeName(model, it.key());
        if (it->wholeReadable)
            whole.insert(name, verificationText(it.value()));
        else
            byField.insert(name, it->reason);
    }
    return {{QStringLiteral("nodes"), int(model.nodes.size())},
            {QStringLiteral("snapshotComplete"), model.complete},
            {QStringLiteral("incompleteReasons"), QJsonArray::fromStringList(model.reasons)},
            {QStringLiteral("wholeTypes"), whole},
            {QStringLiteral("byFieldTypes"), byField},
            {QStringLiteral("typeDictionaries"),
             QJsonObject{{QStringLiteral("dictionaries"), model.dictionaryCount()},
                         {QStringLiteral("descriptions"), model.descriptionCount()}}},
            {QStringLiteral("simplifications"),
             QJsonArray::fromStringList(knownSimplifications(model))}};
}

} // namespace Twin
