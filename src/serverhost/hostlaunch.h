#ifndef HOSTLAUNCH_H
#define HOSTLAUNCH_H

#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace ServerHost {

/**
 * Starts the server host \a exe with \a arguments as a detached background process.
 *
 * The child gets the null device as stdin, stdout and stderr and inherits no other handle of
 * the caller, so a caller whose output is captured (for example by a shell) is not held open
 * by the host. The working directory is the directory of \a exe. On Windows the child leaves
 * the caller's job when the job allows it. Returns false and fills \a error on failure; \a pid
 * receives the process id on success and may be null.
 */
bool startDetachedHost(const QString &exe, const QStringList &arguments, qint64 *pid, QString *error);

} // namespace ServerHost

#endif // HOSTLAUNCH_H
