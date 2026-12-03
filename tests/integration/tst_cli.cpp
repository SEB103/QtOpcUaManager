// Integration test of the opcuamanager-cli executable against the Server Studio
// runtime: the endpoints, snapshot and diff commands, the stdout/stderr
// contract, exit codes and the argument checks that fail before connecting.

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <QOpcUaProvider>

#include "serverproject/serverprojectdata.h"
#include "serverproject/serverprojectserializer.h"

#ifndef OPCUA_SERVER_RUNTIME_PATH
#define OPCUA_SERVER_RUNTIME_PATH ""
#endif
#ifndef OPCUA_CLI_PATH
#define OPCUA_CLI_PATH ""
#endif

using namespace ServerProject;

namespace {
constexpr quint16 kPort = 48452;
//! The fixture's variable and folder in the namespace-URI form (the runtime assigns the index).
const QString kAnswer = QStringLiteral("nsu=urn:opcuamanager:clifixture;s=Demo.Answer");
const QString kDemo = QStringLiteral("nsu=urn:opcuamanager:clifixture;s=Demo");

/*!
 * \internal
 * \brief Result of one CLI run.
 */
struct CliRun
{
    int exitCode = -1;      //!< Process exit code; -1 when it did not finish.
    QByteArray out;         //!< Everything written to stdout.
    QByteArray err;         //!< Everything written to stderr.
    QJsonObject result;     //!< stdout parsed as one JSON object; empty if it is not one.
};
} // namespace

/*! Verifies the opcuamanager-cli command line against a local OpcUaServerRuntime. */
class CliTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Starts the runtime with a small project and takes one reference snapshot. */
    void initTestCase();

    /*! endpoints prints one JSON result with the runtime's endpoints. */
    void endpointsPrintsJson();

    /*! snapshot writes a readable file; stdout is one JSON object, the log goes to stderr. */
    void snapshotWritesFile();

    /*! diff of a snapshot with itself finds nothing and exits 0. */
    void diffSameFileIsEmpty();

    /*! diff of two different snapshots lists the change and exits 1. */
    void diffReportsDifference();

    /*! An existing output file is not overwritten without --force. */
    void refusesExistingOutput();

    /*! An output file in a missing directory fails before connecting. */
    void failsOnMissingDirectory();

    /*! --user without --password-stdin fails before connecting. */
    void rejectsUserWithoutPasswordStdin();

    /*! --help prints the usage and exits 0 without connecting. */
    void helpDoesNotConnect();

    /*! An unknown command prints only the JSON error result on stdout. */
    void unknownCommandPrintsOnlyJson();

    /*! An existing directory as output fails before connecting, even with --force. */
    void rejectsDirectoryAsOutput();

    /*! An output file that cannot be created fails before connecting. */
    void failsOnUnwritableOutput();

    /*! An empty --user fails instead of connecting anonymously. */
    void rejectsBlankUser();

    /*! --strategy strict with --max-array-elements fails before connecting. */
    void strictRejectsArrayLimit();

    /*! A strict snapshot of the runtime is complete and reports no reasons. */
    void strictSnapshotIsComplete();

    /*! --strategy fast writes a snapshot marked as fast. */
    void fastSnapshotRuns();

    /*! A None + anonymous endpoint is browsed over the direct open62541 session. */
    void snapshotUsesDirectBrowse();

    /*! The password from --password-stdin never appears in the output or the log. */
    void passwordNotInOutputOrLog();

    /*! twin writes a twin project for a snapshot and reports what it will serve. */
    void twinWritesProject();

    /*! twin refuses a snapshot it cannot read. */
    void twinRejectsMissingSnapshot();

    /*! find over a live endpoint prints the matching node and exits 0. */
    void findPrintsMatch();
    /*! read prints the current value. */
    void readPrintsValue();
    /*! describe prints the node with its access levels. */
    void describePrintsAccess();
    /*! find works on a snapshot file without a server. */
    void findOnSnapshotFile();
    /*! export writes a snapshot of the subtree to --output. */
    void exportWritesFile();
    /*! The password of a one-shot command never appears in its output. */
    void oneShotPasswordNotInOutput();
    /*! The endpoints result keeps its members. */
    void existingCommandsUnchanged();

    /*! Stops the runtime. */
    void cleanupTestCase();

private:
    /*! Runs the CLI with \a arguments, writing \a input to its stdin. */
    static CliRun run(const QStringList &arguments, const QByteArray &input = QByteArray());

    /*! Returns the runtime's discovery URL. */
    static QString endpoint();

    QTemporaryDir m_dir;
    QProcess m_runtime;
    QOpcUaProvider m_provider;
    QString m_reference; //!< Snapshot taken in initTestCase().
};

CliRun CliTest::run(const QStringList &arguments, const QByteArray &input)
{
    CliRun result;
    QProcess process;
    process.start(QStringLiteral(OPCUA_CLI_PATH), arguments);
    if (!process.waitForStarted(5000))
        return result;
    if (!input.isEmpty())
        process.write(input);
    process.closeWriteChannel();
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished(5000);
        return result;
    }
    result.exitCode = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    result.out = process.readAllStandardOutput();
    result.err = process.readAllStandardError();
    const QJsonDocument document = QJsonDocument::fromJson(result.out);
    if (document.isObject())
        result.result = document.object();
    return result;
}

QString CliTest::endpoint()
{
    return QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
}

void CliTest::initTestCase()
{
    const QString runtimePath = QStringLiteral(OPCUA_SERVER_RUNTIME_PATH);
    if (runtimePath.isEmpty() || !QFileInfo::exists(runtimePath))
        QSKIP("OpcUaServerRuntime executable is not available.");
    if (!QFileInfo::exists(QStringLiteral(OPCUA_CLI_PATH)))
        QSKIP("opcuamanager-cli executable is not available.");
    if (!m_provider.availableBackends().contains(QStringLiteral("open62541")))
        QSKIP("The open62541 client backend is not available.");
    QVERIFY(m_dir.isValid());

    ProjectData project;
    project.displayName = QStringLiteral("Fixture");
    project.server.endpoint.port = kPort;
    project.namespaces.append({QStringLiteral("urn:opcuamanager:clifixture")});
    Node folder;
    folder.kind = NodeKind::Folder;
    folder.nodeId = QStringLiteral("ns=1;s=Demo");
    folder.browseName = QStringLiteral("Demo");
    folder.displayName = QStringLiteral("Demo");
    project.nodes.append(folder);
    Node variable;
    variable.kind = NodeKind::Variable;
    variable.nodeId = QStringLiteral("ns=1;s=Demo.Answer");
    variable.parentNodeId = folder.nodeId;
    variable.browseName = QStringLiteral("Answer");
    variable.displayName = QStringLiteral("Answer");
    variable.dataType = QStringLiteral("Int32");
    variable.valueRank = -1;
    variable.initialValue = 42;
    project.nodes.append(variable);
    const QString projectPath = m_dir.filePath(QStringLiteral("fixture.uaserver"));
    const Serializer::SaveResult saved = Serializer::save(projectPath, project);
    QVERIFY2(saved.ok, qPrintable(saved.errorString));

    m_runtime.setProcessChannelMode(QProcess::MergedChannels);
    m_runtime.start(runtimePath,
                    {QStringLiteral("--project"), projectPath, QStringLiteral("--port"),
                     QString::number(kPort), QStringLiteral("--pki"),
                     m_dir.filePath(QStringLiteral("pki"))},
                    QIODevice::ReadWrite | QIODevice::Text);
    QVERIFY2(m_runtime.waitForStarted(5000), "runtime failed to start");
    bool ready = false;
    QElapsedTimer timer;
    timer.start();
    QByteArray output;
    while (timer.elapsed() < 15000 && !ready) {
        if (m_runtime.waitForReadyRead(1000)) {
            output += m_runtime.readAll();
            ready = output.contains("READY endpoint=");
        }
        if (m_runtime.state() == QProcess::NotRunning)
            break;
    }
    QVERIFY2(ready, output.constData());

    m_reference = m_dir.filePath(QStringLiteral("reference.uasnapshot.json"));
    const CliRun snapshot = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                                 endpoint(), QStringLiteral("--values"),
                                 QStringLiteral("--output"), m_reference});
    QVERIFY2(snapshot.exitCode == 0, snapshot.err.right(2000).constData());
}

void CliTest::endpointsPrintsJson()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"), endpoint()});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("apiVersion")).toInt(), 1);
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("endpoints"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QVERIFY(!result.result.value(QStringLiteral("endpoints")).toArray().isEmpty());
}

void CliTest::snapshotWritesFile()
{
    const QString output = m_dir.filePath(QStringLiteral("snapshot.uasnapshot.json"));
    const QString log = m_dir.filePath(QStringLiteral("snapshot.log"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--log"), log});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY2(!result.result.isEmpty(), result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("snapshot"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QCOMPARE(result.result.value(QStringLiteral("output")).toString(), output);
    QVERIFY(result.result.value(QStringLiteral("nodeCount")).toInt() > 0);
    QVERIFY(!result.err.isEmpty());
    QVERIFY(QFileInfo(log).size() > 0);

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("format")).toString(),
             QStringLiteral("opcuamanager.addressspace-snapshot"));
}

void CliTest::diffSameFileIsEmpty()
{
    const CliRun result = run({QStringLiteral("diff"), m_reference, m_reference});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("diff"));
    const QJsonObject summary = result.result.value(QStringLiteral("summary")).toObject();
    QCOMPARE(summary.value(QStringLiteral("changed")).toInt(), 0);
    QCOMPARE(summary.value(QStringLiteral("onlyLeft")).toInt(), 0);
    QVERIFY(summary.value(QStringLiteral("leftNodes")).toInt() > 0);
}

void CliTest::diffReportsDifference()
{
    QFile reference(m_reference);
    QVERIFY(reference.open(QIODevice::ReadOnly));
    QJsonObject document = QJsonDocument::fromJson(reference.readAll()).object();
    QJsonArray nodes = document.value(QStringLiteral("nodes")).toArray();
    qsizetype changed = -1;
    for (qsizetype i = 0; i < nodes.size() && changed < 0; ++i) {
        QJsonObject node = nodes.at(i).toObject();
        if (!node.value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")))
            continue;
        QJsonObject variable = node.value(QStringLiteral("variable")).toObject();
        variable.insert(QStringLiteral("valueRank"), 1);
        node.insert(QStringLiteral("variable"), variable);
        nodes.replace(i, node);
        changed = i;
    }
    QVERIFY(changed >= 0);
    document.insert(QStringLiteral("nodes"), nodes);
    const QString modified = m_dir.filePath(QStringLiteral("modified.uasnapshot.json"));
    QFile out(modified);
    QVERIFY(out.open(QIODevice::WriteOnly));
    out.write(QJsonDocument(document).toJson());
    out.close();

    const QString diffFile = m_dir.filePath(QStringLiteral("diff.json"));
    const CliRun result = run({QStringLiteral("diff"), m_reference, modified,
                               QStringLiteral("--output"), diffFile});
    QCOMPARE(result.exitCode, 1);
    QCOMPARE(result.result.value(QStringLiteral("summary")).toObject()
                 .value(QStringLiteral("changed")).toInt(), 1);
    QVERIFY(!result.result.contains(QStringLiteral("changed")));

    QFile written(diffFile);
    QVERIFY(written.open(QIODevice::ReadOnly));
    const QJsonArray entries = QJsonDocument::fromJson(written.readAll()).object()
                                   .value(QStringLiteral("changed")).toArray();
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().toObject().value(QStringLiteral("fields")).toArray().first()
                 .toObject().value(QStringLiteral("field")).toString(),
             QStringLiteral("variable.valueRank"));
}

void CliTest::refusesExistingOutput()
{
    const QString output = m_dir.filePath(QStringLiteral("existing.uasnapshot.json"));
    QFile file(output);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("keep");
    file.close();

    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QCOMPARE(result.exitCode, 2);
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Error"));
    QVERIFY(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("--force")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("keep"));
}

void CliTest::failsOnMissingDirectory()
{
    const QString output = m_dir.filePath(QStringLiteral("missing/dir/out.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               output});
    QCOMPARE(result.exitCode, 2);
    QVERIFY(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("directory")));
}

void CliTest::rejectsUserWithoutPasswordStdin()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--user"),
                               QStringLiteral("operator")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY(result.result.value(QStringLiteral("error")).toString()
                .contains(QStringLiteral("--password-stdin")));
}

void CliTest::helpDoesNotConnect()
{
    const CliRun result = run({QStringLiteral("--help")});
    QCOMPARE(result.exitCode, 0);
    QVERIFY(result.out.contains("snapshot"));
    QVERIFY(result.out.contains("diff"));
}

void CliTest::unknownCommandPrintsOnlyJson()
{
    const CliRun result = run({QStringLiteral("frobnicate")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(!result.result.isEmpty(), result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Error"));
    QVERIFY(result.err.contains("Usage"));
}

void CliTest::rejectsDirectoryAsOutput()
{
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               m_dir.path(), QStringLiteral("--force")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("is a directory")),
             result.out.constData());
}

void CliTest::failsOnUnwritableOutput()
{
    // '|' is not allowed in Windows file names, so the file cannot be created.
    const QString output = m_dir.filePath(QStringLiteral("bad|name.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               output});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("cannot write")),
             result.out.constData());
}

void CliTest::rejectsBlankUser()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--user"),
                               QStringLiteral(" "), QStringLiteral("--password-stdin")},
                              "secret\n");
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString().contains(QStringLiteral("--user")),
             result.out.constData());
}

void CliTest::strictRejectsArrayLimit()
{
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"),
                               QStringLiteral("opc.tcp://127.0.0.1:1"), QStringLiteral("--output"),
                               m_dir.filePath(QStringLiteral("limited.uasnapshot.json")),
                               QStringLiteral("--strategy"), QStringLiteral("strict"),
                               QStringLiteral("--max-array-elements"), QStringLiteral("10")});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("--max-array-elements")),
             result.out.constData());
}

void CliTest::strictSnapshotIsComplete()
{
    const QString output = m_dir.filePath(QStringLiteral("strict.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QVERIFY(result.result.value(QStringLiteral("complete")).toBool());
    QVERIFY(result.result.value(QStringLiteral("reasons")).toArray().isEmpty());
    QVERIFY(result.result.value(QStringLiteral("serverFindings")).isObject());

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("strategy")),
             QJsonValue(QStringLiteral("strict")));
}

void CliTest::snapshotUsesDirectBrowse()
{
    const QString output = m_dir.filePath(QStringLiteral("direct.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QVERIFY(result.result.value(QStringLiteral("complete")).toBool());

    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("limits")).toObject()
                 .value(QStringLiteral("browseProvider")).toString(),
             QStringLiteral("open62541"));
    const QJsonObject completion = document.value(QStringLiteral("completion")).toObject();
    const int serviceRequests = completion.value(QStringLiteral("browseServiceRequests")).toInt();
    QVERIFY(serviceRequests > 0);
    QVERIFY2(serviceRequests < completion.value(QStringLiteral("nodeCount")).toInt(),
             qPrintable(QString::number(serviceRequests)));
}

void CliTest::passwordNotInOutputOrLog()
{
    const QByteArray password("Pw-9f3c1e-never-shown");
    const QString output = m_dir.filePath(QStringLiteral("user.uasnapshot.json"));
    const QString log = m_dir.filePath(QStringLiteral("user.log"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--log"), log,
                               QStringLiteral("--user"), QStringLiteral("operator"),
                               QStringLiteral("--password-stdin")},
                              password + "\n");
    QVERIFY(!result.out.contains(password));
    QVERIFY(!result.err.contains(password));
    QFile logFile(log);
    if (logFile.open(QIODevice::ReadOnly))
        QVERIFY(!logFile.readAll().contains(password));
    QFile snapshot(output);
    if (snapshot.open(QIODevice::ReadOnly))
        QVERIFY(!snapshot.readAll().contains(password));
}

void CliTest::twinWritesProject()
{
    const QString project = m_dir.filePath(QStringLiteral("twin.uaserver"));
    const CliRun result = run({QStringLiteral("twin"), QStringLiteral("--snapshot"), m_reference,
                               QStringLiteral("--output"), project, QStringLiteral("--port"),
                               QStringLiteral("48470")});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("twin"));
    QCOMPARE(result.result.value(QStringLiteral("outcome")).toString(), QStringLiteral("Complete"));
    QVERIFY(result.result.value(QStringLiteral("nodes")).toInt() > 0);
    QVERIFY(result.result.value(QStringLiteral("simplifications")).isArray());

    const Serializer::LoadResult loaded = Serializer::load(project);
    QVERIFY2(loaded.ok, qPrintable(loaded.errorString));
    QVERIFY(loaded.data.isTwin());
    QCOMPARE(QFileInfo(loaded.data.twin.snapshotPath).canonicalFilePath(),
             QFileInfo(m_reference).canonicalFilePath());
    QCOMPARE(loaded.data.server.endpoint.port, quint16(48470));
}

void CliTest::twinRejectsMissingSnapshot()
{
    const CliRun result = run({QStringLiteral("twin"), QStringLiteral("--snapshot"),
                               m_dir.filePath(QStringLiteral("missing.uasnapshot.json")),
                               QStringLiteral("--output"),
                               m_dir.filePath(QStringLiteral("missing.uaserver"))});
    QCOMPARE(result.exitCode, 2);
    QVERIFY2(result.result.value(QStringLiteral("error")).toString()
                 .contains(QStringLiteral("missing.uasnapshot.json")),
             result.out.constData());
}

void CliTest::findPrintsMatch()
{
    const CliRun result = run({QStringLiteral("find"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--pattern"), QStringLiteral("Answer")});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QCOMPARE(result.result.value(QStringLiteral("apiVersion")).toInt(), 1);
    QCOMPARE(result.result.value(QStringLiteral("command")).toString(), QStringLiteral("find"));
    const QJsonArray matches = result.result.value(QStringLiteral("matches")).toArray();
    QCOMPARE(matches.size(), 1);
    QVERIFY(matches.first().toObject().value(QStringLiteral("nodeId")).toString().endsWith(
        QLatin1String(";s=Demo.Answer")));
}

void CliTest::readPrintsValue()
{
    const CliRun result = run({QStringLiteral("read"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    const QJsonObject entry = result.result.value(QStringLiteral("values")).toArray().first().toObject();
    QCOMPARE(entry.value(QStringLiteral("value")).toObject().value(QStringLiteral("data")).toInt(), 42);
    QCOMPARE(entry.value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
}

void CliTest::describePrintsAccess()
{
    const CliRun result = run({QStringLiteral("describe"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY(result.result.value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")));
    QVERIFY2(result.result.value(QStringLiteral("access")).toObject()
                 .value(QStringLiteral("words")).toArray().contains(QStringLiteral("read")),
             result.out.constData());
}

void CliTest::findOnSnapshotFile()
{
    const CliRun result = run({QStringLiteral("find"), QStringLiteral("--snapshot"), m_reference,
                               QStringLiteral("--pattern"), QStringLiteral("Answer")});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QVERIFY2(result.result.value(QStringLiteral("matches")).toArray().first().toObject()
                 .value(QStringLiteral("nodeId")).toString().endsWith(QLatin1String(";s=Demo.Answer")),
             result.out.constData());
}

void CliTest::exportWritesFile()
{
    const QString output = m_dir.filePath(QStringLiteral("export.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("export"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--root"), kDemo,
                               QStringLiteral("--output"), output, QStringLiteral("--values")});
    QVERIFY2(result.exitCode == 0, (result.out + result.err.right(2000)).constData());
    QCOMPARE(QDir::cleanPath(QDir::fromNativeSeparators(result.result.value(QStringLiteral("path")).toString())),
             QDir::cleanPath(output));
    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.readAll().contains("Demo.Answer"));
}

void CliTest::oneShotPasswordNotInOutput()
{
    const QByteArray password("Pw-6b1d0a-never-shown");
    const CliRun result = run({QStringLiteral("read"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--node"), kAnswer,
                               QStringLiteral("--user"), QStringLiteral("operator"),
                               QStringLiteral("--password-stdin")},
                              password + "\n");
    QVERIFY(result.exitCode >= 0);
    QVERIFY(!result.out.isEmpty());
    QVERIFY(!result.out.contains(password));
    QVERIFY(!result.err.contains(password));
}

void CliTest::existingCommandsUnchanged()
{
    const CliRun result = run({QStringLiteral("endpoints"), QStringLiteral("--endpoint"), endpoint()});
    QVERIFY2(result.exitCode == 0, result.err.right(2000).constData());
    QStringList keys = result.result.keys();
    keys.sort();
    QCOMPARE(keys, (QStringList{QStringLiteral("apiVersion"), QStringLiteral("command"),
                                QStringLiteral("endpoints"), QStringLiteral("outcome")}));
}

void CliTest::fastSnapshotRuns()
{
    const QString output = m_dir.filePath(QStringLiteral("fast.uasnapshot.json"));
    const CliRun result = run({QStringLiteral("snapshot"), QStringLiteral("--endpoint"), endpoint(),
                               QStringLiteral("--output"), output, QStringLiteral("--strategy"),
                               QStringLiteral("fast")});
    QVERIFY2(result.exitCode == 0, result.out.constData());
    QFile file(output);
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QJsonObject document = QJsonDocument::fromJson(file.readAll()).object();
    QCOMPARE(document.value(QStringLiteral("scope")).toObject().value(QStringLiteral("strategy")),
             QJsonValue(QStringLiteral("fast")));
}

void CliTest::cleanupTestCase()
{
    if (m_runtime.state() != QProcess::NotRunning) {
        m_runtime.kill();
        m_runtime.waitForFinished(5000);
    }
}

QTEST_GUILESS_MAIN(CliTest)

#include "tst_cli.moc"
