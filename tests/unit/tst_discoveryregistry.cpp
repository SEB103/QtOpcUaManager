// Unit test for the candidates an agent's discover call keeps for connect.

#include <QJsonArray>
#include <QJsonObject>
#include <QtTest>

#include "agent/discoveryregistry.h"
#include "agent/serverprofiles.h"
#include "core/networkscanresult.h"

using namespace Agent;

namespace {

/*!
 * \internal
 * \brief Returns a scan row for \a address and \a port with \a status.
 * \param address IPv4 address.
 * \param port TCP port.
 * \param status Probe outcome.
 */
NetworkScanResult row(const QString &address, quint16 port,
                      NetworkScanStatus status = NetworkScanStatus::OpcUa)
{
    NetworkScanResult result;
    result.address = address;
    result.port = port;
    result.status = status;
    if (status == NetworkScanStatus::OpcUa) {
        result.applicationName = QStringLiteral("Server %1").arg(address);
        result.applicationUri = QStringLiteral("urn:%1").arg(address);
        result.productUri = QStringLiteral("urn:product");
        result.securitySummary = QStringLiteral("None");
        result.authSummary = QStringLiteral("Anonymous");
    }
    return result;
}

} // namespace

/*! Verifies numbering, lookup and JSON of discovered servers. */
class DiscoveryRegistryTest : public QObject
{
    Q_OBJECT

private slots:
    /*! Only OPC UA rows become candidates, numbered from 1 in numeric address order. */
    void numbersOnlyOpcUaRowsInAddressOrder();
    /*! Security and authentication summaries become lists. */
    void splitsSecurityAndAuth();
    /*! A newer discovery renumbers, but earlier servers stay reachable by endpoint. */
    void endpointSurvivesNewDiscovery();
    /*! Endpoint lookup ignores host case and a trailing slash but not the port. */
    void endpointMatchIgnoresCaseAndTrailingSlash();
    /*! A candidate at the endpoint of a profile names that profile. */
    void candidatesJsonNamesMatchingProfile();
    /*! Open ports without an OPC UA answer are listed with their error. */
    void otherOpenPortsListsNonServers();
};

void DiscoveryRegistryTest::numbersOnlyOpcUaRowsInAddressOrder()
{
    DiscoveryRegistry registry;
    registry.replace({row(QStringLiteral("10.0.0.20"), 4840), row(QStringLiteral("10.0.0.3"), 4840),
                      row(QStringLiteral("10.0.0.9"), 4840, NetworkScanStatus::NoOpcUaResponse)});
    const DiscoveredServer *first = registry.byCandidate(1);
    const DiscoveredServer *second = registry.byCandidate(2);
    QVERIFY(first && second);
    QCOMPARE(first->address, QStringLiteral("10.0.0.3"));
    QCOMPARE(first->candidate, 1);
    QCOMPARE(second->address, QStringLiteral("10.0.0.20"));
    QCOMPARE(second->endpoint, QStringLiteral("opc.tcp://10.0.0.20:4840"));
    QCOMPARE(second->port, quint16(4840));
    QVERIFY(!registry.byCandidate(3));
    QVERIFY(!registry.byCandidate(0));
}

void DiscoveryRegistryTest::splitsSecurityAndAuth()
{
    NetworkScanResult result = row(QStringLiteral("10.0.0.3"), 4840);
    result.securitySummary = QStringLiteral("None, Basic256Sha256");
    result.authSummary = QStringLiteral("Username, Anonymous");
    DiscoveryRegistry registry;
    registry.replace({result});
    const DiscoveredServer *server = registry.byCandidate(1);
    QVERIFY(server);
    QCOMPARE(server->security, (QStringList{QStringLiteral("None"), QStringLiteral("Basic256Sha256")}));
    QCOMPARE(server->auth, (QStringList{QStringLiteral("Username"), QStringLiteral("Anonymous")}));
    QCOMPARE(server->applicationName, QStringLiteral("Server 10.0.0.3"));
}

void DiscoveryRegistryTest::endpointSurvivesNewDiscovery()
{
    DiscoveryRegistry registry;
    const NetworkScanResult a = row(QStringLiteral("10.0.0.3"), 4840);
    const NetworkScanResult b = row(QStringLiteral("10.0.0.7"), 4840);
    registry.replace({a});
    registry.replace({b});
    QVERIFY(registry.byCandidate(1));
    QCOMPARE(registry.byCandidate(1)->address, QStringLiteral("10.0.0.7"));
    QVERIFY(!registry.byCandidate(2));
    const DiscoveredServer *earlier = registry.byEndpoint(a.url());
    QVERIFY(earlier);
    QCOMPARE(earlier->address, QStringLiteral("10.0.0.3"));
}

void DiscoveryRegistryTest::endpointMatchIgnoresCaseAndTrailingSlash()
{
    DiscoveryRegistry registry;
    registry.replace({row(QStringLiteral("127.0.0.1"), 48460)});
    QVERIFY(registry.byEndpoint(QStringLiteral("opc.tcp://127.0.0.1:48460/")));
    QVERIFY(registry.byEndpoint(QStringLiteral("OPC.TCP://127.0.0.1:48460")));
    QVERIFY(!registry.byEndpoint(QStringLiteral("opc.tcp://127.0.0.1:48461")));
}

void DiscoveryRegistryTest::candidatesJsonNamesMatchingProfile()
{
    DiscoveryRegistry registry;
    registry.replace({row(QStringLiteral("10.10.1.2"), 4840), row(QStringLiteral("10.10.1.9"), 4840)});
    ProfileSet profiles;
    ServerProfile profile;
    profile.name = QStringLiteral("test-plc");
    profile.endpoint = QStringLiteral("opc.tcp://10.10.1.2:4840");
    profiles.profiles.append(profile);
    const QJsonArray candidates = registry.candidatesJson(profiles);
    QCOMPARE(candidates.size(), 2);
    const QJsonObject first = candidates.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("candidate")).toInt(), 1);
    QCOMPARE(first.value(QStringLiteral("endpoint")).toString(), QStringLiteral("opc.tcp://10.10.1.2:4840"));
    QCOMPARE(first.value(QStringLiteral("applicationName")).toString(), QStringLiteral("Server 10.10.1.2"));
    QCOMPARE(first.value(QStringLiteral("applicationUri")).toString(), QStringLiteral("urn:10.10.1.2"));
    QCOMPARE(first.value(QStringLiteral("productUri")).toString(), QStringLiteral("urn:product"));
    QCOMPARE(first.value(QStringLiteral("security")).toArray(), QJsonArray{QStringLiteral("None")});
    QCOMPARE(first.value(QStringLiteral("auth")).toArray(), QJsonArray{QStringLiteral("Anonymous")});
    QCOMPARE(first.value(QStringLiteral("profile")).toString(), QStringLiteral("test-plc"));
    QVERIFY(!candidates.at(1).toObject().contains(QStringLiteral("profile")));
}

void DiscoveryRegistryTest::otherOpenPortsListsNonServers()
{
    NetworkScanResult silent = row(QStringLiteral("10.0.0.9"), 4840, NetworkScanStatus::NoOpcUaResponse);
    silent.errorText = QStringLiteral("BadTimeout");
    const QJsonArray other = DiscoveryRegistry::otherOpenPortsJson(
        {row(QStringLiteral("10.0.0.3"), 4840), silent,
         row(QStringLiteral("10.0.0.4"), 4840, NetworkScanStatus::PortOpen)});
    QCOMPARE(other.size(), 2);
    const QJsonObject first = other.at(0).toObject();
    QCOMPARE(first.value(QStringLiteral("endpoint")).toString(), QStringLiteral("opc.tcp://10.0.0.9:4840"));
    QCOMPARE(first.value(QStringLiteral("error")).toString(), QStringLiteral("BadTimeout"));
}

QTEST_GUILESS_MAIN(DiscoveryRegistryTest)

#include "tst_discoveryregistry.moc"
