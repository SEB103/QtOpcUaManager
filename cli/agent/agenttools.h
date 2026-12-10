#ifndef AGENT_AGENTTOOLS_H
#define AGENT_AGENTTOOLS_H

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>

#include "agentsource.h"
#include "discoveryregistry.h"
#include "serverprofiles.h"

class NetworkScanner;

namespace Agent {

class McpServer;

/**
 * Resolves the file a tool may write: a bare or relative name lands below
 * "<data dir>/exports"; an absolute path must lie inside the data directory
 * or a \c writeDirs entry of \a profiles. An existing file needs \a overwrite.
 * Returns false with \a error when the path is refused.
 */
bool resolveWritePath(const ProfileSet &profiles, const QString &requested, bool overwrite,
                      QString *absolute, QString *error);

/** The agent's tools over named sources; serves both MCP and the one-shot CLI. */
class AgentTools : public QObject
{
    Q_OBJECT

public:
    /** Creates the tool set over the server \a profiles. */
    explicit AgentTools(ProfileSet profiles, QObject *parent = nullptr);

    /** Registers every tool with \a server. */
    void registerTools(McpServer *server);

    /** Runs \a tool with \a arguments and answers through \a reply. */
    void call(const QString &tool, const QJsonObject &arguments, Reply reply);
    /** Runs \a tool; \a cancel stops long work, \a progress receives its progress. */
    void call(const QString &tool, const QJsonObject &arguments, CancelToken cancel,
              Progress progress, Reply reply);

    /** Returns the open source called \a name, or nullptr. */
    AgentSource *source(const QString &name) const;

private:
    /** Returns the source named by \a arguments (or the only open one), or nullptr with \a error. */
    AgentSource *sourceFor(const QJsonObject &arguments, QString *error) const;
    /** Opens a snapshot source. */
    void snapshotOpen(const QJsonObject &arguments, Reply reply);
    /** Connects a live source from a server profile. */
    void connectSource(const QJsonObject &arguments, Reply reply);
    /** Scans the network for OPC UA servers; they become the candidates of connect. */
    void discover(const QJsonObject &arguments, CancelToken cancel, Progress progress, Reply reply);
    /** Lists the profiles, the open sources and the discovered servers. */
    QJsonObject servers() const;
    /** Adds an opened source under its name. */
    void adopt(AgentSource *source);

    ProfileSet m_profiles;                          //!< Servers the agent may connect to.
    QMap<QString, QPointer<AgentSource>> m_sources; //!< Open sources by name.
    QSet<QString> m_pending;                        //!< Names of sources being opened.
    DiscoveryRegistry m_discovery;                  //!< Servers found by discover calls.
    NetworkScanner *m_scanner = nullptr;            //!< Scanner of discover calls, created on first use.
    bool m_discovering = false;                     //!< Whether a discover call is running.
};

} // namespace Agent

#endif // AGENT_AGENTTOOLS_H
