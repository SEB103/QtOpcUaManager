#ifndef AGENT_SERVERPROFILES_H
#define AGENT_SERVERPROFILES_H

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct RunnerConnection;

/** Agent access to OPC UA servers: MCP server, tools and sources. */
namespace Agent {

/** One server the user allows agents to connect to, as servers.json describes it. */
struct ServerProfile
{
    /** Unique name agents use to connect. */
    QString name;
    /** Discovery URL, e.g. "opc.tcp://10.10.1.2:4840". */
    QString endpoint;
    /** Message security mode: "None", "Sign" or "SignAndEncrypt". */
    QString securityMode = QStringLiteral("None");
    /** Security policy URI suffix, e.g. "Basic256Sha256"; empty accepts any. */
    QString securityPolicy;
    /** Authentication: "anonymous" or "username". */
    QString auth = QStringLiteral("anonymous");
    /** User name for "username" authentication. */
    QString user;
    /** Name of the environment variable that holds the password (never the password). */
    QString passwordEnv;
    /** Kind of server: "plc", "test-plc" or "twin". */
    QString role = QStringLiteral("plc");
    /** Origin of browse paths and default scope of find/index; empty means Objects. */
    QString root;
    /** Overrides of default limits, by limit name. */
    QJsonObject limits;
    /**
     * Password held in memory by the one-shot CLI (read from stdin); takes
     * precedence over \c passwordEnv. Never read from or written to the profiles file.
     */
    QString password;
    /** Whether advertised endpoint URLs are rewritten to the discovery host; not in the profiles file. */
    bool rewriteEndpointUrl = true;
};

/** The contents of servers.json. */
struct ProfileSet
{
    /** Allowed servers in file order. */
    QList<ServerProfile> profiles;
    /** Directories below which tools may write files besides the data directory. */
    QStringList writeDirs;
    /** File the set was loaded from; empty when it was not loaded from a file. */
    QString path;

    /** Returns the profile named \a name, or nullptr. */
    const ServerProfile *find(const QString &name) const;
};

/** Reads the profiles \a document into \a set; on an invalid document returns false with \a error. */
bool parseProfiles(const QJsonObject &document, ProfileSet *set, QString *error);

/** Reads the profiles file \a path into \a set; a missing file gives an empty set. */
bool loadProfiles(const QString &path, ProfileSet *set, QString *error);

/** Returns the default location of servers.json in the configuration directory. */
QString defaultProfilesPath();

/** Returns \a profile as JSON without any secret. */
QJsonObject profileJson(const ServerProfile &profile);

/** Returns \a profile in the form stored in servers.json; never contains a password. */
QJsonObject profileFileJson(const ServerProfile &profile);

/** Returns whether the endpoint URLs \a a and \a b name the same scheme, host (any case) and port. */
bool sameEndpoint(const QString &a, const QString &b);

/**
 * Appends \a profile to the profiles file \a path, keeping every other key and entry.
 * Refuses a taken name ("name in use: <name>") or an endpoint an existing profile has
 * ("already allowed: <name>"); creates a missing file. Returns false with \a error and
 * without writing on any refusal or I/O error.
 */
bool appendProfile(const QString &path, const ServerProfile &profile, QString *error);

/**
 * Fills \a connection for \a profile, reading the password from the environment
 * variable the profile names; returns false with \a error (naming the variable,
 * never a value) when it is not set.
 */
bool toConnection(const ServerProfile &profile, RunnerConnection *connection, QString *error);

} // namespace Agent

#endif // AGENT_SERVERPROFILES_H
