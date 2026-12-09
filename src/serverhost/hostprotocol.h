#ifndef HOSTPROTOCOL_H
#define HOSTPROTOCOL_H

namespace ServerHost {

/** Version of the host control protocol (one JSON object per line over the control pipe). */
constexpr int kProtocolVersion = 1;

/** Command names of the host control protocol. */
namespace Command {
constexpr char Status[] = "status";
constexpr char Deploy[] = "deploy";
constexpr char Restart[] = "restart";
constexpr char Stop[] = "stop";
constexpr char ClearWarning[] = "clear-warning";
constexpr char Subscribe[] = "subscribe";
} // namespace Command

} // namespace ServerHost

#endif // HOSTPROTOCOL_H
