// Unit tests for the .uaserver project serializer: round-trip fidelity and
// typed error reporting, mirroring tst_projectserializer for the client format.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include "serverproject/serverprojectdata.h"
#include "serverproject/serverprojectserializer.h"

using namespace ServerProject;

/*! Verifies save/load round-trips and error handling for .uaserver files. */
class ServerProjectSerializerTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A saved project loads back with identical fields. */
    void roundTripPreservesData();

    /*! A twin project stores its snapshot relative to the project file and is version 3. */
    void writesAndReadsTwinSection();

    /*! A designed project without a twin section is not written as version 3. */
    void designedProjectStaysVersion2();

    /*! Loading a missing file reports FileNotFound. */
    void reportsFileNotFound();

    /*! Loading malformed JSON reports InvalidJson. */
    void reportsInvalidJson();

    /*! Loading a future version reports UnsupportedVersion. */
    void reportsUnsupportedVersion();

    /*! A legacy file without acceptAllClientCerts defaults it to true. */
    void legacyFileDefaultsAcceptAllClientCerts();

    /*! Behavior rules and their actions round-trip with mode, literal and delay. */
    void roundTripPreservesRules();

    /*! Structure types, structure variables, array dimensions and clone origins round-trip. */
    void roundTripPreservesStructuresAndArrays();

    /*! A project without version-2 features is written as format version 1. */
    void writesVersionOneWhenPossible();

private:
    /*! Builds a representative project with a folder, scalar and array variable. */
    static ProjectData makeSampleProject();
};

ProjectData ServerProjectSerializerTest::makeSampleProject()
{
    ProjectData data;
    data.displayName = QStringLiteral("Demo Server");
    data.server.applicationName = QStringLiteral("Demo");
    data.server.endpoint.port = 48410;
    data.namespaces.append({QStringLiteral("urn:opcuamanager:demo")});

    data.security.allowAnonymous = false;
    data.security.allowNone = true;
    data.security.enableSecurity = true;
    data.security.acceptAllClientCerts = false;
    data.security.users.append({QStringLiteral("admin"), QStringLiteral("secret")});

    EnumType mode;
    mode.name = QStringLiteral("Mode");
    mode.nodeId = QStringLiteral("ns=1;s=Enum.Mode");
    mode.entries = {{0, QStringLiteral("Off")}, {1, QStringLiteral("On")}};
    data.enumTypes.append(mode);

    Node folder;
    folder.kind = NodeKind::Folder;
    folder.nodeId = QStringLiteral("ns=1;s=Test");
    folder.browseName = QStringLiteral("Test");
    folder.displayName = QStringLiteral("Test");
    data.nodes.append(folder);

    Node scalar;
    scalar.kind = NodeKind::Variable;
    scalar.nodeId = QStringLiteral("ns=1;s=Test.IntValue");
    scalar.parentNodeId = folder.nodeId;
    scalar.browseName = QStringLiteral("IntValue");
    scalar.displayName = QStringLiteral("IntValue");
    scalar.dataType = QStringLiteral("Int32");
    scalar.valueRank = -1;
    scalar.writable = true;
    scalar.initialValue = 42;
    scalar.simulation.kind = SimulationKind::Sine;
    scalar.simulation.intervalMs = 250.0;
    scalar.simulation.min = -5.0;
    scalar.simulation.max = 5.0;
    scalar.simulation.periodMs = 8000.0;
    data.nodes.append(scalar);

    Node array;
    array.kind = NodeKind::Variable;
    array.nodeId = QStringLiteral("ns=1;s=Test.Doubles");
    array.parentNodeId = folder.nodeId;
    array.browseName = QStringLiteral("Doubles");
    array.displayName = QStringLiteral("Doubles");
    array.dataType = QStringLiteral("Double");
    array.valueRank = 1;
    array.writable = false;
    array.initialValue = QVariantList{1.5, 2.5, 3.5};
    data.nodes.append(array);

    Rule rule;
    rule.triggerNodeId = QStringLiteral("ns=1;s=Test.IntValue");
    rule.actions.append({QStringLiteral("ns=1;s=Test.Doubles"), RuleValueMode::CopyTrigger,
                         QVariant(), 0.0});
    rule.actions.append({QStringLiteral("ns=1;s=Test.IntValue"), RuleValueMode::Literal,
                         QVariant(7), 150.0});
    data.rules.append(rule);

    return data;
}

void ServerProjectSerializerTest::roundTripPreservesData()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("demo.uaserver"));

    const ProjectData original = makeSampleProject();
    const Serializer::SaveResult saved = Serializer::save(path, original);
    QVERIFY2(saved.ok, qPrintable(saved.errorString));

    const Serializer::LoadResult loaded = Serializer::load(path);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));

    const ProjectData &copy = loaded.data;
    // No structure types or multi-dimensional arrays: still format version 1.
    QCOMPARE(copy.formatVersion, 1);
    QCOMPARE(copy.displayName, original.displayName);
    QCOMPARE(copy.server.applicationName, original.server.applicationName);
    QCOMPARE(copy.server.endpoint.port, original.server.endpoint.port);
    QCOMPARE(copy.namespaces.size(), 1);
    QCOMPARE(copy.namespaces.first().uri, QStringLiteral("urn:opcuamanager:demo"));
    QCOMPARE(copy.nodes.size(), original.nodes.size());

    const Node &scalar = copy.nodes.at(1);
    QCOMPARE(scalar.nodeId, QStringLiteral("ns=1;s=Test.IntValue"));
    QCOMPARE(scalar.parentNodeId, QStringLiteral("ns=1;s=Test"));
    QCOMPARE(scalar.dataType, QStringLiteral("Int32"));
    QCOMPARE(scalar.valueRank, -1);
    QVERIFY(scalar.writable);
    QCOMPARE(scalar.initialValue.toInt(), 42);
    QCOMPARE(scalar.simulation.kind, SimulationKind::Sine);
    QCOMPARE(scalar.simulation.intervalMs, 250.0);
    QCOMPARE(scalar.simulation.periodMs, 8000.0);

    const Node &array = copy.nodes.at(2);
    QCOMPARE(array.valueRank, 1);
    QCOMPARE(array.initialValue.toList().size(), 3);
    QCOMPARE(array.initialValue.toList().at(2).toDouble(), 3.5);

    QCOMPARE(copy.security.allowAnonymous, false);
    QCOMPARE(copy.security.enableSecurity, true);
    QCOMPARE(copy.security.acceptAllClientCerts, false);
    QCOMPARE(copy.security.users.size(), 1);
    QCOMPARE(copy.security.users.first().username, QStringLiteral("admin"));
    QCOMPARE(copy.security.users.first().password, QStringLiteral("secret"));

    QCOMPARE(copy.enumTypes.size(), 1);
    QCOMPARE(copy.enumTypes.first().name, QStringLiteral("Mode"));
    QCOMPARE(copy.enumTypes.first().nodeId, QStringLiteral("ns=1;s=Enum.Mode"));
    QCOMPARE(copy.enumTypes.first().entries.size(), 2);
    QCOMPARE(copy.enumTypes.first().entries.at(1).value, 1);
    QCOMPARE(copy.enumTypes.first().entries.at(1).name, QStringLiteral("On"));
}

void ServerProjectSerializerTest::reportsFileNotFound()
{
    const Serializer::LoadResult result =
        Serializer::load(QStringLiteral("/no/such/file.uaserver"));
    QVERIFY(!result.ok);
    QCOMPARE(result.error, Serializer::Error::FileNotFound);
}

void ServerProjectSerializerTest::reportsInvalidJson()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("broken.uaserver"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{ this is not json ");
    file.close();

    const Serializer::LoadResult result = Serializer::load(path);
    QVERIFY(!result.ok);
    QCOMPARE(result.error, Serializer::Error::InvalidJson);
}

void ServerProjectSerializerTest::reportsUnsupportedVersion()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("future.uaserver"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QByteArrayLiteral("{ \"formatVersion\": 9999, \"nodes\": [] }"));
    file.close();

    const Serializer::LoadResult result = Serializer::load(path);
    QVERIFY(!result.ok);
    QCOMPARE(result.error, Serializer::Error::UnsupportedVersion);
}

void ServerProjectSerializerTest::legacyFileDefaultsAcceptAllClientCerts()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("legacy.uaserver"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // A v1 file whose security block predates the acceptAllClientCerts field.
    file.write(QByteArrayLiteral(
        "{ \"formatVersion\": 1, \"displayName\": \"Legacy\", \"nodes\": [],"
        " \"security\": { \"allowAnonymous\": true, \"enableSecurity\": true } }"));
    file.close();

    const Serializer::LoadResult result = Serializer::load(path);
    QVERIFY2(result.ok, qPrintable(result.errorString));
    // The convenience default keeps older projects behaving as before.
    QCOMPARE(result.data.security.acceptAllClientCerts, true);
}

void ServerProjectSerializerTest::roundTripPreservesRules()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("rules.uaserver"));

    const ProjectData original = makeSampleProject();
    QVERIFY(Serializer::save(path, original).ok);
    const Serializer::LoadResult loaded = Serializer::load(path);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));

    QCOMPARE(loaded.data.rules.size(), 1);
    const Rule &rule = loaded.data.rules.first();
    QCOMPARE(rule.triggerNodeId, QStringLiteral("ns=1;s=Test.IntValue"));
    QCOMPARE(rule.actions.size(), 2);

    const RuleAction &copy = rule.actions.at(0);
    QCOMPARE(copy.targetNodeId, QStringLiteral("ns=1;s=Test.Doubles"));
    QCOMPARE(copy.valueMode, RuleValueMode::CopyTrigger);
    QVERIFY(!copy.literalValue.isValid());
    QCOMPARE(copy.delayMs, 0.0);

    const RuleAction &literal = rule.actions.at(1);
    QCOMPARE(literal.targetNodeId, QStringLiteral("ns=1;s=Test.IntValue"));
    QCOMPARE(literal.valueMode, RuleValueMode::Literal);
    QCOMPARE(literal.literalValue.toInt(), 7);
    QCOMPARE(literal.delayMs, 150.0);
}

void ServerProjectSerializerTest::roundTripPreservesStructuresAndArrays()
{
    ProjectData data;
    data.displayName = QStringLiteral("Structures");
    data.namespaces.append({QStringLiteral("urn:opcuamanager:structures")});
    data.structTypes.append({QStringLiteral("ST_HMI_Button"), QStringLiteral("ns=1;s=Type.Button"),
                             QStringLiteral("ns=4;s=|type|PLC.Application.ST_HMI_Button")});

    Node button;
    button.kind = NodeKind::Variable;
    button.nodeId = QStringLiteral("ns=1;s=Buttons");
    button.browseName = QStringLiteral("Buttons");
    button.structTypeId = QStringLiteral("ns=1;s=Type.Button");
    button.valueRank = 1;
    button.arrayDimensions = {2};
    button.source.originalNodeId = QStringLiteral("ns=4;s=|var|PLC.Application.astButtons");
    button.source.originalDataTypeName = QStringLiteral("ST_HMI_Button");
    button.source.builtInBase = QStringLiteral("Structure");
    button.source.originalValueRank = 1;
    data.nodes.append(button);

    Node matrix;
    matrix.kind = NodeKind::Variable;
    matrix.nodeId = QStringLiteral("ns=1;s=Matrix");
    matrix.browseName = QStringLiteral("Matrix");
    matrix.dataType = QStringLiteral("Int32");
    matrix.valueRank = 2;
    matrix.arrayDimensions = {2, 3};
    matrix.initialValue = QVariantList{1, 2, 3, 4, 5, 6};
    matrix.source.substituted = true;
    data.nodes.append(matrix);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("structures.uaserver"));
    const Serializer::SaveResult saved = Serializer::save(path, data);
    QVERIFY2(saved.ok, qPrintable(saved.errorString));
    const Serializer::LoadResult loaded = Serializer::load(path);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));
    const ProjectData &copy = loaded.data;

    QCOMPARE(copy.formatVersion, 2);
    QCOMPARE(copy.structTypes.size(), 1);
    QCOMPARE(copy.structTypes.first().name, QStringLiteral("ST_HMI_Button"));
    QCOMPARE(copy.structTypes.first().originalNodeId,
             QStringLiteral("ns=4;s=|type|PLC.Application.ST_HMI_Button"));

    const Node &buttonCopy = copy.nodes.at(0);
    QVERIFY(buttonCopy.isStructure());
    QCOMPARE(buttonCopy.structTypeId, QStringLiteral("ns=1;s=Type.Button"));
    QCOMPARE(buttonCopy.valueRank, 1);
    QCOMPARE(buttonCopy.arrayDimensions, QList<quint32>{2});
    QCOMPARE(buttonCopy.source.originalNodeId, button.source.originalNodeId);
    QCOMPARE(buttonCopy.source.builtInBase, QStringLiteral("Structure"));
    QCOMPARE(variableTypeText(buttonCopy, QStringLiteral("ST_HMI_Button")),
             QStringLiteral("ST_HMI_Button[2]"));

    const Node &matrixCopy = copy.nodes.at(1);
    QCOMPARE(matrixCopy.valueRank, 2);
    QCOMPARE(matrixCopy.arrayDimensions, (QList<quint32>{2, 3}));
    QCOMPARE(matrixCopy.initialValue.toList().size(), 6);
    QVERIFY(matrixCopy.source.substituted);
    QCOMPARE(variableTypeText(matrixCopy), QStringLiteral("Int32[2,3]"));
}

void ServerProjectSerializerTest::writesVersionOneWhenPossible()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("plain.uaserver"));
    QVERIFY(Serializer::save(path, makeSampleProject()).ok);

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("formatVersion")).toInt(), 1);
    QVERIFY(!root.contains(QStringLiteral("structTypes")));
}

void ServerProjectSerializerTest::writesAndReadsTwinSection()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("snapshots")));
    const QString snapshot = dir.filePath(QStringLiteral("snapshots/plc.uasnapshot.json"));
    const QString path = dir.filePath(QStringLiteral("twin.uaserver"));
    ProjectData project;
    project.displayName = QStringLiteral("Twin");
    project.twin.snapshotPath = snapshot;
    QVERIFY(project.isTwin());
    QVERIFY(Serializer::save(path, project).ok);

    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(root.value(QStringLiteral("formatVersion")).toInt(), 3);
    QCOMPARE(root.value(QStringLiteral("twin")).toObject().value(QStringLiteral("snapshot")).toString(),
             QStringLiteral("snapshots/plc.uasnapshot.json"));

    const Serializer::LoadResult loaded = Serializer::load(path);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));
    QVERIFY(loaded.data.isTwin());
    QCOMPARE(QDir::cleanPath(loaded.data.twin.snapshotPath), QDir::cleanPath(snapshot));
}

void ServerProjectSerializerTest::designedProjectStaysVersion2()
{
    ProjectData project;
    project.displayName = QStringLiteral("Designed");
    QVERIFY(!project.isTwin());
    const QJsonObject root = Serializer::toJson(project);
    QVERIFY(root.value(QStringLiteral("formatVersion")).toInt() <= 2);
    QVERIFY(!root.contains(QStringLiteral("twin")));
}

QTEST_GUILESS_MAIN(ServerProjectSerializerTest)

#include "tst_serverprojectserializer.moc"
