#ifndef PORTCHECK_H
#define PORTCHECK_H

#include <QString>
#include <QtGlobal>

namespace PortCheck {

/**
 * Returns true if \a port can be bound exclusively on every interface for IPv4 and IPv6.
 *
 * open62541 starts the endpoint when at least one address family binds, so a port held by
 * another program on one family would go unnoticed. This check binds 0.0.0.0, :: (IPv6 only)
 * and :: (dual-mode) with SO_EXCLUSIVEADDRUSE and closes the sockets at once; only an "address
 * in use" or "access denied" bind counts as busy, a family the machine does not support is
 * skipped. On failure \a reason describes the refused bind.
 */
bool isPortFree(quint16 port, QString *reason);

} // namespace PortCheck

#endif // PORTCHECK_H
