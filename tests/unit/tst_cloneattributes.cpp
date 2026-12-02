// Unit test for the per-attribute outcomes of captured nodes: a Good answer
// fills the node, a Bad answer leaves the value unknown and records its status,
// an unanswered request stays distinct from both, and not requested attributes
// have no outcome at all.

#include <QDateTime>
#include <QtTest>

#include <QtOpcUa/qopcuatype.h>

#include "core/cloneattributes.h"
#include "core/clonebrowser.h"

using Attribute = QOpcUa::NodeAttribute;

namespace {

/*!
 * \internal
 * \brief Returns \a status as the raw StatusCode stored in outcomes.
 */
quint32 code(QOpcUa::UaStatusCode status)
{
    return static_cast<quint32>(status);
}

} // namespace

/*! Verifies the CloneAttributes helpers. */
class CloneAttributesTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A Good answer fills the node member and marks the outcome answered Good. */
    void goodAnswerFillsMemberAndOutcome();

    /*! A Bad ValueRank answer keeps the value unknown and records the status. */
    void badValueRankKeepsUnknown();

    /*! A Bad ArrayDimensions answer is recorded in the outcome, not as an attribute error. */
    void badArrayDimensionsIsRecorded();

    /*! A request without an answer differs from a Bad answer. */
    void unansweredIsDistinct();

    /*! An attribute that was never requested has no outcome. */
    void notRequestedHasNoOutcome();

    /*! A Good answer of 0 is a real value, not a missing one. */
    void goodZeroAndEmptyAreReal();

    /*! Only transient statuses make a failed Browse eligible for its one retry. */
    void transientBrowseStatuses();
};

void CloneAttributesTest::goodAnswerFillsMemberAndOutcome()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::ValueRank);
    const QString error = CloneAttributes::applyResult(
        node, Attribute::ValueRank, code(QOpcUa::UaStatusCode::Good), QVariant(1), {}, {});
    QVERIFY(error.isEmpty());
    QCOMPARE(node.valueRank, 1);
    QVERIFY(CloneAttributes::answeredGood(node, Attribute::ValueRank));
    const AttributeOutcome *outcome = CloneAttributes::outcome(node, Attribute::ValueRank);
    QVERIFY(outcome);
    QVERIFY(outcome->answered);
    QCOMPARE(outcome->status, code(QOpcUa::UaStatusCode::Good));
}

void CloneAttributesTest::badValueRankKeepsUnknown()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::ValueRank);
    const QString error = CloneAttributes::applyResult(
        node, Attribute::ValueRank, code(QOpcUa::UaStatusCode::BadAttributeIdInvalid), QVariant(),
        {}, {});
    QCOMPARE(error, QStringLiteral("ValueRank: BadAttributeIdInvalid"));
    QVERIFY(!CloneAttributes::answeredGood(node, Attribute::ValueRank));
    const AttributeOutcome *outcome = CloneAttributes::outcome(node, Attribute::ValueRank);
    QVERIFY(outcome);
    QVERIFY(outcome->answered);
    QCOMPARE(outcome->status, code(QOpcUa::UaStatusCode::BadAttributeIdInvalid));
    QCOMPARE(node.attributeErrors, QStringList{QStringLiteral("ValueRank: BadAttributeIdInvalid")});
}

void CloneAttributesTest::badArrayDimensionsIsRecorded()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::ArrayDimensions);
    CloneAttributes::applyResult(node, Attribute::ArrayDimensions,
                                 code(QOpcUa::UaStatusCode::BadAttributeIdInvalid), QVariant(), {},
                                 {});
    const AttributeOutcome *outcome = CloneAttributes::outcome(node, Attribute::ArrayDimensions);
    QVERIFY(outcome);
    QVERIFY(outcome->answered);
    QCOMPARE(outcome->status, code(QOpcUa::UaStatusCode::BadAttributeIdInvalid));
    QVERIFY(node.attributeErrors.isEmpty());
    QVERIFY(node.arrayDimensions.isEmpty());
}

void CloneAttributesTest::unansweredIsDistinct()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::DataType);
    CloneAttributes::markUnanswered(node, Attribute::DataType,
                                    code(QOpcUa::UaStatusCode::BadTimeout));
    const AttributeOutcome *outcome = CloneAttributes::outcome(node, Attribute::DataType);
    QVERIFY(outcome);
    QVERIFY(!outcome->answered);
    QCOMPARE(outcome->status, code(QOpcUa::UaStatusCode::BadTimeout));
    QVERIFY(!CloneAttributes::answeredGood(node, Attribute::DataType));
}

void CloneAttributesTest::notRequestedHasNoOutcome()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::DataType);
    QVERIFY(!CloneAttributes::outcome(node, Attribute::UserAccessLevel));
    QVERIFY(!CloneAttributes::answeredGood(node, Attribute::UserAccessLevel));
}

void CloneAttributesTest::goodZeroAndEmptyAreReal()
{
    CloneNode node;
    CloneAttributes::markRequested(node, Attribute::AccessLevel);
    CloneAttributes::applyResult(node, Attribute::AccessLevel, code(QOpcUa::UaStatusCode::Good),
                                 QVariant(0u), {}, {});
    QCOMPARE(node.accessLevel, 0);
    QVERIFY(CloneAttributes::answeredGood(node, Attribute::AccessLevel));

    CloneAttributes::markRequested(node, Attribute::Value);
    CloneAttributes::applyResult(node, Attribute::Value, code(QOpcUa::UaStatusCode::Good),
                                 QVariant(QString()), {}, {});
    QVERIFY(node.valueRead);
    QVERIFY(CloneAttributes::answeredGood(node, Attribute::Value));
}

void CloneAttributesTest::transientBrowseStatuses()
{
    using Status = QOpcUa::UaStatusCode;
    for (const Status status : {Status::BadTimeout, Status::BadRequestTimeout,
                                Status::BadTooManyOperations, Status::BadResourceUnavailable,
                                Status::BadCommunicationError})
        QVERIFY(CloneBrowser::isTransientBrowseStatus(status));
    for (const Status status : {Status::Good, Status::BadUserAccessDenied, Status::BadNodeIdUnknown})
        QVERIFY(!CloneBrowser::isTransientBrowseStatus(status));
}

QTEST_GUILESS_MAIN(CloneAttributesTest)

#include "tst_cloneattributes.moc"
