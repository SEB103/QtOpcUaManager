#include "hostlaunch.h"

#include <QFileInfo>
#include <QProcess>

#ifdef Q_OS_WIN
#  include <windows.h>

#  include <algorithm>
#  include <vector>
#endif

namespace ServerHost {

namespace {

#ifdef Q_OS_WIN
/*!
 * \internal
 * \brief Process attribute list that restricts handle inheritance to a fixed set of handles.
 *
 * The list and the handle array it points to must stay alive until CreateProcess() returned.
 */
class InheritOnly
{
public:
    InheritOnly() = default;
    InheritOnly(const InheritOnly &) = delete;
    InheritOnly &operator=(const InheritOnly &) = delete;

    /*!
     * \internal
     * \brief Deletes the attribute list if it was initialized.
     */
    ~InheritOnly()
    {
        if (m_initialized)
            DeleteProcThreadAttributeList(list());
    }

    /*!
     * \internal
     * \brief Builds the list for \a handles; false if the system refused it.
     *
     * \param handles The inheritable handles the child may receive.
     */
    bool init(const std::vector<HANDLE> &handles)
    {
        m_handles = handles;
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (size == 0)
            return false;
        m_buffer.assign(size, 0);
        if (!InitializeProcThreadAttributeList(list(), 1, 0, &size))
            return false;
        m_initialized = true;
        return UpdateProcThreadAttribute(list(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, m_handles.data(),
                                         m_handles.size() * sizeof(HANDLE), nullptr, nullptr);
    }

    /*!
     * \internal
     * \brief Returns the attribute list.
     */
    LPPROC_THREAD_ATTRIBUTE_LIST list()
    {
        return reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(m_buffer.data());
    }

private:
    std::vector<HANDLE> m_handles;
    std::vector<unsigned char> m_buffer;
    bool m_initialized = false;
};
#endif

/*!
 * \internal
 * \brief Starts \a exe detached once; see startDetachedHost().
 *
 * Qt's startDetached() passes bInheritHandles=TRUE, so the child would inherit every
 * inheritable handle of the caller, including stdout and stderr inherited from a shell that
 * captures them. The arguments modifier keeps inheritance on only for the three null-device
 * handles Qt opened for the redirection (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). If that list
 * cannot be built, inheritance is switched off completely and the child gets no std handles.
 *
 * \param exe The host executable.
 * \param arguments The command line arguments.
 * \param breakaway Whether to ask for CREATE_BREAKAWAY_FROM_JOB (Windows).
 * \param pid Receives the process id; may be null.
 * \param error Receives the failure text.
 */
bool startOnce(const QString &exe, const QStringList &arguments, bool breakaway, qint64 *pid,
               QString *error)
{
    QProcess process;
    process.setProgram(exe);
    process.setArguments(arguments);
    process.setWorkingDirectory(QFileInfo(exe).absolutePath());
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    InheritOnly inherit;
    STARTUPINFOEXW extended{};
    process.setCreateProcessArgumentsModifier([&](QProcess::CreateProcessArguments *args) {
        // DETACHED_PROCESS supersedes CREATE_NO_WINDOW; neither matters for the GUI-subsystem host.
        args->flags &= ~DWORD(CREATE_NO_WINDOW);
        args->flags |= DETACHED_PROCESS;
        if (breakaway)
            args->flags |= CREATE_BREAKAWAY_FROM_JOB;

        STARTUPINFOW *startup = args->startupInfo;
        std::vector<HANDLE> handles;
        for (HANDLE handle : {startup->hStdInput, startup->hStdOutput, startup->hStdError}) {
            if (handle && handle != INVALID_HANDLE_VALUE
                && std::find(handles.cbegin(), handles.cend(), handle) == handles.cend())
                handles.push_back(handle);
        }
        if (!handles.empty() && inherit.init(handles)) {
            extended.StartupInfo = *startup;
            extended.StartupInfo.cb = sizeof(STARTUPINFOEXW);
            extended.lpAttributeList = inherit.list();
            args->startupInfo = &extended.StartupInfo;
            args->flags |= EXTENDED_STARTUPINFO_PRESENT;
            args->inheritHandles = true;
        } else {
            args->inheritHandles = false;
            startup->dwFlags &= ~DWORD(STARTF_USESTDHANDLES);
            startup->hStdInput = nullptr;
            startup->hStdOutput = nullptr;
            startup->hStdError = nullptr;
        }
    });
#else
    Q_UNUSED(breakaway)
#endif
    if (process.startDetached(pid))
        return true;
    *error = process.errorString();
    return false;
}

} // namespace

/*!
 * \brief Starts the server host detached without passing the caller's handles on.
 *
 * On Windows the host first tries to leave the caller's job (CREATE_BREAKAWAY_FROM_JOB), so a
 * kill-on-close job of a terminal or build tool does not end it. A job that forbids breakaway
 * makes CreateProcess fail with access denied; the start is then repeated without the flag.
 *
 * \param exe The host executable.
 * \param arguments The command line arguments.
 * \param pid Receives the process id on success; may be null.
 * \param error Receives the failure text.
 * \return True if the host process was started.
 */
bool startDetachedHost(const QString &exe, const QStringList &arguments, qint64 *pid, QString *error)
{
#ifdef Q_OS_WIN
    QString breakawayError;
    if (startOnce(exe, arguments, true, pid, &breakawayError))
        return true;
#endif
    return startOnce(exe, arguments, false, pid, error);
}

} // namespace ServerHost
