// Unit tests for the ServerHostCore foundation units.

#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include "serverhost/backoffschedule.h"
#include "serverhost/hostpaths.h"
#include "serverhost/hoststate.h"
#include "serverhost/runtimeoutput.h"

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

QTEST_GUILESS_MAIN(ServerHostCoreTest)

#include "tst_serverhostcore.moc"
