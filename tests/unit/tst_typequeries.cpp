// Unit test for the agent's type queries: type references by CODESYS name,
// structure fields and layout, instances, and decoding structure bodies.

#include <QtTest>

#include "agent/typequeries.h"
#include "twintestdocument.h"

using namespace Agent;
using namespace TwinTest;

namespace {

const QString kPanelType = QStringLiteral("ns=1;s=|type|PLC 1.Application.ST_Panel");
const QString kInnerType = QStringLiteral("ns=1;i=3010");
const QString kModeType = QStringLiteral("ns=1;s=|type|PLC 1.Application.E_Mode");
const QString kLibModeType = QStringLiteral("ns=1;s=|type|PLC 1.LibA.E_Mode");
const QString kPanelEncoding = QStringLiteral("ns=1;i=3001");
const QString kInnerEncoding = QStringLiteral("ns=1;i=3011");
const QString kV = QStringLiteral("ns=2;s=|var|PLC 1.App.V");
const QString kPanel = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel");
const QString kPanel2 = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel2");
const QString kInner = QStringLiteral("ns=2;s=|var|PLC 1.App.V.Panel.stInner");

/*!
 * \internal
 * \brief Returns the body of an ST_Panel as the CODESYS-like fixture server serves it.
 * \param xOn Value of xOn.
 * \param mode Value of eMode (two bytes in the body).
 * \param inner Value of stInner.iValue.
 *
 * Fields: structType String, xOn Boolean, eMode, stInner {iValue Int16},
 * aiValues Int16[3] = [1, 2, 3], strNote String = "".
 */
QByteArray panelBody(bool xOn, qint16 mode, qint16 inner)
{
    QByteArray body = QByteArray::fromHex("08000000") + QByteArray("ST_Panel");
    body.append(char(xOn ? 1 : 0));
    body.append(char(mode & 0xFF)).append(char((mode >> 8) & 0xFF));
    body.append(char(inner & 0xFF)).append(char((inner >> 8) & 0xFF));
    body.append(char(3)).append(3, '\0');
    for (int i = 1; i <= 3; ++i)
        body.append(char(i)).append('\0');
    body.append(QByteArray::fromHex("00000000"));
    return body;
}

/*!
 * \internal
 * \brief Returns a DataType entry of the snapshot's type catalog.
 * \param nodeId NodeId of the DataType.
 * \param name BrowseName text.
 * \param definition Published DataTypeDefinition; empty when none.
 */
QJsonObject catalogType(const QString &nodeId, const QString &name, const QJsonObject &definition = {})
{
    QJsonObject entry{{QStringLiteral("nodeId"), nodeId},
                      {QStringLiteral("nodeClass"), QStringLiteral("DataType")},
                      {QStringLiteral("browseName"),
                       QJsonObject{{QStringLiteral("namespaceIndex"), 1}, {QStringLiteral("name"), name}}},
                      {QStringLiteral("displayName"), name},
                      {QStringLiteral("superTypeId"), QStringLiteral("ns=0;i=29")}};
    if (!definition.isEmpty())
        entry.insert(QStringLiteral("definition"), definition);
    return entry;
}

/*!
 * \internal
 * \brief Returns the model of a CODESYS-like application with two ST_Panel instances.
 */
Twin::TwinModel model()
{
    const QString panel = kPanel;
    QJsonObject root{{QStringLiteral("nodeId"), kV},
                     {QStringLiteral("browseName"),
                      QJsonObject{{QStringLiteral("namespaceIndex"), 2}, {QStringLiteral("name"), QStringLiteral("V")}}},
                     {QStringLiteral("displayName"), QStringLiteral("V")},
                     {QStringLiteral("nodeClass"), QStringLiteral("Object")}};
    QJsonObject document = TwinTest::document(
        {root,
         variable(panel, kV, QStringLiteral("Panel"), kPanelType, 0,
                  body(panelBody(true, 2, 7), kPanelEncoding)),
         variable(panel + QStringLiteral(".structType"), panel, QStringLiteral("structType"),
                  QStringLiteral("ns=0;i=12"), 0, value(QStringLiteral("ST_Panel"), QStringLiteral("String"))),
         variable(panel + QStringLiteral(".xOn"), panel, QStringLiteral("xOn"), QStringLiteral("ns=0;i=1"),
                  1, value(true, QStringLiteral("Boolean"))),
         variable(panel + QStringLiteral(".eMode"), panel, QStringLiteral("eMode"), kModeType, 2,
                  value(2, QStringLiteral("Int32"))),
         variable(kInner, panel, QStringLiteral("stInner"), kInnerType, 3,
                  body(QByteArray::fromHex("0700"), kInnerEncoding)),
         variable(kInner + QStringLiteral(".iValue"), kInner, QStringLiteral("iValue"),
                  QStringLiteral("ns=0;i=4"), 0, value(7, QStringLiteral("Int16"))),
         variable(panel + QStringLiteral(".aiValues"), panel, QStringLiteral("aiValues"),
                  QStringLiteral("ns=0;i=4"), 4, value(QJsonArray{1, 2, 3}, QStringLiteral("Int16")), 1),
         variable(panel + QStringLiteral(".strNote"), panel, QStringLiteral("strNote"),
                  QStringLiteral("ns=0;i=12"), 5, value(QString(), QStringLiteral("String"))),
         variable(kPanel2, kV, QStringLiteral("Panel2"), kPanelType, 1,
                  body(panelBody(false, 1, 3), kPanelEncoding))},
        {dataType(QStringLiteral("ns=0;i=1"), QStringLiteral("Boolean"), QStringLiteral("Boolean")),
         dataType(QStringLiteral("ns=0;i=4"), QStringLiteral("Int16"), QStringLiteral("Int16")),
         dataType(QStringLiteral("ns=0;i=12"), QStringLiteral("String"), QStringLiteral("String")),
         dataType(kPanelType, QStringLiteral("ST_Panel"), QStringLiteral("Structure"),
                  {QStringLiteral("ns=0;i=22")}, kPanel, kPanelEncoding),
         dataType(kInnerType, QStringLiteral("ST_Inner"), QStringLiteral("Structure"),
                  {QStringLiteral("ns=0;i=22")}, kInner, kInnerEncoding),
         dataType(kModeType, QStringLiteral("E_Mode"), QStringLiteral("Int32"),
                  {QStringLiteral("ns=0;i=29")})});
    QJsonObject scope = document.value(QStringLiteral("scope")).toObject();
    scope.insert(QStringLiteral("rootNodeId"), kV);
    document.insert(QStringLiteral("scope"), scope);
    const QJsonObject libDefinition{
        {QStringLiteral("fields"),
         QJsonArray{QJsonObject{{QStringLiteral("value"), QStringLiteral("0")},
                                {QStringLiteral("name"), QStringLiteral("Off")}},
                    QJsonObject{{QStringLiteral("value"), QStringLiteral("1")},
                                {QStringLiteral("name"), QStringLiteral("On")}}}}};
    document.insert(QStringLiteral("typeCatalog"),
                    QJsonArray{catalogType(kModeType, QStringLiteral("E_Mode")),
                               catalogType(kLibModeType, QStringLiteral("E_Mode"), libDefinition)});
    Twin::TwinModel parsed;
    QString error;
    if (!Twin::parseModel(document, &parsed, &error))
        qFatal("fixture model does not parse: %s", qPrintable(error));
    return parsed;
}

/*!
 * \internal
 * \brief Returns the values of \a key in the objects of \a array.
 * \param array JSON objects.
 * \param key Member to collect.
 */
QStringList column(const QJsonArray &array, const QString &key)
{
    QStringList values;
    for (const QJsonValue &entry : array)
        values.append(entry.toObject().value(key).toString());
    return values;
}

} // namespace

/*! Verifies Agent's type queries on a CODESYS-like model. */
class TypeQueriesTest : public QObject
{
    Q_OBJECT

private slots:
    /*! The short and the dotted CODESYS name resolve to the type. */
    void resolvesByShortCodesysName();
    /*! A name of several types is an error naming each of them. */
    void ambiguousNameListsCandidates();
    /*! Fields come in declaration order with their built-in types and widths. */
    void describesFieldsInDeclarationOrder();
    /*! A multi-dimensional member lists its dimensions besides its total element count. */
    void listsDimensionsOfMembers();
    /*! The derived layout reproduced the captured body. */
    void reportsVerifiedLayout();
    /*! Variables of the DataType are listed as instances. */
    void listsInstances();
    /*! The captured body decodes into named fields. */
    void decodesProbeBody();
    /*! A body shorter than the layout does not decode. */
    void decodeRejectsShortBody();
    /*! An enumeration without a published definition has no values. */
    void enumValuesNullWhenNotPublished();
};

void TypeQueriesTest::resolvesByShortCodesysName()
{
    const Twin::TwinModel m = model();
    QString error;
    QCOMPARE(resolveType(m, QStringLiteral("ST_Panel"), &error), kPanelType);
    QCOMPARE(resolveType(m, QStringLiteral("Application.ST_Panel"), &error), kPanelType);
    QCOMPARE(resolveType(m, QStringLiteral("Application.E_Mode"), &error), kModeType);
    QCOMPARE(resolveType(m, kInnerType, &error), kInnerType);
    QCOMPARE(resolveType(m, QStringLiteral("nsu=urn:test:app;i=3010"), &error), kInnerType);
    QVERIFY(resolveType(m, QStringLiteral("ST_Nothing"), &error).isEmpty());
    QVERIFY2(error.contains(QStringLiteral("ST_Nothing")), qPrintable(error));
}

void TypeQueriesTest::ambiguousNameListsCandidates()
{
    const Twin::TwinModel m = model();
    QString error;
    QVERIFY(resolveType(m, QStringLiteral("E_Mode"), &error).isEmpty());
    QVERIFY2(error.contains(kModeType), qPrintable(error));
    QVERIFY2(error.contains(kLibModeType), qPrintable(error));
}

void TypeQueriesTest::describesFieldsInDeclarationOrder()
{
    const Twin::TwinModel m = model();
    const QJsonObject type = describeType(m, Twin::deriveLayouts(m), kPanelType);
    QCOMPARE(type.value(QStringLiteral("name")).toString(), QStringLiteral("ST_Panel"));
    QCOMPARE(type.value(QStringLiteral("builtInBase")).toString(), QStringLiteral("Structure"));
    const QJsonArray fields = type.value(QStringLiteral("fields")).toArray();
    QCOMPARE(column(fields, QStringLiteral("name")),
             (QStringList{QStringLiteral("structType"), QStringLiteral("xOn"), QStringLiteral("eMode"),
                          QStringLiteral("stInner"), QStringLiteral("aiValues"), QStringLiteral("strNote")}));
    QCOMPARE(column(fields, QStringLiteral("builtIn")),
             (QStringList{QStringLiteral("String"), QStringLiteral("Boolean"), QStringLiteral("Enumeration"),
                          QStringLiteral("Structure"), QStringLiteral("Int16"), QStringLiteral("String")}));
    QCOMPARE(fields.at(2).toObject().value(QStringLiteral("width")).toInt(), 2);
    QCOMPARE(fields.at(3).toObject().value(QStringLiteral("nestedType")).toObject()
                 .value(QStringLiteral("name")).toString(),
             QStringLiteral("ST_Inner"));
    QCOMPARE(fields.at(4).toObject().value(QStringLiteral("valueRank")).toInt(), 1);
}

void TypeQueriesTest::listsDimensionsOfMembers()
{
    const Twin::TwinModel m = model();
    QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(m);
    layouts[kPanelType].fields[4].arrayDimensions = {3, 1};
    const QJsonArray fields =
        describeType(m, layouts, kPanelType).value(QStringLiteral("fields")).toArray();
    QCOMPARE(fields.at(4).toObject().value(QStringLiteral("arrayDimensions")).toArray(),
             (QJsonArray{3, 1}));
    QCOMPARE(fields.at(4).toObject().value(QStringLiteral("elementCount")).toInt(), 3);
    QVERIFY(!fields.at(0).toObject().contains(QStringLiteral("arrayDimensions")));
}

void TypeQueriesTest::reportsVerifiedLayout()
{
    const Twin::TwinModel m = model();
    const QJsonObject layout =
        describeType(m, Twin::deriveLayouts(m), kPanelType).value(QStringLiteral("layout")).toObject();
    QVERIFY(layout.value(QStringLiteral("verified")).toBool());
    QVERIFY(layout.value(QStringLiteral("wholeReadable")).toBool());
    QCOMPARE(layout.value(QStringLiteral("encodingId")).toString(), kPanelEncoding);
}

void TypeQueriesTest::listsInstances()
{
    const Twin::TwinModel m = model();
    const QJsonObject instances =
        describeType(m, Twin::deriveLayouts(m), kPanelType).value(QStringLiteral("instances")).toObject();
    QCOMPARE(instances.value(QStringLiteral("count")).toInt(), 2);
    QCOMPARE(column(instances.value(QStringLiteral("first")).toArray(), QStringLiteral("nodeId")),
             (QStringList{kPanel, kPanel2}));
}

void TypeQueriesTest::decodesProbeBody()
{
    const Twin::TwinModel m = model();
    bool ok = false;
    const QJsonObject value =
        decodeStructure(m, Twin::deriveLayouts(m), kPanelType, panelBody(true, 2, 7), &ok);
    QVERIFY(ok);
    QCOMPARE(value.value(QStringLiteral("structType")).toString(), QStringLiteral("ST_Panel"));
    QCOMPARE(value.value(QStringLiteral("xOn")).toBool(), true);
    QCOMPARE(value.value(QStringLiteral("eMode")).toInt(), 2);
    QVERIFY(!value.contains(QStringLiteral("eMode@name")));
    QCOMPARE(value.value(QStringLiteral("stInner")).toObject().value(QStringLiteral("iValue")).toInt(), 7);
    QCOMPARE(value.value(QStringLiteral("aiValues")).toArray(), (QJsonArray{1, 2, 3}));
    QCOMPARE(value.value(QStringLiteral("strNote")).toString(), QString());
    QVERIFY(value.value(QStringLiteral("strNote")).isString());
}

void TypeQueriesTest::decodeRejectsShortBody()
{
    const Twin::TwinModel m = model();
    bool ok = true;
    const QJsonObject value =
        decodeStructure(m, Twin::deriveLayouts(m), kPanelType, panelBody(true, 2, 7).chopped(1), &ok);
    QVERIFY(!ok);
    QVERIFY(value.isEmpty());
}

void TypeQueriesTest::enumValuesNullWhenNotPublished()
{
    const Twin::TwinModel m = model();
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(m);
    const QJsonObject mode = describeType(m, layouts, kModeType);
    QVERIFY(mode.value(QStringLiteral("isEnumeration")).toBool());
    QVERIFY(mode.value(QStringLiteral("enumValues")).isNull());
    QCOMPARE(mode.value(QStringLiteral("enumValuesSource")).toString(), QStringLiteral("not published"));

    const QJsonObject lib = describeType(m, layouts, kLibModeType);
    QCOMPARE(column(lib.value(QStringLiteral("enumValues")).toArray(), QStringLiteral("name")),
             (QStringList{QStringLiteral("Off"), QStringLiteral("On")}));
    QCOMPARE(lib.value(QStringLiteral("enumValues")).toArray().at(1).toObject()
                 .value(QStringLiteral("value")).toInt(), 1);
}

QTEST_GUILESS_MAIN(TypeQueriesTest)

#include "tst_typequeries.moc"
