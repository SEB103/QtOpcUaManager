#ifndef AGENT_DISCOVERYREGISTRY_H
#define AGENT_DISCOVERYREGISTRY_H

#include <QJsonArray>
#include <QList>
#include <QString>
#include <QStringList>

struct NetworkScanResult;

namespace Agent {

struct ProfileSet;

/** An OPC UA server found by a discover call. */
struct DiscoveredServer
{
    /** Number in the latest discovery, starting at 1. */
    int candidate = 0;
    /** Discovery URL, e.g. "opc.tcp://10.10.1.2:4840". */
    QString endpoint;
    /** IPv4 address in dotted notation. */
    QString address;
    /** TCP port. */
    quint16 port = 0;
    /** Application name the server reports. */
    QString applicationName;
    /** Application URI the server reports. */
    QString applicationUri;
    /** Product URI the server reports. */
    QString productUri;
    /** Security policy names offered, e.g. "None", "Basic256Sha256". */
    QStringList security;
    /** User token types offered, e.g. "Anonymous", "Username". */
    QStringList auth;
};

/**
 * The servers found by the discover calls of one agent session.
 *
 * Candidate numbers belong to the latest discovery only; a server found
 * earlier stays reachable by its endpoint. Returned pointers are valid until
 * the next replace().
 */
class DiscoveryRegistry
{
public:
    /** Makes the OPC UA rows of \a results the current candidates, numbered from 1 by address. */
    void replace(const QList<NetworkScanResult> &results);

    /** Returns the server numbered \a number in the latest discovery, or nullptr. */
    const DiscoveredServer *byCandidate(int number) const;
    /** Returns the server at \a endpoint found by any discovery of the session, or nullptr. */
    const DiscoveredServer *byEndpoint(const QString &endpoint) const;

    /** Returns the current candidates as JSON, naming the profile of \a profiles at the same endpoint. */
    QJsonArray candidatesJson(const ProfileSet &profiles) const;
    /** Returns the rows of \a results with an open port but no OPC UA server as JSON. */
    static QJsonArray otherOpenPortsJson(const QList<NetworkScanResult> &results);

private:
    QList<DiscoveredServer> m_current; //!< Candidates of the latest discovery, in number order.
    QList<DiscoveredServer> m_known;   //!< Servers of all discoveries, one per endpoint.
};

} // namespace Agent

#endif // AGENT_DISCOVERYREGISTRY_H
