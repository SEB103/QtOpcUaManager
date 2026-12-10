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
    /*! Appending to a missing file creates it with the one profile. */
    void appendCreatesMissingFile();
    /*! Appending keeps unknown keys, other entries and their order. */
    void appendKeepsUnknownKeysAndOrder();
    /*! A profile name that is taken is refused and the file stays unchanged. */
    void appendRefusesDuplicateName();
    /*! A profile with the endpoint of an existing one is refused, naming that profile. */
    void appendRefusesSameEndpoint();
    /*! The stored profile holds the password variable name, never a password. */
    void appendNeverStoresPassword();
    /*! Loading records the file the set came from. */
    void loadSetsPath();
    /*! Endpoints compare by scheme, host (any case) and port only. */
    void sameEndpointIgnoresCaseAndPath();
    /*! A missing scheme or port means opc.tcp and 4840, as when connecting. */
    void sameEndpointKnowsDefaults();
    /*! A file whose servers are not a list is refused, not read as empty. */
    void rejectsServersThatAreNoList();
    /*! Such a file is not overwritten either. */
    void appendKeepsServersThatAreNoList();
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

namespace {

/*!
 * \internal
 * \brief Returns a profile named \a name at \a endpoint with defaults otherwise.
 * \param name Profile name.
 * \param endpoint Discovery URL.
 */
ServerProfile profileAt(const QString &name, const QString &endpoint)
{
    ServerProfile profile;
    profile.name = name;
    profile.endpoint = endpoint;
    return profile;
}

/*!
 * \internal
 * \brief Returns the bytes of the file \a path, or an empty array when it cannot be read.
 * \param path File to read.
 */
QByteArray fileBytes(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

/*!
 * \internal
 * \brief Writes \a bytes to the file \a path.
 * \param path File to write.
 * \param bytes Content.
 */
void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
}

} // namespace

void ServerProfilesTest::appendCreatesMissingFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("sub/servers.json"));
    QString error;
    QVERIFY2(appendProfile(path, profileAt(QStringLiteral("line-3"), QStringLiteral("opc.tcp://10.10.1.5:4840")),
                           &error),
             qPrintable(error));
    ProfileSet set;
    QVERIFY2(loadProfiles(path, &set, &error), qPrintable(error));
    QCOMPARE(set.profiles.size(), 1);
    QCOMPARE(set.profiles.first().name, QStringLiteral("line-3"));
    QCOMPARE(set.profiles.first().endpoint, QStringLiteral("opc.tcp://10.10.1.5:4840"));
}

void ServerProfilesTest::appendKeepsUnknownKeysAndOrder()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    writeFile(path, R"({"servers":[{"name":"a","endpoint":"opc.tcp://h:1"}],"writeDirs":["C:/x"],"note":"keep"})");
    QString error;
    QVERIFY2(appendProfile(path, profileAt(QStringLiteral("b"), QStringLiteral("opc.tcp://h:2")), &error),
             qPrintable(error));
    const QJsonObject document = QJsonDocument::fromJson(fileBytes(path)).object();
    QCOMPARE(document.value(QStringLiteral("note")).toString(), QStringLiteral("keep"));
    QCOMPARE(document.value(QStringLiteral("writeDirs")).toArray(), QJsonArray{QStringLiteral("C:/x")});
    const QJsonArray servers = document.value(QStringLiteral("servers")).toArray();
    QCOMPARE(servers.size(), 2);
    QCOMPARE(servers.at(0).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("a"));
    QCOMPARE(servers.at(1).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("b"));
}

void ServerProfilesTest::appendRefusesDuplicateName()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    writeFile(path, R"({"servers":[{"name":"a","endpoint":"opc.tcp://h:1"}]})");
    const QByteArray before = fileBytes(path);
    QString error;
    QVERIFY(!appendProfile(path, profileAt(QStringLiteral("a"), QStringLiteral("opc.tcp://h:9")), &error));
    QVERIFY2(error.startsWith(QStringLiteral("name in use")), qPrintable(error));
    QCOMPARE(fileBytes(path), before);
}

void ServerProfilesTest::appendRefusesSameEndpoint()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    writeFile(path, R"({"servers":[{"name":"a","endpoint":"opc.tcp://h:1"}]})");
    const QByteArray before = fileBytes(path);
    QString error;
    QVERIFY(!appendProfile(path, profileAt(QStringLiteral("c"), QStringLiteral("opc.tcp://H:1/")), &error));
    QCOMPARE(error, QStringLiteral("already allowed: a"));
    QCOMPARE(fileBytes(path), before);
}

void ServerProfilesTest::appendNeverStoresPassword()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    ServerProfile profile = profileAt(QStringLiteral("hmi-plc"), QStringLiteral("opc.tcp://10.10.1.2:4840"));
    profile.auth = QStringLiteral("username");
    profile.user = QStringLiteral("hmi");
    profile.passwordEnv = QStringLiteral("PW");
    profile.password = QStringLiteral("secret");
    QString error;
    QVERIFY2(appendProfile(path, profile, &error), qPrintable(error));
    const QByteArray text = fileBytes(path);
    QVERIFY(text.contains("\"passwordEnv\""));
    QVERIFY(!text.contains("secret"));
    ProfileSet set;
    QVERIFY2(loadProfiles(path, &set, &error), qPrintable(error));
    QCOMPARE(set.profiles.first().user, QStringLiteral("hmi"));
}

void ServerProfilesTest::loadSetsPath()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    ProfileSet set;
    QString error;
    QVERIFY(loadProfiles(path, &set, &error));
    QCOMPARE(set.path, path);
    writeFile(path, R"({"servers":[]})");
    ProfileSet loaded;
    QVERIFY(loadProfiles(path, &loaded, &error));
    QCOMPARE(loaded.path, path);
}

void ServerProfilesTest::sameEndpointIgnoresCaseAndPath()
{
    QVERIFY(sameEndpoint(QStringLiteral("opc.tcp://LOCALHOST:4840/"), QStringLiteral("opc.tcp://localhost:4840")));
    QVERIFY(!sameEndpoint(QStringLiteral("opc.tcp://localhost:4840"), QStringLiteral("opc.tcp://localhost:4841")));
    QVERIFY(!sameEndpoint(QStringLiteral("opc.tcp://a:4840"), QStringLiteral("opc.tcp://b:4840")));
}

void ServerProfilesTest::sameEndpointKnowsDefaults()
{
    const QString full = QStringLiteral("opc.tcp://10.9.0.1:4840");
    QVERIFY(sameEndpoint(QStringLiteral("opc.tcp://10.9.0.1"), full));
    QVERIFY(sameEndpoint(QStringLiteral("10.9.0.1:4840"), full));
    QVERIFY(sameEndpoint(full, QStringLiteral("10.9.0.1")));
    QVERIFY(!sameEndpoint(QStringLiteral("10.9.0.1:4841"), full));
    QVERIFY(!sameEndpoint(QString(), full));
}

void ServerProfilesTest::rejectsServersThatAreNoList()
{
    ProfileSet set;
    QString error;
    const QJsonObject document{{QStringLiteral("servers"),
                                QJsonObject{{QStringLiteral("line-3"), QJsonObject()}}}};
    QVERIFY(!parseProfiles(document, &set, &error));
    QVERIFY2(error.contains(QStringLiteral("servers")), qPrintable(error));
}

void ServerProfilesTest::appendKeepsServersThatAreNoList()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("servers.json"));
    const QByteArray content = R"({"servers":{"line-3":{"endpoint":"opc.tcp://10.9.0.3:4840"}}})";
    writeFile(path, content);
    ServerProfile profile;
    profile.name = QStringLiteral("new");
    profile.endpoint = QStringLiteral("opc.tcp://10.9.0.1:4840");
    QString error;
    QVERIFY(!appendProfile(path, profile, &error));
    QVERIFY(!error.isEmpty());
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), content);
}

QTEST_GUILESS_MAIN(ServerProfilesTest)

#include "tst_serverprofiles.moc"
