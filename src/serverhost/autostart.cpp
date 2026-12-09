#include "serverhost/autostart.h"

#include <QDir>
#include <QFileInfo>
#include <QSettings>

namespace ServerHost {

namespace {

/*!
 * \internal
 * \brief Name of the Run value that registers the host.
 */
QString valueName()
{
    return QStringLiteral("OpcUaManagerServerHost");
}

/*!
 * \internal
 * \brief Extracts the executable path from a Run value.
 *
 * The expected form is "<path>" --autostart. An unquoted value is tolerated
 * defensively: the path then extends to the first space or the whole string.
 *
 * \param value The raw Run value.
 * \return The executable path, or an empty string if none can be parsed.
 */
QString parseExePath(const QString &value)
{
    const QString v = value.trimmed();
    if (v.startsWith(QLatin1Char('"'))) {
        const int end = v.indexOf(QLatin1Char('"'), 1);
        return end < 0 ? v.mid(1) : v.mid(1, end - 1);
    }
    const int space = v.indexOf(QLatin1Char(' '));
    return space < 0 ? v : v.left(space);
}

/*!
 * \internal
 * \brief Normalizes a path for case-insensitive comparison.
 *
 * \param path The path to normalize.
 * \return The cleaned path with forward slashes, lower-cased.
 */
QString normalized(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toLower();
}

} // namespace

/*!
 * Returns the registry key path used for the Run values. The
 * OPCUAMANAGER_AUTOSTART_KEY environment variable overrides the per-user
 * Run key and is the test seam that keeps tests off the real key.
 */
QString runKeyPath()
{
    const QString override = qEnvironmentVariable("OPCUAMANAGER_AUTOSTART_KEY");
    if (!override.isEmpty())
        return override;
    return QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run");
}

/*!
 * Reads the Run value and compares the registered executable with
 * \a expectedHostExe (file must exist; compared case-insensitively after
 * path cleaning).
 *
 * \param expectedHostExe The host executable that is expected to be registered.
 * \return The registration state.
 */
AutostartInfo autostartInfo(const QString &expectedHostExe)
{
    AutostartInfo info;
    QSettings settings(runKeyPath(), QSettings::NativeFormat);
    if (!settings.contains(valueName()))
        return info;

    info.enabled = true;
    info.path = QDir::toNativeSeparators(parseExePath(settings.value(valueName()).toString()));
    info.matches = !info.path.isEmpty()
        && QFileInfo::exists(info.path)
        && normalized(info.path) == normalized(expectedHostExe);
    return info;
}

/*!
 * Writes or removes the Run value. The value is
 * "<native path>" --autostart. Removing an absent value succeeds.
 *
 * \param enabled True to register, false to remove.
 * \param hostExe The host executable to register (ignored when disabling).
 * \param error Receives a description on failure; may be null.
 * \return True on success.
 */
bool setAutostart(bool enabled, const QString &hostExe, QString *error)
{
    QSettings settings(runKeyPath(), QSettings::NativeFormat);
    if (enabled) {
        settings.setValue(valueName(),
                          QLatin1Char('"') + QDir::toNativeSeparators(hostExe)
                              + QStringLiteral("\" --autostart"));
    } else {
        settings.remove(valueName());
    }
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        if (error)
            *error = QStringLiteral("Cannot update the autostart registration (%1).").arg(runKeyPath());
        return false;
    }
    return true;
}

} // namespace ServerHost
