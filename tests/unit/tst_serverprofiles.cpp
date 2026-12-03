// Unit test for the server profiles file of the agent tools (servers.json).

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include "agent/serverprofiles.h"
#include "snapshotrunner.h"

using namespace Agent;

namespace {

/*!
 * \internal
 * \brief Returns a profiles document with the single server \a server.
 * \param server The server object.
 */
QJsonObject withServer(const QJsonObject &server)
{
    return {{QStringLiteral("servers"), QJsonArray{server}}};
}

/*!
 * \internal
 * \brief Returns a minimal valid server object named \a name.
 * \param name Profile name.
 */
QJsonObject server(const QString &name)
{
    return {{QStringLiteral("name"), name},
            {QStringLiteral("endpoint"), QStringLiteral("opc.tcp://10.10.1.2:4840")}};
}

} // namespace

/*! Verifies parsing, validation and secret handling of server profiles. */
class ServerProfilesTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Every field of a valid file is read. */
    void parsesValidFile();
    /*! Two profiles with the same name are rejected. */
    void rejectsDuplicateNames();
    /*! A profile without endpoint is rejected. */
    void rejectsMissingEndpoint();
    /*! An authentication kind other than anonymous or username is rejected. */
    void rejectsUnknownAuth();
    /*! Username authentication needs a user and a password variable name. */
    void usernameNeedsUserAndPasswordEnv();
    /*! A role other than plc, test-plc or twin is rejected. */
    void rejectsUnknownRole();
    /*! A missing file is an empty profile set, not an error. */
    void missingFileIsEmpty();
    /*! The password comes from the named environment variable. */
    void toConnectionReadsPasswordFromEnvironment();
    /*! An unset password variable is an error naming the variable only. */
    void toConnectionFailsWithoutVariable();
    /*! The JSON of a profile carries no secret. */
    void profileJsonHasNoSecrets();
    /*! A password held in memory (one-shot CLI) is used instead of the environment and never printed. */
    void toConnectionUsesInMemoryPassword();
};

void ServerProfilesTest::parsesValidFile()
{
    QJsonObject entry = server(QStringLiteral("test-plc"));
    entry.insert(QStringLiteral("securityMode"), QStringLiteral("SignAndEncrypt"));
    entry.insert(QStringLiteral("securityPolicy"), QStringLiteral("Basic256Sha256"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("username"));
    entry.insert(QStringLiteral("user"), QStringLiteral("hmi"));
    entry.insert(QStringLiteral("passwordEnv"), QStringLiteral("PLC_PW"));
    entry.insert(QStringLiteral("role"), QStringLiteral("test-plc"));
    entry.insert(QStringLiteral("root"), QStringLiteral("ns=4;s=|var|PLC.Application.V_HMI"));
    entry.insert(QStringLiteral("limits"), QJsonObject{{QStringLiteral("findBudget"), 50000}});
    QJsonObject document = withServer(entry);
    document.insert(QStringLiteral("writeDirs"), QJsonArray{QStringLiteral("E:/work")});

    ProfileSet set;
    QString error;
    QVERIFY2(parseProfiles(document, &set, &error), qPrintable(error));
    QCOMPARE(set.profiles.size(), 1);
    const ServerProfile &profile = set.profiles.first();
    QCOMPARE(profile.name, QStringLiteral("test-plc"));
    QCOMPARE(profile.endpoint, QStringLiteral("opc.tcp://10.10.1.2:4840"));
    QCOMPARE(profile.securityMode, QStringLiteral("SignAndEncrypt"));
    QCOMPARE(profile.securityPolicy, QStringLiteral("Basic256Sha256"));
    QCOMPARE(profile.auth, QStringLiteral("username"));
    QCOMPARE(profile.user, QStringLiteral("hmi"));
    QCOMPARE(profile.passwordEnv, QStringLiteral("PLC_PW"));
    QCOMPARE(profile.role, QStringLiteral("test-plc"));
    QCOMPARE(profile.root, QStringLiteral("ns=4;s=|var|PLC.Application.V_HMI"));
    QCOMPARE(profile.limits.value(QStringLiteral("findBudget")).toInt(), 50000);
    QCOMPARE(set.writeDirs, QStringList{QStringLiteral("E:/work")});
    QVERIFY(set.find(QStringLiteral("test-plc")) == &profile);
    QVERIFY(!set.find(QStringLiteral("other")));

    ProfileSet defaults;
    QVERIFY(parseProfiles(withServer(server(QStringLiteral("p"))), &defaults, &error));
    QCOMPARE(defaults.profiles.first().securityMode, QStringLiteral("None"));
    QCOMPARE(defaults.profiles.first().auth, QStringLiteral("anonymous"));
    QCOMPARE(defaults.profiles.first().role, QStringLiteral("plc"));
}

void ServerProfilesTest::rejectsDuplicateNames()
{
    const QJsonObject document{
        {QStringLiteral("servers"),
         QJsonArray{server(QStringLiteral("a")), server(QStringLiteral("a"))}}};
    ProfileSet set;
    QString error;
    QVERIFY(!parseProfiles(document, &set, &error));
    QVERIFY2(error.contains(QStringLiteral("a")), qPrintable(error));
}

void ServerProfilesTest::rejectsMissingEndpoint()
{
    ProfileSet set;
    QString error;
    QVERIFY(!parseProfiles(withServer({{QStringLiteral("name"), QStringLiteral("a")}}), &set, &error));
    QVERIFY2(error.contains(QStringLiteral("endpoint")), qPrintable(error));
}

void ServerProfilesTest::rejectsUnknownAuth()
{
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("cert"));
    ProfileSet set;
    QString error;
    QVERIFY(!parseProfiles(withServer(entry), &set, &error));
    QVERIFY2(error.contains(QStringLiteral("auth")), qPrintable(error));
}

void ServerProfilesTest::usernameNeedsUserAndPasswordEnv()
{
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("username"));
    entry.insert(QStringLiteral("user"), QStringLiteral("hmi"));
    ProfileSet set;
    QString error;
    QVERIFY(!parseProfiles(withServer(entry), &set, &error));
    QVERIFY2(error.contains(QStringLiteral("passwordEnv")), qPrintable(error));

    entry.remove(QStringLiteral("user"));
    entry.insert(QStringLiteral("passwordEnv"), QStringLiteral("PW"));
    QVERIFY(!parseProfiles(withServer(entry), &set, &error));
    QVERIFY2(error.contains(QStringLiteral("user")), qPrintable(error));
}

void ServerProfilesTest::rejectsUnknownRole()
{
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("role"), QStringLiteral("production"));
    ProfileSet set;
    QString error;
    QVERIFY(!parseProfiles(withServer(entry), &set, &error));
    QVERIFY2(error.contains(QStringLiteral("role")), qPrintable(error));
}

void ServerProfilesTest::missingFileIsEmpty()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ProfileSet set;
    QString error;
    QVERIFY(loadProfiles(dir.filePath(QStringLiteral("servers.json")), &set, &error));
    QVERIFY(set.profiles.isEmpty());
    QVERIFY(error.isEmpty());
    QVERIFY(defaultProfilesPath().endsWith(QStringLiteral("/servers.json")));
}

void ServerProfilesTest::toConnectionReadsPasswordFromEnvironment()
{
    qputenv("M4_TEST_PW", "s3cret");
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("username"));
    entry.insert(QStringLiteral("user"), QStringLiteral("hmi"));
    entry.insert(QStringLiteral("passwordEnv"), QStringLiteral("M4_TEST_PW"));
    ProfileSet set;
    QString error;
    QVERIFY(parseProfiles(withServer(entry), &set, &error));
    RunnerConnection connection;
    QVERIFY2(toConnection(set.profiles.first(), &connection, &error), qPrintable(error));
    QCOMPARE(connection.endpointUrl, QStringLiteral("opc.tcp://10.10.1.2:4840"));
    QCOMPARE(connection.userName, QStringLiteral("hmi"));
    QCOMPARE(connection.password, QStringLiteral("s3cret"));

    ProfileSet anonymous;
    QVERIFY(parseProfiles(withServer(server(QStringLiteral("b"))), &anonymous, &error));
    RunnerConnection plain;
    QVERIFY(toConnection(anonymous.profiles.first(), &plain, &error));
    QVERIFY(plain.userName.isEmpty());
    QVERIFY(plain.password.isEmpty());
}

void ServerProfilesTest::toConnectionFailsWithoutVariable()
{
    qputenv("M4_TEST_PW", "s3cret");
    qunsetenv("M4_TEST_UNSET");
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("username"));
    entry.insert(QStringLiteral("user"), QStringLiteral("hmi"));
    entry.insert(QStringLiteral("passwordEnv"), QStringLiteral("M4_TEST_UNSET"));
    ProfileSet set;
    QString error;
    QVERIFY(parseProfiles(withServer(entry), &set, &error));
    RunnerConnection connection;
    QVERIFY(!toConnection(set.profiles.first(), &connection, &error));
    QVERIFY2(error.contains(QStringLiteral("M4_TEST_UNSET")), qPrintable(error));
    QVERIFY(!error.contains(QStringLiteral("s3cret")));
}

void ServerProfilesTest::profileJsonHasNoSecrets()
{
    qputenv("M4_TEST_PW", "s3cret");
    QJsonObject entry = server(QStringLiteral("a"));
    entry.insert(QStringLiteral("auth"), QStringLiteral("username"));
    entry.insert(QStringLiteral("user"), QStringLiteral("hmi"));
    entry.insert(QStringLiteral("passwordEnv"), QStringLiteral("M4_TEST_PW"));
    ProfileSet set;
    QString error;
    QVERIFY(parseProfiles(withServer(entry), &set, &error));
    const QJsonObject json = profileJson(set.profiles.first());
    QCOMPARE(json.value(QStringLiteral("name")).toString(), QStringLiteral("a"));
    QCOMPARE(json.value(QStringLiteral("auth")).toString(), QStringLiteral("username"));
    const QByteArray text = QJsonDocument(json).toJson();
    QVERIFY(!text.contains("s3cret"));
}

void ServerProfilesTest::toConnectionUsesInMemoryPassword()
{
    ServerProfile profile;
    profile.name = QStringLiteral("cli");
    profile.endpoint = QStringLiteral("opc.tcp://127.0.0.1:4840");
    profile.auth = QStringLiteral("username");
    profile.user = QStringLiteral("operator");
    profile.password = QStringLiteral("in-memory-secret");
    profile.rewriteEndpointUrl = false;
    RunnerConnection connection;
    QString error;
    QVERIFY2(toConnection(profile, &connection, &error), qPrintable(error));
    QCOMPARE(connection.userName, QStringLiteral("operator"));
    QCOMPARE(connection.password, QStringLiteral("in-memory-secret"));
    QVERIFY(!connection.rewriteEndpointUrl);
    QVERIFY(!QJsonDocument(profileJson(profile)).toJson().contains("in-memory-secret"));
}

QTEST_GUILESS_MAIN(ServerProfilesTest)

#include "tst_serverprofiles.moc"
