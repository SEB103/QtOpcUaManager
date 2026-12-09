#include "jobobject.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace ServerHost {

#ifdef Q_OS_WIN
namespace {

/*!
 * \internal
 * \brief Returns the process-wide kill-on-close job, creating it on first use; null if creation failed.
 *
 * The handle is intentionally never closed: it lives as long as the host process, and when the
 * host dies (even by TerminateProcess) the system closes it, which kills every member process.
 */
HANDLE killOnCloseJob()
{
    static const HANDLE job = [] {
        HANDLE handle = CreateJobObjectW(nullptr, nullptr);
        if (!handle)
            return HANDLE(nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(handle, JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            CloseHandle(handle);
            return HANDLE(nullptr);
        }
        return handle;
    }();
    return job;
}

} // namespace
#endif

/*!
 * \brief Assigns \a process to the kill-on-close job.
 *
 * On Windows the child is opened by its process id and assigned to one job shared by all
 * supervised runtimes of this host process, so a killed host cannot leave a runtime behind
 * holding the endpoint port. Elsewhere the function does nothing and returns true.
 *
 * \param process A QProcess that has been started.
 */
bool attachKillOnCloseJob(QProcess &process)
{
#ifdef Q_OS_WIN
    const HANDLE job = killOnCloseJob();
    const qint64 pid = process.processId();
    if (!job || pid <= 0)
        return false;
    const HANDLE child = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!child)
        return false;
    const bool ok = AssignProcessToJobObject(job, child) != 0;
    CloseHandle(child);
    return ok;
#else
    Q_UNUSED(process);
    return true;
#endif
}

} // namespace ServerHost
