// Unit test for reading a snapshot into the twin model: nodes, namespaces,
// access levels, values and older snapshots without twin facts.

#include <QtTest>

#include "serverproject/twinmodel.h"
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

QTEST_GUILESS_MAIN(TwinModelTest)

#include "tst_twinmodel.moc"
