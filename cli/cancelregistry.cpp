#include "cancelregistry.h"

#include <QMetaObject>
#include <QMutex>
#include <QObject>

/*!
    \namespace CancelRegistry
    \inmodule OpcUaManager
    \brief Routes a console interrupt to the operation that is running.

    The console control handler of Windows (and a signal handler elsewhere)
    runs on a thread of its own. The registry keeps the target under a mutex:
    requestCancel() posts the cancel function to the target's thread while it
    holds the mutex, and clearTarget() takes the same mutex, so no cancel is
    posted to an object after its owner cleared it. Events already posted to
    an object that is then destroyed are discarded by Qt.

    Only the first request of a run is handled. A second Ctrl+C, or one while
    no operation runs (for example during a long diff), is reported as
    unhandled so the default handling ends the process.
*/

namespace {

QMutex g_mutex;                     //!< Guards every member below.
QObject *g_context = nullptr;       //!< Object whose thread runs the cancel function.
std::function<void()> g_cancel;     //!< Cancel function of the running operation.
bool g_requested = false;           //!< Whether a cancel was already posted.

} // namespace

/*!
    \brief Makes \a cancel, run in the thread of \a context, the target of requestCancel().
    \param context Object living in the thread that runs \a cancel; it must
           outlive the target, i.e. clearTarget() is called before it is destroyed.
    \param cancel Function that cancels the running operation.
*/
void CancelRegistry::setTarget(QObject *context, std::function<void()> cancel)
{
    QMutexLocker locker(&g_mutex);
    g_context = context;
    g_cancel = std::move(cancel);
    g_requested = false;
}

/*!
    \brief Removes the target; once it returns, no further cancel is posted to it.
*/
void CancelRegistry::clearTarget()
{
    QMutexLocker locker(&g_mutex);
    g_context = nullptr;
    g_cancel = nullptr;
    g_requested = false;
}

/*!
    \brief Posts the target's cancel function to its thread.
    \return Whether the request was handled: false without a target or when
            a cancel was already requested.
*/
bool CancelRegistry::requestCancel()
{
    QMutexLocker locker(&g_mutex);
    if (!g_context || !g_cancel || g_requested)
        return false;
    g_requested = true;
    QMetaObject::invokeMethod(g_context, g_cancel, Qt::QueuedConnection);
    return true;
}
