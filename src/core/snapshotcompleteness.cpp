#include "snapshotcompleteness.h"

#include <QSet>

#include <QtOpcUa/qopcuatype.h>

#include "cloneattributes.h"

/*!
    \headerfile snapshotcompleteness.h
    \inmodule OpcUaManager
    \title Snapshot completeness
    \brief The single completeness rule of snapshots.

    Completeness is about the traversal, not about the server being free of
    errors. A traversal is incomplete when it left a gap within its scope;
    each gap is a reason, in this order:

    \table
    \header \li Reason \li Gap
    \row \li \c cancelled, \c failed, \c timeout \li The traversal did not end normally.
    \row \li \c nodeLimit, \c depthLimit \li A node or depth limit stopped part of it.
    \row \li \c pendingRequests \li Requests were still unanswered at the end.
    \row \li \c browseErrors \li A node's Browse failed; its children are unknown.
    \row \li \c undecidedBrowses \li A node's Browse was never decided.
    \row \li \c unansweredAttributes \li A requested attribute got no answer.
    \row \li \c typeLookupTimeouts \li A DataType lookup was given up.
    \row \li \c leafNotBrowsed \li The leaf-probe heuristic skipped Browses.
    \row \li \c templateBuilt \li Nodes were built from a template element.
    \row \li \c arrayLimit \li Array elements were cut at the element limit.
    \endtable

    Any Bad or Uncertain \e answer of the server (an attribute, a Value, a
    structure probe) and an unresolved DataType are findings about the
    server: they are counted in CompletenessReport::findings but do not make
    the traversal incomplete. Values that were not requested and structure
    instances other than the probe are declared policy and appear nowhere.
*/

namespace {

/*!
 * \internal
 * \brief Returns whether \a status is Bad or Uncertain.
 */
bool isFinding(quint32 status)
{
    return (status & 0xC0000000u) != 0;
}

} // namespace

/*!
    \relates CompletenessReport
    \brief Returns the completeness of the traversal described by \a completion and \a nodes.
    \param completion Outcome and counters of the traversal.
    \param nodes Captured nodes with their attribute and browse outcomes.
*/
CompletenessReport assessCompleteness(const CloneCompletion &completion,
                                      const QList<CloneNode> &nodes)
{
    bool failedNode = false;
    bool undecidedNode = false;
    bool unanswered = false;
    bool templateNode = false;
    QSet<QString> unresolvedTypes;
    CompletenessReport report;

    for (const CloneNode &node : nodes) {
        failedNode |= node.browseOutcome == BrowseOutcome::Failed;
        undecidedNode |= node.browseOutcome == BrowseOutcome::Pending;
        templateNode |= node.browseOutcome == BrowseOutcome::Template;
        bool finding = false;
        for (const AttributeOutcome &outcome : node.attributeOutcomes) {
            if (!outcome.answered) {
                unanswered = true;
            } else if (isFinding(outcome.status)) {
                finding = true;
                const QString key = QStringLiteral("%1: %2").arg(
                    CloneAttributes::attributeName(outcome.attribute),
                    QOpcUa::statusToString(QOpcUa::UaStatusCode(outcome.status)));
                ++report.findings[key];
            }
        }
        if (node.isVariable && !node.dataTypeId.isEmpty()
            && node.resolvedDataType.resolution == ResolvedDataType::Resolution::Unresolved) {
            finding = true;
            unresolvedTypes.insert(node.dataTypeId);
        }
        report.findingNodes += finding;
    }
    if (!unresolvedTypes.isEmpty())
        report.findings.insert(QStringLiteral("UnresolvedDataType"), int(unresolvedTypes.size()));

    const auto add = [&report](bool gap, const char *reason) {
        if (gap)
            report.reasons.append(QLatin1String(reason));
    };
    using State = CloneCompletion::State;
    add(completion.state == State::Cancelled, "cancelled");
    add(completion.state == State::Failed, "failed");
    add(completion.state == State::TimedOut, "timeout");
    add(completion.state == State::SessionLost, "sessionLost");
    add(completion.nodeLimitReached, "nodeLimit");
    add(completion.depthLimitedNodes > 0, "depthLimit");
    add(completion.pendingRequests > 0, "pendingRequests");
    add(completion.failedBrowses > 0 || failedNode, "browseErrors");
    // Pending nodes after a cancel or timeout are covered by that reason.
    add(completion.undecidedBrowses > 0
            || (undecidedNode && completion.state != State::Cancelled
                && completion.state != State::TimedOut && completion.state != State::Failed
                && completion.state != State::SessionLost),
        "undecidedBrowses");
    add(unanswered, "unansweredAttributes");
    add(completion.typeLookupTimeouts > 0, "typeLookupTimeouts");
    add(completion.leafVariablesNotBrowsed > 0, "leafNotBrowsed");
    add(completion.synthesizedNodes > 0 || completion.expandedArrays > 0 || templateNode,
        "templateBuilt");
    add(completion.limitedArrays > 0 || completion.arrayElementsSkipped > 0, "arrayLimit");
    report.complete = report.reasons.isEmpty();
    return report;
}
