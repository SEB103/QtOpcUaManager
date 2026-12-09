// Unit tests for the ServerHostCore foundation units.

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QTemporaryDir>
#include <QUuid>
#include <QtTest>

#include "serverhost/autostart.h"
#include "serverhost/backoffschedule.h"
#include "serverhost/hostpaths.h"
#include "serverhost/hostslot.h"
#include "serverhost/hoststate.h"
#include "serverhost/rotatinglog.h"
#include "serverhost/runtimeoutput.h"
#include "serverproject/serverprojectserializer.h"
#include "serverproject/serverprojectvalidator.h"

using namespace ServerHost;

/*! Verifies paths, runtime output parsing, slot state persistence and backoff. */
class ServerHostCoreTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Data rows for parsesRuntimeLines(). */
    void parsesRuntimeLines_data();
    /*! Runtime stdout lines are classified and their payload extracted. */
    void parsesRuntimeLines();
    /*! Only exit codes 6..9 are permanent. */
    void permanentExitCodes();
    /*! A slot state survives a save/load round trip. */
    void slotStateRoundTrip();
    /*! The backoff schedule follows the agreed delays and reset rule. */
    void backoffSequence();
    /*! The control pipe name is stable and overridable. */
    void pipeNameIsStablePerUser();
    /*! OPCUAMANAGER_HOST_DIR overrides the slot directory. */
    void slotDirHonoursOverride();
    /*! A valid project is staged without touching current/. */
    void stageValidProject();
    /*! A project failing validation leaves the slot untouched. */
    void stageInvalidProjectLeavesSlotUntouched();
    /*! A twin snapshot is copied next to the project and referenced relatively. */
    void stageTwinCopiesSnapshotRelative();
    /*! Commit rotates current to previous; rollback restores it and records a warning. */
    void commitThenRollBack();
    /*! loadStaged accepts only directories below staging/. */
    void loadStagedRejectsOutsideDir();
    /*! A second deploy lock cannot be taken while one is held. */
    void concurrentStageIsRejected();
    /*! recoverSlot repairs an interrupted swap and clears staging. */
    void recoverAfterInterruptedSwap();
    /*! loadStaged keeps the source path recorded at stage time. */
    void loadStagedPreservesSourcePath();
    /*! loadStaged rejects paths that are not direct children of staging/ and accepts a trailing slash. */
    void loadStagedPathVariants();
    /*! A twin snapshot named like a slot file is rejected up front. */
    void stageTwinRejectsReservedSnapshotName();
    /*! A crash between current->previous and staging->current is repaired with the right state. */
    void recoverAfterInterruptedCommit();
    /*! Directories swapped but state.json stale: the state is re-derived from the directories. */
    void recoverAfterSwapBeforeSave();
    /*! previous.old leftovers are deleted or restored depending on previous/. */
    void recoverPreviousOld();
    /*! A rollback warning carries the failed project's source path. */
    void rollbackWarningKeepsSourcePath();
    /*! Enabling writes the quoted Run value, disabling removes it. */
    void autostartOnOff();
    /*! A Run value pointing at another or missing executable is enabled but does not match. */
    void autostartMismatch();
    /*! RotatingLog rotates at the size limit and keeps only the configured number of files. */
    void rotatingLogRotatesAndDropsOldest();

private:
    /*! Builds a valid designed project named \a name. */
    static ServerProject::ProjectData makeProject(const QString &name);
    /*! Writes a minimal valid snapshot file and returns its path. */
    static QString writeSnapshot(const QString &dir);
};

void ServerHostCoreTest::parsesRuntimeLines_data()
{
    QTest::addColumn<QString>("line");
    QTest::addColumn<int>("kind");
    QTest::addColumn<QString>("value");

    using K = RuntimeLine::Kind;
    QTest::newRow("ready") << QStringLiteral("READY endpoint=opc.tcp://127.0.0.1:4840\r")
                           << int(K::Ready) << QStringLiteral("opc.tcp://127.0.0.1:4840");
    QTest::newRow("control") << QStringLiteral("CONTROL pipe=opcuamanager-runtime-12")
                             << int(K::Control) << QStringLiteral("opcuamanager-runtime-12");
    QTest::newRow("error") << QStringLiteral("ERROR failed to load project: x")
                           << int(K::Error) << QStringLiteral("failed to load project: x");
    QTest::newRow("stopped") << QStringLiteral("STOPPED") << int(K::Stopped) << QString();
    QTest::newRow("other") << QStringLiteral("info") << int(K::Other) << QString();
}

void ServerHostCoreTest::parsesRuntimeLines()
{
    QFETCH(QString, line);
    QFETCH(int, kind);
    QFETCH(QString, value);

    const RuntimeLine parsed = parseRuntimeLine(line);
    QCOMPARE(int(parsed.kind), kind);
    QCOMPARE(parsed.value, value);
}

void ServerHostCoreTest::permanentExitCodes()
{
    for (int code : {6, 7, 8, 9})
        QVERIFY2(isPermanentExitCode(code), qPrintable(QString::number(code)));
    for (int code : {0, 1, 2, 3, 4, 5})
        QVERIFY2(!isPermanentExitCode(code), qPrintable(QString::number(code)));
}

void ServerHostCoreTest::slotStateRoundTrip()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    QVERIFY(!loadSlotState(dir.path()).current.has_value());

    SlotState state;
    DeployedProject current;
    current.name = QStringLiteral("Plant");
    current.sourcePath = QStringLiteral("C:/p/plant.uaserver");
    current.deployedAt = QDateTime(QDate(2026, 12, 8), QTime(10, 30, 15, 250), Qt::UTC);
    current.port = 4840;
    current.isTwin = true;
    current.provenReady = true;
    state.current = current;

    DeployedProject previous;
    previous.name = QStringLiteral("Old");
    previous.sourcePath = QStringLiteral("C:/p/old.uaserver");
    previous.deployedAt = QDateTime(QDate(2026, 12, 1), QTime(8, 0), Qt::UTC);
    previous.port = 4841;
    state.previous = previous;

    DeployWarning warning;
    warning.failedProject = QStringLiteral("Broken");
    warning.sourcePath = QStringLiteral("C:/p/broken.uaserver");
    warning.error = QStringLiteral("port in use");
    warning.at = QDateTime(QDate(2026, 12, 8), QTime(11, 0), Qt::UTC);
    state.warning = warning;

    QString error;
    QVERIFY2(saveSlotState(dir.path(), state, &error), qPrintable(error));

    const SlotState loaded = loadSlotState(dir.path());
    QVERIFY(loaded.current && loaded.previous && loaded.warning);
    QCOMPARE(loaded.current->name, current.name);
    QCOMPARE(loaded.current->sourcePath, current.sourcePath);
    QCOMPARE(loaded.current->deployedAt, current.deployedAt);
    QCOMPARE(loaded.current->port, quint16(4840));
    QVERIFY(loaded.current->isTwin);
    QVERIFY(loaded.current->provenReady);
    QCOMPARE(loaded.previous->name, previous.name);
    QCOMPARE(loaded.previous->port, quint16(4841));
    QVERIFY(!loaded.previous->isTwin);
    QVERIFY(!loaded.previous->provenReady);
    QCOMPARE(loaded.warning->failedProject, warning.failedProject);
    QCOMPARE(loaded.warning->sourcePath, warning.sourcePath);
    QCOMPARE(loaded.warning->error, warning.error);
    QCOMPARE(loaded.warning->at, warning.at);
    QVERIFY(!toJson(loaded).isEmpty());
}

void ServerHostCoreTest::backoffSequence()
{
    BackoffSchedule schedule;
    QList<int> delays;
    for (int i = 0; i < 8; ++i)
        delays << schedule.nextDelayMs();
    QCOMPARE(delays, (QList<int>{1000, 2000, 5000, 10000, 30000, 60000, 60000, 60000}));
    QCOMPARE(schedule.attempts(), 8);

    schedule.reset();
    QCOMPARE(schedule.attempts(), 0);
    QCOMPARE(schedule.nextDelayMs(), 1000);

    const qint64 start = 1'000'000;
    schedule.noteRunningSince(start);
    QVERIFY(!schedule.shouldReset(start + 599'999));
    QVERIFY(schedule.shouldReset(start + 600'000));
}

void ServerHostCoreTest::pipeNameIsStablePerUser()
{
    const QByteArray saved = qgetenv("OPCUAMANAGER_HOST_PIPE");
    qunsetenv("OPCUAMANAGER_HOST_PIPE");

    const QString name = controlPipeName();
    QCOMPARE(controlPipeName(), name);
    QVERIFY2(QRegularExpression(QStringLiteral("^opcuamanager-host-[0-9a-f]{12}$"))
                 .match(name).hasMatch(),
             qPrintable(name));

    qputenv("OPCUAMANAGER_HOST_PIPE", "x");
    QCOMPARE(controlPipeName(), QStringLiteral("x"));

    if (saved.isNull())
        qunsetenv("OPCUAMANAGER_HOST_PIPE");
    else
        qputenv("OPCUAMANAGER_HOST_PIPE", saved);
}

void ServerHostCoreTest::slotDirHonoursOverride()
{
    const QByteArray saved = qgetenv("OPCUAMANAGER_HOST_DIR");
    qputenv("OPCUAMANAGER_HOST_DIR", "C:/some/slot");
    QCOMPARE(slotDir(), QStringLiteral("C:/some/slot"));

    if (saved.isNull())
        qunsetenv("OPCUAMANAGER_HOST_DIR");
    else
        qputenv("OPCUAMANAGER_HOST_DIR", saved);
}

ServerProject::ProjectData ServerHostCoreTest::makeProject(const QString &name)
{
    using namespace ServerProject;
    ProjectData data;
    data.displayName = name;
    data.server.endpoint.port = 4850;
    data.namespaces.append({QStringLiteral("urn:opcuamanager:demo")});

    Node folder;
    folder.kind = NodeKind::Folder;
    folder.nodeId = QStringLiteral("ns=1;s=Test");
    folder.browseName = QStringLiteral("Test");
    data.nodes.append(folder);

    Node variable;
    variable.kind = NodeKind::Variable;
    variable.nodeId = QStringLiteral("ns=1;s=Test.Value");
    variable.parentNodeId = folder.nodeId;
    variable.browseName = QStringLiteral("Value");
    variable.dataType = QStringLiteral("Int32");
    variable.valueRank = -1;
    data.nodes.append(variable);
    return data;
}

QString ServerHostCoreTest::writeSnapshot(const QString &dir)
{
    const QString path = QDir(dir).filePath(QStringLiteral("plc.uasnapshot.json"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return {};
    file.write(QByteArray(R"({"format":"opcuamanager.addressspace-snapshot","formatVersion":2,
"namespaces":[{"index":0,"uri":"http://opcfoundation.org/UA/"},{"index":1,"uri":"urn:twin:app"}],
"scope":{"kind":"Node","rootNodeId":"ns=1;s=Root","includeValues":true},
"completion":{"complete":true,"reasons":[]},"server":{},"dataTypes":[],
"nodes":[{"nodeId":"ns=1;s=Root","nodeClass":"Object","browseName":{"namespaceIndex":1,"name":"Root"}}]})"));
    return path;
}

void ServerHostCoreTest::stageValidProject()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const StageResult r = stageProject(slot.path(), makeProject(QStringLiteral("A")),
                                       QStringLiteral("C:/src/a.uaserver"));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(QFileInfo::exists(QDir(r.stagingDir).filePath(QStringLiteral("project.uaserver"))));
    QVERIFY(!QFileInfo::exists(slot.filePath(QStringLiteral("current"))));
    QCOMPARE(r.project.name, QStringLiteral("A"));
    QCOMPARE(int(r.project.port), 4850);
    QVERIFY(!r.project.isTwin);
    QCOMPARE(r.project.sourcePath, QStringLiteral("C:/src/a.uaserver"));
}

void ServerHostCoreTest::stageInvalidProjectLeavesSlotUntouched()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(a.ok);
    QString error;
    QVERIFY2(commitStaged(slot.path(), a, &error), qPrintable(error));
    QFile before(slot.filePath(QStringLiteral("state.json")));
    QVERIFY(before.open(QIODevice::ReadOnly));
    const QByteArray stateBefore = before.readAll();
    before.close();
    QVERIFY(!stateBefore.isEmpty());

    ServerProject::ProjectData bad = makeProject(QStringLiteral("Bad"));
    bad.nodes[1].nodeId = bad.nodes[0].nodeId; // duplicate node id
    const StageResult r = stageProject(slot.path(), bad, {});
    QVERIFY(!r.ok);
    QVERIFY(!r.error.isEmpty());
    QVERIFY(QDir(slot.filePath(QStringLiteral("staging")))
                .entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    QVERIFY(QFileInfo::exists(currentProjectFile(slot.path())));
    QFile after(slot.filePath(QStringLiteral("state.json")));
    QVERIFY(after.open(QIODevice::ReadOnly));
    QCOMPARE(after.readAll(), stateBefore);
}

void ServerHostCoreTest::stageTwinCopiesSnapshotRelative()
{
    QTemporaryDir slot;
    QTemporaryDir elsewhere;
    QVERIFY(slot.isValid() && elsewhere.isValid());
    const QString snapshot = writeSnapshot(elsewhere.path());
    QVERIFY(!snapshot.isEmpty());

    ServerProject::ProjectData twin;
    twin.displayName = QStringLiteral("Twin");
    twin.twin.snapshotPath = snapshot;
    const StageResult r = stageProject(slot.path(), twin, {});
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(r.project.isTwin);
    QVERIFY(QFileInfo::exists(QDir(r.stagingDir).filePath(QStringLiteral("plc.uasnapshot.json"))));

    QFile file(QDir(r.stagingDir).filePath(QStringLiteral("project.uaserver")));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const QString stored = QJsonDocument::fromJson(file.readAll()).object()
                               .value(QStringLiteral("twin")).toObject()
                               .value(QStringLiteral("snapshot")).toString();
    QCOMPARE(stored, QStringLiteral("plc.uasnapshot.json"));
    QVERIFY(!QDir::isAbsolutePath(stored));

    ServerProject::ProjectData missing;
    missing.displayName = QStringLiteral("Missing");
    missing.twin.snapshotPath = elsewhere.filePath(QStringLiteral("nope.json"));
    const StageResult bad = stageProject(slot.path(), missing, {});
    QVERIFY(!bad.ok);
    QVERIFY(!bad.error.isEmpty());
}

void ServerHostCoreTest::commitThenRollBack()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    QString error;
    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(a.ok);
    QVERIFY2(commitStaged(slot.path(), a, &error), qPrintable(error));
    const StageResult b = stageProject(slot.path(), makeProject(QStringLiteral("B")),
                                       QStringLiteral("C:/src/b.uaserver"));
    QVERIFY(b.ok);
    QVERIFY2(commitStaged(slot.path(), b, &error), qPrintable(error));

    SlotState state = loadSlotState(slot.path());
    QVERIFY(state.current && state.previous);
    QCOMPARE(state.current->name, QStringLiteral("B"));
    QVERIFY(!state.current->provenReady);
    QCOMPARE(state.previous->name, QStringLiteral("A"));
    QVERIFY(!state.warning);

    QVERIFY(markProvenReady(slot.path()));
    QVERIFY(loadSlotState(slot.path()).current->provenReady);

    QVERIFY2(rollBackFailedDeploy(slot.path(), QStringLiteral("boom"), &error), qPrintable(error));
    state = loadSlotState(slot.path());
    QVERIFY(state.current);
    QCOMPARE(state.current->name, QStringLiteral("A"));
    QVERIFY(!state.previous);
    QVERIFY(state.warning);
    QCOMPARE(state.warning->failedProject, QStringLiteral("B"));
    QCOMPARE(state.warning->sourcePath, QStringLiteral("C:/src/b.uaserver"));
    QCOMPARE(state.warning->error, QStringLiteral("boom"));
    QVERIFY(!QFileInfo::exists(slot.filePath(QStringLiteral("previous"))));
    const auto loaded = ServerProject::Serializer::load(currentProjectFile(slot.path()));
    QVERIFY(loaded.ok);
    QCOMPARE(loaded.data.displayName, QStringLiteral("A"));

    QVERIFY(clearWarning(slot.path()));
    QVERIFY(!loadSlotState(slot.path()).warning);
}

void ServerHostCoreTest::loadStagedRejectsOutsideDir()
{
    QTemporaryDir slot;
    QTemporaryDir outside;
    QVERIFY(slot.isValid() && outside.isValid());
    const StageResult r = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(r.ok);
    QVERIFY(ServerProject::Serializer::save(outside.filePath(QStringLiteral("project.uaserver")),
                                            makeProject(QStringLiteral("O"))).ok);
    QVERIFY(!loadStaged(slot.path(), outside.path()).ok);

    const StageResult again = loadStaged(slot.path(), r.stagingDir);
    QVERIFY2(again.ok, qPrintable(again.error));
    QCOMPARE(again.project.name, QStringLiteral("A"));
}

void ServerHostCoreTest::concurrentStageIsRejected()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const auto first = lockDeploy(slot.path(), 0);
    QVERIFY(first);
    QVERIFY(!lockDeploy(slot.path(), 200));
}

void ServerHostCoreTest::recoverAfterInterruptedSwap()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const QString previous = slot.filePath(QStringLiteral("previous"));
    QVERIFY(QDir().mkpath(previous));
    QVERIFY(ServerProject::Serializer::save(QDir(previous).filePath(QStringLiteral("project.uaserver")),
                                            makeProject(QStringLiteral("A"))).ok);
    QVERIFY(QDir().mkpath(slot.filePath(QStringLiteral("staging/x"))));

    SlotState state;
    DeployedProject a;
    a.name = QStringLiteral("A");
    state.previous = a;
    QString error;
    QVERIFY(saveSlotState(slot.path(), state, &error));

    recoverSlot(slot.path());
    QVERIFY(QFileInfo::exists(currentProjectFile(slot.path())));
    QVERIFY(!QFileInfo::exists(previous));
    QVERIFY(QDir(slot.filePath(QStringLiteral("staging")))
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    state = loadSlotState(slot.path());
    QVERIFY(state.current);
    QCOMPARE(state.current->name, QStringLiteral("A"));
    QVERIFY(!state.previous);
}

void ServerHostCoreTest::loadStagedPreservesSourcePath()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const StageResult r = stageProject(slot.path(), makeProject(QStringLiteral("A")),
                                       QStringLiteral("C:/src/a.uaserver"));
    QVERIFY(r.ok);
    const StageResult again = loadStaged(slot.path(), r.stagingDir);
    QVERIFY2(again.ok, qPrintable(again.error));
    QCOMPARE(again.project.sourcePath, QStringLiteral("C:/src/a.uaserver"));
    QCOMPARE(again.project.deployedAt, r.project.deployedAt);
    QCOMPARE(int(again.project.port), 4850);
}

void ServerHostCoreTest::loadStagedPathVariants()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    const StageResult r = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(r.ok);
    QVERIFY(QDir().mkpath(slot.filePath(QStringLiteral("x"))));
    QVERIFY(ServerProject::Serializer::save(slot.filePath(QStringLiteral("x/project.uaserver")),
                                            makeProject(QStringLiteral("X"))).ok);
    QVERIFY(QDir().mkpath(slot.filePath(QStringLiteral("staging-evil/x"))));

    QVERIFY(!loadStaged(slot.path(), slot.filePath(QStringLiteral("staging"))).ok);
    QVERIFY(!loadStaged(slot.path(), slot.filePath(QStringLiteral("staging/../x"))).ok);
    QVERIFY(!loadStaged(slot.path(), slot.filePath(QStringLiteral("staging-evil/x"))).ok);
    QVERIFY(loadStaged(slot.path(), r.stagingDir + QLatin1Char('/')).ok);
}

void ServerHostCoreTest::stageTwinRejectsReservedSnapshotName()
{
    QTemporaryDir slot;
    QTemporaryDir elsewhere;
    QVERIFY(slot.isValid() && elsewhere.isValid());
    for (const QString &name : {QStringLiteral("project.uaserver"), QStringLiteral("deploy.json")}) {
        const QString path = elsewhere.filePath(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{}");
        file.close();
        ServerProject::ProjectData twin;
        twin.displayName = QStringLiteral("Twin");
        twin.twin.snapshotPath = path;
        const StageResult r = stageProject(slot.path(), twin, {});
        QVERIFY(!r.ok);
        QVERIFY(r.error.contains(name));
    }
}

void ServerHostCoreTest::recoverAfterInterruptedCommit()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    QString error;
    const StageResult older = stageProject(slot.path(), makeProject(QStringLiteral("Older")), {});
    QVERIFY(older.ok && commitStaged(slot.path(), older, &error));
    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")),
                                       QStringLiteral("C:/src/a.uaserver"));
    QVERIFY(a.ok && commitStaged(slot.path(), a, &error));
    QVERIFY(markProvenReady(slot.path()));

    // Simulate the crash: previous/ holds A, current/ is missing, state is stale.
    QVERIFY(QDir(slot.filePath(QStringLiteral("previous"))).removeRecursively());
    QVERIFY(QDir(slot.path()).rename(QStringLiteral("current"), QStringLiteral("previous")));

    recoverSlot(slot.path());
    QVERIFY(QFileInfo::exists(currentProjectFile(slot.path())));
    QVERIFY(!QFileInfo::exists(slot.filePath(QStringLiteral("previous"))));
    const SlotState state = loadSlotState(slot.path());
    QVERIFY(state.current);
    QCOMPARE(state.current->name, QStringLiteral("A"));
    QCOMPARE(state.current->sourcePath, QStringLiteral("C:/src/a.uaserver"));
    QVERIFY(state.current->provenReady);
    QVERIFY(!state.previous);
}

void ServerHostCoreTest::recoverAfterSwapBeforeSave()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    QString error;
    const StageResult older = stageProject(slot.path(), makeProject(QStringLiteral("Older")), {});
    QVERIFY(older.ok && commitStaged(slot.path(), older, &error));
    QVERIFY(markProvenReady(slot.path()));
    QFile stateFile(slot.filePath(QStringLiteral("state.json")));
    QVERIFY(stateFile.open(QIODevice::ReadOnly));
    const QByteArray oldState = stateFile.readAll();
    stateFile.close();

    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(a.ok && commitStaged(slot.path(), a, &error));
    QVERIFY(stateFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    stateFile.write(oldState);
    stateFile.close();

    recoverSlot(slot.path());
    const SlotState state = loadSlotState(slot.path());
    QVERIFY(state.current && state.previous);
    QCOMPARE(state.current->name, QStringLiteral("A"));
    QVERIFY(!state.current->provenReady);
    QCOMPARE(state.previous->name, QStringLiteral("Older"));
}

void ServerHostCoreTest::recoverPreviousOld()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    QString error;
    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(a.ok && commitStaged(slot.path(), a, &error));
    const StageResult b = stageProject(slot.path(), makeProject(QStringLiteral("B")), {});
    QVERIFY(b.ok && commitStaged(slot.path(), b, &error));

    // previous/ missing, previous.old present: restored.
    QDir dir(slot.path());
    QVERIFY(dir.rename(QStringLiteral("previous"), QStringLiteral("previous.old")));
    recoverSlot(slot.path());
    QVERIFY(QFileInfo::exists(slot.filePath(QStringLiteral("previous"))));
    QVERIFY(!QFileInfo::exists(slot.filePath(QStringLiteral("previous.old"))));
    QCOMPARE(loadSlotState(slot.path()).previous->name, QStringLiteral("A"));

    // both present: previous.old is dropped.
    QVERIFY(QDir().mkpath(slot.filePath(QStringLiteral("previous.old/junk"))));
    recoverSlot(slot.path());
    QVERIFY(!QFileInfo::exists(slot.filePath(QStringLiteral("previous.old"))));
    QVERIFY(QFileInfo::exists(slot.filePath(QStringLiteral("previous"))));
}

void ServerHostCoreTest::rollbackWarningKeepsSourcePath()
{
    QTemporaryDir slot;
    QVERIFY(slot.isValid());
    QString error;
    const StageResult a = stageProject(slot.path(), makeProject(QStringLiteral("A")), {});
    QVERIFY(a.ok && commitStaged(slot.path(), a, &error));
    const StageResult b = stageProject(slot.path(), makeProject(QStringLiteral("B")),
                                       QStringLiteral("C:/src/b.uaserver"));
    QVERIFY(b.ok);
    // The host only knows the staging directory.
    const StageResult viaHost = loadStaged(slot.path(), b.stagingDir);
    QVERIFY(viaHost.ok && commitStaged(slot.path(), viaHost, &error));
    QVERIFY(rollBackFailedDeploy(slot.path(), QStringLiteral("boom"), &error));
    QCOMPARE(loadSlotState(slot.path()).warning->sourcePath, QStringLiteral("C:/src/b.uaserver"));
}

/*!
 * Redirects the autostart registry key to a unique throw-away test key and
 * removes it again (restoring the environment) on destruction. The real
 * HKCU Run key is never addressed.
 */
class AutostartKeyGuard
{
public:
    AutostartKeyGuard()
        : m_hadOld(qEnvironmentVariableIsSet(kEnv))
        , m_old(qgetenv(kEnv))
        , m_name(QStringLiteral("Run-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
    {
        m_key = QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest\\") + m_name;
        qputenv(kEnv, m_key.toLocal8Bit());
    }
    ~AutostartKeyGuard()
    {
        QSettings parent(QStringLiteral("HKEY_CURRENT_USER\\Software\\OpcUaManagerTest"),
                         QSettings::NativeFormat);
        parent.remove(m_name);
        parent.sync();
        if (parent.childKeys().isEmpty() && parent.childGroups().isEmpty()) {
            QSettings root(QStringLiteral("HKEY_CURRENT_USER\\Software"), QSettings::NativeFormat);
            root.remove(QStringLiteral("OpcUaManagerTest"));
            root.sync();
        }
        if (m_hadOld)
            qputenv(kEnv, m_old);
        else
            qunsetenv(kEnv);
    }
    QString key() const { return m_key; }

private:
    static constexpr const char *kEnv = "OPCUAMANAGER_AUTOSTART_KEY";
    bool m_hadOld;
    QByteArray m_old;
    QString m_name;
    QString m_key;
};

void ServerHostCoreTest::autostartOnOff()
{
    AutostartKeyGuard guard;
    QCOMPARE(runKeyPath(), guard.key());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString exe = dir.filePath(QStringLiteral("OpcUaServerHost.exe"));
    QFile f(exe);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();

    QVERIFY(!autostartInfo(exe).enabled);

    QString error;
    QVERIFY2(setAutostart(true, exe, &error), qPrintable(error));

    QSettings settings(guard.key(), QSettings::NativeFormat);
    QCOMPARE(settings.value(QStringLiteral("OpcUaManagerServerHost")).toString(),
             QStringLiteral("\"") + QDir::toNativeSeparators(exe) + QStringLiteral("\" --autostart"));

    const AutostartInfo on = autostartInfo(exe);
    QVERIFY(on.enabled);
    QVERIFY(on.matches);
    QCOMPARE(QDir::cleanPath(on.path).toLower(), QDir::cleanPath(exe).toLower());

    QVERIFY2(setAutostart(false, exe, &error), qPrintable(error));
    settings.sync();
    QVERIFY(!settings.contains(QStringLiteral("OpcUaManagerServerHost")));
    const AutostartInfo off = autostartInfo(exe);
    QVERIFY(!off.enabled);
    QVERIFY(!off.matches);

    // Disabling when already absent is not an error.
    QVERIFY2(setAutostart(false, exe, &error), qPrintable(error));
}

void ServerHostCoreTest::autostartMismatch()
{
    AutostartKeyGuard guard;

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString real = dir.filePath(QStringLiteral("OpcUaServerHost.exe"));
    QFile f(real);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();

    // Registered exe does not exist.
    const QString missing = dir.filePath(QStringLiteral("gone/OpcUaServerHost.exe"));
    QString error;
    QVERIFY2(setAutostart(true, missing, &error), qPrintable(error));
    AutostartInfo info = autostartInfo(real);
    QVERIFY(info.enabled);
    QVERIFY(!info.matches);
    QCOMPARE(QDir::cleanPath(info.path).toLower(), QDir::cleanPath(missing).toLower());

    // Registered exe exists but differs from the expected one.
    const QString other = dir.filePath(QStringLiteral("Other.exe"));
    QFile g(other);
    QVERIFY(g.open(QIODevice::WriteOnly));
    g.close();
    QVERIFY2(setAutostart(true, other, &error), qPrintable(error));
    info = autostartInfo(real);
    QVERIFY(info.enabled);
    QVERIFY(!info.matches);

    // Case and separator differences still match.
    QVERIFY2(setAutostart(true, real, &error), qPrintable(error));
    info = autostartInfo(QDir::toNativeSeparators(real).toUpper());
    QVERIFY(info.matches);
}

void ServerHostCoreTest::rotatingLogRotatesAndDropsOldest()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("logs/host.log"));
    {
        RotatingLog log(path, 10, 2);
        for (int i = 1; i <= 5; ++i)
            log.append(QByteArray::number(i).repeated(6)); // each append is 6 bytes: one per file
    }
    const auto read = [](const QString &file) {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
    };
    QCOMPARE(read(path), QByteArray("555555"));
    QCOMPARE(read(path + QStringLiteral(".1")), QByteArray("444444"));
    QCOMPARE(read(path + QStringLiteral(".2")), QByteArray("333333"));
    QVERIFY(!QFileInfo::exists(path + QStringLiteral(".3")));
}

QTEST_GUILESS_MAIN(ServerHostCoreTest)

#include "tst_serverhostcore.moc"
