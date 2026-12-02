// Unit test for the snapshot diff: node identity by namespace URI, the compared
// fields, and the truncation of the diff document.

#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

#include "core/addressspacesnapshot.h"
#include "core/snapshotdiff.h"

using AddressSpaceSnapshot::LoadedSnapshot;

/*! Verifies uriNodeKey(), diffSnapshots() and snapshotDiffToJson(). */
class SnapshotDiffTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Two equal snapshots have no added, missing or changed node. */
    void identicalSnapshotsHaveNoDifferences();

    /*! The same node under another namespace index is matched by its URI. */
    void matchesAcrossNamespaceIndices();

    /*! Nodes present on one side only are listed as missing or added. */
    void reportsMissingAndAddedNodes();

    /*! A different DataType is reported in the URI form of both ids. */
    void reportsChangedDataTypeByUri();

    /*! A value present on one side only is not a difference. */
    void ignoresValueWhenOneSideHasNone();

    /*! uriNodeKey() handles namespace 0, known and unknown indices. */
    void uriNodeKeyForms();

    /*! The document lists at most the requested entries and says it was truncated. */
    void jsonTruncatesEntries();

    /*! Browse and attribute outcomes are compared only between two version 2 files. */
    void diffComparesOutcomesOnlyWhenBothHaveThem();

private:
    /*! Returns a snapshot with \a uris whose nodes are \a nodes. */
    static LoadedSnapshot snapshot(const QStringList &uris, const QList<QJsonObject> &nodes);

    /*! Returns a variable node \a nodeId named \a name of DataType \a dataTypeId. */
    static QJsonObject variable(const QString &nodeId, const QString &name,
                                const QString &dataTypeId, int valueRank = -1);
};

LoadedSnapshot SnapshotDiffTest::snapshot(const QStringList &uris, const QList<QJsonObject> &nodes)
{
    LoadedSnapshot result;
    result.namespaceUris = uris;
    result.nodes = nodes;
    return result;
}

QJsonObject SnapshotDiffTest::variable(const QString &nodeId, const QString &name,
                                       const QString &dataTypeId, int valueRank)
{
    return QJsonObject{
        {QStringLiteral("nodeId"), nodeId},
        {QStringLiteral("nodeClass"), QStringLiteral("Variable")},
        {QStringLiteral("browseName"),
         QJsonObject{{QStringLiteral("namespaceIndex"), 1}, {QStringLiteral("name"), name}}},
        {QStringLiteral("displayName"), name},
        {QStringLiteral("browsePath"), QStringLiteral("/Objects/") + name},
        {QStringLiteral("variable"),
         QJsonObject{{QStringLiteral("dataType"),
                      QJsonObject{{QStringLiteral("nodeId"), dataTypeId},
                                  {QStringLiteral("name"), QStringLiteral("T")}}},
                     {QStringLiteral("valueRank"), valueRank}}},
    };
}

void SnapshotDiffTest::identicalSnapshotsHaveNoDifferences()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    const LoadedSnapshot left =
        snapshot(uris, {variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("i=12"))});

    const SnapshotDiffResult diff = diffSnapshots(left, left);
    QCOMPARE(diff.leftNodes, 1);
    QCOMPARE(diff.rightNodes, 1);
    QVERIFY(diff.onlyLeft.isEmpty());
    QVERIFY(diff.onlyRight.isEmpty());
    QVERIFY(diff.changed.isEmpty());
}

void SnapshotDiffTest::matchesAcrossNamespaceIndices()
{
    const QString ua = QStringLiteral("http://opcfoundation.org/UA/");
    // Left: urn:a is namespace 4 (with urn:x at 1); right: urn:a is namespace 2.
    const LoadedSnapshot left = snapshot(
        {ua, QStringLiteral("urn:x"), QStringLiteral("urn:y"), QStringLiteral("urn:z"),
         QStringLiteral("urn:a")},
        {variable(QStringLiteral("ns=4;s=X"), QStringLiteral("X"), QStringLiteral("ns=4;i=7"))});
    QJsonObject rightNode =
        variable(QStringLiteral("ns=2;s=X"), QStringLiteral("X"), QStringLiteral("ns=2;i=7"));
    QJsonObject browseName = rightNode.value(QStringLiteral("browseName")).toObject();
    browseName.insert(QStringLiteral("namespaceIndex"), 1);
    rightNode.insert(QStringLiteral("browseName"), browseName);
    const LoadedSnapshot right =
        snapshot({ua, QStringLiteral("urn:x"), QStringLiteral("urn:a")}, {rightNode});

    const SnapshotDiffResult diff = diffSnapshots(left, right);
    QVERIFY(diff.onlyLeft.isEmpty());
    QVERIFY(diff.onlyRight.isEmpty());
    QVERIFY2(diff.changed.isEmpty(),
             diff.changed.isEmpty() ? "" : qPrintable(diff.changed.first().fields.first().field));
}

void SnapshotDiffTest::reportsMissingAndAddedNodes()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    const LoadedSnapshot left = snapshot(
        uris, {variable(QStringLiteral("ns=1;s=A"), QStringLiteral("A"), QStringLiteral("i=1")),
               variable(QStringLiteral("ns=1;s=B"), QStringLiteral("B"), QStringLiteral("i=1"))});
    const LoadedSnapshot right = snapshot(
        uris, {variable(QStringLiteral("ns=1;s=B"), QStringLiteral("B"), QStringLiteral("i=1")),
               variable(QStringLiteral("ns=1;s=C"), QStringLiteral("C"), QStringLiteral("i=1"))});

    const SnapshotDiffResult diff = diffSnapshots(left, right);
    QCOMPARE(diff.onlyLeft.size(), 1);
    QCOMPARE(diff.onlyLeft.first().key, QStringLiteral("nsu=urn:a;s=A"));
    QCOMPARE(diff.onlyLeft.first().leftNodeId, QStringLiteral("ns=1;s=A"));
    QCOMPARE(diff.onlyRight.size(), 1);
    QCOMPARE(diff.onlyRight.first().key, QStringLiteral("nsu=urn:a;s=C"));
    QCOMPARE(diff.onlyRight.first().rightNodeId, QStringLiteral("ns=1;s=C"));
    QVERIFY(diff.changed.isEmpty());
}

void SnapshotDiffTest::reportsChangedDataTypeByUri()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    const LoadedSnapshot left = snapshot(
        uris, {variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("ns=1;i=1"))});
    const LoadedSnapshot right = snapshot(
        uris, {variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("ns=1;i=2"))});

    const SnapshotDiffResult diff = diffSnapshots(left, right);
    QCOMPARE(diff.changed.size(), 1);
    const SnapshotNodeDiff &node = diff.changed.first();
    QCOMPARE(node.key, QStringLiteral("nsu=urn:a;s=X"));
    QCOMPARE(node.browsePath, QStringLiteral("/Objects/X"));
    QCOMPARE(node.fields.size(), 1);
    QCOMPARE(node.fields.first().field, QStringLiteral("variable.dataType.nodeId"));
    QCOMPARE(node.fields.first().left, QJsonValue(QStringLiteral("nsu=urn:a;i=1")));
    QCOMPARE(node.fields.first().right, QJsonValue(QStringLiteral("nsu=urn:a;i=2")));
}

void SnapshotDiffTest::ignoresValueWhenOneSideHasNone()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    QJsonObject withValue = variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("i=6"));
    QJsonObject variableObject = withValue.value(QStringLiteral("variable")).toObject();
    variableObject.insert(QStringLiteral("value"),
                          QJsonObject{{QStringLiteral("status"), QStringLiteral("Good")},
                                      {QStringLiteral("variantType"), QStringLiteral("Int32")},
                                      {QStringLiteral("data"), 5}});
    withValue.insert(QStringLiteral("variable"), variableObject);
    const QJsonObject withoutValue =
        variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("i=6"));

    QVERIFY(diffSnapshots(snapshot(uris, {withValue}), snapshot(uris, {withoutValue})).changed.isEmpty());

    QJsonObject otherValue = withValue;
    QJsonObject otherVariable = otherValue.value(QStringLiteral("variable")).toObject();
    QJsonObject value = otherVariable.value(QStringLiteral("value")).toObject();
    value.insert(QStringLiteral("data"), 6);
    otherVariable.insert(QStringLiteral("value"), value);
    otherValue.insert(QStringLiteral("variable"), otherVariable);
    const SnapshotDiffResult diff =
        diffSnapshots(snapshot(uris, {withValue}), snapshot(uris, {otherValue}));
    QCOMPARE(diff.changed.size(), 1);
    QCOMPARE(diff.changed.first().fields.first().field, QStringLiteral("variable.value.data"));
}

void SnapshotDiffTest::uriNodeKeyForms()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:x"),
                           QStringLiteral("urn:y"), QStringLiteral("urn:z"), QStringLiteral("urn:a")};
    QCOMPARE(uriNodeKey(QStringLiteral("i=85"), uris), QStringLiteral("i=85"));
    QCOMPARE(uriNodeKey(QStringLiteral("ns=0;i=85"), uris), QStringLiteral("i=85"));
    QCOMPARE(uriNodeKey(QStringLiteral("ns=4;s=|var|A.B"), uris),
             QStringLiteral("nsu=urn:a;s=|var|A.B"));
    QCOMPARE(uriNodeKey(QStringLiteral("ns=9;i=1"), uris), QStringLiteral("ns=9;i=1"));
    QCOMPARE(uriNodeKey(QString(), uris), QString());
}

void SnapshotDiffTest::jsonTruncatesEntries()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    QList<QJsonObject> leftNodes;
    QList<QJsonObject> rightNodes;
    for (const QString &name : {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")}) {
        leftNodes.append(variable(QStringLiteral("ns=1;s=") + name, name, QStringLiteral("i=1"), -1));
        rightNodes.append(variable(QStringLiteral("ns=1;s=") + name, name, QStringLiteral("i=1"), 1));
    }
    const SnapshotDiffResult diff = diffSnapshots(snapshot(uris, leftNodes), snapshot(uris, rightNodes));
    QCOMPARE(diff.changed.size(), 3);

    const QJsonObject limited = snapshotDiffToJson(diff, 2);
    QCOMPARE(limited.value(QStringLiteral("format")).toString(),
             QStringLiteral("opcuamanager.snapshot-diff"));
    QCOMPARE(limited.value(QStringLiteral("formatVersion")).toInt(), 1);
    QCOMPARE(limited.value(QStringLiteral("changed")).toArray().size(), 2);
    QVERIFY(limited.value(QStringLiteral("truncated")).toBool());
    const QJsonObject summary = limited.value(QStringLiteral("summary")).toObject();
    QCOMPARE(summary.value(QStringLiteral("changed")).toInt(), 3);
    QCOMPARE(summary.value(QStringLiteral("leftNodes")).toInt(), 3);

    const QJsonObject full = snapshotDiffToJson(diff, 0);
    QCOMPARE(full.value(QStringLiteral("changed")).toArray().size(), 3);
    QVERIFY(!full.value(QStringLiteral("truncated")).toBool());
}

void SnapshotDiffTest::diffComparesOutcomesOnlyWhenBothHaveThem()
{
    const QStringList uris{QStringLiteral("http://opcfoundation.org/UA/"), QStringLiteral("urn:a")};
    const QJsonObject good =
        variable(QStringLiteral("ns=1;s=X"), QStringLiteral("X"), QStringLiteral("i=6"));
    QJsonObject failed = good;
    failed.insert(QStringLiteral("browse"),
                  QJsonObject{{QStringLiteral("state"), QStringLiteral("failed")},
                              {QStringLiteral("status"), QStringLiteral("BadTimeout")}});

    LoadedSnapshot v2Good = snapshot(uris, {good});
    v2Good.header.insert(QStringLiteral("formatVersion"), 2);
    LoadedSnapshot v2Failed = snapshot(uris, {failed});
    v2Failed.header.insert(QStringLiteral("formatVersion"), 2);
    const SnapshotDiffResult both = diffSnapshots(v2Good, v2Failed);
    QCOMPARE(both.changed.size(), 1);
    QCOMPARE(both.changed.first().fields.first().field, QStringLiteral("browse"));

    LoadedSnapshot v1Good = snapshot(uris, {good});
    v1Good.header.insert(QStringLiteral("formatVersion"), 1);
    QVERIFY(diffSnapshots(v1Good, v2Failed).changed.isEmpty());
}

QTEST_GUILESS_MAIN(SnapshotDiffTest)

#include "tst_snapshotdiff.moc"
