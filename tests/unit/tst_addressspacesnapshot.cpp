// Unit test for the address-space snapshot: the typed JSON value encoding and
// the snapshot document (sections, node order, value outcomes, completion).

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#include <QOpcUaExtensionObject>
#include <QOpcUaLocalizedText>
#include <QOpcUaMultiDimensionalArray>
#include <QOpcUaQualifiedName>
#include <QtOpcUa/qopcuatype.h>

#include <cmath>
#include <limits>

#include "core/addressspacesnapshot.h"
#include "core/snapshotrequest.h"
#include "core/snapshotvaluecodec.h"

using Resolution = ResolvedDataType::Resolution;

/*! Verifies SnapshotValueCodec and AddressSpaceSnapshot. */
class AddressSpaceSnapshotTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Numbers, Booleans and strings keep their JSON types; 64-bit integers keep every digit. */
    void encodesScalars();

    /*! DateTime, ByteString, Guid and the Qt OPC UA value types get their documented forms. */
    void encodesOpcUaTypes();

    /*! Lists, multi-dimensional arrays and restored one-element arrays keep their shape. */
    void encodesArrays();

    /*! The reported variant type is the OPC UA built-in type of the value or its elements. */
    void namesVariantTypes();

    /*! The document has every section, sorted nodes and explicit value outcomes. */
    void buildsDocument();

    /*! Without values no variable carries a value member. */
    void omitsValuesWhenNotIncluded();

    /*! write() produces the same document that toJson() returns. */
    void writesFile();

    /*! The Objects scope browses ns=0;i=85 below /Objects without capturing the root. */
    void snapshotRequestObjects();

    /*! The node scope browses the given node and captures it as the root. */
    void snapshotRequestNode();

    /*! The server scope browses the Root folder ns=0;i=84. */
    void snapshotRequestServer();

    /*! Node and array limits override the defaults only with sensible values. */
    void snapshotRequestLimits();

    /*! The strict strategy browses everything: no heuristics, no array limit, a structure probe. */
    void snapshotRequestStrict();

    /*! The fast strategy keeps the clone heuristics and adds the structure probe. */
    void snapshotRequestFast();

    /*! read() returns the namespaces, nodes and header of a written snapshot. */
    void readRoundTrip();

    /*! read() rejects a JSON file of another format. */
    void readRejectsForeignFormat();

    /*! read() rejects a snapshot written by a newer format version. */
    void readRejectsNewerVersion();

    /*! read() rejects a file that is not valid JSON. */
    void readRejectsInvalidJson();

    /*! read() rejects a namespace list whose indices do not match their positions. */
    void readRejectsShuffledNamespaces();

    /*! Version 2 writes completeness, findings, the traversal profile and the strategy. */
    void writesVersion2Members();

    /*! A ValueRank without a Good answer is not written; its outcome is listed instead. */
    void omitsUnreadValueRank();

    /*! A browsed node whose attributes were all answered Good carries no outcome members. */
    void goodNodeHasNoOutcomeMembers();

    /*! Failed and skipped Browses are written with their state and status or reason. */
    void writesBrowseOutcome();

    /*! Without values the structure probe records its facts but no value body. */
    void writesProbeWithoutBodyWhenValuesOff();

    /*! With values the probed structure's value is written too. */
    void writesProbeValueWhenValuesOn();

    /*! A version 1 file is still read. */
    void readsVersion1File();

    /*! The Browse provider is written; the Qt limitation only when Qt browsed. */
    void writesBrowseProvider();

    /*! browseIndex and browse.childrenTruncated are written only when known or set. */
    void writesBrowseOrderAndTruncation();

    /*! Operation limits, capabilities, the session identity and the ancestors are written. */
    void writesTwinFacts();

    /*! The type catalog is written with only the members that are set. */
    void writesTypeCatalog();

    /*! The type dictionaries are written with their values, also in a snapshot without values. */
    void writesTypeDictionaries();

private:
    /*! Returns a variable \a name under \a parent of DataType \a typeId with \a base. */
    static CloneNode variable(const QString &name, const QString &parent, const QString &typeId,
                              const QString &typeName, const QString &base,
                              Resolution resolution);

    /*! Returns the node object with \a nodeId in \a nodes, or an empty object. */
    static QJsonObject findNode(const QJsonArray &nodes, const QString &nodeId);

    /*! Returns a snapshot input with a small mixed address space. */
    static SnapshotInput sampleInput();
};

CloneNode AddressSpaceSnapshotTest::variable(const QString &name, const QString &parent,
                                             const QString &typeId, const QString &typeName,
                                             const QString &base, Resolution resolution)
{
    CloneNode node;
    node.nodeId = QStringLiteral("ns=2;s=") + name;
    node.parentNodeId = parent;
    node.browseName = name;
    node.browseNameNamespace = 2;
    node.displayName = name;
    node.nodeClass = 2;
    node.isVariable = true;
    node.referenceTypeId = QStringLiteral("ns=0;i=47");
    node.typeDefinitionId = QStringLiteral("ns=0;i=63");
    node.dataTypeId = typeId;
    node.resolvedDataType.typeId = typeId;
    node.resolvedDataType.typeName = typeName;
    node.resolvedDataType.builtInBase = base;
    node.resolvedDataType.resolution = resolution;
    node.accessLevel = 3;
    node.userAccessLevel = 1;
    node.attributesRead = true;
    node.browseOutcome = BrowseOutcome::Browsed;
    for (const QOpcUa::NodeAttribute attribute :
         {QOpcUa::NodeAttribute::DataType, QOpcUa::NodeAttribute::ValueRank,
          QOpcUa::NodeAttribute::ArrayDimensions, QOpcUa::NodeAttribute::AccessLevel,
          QOpcUa::NodeAttribute::UserAccessLevel})
        node.attributeOutcomes.append({attribute, true, 0});
    return node;
}

QJsonObject AddressSpaceSnapshotTest::findNode(const QJsonArray &nodes, const QString &nodeId)
{
    for (const QJsonValue &node : nodes) {
        if (node.toObject().value(QStringLiteral("nodeId")).toString() == nodeId)
            return node.toObject();
    }
    return {};
}

SnapshotInput AddressSpaceSnapshotTest::sampleInput()
{
    SnapshotInput input;
    input.application = QStringLiteral("OpcUaManager");
    input.applicationVersion = QStringLiteral("1.5.0");
    input.created = QDateTime(QDate(2026, 11, 26), QTime(10, 0), QTimeZone::UTC);
    input.scope.kind = QStringLiteral("Objects");
    input.scope.rootNodeId = QStringLiteral("ns=0;i=85");
    input.scope.rootBrowsePath = QStringLiteral("/Objects");
    input.namespaceUris = {QStringLiteral("http://opcfoundation.org/UA/"),
                           QStringLiteral("urn:test:server")};

    // Captured in server order: Zeta before Plant, so sorting is visible.
    CloneNode zeta;
    zeta.nodeId = QStringLiteral("ns=2;s=Zeta");
    zeta.browseName = QStringLiteral("Zeta");
    zeta.nodeClass = 1;
    zeta.browseError = QStringLiteral("BadNodeIdUnknown");
    input.nodes.append(zeta);

    CloneNode plant;
    plant.nodeId = QStringLiteral("ns=2;s=Plant");
    plant.browseName = QStringLiteral("Plant");
    plant.displayName = QStringLiteral("Plant");
    plant.nodeClass = 1;
    plant.referenceTypeId = QStringLiteral("ns=0;i=35");
    plant.typeDefinitionId = QStringLiteral("ns=0;i=61");
    plant.isFolder = true;
    input.nodes.append(plant);

    CloneNode label = variable(QStringLiteral("Label"), plant.nodeId, QStringLiteral("ns=2;i=5000"),
                               QStringLiteral("VendorString"), QStringLiteral("String"),
                               Resolution::Hierarchy);
    label.resolvedDataType.superTypeIds = {QStringLiteral("ns=0;i=12")};
    label.valueRead = true;
    label.value = QStringLiteral("abc");
    label.sourceTimestamp = QDateTime(QDate(2026, 11, 26), QTime(9, 0, 0, 125), QTimeZone::UTC);
    input.nodes.append(label);

    CloneNode button = variable(QStringLiteral("Button"), plant.nodeId,
                                QStringLiteral("ns=2;i=6000"), QStringLiteral("ST_Button"),
                                QStringLiteral("Structure"), Resolution::Hierarchy);
    button.valueSkipped = true;
    input.nodes.append(button);

    CloneNode locked = variable(QStringLiteral("Locked"), plant.nodeId, QStringLiteral("ns=0;i=6"),
                                QStringLiteral("Int32"), QStringLiteral("Int32"),
                                Resolution::BuiltIn);
    locked.valueRead = true;
    locked.valueStatus = quint32(QOpcUa::UaStatusCode::BadNotReadable);
    locked.attributeErrors = {QStringLiteral("Value: BadNotReadable")};
    locked.attributeOutcomes.append(
        {QOpcUa::NodeAttribute::Value, true, quint32(QOpcUa::UaStatusCode::BadNotReadable)});
    input.nodes.append(locked);

    CloneNode pending = variable(QStringLiteral("Pending"), plant.nodeId,
                                 QStringLiteral("ns=9;i=1"), QString(), QString(),
                                 Resolution::Unresolved);
    pending.attributeErrors = {QStringLiteral("Value: not read, DataType lookup timed out")};
    input.nodes.append(pending);

    CloneNode matrix = variable(QStringLiteral("Matrix"), plant.nodeId, QStringLiteral("ns=0;i=6"),
                                QStringLiteral("Int32"), QStringLiteral("Int32"),
                                Resolution::BuiltIn);
    matrix.valueRank = 2;
    matrix.arrayDimensions = {2, 3};
    matrix.valueRead = true;
    matrix.value = QVariant::fromValue(
        QOpcUaMultiDimensionalArray(QVariantList{1, 2, 3, 4, 5, 6}, {2, 3}));
    input.nodes.append(matrix);

    input.completion.state = CloneCompletion::State::Truncated;
    input.completion.nodeCount = int(input.nodes.size());
    input.completion.nodeLimitReached = true;
    input.completion.failedReads = 2;
    input.completion.failedBrowses = 1;
    input.completion.elapsedMs = 4321;
    input.completion.options.maxNodes = 50000;
    input.completion.server.endpointUrl = QStringLiteral("opc.tcp://plc:4840");
    input.completion.server.securityMode = QStringLiteral("None");
    input.completion.server.productName = QStringLiteral("Test PLC");
    input.completion.server.buildDate = QDateTime(QDate(2024, 1, 5), QTime(1, 0), QTimeZone::UTC);
    return input;
}

void AddressSpaceSnapshotTest::encodesScalars()
{
    using SnapshotValueCodec::encode;
    QCOMPARE(encode(QVariant()), QJsonValue(QJsonValue::Null));
    QCOMPARE(encode(true), QJsonValue(true));
    QCOMPARE(encode(QVariant::fromValue<qint16>(-5)), QJsonValue(-5));
    QCOMPARE(encode(QVariant::fromValue<quint32>(4294967295u)), QJsonValue(4294967295.0));
    // 2^53 + 1 cannot be held by a double; the string keeps every digit.
    QCOMPARE(encode(QVariant::fromValue<qint64>(9007199254740993LL)),
             QJsonValue(QStringLiteral("9007199254740993")));
    QCOMPARE(encode(QVariant::fromValue<quint64>(std::numeric_limits<quint64>::max())),
             QJsonValue(QStringLiteral("18446744073709551615")));
    QCOMPARE(encode(QVariant::fromValue<float>(1.5f)), QJsonValue(1.5));
    QCOMPARE(encode(std::nan("")), QJsonValue(QStringLiteral("NaN")));
    QCOMPARE(encode(-std::numeric_limits<double>::infinity()),
             QJsonValue(QStringLiteral("-Infinity")));
    QCOMPARE(encode(QStringLiteral("text")), QJsonValue(QStringLiteral("text")));
}

void AddressSpaceSnapshotTest::encodesOpcUaTypes()
{
    using SnapshotValueCodec::encode;
    const QDateTime local(QDate(2026, 11, 26), QTime(10, 30, 0, 5), QTimeZone::fromSecondsAheadOfUtc(3600));
    QCOMPARE(encode(local), QJsonValue(QStringLiteral("2026-11-26T09:30:00.005Z")));
    QCOMPARE(encode(QDateTime()), QJsonValue(QJsonValue::Null));
    QCOMPARE(encode(QByteArray("\x01\x02\xff", 3)), QJsonValue(QStringLiteral("AQL/")));
    const QUuid uuid(QStringLiteral("{12345678-1234-5678-9abc-def012345678}"));
    QCOMPARE(encode(uuid), QJsonValue(QStringLiteral("12345678-1234-5678-9abc-def012345678")));

    const QJsonObject text =
        encode(QVariant::fromValue(QOpcUaLocalizedText(QStringLiteral("de-DE"), QStringLiteral("Hallo"))))
            .toObject();
    QCOMPARE(text.value(QStringLiteral("locale")).toString(), QStringLiteral("de-DE"));
    QCOMPARE(text.value(QStringLiteral("text")).toString(), QStringLiteral("Hallo"));

    const QJsonObject name =
        encode(QVariant::fromValue(QOpcUaQualifiedName(4, QStringLiteral("strText")))).toObject();
    QCOMPARE(name.value(QStringLiteral("namespaceIndex")).toInt(), 4);
    QCOMPARE(name.value(QStringLiteral("name")).toString(), QStringLiteral("strText"));

    QOpcUaExtensionObject object;
    object.setBinaryEncodedBody(QByteArray("\x01\x00", 2), QStringLiteral("ns=4;i=99"));
    const QJsonObject extension = encode(QVariant::fromValue(object)).toObject();
    QCOMPARE(extension.value(QStringLiteral("encodingTypeId")).toString(),
             QStringLiteral("ns=4;i=99"));
    QCOMPARE(extension.value(QStringLiteral("encoding")).toString(), QStringLiteral("ByteString"));
    QCOMPARE(extension.value(QStringLiteral("body")).toString(), QStringLiteral("AQA="));

    QCOMPARE(encode(QVariant::fromValue(QOpcUa::UaStatusCode::BadNotReadable)),
             QJsonValue(QStringLiteral("BadNotReadable")));

    const QJsonObject unsupported = encode(QPoint(1, 2)).toObject();
    QCOMPARE(unsupported.value(QStringLiteral("unsupported")).toString(), QStringLiteral("QPoint"));
}

void AddressSpaceSnapshotTest::encodesArrays()
{
    using SnapshotValueCodec::encode;
    using SnapshotValueCodec::encodeForValueRank;

    const QJsonArray list =
        encode(QVariantList{QVariant::fromValue<qint64>(1), QVariant::fromValue<qint64>(2)}).toArray();
    QCOMPARE(list, (QJsonArray{QStringLiteral("1"), QStringLiteral("2")}));

    const QJsonObject matrix = encode(QVariant::fromValue(
        QOpcUaMultiDimensionalArray(QVariantList{1, 2, 3, 4, 5, 6}, {2, 3}))).toObject();
    QCOMPARE(matrix.value(QStringLiteral("dimensions")).toArray(), (QJsonArray{2, 3}));
    QCOMPARE(matrix.value(QStringLiteral("elements")).toArray().size(), 6);

    // A one-element array delivered as a scalar is an array again for ValueRank 1.
    QCOMPARE(encodeForValueRank(QStringLiteral("urn:a"), 1),
             QJsonValue(QJsonArray{QStringLiteral("urn:a")}));
    QCOMPARE(encodeForValueRank(QStringLiteral("urn:a"), -1), QJsonValue(QStringLiteral("urn:a")));
    QCOMPARE(encodeForValueRank(QVariantList{1, 2}, 1), QJsonValue(QJsonArray{1, 2}));
    QCOMPARE(encodeForValueRank(QVariant(), 1), QJsonValue(QJsonValue::Null));
}

void AddressSpaceSnapshotTest::namesVariantTypes()
{
    using SnapshotValueCodec::variantTypeName;
    QCOMPARE(variantTypeName(QVariant::fromValue<quint16>(3)), QStringLiteral("UInt16"));
    QCOMPARE(variantTypeName(QVariantList{QVariant::fromValue<quint8>(1)}), QStringLiteral("Byte"));
    QCOMPARE(variantTypeName(QVariant::fromValue(
                 QOpcUaMultiDimensionalArray(QVariantList{1, 2}, {2}))),
             QStringLiteral("Int32"));
    QCOMPARE(variantTypeName(QVariant::fromValue(QOpcUaLocalizedText())),
             QStringLiteral("LocalizedText"));
    QCOMPARE(variantTypeName(QVariantList()), QString());
    QCOMPARE(variantTypeName(QVariant()), QString());
}

void AddressSpaceSnapshotTest::buildsDocument()
{
    const QJsonObject document = AddressSpaceSnapshot::toJson(sampleInput());

    QCOMPARE(document.value(QStringLiteral("format")).toString(),
             QStringLiteral("opcuamanager.addressspace-snapshot"));
    QCOMPARE(document.value(QStringLiteral("formatVersion")).toInt(), 2);
    QCOMPARE(document.value(QStringLiteral("created")).toString(),
             QStringLiteral("2026-11-26T10:00:00.000Z"));
    QCOMPARE(document.value(QStringLiteral("generator")).toObject().value(QStringLiteral("version")),
             QJsonValue(QStringLiteral("1.5.0")));

    const QJsonObject server = document.value(QStringLiteral("server")).toObject();
    QCOMPARE(server.value(QStringLiteral("productName")).toString(), QStringLiteral("Test PLC"));
    QCOMPARE(server.value(QStringLiteral("buildDate")).toString(),
             QStringLiteral("2024-01-05T01:00:00.000Z"));
    QVERIFY(!server.contains(QStringLiteral("productUri"))); // empty fields are left out

    const QJsonArray namespaces = document.value(QStringLiteral("namespaces")).toArray();
    QCOMPARE(namespaces.at(1).toObject().value(QStringLiteral("uri")).toString(),
             QStringLiteral("urn:test:server"));
    QCOMPARE(document.value(QStringLiteral("limits")).toObject().value(QStringLiteral("maxNodes")),
             QJsonValue(50000));
    QCOMPARE(document.value(QStringLiteral("limits")).toObject().value(
                 QStringLiteral("browsePauseReadBacklog")),
             QJsonValue(2000));
    QCOMPARE(document.value(QStringLiteral("limits")).toObject().value(
                 QStringLiteral("browsePauseReadAgeMs")),
             QJsonValue(2000));

    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    QCOMPARE(completion.value(QStringLiteral("state")).toString(), QStringLiteral("Truncated"));
    // Gaps of the traversal are reasons; Bad answers and unresolved types are findings.
    const QJsonArray reasons = completion.value(QStringLiteral("reasons")).toArray();
    for (const char *reason : {"nodeLimit", "browseErrors"})
        QVERIFY2(reasons.contains(QLatin1String(reason)), reason);
    QVERIFY(!reasons.contains(QLatin1String("readErrors")));
    QVERIFY(!completion.value(QStringLiteral("complete")).toBool());
    const QJsonObject findings = completion.value(QStringLiteral("serverFindings")).toObject();
    QCOMPARE(findings.value(QStringLiteral("byStatus")).toObject()
                 .value(QStringLiteral("Value: BadNotReadable")).toInt(), 1);
    QCOMPARE(completion.value(QStringLiteral("unresolvedTypes")).toInt(), 1);

    // DataTypes: every used type once, sorted by id, with base and supertypes.
    const QJsonArray dataTypes = document.value(QStringLiteral("dataTypes")).toArray();
    QCOMPARE(dataTypes.size(), 4);
    QCOMPARE(dataTypes.at(0).toObject().value(QStringLiteral("nodeId")).toString(),
             QStringLiteral("ns=0;i=6"));
    const QJsonObject vendor = dataTypes.at(1).toObject();
    QCOMPARE(vendor.value(QStringLiteral("nodeId")).toString(), QStringLiteral("ns=2;i=5000"));
    QCOMPARE(vendor.value(QStringLiteral("builtInBase")).toString(), QStringLiteral("String"));
    QCOMPARE(vendor.value(QStringLiteral("superTypes")).toArray(),
             QJsonArray{QStringLiteral("ns=0;i=12")});
    QCOMPARE(vendor.value(QStringLiteral("resolution")).toString(), QStringLiteral("Hierarchy"));

    // Nodes are sorted by browse path, not by capture order.
    const QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    QCOMPARE(nodes.size(), 7);
    QCOMPARE(nodes.first().toObject().value(QStringLiteral("browsePath")).toString(),
             QStringLiteral("/Objects/Plant"));
    QCOMPARE(nodes.last().toObject().value(QStringLiteral("browsePath")).toString(),
             QStringLiteral("/Objects/Zeta"));

    const QJsonObject label = findNode(nodes, QStringLiteral("ns=2;s=Label"));
    QCOMPARE(label.value(QStringLiteral("browsePath")).toString(),
             QStringLiteral("/Objects/Plant/Label"));
    QCOMPARE(label.value(QStringLiteral("referenceTypeId")).toString(), QStringLiteral("ns=0;i=47"));
    const QJsonObject labelVariable = label.value(QStringLiteral("variable")).toObject();
    QCOMPARE(labelVariable.value(QStringLiteral("dataType")).toObject().value(QStringLiteral("name")),
             QJsonValue(QStringLiteral("VendorString")));
    QCOMPARE(labelVariable.value(QStringLiteral("accessLevel")).toArray(),
             (QJsonArray{QStringLiteral("CurrentRead"), QStringLiteral("CurrentWrite")}));
    const QJsonObject labelValue = labelVariable.value(QStringLiteral("value")).toObject();
    QCOMPARE(labelValue.value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
    QCOMPARE(labelValue.value(QStringLiteral("variantType")).toString(), QStringLiteral("String"));
    QCOMPARE(labelValue.value(QStringLiteral("data")).toString(), QStringLiteral("abc"));
    QCOMPARE(labelValue.value(QStringLiteral("sourceTimestamp")).toString(),
             QStringLiteral("2026-11-26T09:00:00.125Z"));

    const auto valueOf = [&nodes](const char *name) {
        return findNode(nodes, QStringLiteral("ns=2;s=") + QLatin1String(name))
            .value(QStringLiteral("variable"))
            .toObject()
            .value(QStringLiteral("value"))
            .toObject();
    };
    QCOMPARE(valueOf("Button"), (QJsonObject{{QStringLiteral("skipped"), QStringLiteral("structure")}}));
    QCOMPARE(valueOf("Locked"), (QJsonObject{{QStringLiteral("status"), QStringLiteral("BadNotReadable")}}));
    const QJsonObject pending = valueOf("Pending");
    QCOMPARE(pending.value(QStringLiteral("read")), QJsonValue(false));
    QCOMPARE(pending.value(QStringLiteral("reason")).toString(),
             QStringLiteral("not read, DataType lookup timed out"));
    const QJsonObject matrixData = valueOf("Matrix").value(QStringLiteral("data")).toObject();
    QCOMPARE(matrixData.value(QStringLiteral("dimensions")).toArray(), (QJsonArray{2, 3}));

    // Diagnostics name every node with an attribute or browse error.
    const QJsonArray diagnostics = document.value(QStringLiteral("diagnostics")).toArray();
    QCOMPARE(diagnostics.size(), 3);
    QCOMPARE(diagnostics.last().toObject().value(QStringLiteral("errors")).toArray(),
             QJsonArray{QStringLiteral("Browse: BadNodeIdUnknown")});
}

void AddressSpaceSnapshotTest::omitsValuesWhenNotIncluded()
{
    SnapshotInput input = sampleInput();
    input.scope.includeValues = false;
    const QJsonObject document = AddressSpaceSnapshot::toJson(input);
    QVERIFY(!document.value(QStringLiteral("scope")).toObject()
                 .value(QStringLiteral("includeValues")).toBool());
    for (const QJsonValue &node : document.value(QStringLiteral("nodes")).toArray()) {
        const QJsonObject variable = node.toObject().value(QStringLiteral("variable")).toObject();
        QVERIFY(!variable.contains(QStringLiteral("value")));
    }
}

void AddressSpaceSnapshotTest::writesFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("plc.uasnapshot.json"));
    const SnapshotInput input = sampleInput();
    const AddressSpaceSnapshot::WriteResult result = AddressSpaceSnapshot::write(path, input);
    QVERIFY2(result.ok, qPrintable(result.errorString));

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QByteArray data = file.readAll();
    QCOMPARE(qint64(data.size()), result.bytes);
    QJsonParseError error;
    const QJsonDocument parsed = QJsonDocument::fromJson(data, &error);
    QCOMPARE(error.error, QJsonParseError::NoError);
    QCOMPARE(parsed.object(), AddressSpaceSnapshot::toJson(input));

    const AddressSpaceSnapshot::WriteResult failed =
        AddressSpaceSnapshot::write(dir.filePath(QStringLiteral("missing/x.json")), input);
    QVERIFY(!failed.ok);
    QVERIFY(!failed.errorString.isEmpty());
}

void AddressSpaceSnapshotTest::snapshotRequestObjects()
{
    const SnapshotRequest request =
        makeSnapshotRequest(SnapshotScopeKind::Objects, QString(), true, 0, 0, SnapshotStrategy::Fast);
    QCOMPARE(request.scope.kind, QStringLiteral("Objects"));
    QCOMPARE(request.scope.rootNodeId, QStringLiteral("ns=0;i=85"));
    QCOMPARE(request.scope.rootBrowsePath, QStringLiteral("/Objects"));
    QVERIFY(request.scope.includeValues);
    QVERIFY(request.options.readValues);
    QVERIFY(!request.options.captureRoot);
    QVERIFY(!request.options.copyTemplateMetadata);
}

void AddressSpaceSnapshotTest::snapshotRequestNode()
{
    const SnapshotRequest request = makeSnapshotRequest(
        SnapshotScopeKind::Node, QStringLiteral("ns=4;s=|var|A.B"), false, 0, 0,
        SnapshotStrategy::Fast);
    QCOMPARE(request.scope.kind, QStringLiteral("Node"));
    QCOMPARE(request.scope.rootNodeId, QStringLiteral("ns=4;s=|var|A.B"));
    QVERIFY(request.scope.rootBrowsePath.isEmpty());
    QVERIFY(!request.scope.includeValues);
    QVERIFY(!request.options.readValues);
    QVERIFY(request.options.captureRoot);
}

void AddressSpaceSnapshotTest::snapshotRequestServer()
{
    const SnapshotRequest request =
        makeSnapshotRequest(SnapshotScopeKind::Server, QString(), true, 0, 0, SnapshotStrategy::Fast);
    QCOMPARE(request.scope.kind, QStringLiteral("Server"));
    QCOMPARE(request.scope.rootNodeId, QStringLiteral("ns=0;i=84"));
    QVERIFY(request.scope.rootBrowsePath.isEmpty());
    QVERIFY(!request.options.captureRoot);
}

void AddressSpaceSnapshotTest::snapshotRequestStrict()
{
    const SnapshotRequest request = makeSnapshotRequest(SnapshotScopeKind::Objects, QString(),
                                                        false, 0, 10, SnapshotStrategy::Strict);
    QCOMPARE(request.scope.strategy, QStringLiteral("strict"));
    QCOMPARE(request.options.profile, TraversalProfile::Strict);
    QVERIFY(request.options.browseScalarLeaves);
    QVERIFY(!request.options.expandArraysByTemplate);
    QVERIFY(!request.options.copyTemplateMetadata);
    QCOMPARE(request.options.maxArrayElements, 0);
    QVERIFY(request.options.probeStructureValues);
    QVERIFY(!request.options.readValues);
}

void AddressSpaceSnapshotTest::snapshotRequestFast()
{
    const SnapshotRequest request = makeSnapshotRequest(SnapshotScopeKind::Objects, QString(),
                                                        true, 0, 10, SnapshotStrategy::Fast);
    QCOMPARE(request.scope.strategy, QStringLiteral("fast"));
    QCOMPARE(request.options.profile, TraversalProfile::Clone);
    QVERIFY(!request.options.browseScalarLeaves);
    QVERIFY(request.options.expandArraysByTemplate);
    QVERIFY(!request.options.copyTemplateMetadata);
    QCOMPARE(request.options.maxArrayElements, 10);
    QVERIFY(request.options.probeStructureValues);
}

void AddressSpaceSnapshotTest::snapshotRequestLimits()
{
    const SnapshotRequest defaults =
        makeSnapshotRequest(SnapshotScopeKind::Objects, QString(), true, 0, -5, SnapshotStrategy::Fast);
    QCOMPARE(defaults.options.maxNodes, CloneOptions().maxNodes);
    QCOMPARE(defaults.options.maxArrayElements, 0);

    const SnapshotRequest limited =
        makeSnapshotRequest(SnapshotScopeKind::Objects, QString(), true, 1000000, 10, SnapshotStrategy::Fast);
    QCOMPARE(limited.options.maxNodes, 1000000);
    QCOMPARE(limited.options.maxArrayElements, 10);
}

namespace {
/*!
 * \internal
 * \brief Writes \a document as JSON to \a path and returns whether it succeeded.
 */
bool writeJson(const QString &path, const QJsonObject &document)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly)
           && file.write(QJsonDocument(document).toJson()) > 0;
}
} // namespace

void AddressSpaceSnapshotTest::readRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("plc.uasnapshot.json"));
    const SnapshotInput input = sampleInput();
    QVERIFY(AddressSpaceSnapshot::write(path, input).ok);

    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY2(result.ok, qPrintable(result.errorString));
    QCOMPARE(result.snapshot.namespaceUris, input.namespaceUris);
    QCOMPARE(result.snapshot.nodes.size(), input.nodes.size());
    QCOMPARE(result.snapshot.header.value(QStringLiteral("format")).toString(),
             AddressSpaceSnapshot::formatName());
    QVERIFY(!result.snapshot.header.contains(QStringLiteral("nodes")));
    QVERIFY(!result.snapshot.header.contains(QStringLiteral("diagnostics")));

    const QJsonArray written =
        AddressSpaceSnapshot::toJson(input).value(QStringLiteral("nodes")).toArray();
    QCOMPARE(result.snapshot.nodes.first(), written.first().toObject());
}

void AddressSpaceSnapshotTest::readRejectsForeignFormat()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("other.json"));
    QJsonObject document = AddressSpaceSnapshot::toJson(sampleInput());
    document.insert(QStringLiteral("format"), QStringLiteral("something.else"));
    QVERIFY(writeJson(path, document));

    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY(!result.ok);
    QVERIFY(result.errorString.contains(QStringLiteral("something.else")));
}

void AddressSpaceSnapshotTest::readRejectsNewerVersion()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("newer.uasnapshot.json"));
    QJsonObject document = AddressSpaceSnapshot::toJson(sampleInput());
    document.insert(QStringLiteral("formatVersion"), AddressSpaceSnapshot::kFormatVersion + 1);
    QVERIFY(writeJson(path, document));

    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY(!result.ok);
    QVERIFY(result.errorString.contains(QString::number(AddressSpaceSnapshot::kFormatVersion + 1)));
}

void AddressSpaceSnapshotTest::readRejectsInvalidJson()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("broken.uasnapshot.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{\"format\": ");
    file.close();

    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY(!result.ok);
    QVERIFY(!result.errorString.isEmpty());
}

void AddressSpaceSnapshotTest::readRejectsShuffledNamespaces()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("shuffled.uasnapshot.json"));
    QJsonObject document = AddressSpaceSnapshot::toJson(sampleInput());
    QJsonArray namespaces = document.value(QStringLiteral("namespaces")).toArray();
    QJsonObject first = namespaces.at(0).toObject();
    first.insert(QStringLiteral("index"), 7);
    namespaces.replace(0, first);
    document.insert(QStringLiteral("namespaces"), namespaces);
    QVERIFY(writeJson(path, document));

    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY(!result.ok);
    QVERIFY(result.errorString.contains(QStringLiteral("namespace")));
}

namespace {

/*!
 * \internal
 * \brief Returns a snapshot input with only \a nodes below /Objects.
 */
SnapshotInput inputWith(const QList<CloneNode> &nodes, bool includeValues = true)
{
    SnapshotInput input;
    input.scope.kind = QStringLiteral("Objects");
    input.scope.rootNodeId = QStringLiteral("ns=0;i=85");
    input.scope.rootBrowsePath = QStringLiteral("/Objects");
    input.scope.includeValues = includeValues;
    input.scope.strategy = QStringLiteral("strict");
    input.namespaceUris = {QStringLiteral("http://opcfoundation.org/UA/"),
                           QStringLiteral("urn:test:server")};
    input.nodes = nodes;
    input.completion.state = CloneCompletion::State::Complete;
    input.completion.nodeCount = int(nodes.size());
    input.completion.options.profile = TraversalProfile::Strict;
    return input;
}

/*!
 * \internal
 * \brief Returns the structure probe node of ST_Button with an ExtensionObject value.
 */
CloneNode probeNode()
{
    CloneNode node;
    node.nodeId = QStringLiteral("ns=1;s=Button");
    node.browseName = QStringLiteral("Button");
    node.nodeClass = 2;
    node.isVariable = true;
    node.browseOutcome = BrowseOutcome::Browsed;
    node.dataTypeId = QStringLiteral("ns=1;i=6000");
    node.resolvedDataType.typeId = node.dataTypeId;
    node.resolvedDataType.typeName = QStringLiteral("ST_Button");
    node.resolvedDataType.builtInBase = QStringLiteral("Structure");
    node.resolvedDataType.resolution = ResolvedDataType::Resolution::Hierarchy;
    node.structureProbe = true;
    node.valueRead = true;
    node.valueStatus = 0;
    QOpcUaExtensionObject body;
    body.setEncodingTypeId(QStringLiteral("ns=1;i=7001"));
    body.setEncoding(QOpcUaExtensionObject::Encoding::ByteString);
    body.setEncodedBody(QByteArray("\x01\x02\x03\x04", 4));
    node.value = QVariant::fromValue(body);
    for (const QOpcUa::NodeAttribute attribute :
         {QOpcUa::NodeAttribute::DataType, QOpcUa::NodeAttribute::ValueRank,
          QOpcUa::NodeAttribute::Value})
        node.attributeOutcomes.append({attribute, true, 0});
    return node;
}

/*!
 * \internal
 * \brief Returns the entry of DataType \a typeId in \a document.
 */
QJsonObject dataTypeEntry(const QJsonObject &document, const QString &typeId)
{
    for (const QJsonValue &type : document.value(QStringLiteral("dataTypes")).toArray()) {
        if (type.toObject().value(QStringLiteral("nodeId")).toString() == typeId)
            return type.toObject();
    }
    return {};
}

} // namespace

void AddressSpaceSnapshotTest::writesVersion2Members()
{
    const QJsonObject document = AddressSpaceSnapshot::toJson(inputWith({probeNode()}));
    QCOMPARE(document.value(QStringLiteral("formatVersion")).toInt(), 2);
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("strategy")),
             QJsonValue(QStringLiteral("strict")));
    QCOMPARE(document.value(QStringLiteral("limits")).toObject().value(QStringLiteral("profile")),
             QJsonValue(QStringLiteral("Strict")));
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    QVERIFY(completion.value(QStringLiteral("complete")).toBool());
    QVERIFY(completion.value(QStringLiteral("reasons")).toArray().isEmpty());
    QVERIFY(completion.value(QStringLiteral("serverFindings")).isObject());
    QCOMPARE(completion.value(QStringLiteral("structureProbes")).toInt(), 0);
    QVERIFY(!document.value(QStringLiteral("knownLimitations")).toArray().isEmpty());
}

void AddressSpaceSnapshotTest::writesBrowseProvider()
{
    const auto documentFor = [](const QString &provider, const QString &reason,
                                int beforeSwitch) {
        SnapshotInput input = inputWith({probeNode()});
        input.completion.browseProvider = provider;
        input.completion.browseProviderReason = reason;
        input.completion.browseRequests = 120;
        input.completion.browseServiceRequests = 3;
        input.completion.nodesBrowsedBeforeSwitch = beforeSwitch;
        return AddressSpaceSnapshot::toJson(input);
    };
    const auto mentionsQt = [](const QJsonObject &document) {
        for (const QJsonValue &entry : document.value(QStringLiteral("knownLimitations")).toArray()) {
            if (entry.toString().contains(QStringLiteral("Qt OPC UA")))
                return true;
        }
        return false;
    };

    const QJsonObject direct = documentFor(QStringLiteral("open62541"), QString(), 0);
    const QJsonObject directLimits = direct.value(QStringLiteral("limits")).toObject();
    QCOMPARE(directLimits.value(QStringLiteral("browseProvider")).toString(),
             QStringLiteral("open62541"));
    QVERIFY(!directLimits.contains(QStringLiteral("browseProviderReason")));
    const QJsonObject directCompletion = direct.value(QStringLiteral("completion")).toObject();
    QCOMPARE(directCompletion.value(QStringLiteral("browseServiceRequests")).toInt(), 3);
    QCOMPARE(directCompletion.value(QStringLiteral("browseRequests")).toInt(), 120);
    QVERIFY(!directCompletion.contains(QStringLiteral("nodesBrowsedBeforeSwitch")));
    QVERIFY(direct.value(QStringLiteral("knownLimitations")).isArray());
    QVERIFY(!mentionsQt(direct));

    const QJsonObject qt =
        documentFor(QStringLiteral("qt"), QStringLiteral("security mode is not None"), 0);
    QCOMPARE(qt.value(QStringLiteral("limits")).toObject()
                 .value(QStringLiteral("browseProviderReason")).toString(),
             QStringLiteral("security mode is not None"));
    QVERIFY(mentionsQt(qt));

    const QJsonObject switched =
        documentFor(QStringLiteral("open62541+qt"), QStringLiteral("Browse: BadSessionClosed"), 40);
    QCOMPARE(switched.value(QStringLiteral("limits")).toObject()
                 .value(QStringLiteral("browseProvider")).toString(),
             QStringLiteral("open62541+qt"));
    QCOMPARE(switched.value(QStringLiteral("completion")).toObject()
                 .value(QStringLiteral("nodesBrowsedBeforeSwitch")).toInt(), 40);
    QVERIFY(mentionsQt(switched));
}

void AddressSpaceSnapshotTest::writesBrowseOrderAndTruncation()
{
    CloneNode ordered = probeNode();
    ordered.browseIndex = 3;
    ordered.childrenTruncated = true;
    CloneNode unknown = probeNode();
    unknown.nodeId = QStringLiteral("ns=1;s=Other");
    unknown.browseName = QStringLiteral("Other");
    const QJsonObject document = AddressSpaceSnapshot::toJson(inputWith({ordered, unknown}));
    QJsonObject written;
    QJsonObject other;
    for (const QJsonValue &value : document.value(QStringLiteral("nodes")).toArray()) {
        const QJsonObject node = value.toObject();
        if (node.value(QStringLiteral("nodeId")).toString() == ordered.nodeId)
            written = node;
        else
            other = node;
    }
    QCOMPARE(written.value(QStringLiteral("browseIndex")).toInt(-1), 3);
    QVERIFY(written.value(QStringLiteral("browse")).toObject()
                .value(QStringLiteral("childrenTruncated")).toBool());
    QVERIFY(!other.contains(QStringLiteral("browseIndex")));
    QVERIFY(!other.value(QStringLiteral("browse")).toObject()
                 .contains(QStringLiteral("childrenTruncated")));
}

void AddressSpaceSnapshotTest::writesTwinFacts()
{
    SnapshotInput input = inputWith({probeNode()});
    input.completion.server.operationLimits.insert(QStringLiteral("MaxNodesPerRead"), 100);
    input.completion.server.serverCapabilities.insert(QStringLiteral("MaxArrayLength"), 5000);
    input.completion.server.authentication = QStringLiteral("UserName");
    input.completion.server.userName = QStringLiteral("operator");
    input.completion.ancestors = {
        AncestorNode{QStringLiteral("ns=1;s=App"), QStringLiteral("App"), 1, QStringLiteral("App"), 1,
                     QStringLiteral("ns=0;i=35"), QStringLiteral("ns=0;i=61")},
        AncestorNode{QStringLiteral("ns=1;s=Root"), {}, 0, {}, 0, QStringLiteral("ns=0;i=47"),
                     QStringLiteral("ns=0;i=58")}};
    const QJsonObject document = AddressSpaceSnapshot::toJson(input);
    const QJsonObject server = document.value(QStringLiteral("server")).toObject();
    QCOMPARE(server.value(QStringLiteral("operationLimits")).toObject()
                 .value(QStringLiteral("MaxNodesPerRead")).toInt(), 100);
    QCOMPARE(server.value(QStringLiteral("serverCapabilities")).toObject()
                 .value(QStringLiteral("MaxArrayLength")).toInt(), 5000);
    QCOMPARE(server.value(QStringLiteral("authentication")).toString(), QStringLiteral("UserName"));
    QCOMPARE(server.value(QStringLiteral("userName")).toString(), QStringLiteral("operator"));
    const QJsonArray ancestors = document.value(QStringLiteral("ancestors")).toArray();
    QCOMPARE(ancestors.size(), 2);
    const QJsonObject app = ancestors.at(0).toObject();
    QCOMPARE(app.value(QStringLiteral("nodeId")).toString(), QStringLiteral("ns=1;s=App"));
    QCOMPARE(app.value(QStringLiteral("nodeClass")).toString(), QStringLiteral("Object"));
    QCOMPARE(app.value(QStringLiteral("referenceTypeId")).toString(), QStringLiteral("ns=0;i=35"));
    QCOMPARE(app.value(QStringLiteral("typeDefinition")).toString(), QStringLiteral("ns=0;i=61"));
    QVERIFY(!ancestors.at(1).toObject().contains(QStringLiteral("browseName")));

    const QJsonObject plain = AddressSpaceSnapshot::toJson(inputWith({probeNode()}));
    QVERIFY(!plain.contains(QStringLiteral("ancestors")));
    QVERIFY(!plain.value(QStringLiteral("server")).toObject()
                 .contains(QStringLiteral("operationLimits")));
}

void AddressSpaceSnapshotTest::writesTypeCatalog()
{
    SnapshotInput input = inputWith({probeNode()});
    TypeCatalogEntry reference;
    reference.nodeId = QStringLiteral("ns=3;i=4004");
    reference.nodeClass = 32;
    reference.browseName = QStringLiteral("HasLocalVar");
    reference.browseNameNamespace = 3;
    reference.displayName = QStringLiteral("HasLocalVar");
    reference.superTypeId = QStringLiteral("ns=0;i=47");
    reference.inverseName = QStringLiteral("LocalVarOf");
    TypeCatalogEntry structure;
    structure.nodeId = QStringLiteral("ns=1;i=6000");
    structure.nodeClass = 64;
    structure.browseName = QStringLiteral("ST_Button");
    structure.superTypeId = QStringLiteral("ns=0;i=22");
    structure.binaryEncodingId = QStringLiteral("ns=1;i=6001");
    structure.definitionStatus = 0x80350000u; // BadAttributeIdInvalid
    input.completion.typeCatalog = {reference, structure};

    const QJsonArray catalog =
        AddressSpaceSnapshot::toJson(input).value(QStringLiteral("typeCatalog")).toArray();
    QCOMPARE(catalog.size(), 2);
    const QJsonObject first = catalog.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("nodeClass")).toString(), QStringLiteral("ReferenceType"));
    QCOMPARE(first.value(QStringLiteral("superTypeId")).toString(), QStringLiteral("ns=0;i=47"));
    QCOMPARE(first.value(QStringLiteral("inverseName")).toString(), QStringLiteral("LocalVarOf"));
    QVERIFY(!first.contains(QStringLiteral("binaryEncodingId")));
    const QJsonObject second = catalog.at(1).toObject();
    QCOMPARE(second.value(QStringLiteral("binaryEncodingId")).toString(),
             QStringLiteral("ns=1;i=6001"));
    QVERIFY(!second.contains(QStringLiteral("definition")));
    QCOMPARE(second.value(QStringLiteral("definitionStatus")).toString(),
             QStringLiteral("BadAttributeIdInvalid"));

    QVERIFY(!AddressSpaceSnapshot::toJson(inputWith({probeNode()}))
                 .contains(QStringLiteral("typeCatalog")));
}

void AddressSpaceSnapshotTest::writesTypeDictionaries()
{
    const QByteArray bytes("<broken\0xml", 11);
    TypeDictionaryNode dictionary;
    dictionary.node = variable(QStringLiteral("Dictionary"), QString(), QStringLiteral("ns=0;i=15"),
                               QStringLiteral("ByteString"), QStringLiteral("ByteString"),
                               Resolution::BuiltIn);
    dictionary.node.parentNodeId = QStringLiteral("ns=0;i=93");
    dictionary.node.value = bytes;
    dictionary.node.valueRead = true;
    TypeDictionaryNode description;
    description.node = variable(QStringLiteral("ST_Button"), dictionary.node.nodeId,
                                QStringLiteral("ns=0;i=12"), QStringLiteral("String"),
                                QStringLiteral("String"), Resolution::BuiltIn);
    description.descriptionOf = {QStringLiteral("ns=2;i=101")};

    SnapshotInput input = inputWith({probeNode()}, false);
    input.completion.typeDictionariesCaptured = true;
    input.completion.typeDictionaries = {dictionary, description};
    QJsonObject document = AddressSpaceSnapshot::toJson(input);
    const QJsonArray array = document.value(QStringLiteral("typeDictionaries")).toArray();
    QCOMPARE(array.size(), 2);
    const QJsonObject first = array.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("nodeId")).toString(), dictionary.node.nodeId);
    QCOMPARE(first.value(QStringLiteral("parentNodeId")).toString(), QStringLiteral("ns=0;i=93"));
    QVERIFY(!first.contains(QStringLiteral("descriptionOf")));
    // The snapshot has no values, but a dictionary is type information.
    const QJsonObject value = first.value(QStringLiteral("variable")).toObject()
                                  .value(QStringLiteral("value")).toObject();
    QCOMPARE(value.value(QStringLiteral("data")).toString(), QString::fromLatin1(bytes.toBase64()));
    QCOMPARE(array.at(1).toObject().value(QStringLiteral("descriptionOf")).toArray(),
             (QJsonArray{QStringLiteral("ns=2;i=101")}));
    QVERIFY(!document.value(QStringLiteral("completion")).toObject()
                 .contains(QStringLiteral("typeDictionaryErrors")));

    // A server without dictionaries, and errors that leave the snapshot complete.
    input.completion.typeDictionaries.clear();
    input.completion.typeDictionaryErrors = 2;
    document = AddressSpaceSnapshot::toJson(input);
    QVERIFY(document.value(QStringLiteral("typeDictionaries")).isArray());
    QVERIFY(document.value(QStringLiteral("typeDictionaries")).toArray().isEmpty());
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    QCOMPARE(completion.value(QStringLiteral("typeDictionaryErrors")).toInt(), 2);
    const QJsonObject plain =
        AddressSpaceSnapshot::toJson(inputWith({probeNode()}, false));
    QCOMPARE(completion.value(QStringLiteral("complete")),
             plain.value(QStringLiteral("completion")).toObject().value(QStringLiteral("complete")));

    QVERIFY(!plain.contains(QStringLiteral("typeDictionaries")));
}

void AddressSpaceSnapshotTest::omitsUnreadValueRank()
{
    CloneNode node = variable(QStringLiteral("Rank"), QString(), QStringLiteral("ns=0;i=6"),
                              QStringLiteral("Int32"), QStringLiteral("Int32"),
                              Resolution::BuiltIn);
    for (AttributeOutcome &outcome : node.attributeOutcomes) {
        if (outcome.attribute == QOpcUa::NodeAttribute::ValueRank)
            outcome.status = quint32(QOpcUa::UaStatusCode::BadAttributeIdInvalid);
    }
    const QJsonObject written = findNode(
        AddressSpaceSnapshot::toJson(inputWith({node})).value(QStringLiteral("nodes")).toArray(),
        node.nodeId);
    QVERIFY(!written.value(QStringLiteral("variable")).toObject().contains(QStringLiteral("valueRank")));
    const QJsonArray attributes = written.value(QStringLiteral("attributes")).toArray();
    QCOMPARE(attributes.size(), 1);
    const QJsonObject outcome = attributes.first().toObject();
    QCOMPARE(outcome.value(QStringLiteral("attribute")).toString(), QStringLiteral("ValueRank"));
    QVERIFY(outcome.value(QStringLiteral("answered")).toBool());
    QCOMPARE(outcome.value(QStringLiteral("status")).toString(),
             QStringLiteral("BadAttributeIdInvalid"));
    QCOMPARE(outcome.value(QStringLiteral("statusCode")).toDouble(),
             double(quint32(QOpcUa::UaStatusCode::BadAttributeIdInvalid)));
}

void AddressSpaceSnapshotTest::goodNodeHasNoOutcomeMembers()
{
    const CloneNode node = variable(QStringLiteral("Good"), QString(), QStringLiteral("ns=0;i=6"),
                                    QStringLiteral("Int32"), QStringLiteral("Int32"),
                                    Resolution::BuiltIn);
    const QJsonObject written = findNode(
        AddressSpaceSnapshot::toJson(inputWith({node})).value(QStringLiteral("nodes")).toArray(),
        node.nodeId);
    QVERIFY(!written.isEmpty());
    QVERIFY(!written.contains(QStringLiteral("attributes")));
    QVERIFY(!written.contains(QStringLiteral("browse")));
    QVERIFY(!written.contains(QStringLiteral("capture")));
    QCOMPARE(written.value(QStringLiteral("variable")).toObject().value(QStringLiteral("valueRank")),
             QJsonValue(-1));
}

void AddressSpaceSnapshotTest::writesBrowseOutcome()
{
    CloneNode failed = variable(QStringLiteral("Failed"), QString(), QStringLiteral("ns=0;i=6"),
                                QStringLiteral("Int32"), QStringLiteral("Int32"),
                                Resolution::BuiltIn);
    failed.browseOutcome = BrowseOutcome::Failed;
    failed.browseStatus = quint32(QOpcUa::UaStatusCode::BadTimeout);
    CloneNode leaf = variable(QStringLiteral("Leaf"), QString(), QStringLiteral("ns=0;i=6"),
                              QStringLiteral("Int32"), QStringLiteral("Int32"), Resolution::BuiltIn);
    leaf.browseOutcome = BrowseOutcome::LeafHeuristic;
    CloneNode copy = variable(QStringLiteral("Copy"), QString(), QStringLiteral("ns=0;i=6"),
                              QStringLiteral("Int32"), QStringLiteral("Int32"), Resolution::BuiltIn);
    copy.synthesized = true;
    copy.browseOutcome = BrowseOutcome::Template;
    copy.templateNodeId = QStringLiteral("ns=2;s=Original");

    const QJsonArray nodes = AddressSpaceSnapshot::toJson(inputWith({failed, leaf, copy}))
                                 .value(QStringLiteral("nodes"))
                                 .toArray();
    const QJsonObject failedBrowse =
        findNode(nodes, failed.nodeId).value(QStringLiteral("browse")).toObject();
    QCOMPARE(failedBrowse.value(QStringLiteral("state")).toString(), QStringLiteral("failed"));
    QCOMPARE(failedBrowse.value(QStringLiteral("status")).toString(), QStringLiteral("BadTimeout"));
    const QJsonObject leafBrowse =
        findNode(nodes, leaf.nodeId).value(QStringLiteral("browse")).toObject();
    QCOMPARE(leafBrowse.value(QStringLiteral("state")).toString(), QStringLiteral("notBrowsed"));
    QCOMPARE(leafBrowse.value(QStringLiteral("reason")).toString(), QStringLiteral("leafHeuristic"));
    const QJsonObject capture = findNode(nodes, copy.nodeId).value(QStringLiteral("capture")).toObject();
    QCOMPARE(capture.value(QStringLiteral("method")).toString(), QStringLiteral("template"));
    QCOMPARE(capture.value(QStringLiteral("templateNodeId")).toString(),
             QStringLiteral("ns=2;s=Original"));
}

void AddressSpaceSnapshotTest::writesProbeWithoutBodyWhenValuesOff()
{
    const QJsonObject document =
        AddressSpaceSnapshot::toJson(inputWith({probeNode()}, /*includeValues=*/false));
    const QJsonObject probe =
        dataTypeEntry(document, QStringLiteral("ns=1;i=6000")).value(QStringLiteral("valueProbe")).toObject();
    QCOMPARE(probe.value(QStringLiteral("nodeId")).toString(), QStringLiteral("ns=1;s=Button"));
    QVERIFY(probe.value(QStringLiteral("answered")).toBool());
    QCOMPARE(probe.value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
    QCOMPARE(probe.value(QStringLiteral("variantType")).toString(), QStringLiteral("ExtensionObject"));
    QCOMPARE(probe.value(QStringLiteral("encodingTypeId")).toString(), QStringLiteral("ns=1;i=7001"));
    QCOMPARE(probe.value(QStringLiteral("bodyBytes")).toInt(), 4);
    const QJsonObject node =
        findNode(document.value(QStringLiteral("nodes")).toArray(), QStringLiteral("ns=1;s=Button"));
    QVERIFY(!node.value(QStringLiteral("variable")).toObject().contains(QStringLiteral("value")));
}

void AddressSpaceSnapshotTest::writesProbeValueWhenValuesOn()
{
    const QJsonObject document = AddressSpaceSnapshot::toJson(inputWith({probeNode()}, true));
    const QJsonObject node =
        findNode(document.value(QStringLiteral("nodes")).toArray(), QStringLiteral("ns=1;s=Button"));
    const QJsonObject value =
        node.value(QStringLiteral("variable")).toObject().value(QStringLiteral("value")).toObject();
    QCOMPARE(value.value(QStringLiteral("variantType")).toString(), QStringLiteral("ExtensionObject"));
    QVERIFY(value.contains(QStringLiteral("data")));
}

void AddressSpaceSnapshotTest::readsVersion1File()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("v1.uasnapshot.json"));
    QJsonObject document = AddressSpaceSnapshot::toJson(sampleInput());
    document.insert(QStringLiteral("formatVersion"), 1);
    QVERIFY(writeJson(path, document));
    const AddressSpaceSnapshot::ReadResult result = AddressSpaceSnapshot::read(path);
    QVERIFY2(result.ok, qPrintable(result.errorString));
    QCOMPARE(result.snapshot.nodes.size(), sampleInput().nodes.size());
}

QTEST_GUILESS_MAIN(AddressSpaceSnapshotTest)

#include "tst_addressspacesnapshot.moc"
