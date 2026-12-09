#ifndef HOSTPATHS_H
#define HOSTPATHS_H

#include <QString>

namespace ServerHost {

/** Host slot directory: OPCUAMANAGER_HOST_DIR, else localDataDir()/server-host. */
QString slotDir();

/** Independent server PKI directory: OPCUAMANAGER_SERVER_PKI_DIR, else localDataDir()/pki-server. */
QString serverPkiDir();

/** Portable mode only: copies the legacy AppLocalData pki-server when the target is missing; true if copied. */
bool migrateLegacyServerPki();

/** Per-user control pipe name: OPCUAMANAGER_HOST_PIPE, else opcuamanager-host-<12 hex of SHA-256 of the user SID>. */
QString controlPipeName();

/** Path of OpcUaServerHost.exe (OPCUAMANAGER_HOST_PATH override or sibling of the application); empty if missing. */
QString hostExecutablePath();

/** Path of OpcUaServerRuntime.exe (OPCUAMANAGER_RUNTIME_PATH override or sibling of the application); empty if missing. */
QString runtimeExecutablePath();

} // namespace ServerHost

#endif // HOSTPATHS_H
