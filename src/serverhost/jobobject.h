#ifndef JOBOBJECT_H
#define JOBOBJECT_H

#include <QProcess>

namespace ServerHost {

/** Places a started \a process into a process-wide Windows job that kills its members when the host dies; no-op returning true elsewhere. */
bool attachKillOnCloseJob(QProcess &process);

} // namespace ServerHost

#endif // JOBOBJECT_H
