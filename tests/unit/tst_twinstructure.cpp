// Unit test for the structure layouts of the static twin: members in browse
// order, nested structures and arrays inline, enumeration widths fitted to a
// captured body, and the reasons a type is served by field only.

#include <QtTest>

#include "serverproject/twinproject.h"
#include "serverproject/twinstructure.h"
#include "twintestdocument.h"

using namespace TwinTest;

namespace {

const QString kBoolean = QStringLiteral("ns=0;i=1");
const QString kInt16 = QStringLiteral("ns=0;i=4");
const QString kString = QStringLiteral("ns=0;i=12");
const QString kS = QStringLiteral("ns=2;i=100");
const QString kOuter = QStringLiteral("ns=2;i=200");
const QString kInner = QStringLiteral("ns=2;i=210");
const QString kM = QStringLiteral("ns=2;i=300");
const QString kE = QStringLiteral("ns=2;i=310");

/*!
 * \internal
 * \brief Returns the DataType entries of the built-in types used by the tests.
 */
QJsonArray builtInTypes()
{
    return {dataType(kBoolean, QStringLiteral("Boolean"), QStringLiteral("Boolean")),
            dataType(kInt16, QStringLiteral("Int16"), QStringLiteral("Int16")),
            dataType(kString, QStringLiteral("String"), QStringLiteral("String"))};
}

/*!
 * \internal
 * \brief Returns a model of structure S {zLast Boolean, aFirst String} (browse
 * order not alphabetical) with the captured \a probeBody.
 * \param probeBody Body of the structure's own value.
 * \param truncated Whether the instance's children were cut by the node limit.
 * \param withOrder Whether the members carry a browse index.
 * \param includeValues Whether the snapshot holds values.
 */
Twin::TwinModel simpleModel(const QByteArray &probeBody, bool truncated = false,
                            bool withOrder = true, bool includeValues = true)
{
    QJsonObject root = variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"),
                                kS, -1, body(probeBody, QStringLiteral("ns=2;i=101")));
    if (truncated)
        root.insert(QStringLiteral("browse"),
                    QJsonObject{{QStringLiteral("childrenTruncated"), true}});
    QJsonArray types = builtInTypes();
    types.append(dataType(kS, QStringLiteral("S"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, QStringLiteral("ns=2;s=Root"),
                          QStringLiteral("ns=2;i=101")));
    const QJsonObject document = TwinTest::document(
        {root,
         variable(QStringLiteral("ns=2;s=Root.zLast"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("zLast"), kBoolean, withOrder ? 0 : -1,
                  value(true, QStringLiteral("Boolean"))),
         variable(QStringLiteral("ns=2;s=Root.aFirst"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("aFirst"), kString, withOrder ? 1 : -1,
                  value(QStringLiteral("ab"), QStringLiteral("String")))},
        types, includeValues);
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(document, &model, &error))
        qWarning("parse failed: %s", qPrintable(error));
    return model;
}

/*!
 * \internal
 * \brief Returns the body of S {true, "ab"}: Boolean, then Int32 length and UTF-8.
 */
QByteArray simpleBody()
{
    return QByteArray::fromHex("01" "02000000" "6162");
}

/*!
 * \internal
 * \brief Returns a model of Outer {inner Inner {i Int16 = 5}, arr Int16[2] = [1, 2]}
 * with the captured \a probeBody.
 * \param probeBody Body of Outer's own value.
 */
Twin::TwinModel nestedModel(const QByteArray &probeBody)
{
    QJsonArray types = builtInTypes();
    types.append(dataType(kOuter, QStringLiteral("Outer"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, QStringLiteral("ns=2;s=Root"),
                          QStringLiteral("ns=2;i=201")));
    types.append(dataType(kInner, QStringLiteral("Inner"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}));
    QJsonObject array = variable(QStringLiteral("ns=2;s=Root.arr"), QStringLiteral("ns=2;s=Root"),
                                 QStringLiteral("arr"), kInt16, 1,
                                 value(QJsonArray{1, 2}, QStringLiteral("Int16")), 1);
    const QJsonObject document = TwinTest::document(
        {variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"), kOuter, -1,
                  body(probeBody, QStringLiteral("ns=2;i=201"))),
         variable(QStringLiteral("ns=2;s=Root.inner"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("inner"), kInner, 0, QJsonObject{{QStringLiteral("skipped"),
                                                                    QStringLiteral("structure")}}),
         variable(QStringLiteral("ns=2;s=Root.inner.i"), QStringLiteral("ns=2;s=Root.inner"),
                  QStringLiteral("i"), kInt16, 0, value(5, QStringLiteral("Int16"))),
         array},
        types);
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(document, &model, &error))
        qWarning("parse failed: %s", qPrintable(error));
    return model;
}

/*!
 * \internal
 * \brief Returns the body of Outer: Int16 5, then Int32 length 2 and Int16 1, 2.
 */
QByteArray nestedBody()
{
    return QByteArray::fromHex("0500" "02000000" "0100" "0200");
}

} // namespace

/*! Verifies Twin::deriveLayouts(), encode() and decode(). */
class TwinStructureTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Scalars and strings encode in browse order; the captured body verifies the layout. */
    void encodesScalarsAndStrings();
    /*! Nested structures and arrays encode inline; arrays carry an Int32 length. */
    void encodesNestedAndArrays();
    /*! An enumeration's width is the one that reproduces the captured body. */
    void fitsEnumWidthFromBody();
    /*! decode() undoes encode(). */
    void decodeRoundTrips();
    /*! A layout that does not reproduce the captured body is not served whole. */
    void rejectsMismatchedBody();
    /*! An instance with children cut by the node limit gives no layout. */
    void incompleteMembersNotWhole();
    /*! Members without browse order give no layout. */
    void noBrowseOrderNotWhole();
    /*! Without values nothing can be verified or served whole. */
    void noValuesNotWhole();

    /*! Each type keeps its own enumeration widths; a failing outer type leaves its nested type verified. */
    void nestedVerificationIsPerType();
    /*! An outer type is not whole when a nested type is not. */
    void outerNotWholeWhenNestedFails();
    /*! A body whose array has another length than the layout does not decode. */
    void decodeRejectsWrongArrayLength();
    /*! An instance whose Browse failed gives no layout. */
    void incompleteBrowseNotWhole();
    /*! A type without a known encoding id is not served whole. */
    void wholeNeedsEncoding();

    /*! A multi-dimensional array of structures is a total count and the elements in browse order. */
    void multiDimensionalMember();
    /*! Without a captured body a type with a multi-dimensional member is not served whole. */
    void multiDimensionalNeedsBody();
    /*! A multi-dimensional member of a simple type is not supported. */
    void multiDimensionalScalarsStayByField();
    /*! A probe that is a multi-dimensional array verifies with its first element. */
    void multiDimensionalProbe();

    /*! A layout verified byte for byte reports no changed values. */
    void strictVerificationHasNoChangedValues();
    /*! A value that changed while the snapshot was taken does not reject the layout. */
    void toleratesChangedValue();
    /*! The tolerance also fits enumeration widths. */
    void toleratesChangedValueWithEnum();
    /*! A layout with more than a tenth of the values different is rejected. */
    void rejectsManyChangedValues();
    /*! A body with bytes left over is rejected whatever its values are. */
    void rejectsWrongLengthBody();
};

void TwinStructureTest::encodesScalarsAndStrings()
{
    const Twin::TwinModel model = simpleModel(simpleBody());
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
    const Twin::Layout layout = layouts.value(kS);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QVERIFY(layout.verified);
    QCOMPARE(layout.encodingId, QStringLiteral("ns=2;i=101"));
    QCOMPARE(layout.fields.size(), 2);
    QCOMPARE(layout.fields.at(0).name, QStringLiteral("zLast"));
    bool ok = false;
    const QVariantList values =
        Twin::instanceValues(model, layouts, kS, QStringLiteral("ns=2;s=Root"), &ok);
    QVERIFY(ok);
    QCOMPARE(Twin::encode(kS, layouts, values, &ok), simpleBody());
    QVERIFY(ok);
}

void TwinStructureTest::encodesNestedAndArrays()
{
    const Twin::TwinModel model = nestedModel(nestedBody());
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
    QVERIFY2(layouts.value(kOuter).wholeReadable, qPrintable(layouts.value(kOuter).reason));
    QVERIFY(layouts.value(kOuter).verified);
    QCOMPARE(layouts.value(kOuter).fields.at(0).builtIn, QStringLiteral("Structure"));
    QCOMPARE(layouts.value(kOuter).fields.at(1).valueRank, 1);
    // Inner has no encoding id of its own: encodable inside Outer, not served alone.
    QVERIFY(layouts.value(kInner).encodable);
    QVERIFY(!layouts.value(kInner).wholeReadable);
}

void TwinStructureTest::fitsEnumWidthFromBody()
{
    QJsonArray types = builtInTypes();
    types.append(dataType(kM, QStringLiteral("M"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, QStringLiteral("ns=2;s=Root"),
                          QStringLiteral("ns=2;i=301")));
    types.append(dataType(kE, QStringLiteral("E"), QStringLiteral("Int32"),
                          {QStringLiteral("ns=0;i=29")}));
    const QJsonObject document = TwinTest::document(
        {variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"), kM, -1,
                  body(QByteArray::fromHex("0100" "0300"), QStringLiteral("ns=2;i=301"))),
         variable(QStringLiteral("ns=2;s=Root.e1"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("e1"), kE, 0, value(1, QStringLiteral("Int32"))),
         variable(QStringLiteral("ns=2;s=Root.e2"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("e2"), kE, 1, value(3, QStringLiteral("Int32")))},
        types);
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(document, &model, &error));
    const Twin::Layout layout = Twin::deriveLayouts(model).value(kM);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QCOMPARE(layout.fields.at(0).builtIn, QStringLiteral("Enumeration"));
    QCOMPARE(layout.fields.at(0).width, 2);
    QCOMPARE(layout.fields.at(1).width, 2);
}

void TwinStructureTest::decodeRoundTrips()
{
    const Twin::TwinModel model = nestedModel(nestedBody());
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
    bool ok = false;
    const QVariantList values = Twin::decode(kOuter, layouts, nestedBody(), &ok);
    QVERIFY(ok);
    QCOMPARE(values.size(), 2);
    QCOMPARE(values.at(0).toList().at(0).toLongLong(), 5ll);
    QCOMPARE(values.at(1).toList().size(), 2);
    QCOMPARE(Twin::encode(kOuter, layouts, values, &ok), nestedBody());
    QVERIFY(ok);
    Twin::decode(kOuter, layouts, nestedBody() + QByteArray(1, '\0'), &ok);
    QVERIFY(!ok);
    Twin::decode(kOuter, layouts, nestedBody().left(5), &ok);
    QVERIFY(!ok);
}

void TwinStructureTest::rejectsMismatchedBody()
{
    const Twin::Layout layout =
        Twin::deriveLayouts(simpleModel(QByteArray::fromHex("01" "02000000" "6163"))).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("does not match")), qPrintable(layout.reason));
}

void TwinStructureTest::incompleteMembersNotWhole()
{
    const Twin::Layout layout = Twin::deriveLayouts(simpleModel(simpleBody(), true)).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("node limit")), qPrintable(layout.reason));
}

void TwinStructureTest::noBrowseOrderNotWhole()
{
    const Twin::Layout layout =
        Twin::deriveLayouts(simpleModel(simpleBody(), false, false)).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("browse order")), qPrintable(layout.reason));
}

void TwinStructureTest::noValuesNotWhole()
{
    const Twin::Layout layout =
        Twin::deriveLayouts(simpleModel(simpleBody(), false, true, false)).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("without values")), qPrintable(layout.reason));
}

namespace {

const QString kInnerE = QStringLiteral("ns=2;i=400");
const QString kOuterE = QStringLiteral("ns=2;i=410");

/*!
 * \internal
 * \brief Returns a model of Outer {inner Inner {e Enum}, e2 Enum} with the given probe bodies.
 * \param innerBody Body of the Inner probe (Root.inner); empty for none.
 * \param outerBody Body of the Outer probe (Root); empty for none.
 */
Twin::TwinModel nestedEnumModel(const QByteArray &innerBody, const QByteArray &outerBody)
{
    QJsonArray types = builtInTypes();
    types.append(dataType(kE, QStringLiteral("E"), QStringLiteral("Int32"),
                          {QStringLiteral("ns=0;i=29")}));
    types.append(dataType(kInnerE, QStringLiteral("Inner"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")},
                          innerBody.isEmpty() ? QString() : QStringLiteral("ns=2;s=Root.inner"),
                          QStringLiteral("ns=2;i=401")));
    types.append(dataType(kOuterE, QStringLiteral("Outer"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")},
                          outerBody.isEmpty() ? QString() : QStringLiteral("ns=2;s=Root"),
                          QStringLiteral("ns=2;i=411")));
    const QJsonObject skipped{{QStringLiteral("skipped"), QStringLiteral("structure")}};
    const QJsonObject document = TwinTest::document(
        {variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"), kOuterE, -1,
                  outerBody.isEmpty() ? skipped : body(outerBody, QStringLiteral("ns=2;i=411"))),
         variable(QStringLiteral("ns=2;s=Root.inner"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("inner"), kInnerE, 0,
                  innerBody.isEmpty() ? skipped : body(innerBody, QStringLiteral("ns=2;i=401"))),
         variable(QStringLiteral("ns=2;s=Root.inner.e"), QStringLiteral("ns=2;s=Root.inner"),
                  QStringLiteral("e"), kE, 0, value(2, QStringLiteral("Int32"))),
         variable(QStringLiteral("ns=2;s=Root.e2"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("e2"), kE, 1, value(1, QStringLiteral("Int32")))},
        types);
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(document, &model, &error))
        qWarning("parse failed: %s", qPrintable(error));
    return model;
}

} // namespace

void TwinStructureTest::nestedVerificationIsPerType()
{
    // Inner verifies with 2-byte enumerations; Outer's body matches no width.
    const Twin::TwinModel model =
        nestedEnumModel(QByteArray::fromHex("0200"), QByteArray::fromHex("FFFFFFFFFFFFFF"));
    for (int run = 0; run < 5; ++run) {
        const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
        QVERIFY2(layouts.value(kInnerE).wholeReadable, qPrintable(layouts.value(kInnerE).reason));
        QVERIFY(layouts.value(kInnerE).verified);
        QCOMPARE(layouts.value(kInnerE).fields.at(0).width, 2);
        QVERIFY(!layouts.value(kOuterE).wholeReadable);
    }
    // With a matching outer body both verify, each with its own width.
    const QHash<QString, Twin::Layout> both = Twin::deriveLayouts(
        nestedEnumModel(QByteArray::fromHex("0200"), QByteArray::fromHex("0200" "01000000")));
    QVERIFY2(both.value(kOuterE).wholeReadable, qPrintable(both.value(kOuterE).reason));
    QCOMPARE(both.value(kOuterE).fields.at(1).width, 4);
    QCOMPARE(both.value(kInnerE).fields.at(0).width, 2);
}

void TwinStructureTest::outerNotWholeWhenNestedFails()
{
    const QHash<QString, Twin::Layout> layouts =
        Twin::deriveLayouts(nestedEnumModel(QByteArray::fromHex("FFFFFF"), QByteArray()));
    QVERIFY(!layouts.value(kInnerE).wholeReadable);
    QVERIFY(!layouts.value(kOuterE).wholeReadable);
    QVERIFY2(layouts.value(kOuterE).reason.contains(QStringLiteral("nested")),
             qPrintable(layouts.value(kOuterE).reason));
}

void TwinStructureTest::decodeRejectsWrongArrayLength()
{
    const Twin::TwinModel model = nestedModel(nestedBody());
    const QHash<QString, Twin::Layout> layouts = Twin::deriveLayouts(model);
    bool ok = true;
    Twin::decode(kOuter, layouts, QByteArray::fromHex("0500" "03000000" "0100" "0200" "0300"), &ok);
    QVERIFY(!ok);
    Twin::decode(kOuter, layouts, QByteArray::fromHex("0500" "FFFFFFFF"), &ok);
    QVERIFY(!ok);
}

void TwinStructureTest::incompleteBrowseNotWhole()
{
    QJsonObject root = variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"),
                                kS, -1, body(simpleBody(), QStringLiteral("ns=2;i=101")));
    root.insert(QStringLiteral("browse"), QJsonObject{{QStringLiteral("state"), QStringLiteral("failed")},
                                                      {QStringLiteral("status"),
                                                       QStringLiteral("BadTimeout")}});
    QJsonArray types = builtInTypes();
    types.append(dataType(kS, QStringLiteral("S"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}));
    const QJsonObject document = TwinTest::document(
        {root,
         variable(QStringLiteral("ns=2;s=Root.zLast"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("zLast"), kBoolean, 0, value(true, QStringLiteral("Boolean")))},
        types);
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(document, &model, &error));
    const Twin::Layout layout = Twin::deriveLayouts(model).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("incomplete")), qPrintable(layout.reason));
}

void TwinStructureTest::wholeNeedsEncoding()
{
    QJsonArray types = builtInTypes();
    types.append(dataType(kS, QStringLiteral("S"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}));
    const QJsonObject document = TwinTest::document(
        {variable(QStringLiteral("ns=2;s=Root"), QString(), QStringLiteral("Root"), kS, -1,
                  QJsonObject{{QStringLiteral("skipped"), QStringLiteral("structure")}}),
         variable(QStringLiteral("ns=2;s=Root.zLast"), QStringLiteral("ns=2;s=Root"),
                  QStringLiteral("zLast"), kBoolean, 0, value(true, QStringLiteral("Boolean")))},
        types);
    Twin::TwinModel model;
    QString error;
    QVERIFY(Twin::parseModel(document, &model, &error));
    const Twin::Layout layout = Twin::deriveLayouts(model).value(kS);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("encoding")), qPrintable(layout.reason));
}

namespace {

const QString kGrid = QStringLiteral("ns=2;i=500");
const QString kWide = QStringLiteral("ns=2;i=600");

/*!
 * \internal
 * \brief Returns the twin model of \a document.
 * \param document Snapshot document.
 */
Twin::TwinModel parsed(const QJsonObject &document)
{
    Twin::TwinModel model;
    QString error;
    if (!Twin::parseModel(document, &model, &error))
        qWarning("parse failed: %s", qPrintable(error));
    return model;
}

/*!
 * \internal
 * \brief Returns a model of Grid {aCells Inner {i Int16} [2,2]} with i = 1, 2, 3, 4.
 * \param probeBody Body of Grid's own value; empty for no probe.
 * \param innerProbe Whether Inner's probe is the array aCells, read whole.
 */
Twin::TwinModel gridModel(const QByteArray &probeBody, bool innerProbe = false)
{
    const QString root = QStringLiteral("ns=2;s=Root");
    const QString cells = QStringLiteral("ns=2;s=Root.aCells");
    const QString innerEncoding = QStringLiteral("ns=2;i=211");
    const QJsonObject skipped{{QStringLiteral("skipped"), QStringLiteral("structure")}};
    QJsonArray types = builtInTypes();
    types.append(dataType(kGrid, QStringLiteral("Grid"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, probeBody.isEmpty() ? QString() : root,
                          QStringLiteral("ns=2;i=501")));
    types.append(dataType(kInner, QStringLiteral("Inner"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, innerProbe ? cells : QString(),
                          innerEncoding));
    QJsonArray elements;
    for (int i = 1; i <= 4; ++i) {
        elements.append(body(QByteArray(1, char(i)) + QByteArray(1, '\0'), innerEncoding)
                            .value(QStringLiteral("data")));
    }
    const QJsonObject arrayValue =
        innerProbe ? value(QJsonObject{{QStringLiteral("dimensions"), QJsonArray{2, 2}},
                                       {QStringLiteral("elements"), elements}},
                           QStringLiteral("ExtensionObject"))
                   : skipped;
    QJsonArray nodes{
        variable(root, QString(), QStringLiteral("Root"), kGrid, -1,
                 probeBody.isEmpty() ? skipped : body(probeBody, QStringLiteral("ns=2;i=501"))),
        variable(cells, root, QStringLiteral("aCells"), kInner, 0, arrayValue, 2,
                 QJsonArray{2, 2})};
    for (int i = 0; i < 4; ++i) {
        const QString name = QStringLiteral("aCells[%1,%2]").arg(i / 2 + 1).arg(i % 2 + 1);
        const QString element = QStringLiteral("ns=2;s=Root.") + name;
        nodes.append(variable(element, cells, name, kInner, i, skipped));
        nodes.append(variable(element + QStringLiteral(".i"), element, QStringLiteral("i"), kInt16,
                              0, value(i + 1, QStringLiteral("Int16"))));
    }
    return parsed(TwinTest::document(nodes, types));
}

/*!
 * \internal
 * \brief Returns a model of Wide {m0 … m9 Int16 = 1, optionally e Enum = 2} with a probe.
 * \param probeBody Body of Wide's own value.
 * \param withEnum Whether the enumeration member follows the ten integers.
 */
Twin::TwinModel wideModel(const QByteArray &probeBody, bool withEnum = false)
{
    const QString root = QStringLiteral("ns=2;s=Root");
    QJsonArray types = builtInTypes();
    types.append(dataType(kE, QStringLiteral("E"), QStringLiteral("Int32"),
                          {QStringLiteral("ns=0;i=29")}));
    types.append(dataType(kWide, QStringLiteral("Wide"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, root, QStringLiteral("ns=2;i=601")));
    QJsonArray nodes{variable(root, QString(), QStringLiteral("Root"), kWide, -1,
                              body(probeBody, QStringLiteral("ns=2;i=601")))};
    for (int i = 0; i < 10; ++i) {
        const QString name = QStringLiteral("m%1").arg(i);
        nodes.append(variable(root + QLatin1Char('.') + name, root, name, kInt16, i,
                              value(1, QStringLiteral("Int16"))));
    }
    if (withEnum) {
        nodes.append(variable(root + QStringLiteral(".e"), root, QStringLiteral("e"), kE, 10,
                              value(2, QStringLiteral("Int32"))));
    }
    return parsed(TwinTest::document(nodes, types));
}

/*!
 * \internal
 * \brief Returns the body of ten Int16 values 1, with 7 at the positions \a changed.
 * \param changed Positions of the values that differ from the captured members.
 */
QByteArray wideBody(const QList<int> &changed)
{
    QByteArray bytes;
    for (int i = 0; i < 10; ++i)
        bytes.append(changed.contains(i) ? '\x07' : '\x01').append('\0');
    return bytes;
}

} // namespace

void TwinStructureTest::multiDimensionalMember()
{
    const Twin::TwinModel model =
        gridModel(QByteArray::fromHex("04000000" "0100" "0200" "0300" "0400"));
    const Twin::Layout layout = Twin::deriveLayouts(model).value(kGrid);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QVERIFY(layout.verified);
    QCOMPARE(layout.fields.size(), 1);
    QCOMPARE(layout.fields.at(0).valueRank, 1);
    QCOMPARE(layout.fields.at(0).elementCount, 4);
    QCOMPARE(layout.fields.at(0).arrayDimensions, (QList<quint32>{2, 2}));
}

void TwinStructureTest::multiDimensionalNeedsBody()
{
    const Twin::Layout layout = Twin::deriveLayouts(gridModel(QByteArray())).value(kGrid);
    QVERIFY(!layout.encodable);
    QVERIFY(!layout.wholeReadable);
    QCOMPARE(layout.reason,
             QStringLiteral("multi-dimensional member not verified (no captured body): aCells"));
}

void TwinStructureTest::multiDimensionalScalarsStayByField()
{
    const QString root = QStringLiteral("ns=2;s=Root");
    QJsonArray types = builtInTypes();
    types.append(dataType(kGrid, QStringLiteral("Grid"), QStringLiteral("Structure"),
                          {QStringLiteral("ns=0;i=22")}, root, QStringLiteral("ns=2;i=501")));
    const QJsonObject data{{QStringLiteral("dimensions"), QJsonArray{2, 2}},
                           {QStringLiteral("elements"), QJsonArray{1, 2, 3, 4}}};
    const Twin::TwinModel model = parsed(TwinTest::document(
        {variable(root, QString(), QStringLiteral("Root"), kGrid, -1,
                  body(QByteArray::fromHex("04000000" "0100" "0200" "0300" "0400"),
                       QStringLiteral("ns=2;i=501"))),
         variable(QStringLiteral("ns=2;s=Root.aCells"), root, QStringLiteral("aCells"), kInt16, 0,
                  value(data, QStringLiteral("Int16")), 2, QJsonArray{2, 2})},
        types));
    const Twin::Layout layout = Twin::deriveLayouts(model).value(kGrid);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("multi-dimensional")), qPrintable(layout.reason));
}

void TwinStructureTest::multiDimensionalProbe()
{
    const Twin::Layout layout = Twin::deriveLayouts(gridModel(QByteArray(), true)).value(kInner);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QVERIFY(layout.verified);
}

void TwinStructureTest::strictVerificationHasNoChangedValues()
{
    const Twin::Layout layout = Twin::deriveLayouts(wideModel(wideBody({}))).value(kWide);
    QVERIFY(layout.verified);
    QCOMPARE(layout.changedValues, 0);
    QCOMPARE(Twin::verificationText(layout), QStringLiteral("verified"));
}

void TwinStructureTest::toleratesChangedValue()
{
    const Twin::Layout layout = Twin::deriveLayouts(wideModel(wideBody({3}))).value(kWide);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QVERIFY(layout.verified);
    QCOMPARE(layout.changedValues, 1);
    QCOMPARE(Twin::verificationText(layout),
             QStringLiteral("verified, 1 value(s) changed while capturing"));
}

void TwinStructureTest::toleratesChangedValueWithEnum()
{
    const Twin::Layout layout =
        Twin::deriveLayouts(wideModel(wideBody({3}) + QByteArray::fromHex("0200"), true))
            .value(kWide);
    QVERIFY2(layout.wholeReadable, qPrintable(layout.reason));
    QCOMPARE(layout.fields.at(10).width, 2);
    QCOMPARE(layout.changedValues, 1);
}

void TwinStructureTest::rejectsManyChangedValues()
{
    const Twin::Layout layout = Twin::deriveLayouts(wideModel(wideBody({3, 4}))).value(kWide);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("does not match")), qPrintable(layout.reason));
    QCOMPARE(layout.changedValues, 0);
}

void TwinStructureTest::rejectsWrongLengthBody()
{
    const Twin::Layout layout =
        Twin::deriveLayouts(wideModel(wideBody({}) + QByteArray(1, '\0'))).value(kWide);
    QVERIFY(!layout.wholeReadable);
    QVERIFY2(layout.reason.contains(QStringLiteral("does not match")), qPrintable(layout.reason));
}

QTEST_GUILESS_MAIN(TwinStructureTest)

#include "tst_twinstructure.moc"
