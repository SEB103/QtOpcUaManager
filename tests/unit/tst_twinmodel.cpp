// Unit test for reading a snapshot into the twin model: nodes, namespaces,
// access levels, values and older snapshots without twin facts.

#include <QtTest>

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

QTEST_GUILESS_MAIN(TwinModelTest)

#include "tst_twinmodel.moc"
