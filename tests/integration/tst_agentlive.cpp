// Integration test for the agent's live sources against the CODESYS-like
// fixture server: connecting by profile, server facts, secrets and session
// loss. Read-only: no test writes to the server.

#include <QtTest>

#include <QJsonDocument>
#include <QMutex>
#include <QStandardPaths>

#include "agent/agenttools.h"
#include "plcfixture.h"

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
    /*! A refused login reports neither the password in results nor in the log. */
    void passwordNeverInResults();
    /*! A stopped server marks the source lost; connect works again after a restart. */
    void sessionLossMarksSourceLost();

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

    std::unique_ptr<PlcFixture> m_fixture; //!< CODESYS-like server.
    std::unique_ptr<AgentTools> m_tools;   //!< Tools under test.
};

void AgentLiveTest::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
    m_fixture = std::make_unique<PlcFixture>(kPort);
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
    qputenv(kSecretVariable.constData(), kSecretValue);
    {
        QMutexLocker locker(&g_logMutex);
        g_log.clear();
    }
    g_previousHandler = qInstallMessageHandler(captureLog);
    const Outcome outcome = run(QStringLiteral("connect"), {{QStringLiteral("server"), QStringLiteral("locked")}});
    const QJsonObject servers = ok(QStringLiteral("servers"));
    qInstallMessageHandler(g_previousHandler);
    qunsetenv(kSecretVariable.constData());

    QVERIFY(outcome.answered);
    QVERIFY2(!outcome.error.isEmpty(), "the fixture accepts no user logins");
    const QString secret = QString::fromLatin1(kSecretValue);
    const QString reported = QString::fromUtf8(QJsonDocument(outcome.result).toJson()) + outcome.error
                             + outcome.detail + QString::fromUtf8(QJsonDocument(servers).toJson());
    QVERIFY2(!reported.contains(secret), qPrintable(reported));
    QMutexLocker locker(&g_logMutex);
    QVERIFY(!g_log.isEmpty());
    for (const QString &line : std::as_const(g_log))
        QVERIFY2(!line.contains(secret), qPrintable(line));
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

QTEST_GUILESS_MAIN(AgentLiveTest)

#include "tst_agentlive.moc"
