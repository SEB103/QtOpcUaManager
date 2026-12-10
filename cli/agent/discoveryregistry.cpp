#include "discoveryregistry.h"

#include <QHostAddress>
#include <QJsonObject>

#include <algorithm>
#include <utility>

#include "core/networkscanresult.h"
#include "serverprofiles.h"

namespace Agent {

namespace {

/*!
 * \internal
 * \brief Returns whether \a left comes before \a right by numeric address, then port.
 * \param left First row.
 * \param right Second row.
 */
bool addressLess(const NetworkScanResult &left, const NetworkScanResult &right)
{
    const quint32 leftAddress = QHostAddress(left.address).toIPv4Address();
    const quint32 rightAddress = QHostAddress(right.address).toIPv4Address();
    return std::pair(leftAddress, left.port) < std::pair(rightAddress, right.port);
}

/*!
 * \internal
 * \brief Splits a scanner summary such as "None, Basic256Sha256" into its names.
 * \param summary The comma-separated summary.
 */
QStringList splitSummary(const QString &summary)
{
    return summary.split(QStringLiteral(", "), Qt::SkipEmptyParts);
}

} // namespace

/*!
    \class Agent::DiscoveryRegistry
    \inmodule OpcUaManager
    \brief The servers found by the discover calls of one agent session.

    An agent may connect to a server without a profile only when a discover
    call of the same session found it; this class is what that check consults.
*/

/*!
    \brief Makes the OPC UA rows of \a results the current candidates.
    \param results Rows of a network scan, in any order.

    Candidates are numbered from 1 in numeric address and port order. Rows
    without an OPC UA server are ignored. Servers of earlier discoveries stay
    reachable through byEndpoint(); a server found again replaces its old entry.
*/
void DiscoveryRegistry::replace(const QList<NetworkScanResult> &results)
{
    QList<NetworkScanResult> rows = results;
    rows.removeIf([](const NetworkScanResult &row) { return row.status != NetworkScanStatus::OpcUa; });
    std::sort(rows.begin(), rows.end(), addressLess);

    m_current.clear();
    for (const NetworkScanResult &row : std::as_const(rows)) {
        DiscoveredServer server;
        server.candidate = int(m_current.size()) + 1;
        server.endpoint = row.url();
        server.address = row.address;
        server.port = row.port;
        server.applicationName = row.applicationName;
        server.applicationUri = row.applicationUri;
        server.productUri = row.productUri;
        server.security = splitSummary(row.securitySummary);
        server.auth = splitSummary(row.authSummary);
        m_current.append(server);
        m_known.removeIf([&server](const DiscoveredServer &known) {
            return sameEndpoint(known.endpoint, server.endpoint);
        });
        m_known.append(server);
    }
}

/*!
    \brief Returns the server numbered \a number in the latest discovery, or nullptr.
    \param number Candidate number, starting at 1.
*/
const DiscoveredServer *DiscoveryRegistry::byCandidate(int number) const
{
    return number >= 1 && number <= m_current.size() ? &m_current.at(number - 1) : nullptr;
}

/*!
    \brief Returns the server at \a endpoint found by any discovery of the session, or nullptr.
    \param endpoint Endpoint URL; compared with sameEndpoint().
*/
const DiscoveredServer *DiscoveryRegistry::byEndpoint(const QString &endpoint) const
{
    for (const DiscoveredServer &server : m_known) {
        if (sameEndpoint(server.endpoint, endpoint))
            return &server;
    }
    return nullptr;
}

/*!
    \brief Returns the candidates of the latest discovery as JSON.
    \param profiles Profiles whose name is given for a candidate at the same endpoint.
*/
QJsonArray DiscoveryRegistry::candidatesJson(const ProfileSet &profiles) const
{
    QJsonArray candidates;
    for (const DiscoveredServer &server : m_current) {
        QJsonObject json{{QStringLiteral("candidate"), server.candidate},
                         {QStringLiteral("endpoint"), server.endpoint},
                         {QStringLiteral("applicationName"), server.applicationName},
                         {QStringLiteral("applicationUri"), server.applicationUri},
                         {QStringLiteral("productUri"), server.productUri},
                         {QStringLiteral("security"), QJsonArray::fromStringList(server.security)},
                         {QStringLiteral("auth"), QJsonArray::fromStringList(server.auth)}};
        for (const ServerProfile &profile : profiles.profiles) {
            if (sameEndpoint(profile.endpoint, server.endpoint)) {
                json.insert(QStringLiteral("profile"), profile.name);
                break;
            }
        }
        candidates.append(json);
    }
    return candidates;
}

/*!
    \brief Returns the rows of \a results with an open port but no OPC UA server.
    \param results Rows of a network scan.

    Each entry has the \c endpoint and the \c error of the OPC UA request,
    empty when the port was not asked.
*/
QJsonArray DiscoveryRegistry::otherOpenPortsJson(const QList<NetworkScanResult> &results)
{
    QJsonArray ports;
    for (const NetworkScanResult &row : results) {
        if (row.status == NetworkScanStatus::OpcUa)
            continue;
        ports.append(QJsonObject{{QStringLiteral("endpoint"), row.url()},
                                 {QStringLiteral("error"), row.errorText}});
    }
    return ports;
}

} // namespace Agent
