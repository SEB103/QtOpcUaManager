#ifndef AUTOSTART_H
#define AUTOSTART_H

#include <QString>

namespace ServerHost {

/** Registry key holding the Run values: OPCUAMANAGER_AUTOSTART_KEY, else HKCU\...\CurrentVersion\Run. */
QString runKeyPath();

/** State of the per-user autostart registration. */
struct AutostartInfo
{
    /** True when the Run value exists. */
    bool enabled = false;
    /** Executable path parsed from the registered value (empty when not enabled). */
    QString path;
    /** True when the registered executable exists and equals the expected host executable. */
    bool matches = false;
};

/** Reads the registration and compares the registered path with expectedHostExe. */
AutostartInfo autostartInfo(const QString &expectedHostExe);

/** Registers (enabled) or removes the per-user autostart; on failure returns false and fills *error. */
bool setAutostart(bool enabled, const QString &hostExe, QString *error);

} // namespace ServerHost

#endif // AUTOSTART_H
