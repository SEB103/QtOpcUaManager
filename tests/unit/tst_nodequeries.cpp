// Unit test for the agent's node queries over a snapshot model: reference
// resolution, find, browse, describe and merging browse results.

#include <QtTest>

#include "agent/nodequeries.h"
#include "twintestdocument.h"

using namespace Agent;
using namespace TwinTest;

namespace {

const QString kV = QStringLiteral("ns=2;s=|var|PLC 1.App.V");
const QString kAfb = QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb");
const QString kAfb1 = QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb[1]");
const QString kAfb1X = QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb[1].x");
const QString kAfb1Y = QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb[1].y");
const QString kAfbPlain = QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb1");
const QString kCount = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Count");
const QString kPanel = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel");
const QString kPanelOn = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel.xOn");
const QString kPanelProp = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel.Info");

/*!
 * \internal
 * \brief Returns an object node \a nodeId named \a name below \a parent.
 * \param nodeId NodeId of the object.
 * \param parent Parent NodeId; empty for the root.
 * \param name BrowseName text.
 * \param browseIndex Position in the parent's Browse result.
 */
QJsonObject object(const QString &nodeId, const QString &parent, const QString &name, int browseIndex)
{
    QJsonObject node{{QStringLiteral("nodeId"), nodeId},
                     {QStringLiteral("browseName"),
                      QJsonObject{{QStringLiteral("namespaceIndex"), 2}, {QStringLiteral("name"), name}}},
                     {QStringLiteral("displayName"), name},
                     {QStringLiteral("nodeClass"), QStringLiteral("Object")},
                     {QStringLiteral("referenceTypeId"), QStringLiteral("ns=0;i=47")},
                     {QStringLiteral("typeDefinition"), QStringLiteral("ns=0;i=58")}};
    if (!parent.isEmpty())
        node.insert(QStringLiteral("parentNodeId"), parent);
    if (browseIndex >= 0)
        node.insert(QStringLiteral("browseIndex"), browseIndex);
    return node;
}

/*!
 * \internal
 * \brief Returns the model of a small CODESYS-like application below V.
 */
Twin::TwinModel model()
{
    QJsonObject y = variable(kAfb1Y, kAfb1, QStringLiteral("y"), QStringLiteral("ns=0;i=4"), 1,
                             TwinTest::value(2, QStringLiteral("Int16")));
    QJsonObject yVariable = y.value(QStringLiteral("variable")).toObject();
    yVariable.insert(QStringLiteral("userAccessLevel"),
                     QJsonArray{QStringLiteral("CurrentRead"), QStringLiteral("CurrentWrite")});
    y.insert(QStringLiteral("variable"), yVariable);
    QJsonObject property = variable(kPanelProp, kPanel, QStringLiteral("Info"),
                                    QStringLiteral("ns=0;i=12"), 1,
                                    TwinTest::value(QStringLiteral("i"), QStringLiteral("String")));
    property.insert(QStringLiteral("referenceTypeId"), QStringLiteral("ns=0;i=46"));
    QJsonObject document = TwinTest::document(
        {object(kV, QString(), QStringLiteral("V"), -1),
         object(kAfb, kV, QStringLiteral("afb"), 0),
         object(kAfb1, kAfb, QStringLiteral("afb[1]"), 0),
         variable(kAfb1X, kAfb1, QStringLiteral("x"), QStringLiteral("ns=0;i=4"), 0,
                  TwinTest::value(1, QStringLiteral("Int16"))),
         y,
         object(kAfbPlain, kV, QStringLiteral("afb1"), 1),
         variable(kCount, kV, QStringLiteral("Count"), QStringLiteral("ns=0;i=6"), 2,
                  TwinTest::value(5, QStringLiteral("Int32"))),
         variable(kPanel, kV, QStringLiteral("Panel"), QStringLiteral("ns=1;i=3000"), 3,
                  TwinTest::body(QByteArray::fromHex("0102"), QStringLiteral("ns=1;i=3001"))),
         variable(kPanelOn, kPanel, QStringLiteral("xOn"), QStringLiteral("ns=0;i=1"), 0,
                  TwinTest::value(true, QStringLiteral("Boolean"))),
         property},
        {dataType(QStringLiteral("ns=0;i=4"), QStringLiteral("Int16"), QStringLiteral("Int16")),
         dataType(QStringLiteral("ns=0;i=6"), QStringLiteral("Int32"), QStringLiteral("Int32")),
         dataType(QStringLiteral("ns=0;i=1"), QStringLiteral("Boolean"), QStringLiteral("Boolean")),
         dataType(QStringLiteral("ns=0;i=12"), QStringLiteral("String"), QStringLiteral("String")),
         dataType(QStringLiteral("ns=1;i=3000"), QStringLiteral("ST_Panel"), QStringLiteral("Structure"))});
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootNodeId"), kV);
    document.insert(QStringLiteral("scope"), scope);
    document.insert(QStringLiteral("diagnostics"),
                    QJsonArray{QJsonObject{{QStringLiteral("nodeId"), kCount},
                                           {QStringLiteral("errors"),
                                            QJsonArray{QStringLiteral("ArrayDimensions: BadAttributeIdInvalid")}}}});
    Twin::TwinModel parsed;
    QString error;
    if (!Twin::parseModel(document, &parsed, &error))
        qFatal("fixture model does not parse: %s", qPrintable(error));
    return parsed;
}

/*!
 * \internal
 * \brief Returns the NodeIds of the summaries in \a array.
 * \param array nodeSummary() objects.
 */
QStringList idsOf(const QJsonArray &array)
{
    QStringList ids;
    for (const QJsonValue &entry : array)
        ids.append(entry.toObject().value(QStringLiteral("nodeId")).toString());
    return ids;
}

} // namespace

/*! Verifies Agent's node queries on a CODESYS-like model. */
class NodeQueriesTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A NodeId, its nsu= form and a path resolve to the same node. */
    void resolvesAllThreeForms();
    /*! Paths with brackets and spaces in identifiers resolve. */
    void pathWithBracketsAndSpaces();
    /*! An unknown path names the segment that was not found. */
    void unknownRefExplains();
    /*! Brackets in a pattern match literally. */
    void findGlobBracketsLiteral();
    /*! Patterns ignore case. */
    void findIsCaseInsensitive();
    /*! writable selects variables the session's user may write. */
    void findFiltersWritable();
    /*! The typeDefinition filter takes a NodeId, a CODESYS type name or its dotted tail. */
    void findFiltersTypeDefinition();
    /*! The examined node count is reported and the match list is cut at the limit. */
    void findCountsSearchedAndTruncates();
    /*! Children come in browse order. */
    void browseOrdersByBrowseIndex();
    /*! Two levels nest the grandchildren. */
    void browseDepthTwo();
    /*! Members of a structure exclude its properties. */
    void describeNodeListsMembersWithoutProperties();
    /*! Attribute errors of the snapshot are shown. */
    void describeNodeCarriesAttributeErrors();
    /*! AccessLevel bits become words. */
    void accessWordsForMask();
    /*! Merging adds new nodes and refreshes known ones. */
    void mergeAddsAndRefreshes();
    /*! A child whose own children were never browsed has an unknown (null) childCount. */
    void browseUnbrowsedChildCountIsNull();
    /*! Merging a shallower piece keeps the browsed state of a node browsed before. */
    void mergeKeepsBrowsedState();
    /*! The answers say whether the children are in the server's order or in file order. */
    void reportsWhereTheChildOrderComesFrom();
};

void NodeQueriesTest::resolvesAllThreeForms()
{
    const Twin::TwinModel m = model();
    QString error;
    const qsizetype byId = resolveNode(m, kV, kAfb1X, &error);
    QVERIFY2(byId >= 0, qPrintable(error));
    QCOMPARE(resolveNode(m, kV, QStringLiteral("nsu=urn:test:vars;s=|var|PLC 1.App.V.afb[1].x"), &error), byId);
    QCOMPARE(resolveNode(m, kV, QStringLiteral("/afb/afb[1]/x"), &error), byId);
    QCOMPARE(resolveNode(m, kV, QStringLiteral("/V/afb/afb[1]/x"), &error), byId);
    QCOMPARE(nsuForm(m, kAfb1X), QStringLiteral("nsu=urn:test:vars;s=|var|PLC 1.App.V.afb[1].x"));
    QCOMPARE(nsuForm(m, QStringLiteral("ns=0;i=85")), QStringLiteral("ns=0;i=85"));
    QCOMPARE(pathOf(m, byId), QStringLiteral("/V/afb/afb[1]/x"));
}

void NodeQueriesTest::pathWithBracketsAndSpaces()
{
    const Twin::TwinModel m = model();
    QString error;
    const qsizetype index = resolveNode(m, kV, QStringLiteral("/afb/afb[1]"), &error);
    QVERIFY2(index >= 0, qPrintable(error));
    QCOMPARE(m.nodes.at(index).nodeId, kAfb1);
}

void NodeQueriesTest::unknownRefExplains()
{
    const Twin::TwinModel m = model();
    QString error;
    QCOMPARE(resolveNode(m, kV, QStringLiteral("/afb/afb[9]/x"), &error), qsizetype(-1));
    QVERIFY2(error.contains(QStringLiteral("afb[9]")), qPrintable(error));
    QCOMPARE(resolveNode(m, kV, QStringLiteral("ns=2;s=nope"), &error), qsizetype(-1));
    QVERIFY2(error.contains(QStringLiteral("ns=2;s=nope")), qPrintable(error));
    QCOMPARE(resolveNode(m, kV, QStringLiteral("nsu=urn:unknown;s=x"), &error), qsizetype(-1));
    QVERIFY2(error.contains(QStringLiteral("urn:unknown")), qPrintable(error));
}

void NodeQueriesTest::findGlobBracketsLiteral()
{
    const Twin::TwinModel m = model();
    FindFilter filter;
    filter.pattern = QStringLiteral("afb[1]*");
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), QStringList{kAfb1});
    filter.pattern = QStringLiteral("*afb[1]/*");
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), (QStringList{kAfb1X, kAfb1Y}));
    filter.pattern = QStringLiteral("afb?");
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), QStringList{kAfbPlain});
}

void NodeQueriesTest::findIsCaseInsensitive()
{
    const Twin::TwinModel m = model();
    FindFilter filter;
    filter.pattern = QStringLiteral("*count*");
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), QStringList{kCount});
}

void NodeQueriesTest::findFiltersWritable()
{
    const Twin::TwinModel m = model();
    FindFilter filter;
    filter.writable = true;
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), QStringList{kAfb1Y});
    filter.writable = std::nullopt;
    filter.nodeClass = QStringLiteral("variable");
    filter.dataType = QStringLiteral("Int16");
    QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), (QStringList{kAfb1X, kAfb1Y}));
}

void NodeQueriesTest::findFiltersTypeDefinition()
{
    Twin::TwinModel m = model();
    const QString axis = QStringLiteral("ns=2;s=|type|PLC 1.App.FB_Axis");
    m.nodes[m.indexOf(kAfb1)].typeDefinitionId = axis;
    FindFilter filter;
    for (const QString &wanted : {axis, QStringLiteral("FB_Axis"), QStringLiteral("app.fb_axis")}) {
        filter.typeDefinition = wanted;
        QCOMPARE(idsOf(findNodes(m, m.indexOf(kV), filter).matches), QStringList{kAfb1});
    }
    filter.typeDefinition = QStringLiteral("Axis");
    QVERIFY(findNodes(m, m.indexOf(kV), filter).matches.isEmpty());
}

void NodeQueriesTest::findCountsSearchedAndTruncates()
{
    const Twin::TwinModel m = model();
    FindFilter filter;
    filter.limit = 2;
    const FindResult result = findNodes(m, m.indexOf(kV), filter);
    QCOMPARE(result.matches.size(), 2);
    QVERIFY(result.truncated);
    QCOMPARE(result.searched, int(m.nodes.size()));
}

void NodeQueriesTest::browseOrdersByBrowseIndex()
{
    const Twin::TwinModel m = model();
    bool truncated = true;
    const QJsonArray children = browseChildren(m, m.indexOf(kV), 1, 100, &truncated);
    QCOMPARE(idsOf(children), (QStringList{kAfb, kAfbPlain, kCount, kPanel}));
    QVERIFY(!truncated);
    QVERIFY(!children.first().toObject().contains(QStringLiteral("children")));
    browseChildren(m, m.indexOf(kV), 1, 2, &truncated);
    QVERIFY(truncated);
}

void NodeQueriesTest::browseDepthTwo()
{
    const Twin::TwinModel m = model();
    bool truncated = false;
    const QJsonArray children = browseChildren(m, m.indexOf(kV), 2, 100, &truncated);
    QCOMPARE(idsOf(children.first().toObject().value(QStringLiteral("children")).toArray()),
             QStringList{kAfb1});
}

void NodeQueriesTest::describeNodeListsMembersWithoutProperties()
{
    const Twin::TwinModel m = model();
    const QJsonObject panel = describeNode(m, m.indexOf(kPanel));
    QCOMPARE(panel.value(QStringLiteral("nodeId")).toString(), kPanel);
    QCOMPARE(panel.value(QStringLiteral("nodeClass")).toString(), QStringLiteral("Variable"));
    QCOMPARE(panel.value(QStringLiteral("dataType")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("ST_Panel"));
    QCOMPARE(idsOf(panel.value(QStringLiteral("members")).toArray()), QStringList{kPanelOn});
    QCOMPARE(panel.value(QStringLiteral("properties")).toArray().first().toObject()
                 .value(QStringLiteral("name")).toString(),
             QStringLiteral("Info"));
    QCOMPARE(panel.value(QStringLiteral("parent")).toString(), kV);
    QCOMPARE(panel.value(QStringLiteral("value")).toObject().value(QStringLiteral("variantType")).toString(),
             QStringLiteral("ExtensionObject"));

    const QJsonObject count = describeNode(m, m.indexOf(kCount));
    QCOMPARE(count.value(QStringLiteral("value")).toObject().value(QStringLiteral("data")).toInteger(), 5);
}

void NodeQueriesTest::describeNodeCarriesAttributeErrors()
{
    const Twin::TwinModel m = model();
    const QJsonObject count = describeNode(m, m.indexOf(kCount));
    QCOMPARE(count.value(QStringLiteral("attributeErrors")).toArray().first().toString(),
             QStringLiteral("ArrayDimensions: BadAttributeIdInvalid"));
    QCOMPARE(count.value(QStringLiteral("access")).toObject().value(QStringLiteral("words")).toArray(),
             (QJsonArray{QStringLiteral("read"), QStringLiteral("write")}));
    QCOMPARE(count.value(QStringLiteral("access")).toObject().value(QStringLiteral("userWords")).toArray(),
             QJsonArray{QStringLiteral("read")});
}

void NodeQueriesTest::accessWordsForMask()
{
    QCOMPARE(accessWords(0x03), (QStringList{QStringLiteral("read"), QStringLiteral("write")}));
    QCOMPARE(accessWords(0x04), QStringList{QStringLiteral("historyRead")});
    QVERIFY(accessWords(0).isEmpty());
}

void NodeQueriesTest::mergeAddsAndRefreshes()
{
    Twin::TwinModel cache = model();
    const qsizetype before = cache.nodes.size();

    QJsonObject document = TwinTest::document(
        {variable(kCount, kV, QStringLiteral("Count"), QStringLiteral("ns=0;i=6"), 2,
                  TwinTest::value(9, QStringLiteral("Int32"))),
         variable(QStringLiteral("ns=2;s=|var|PLC 1.App.V.afb1.z"), kAfbPlain, QStringLiteral("z"),
                  QStringLiteral("ns=0;i=6"), 0, TwinTest::value(3, QStringLiteral("Int32")))});
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootNodeId"), kAfbPlain);
    document.insert(QStringLiteral("scope"), scope);
    Twin::TwinModel piece;
    QString error;
    QVERIFY2(Twin::parseModel(document, &piece, &error), qPrintable(error));

    mergeModel(&cache, piece);
    QCOMPARE(cache.nodes.size(), before + 1);
    QCOMPARE(cache.nodes.at(cache.indexOf(kCount)).value.toLongLong(), 9);
    QCOMPARE(cache.indexOf(kV) >= 0, true);
    QCOMPARE(cache.childrenOf(kAfbPlain).size(), 1);
    QCOMPARE(cache.rootNodeId, kV);
}

void NodeQueriesTest::browseUnbrowsedChildCountIsNull()
{
    Twin::TwinModel m = model();
    m.nodes[m.indexOf(kAfbPlain)].browseComplete = false;
    bool truncated = false;
    const QJsonArray children = browseChildren(m, m.indexOf(kV), 1, 100, &truncated);
    QJsonObject plain;
    QJsonObject count;
    for (const QJsonValue &child : children) {
        const QJsonObject entry = child.toObject();
        if (entry.value(QStringLiteral("nodeId")).toString() == kAfbPlain)
            plain = entry;
        if (entry.value(QStringLiteral("nodeId")).toString() == kCount)
            count = entry;
    }
    QVERIFY(plain.contains(QStringLiteral("childCount")));
    QVERIFY(plain.value(QStringLiteral("childCount")).isNull());
    QCOMPARE(count.value(QStringLiteral("childCount")).toInt(-1), 0);
}

void NodeQueriesTest::mergeKeepsBrowsedState()
{
    Twin::TwinModel cache = model();
    Twin::TwinModel piece;
    Twin::TwinNode shallow = cache.nodes.at(cache.indexOf(kAfb));
    shallow.browseComplete = false;
    piece.nodes.append(shallow);
    mergeModel(&cache, piece);
    QVERIFY(cache.nodes.at(cache.indexOf(kAfb)).browseComplete);
    QCOMPARE(cache.childrenOf(kAfb).size(), 1);
}

void NodeQueriesTest::reportsWhereTheChildOrderComesFrom()
{
    const Twin::TwinModel m = model();
    QCOMPARE(childOrder(m, m.indexOf(kV)), QStringLiteral("browse"));
    QCOMPARE(describeNode(m, m.indexOf(kPanel)).value(QStringLiteral("order")).toString(),
             QStringLiteral("browse"));
    QVERIFY(!describeNode(m, m.indexOf(kCount)).contains(QStringLiteral("order")));
    bool truncated = false;
    const QJsonArray nested = browseChildren(m, m.indexOf(kV), 2, 100, &truncated);
    QCOMPARE(nested.first().toObject().value(QStringLiteral("order")).toString(),
             QStringLiteral("browse"));

    // A format 1 snapshot carries no browse index: the order is the file's.
    const QString rootId = QStringLiteral("ns=2;s=Root");
    Twin::TwinModel old;
    QString error;
    QVERIFY2(Twin::parseModel(
                 TwinTest::document({object(rootId, QString(), QStringLiteral("Root"), -1),
                                     object(QStringLiteral("ns=2;s=Root.b"), rootId, QStringLiteral("b"), -1),
                                     object(QStringLiteral("ns=2;s=Root.a"), rootId, QStringLiteral("a"), -1)}),
                 &old, &error),
             qPrintable(error));
    QCOMPARE(childOrder(old, old.indexOf(rootId)), QStringLiteral("file"));
    QCOMPARE(describeNode(old, old.indexOf(rootId)).value(QStringLiteral("order")).toString(),
             QStringLiteral("file"));
}

QTEST_GUILESS_MAIN(NodeQueriesTest)

#include "tst_nodequeries.moc"
