// Unit test for the single completeness rule of snapshots: traversal gaps make
// a snapshot incomplete; Bad or Uncertain answers of the server are findings;
// declared policy (values off, unprobed structures) is neither.

#include <QtTest>

#include <QtOpcUa/qopcuatype.h>

#include "core/clonebrowser.h"
#include "core/snapshotcompleteness.h"

using State = CloneCompletion::State;
using Status = QOpcUa::UaStatusCode;

namespace {

/*!
 * \internal
 * \brief Returns a completion of a traversal that finished within its limits.
 */
CloneCompletion cleanCompletion()
{
    CloneCompletion completion;
    completion.state = State::Complete;
    completion.nodeCount = 1;
    return completion;
}

/*!
 * \internal
 * \brief Returns a browsed variable \a nodeId whose metadata was answered Good.
 */
CloneNode goodVariable(const QString &nodeId = QStringLiteral("ns=1;s=A"))
{
    CloneNode node;
    node.nodeId = nodeId;
    node.isVariable = true;
    node.browseOutcome = BrowseOutcome::Browsed;
    for (const QOpcUa::NodeAttribute attribute :
         {QOpcUa::NodeAttribute::DataType, QOpcUa::NodeAttribute::ValueRank,
          QOpcUa::NodeAttribute::ArrayDimensions, QOpcUa::NodeAttribute::AccessLevel,
          QOpcUa::NodeAttribute::UserAccessLevel})
        node.attributeOutcomes.append({attribute, true, quint32(Status::Good)});
    return node;
}

/*!
 * \internal
 * \brief Sets the outcome of \a attribute of \a node to \a answered with \a status.
 */
void setOutcome(CloneNode &node, QOpcUa::NodeAttribute attribute, bool answered, Status status)
{
    for (AttributeOutcome &outcome : node.attributeOutcomes) {
        if (outcome.attribute == attribute) {
            outcome.answered = answered;
            outcome.status = quint32(status);
            return;
        }
    }
    node.attributeOutcomes.append({attribute, answered, quint32(status)});
}

/*!
 * \internal
 * \brief Returns the reasons of the report for \a completion and \a nodes.
 */
QStringList reasonsOf(const CloneCompletion &completion, const QList<CloneNode> &nodes)
{
    return assessCompleteness(completion, nodes).reasons;
}

} // namespace

/*! Verifies assessCompleteness(). */
class SnapshotCompletenessTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A traversal without gaps and without findings is complete. */
    void cleanTraversalIsComplete();

    /*! Each traversal gap is a reason that makes the snapshot incomplete. */
    void eachGapIsAReason_data();
    /*! Each traversal gap is a reason that makes the snapshot incomplete. */
    void eachGapIsAReason();

    /*! A node whose Browse failed is a gap. */
    void failedBrowseIsGap();

    /*! A requested attribute without an answer is a gap. */
    void unansweredIsGap();

    /*! A node never decided is a gap. */
    void undecidedIsGap();

    /*! A Bad answer is a finding, not a gap (e.g. a CODESYS container without DataType). */
    void badAnswerIsFinding();

    /*! An Uncertain Value is a finding. */
    void uncertainValueIsFinding();

    /*! A Bad structure probe is a finding. */
    void badProbeIsFinding();

    /*! Values not read and structures not probed are declared policy. */
    void valuesOffIsPolicy();

    /*! An unresolved DataType is a finding. */
    void unresolvedTypeIsFinding();

    /*! Reasons come in their documented order. */
    void reasonsKeepTheirOrder();
};

void SnapshotCompletenessTest::cleanTraversalIsComplete()
{
    const CompletenessReport report = assessCompleteness(cleanCompletion(), {goodVariable()});
    QVERIFY(report.complete);
    QVERIFY(report.reasons.isEmpty());
    QVERIFY(report.findings.isEmpty());
    QCOMPARE(report.findingNodes, 0);
}

void SnapshotCompletenessTest::eachGapIsAReason_data()
{
    QTest::addColumn<QString>("field");
    QTest::addColumn<QString>("reason");
    QTest::newRow("cancelled") << "cancelled" << "cancelled";
    QTest::newRow("failed") << "failed" << "failed";
    QTest::newRow("timeout") << "timeout" << "timeout";
    QTest::newRow("sessionLost") << "sessionLost" << "sessionLost";
    QTest::newRow("nodeLimit") << "nodeLimit" << "nodeLimit";
    QTest::newRow("depthLimit") << "depthLimit" << "depthLimit";
    QTest::newRow("pendingRequests") << "pendingRequests" << "pendingRequests";
    QTest::newRow("failedBrowses") << "failedBrowses" << "browseErrors";
    QTest::newRow("undecidedBrowses") << "undecidedBrowses" << "undecidedBrowses";
    QTest::newRow("typeLookupTimeouts") << "typeLookupTimeouts" << "typeLookupTimeouts";
    QTest::newRow("leafNotBrowsed") << "leafNotBrowsed" << "leafNotBrowsed";
    QTest::newRow("synthesizedNodes") << "synthesizedNodes" << "templateBuilt";
    QTest::newRow("limitedArrays") << "limitedArrays" << "arrayLimit";
}

void SnapshotCompletenessTest::eachGapIsAReason()
{
    QFETCH(QString, field);
    QFETCH(QString, reason);
    CloneCompletion completion = cleanCompletion();
    if (field == QLatin1String("cancelled"))
        completion.state = State::Cancelled;
    else if (field == QLatin1String("failed"))
        completion.state = State::Failed;
    else if (field == QLatin1String("timeout"))
        completion.state = State::TimedOut;
    else if (field == QLatin1String("sessionLost"))
        completion.state = State::SessionLost;
    else if (field == QLatin1String("nodeLimit"))
        completion.nodeLimitReached = true;
    else if (field == QLatin1String("depthLimit"))
        completion.depthLimitedNodes = 2;
    else if (field == QLatin1String("pendingRequests"))
        completion.pendingRequests = 3;
    else if (field == QLatin1String("failedBrowses"))
        completion.failedBrowses = 1;
    else if (field == QLatin1String("undecidedBrowses"))
        completion.undecidedBrowses = 1;
    else if (field == QLatin1String("typeLookupTimeouts"))
        completion.typeLookupTimeouts = 1;
    else if (field == QLatin1String("leafNotBrowsed"))
        completion.leafVariablesNotBrowsed = 4;
    else if (field == QLatin1String("synthesizedNodes"))
        completion.synthesizedNodes = 5;
    else if (field == QLatin1String("limitedArrays"))
        completion.limitedArrays = 1;

    const CompletenessReport report = assessCompleteness(completion, {goodVariable()});
    QVERIFY(!report.complete);
    QCOMPARE(report.reasons, QStringList{reason});
}

void SnapshotCompletenessTest::failedBrowseIsGap()
{
    CloneNode node = goodVariable();
    node.browseOutcome = BrowseOutcome::Failed;
    node.browseStatus = quint32(Status::BadTimeout);
    QCOMPARE(reasonsOf(cleanCompletion(), {node}), QStringList{QStringLiteral("browseErrors")});
}

void SnapshotCompletenessTest::unansweredIsGap()
{
    CloneNode node = goodVariable();
    setOutcome(node, QOpcUa::NodeAttribute::ValueRank, false, Status::BadTimeout);
    QCOMPARE(reasonsOf(cleanCompletion(), {node}),
             QStringList{QStringLiteral("unansweredAttributes")});
}

void SnapshotCompletenessTest::undecidedIsGap()
{
    CloneNode node = goodVariable();
    node.browseOutcome = BrowseOutcome::Pending;
    QCOMPARE(reasonsOf(cleanCompletion(), {node}),
             QStringList{QStringLiteral("undecidedBrowses")});
}

void SnapshotCompletenessTest::badAnswerIsFinding()
{
    CloneNode container = goodVariable(QStringLiteral("ns=4;s=|var|PLC.App.V_HMI.stCell"));
    setOutcome(container, QOpcUa::NodeAttribute::DataType, true, Status::BadNotSupported);
    const CompletenessReport report =
        assessCompleteness(cleanCompletion(), {container, goodVariable()});
    QVERIFY(report.complete);
    QCOMPARE(report.findings.value(QStringLiteral("DataType: BadNotSupported")), 1);
    QCOMPARE(report.findingNodes, 1);
}

void SnapshotCompletenessTest::uncertainValueIsFinding()
{
    CloneNode node = goodVariable();
    setOutcome(node, QOpcUa::NodeAttribute::Value, true, Status::UncertainInitialValue);
    const CompletenessReport report = assessCompleteness(cleanCompletion(), {node});
    QVERIFY(report.complete);
    QCOMPARE(report.findings.value(QStringLiteral("Value: UncertainInitialValue")), 1);
}

void SnapshotCompletenessTest::badProbeIsFinding()
{
    CloneNode probe = goodVariable();
    probe.structureProbe = true;
    setOutcome(probe, QOpcUa::NodeAttribute::Value, true, Status::BadResponseTooLarge);
    const CompletenessReport report = assessCompleteness(cleanCompletion(), {probe});
    QVERIFY(report.complete);
    QCOMPARE(report.findings.value(QStringLiteral("Value: BadResponseTooLarge")), 1);
}

void SnapshotCompletenessTest::valuesOffIsPolicy()
{
    CloneNode structure = goodVariable(QStringLiteral("ns=1;s=S"));
    structure.valueSkipped = true;
    const CompletenessReport report =
        assessCompleteness(cleanCompletion(), {goodVariable(), structure});
    QVERIFY(report.complete);
    QVERIFY(report.findings.isEmpty());
}

void SnapshotCompletenessTest::unresolvedTypeIsFinding()
{
    CloneNode node = goodVariable();
    node.dataTypeId = QStringLiteral("ns=4;i=99");
    node.resolvedDataType.resolution = ResolvedDataType::Resolution::Unresolved;
    const CompletenessReport report = assessCompleteness(cleanCompletion(), {node});
    QVERIFY(report.complete);
    QCOMPARE(report.findings.value(QStringLiteral("UnresolvedDataType")), 1);
    QCOMPARE(report.findingNodes, 1);
}

void SnapshotCompletenessTest::reasonsKeepTheirOrder()
{
    CloneCompletion completion = cleanCompletion();
    completion.state = State::TimedOut;
    completion.limitedArrays = 1;
    completion.leafVariablesNotBrowsed = 1;
    completion.nodeLimitReached = true;
    QCOMPARE(reasonsOf(completion, {goodVariable()}),
             (QStringList{QStringLiteral("timeout"), QStringLiteral("nodeLimit"),
                          QStringLiteral("leafNotBrowsed"), QStringLiteral("arrayLimit")}));
}

QTEST_GUILESS_MAIN(SnapshotCompletenessTest)

#include "tst_snapshotcompleteness.moc"
