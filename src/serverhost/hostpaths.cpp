#include "hostpaths.h"

#include "core/apppaths.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUuid>

#ifdef Q_OS_WIN
#  include <windows.h>
#  include <sddl.h>
#endif

namespace ServerHost {

namespace {

/*!
 * \internal
 * \brief Returns the string identifying the current user.
 *
 * On Windows this is the SID string of the process token user; if it cannot be
 * obtained, or on other platforms, the USER/USERNAME environment value is used.
 */
QString currentUserIdentity()
{
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        QByteArray buffer(int(size), 0);
        QString sidString;
        if (size > 0
            && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
            const auto *user = reinterpret_cast<const TOKEN_USER *>(buffer.constData());
            LPWSTR raw = nullptr;
            if (ConvertSidToStringSidW(user->User.Sid, &raw)) {
                sidString = QString::fromWCharArray(raw);
                LocalFree(raw);
            }
        }
        CloseHandle(token);
        if (!sidString.isEmpty())
            return sidString;
    }
    return qEnvironmentVariable("USERNAME");
#else
    return qEnvironmentVariable("USER");
#endif
}

/*!
 * \internal
 * \brief Resolves an executable: environment override first, then a sibling of the application.
 *
 * Returns an empty string when the chosen candidate does not exist.
 */
QString resolveExecutable(const char *envName, const QString &fileName)
{
    const QString override = qEnvironmentVariable(envName);
    if (!override.isEmpty())
        return QFileInfo::exists(override) ? override : QString();
    const QString sibling = QDir(QCoreApplication::applicationDirPath()).filePath(fileName);
    return QFileInfo::exists(sibling) ? sibling : QString();
}

/*!
 * \internal
 * \brief Recursively copies \a source into \a target; returns false on the first failure.
 *
 * \param source The existing directory.
 * \param target The directory to create and fill.
 */
bool copyRecursively(const QString &source, const QString &target)
{
    if (!QDir().mkpath(target))
        return false;
    QDirIterator it(source, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden,
                    QDirIterator::NoIteratorFlags);
    while (it.hasNext()) {
        it.next();
        const QFileInfo info = it.fileInfo();
        const QString dest = QDir(target).filePath(info.fileName());
        if (info.isDir()) {
            if (!copyRecursively(info.absoluteFilePath(), dest))
                return false;
        } else if (!QFile::copy(info.absoluteFilePath(), dest)) {
            return false;
        }
    }
    return true;
}

} // namespace

/*!
 * \brief Returns the host slot directory (env override or localDataDir()/server-host).
 */
QString slotDir()
{
    const QString override = qEnvironmentVariable("OPCUAMANAGER_HOST_DIR");
    if (!override.isEmpty())
        return override;
    return QDir(AppPaths::instance().localDataDir()).filePath(QStringLiteral("server-host"));
}

/*!
 * \brief Returns the server PKI directory kept apart from the client PKI.
 */
QString serverPkiDir()
{
    const QString override = qEnvironmentVariable("OPCUAMANAGER_SERVER_PKI_DIR");
    if (!override.isEmpty())
        return override;
    return QDir(AppPaths::instance().localDataDir()).filePath(QStringLiteral("pki-server"));
}

/*!
 * \brief Copies the pre-existing per-user server PKI into the portable data folder.
 *
 * Only acts in portable mode, where serverPkiDir() moved under the application
 * directory, and only for the default location (an OPCUAMANAGER_SERVER_PKI_DIR
 * override is left alone). Copies only when the target is missing and never
 * deletes the source. The copy goes into a temporary sibling that is renamed to
 * the target at the end, so an interrupted or failed copy never leaves a partial
 * PKI under the target name; the temporary directory is removed on failure.
 * Returns true if a copy was made.
 */
bool migrateLegacyServerPki()
{
    if (!AppPaths::instance().isPortable() || qEnvironmentVariableIsSet("OPCUAMANAGER_SERVER_PKI_DIR"))
        return false;
    const QString target = serverPkiDir();
    if (QFileInfo::exists(target))
        return false;
    const QString legacy = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                               .filePath(QStringLiteral("pki-server"));
    if (!QFileInfo(legacy).isDir())
        return false;
    const QString temporary = QStringLiteral("%1.tmp-%2")
                                  .arg(target, QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!copyRecursively(legacy, temporary) || !QDir().rename(temporary, target)) {
        QDir(temporary).removeRecursively();
        return false;
    }
    return true;
}

/*!
 * \brief Returns the per-user control pipe name.
 *
 * The suffix is the first 12 lowercase hex characters of SHA-256 over the user
 * identity, so each Windows user gets a distinct host pipe.
 */
QString controlPipeName()
{
    const QString override = qEnvironmentVariable("OPCUAMANAGER_HOST_PIPE");
    if (!override.isEmpty())
        return override;
    const QByteArray hash = QCryptographicHash::hash(currentUserIdentity().toUtf8(),
                                                     QCryptographicHash::Sha256).toHex();
    return QStringLiteral("opcuamanager-host-") + QString::fromLatin1(hash.left(12));
}

/*!
 * \brief Returns the name of the per-user single-instance mutex of the host.
 *
 * Derived from controlPipeName(), so the default is Local\\opcuamanager-host-<12 hex> and a
 * pipe override (OPCUAMANAGER_HOST_PIPE or --pipe) gives each test host its own mutex.
 * Backslashes are not allowed after the namespace prefix and are replaced.
 */
QString hostInstanceMutexName()
{
    QString name = controlPipeName();
    name.replace(QLatin1Char('\\'), QLatin1Char('_'));
    return QStringLiteral("Local\\") + name;
}

/*!
 * \brief Resolves OpcUaServerHost.exe (OPCUAMANAGER_HOST_PATH or sibling).
 */
QString hostExecutablePath()
{
    return resolveExecutable("OPCUAMANAGER_HOST_PATH", QStringLiteral("OpcUaServerHost.exe"));
}

/*!
 * \brief Resolves OpcUaServerRuntime.exe (OPCUAMANAGER_RUNTIME_PATH or sibling).
 */
QString runtimeExecutablePath()
{
    return resolveExecutable("OPCUAMANAGER_RUNTIME_PATH", QStringLiteral("OpcUaServerRuntime.exe"));
}

} // namespace ServerHost
