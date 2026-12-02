#ifndef CANCELREGISTRY_H
#define CANCELREGISTRY_H

#include <functional>

class QObject;

/**
 * Routes a console interrupt (Ctrl+C), which arrives on another thread, to
 * the operation that is running. Thread-safe.
 */
namespace CancelRegistry {

/** Makes \a cancel, run in the thread of \a context, the target of requestCancel(). */
void setTarget(QObject *context, std::function<void()> cancel);

/** Removes the target; once it returns, no further cancel is posted to it. */
void clearTarget();

/**
 * Posts the target's cancel function to its thread and returns true; returns
 * false when no target is set or a cancel was already requested, so that the
 * caller lets the default handling end the process.
 */
bool requestCancel();

} // namespace CancelRegistry

#endif // CANCELREGISTRY_H
