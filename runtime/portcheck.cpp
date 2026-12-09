#include "portcheck.h"

#ifdef Q_OS_WIN
#  include <winsock2.h>
#  include <ws2tcpip.h>
#endif

/*!
 * \namespace PortCheck
 * \inmodule OpcUaManager
 * \brief Pre-flight check that the endpoint port is free on every address family.
 */
namespace PortCheck {

namespace {

#ifdef Q_OS_WIN
/*!
 * \internal
 * \brief Outcome of one exclusive test bind.
 */
enum class BindResult { Free, Busy, Skipped };

/*!
 * \internal
 * \brief Kind of wildcard socket used for a test bind.
 */
enum class Probe { IPv4, IPv6Only, DualMode };

/*!
 * \internal
 * \brief Binds a TCP socket of kind \a probe exclusively to the wildcard address and \a port.
 *
 * The socket is closed again right away; it never listens, so nothing lingers. Windows only
 * reports a conflict between sockets of matching kinds: a plain dual-mode listener (an IPv6
 * socket that also accepts IPv4, such as a QTcpServer on QHostAddress::Any) does not block an
 * IPv4 or an IPv6-only bind, but it does block a dual-mode one. The dual-mode probe in turn
 * also conflicts with IPv4 and IPv6-only listeners.
 *
 * \param probe The socket kind.
 * \param port The TCP port.
 * \param error Receives the Winsock error code of a failed step.
 */
BindResult bindExclusive(Probe probe, quint16 port, int *error)
{
    const int family = probe == Probe::IPv4 ? AF_INET : AF_INET6;
    const SOCKET fd = ::socket(family, SOCK_STREAM, IPPROTO_TCP);
    if (fd == INVALID_SOCKET) {
        *error = WSAGetLastError();
        return BindResult::Skipped; // for example IPv6 not installed
    }
    BOOL on = TRUE;
    ::setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&on), sizeof(on));
    int result = SOCKET_ERROR;
    if (family == AF_INET6) {
        DWORD v6only = probe == Probe::IPv6Only ? 1 : 0;
        ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char *>(&v6only), sizeof(v6only));
        sockaddr_in6 address{};
        address.sin6_family = AF_INET6;
        address.sin6_addr = in6addr_any;
        address.sin6_port = htons(port);
        result = ::bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address));
    } else {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(port);
        result = ::bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof(address));
    }
    if (result == SOCKET_ERROR)
        *error = WSAGetLastError();
    ::closesocket(fd);
    if (result != SOCKET_ERROR)
        return BindResult::Free;
    // Only "in use" and "access denied" mean another socket holds the port; any other error
    // (an address family without a usable address, for example) is left to open62541.
    return *error == WSAEADDRINUSE || *error == WSAEACCES ? BindResult::Busy : BindResult::Skipped;
}

/*!
 * \internal
 * \brief Returns a short name of \a probe for the error text.
 *
 * \param probe The socket kind.
 */
QString probeName(Probe probe)
{
    switch (probe) {
    case Probe::IPv4:
        return QStringLiteral("IPv4");
    case Probe::IPv6Only:
        return QStringLiteral("IPv6");
    case Probe::DualMode:
        return QStringLiteral("IPv4/IPv6 dual-mode");
    }
    return QString();
}
#endif

} // namespace

/*!
 * \brief Checks that \a port is free for an exclusive bind on IPv4 and IPv6.
 *
 * Runs before the server starts its listen sockets. Three exclusive test binds are made on the
 * wildcard address: IPv4, IPv6-only and IPv4/IPv6 dual-mode (see bindExclusive() for why all
 * three are needed on Windows). The listen sockets themselves are opened by open62541 without
 * SO_EXCLUSIVEADDRUSE (tcpReuseAddr only switches SO_REUSEADDR off and the library offers no
 * hook for further socket options), so this check is what makes a port that another program
 * holds on either family fail the startup. A port taken between this check and the real bind
 * is still caught by open62541 for the family it affects.
 *
 * \param port The endpoint port.
 * \param reason Receives the description of the refused bind.
 * \return False if another socket holds the port; true otherwise, also when the check
 *         cannot run.
 */
bool isPortFree(quint16 port, QString *reason)
{
#ifdef Q_OS_WIN
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
        return true; // cannot check; open62541 reports its own failure
    bool free = true;
    for (const Probe probe : {Probe::IPv4, Probe::IPv6Only, Probe::DualMode}) {
        int error = 0;
        if (bindExclusive(probe, port, &error) == BindResult::Busy) {
            *reason = QStringLiteral("the port is in use (%1, error %2)").arg(probeName(probe)).arg(error);
            free = false;
            break;
        }
    }
    WSACleanup();
    return free;
#else
    Q_UNUSED(port)
    Q_UNUSED(reason)
    return true;
#endif
}

} // namespace PortCheck
