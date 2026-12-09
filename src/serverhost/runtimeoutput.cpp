#include "runtimeoutput.h"

namespace ServerHost {

/*!
 * \brief Parses one stdout line of the runtime into a RuntimeLine.
 *
 * Recognises "READY endpoint=", "CONTROL pipe=", "ERROR " and "STOPPED".
 * Payloads are trimmed, matching the previous controller behaviour.
 */
RuntimeLine parseRuntimeLine(QStringView line)
{
    if (line.endsWith(QLatin1Char('\r')))
        line.chop(1);

    constexpr QLatin1StringView kReady("READY endpoint=");
    constexpr QLatin1StringView kControl("CONTROL pipe=");
    constexpr QLatin1StringView kError("ERROR ");

    RuntimeLine result;
    if (line.startsWith(kReady)) {
        result.kind = RuntimeLine::Kind::Ready;
        result.value = line.mid(kReady.size()).trimmed().toString();
    } else if (line.startsWith(kControl)) {
        result.kind = RuntimeLine::Kind::Control;
        result.value = line.mid(kControl.size()).trimmed().toString();
    } else if (line.startsWith(kError)) {
        result.kind = RuntimeLine::Kind::Error;
        result.value = line.mid(kError.size()).trimmed().toString();
    } else if (line == QLatin1StringView("STOPPED")) {
        result.kind = RuntimeLine::Kind::Stopped;
    }
    return result;
}

/*!
 * \brief Exit codes 6..9 signal configuration problems that a restart cannot fix.
 */
bool isPermanentExitCode(int code)
{
    return code >= 6 && code <= 9;
}

} // namespace ServerHost
