// Integration test for the agent's live sources against the CODESYS-like
// fixture server: connecting by profile, server facts, secrets and session
// loss. Read-only: no test writes to the server.

#include <QtTest>

#include <QJsonDocument>
#include <QMutex>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "agent/agenttools.h"
#include "agent/livesource.h"
#include "core/apppaths.h"
#include "core/networkscanresult.h"
#include "plcfixture.h"
#include "serverproject/twinmodel.h"

using namespace Agent;

namespace {

constexpr UA_UInt16 kPort = 48460;
const QByteArray kSecretVariable = "M4_LIVE_TEST_PW";
const QByteArray kSecretValue = "pw-very-secret-42";

QMutex g_logMutex;
QStringList g_log;
QtMessageHandler g_previousHandler = nullptr;

/*!
 * \internal
 * \brief Keeps every log line for the secret checks and passes it on.
 * \param type Message type.
 * \param context Message context.
 * \param message Message text.
 */
void captureLog(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    {
        QMutexLocker locker(&g_logMutex);
        g_log.append(message);
    }
    if (g_previousHandler)
        g_previousHandler(type, context, message);
}

/*!
 * \internal
 * \brief Outcome of one tool call.
 */
struct Outcome
{
    bool answered = false; //!< Whether the reply arrived.
    QJsonObject result;    //!< Result on success.
    QString error;         //!< Error; empty on success.
    QString detail;        //!< Detail of the error.
};

} // namespace

/*! Verifies live sources of AgentTools against the fixture server. */
class AgentLiveTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();
    void init();
    void cleanup();

    /*! connect opens a session named like the profile and reports the namespaces. */
    void connectByProfile();
    /*! connect refuses a server that is not in the profiles file. */
    void connectRefusesUnknownProfile();
    /*! server_info reports the server's operation limits. */
    void serverInfoHasLimits();
    /*! A refused and an accepted login report the password neither in results nor in the log. */
    void passwordNeverInResults();
    /*! A stopped server marks the source lost; connect works again after a restart. */
    void sessionLossMarksSourceLost();

    /*! find traverses an unknown root on demand and reports complete coverage. */
    void findTraversesOnDemand();
    /*! A second find below a covered root answers from the cache. */
    void findSecondTimeFromCache();
    /*! A budget smaller than the subtree reports incomplete coverage with a hint. */
    void findBudgetReportsIncomplete();
    /*! browse lists the root's children in browse order. */
    void browseOneLevel();
    /*! browse resolves a path whose levels are not cached yet. */
    void browsePathLoadsLevels();
    /*! Two calls issued during a traversal both answer, in order. */
    void callsQueueDuringTraversal();
    /*! A cancelled index sends no answer and leaves the source usable. */
    void cancelStopsTraversal();
    /*! Cancelling a running traversal stops it without an answer; the source stays usable. */
    void cancelDuringTraversal();
    /*! A call pending on a hanging server ends with "session lost" when the server goes. */
    void sessionLossEndsPendingCall();
    /*! describe_node and browse of cached nodes answer while a long traversal runs. */
    void cachedCallsAnswerDuringTraversal();
    /*! Two sessions open at once close one after the other, and a new one opens after them. */
    void twoSessionsCloseInTurn();

    /*! describe of Panel lists its members in browse order. */
    void describeNodeOfPanel();
    /*! describe_type learns ST_Panel's layout from an instance and verifies it. */
    void describeTypeDerivesVerifiedLayout();
    /*! describe_type of a type with no instance seen yet tells the agent to find one. */
    void describeTypeWithoutInstanceExplains();
    /*! read decodes a structure value by its verified layout. */
    void readDecodesStructure();
    /*! read returns scalar values with status and timestamps. */
    void readScalarsAndStatus();
    /*! read splits more references than MaxNodesPerRead into several requests. */
    void readBatchesAboveServerLimit();
    /*! An unknown node is a per-node status, not a failed call. */
    void readUnknownNodeIsPerNodeError();
    /*! describe_node, browse and find on a NodeId the server does not have answer "node not found". */
    void unknownNodeIdIsNotFound();
    /*! The event loop keeps running while a traversal of 20 000 nodes is turned into the cache. */
    void largeTraversalKeepsEventLoopResponsive();
    /*! A profile root in the nsu= form is the same root as its ns= form. */
    void profileRootInNsuForm();
    /*! describe_node tells when the value it shows was read. */
    void describeNodeValueHasCaptureTime();
    /*! read decodes an array of structures element by element. */
    void readDecodesArrayOfStructures();

    /*! export writes a loadable v2 snapshot of the subtree below the data directory. */
    void exportWritesSnapshot();
    /*! Queries leave the type dictionary of the server alone; an exported snapshot carries it. */
    void dictionaryOnlyReadForExport();
    /*! export refuses to replace an existing file without overwrite. */
    void exportRefusesExisting();
    /*! export refuses a path outside the data directory and the write directories. */
    void exportOutsideWriteDirsRefused();

    /*! discover finds the fixture and makes it candidate 1. */
    void discoverFindsFixture();
    /*! A second discover during a running one is refused; the first still answers. */
    void discoverBusyWhileRunning();
    /*! A cancelled discover answers as incomplete and keeps the candidates of the one before. */
    void discoverCancelKeepsCandidates();
    /*! The number of a server that has a profile connects with that profile. */
    void connectByCandidateUsesProfile();
    /*! A discovered server connects by its number and answers reads, allowed by the discovery. */
    void connectByCandidate();
    /*! A discovered server connects by its endpoint under a chosen name. */
    void connectByDiscoveredEndpoint();
    /*! A server connected by profile says so. */
    void connectByProfileReportsAllowedByProfile();
    /*! Connecting again reuses the session; a name of another server is refused. */
    void connectDiscoveredAgain();

    /*! remember appends the connected server to the profiles file and the profiles. */
    void rememberWritesProfile();
    /*! A server a profile already has stays connected but is not stored twice. */
    void rememberAlreadyAllowedKeepsSession();
    /*! A failed connection leaves the profiles file alone. */
    void rememberNotWrittenWhenConnectFails();
    /*! A cancelled call stores nothing, although its connection still succeeds. */
    void rememberSkippedWhenCancelled();
    /*! A login uses the named variable; the file gets the name, nothing gets the password. */
    void rememberLoginUsesPasswordEnv();
    /*! An unset password variable fails the connection and stores nothing. */
    void rememberLoginWithoutVariableFails();

private:
    /*!
     * \brief Runs \a tool and waits for its answer.
     * \param tool Tool name.
     * \param arguments Tool arguments.
     * \param timeoutMs Longest wait.
     */
    Outcome run(const QString &tool, const QJsonObject &arguments = {}, int timeoutMs = 60000);
    /*!
     * \brief Returns the result of \a tool, failing the test on an error.
     * \param tool Tool name.
     * \param arguments Tool arguments.
     */
    QJsonObject ok(const QString &tool, const QJsonObject &arguments = {});

    /*!
     * \brief Replaces the tools by ones using a profiles file with the content \a json.
     * \param json Content of the file.
     */
    void useProfilesFile(const QByteArray &json);
    /*!
     * \brief Returns the content of the profiles file of useProfilesFile().
     */
    QByteArray profilesFile() const;
    /*!
     * \brief Makes the port \a port of this PC the only discovered candidate, without a scan.
     * \param port TCP port.
     * \param auth User token types, as the scanner reports them.
     */
    void discoveredPort(quint16 port, const QString &auth);

    /*!
     * \brief Runs discover for the fixture, which becomes candidate 1.
     */
    void discoverFixture();

    /*!
     * \brief Returns the fixture's live source, or nullptr.
     */
    LiveSource *live() const;

    std::unique_ptr<PlcFixture> m_fixture; //!< CODESYS-like server.
    std::unique_ptr<AgentTools> m_tools;   //!< Tools under test.
    QTemporaryDir m_profilesDir;           //!< Holds the file of useProfilesFile().
};

void AgentLiveTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    m_fixture = std::make_unique<PlcFixture>(kPort);
    m_fixture->setLogin("hmi", kSecretValue);
    QVERIFY(m_fixture->start());
}

void AgentLiveTest::cleanupTestCase()
{
    m_fixture.reset();
}

void AgentLiveTest::init()
{
    ProfileSet profiles;
    ServerProfile fixture;
    fixture.name = QStringLiteral("fixture");
    fixture.endpoint = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort);
    fixture.role = QStringLiteral("test-plc");
    fixture.root = kRoot;
    profiles.profiles.append(fixture);
    ServerProfile byUri = fixture;
    byUri.name = QStringLiteral("fixture-nsu");
    byUri.root = QStringLiteral("nsu=urn:fixture:vars;s=V_HMI");
    profiles.profiles.append(byUri);
    ServerProfile locked = fixture;
    locked.name = QStringLiteral("locked");
    locked.auth = QStringLiteral("username");
    locked.user = QStringLiteral("hmi");
    locked.passwordEnv = QString::fromLatin1(kSecretVariable);
    profiles.profiles.append(locked);
    m_tools = std::make_unique<AgentTools>(profiles);
}

void AgentLiveTest::cleanup()
{
    m_tools.reset();
    // Let the closed sessions finish their teardown before the next test.
    QTest::qWait(50);
}

Outcome AgentLiveTest::run(const QString &tool, const QJsonObject &arguments, int timeoutMs)
{
    auto outcome = std::make_shared<Outcome>();
    m_tools->call(tool, arguments,
                  [outcome](const QJsonObject &result, const QString &error, const QString &detail) {
                      outcome->answered = true;
                      outcome->result = result;
                      outcome->error = error;
                      outcome->detail = detail;
                  });
    [[maybe_unused]] const bool answered = QTest::qWaitFor([outcome]() { return outcome->answered; }, timeoutMs);
    return *outcome;
}

QJsonObject AgentLiveTest::ok(const QString &tool, const QJsonObject &arguments)
{
    const Outcome outcome = run(tool, arguments);
    if (!outcome.answered || !outcome.error.isEmpty())
        qWarning().noquote() << tool << "failed:" << outcome.answered << outcome.error << outcome.detail;
    return outcome.result;
}

void AgentLiveTest::connectByProfile()
{
    const QJsonObject connected = ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QCOMPARE(connected.value(QStringLiteral("source")).toString(), QStringLiteral("fixture"));
    QVERIFY(connected.value(QStringLiteral("namespaces")).toArray().contains(QStringLiteral("urn:fixture:vars")));
    QCOMPARE(connected.value(QStringLiteral("root")).toString(), kRoot);

    const QJsonObject servers = ok(QStringLiteral("servers"));
    const QJsonArray sources = servers.value(QStringLiteral("sources")).toArray();
    QCOMPARE(sources.size(), 1);
    QCOMPARE(sources.first().toObject().value(QStringLiteral("state")).toString(), QStringLiteral("connected"));
}

void AgentLiveTest::connectRefusesUnknownProfile()
{
    const Outcome outcome = run(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("nope")}});
    QVERIFY(outcome.answered);
    QVERIFY(!outcome.error.isEmpty());
    QVERIFY2(outcome.detail.contains(QStringLiteral("nope")), qPrintable(outcome.detail));
    QCOMPARE(ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray().size(), 0);
}

void AgentLiveTest::serverInfoHasLimits()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject info = ok(QStringLiteral("server_info"));
    QCOMPARE(info.value(QStringLiteral("operationLimits")).toObject().value(QStringLiteral("MaxNodesPerRead")).toInt(), 77);
    QVERIFY(info.contains(QStringLiteral("quirks")));
    QVERIFY(!info.value(QStringLiteral("server")).toObject().value(QStringLiteral("productName")).toString().isEmpty());
}

void AgentLiveTest::passwordNeverInResults()
{
    // The fixture accepts "hmi" with kSecretValue; a wrong password is refused.
    const QByteArray wrong = "pw-wrong-guess-17";
    {
        QMutexLocker locker(&g_logMutex);
        g_log.clear();
    }
    g_previousHandler = qInstallMessageHandler(captureLog);
    qputenv(kSecretVariable.constData(), wrong);
    const Outcome refused = run(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("locked")}});
    qputenv(kSecretVariable.constData(), kSecretValue);
    const Outcome accepted = run(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("locked")}});
    const Outcome browsed = run(QStringLiteral("browse"), {{QStringLiteral("source"), QStringLiteral("locked")}});
    const QJsonObject servers = ok(QStringLiteral("servers"));
    qInstallMessageHandler(g_previousHandler);
    qunsetenv(kSecretVariable.constData());

    QVERIFY(refused.answered);
    QVERIFY2(!refused.error.isEmpty(), "a wrong password must be refused");
    QVERIFY(accepted.answered);
    QVERIFY2(accepted.error.isEmpty(), qPrintable(accepted.error + QLatin1Char(' ') + accepted.detail));
    QVERIFY2(browsed.error.isEmpty(), qPrintable(browsed.error + QLatin1Char(' ') + browsed.detail));
    QString reported = QString::fromUtf8(QJsonDocument(servers).toJson());
    for (const Outcome *outcome : {&refused, &accepted, &browsed})
        reported += QString::fromUtf8(QJsonDocument(outcome->result).toJson()) + outcome->error + outcome->detail;
    for (const QString secret : {QString::fromLatin1(kSecretValue), QString::fromLatin1(wrong)}) {
        QVERIFY2(!reported.contains(secret), qPrintable(reported));
        QMutexLocker locker(&g_logMutex);
        QVERIFY(!g_log.isEmpty());
        for (const QString &line : std::as_const(g_log))
            QVERIFY2(!line.contains(secret), qPrintable(line));
    }
}

void AgentLiveTest::sessionLossMarksSourceLost()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    m_fixture->stop();
    const auto state = [this]() {
        const QJsonArray sources = ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray();
        return sources.isEmpty() ? QString()
                                 : sources.first().toObject().value(QStringLiteral("state")).toString();
    };
    QTRY_COMPARE_WITH_TIMEOUT(state(), QStringLiteral("sessionLost"), 35000);
    const Outcome lost = run(QStringLiteral("server_info"));
    QCOMPARE(lost.error, QStringLiteral("session lost"));

    m_fixture = std::make_unique<PlcFixture>(kPort);
    QVERIFY(m_fixture->start());
    const QJsonObject again = ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QCOMPARE(again.value(QStringLiteral("source")).toString(), QStringLiteral("fixture"));
    QCOMPARE(state(), QStringLiteral("connected"));
}

LiveSource *AgentLiveTest::live() const
{
    return qobject_cast<LiveSource *>(m_tools->source(QStringLiteral("fixture")));
}

/*!
 * \internal
 * \brief Returns the NodeIds of the matches of a find result.
 * \param found Result of find.
 */
static QStringList matchIds(const QJsonObject &found)
{
    QStringList ids;
    for (const QJsonValue &match : found.value(QStringLiteral("matches")).toArray())
        ids.append(match.toObject().value(QStringLiteral("nodeId")).toString());
    return ids;
}

void AgentLiveTest::findTraversesOnDemand()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    QCOMPARE(matchIds(found), QStringList{kCount});
    const QJsonObject coverage = found.value(QStringLiteral("coverage")).toObject();
    QVERIFY(coverage.value(QStringLiteral("complete")).toBool());
    QVERIFY(coverage.value(QStringLiteral("searchedNodes")).toInt() > 10);
    QCOMPARE(live()->traversalCount(), 1);
}

void AgentLiveTest::findSecondTimeFromCache()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    const int traversals = live()->traversalCount();
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("Note")},
                                                         {QStringLiteral("root"), QStringLiteral("/V_HMI")}});
    QCOMPARE(matchIds(found), QStringList{kNote});
    QCOMPARE(live()->traversalCount(), traversals);
    QCOMPARE(found.value(QStringLiteral("coverage")).toObject().value(QStringLiteral("basis")).toString(),
             QStringLiteral("cache"));
}

void AgentLiveTest::findBudgetReportsIncomplete()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*")},
                                                         {QStringLiteral("budget"), 3}});
    const QJsonObject coverage = found.value(QStringLiteral("coverage")).toObject();
    QVERIFY(!coverage.value(QStringLiteral("complete")).toBool());
    QVERIFY2(coverage.value(QStringLiteral("reason")).toString().contains(QStringLiteral("nodeLimit")),
             qPrintable(coverage.value(QStringLiteral("reason")).toString()));
    QVERIFY(coverage.value(QStringLiteral("hint")).toString().contains(QStringLiteral("index")));
}

void AgentLiveTest::browseOneLevel()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject browsed = ok(QStringLiteral("browse"));
    const QJsonArray children = browsed.value(QStringLiteral("children")).toArray();
    QStringList names;
    int lastIndex = -1;
    for (const QJsonValue &child : children) {
        names.append(child.toObject().value(QStringLiteral("name")).toString());
        const int index = child.toObject().value(QStringLiteral("browseIndex")).toInt(-1);
        QVERIFY(index > lastIndex);
        lastIndex = index;
    }
    for (const char *expected : {"Panel", "Note", "Panels", "Count", "ByGuid", "ByOpaque"})
        QVERIFY2(names.contains(QLatin1String(expected)), qPrintable(names.join(QLatin1Char(','))));
    QCOMPARE(browsed.value(QStringLiteral("node")).toObject().value(QStringLiteral("nodeId")).toString(), kRoot);
}

void AgentLiveTest::browsePathLoadsLevels()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject browsed = ok(QStringLiteral("browse"), {{QStringLiteral("node"), QStringLiteral("/Panel/stInner")}});
    QCOMPARE(browsed.value(QStringLiteral("node")).toObject().value(QStringLiteral("nodeId")).toString(),
             QStringLiteral("ns=3;s=V_HMI.Panel.stInner"));
    QCOMPARE(browsed.value(QStringLiteral("children")).toArray().first().toObject()
                 .value(QStringLiteral("nodeId")).toString(),
             kInnerValue);
    const Outcome missing = run(QStringLiteral("browse"), {{QStringLiteral("node"), QStringLiteral("/Panel/nope")}});
    QVERIFY(!missing.error.isEmpty());
    QVERIFY2(missing.detail.contains(QStringLiteral("nope")), qPrintable(missing.detail));
}

void AgentLiveTest::callsQueueDuringTraversal()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    auto order = std::make_shared<QStringList>();
    for (const QString &pattern : {QStringLiteral("*Count*"), QStringLiteral("Note")}) {
        m_tools->call(QStringLiteral("index"), {}, [order](const QJsonObject &, const QString &error, const QString &) {
            order->append(error.isEmpty() ? QStringLiteral("index") : error);
        });
        m_tools->call(QStringLiteral("find"), {{QStringLiteral("pattern"), pattern}},
                      [order, pattern](const QJsonObject &result, const QString &error, const QString &) {
                          order->append(error.isEmpty()
                                            ? pattern + QLatin1Char('=')
                                                  + QString::number(result.value(QStringLiteral("matches")).toArray().size())
                                            : error);
                      });
    }
    QTRY_COMPARE_WITH_TIMEOUT(order->size(), 4, 60000);
    QCOMPARE(*order, (QStringList{QStringLiteral("index"), QStringLiteral("*Count*=1"), QStringLiteral("index"),
                                  QStringLiteral("Note=1")}));
}

void AgentLiveTest::cancelStopsTraversal()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto answered = std::make_shared<bool>(false);
    m_tools->call(QStringLiteral("index"), {}, cancel, [](double, double, const QString &) {},
                  [answered](const QJsonObject &, const QString &, const QString &) { *answered = true; });
    cancel->store(true);
    QTest::qWait(1500);
    QVERIFY(!*answered);
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    QCOMPARE(matchIds(found), QStringList{kCount});
}

void AgentLiveTest::cancelDuringTraversal()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    m_fixture->setPaused(true);
    auto cancel = std::make_shared<std::atomic_bool>(false);
    auto answered = std::make_shared<bool>(false);
    m_tools->call(QStringLiteral("index"), {}, cancel, [](double, double, const QString &) {},
                  [answered](const QJsonObject &, const QString &, const QString &) { *answered = true; });
    QTest::qWait(500);
    cancel->store(true);
    QTest::qWait(500);
    m_fixture->setPaused(false);
    QTest::qWait(1500);
    QVERIFY(!*answered);
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}});
    QCOMPARE(matchIds(found), QStringList{kCount});
}

void AgentLiveTest::sessionLossEndsPendingCall()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    m_fixture->setPaused(true);
    auto outcome = std::make_shared<Outcome>();
    m_tools->call(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*")}, {QStringLiteral("budget"), 20000}},
                  [outcome](const QJsonObject &result, const QString &error, const QString &detail) {
                      outcome->answered = true;
                      outcome->result = result;
                      outcome->error = error;
                      outcome->detail = detail;
                  });
    QTest::qWait(300);
    QVERIFY(!outcome->answered);
    m_fixture->stop();
    QTRY_VERIFY_WITH_TIMEOUT(outcome->answered, 35000);
    QCOMPARE(outcome->error, QStringLiteral("session lost"));

    m_fixture = std::make_unique<PlcFixture>(kPort);
    QVERIFY(m_fixture->start());
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QCOMPARE(matchIds(ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("*Count*")}})),
             QStringList{kCount});
}

void AgentLiveTest::twoSessionsCloseInTurn()
{
    qputenv(kSecretVariable.constData(), kSecretValue);
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("locked")}});
    qunsetenv(kSecretVariable.constData());
    ok(QStringLiteral("disconnect"), {{QStringLiteral("source"), QStringLiteral("fixture")}});
    QTest::qWait(200);
    ok(QStringLiteral("browse"), {{QStringLiteral("source"), QStringLiteral("locked")}});
    ok(QStringLiteral("disconnect"), {{QStringLiteral("source"), QStringLiteral("locked")}});
    QTest::qWait(200);
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QVERIFY(!ok(QStringLiteral("browse")).value(QStringLiteral("children")).toArray().isEmpty());
}

void AgentLiveTest::cachedCallsAnswerDuringTraversal()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    ok(QStringLiteral("browse"), {});
    ok(QStringLiteral("describe_node"), {{QStringLiteral("node"), kCount}});
    m_fixture->setPaused(true);
    auto index = std::make_shared<Outcome>();
    m_tools->call(QStringLiteral("index"), {}, [index](const QJsonObject &, const QString &error, const QString &) {
        index->answered = true;
        index->error = error;
    });
    QTest::qWait(200);
    QVERIFY(!index->answered);

    auto described = std::make_shared<Outcome>();
    m_tools->call(QStringLiteral("describe_node"), {{QStringLiteral("node"), kCount}},
                  [described](const QJsonObject &result, const QString &error, const QString &) {
                      described->answered = true;
                      described->result = result;
                      described->error = error;
                  });
    auto browsed = std::make_shared<Outcome>();
    m_tools->call(QStringLiteral("browse"), {},
                  [browsed](const QJsonObject &result, const QString &error, const QString &) {
                      browsed->answered = true;
                      browsed->result = result;
                      browsed->error = error;
                  });
    QTRY_VERIFY_WITH_TIMEOUT(described->answered && browsed->answered, 2000);
    QVERIFY(!index->answered);
    QCOMPARE(described->error, QString());
    QCOMPARE(described->result.value(QStringLiteral("nodeId")).toString(), kCount);
    QCOMPARE(browsed->error, QString());
    QVERIFY(browsed->result.value(QStringLiteral("children")).toArray().size() >= 6);

    m_fixture->setPaused(false);
    QTRY_VERIFY_WITH_TIMEOUT(index->answered, 30000);
    QCOMPARE(index->error, QString());
}

/*!
 * \internal
 * \brief Returns the entries of a read result by their reference.
 * \param result Result of read.
 */
static QList<QJsonObject> readEntries(const QJsonObject &result)
{
    QList<QJsonObject> entries;
    for (const QJsonValue &entry : result.value(QStringLiteral("values")).toArray())
        entries.append(entry.toObject());
    return entries;
}

void AgentLiveTest::describeNodeOfPanel()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QJsonObject described = ok(QStringLiteral("describe_node"), {{QStringLiteral("node"), QStringLiteral("/Panel")}});
    QCOMPARE(described.value(QStringLiteral("nodeId")).toString(), kPanel);
    QStringList members;
    for (const QJsonValue &member : described.value(QStringLiteral("members")).toArray())
        members.append(member.toObject().value(QStringLiteral("name")).toString());
    QCOMPARE(members, (QStringList{QStringLiteral("structType"), QStringLiteral("xOn"), QStringLiteral("eMode"),
                                   QStringLiteral("stInner"), QStringLiteral("aiValues"), QStringLiteral("strNote")}));
}

void AgentLiveTest::describeTypeDerivesVerifiedLayout()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("Panel")}});
    const QJsonObject type = ok(QStringLiteral("describe_type"), {{QStringLiteral("type"), QStringLiteral("ST_Panel")}});
    QCOMPARE(type.value(QStringLiteral("name")).toString(), QStringLiteral("ST_Panel"));
    const QJsonObject layout = type.value(QStringLiteral("layout")).toObject();
    QVERIFY2(layout.value(QStringLiteral("verified")).toBool(), QJsonDocument(type).toJson().constData());
    int width = 0;
    for (const QJsonValue &field : type.value(QStringLiteral("fields")).toArray()) {
        if (field.toObject().value(QStringLiteral("name")).toString() == QLatin1String("eMode"))
            width = field.toObject().value(QStringLiteral("width")).toInt();
    }
    QCOMPARE(width, 2);
}

void AgentLiveTest::describeTypeWithoutInstanceExplains()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const Outcome outcome = run(QStringLiteral("describe_type"), {{QStringLiteral("type"), QStringLiteral("ST_Panel")}});
    QVERIFY(!outcome.error.isEmpty());
    QVERIFY2(outcome.detail.contains(QStringLiteral("no instance of ST_Panel seen yet; find one first")),
             qPrintable(outcome.detail));
}

void AgentLiveTest::readDecodesStructure()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QList<QJsonObject> entries =
        readEntries(ok(QStringLiteral("read"), {{QStringLiteral("nodes"), QJsonArray{QStringLiteral("/Panel")}}}));
    QCOMPARE(entries.size(), 1);
    const QJsonObject decoded = entries.first().value(QStringLiteral("decoded")).toObject();
    QVERIFY2(!decoded.isEmpty(), QJsonDocument(entries.first()).toJson().constData());
    QCOMPARE(decoded.value(QStringLiteral("xOn")).toBool(), true);
    QCOMPARE(decoded.value(QStringLiteral("eMode")).toInt(), 2);
    QCOMPARE(decoded.value(QStringLiteral("stInner")).toObject().value(QStringLiteral("iValue")).toInt(), 7);
    QCOMPARE(entries.first().value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
}

void AgentLiveTest::readScalarsAndStatus()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QList<QJsonObject> entries = readEntries(
        ok(QStringLiteral("read"), {{QStringLiteral("nodes"), QJsonArray{kCount, QStringLiteral("/Note")}}}));
    QCOMPARE(entries.size(), 2);
    QCOMPARE(entries.at(0).value(QStringLiteral("value")).toObject().value(QStringLiteral("data")).toInt(), 5);
    QCOMPARE(entries.at(0).value(QStringLiteral("value")).toObject().value(QStringLiteral("variantType")).toString(),
             QStringLiteral("UInt16"));
    QCOMPARE(entries.at(1).value(QStringLiteral("nodeId")).toString(), kNote);
    for (const QJsonObject &entry : entries) {
        QCOMPARE(entry.value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
        QVERIFY2(!entry.value(QStringLiteral("serverTimestamp")).toString().isEmpty(),
                 QJsonDocument(entry).toJson().constData());
        QVERIFY(entry.contains(QStringLiteral("sourceTimestamp")));
    }
}

void AgentLiveTest::readBatchesAboveServerLimit()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    // read takes at most 100 nodes per call; 100 is above the fixture's MaxNodesPerRead of 77.
    QJsonArray refs;
    const QStringList pool{kCount, kXOn, kEMode, kInnerValue, kNote};
    for (int i = 0; i < 100; ++i)
        refs.append(pool.at(i % pool.size()));
    const QList<QJsonObject> entries =
        readEntries(ok(QStringLiteral("read"), {{QStringLiteral("nodes"), refs}, {QStringLiteral("decode"), false}}));
    QCOMPARE(entries.size(), 100);
    for (int i = 0; i < entries.size(); ++i) {
        QCOMPARE(entries.at(i).value(QStringLiteral("nodeId")).toString(), pool.at(i % pool.size()));
        QCOMPARE(entries.at(i).value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
    }
}

void AgentLiveTest::readUnknownNodeIsPerNodeError()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QList<QJsonObject> entries = readEntries(ok(
        QStringLiteral("read"),
        {{QStringLiteral("nodes"), QJsonArray{kCount, QStringLiteral("ns=3;s=V_HMI.DoesNotExist"), kNote}}}));
    QCOMPARE(entries.size(), 3);
    QCOMPARE(entries.at(0).value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
    QCOMPARE(entries.at(1).value(QStringLiteral("status")).toString(), QStringLiteral("BadNodeIdUnknown"));
    QCOMPARE(entries.at(2).value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
}

void AgentLiveTest::unknownNodeIdIsNotFound()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QString missing = QStringLiteral("ns=3;s=V_HMI.DoesNotExist");
    for (const auto &[tool, arguments] :
         {std::pair{QStringLiteral("describe_node"), QJsonObject{{QStringLiteral("node"), missing}}},
          std::pair{QStringLiteral("browse"), QJsonObject{{QStringLiteral("node"), missing}}},
          std::pair{QStringLiteral("find"),
                    QJsonObject{{QStringLiteral("root"), missing}, {QStringLiteral("pattern"), QStringLiteral("*")}}}}) {
        const Outcome outcome = run(tool, arguments);
        QVERIFY2(outcome.error == QStringLiteral("node not found"),
                 qPrintable(tool + QStringLiteral(": ") + outcome.error + QStringLiteral(" / ")
                            + QString::fromUtf8(QJsonDocument(outcome.result).toJson())));
        QVERIFY2(outcome.detail.contains(missing), qPrintable(outcome.detail));
    }
}

void AgentLiveTest::largeTraversalKeepsEventLoopResponsive()
{
    constexpr UA_UInt16 bulkPort = 48466;
    PlcFixture bulkServer(bulkPort, 100);
    bulkServer.setBulkNodes(20000);
    QVERIFY(bulkServer.start());
    ProfileSet profiles;
    ServerProfile bulk;
    bulk.name = QStringLiteral("bulk");
    bulk.endpoint = QStringLiteral("opc.tcp://127.0.0.1:%1").arg(bulkPort);
    bulk.role = QStringLiteral("test-plc");
    bulk.root = QStringLiteral("ns=3;s=V_HMI.Bulk");
    profiles.profiles.append(bulk);
    AgentTools tools(profiles);

    const auto call = [&tools](const QString &tool, const QJsonObject &arguments, int timeoutMs,
                               qint64 *maxGapMs) {
        auto outcome = std::make_shared<Outcome>();
        tools.call(tool, arguments, [outcome](const QJsonObject &result, const QString &error, const QString &detail) {
            outcome->answered = true;
            outcome->result = result;
            outcome->error = error;
            outcome->detail = detail;
        });
        // A 10 ms ticker: the longest gap between two ticks is how long the loop was blocked.
        QElapsedTimer sinceTick;
        sinceTick.start();
        qint64 maxGap = 0;
        QTimer ticker;
        QObject::connect(&ticker, &QTimer::timeout, [&sinceTick, &maxGap]() {
            maxGap = (std::max)(maxGap, sinceTick.restart());
        });
        ticker.start(10);
        [[maybe_unused]] const bool answered = QTest::qWaitFor([outcome]() { return outcome->answered; }, timeoutMs);
        ticker.stop();
        if (maxGapMs)
            *maxGapMs = (std::max)(maxGap, sinceTick.elapsed());
        return *outcome;
    };
    const Outcome connected = call(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("bulk")}}, 30000, nullptr);
    QVERIFY2(connected.error.isEmpty(), qPrintable(connected.error + QLatin1Char(' ') + connected.detail));
    qint64 maxGapMs = 0;
    const Outcome indexed = call(QStringLiteral("index"), {{QStringLiteral("maxNodes"), 30000}}, 300000, &maxGapMs);
    QVERIFY2(indexed.error.isEmpty(), qPrintable(indexed.error + QLatin1Char(' ') + indexed.detail));
    QVERIFY2(indexed.result.value(QStringLiteral("nodes")).toInt() > 20000,
             QJsonDocument(indexed.result).toJson().left(2000).constData());
    qInfo() << "longest event-loop gap during the index:" << maxGapMs << "ms";
    QVERIFY2(maxGapMs < 1000, qPrintable(QStringLiteral("the event loop was blocked for %1 ms").arg(maxGapMs)));
}

void AgentLiveTest::profileRootInNsuForm()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture-nsu")}});
    const QJsonObject browsed = ok(QStringLiteral("browse"));
    QVERIFY2(browsed.value(QStringLiteral("children")).toArray().size() >= 6,
             QJsonDocument(browsed).toJson().left(2000).constData());
    const QJsonObject found = ok(QStringLiteral("find"), {{QStringLiteral("pattern"), QStringLiteral("Count")}});
    QVERIFY2(QJsonDocument(found).toJson().contains("V_HMI.Count"), QJsonDocument(found).toJson().left(2000).constData());
}

void AgentLiveTest::describeNodeValueHasCaptureTime()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QDateTime before = QDateTime::currentDateTimeUtc().addSecs(-1);
    const QJsonObject described = ok(QStringLiteral("describe_node"), {{QStringLiteral("node"), QStringLiteral("/Count")}});
    QVERIFY2(described.contains(QStringLiteral("value")), QJsonDocument(described).toJson().constData());
    const QDateTime captured =
        QDateTime::fromString(described.value(QStringLiteral("valueCapturedAt")).toString(), Qt::ISODateWithMs);
    QVERIFY2(captured.isValid(), QJsonDocument(described).toJson().constData());
    QVERIFY(captured >= before);
    QVERIFY(captured <= QDateTime::currentDateTimeUtc().addSecs(1));
}

void AgentLiveTest::readDecodesArrayOfStructures()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QList<QJsonObject> entries =
        readEntries(ok(QStringLiteral("read"), {{QStringLiteral("nodes"), QJsonArray{QStringLiteral("/Panels")}}}));
    QCOMPARE(entries.size(), 1);
    const QJsonArray decoded = entries.first().value(QStringLiteral("decoded")).toArray();
    QVERIFY2(decoded.size() == 2, QJsonDocument(entries.first()).toJson().constData());
    QCOMPARE(decoded.at(0).toObject().value(QStringLiteral("iValue")).toInt(), 1);
    QCOMPARE(decoded.at(1).toObject().value(QStringLiteral("iValue")).toInt(), 2);
}

void AgentLiveTest::exportWritesSnapshot()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QString name = QStringLiteral("live-%1.uasnapshot.json").arg(QDateTime::currentMSecsSinceEpoch());
    const QString expected = QDir::cleanPath(AppPaths::instance().dataDir() + QStringLiteral("/exports/") + name);
    const QJsonObject exported = ok(QStringLiteral("export"), {{QStringLiteral("path"), name}});
    QCOMPARE(QDir::cleanPath(exported.value(QStringLiteral("path")).toString()), expected);
    QVERIFY(exported.value(QStringLiteral("bytes")).toDouble() > 0);
    QVERIFY(exported.value(QStringLiteral("nodeCount")).toInt() > 10);
    QVERIFY2(exported.value(QStringLiteral("complete")).toBool(), QJsonDocument(exported).toJson().constData());
    Twin::TwinModel model;
    QString error;
    QVERIFY2(Twin::loadModel(expected, &model, &error), qPrintable(error));
    QVERIFY(model.indexOf(kPanel) >= 0);
    QVERIFY(model.nodes.at(model.indexOf(kCount)).hasValue);
    QFile::remove(expected);
}

void AgentLiveTest::dictionaryOnlyReadForExport()
{
    PlcFixture fixture(48467);
    fixture.setTypeDictionary(true);
    QVERIFY(fixture.start());
    ProfileSet profiles;
    ServerProfile profile;
    profile.name = QStringLiteral("dictionary");
    profile.endpoint = QStringLiteral("opc.tcp://127.0.0.1:48467");
    profile.role = QStringLiteral("test-plc");
    profile.root = kRoot;
    profiles.profiles.append(profile);
    m_tools = std::make_unique<AgentTools>(profiles);
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), profile.name}});
    QCOMPARE(ok(QStringLiteral("describe_node"), {{QStringLiteral("node"), kPanel}})
                 .value(QStringLiteral("nodeId")).toString(),
             kPanel);
    QCOMPARE(fixture.dictionaryReads(), 0);

    const QString name = QStringLiteral("dictionary.uasnapshot.json");
    const QString path = AppPaths::instance().dataDir() + QStringLiteral("/exports/") + name;
    QFile::remove(path);
    ok(QStringLiteral("export"), {{QStringLiteral("path"), name}, {QStringLiteral("root"), kPanel}});
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(QJsonDocument::fromJson(file.readAll()).object()
                 .value(QStringLiteral("typeDictionaries")).toArray().size(),
             3);
    file.close();
    QFile::remove(path);
    QCOMPARE(fixture.dictionaryReads(), 1);
    ok(QStringLiteral("disconnect"), {{QStringLiteral("source"), profile.name}});
}

void AgentLiveTest::exportRefusesExisting()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    const QString name = QStringLiteral("existing-%1.uasnapshot.json").arg(QDateTime::currentMSecsSinceEpoch());
    const QString path = AppPaths::instance().dataDir() + QStringLiteral("/exports/") + name;
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("keep");
    file.close();
    const Outcome outcome = run(QStringLiteral("export"), {{QStringLiteral("path"), name}});
    QCOMPARE(outcome.error, QStringLiteral("path refused"));
    QVERIFY2(outcome.detail.contains(QStringLiteral("overwrite")), qPrintable(outcome.detail));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("keep"));
    file.close();
    QFile::remove(path);
}

void AgentLiveTest::exportOutsideWriteDirsRefused()
{
    ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}});
    QTemporaryDir outside;
    QVERIFY(outside.isValid());
    const QString path = outside.filePath(QStringLiteral("x.uasnapshot.json"));
    const Outcome outcome = run(QStringLiteral("export"), {{QStringLiteral("path"), path}});
    QCOMPARE(outcome.error, QStringLiteral("path refused"));
    QVERIFY(!QFileInfo::exists(path));
}

void AgentLiveTest::discoverFindsFixture()
{
    const QJsonObject found = ok(QStringLiteral("discover"),
                                 {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                                  {QStringLiteral("ports"), QString::number(kPort)}});
    QCOMPARE(found.value(QStringLiteral("complete")), QJsonValue(true));
    QCOMPARE(found.value(QStringLiteral("range")).toString(), QStringLiteral("127.0.0.1"));
    QCOMPARE(found.value(QStringLiteral("ports")).toString(), QString::number(kPort));
    QCOMPARE(found.value(QStringLiteral("probed")).toInt(), 1);
    QCOMPARE(found.value(QStringLiteral("openPorts")).toInt(), 1);
    const QJsonArray servers = found.value(QStringLiteral("servers")).toArray();
    QCOMPARE(servers.size(), 1);
    const QJsonObject server = servers.first().toObject();
    QCOMPARE(server.value(QStringLiteral("candidate")).toInt(), 1);
    QCOMPARE(server.value(QStringLiteral("endpoint")).toString(),
             QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort));
    QVERIFY(server.value(QStringLiteral("auth")).toArray().contains(QStringLiteral("Anonymous")));
    QCOMPARE(server.value(QStringLiteral("profile")).toString(), QStringLiteral("fixture"));
    QCOMPARE(ok(QStringLiteral("servers")).value(QStringLiteral("discovered")).toArray(), servers);
}

void AgentLiveTest::discoverBusyWhileRunning()
{
    auto first = std::make_shared<Outcome>();
    m_tools->call(QStringLiteral("discover"),
                  {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                   {QStringLiteral("ports"), QString::number(kPort)}},
                  [first](const QJsonObject &result, const QString &error, const QString &detail) {
                      *first = {true, result, error, detail};
                  });
    QVERIFY(!first->answered);
    const Outcome second = run(QStringLiteral("discover"), {{QStringLiteral("range"), QStringLiteral("127.0.0.1")}});
    QCOMPARE(second.error, QStringLiteral("busy"));
    QTRY_VERIFY_WITH_TIMEOUT(first->answered, 20000);
    QVERIFY2(first->error.isEmpty(), qPrintable(first->error));
    QCOMPARE(first->result.value(QStringLiteral("servers")).toArray().size(), 1);
    // The tool is free again after the answer.
    QVERIFY(run(QStringLiteral("discover"), {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                                             {QStringLiteral("ports"), QString::number(kPort)}})
                .error.isEmpty());
}

void AgentLiveTest::discoverCancelKeepsCandidates()
{
    const QJsonArray before = ok(QStringLiteral("discover"),
                                 {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                                  {QStringLiteral("ports"), QString::number(kPort)}})
                                  .value(QStringLiteral("servers")).toArray();
    QCOMPARE(before.size(), 1);

    // 510 closed loopback ports, each probed until it is refused or times out.
    auto outcome = std::make_shared<Outcome>();
    auto cancel = std::make_shared<std::atomic_bool>(false);
    m_tools->call(QStringLiteral("discover"), {{QStringLiteral("range"), QStringLiteral("127.0.2.0/23")},
                   {QStringLiteral("ports"), QStringLiteral("48499")}}, cancel,
                  [](double, double, const QString &) {},
                  [outcome](const QJsonObject &result, const QString &error, const QString &detail) {
                      *outcome = {true, result, error, detail};
                  });
    cancel->store(true);
    QTRY_VERIFY_WITH_TIMEOUT(outcome->answered, 3000);
    QVERIFY2(outcome->error.isEmpty(), qPrintable(outcome->error));
    QCOMPARE(outcome->result.value(QStringLiteral("complete")), QJsonValue(false));
    // The client of a cancelled call sees no answer, so its numbers must not change.
    QCOMPARE(ok(QStringLiteral("servers")).value(QStringLiteral("discovered")).toArray(), before);
}

void AgentLiveTest::discoverFixture()
{
    QCOMPARE(ok(QStringLiteral("discover"), {{QStringLiteral("range"), QStringLiteral("127.0.0.1")},
                                             {QStringLiteral("ports"), QString::number(kPort)}})
                 .value(QStringLiteral("servers")).toArray().size(), 1);
}

void AgentLiveTest::connectByCandidateUsesProfile()
{
    discoverFixture();
    const QJsonObject connected = ok(QStringLiteral("connect"), {{QStringLiteral("candidate"), 1}});
    QCOMPARE(connected.value(QStringLiteral("source")).toString(), QStringLiteral("fixture"));
    QCOMPARE(connected.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("profile"));
    QCOMPARE(connected.value(QStringLiteral("root")).toString(), kRoot);
}

void AgentLiveTest::connectByCandidate()
{
    useProfilesFile(R"({"servers":[]})");
    discoverFixture();
    const QJsonObject connected = ok(QStringLiteral("connect"), {{QStringLiteral("candidate"), 1}});
    const QString source = QStringLiteral("127.0.0.1-%1").arg(kPort);
    QCOMPARE(connected.value(QStringLiteral("source")).toString(), source);
    QCOMPARE(connected.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("discovery"));
    QCOMPARE(connected.value(QStringLiteral("role")).toString(), QStringLiteral("plc"));
    // Without a profile the root is the Objects folder.
    QCOMPARE(connected.value(QStringLiteral("root")).toString(), QStringLiteral("ns=0;i=85"));
    const QJsonArray values = ok(QStringLiteral("read"), {{QStringLiteral("source"), source},
                                                          {QStringLiteral("nodes"), QJsonArray{QStringLiteral("ns=0;i=2258")}}})
                                  .value(QStringLiteral("values")).toArray();
    QCOMPARE(values.size(), 1);
    QCOMPARE(values.first().toObject().value(QStringLiteral("status")).toString(), QStringLiteral("Good"));
    const QJsonObject status = ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray().first().toObject();
    QCOMPARE(status.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("discovery"));
}

void AgentLiveTest::connectByDiscoveredEndpoint()
{
    discoverFixture();
    const QJsonObject connected =
        ok(QStringLiteral("connect"), {{QStringLiteral("endpoint"), QStringLiteral("opc.tcp://127.0.0.1:%1/").arg(kPort)},
                                       {QStringLiteral("name"), QStringLiteral("fx")}});
    QCOMPARE(connected.value(QStringLiteral("source")).toString(), QStringLiteral("fx"));
    QCOMPARE(connected.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("discovery"));
}

void AgentLiveTest::connectByProfileReportsAllowedByProfile()
{
    QCOMPARE(ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("fixture")}})
                 .value(QStringLiteral("allowedBy")).toString(),
             QStringLiteral("profile"));
}

void AgentLiveTest::connectDiscoveredAgain()
{
    discoverFixture();
    const QJsonObject arguments{{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("fx")}};
    QCOMPARE(ok(QStringLiteral("connect"), arguments).value(QStringLiteral("source")).toString(), QStringLiteral("fx"));
    QCOMPARE(ok(QStringLiteral("connect"), arguments).value(QStringLiteral("source")).toString(), QStringLiteral("fx"));
    QCOMPARE(ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray().size(), 1);

    // The same name for a session with other security is not the same source.
    QJsonObject secured = arguments;
    secured.insert(QStringLiteral("securityMode"), QStringLiteral("SignAndEncrypt"));
    QCOMPARE(run(QStringLiteral("connect"), secured).error, QStringLiteral("name in use"));
}

void AgentLiveTest::useProfilesFile(const QByteArray &json)
{
    const QString path = m_profilesDir.filePath(QStringLiteral("servers.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(json);
    file.close();
    ProfileSet profiles;
    QString error;
    QVERIFY2(loadProfiles(path, &profiles, &error), qPrintable(error));
    m_tools = std::make_unique<AgentTools>(profiles);
}

QByteArray AgentLiveTest::profilesFile() const
{
    QFile file(m_profilesDir.filePath(QStringLiteral("servers.json")));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void AgentLiveTest::discoveredPort(quint16 port, const QString &auth)
{
    NetworkScanResult row;
    row.address = QStringLiteral("127.0.0.1");
    row.port = port;
    row.status = NetworkScanStatus::OpcUa;
    row.securitySummary = QStringLiteral("None");
    row.authSummary = auth;
    m_tools->discovery().replace({row});
}

void AgentLiveTest::rememberWritesProfile()
{
    useProfilesFile(R"({"note":"keep","servers":[]})");
    discoverFixture();
    const QJsonObject connected = ok(QStringLiteral("connect"), {{QStringLiteral("candidate"), 1},
                                                                 {QStringLiteral("name"), QStringLiteral("line-3")},
                                                                 {QStringLiteral("remember"), true}});
    const QJsonObject remembered = connected.value(QStringLiteral("remembered")).toObject();
    QCOMPARE(remembered.value(QStringLiteral("name")).toString(), QStringLiteral("line-3"));
    QVERIFY(remembered.value(QStringLiteral("file")).toString().endsWith(QStringLiteral("servers.json")));
    QCOMPARE(connected.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("profile"));

    ProfileSet stored;
    QString error;
    QVERIFY(loadProfiles(m_profilesDir.filePath(QStringLiteral("servers.json")), &stored, &error));
    QCOMPARE(stored.profiles.size(), 1);
    QCOMPARE(stored.profiles.first().name, QStringLiteral("line-3"));
    QCOMPARE(stored.profiles.first().endpoint, QStringLiteral("opc.tcp://127.0.0.1:%1").arg(kPort));
    QCOMPARE(stored.profiles.first().auth, QStringLiteral("anonymous"));
    QCOMPARE(stored.profiles.first().role, QStringLiteral("plc"));
    QVERIFY(profilesFile().contains("keep"));

    // The running tools know the profile too, with the open session as its source.
    const QJsonObject servers = ok(QStringLiteral("servers"));
    QCOMPARE(servers.value(QStringLiteral("profiles")).toArray().size(), 1);
    QCOMPARE(servers.value(QStringLiteral("sources")).toArray().first().toObject()
                 .value(QStringLiteral("allowedBy")).toString(),
             QStringLiteral("profile"));
    QCOMPARE(ok(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("line-3")}})
                 .value(QStringLiteral("source")).toString(),
             QStringLiteral("line-3"));
    QCOMPARE(ok(QStringLiteral("servers")).value(QStringLiteral("sources")).toArray().size(), 1);
}

void AgentLiveTest::rememberAlreadyAllowedKeepsSession()
{
    useProfilesFile(QByteArray(R"({"servers":[{"name":"fx","endpoint":"opc.tcp://127.0.0.1:PORT"}]})")
                        .replace("PORT", QByteArray::number(kPort)));
    const QByteArray before = profilesFile();
    discoverFixture();
    const QJsonObject connected = ok(QStringLiteral("connect"), {{QStringLiteral("candidate"), 1},
                                                                 {QStringLiteral("name"), QStringLiteral("other")},
                                                                 {QStringLiteral("remember"), true}});
    QCOMPARE(connected.value(QStringLiteral("source")).toString(), QStringLiteral("other"));
    const QJsonObject refused = connected.value(QStringLiteral("rememberError")).toObject();
    QCOMPARE(refused.value(QStringLiteral("error")).toString(), QStringLiteral("already allowed"));
    QVERIFY(refused.value(QStringLiteral("detail")).toString().contains(QStringLiteral("fx")));
    QVERIFY(!connected.contains(QStringLiteral("remembered")));
    QCOMPARE(connected.value(QStringLiteral("allowedBy")).toString(), QStringLiteral("discovery"));
    QCOMPARE(profilesFile(), before);
}

void AgentLiveTest::rememberNotWrittenWhenConnectFails()
{
    useProfilesFile(R"({"servers":[]})");
    const QByteArray before = profilesFile();
    discoveredPort(48499, QStringLiteral("Anonymous"));
    const Outcome outcome = run(QStringLiteral("connect"), {{QStringLiteral("candidate"), 1},
                                                            {QStringLiteral("name"), QStringLiteral("gone")},
                                                            {QStringLiteral("remember"), true}});
    QVERIFY(outcome.answered);
    QVERIFY(!outcome.error.isEmpty());
    QCOMPARE(profilesFile(), before);
    QVERIFY(ok(QStringLiteral("servers")).value(QStringLiteral("profiles")).toArray().isEmpty());
}

void AgentLiveTest::rememberSkippedWhenCancelled()
{
    useProfilesFile(R"({"servers":[]})");
    const QByteArray before = profilesFile();
    discoveredPort(kPort, QStringLiteral("Anonymous"));
    auto outcome = std::make_shared<Outcome>();
    auto cancel = std::make_shared<std::atomic_bool>(false);
    m_tools->call(QStringLiteral("connect"),
                  {{QStringLiteral("candidate"), 1}, {QStringLiteral("name"), QStringLiteral("late")},
                   {QStringLiteral("remember"), true}},
                  cancel, [](double, double, const QString &) {},
                  [outcome](const QJsonObject &result, const QString &error, const QString &detail) {
                      *outcome = {true, result, error, detail};
                  });
    cancel->store(true);
    QTRY_VERIFY_WITH_TIMEOUT(outcome->answered, 15000);
    QVERIFY(!outcome->result.contains(QStringLiteral("remembered")));
    QCOMPARE(profilesFile(), before);
    QVERIFY(ok(QStringLiteral("servers")).value(QStringLiteral("profiles")).toArray().isEmpty());
}

void AgentLiveTest::rememberLoginUsesPasswordEnv()
{
    const char *const variable = "OPCUA_LIVE_TEST_PW";
    PlcFixture locked(48465);
    locked.setLogin("hmi", kSecretValue);
    QVERIFY(locked.start());
    useProfilesFile(R"({"servers":[]})");
    discoveredPort(48465, QStringLiteral("Username"));
    qputenv(variable, kSecretValue);
    const QJsonObject connected = ok(QStringLiteral("connect"),
                                     {{QStringLiteral("candidate"), 1},
                                      {QStringLiteral("name"), QStringLiteral("hmi-plc")},
                                      {QStringLiteral("remember"), true},
                                      {QStringLiteral("user"), QStringLiteral("hmi")},
                                      {QStringLiteral("passwordEnv"), QString::fromLatin1(variable)}});
    qunsetenv(variable);
    QCOMPARE(connected.value(QStringLiteral("remembered")).toObject().value(QStringLiteral("name")).toString(),
             QStringLiteral("hmi-plc"));
    QCOMPARE(connected.value(QStringLiteral("authentication")).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("username"));
    const QByteArray stored = profilesFile();
    QVERIFY(stored.contains(variable));
    QVERIFY(!stored.contains(kSecretValue));
    QVERIFY(!QJsonDocument(connected).toJson().contains(kSecretValue));
    ok(QStringLiteral("disconnect"), {{QStringLiteral("source"), QStringLiteral("hmi-plc")}});
}

void AgentLiveTest::rememberLoginWithoutVariableFails()
{
    useProfilesFile(R"({"servers":[]})");
    const QByteArray before = profilesFile();
    qunsetenv("OPCUA_LIVE_TEST_UNSET");
    discoveredPort(kPort, QStringLiteral("Username"));
    const Outcome outcome = run(QStringLiteral("connect"),
                                {{QStringLiteral("candidate"), 1},
                                 {QStringLiteral("name"), QStringLiteral("hmi-plc")},
                                 {QStringLiteral("remember"), true},
                                 {QStringLiteral("user"), QStringLiteral("hmi")},
                                 {QStringLiteral("passwordEnv"), QStringLiteral("OPCUA_LIVE_TEST_UNSET")}});
    QVERIFY(!outcome.error.isEmpty());
    QVERIFY2(outcome.detail.contains(QStringLiteral("OPCUA_LIVE_TEST_UNSET")), qPrintable(outcome.detail));
    QCOMPARE(profilesFile(), before);
}

QTEST_GUILESS_MAIN(AgentLiveTest)

#include "tst_agentlive.moc"
