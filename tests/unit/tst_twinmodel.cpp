// Unit test for reading a snapshot into the twin model: nodes, namespaces,
// access levels, values and older snapshots without twin facts.

#include <QtTest>

#include <algorithm>

#include "serverproject/twinmodel.h"
#include "serverproject/twinproject.h"
#include "twintestdocument.h"

using namespace TwinTest;

/*! Verifies Twin::parseModel() and Twin::valueFromJson(). */
class TwinModelTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Nodes, parents, browse order and the NamespaceArray are read. */
    void parsesNodesAndNamespaces();
    /*! AccessLevel name lists become bit masks. */
    void mapsAccessLevels();
    /*! Values are decoded by their received type. */
    void decodesValues();
    /*! A snapshot without twin facts is accepted and says so. */
    void readsSnapshotWithoutTwinFacts();
    /*! A document of another format is rejected. */
    void rejectsForeignFormat();
    /*! A type catalog entry whose attributes were never read is left out. */
    void dropsCatalogEntriesWithoutNodeClass();
    /*! Definitions, attribute errors, creation time, root path and completion are kept. */
    void parseKeepsQueryFacts();
    /*! The type dictionaries are read with their values and references. */
    void parsesTypeDictionaries();
    /*! What is missing of the type dictionaries is named as a simplification. */
    void namesMissingDictionaries();
    /*! Children come in browse order, those without an index after, in file order. */
    void ordersChildrenByBrowseIndex();
    /*! The browse-order simplifications are named only when they apply, with counts. */
    void namesBrowseOrderSimplifications();
};

void TwinModelTest::parsesNodesAndNamespaces()
{
    QJsonObject root = variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"),
                                QStringLiteral("ns=0;i=6"), -1, value(1, QStringLiteral("Int32")));
    QJsonObject child = variable(QStringLiteral("ns=2;s=Root.A"), QStringLiteral("ns=2;s=Root"),
                                 QStringLiteral("A"), QStringLiteral("ns=0;i=6"), 3,
                                 value(2, QStringLiteral("Int32")));
    QJsonObject document = TwinTest::document({root, child});
    document.insert(QStringLiteral("ancestors"),
                    QJsonArray{QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;s=App")},
                                           {QStringLiteral("nodeClass"), QStringLiteral("Object")},
                                           {QStringLiteral("referenceTypeId"),
                                            QStringLiteral("ns=0;i=35")}},
                               QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;s=Root")},
                                           {QStringLiteral("referenceTypeId"),
                                            QStringLiteral("ns=0;i=47")}}});
    Twin::TwinModel model;
    QString error;
    QVERIFY2(Twin::parseModel(document, &model, &error), qPrintable(error));
    QCOMPARE(model.namespaceUris,
             (QStringList{QStringLiteral("http://opcfoundation.org/UA/"),
                          QStringLiteral("urn:test:app"), QStringLiteral("urn:test:vars")}));
    QCOMPARE(model.rootNodeId, QStringLiteral("ns=2;s=Root"));
    QCOMPARE(model.nodes.size(), 2);
    const Twin::TwinNode &a = model.nodes.at(model.indexOf(QStringLiteral("ns=2;s=Root.A")));
    QCOMPARE(a.parentNodeId, QStringLiteral("ns=2;s=Root"));
    QCOMPARE(a.browseIndex, 3);
    QCOMPARE(a.nodeClass, 2);
    QCOMPARE(a.referenceTypeId, QStringLiteral("ns=0;i=47"));
    QCOMPARE(model.childrenOf(QStringLiteral("ns=2;s=Root")).size(), 1);
    QCOMPARE(model.ancestors.size(), 2);
    QCOMPARE(model.ancestors.at(0).nodeClass, 1);
    QVERIFY(model.hasTwinFacts);
    QVERIFY(model.complete);
    QVERIFY(model.includeValues);
}

void TwinModelTest::mapsAccessLevels()
{
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(
        document({variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"),
                           QStringLiteral("ns=0;i=6"), -1, value(1, QStringLiteral("Int32")))}),
        &model, &error));
    QCOMPARE(model.nodes.first().accessLevel, quint8(3));
    QCOMPARE(model.nodes.first().userAccessLevel, quint8(1));
}

void TwinModelTest::decodesValues()
{
    QCOMPARE(Twin::valueFromJson(4000000000.0, QStringLiteral("UInt32")).toULongLong(),
             4000000000ull);
    QCOMPARE(Twin::valueFromJson(QStringLiteral("-9000000000"), QStringLiteral("Int64")).toLongLong(),
             -9000000000ll);
    QCOMPARE(Twin::valueFromJson(QStringLiteral("abc"), QStringLiteral("String")).toString(),
             QStringLiteral("abc"));
    QCOMPARE(Twin::valueFromJson(QStringLiteral("AQI="), QStringLiteral("ByteString")).toByteArray(),
             QByteArray("\x01\x02", 2));
    QVERIFY(std::isnan(Twin::valueFromJson(QStringLiteral("NaN"), QStringLiteral("Float")).toDouble()));
    const QVariant text = Twin::valueFromJson(
        QJsonObject{{QStringLiteral("locale"), QStringLiteral("en")},
                    {QStringLiteral("text"), QStringLiteral("Hi")}},
        QStringLiteral("LocalizedText"));
    QCOMPARE(text.toMap().value(QStringLiteral("text")).toString(), QStringLiteral("Hi"));
    const QVariant list = Twin::valueFromJson(QJsonArray{1, 2, 3}, QStringLiteral("Int16"));
    QCOMPARE(list.toList().size(), 3);
    QCOMPARE(list.toList().at(2).toLongLong(), 3ll);
    const QVariant body = Twin::valueFromJson(
        QJsonObject{{QStringLiteral("body"), QStringLiteral("AQI=")},
                    {QStringLiteral("encodingTypeId"), QStringLiteral("ns=2;i=9")}},
        QStringLiteral("ExtensionObject"));
    QCOMPARE(body.toMap().value(QStringLiteral("body")).toByteArray(), QByteArray("\x01\x02", 2));
    QCOMPARE(body.toMap().value(QStringLiteral("encodingTypeId")).toString(),
             QStringLiteral("ns=2;i=9"));
}

void TwinModelTest::readsSnapshotWithoutTwinFacts()
{
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(
        document({variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"),
                           QStringLiteral("ns=0;i=6"), -1, value(1, QStringLiteral("Int32")))}),
        &model, &error));
    QVERIFY(!model.hasTwinFacts);
    QVERIFY(model.ancestors.isEmpty());
    QVERIFY(model.catalog.isEmpty());
}

void TwinModelTest::rejectsForeignFormat()
{
    QJsonObject foreign = document({});
    foreign.insert(QStringLiteral("format"), QStringLiteral("something.else"));
    Twin::TwinModel model;
    QString error;
    QVERIFY(!Twin::parseModel(foreign, &model, &error));
    QVERIFY(!error.isEmpty());
}

void TwinModelTest::dropsCatalogEntriesWithoutNodeClass()
{
    QJsonObject document = TwinTest::document({});
    document.insert(
        QStringLiteral("typeCatalog"),
        QJsonArray{QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;i=1")},
                               {QStringLiteral("nodeClass"), QStringLiteral("0")},
                               {QStringLiteral("browseName"),
                                QJsonObject{{QStringLiteral("namespaceIndex"), 0},
                                            {QStringLiteral("name"), QString()}}}},
                   QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;i=2")},
                               {QStringLiteral("nodeClass"), QStringLiteral("ObjectType")},
                               {QStringLiteral("browseName"),
                                QJsonObject{{QStringLiteral("namespaceIndex"), 2},
                                            {QStringLiteral("name"), QStringLiteral("FB")}}}}});
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(document, &model, &error));
    QCOMPARE(model.catalog.size(), 1);
    QCOMPARE(model.catalog.first().nodeId, QStringLiteral("ns=2;i=2"));
}

void TwinModelTest::parseKeepsQueryFacts()
{
    QJsonObject document = TwinTest::document(
        {variable(QStringLiteral("ns=2;s=Root.A"), QString(), QStringLiteral("A"),
                  QStringLiteral("ns=0;i=6"), 0,
                  TwinTest::value(5, QStringLiteral("Int32")))});
    const QJsonObject definition{
        {QStringLiteral("fields"),
         QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("x")}}}}};
    document.insert(
        QStringLiteral("typeCatalog"),
        QJsonArray{QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;i=7")},
                               {QStringLiteral("nodeClass"), QStringLiteral("DataType")},
                               {QStringLiteral("browseName"),
                                QJsonObject{{QStringLiteral("namespaceIndex"), 2},
                                            {QStringLiteral("name"), QStringLiteral("ST_X")}}},
                               {QStringLiteral("definition"), definition}}});
    document.insert(
        QStringLiteral("diagnostics"),
        QJsonArray{QJsonObject{{QStringLiteral("nodeId"), QStringLiteral("ns=2;s=Root.A")},
                               {QStringLiteral("browsePath"), QStringLiteral("/Root/A")},
                               {QStringLiteral("errors"),
                                QJsonArray{QStringLiteral("DataType: BadNotSupported")}}}});
    document.insert(QStringLiteral("created"), QStringLiteral("2026-12-03T10:11:12.000Z"));
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootBrowsePath"), QStringLiteral("/Root"));
    document.insert(QStringLiteral("scope"), scope);

    Twin::TwinModel model;
    QString error;
    QVERIFY2(Twin::parseModel(document, &model, &error), qPrintable(error));
    QCOMPARE(model.catalog.size(), 1);
    QCOMPARE(model.catalog.first().definition, definition);
    QCOMPARE(model.nodes.size(), 1);
    QCOMPARE(model.nodes.first().attributeErrors,
             QStringList{QStringLiteral("DataType: BadNotSupported")});
    QCOMPARE(model.created, QDateTime(QDate(2026, 12, 3), QTime(10, 11, 12), QTimeZone::UTC));
    QCOMPARE(model.rootBrowsePath, QStringLiteral("/Root"));
    QCOMPARE(model.completion.value(QStringLiteral("complete")).toBool(), true);
}

namespace {

/*!
 * \internal
 * \brief Returns a dictionary below OPC Binary and its description of ST_X.
 * \param descriptionOf Encodings naming the description.
 */
QJsonArray dictionaryNodes(const QJsonArray &descriptionOf)
{
    QJsonObject dictionary =
        variable(QStringLiteral("ns=2;i=900"), QStringLiteral("ns=0;i=93"), QStringLiteral("Dict"),
                 QStringLiteral("ns=0;i=15"), 0,
                 value(QString::fromLatin1(QByteArray("<a\0", 3).toBase64()),
                       QStringLiteral("ByteString")));
    dictionary.insert(QStringLiteral("typeDefinition"), QStringLiteral("ns=0;i=72"));
    QJsonObject description = variable(QStringLiteral("ns=2;i=901"), QStringLiteral("ns=2;i=900"),
                                       QStringLiteral("ST_X"), QStringLiteral("ns=0;i=12"), 0,
                                       value(QStringLiteral("ST_X"), QStringLiteral("String")));
    description.insert(QStringLiteral("typeDefinition"), QStringLiteral("ns=0;i=69"));
    if (!descriptionOf.isEmpty())
        description.insert(QStringLiteral("descriptionOf"), descriptionOf);
    return {dictionary, description};
}

/*!
 * \internal
 * \brief Returns the model of an empty snapshot with the type dictionaries \a dictionaries.
 * \param dictionaries The \c typeDictionaries member; undefined for none.
 * \param errors The \c completion.typeDictionaryErrors member.
 */
Twin::TwinModel dictionaryModel(const QJsonValue &dictionaries, int errors = 0)
{
    QJsonObject document = TwinTest::document({});
    if (!dictionaries.isUndefined())
        document.insert(QStringLiteral("typeDictionaries"), dictionaries);
    QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    if (errors > 0)
        completion.insert(QStringLiteral("typeDictionaryErrors"), errors);
    document.insert(QStringLiteral("completion"), completion);
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(document, &model, &error))
        qWarning("parse failed: %s", qPrintable(error));
    return model;
}

} // namespace

void TwinModelTest::parsesTypeDictionaries()
{
    const Twin::TwinModel model = dictionaryModel(
        dictionaryNodes({QStringLiteral("ns=2;i=7"), QStringLiteral("ns=2;i=8")}), 2);
    QVERIFY(model.hasTypeDictionaries);
    QVERIFY(model.nodes.isEmpty());
    QCOMPARE(model.dictionaryNodes.size(), 2);
    QCOMPARE(model.dictionaryNodes.at(0).parentNodeId, QStringLiteral("ns=0;i=93"));
    QCOMPARE(model.dictionaryNodes.at(0).value.toByteArray(), QByteArray("<a\0", 3));
    QCOMPARE(model.descriptions.size(), 2);
    QCOMPARE(model.descriptions.at(1).first, QStringLiteral("ns=2;i=8"));
    QCOMPARE(model.descriptions.at(1).second, QStringLiteral("ns=2;i=901"));
    QCOMPARE(model.typeDictionaryErrors, 2);
    QCOMPARE(model.dictionaryCount(), 1);
    QCOMPARE(model.descriptionCount(), 1);
    QCOMPARE(Twin::twinReport(model, {}).value(QStringLiteral("typeDictionaries")).toObject(),
             (QJsonObject{{QStringLiteral("dictionaries"), 1}, {QStringLiteral("descriptions"), 1}}));

    const Twin::TwinModel none = dictionaryModel(QJsonArray());
    QVERIFY(none.hasTypeDictionaries);
    QCOMPARE(none.dictionaryCount(), 0);
    QVERIFY(!dictionaryModel(QJsonValue(QJsonValue::Undefined)).hasTypeDictionaries);
}

void TwinModelTest::namesMissingDictionaries()
{
    const QString missing = QStringLiteral("the snapshot holds no type dictionary");
    const QString unreferenced = QStringLiteral(
        "the source does not say which type description belongs to which encoding");
    const QJsonArray referenced = dictionaryNodes({QStringLiteral("ns=2;i=7")});

    QVERIFY(Twin::knownSimplifications(dictionaryModel(QJsonValue(QJsonValue::Undefined)))
                .contains(missing));
    const QStringList complete = Twin::knownSimplifications(dictionaryModel(referenced));
    QVERIFY(!complete.contains(missing));
    QVERIFY(!complete.contains(unreferenced));
    QVERIFY(!Twin::knownSimplifications(dictionaryModel(QJsonArray())).contains(missing));
    QVERIFY(Twin::knownSimplifications(dictionaryModel(referenced, 2))
                .contains(QStringLiteral(
                    "2 type dictionary node(s) or reference(s) could not be read")));
    QVERIFY(Twin::knownSimplifications(dictionaryModel(dictionaryNodes({}))).contains(unreferenced));

    // A whole-server snapshot holds the dictionary among its nodes.
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(TwinTest::document(referenced), &model, &error));
    QVERIFY(!model.hasTypeDictionaries);
    QVERIFY(!Twin::knownSimplifications(model).contains(missing));
}

/*!
 * \internal
 * \brief Returns a model whose root has the children \a names with \a indexes, in that file order.
 *
 * An index below 0 leaves the child without a browse index.
 */
static Twin::TwinModel childrenModel(const QStringList &names, const QList<int> &indexes)
{
    const QString rootId = QStringLiteral("ns=2;s=Root");
    QJsonArray nodes{variable(rootId, QString(), QStringLiteral("Root"), QStringLiteral("ns=0;i=6"), -1,
                              value(0, QStringLiteral("Int32")))};
    for (qsizetype i = 0; i < names.size(); ++i) {
        nodes.append(variable(QStringLiteral("ns=2;s=Root.") + names.at(i), rootId, names.at(i),
                              QStringLiteral("ns=0;i=6"), indexes.at(i), value(1, QStringLiteral("Int32"))));
    }
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(TwinTest::document(nodes), &model, &error))
        qWarning("%s", qPrintable(error));
    return model;
}

/*!
 * \internal
 * \brief Returns the BrowseNames of \a indices of \a model.
 */
static QStringList namesOf(const Twin::TwinModel &model, const QList<qsizetype> &indices)
{
    QStringList names;
    for (const qsizetype index : indices)
        names.append(model.nodes.at(index).browseName);
    return names;
}

void TwinModelTest::ordersChildrenByBrowseIndex()
{
    const QString rootId = QStringLiteral("ns=2;s=Root");

    // The file lists siblings by name; the server declared them in reverse.
    const Twin::TwinModel reversed =
        childrenModel({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}, {2, 1, 0});
    QCOMPARE(namesOf(reversed, reversed.orderedChildren(rootId)),
             (QStringList{QStringLiteral("c"), QStringLiteral("b"), QStringLiteral("a")}));
    QVERIFY(reversed.hasBrowseOrder(rootId));

    // Children without an index follow the indexed ones in file order; ties keep file order.
    const Twin::TwinModel mixed = childrenModel(
        {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("d"),
         QStringLiteral("e"), QStringLiteral("f")},
        {2, -1, 0, 1, -1, 1});
    QCOMPARE(namesOf(mixed, mixed.orderedChildren(rootId)),
             (QStringList{QStringLiteral("c"), QStringLiteral("d"), QStringLiteral("f"),
                          QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("e")}));
    QVERIFY(!mixed.hasBrowseOrder(rootId));

    // A leaf has no order to doubt.
    QVERIFY(mixed.orderedChildren(QStringLiteral("ns=2;s=Root.a")).isEmpty());
    QVERIFY(mixed.hasBrowseOrder(QStringLiteral("ns=2;s=Root.a")));
}

void TwinModelTest::namesBrowseOrderSimplifications()
{
    const auto containsStart = [](const QStringList &list, const QString &start) {
        return std::any_of(list.cbegin(), list.cend(),
                           [&start](const QString &entry) { return entry.startsWith(start); });
    };
    const QString unindexed = QStringLiteral("2 node(s) have no captured browse index");
    const QString beyond = QStringLiteral("1 node(s) have more than 16 children of one reference type");

    const QStringList ordered = Twin::knownSimplifications(
        childrenModel({QStringLiteral("a"), QStringLiteral("b")}, {1, 0}));
    QVERIFY(!containsStart(ordered, QStringLiteral("browse order")));
    QVERIFY(!ordered.join(QLatin1Char('\n')).contains(QStringLiteral("browse index")));
    QVERIFY(!ordered.join(QLatin1Char('\n')).contains(QStringLiteral("more than 16 children")));

    QVERIFY(containsStart(Twin::knownSimplifications(childrenModel(
                              {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
                              {0, -1, -1})),
                          unindexed));

    QStringList names;
    QList<int> indexes;
    for (int i = 0; i < 17; ++i) {
        names.append(QStringLiteral("m%1").arg(i, 2, 10, QLatin1Char('0')));
        indexes.append(i);
    }
    QVERIFY(containsStart(Twin::knownSimplifications(childrenModel(names, indexes)), beyond));
    names.removeLast();
    indexes.removeLast();
    QVERIFY(!Twin::knownSimplifications(childrenModel(names, indexes))
                 .join(QLatin1Char('\n'))
                 .contains(QStringLiteral("more than 16 children")));
}

QTEST_GUILESS_MAIN(TwinModelTest)

#include "tst_twinmodel.moc"
