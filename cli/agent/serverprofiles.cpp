#include "serverprofiles.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>

#include "core/apppaths.h"
#include "snapshotrunner.h"

/*!
    \namespace Agent
    \inmodule OpcUaManager
    \brief Agent access to OPC UA servers: the MCP server, its tools and sources.

    Everything in this namespace is read-only towards OPC UA servers. Live
    servers are reached only through the profiles of \c servers.json, which the
    user maintains; agents cannot add or change profiles.
*/

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Returns \a value when it is one of \a allowed, otherwise sets \a error.
 * \param value The value read from the file.
 * \param allowed The accepted values.
 * \param field Name of the field, used in the error.
 * \param profile Name of the profile, used in the error.
 * \param error Receives the reason when \a value is not allowed.
 */
bool checkOneOf(const QString &value, const QStringList &allowed, const QString &field,
                const QString &profile, QString *error)
{
    if (allowed.contains(value))
        return true;
    *error = QStringLiteral("server \"%1\": %2 must be one of %3, not \"%4\"")
                 .arg(profile, field, allowed.join(QStringLiteral(", ")), value);
    return false;
}

} // namespace

/*!
    \brief Returns the profile named \a name, or nullptr when there is none.
    \param name The profile name.
*/
const ServerProfile *ProfileSet::find(const QString &name) const
{
    for (const ServerProfile &profile : profiles) {
        if (profile.name == name)
            return &profile;
    }
    return nullptr;
}

/*!
    \brief Reads the profiles \a document into \a set.
    \param document The parsed servers.json document.
    \param set Receives the profiles; left unchanged on failure.
    \param error Receives the reason of a failure.

    Each server needs a unique \c name and an \c endpoint. \c auth is
    \c anonymous (default) or \c username, which needs \c user and
    \c passwordEnv; \c role is \c plc (default), \c test-plc or \c twin.
    Returns false on the first invalid entry.
*/
bool parseProfiles(const QJsonObject &document, ProfileSet *set, QString *error)
{
    ProfileSet parsed;
    QSet<QString> names;
    for (const QJsonValue &entry : document.value(QStringLiteral("servers")).toArray()) {
        const QJsonObject object = entry.toObject();
        ServerProfile profile;
        profile.name = object.value(QStringLiteral("name")).toString().trimmed();
        if (profile.name.isEmpty()) {
            *error = QStringLiteral("a server has no name");
            return false;
        }
        if (names.contains(profile.name)) {
            *error = QStringLiteral("server \"%1\" is listed twice").arg(profile.name);
            return false;
        }
        names.insert(profile.name);
        profile.endpoint = object.value(QStringLiteral("endpoint")).toString().trimmed();
        if (profile.endpoint.isEmpty()) {
            *error = QStringLiteral("server \"%1\" has no endpoint").arg(profile.name);
            return false;
        }
        profile.securityMode =
            object.value(QStringLiteral("securityMode")).toString(profile.securityMode);
        profile.securityPolicy = object.value(QStringLiteral("securityPolicy")).toString();
        profile.auth = object.value(QStringLiteral("auth")).toString(profile.auth);
        profile.user = object.value(QStringLiteral("user")).toString();
        profile.passwordEnv = object.value(QStringLiteral("passwordEnv")).toString();
        profile.role = object.value(QStringLiteral("role")).toString(profile.role);
        profile.root = object.value(QStringLiteral("root")).toString();
        profile.limits = object.value(QStringLiteral("limits")).toObject();
        if (!checkOneOf(profile.auth, {QStringLiteral("anonymous"), QStringLiteral("username")},
                        QStringLiteral("auth"), profile.name, error)
            || !checkOneOf(profile.role,
                           {QStringLiteral("plc"), QStringLiteral("test-plc"), QStringLiteral("twin")},
                           QStringLiteral("role"), profile.name, error))
            return false;
        if (profile.auth == QLatin1String("username")) {
            if (profile.user.isEmpty()) {
                *error = QStringLiteral("server \"%1\": username authentication needs user")
                             .arg(profile.name);
                return false;
            }
            if (profile.passwordEnv.isEmpty()) {
                *error = QStringLiteral("server \"%1\": username authentication needs passwordEnv "
                                        "(the name of an environment variable)")
                             .arg(profile.name);
                return false;
            }
        }
        parsed.profiles.append(profile);
    }
    for (const QJsonValue &dir : document.value(QStringLiteral("writeDirs")).toArray())
        parsed.writeDirs.append(dir.toString());
    *set = parsed;
    return true;
}

/*!
    \brief Reads the profiles file \a path into \a set.
    \param path Location of servers.json.
    \param set Receives the profiles.
    \param error Receives the reason of a failure.

    A missing file is not an error: it gives an empty set, so agents can still
    open snapshot files.
*/
bool loadProfiles(const QString &path, ProfileSet *set, QString *error)
{
    QFile file(path);
    if (!file.exists()) {
        *set = ProfileSet();
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("cannot read %1: %2").arg(QDir::toNativeSeparators(path),
                                                          file.errorString());
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject()) {
        *error = QStringLiteral("%1 is not a JSON object: %2")
                     .arg(QDir::toNativeSeparators(path), parseError.errorString());
        return false;
    }
    if (!parseProfiles(document.object(), set, error)) {
        *error = QStringLiteral("%1: %2").arg(QDir::toNativeSeparators(path), *error);
        return false;
    }
    return true;
}

/*!
    \brief Returns the default location of servers.json in the configuration directory.
*/
QString defaultProfilesPath()
{
    AppPaths::instance().initialize();
    return QDir(AppPaths::instance().configDir()).filePath(QStringLiteral("servers.json"));
}

/*!
    \brief Returns \a profile as JSON without any secret.
    \param profile The profile.

    The name of the password variable is included, never its value.
*/
QJsonObject profileJson(const ServerProfile &profile)
{
    QJsonObject json{{QStringLiteral("name"), profile.name},
                     {QStringLiteral("endpoint"), profile.endpoint},
                     {QStringLiteral("securityMode"), profile.securityMode},
                     {QStringLiteral("auth"), profile.auth},
                     {QStringLiteral("role"), profile.role}};
    if (!profile.securityPolicy.isEmpty())
        json.insert(QStringLiteral("securityPolicy"), profile.securityPolicy);
    if (!profile.user.isEmpty())
        json.insert(QStringLiteral("user"), profile.user);
    if (!profile.passwordEnv.isEmpty())
        json.insert(QStringLiteral("passwordEnv"), profile.passwordEnv);
    if (!profile.root.isEmpty())
        json.insert(QStringLiteral("root"), profile.root);
    if (!profile.limits.isEmpty())
        json.insert(QStringLiteral("limits"), profile.limits);
    return json;
}

/*!
    \brief Fills \a connection for \a profile.
    \param profile The profile to connect with.
    \param connection Receives the endpoint, security and credentials.
    \param error Receives the reason of a failure; it names the variable, never a value.

    For username authentication the password is the one held in memory
    (one-shot CLI), otherwise the value of the environment variable named by
    \c passwordEnv; an unset or empty variable is an error.
*/
bool toConnection(const ServerProfile &profile, RunnerConnection *connection, QString *error)
{
    RunnerConnection result;
    result.endpointUrl = profile.endpoint;
    result.securityMode = profile.securityMode;
    result.securityPolicy = profile.securityPolicy;
    result.rewriteEndpointUrl = profile.rewriteEndpointUrl;
    if (profile.auth == QLatin1String("username")) {
        const QString password = !profile.password.isEmpty()
                                     ? profile.password
                                     : qEnvironmentVariable(qPrintable(profile.passwordEnv));
        if (password.isEmpty()) {
            *error = QStringLiteral("server \"%1\": environment variable %2 with the password "
                                    "is not set")
                         .arg(profile.name, profile.passwordEnv);
            return false;
        }
        result.userName = profile.user;
        result.password = password;
    }
    *connection = result;
    return true;
}

} // namespace Agent
