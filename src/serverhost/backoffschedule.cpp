#include "backoffschedule.h"

#include <iterator>

namespace ServerHost {

namespace {
/*!
 * \internal
 * \brief Restart delays in milliseconds; the last entry repeats indefinitely.
 */
constexpr int kDelaysMs[] = {1000, 2000, 5000, 10000, 30000, 60000};

/*!
 * \internal
 * \brief Uninterrupted running time after which the schedule restarts.
 */
constexpr qint64 kResetThresholdMs = 600000;
} // namespace

/*!
 * \brief Returns the delay for the next attempt and counts the attempt.
 */
int BackoffSchedule::nextDelayMs()
{
    const int count = int(std::size(kDelaysMs));
    const int index = m_attempts < count ? m_attempts : count - 1;
    ++m_attempts;
    return kDelaysMs[index];
}

/*!
 * \brief Clears the attempt counter and the running-since timestamp.
 */
void BackoffSchedule::reset()
{
    m_attempts = 0;
    m_runningSince = -1;
}

/*!
 * \brief Remembers when the supervised process became Running.
 */
void BackoffSchedule::noteRunningSince(qint64 msecsSinceEpoch)
{
    m_runningSince = msecsSinceEpoch;
}

/*!
 * \brief True once \a nowMsecs is at least 10 minutes after noteRunningSince().
 */
bool BackoffSchedule::shouldReset(qint64 nowMsecs) const
{
    return m_runningSince >= 0 && nowMsecs - m_runningSince >= kResetThresholdMs;
}

} // namespace ServerHost
