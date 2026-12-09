#ifndef BACKOFFSCHEDULE_H
#define BACKOFFSCHEDULE_H

#include <QtGlobal>

namespace ServerHost {

/** Restart delay schedule: 1 s, 2 s, 5 s, 10 s, 30 s, 60 s, then 60 s; resets after 10 min of uninterrupted running. */
class BackoffSchedule
{
public:
    /** Returns the delay for the next restart attempt and advances the schedule. */
    int nextDelayMs();

    /** Restarts the schedule from the first delay. */
    void reset();

    /** Number of delays handed out since the last reset. */
    int attempts() const { return m_attempts; }

    /** Records the time (ms since epoch) at which the process entered Running. */
    void noteRunningSince(qint64 msecsSinceEpoch);

    /** Whether the process has been running uninterrupted long enough to reset the schedule. */
    bool shouldReset(qint64 nowMsecs) const;

private:
    int m_attempts = 0;
    qint64 m_runningSince = -1;
};

} // namespace ServerHost

#endif // BACKOFFSCHEDULE_H
