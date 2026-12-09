#ifndef RUNTIMEOUTPUT_H
#define RUNTIMEOUTPUT_H

#include <QString>
#include <QStringView>

namespace ServerHost {

/** One classified line of the server runtime's stdout. */
struct RuntimeLine
{
    /** Line classification. */
    enum class Kind { Ready, Control, Error, Stopped, Other };

    Kind kind = Kind::Other;
    QString value; /**< Payload after the keyword (endpoint URL, pipe name, error text). */
};

/** Classifies a runtime stdout line (trailing CR stripped); unknown lines are Other with an empty value. */
RuntimeLine parseRuntimeLine(QStringView line);

/** Whether a runtime exit code (6..9) is permanent, so restarting cannot help. */
bool isPermanentExitCode(int code);

} // namespace ServerHost

#endif // RUNTIMEOUTPUT_H
