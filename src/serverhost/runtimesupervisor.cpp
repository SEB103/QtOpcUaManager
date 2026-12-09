#include "runtimesupervisor.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMetaEnum>
#include <QSysInfo>

#include <algorithm>
#include <utility>

#include "jobobject.h"
#include "runtimeoutput.h"

namespace ServerHost {

namespace {

/*!
 * \internal
 * \brief Grace period between the STOP request and a hard kill (same as Server Studio).
 */
constexpr int kGracefulStopMs = 4000;

/*!
 * \internal
 * \brief Maximum number of runtime ERROR lines kept as the failure description.
 */
constexpr int kMaxErrorLines = 5;

/*!
 * \internal
 * \brief How long startCurrent() waits for a deploy lock held by an offline commit.
 */
constexpr int kStartupLockMs = 10000;

/*!
 * \internal
 * \brief Returns <slot>/logs.
 */
QString logDir(const QString &slotDir)
{
    return QDir(slotDir).filePath(QStringLiteral("logs"));
}

/*!
 * \internal
 * \brief Returns an ISO 8601 string for \a time, or a JSON null when it is not valid.
 */
QJsonValue isoOrNull(const QDateTime &time)
{
    return time.isValid() ? QJsonValue(time.toString(Qt::ISODateWithMs)) : QJsonValue(QJsonValue::Null);
}

} // namespace

/*!
 * \class ServerHost::RuntimeSupervisor
 * \internal
 * \brief Supervises one OpcUaServerRuntime process for the deployed project of a slot.
 *
 * State machine (all transitions run on the owning thread's event loop):
 *
 * - NoProject: the slot has no current deployment.
 * - Starting: the runtime was started and has not printed READY yet.
 * - Running: READY was seen. The first READY of a deployment marks it provenReady in
 *   state.json and starts the 10 minute uninterrupted-run clock of the backoff schedule.
 * - Backoff: a proven project exited unexpectedly with a crash or an exit code in 2..5;
 *   a single-shot timer relaunches it after the next backoff delay.
 * - Failed: no restart will be attempted (a permanent exit code 6..9 of a proven project,
 *   or a fresh project that failed with nothing to fall back to). restart() or deploy()
 *   leave it.
 * - Stopping: a graceful stop is under way (STOP on stdin, stdin closed, kill after 4 s);
 *   its continuation depends on why it was requested (stop, restart, deploy).
 * - Stopped: stop() completed.
 *
 * Unexpected exit of a fresh project (provenReady false, so it never reported READY, whatever
 * the exit code): the deployment failed. rollBackFailedDeploy() restores the previous
 * deployment, records a warning with the runtime's last ERROR lines (or "exit code N") and the
 * previous project is started; if there is none the state is Failed. That fallback launch
 * is never rolled back again, even if the previous project never ran: it follows the proven
 * policy (crash or 2..5 give Backoff, 6..9 Failed) until READY, restart() or the next deploy.
 *
 * A deploy() reports its outcome once through deployFinished(): when the new project reached
 * READY (ok), when the previous project reached READY after a rollback (fellBack) or as soon
 * as it is clear that nothing is running (Failed/Backoff after a rollback, no previous).
 *
 * Ownership: the supervisor owns the QProcess, the control socket and the logs; the runtime
 * child is also a member of a kill-on-close job so it dies with the host.
 */

/*!
 * \brief Creates the supervisor; nothing is started until startCurrent() or deploy().
 *
 * \param slotDir The host slot directory (current/, previous/, state.json, logs/).
 * \param runtimeExe Path of OpcUaServerRuntime.
 * \param pkiDir The independent server PKI directory passed as --pki.
 * \param parent The QObject parent.
 */
RuntimeSupervisor::RuntimeSupervisor(const QString &slotDir, const QString &runtimeExe,
                                     const QString &pkiDir, QObject *parent)
    : QObject(parent)
    , m_slotDir(slotDir)
    , m_runtimeExe(runtimeExe)
    , m_pkiDir(pkiDir)
    , m_process(new QProcess(this))
    , m_control(new QLocalSocket(this))
    , m_runtimeLog(QDir(logDir(slotDir)).filePath(QStringLiteral("runtime.log")))
    , m_hostLog(QDir(logDir(slotDir)).filePath(QStringLiteral("host.log")))
{
    // Merged channels: READY/ERROR lines and open62541's own log arrive ordered on one stream.
    m_process->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_process, &QProcess::readyReadStandardOutput, this, &RuntimeSupervisor::drainOutput);
    connect(m_process, &QProcess::finished, this, &RuntimeSupervisor::handleFinished);
    connect(m_process, &QProcess::errorOccurred, this, &RuntimeSupervisor::handleProcessError);
    connect(m_control, &QLocalSocket::readyRead, this, &RuntimeSupervisor::readControl);

    m_backoffTimer.setSingleShot(true);
    connect(&m_backoffTimer, &QTimer::timeout, this, &RuntimeSupervisor::launch);
    m_killTimer.setSingleShot(true);
    connect(&m_killTimer, &QTimer::timeout, this, [this] {
        logHostMessage(QStringLiteral("graceful stop timed out; killing the runtime"));
        m_process->kill();
    });
}

/*!
 * \brief Kills a runtime that is still running so that it cannot outlive the supervisor.
 */
RuntimeSupervisor::~RuntimeSupervisor()
{
    disconnect(m_process, nullptr, this, nullptr);
    if (m_process->state() != QProcess::NotRunning) {
        m_process->kill();
        m_process->waitForFinished(2000);
    }
}

/*!
 * \brief Returns the name of \a state ("NoProject", "Running", ...).
 *
 * \param state The state to name.
 */
QString RuntimeSupervisor::stateName(State state)
{
    return QString::fromLatin1(QMetaEnum::fromType<State>().valueToKey(static_cast<int>(state)));
}

/*!
 * \brief Returns the process id of the runtime, or 0 when none is running.
 */
qint64 RuntimeSupervisor::runtimePid() const
{
    return m_process->state() == QProcess::NotRunning ? 0 : m_process->processId();
}

/*!
 * \brief Replaces the backoff delays for tests; the last delay repeats, an empty list restores the schedule.
 *
 * \param delaysMs The delays in milliseconds.
 */
void RuntimeSupervisor::setBackoffDelaysForTest(const QList<int> &delaysMs)
{
    m_testDelaysMs = delaysMs;
}

/*!
 * \brief Appends a timestamped line to logs/host.log.
 *
 * \param message The message text.
 */
void RuntimeSupervisor::logHostMessage(const QString &message)
{
    const QString line = QStringLiteral("%1 %2\n")
                             .arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs), message);
    m_hostLog.append(line.toUtf8());
}

/*!
 * \brief Sets the state and always notifies observers.
 *
 * Notification is unconditional because project, warning and error text may have changed even
 * when the state value did not (for example Starting after a rollback).
 *
 * \param state The new state.
 */
void RuntimeSupervisor::setState(State state)
{
    m_state = state;
    emit statusChanged();
}

/*!
 * \brief Re-reads state.json into the cached slot state.
 */
void RuntimeSupervisor::refreshSlot()
{
    m_slot = loadSlotState(m_slotDir);
}

/*!
 * \brief Forgets everything that belongs to a single runtime run.
 */
void RuntimeSupervisor::clearRunData()
{
    m_pending.clear();
    m_controlBuffer.clear();
    m_errorLines.clear();
    m_endpointUrl.clear();
    m_sessions = 0;
    m_channels = 0;
    m_uptimeMs = 0;
    m_runningSince = -1;
}

/*!
 * \brief Repairs the slot and starts the current project, or enters NoProject.
 *
 * recoverSlot() runs first so that an interrupted deploy or rollback of a previous host run
 * is completed; a failed repair is logged and startup continues with the re-derived state.
 * The repair and the first read of state.json happen under the deploy lock: a CLI or Studio
 * that checked host.lock just before this host took it may still be committing offline, and
 * the host waits for that commit instead of repairing (and deleting staging) behind its back.
 * If the lock is not acquired within kStartupLockMs the repair is skipped and logged; the
 * host then starts whatever the slot currently holds.
 */
void RuntimeSupervisor::startCurrent()
{
    if (m_process->state() != QProcess::NotRunning)
        return;
    {
        const auto lock = lockDeploy(m_slotDir, kStartupLockMs);
        if (lock) {
            QString error;
            if (!recoverSlot(m_slotDir, &error))
                logHostMessage(QStringLiteral("slot recovery reported a problem: %1").arg(error));
        } else {
            logHostMessage(QStringLiteral("could not take the deploy lock; skipping the slot recovery"));
        }
        refreshSlot();
    }
    launch();
}

/*!
 * \brief Starts the runtime for the current deployment of the slot.
 *
 * The command line is the one Server Studio uses: --project <slot>/current/project.uaserver and
 * --pki <pki>; the port comes from the project. stdin stays open (the stop channel).
 */
void RuntimeSupervisor::launch()
{
    m_backoffTimer.stop();
    m_nextRestartAt = QDateTime();
    refreshSlot();
    if (!m_slot.current) {
        clearRunData();
        failPendingDeploy(QStringLiteral("no project is deployed"));
        setState(State::NoProject);
        return;
    }
    clearRunData();
    m_stopReason = StopReason::None;
    setState(State::Starting);

    const QStringList arguments{QStringLiteral("--project"), currentProjectFile(m_slotDir),
                                QStringLiteral("--pki"), m_pkiDir};
    logHostMessage(QStringLiteral("starting the runtime for project '%1'").arg(m_slot.current->name));
    m_process->start(m_runtimeExe, arguments, QIODevice::ReadWrite | QIODevice::Text);
    if (m_process->waitForStarted(5000)) {
        if (!attachKillOnCloseJob(*m_process))
            logHostMessage(QStringLiteral("could not attach the runtime to the kill-on-close job"));
    }
}

/*!
 * \brief Starts a graceful stop of the runtime and records why, so the exit handler can continue.
 *
 * \param reason What to do once the runtime has exited.
 */
void RuntimeSupervisor::requestStop(StopReason reason)
{
    if (m_stopReason != StopReason::None) {
        // A stop is already under way (STOP sent, stdin closed, kill timer armed): only the follow-up changes.
        m_stopReason = reason;
        return;
    }
    m_stopReason = reason;
    setState(State::Stopping);
    m_process->write("STOP\n");
    m_process->closeWriteChannel();
    m_killTimer.start(kGracefulStopMs);
}

/*!
 * \brief Stops the runtime gracefully and emits stopped() when it has exited.
 *
 * Without a running process (NoProject, Backoff, Failed) the state becomes Stopped at once. A
 * pending deploy that has not been committed yet is reported as failed.
 */
void RuntimeSupervisor::stop()
{
    m_backoffTimer.stop();
    m_nextRestartAt = QDateTime();
    if (m_process->state() == QProcess::NotRunning) {
        failPendingDeploy(QStringLiteral("the host is stopping"));
        setState(State::Stopped);
        emit stopped();
        return;
    }
    if (m_stopReason == StopReason::Stop)
        return;
    if (m_stopReason == StopReason::Deploy) {
        m_staged = StageResult();
        failPendingDeploy(QStringLiteral("the host is stopping"));
    }
    requestStop(StopReason::Stop);
}

/*!
 * \brief Clears the deploy warning in the slot and emits statusChanged().
 */
void RuntimeSupervisor::clearDeployWarning()
{
    ServerHost::clearWarning(m_slotDir);
    refreshSlot();
    emit statusChanged();
}

/*!
 * \brief Restarts the current project immediately and resets the backoff schedule.
 *
 * A fallback restored by a rollback that has not reported READY yet stays a fallback: a manual
 * restart must not make it eligible for another rollback, so it keeps the proven policy.
 */
void RuntimeSupervisor::restart()
{
    refreshSlot();
    m_launchIsFallback = m_launchIsFallback && m_slot.current && !m_slot.current->provenReady;
    m_backoff.reset();
    if (m_process->state() == QProcess::NotRunning) {
        launch();
        return;
    }
    if (m_stopReason == StopReason::None)
        requestStop(StopReason::Restart);
}

/*!
 * \brief Deploys \a staged: stops the runtime, swaps the directories and starts the new project.
 *
 * The directory swap happens only after the runtime has exited, so no process holds files
 * of current/. If commitStaged() reports failure the slot is re-derived with recoverSlot()
 * because the directories may nevertheless have been swapped (state.json not saved); the
 * deployment counts as committed when current/ now carries the staged project's name,
 * source and stage time. Otherwise the old project is started again and the deploy fails.
 * The outcome is reported once through deployFinished().
 *
 * \param staged A result of stageProject() or loadStaged().
 */
void RuntimeSupervisor::deploy(const StageResult &staged)
{
    if (!staged.ok) {
        emit deployFinished(false, false, staged.error.isEmpty() ? QStringLiteral("invalid staged deployment")
                                                                 : staged.error);
        return;
    }
    if (m_deployPending || m_stopReason == StopReason::Stop) {
        emit deployFinished(false, false,
                            m_deployPending ? QStringLiteral("another deploy is in progress")
                                            : QStringLiteral("the host is stopping"));
        return;
    }
    m_staged = staged;
    m_launchIsFallback = false;
    m_deployPending = true;
    m_deployFellBack = false;
    m_deployError.clear();
    m_backoffTimer.stop();
    if (m_process->state() == QProcess::NotRunning) {
        commitAndLaunch();
        return;
    }
    requestStop(StopReason::Deploy);
}

/*!
 * \brief Commits the staged deployment (no runtime is running) and launches the result.
 */
void RuntimeSupervisor::commitAndLaunch()
{
    const StageResult staged = std::exchange(m_staged, StageResult());
    QString error;
    const auto lock = lockDeploy(m_slotDir, 5000);
    bool committed = false;
    if (!lock) {
        error = QStringLiteral("could not take the deploy lock");
    } else {
        // The swap may have happened even though the state save failed: decided from the slot.
        committed = commitStagedOrRecover(m_slotDir, staged, &error);
        if (!committed)
            logHostMessage(QStringLiteral("commit failed: %1").arg(error));
    }
    if (!committed) {
        finishDeploy(false, false, error);
        launch(); // keep serving the old project (or NoProject)
        return;
    }
    m_backoff.reset();
    launch();
}

/*!
 * \brief Drains the runtime output: logs raw bytes and handles complete lines.
 */
void RuntimeSupervisor::drainOutput()
{
    const QByteArray data = m_process->readAllStandardOutput();
    if (data.isEmpty())
        return;
    m_runtimeLog.append(data);
    m_pending += data;
    qsizetype newline = m_pending.indexOf('\n');
    while (newline >= 0) {
        QString line = QString::fromUtf8(m_pending.left(newline));
        m_pending.remove(0, newline + 1);
        handleLine(line);
        newline = m_pending.indexOf('\n');
    }
}

/*!
 * \brief Reacts to one runtime output line (READY, CONTROL, ERROR).
 *
 * READY enters Running: the first one of a deployment is persisted with markProvenReady() and
 * a pending deploy completes. CONTROL connects the diagnostics pipe. ERROR lines are kept
 * (the last few) as the failure description.
 *
 * \param line The output line without its newline.
 */
void RuntimeSupervisor::handleLine(const QString &line)
{
    const RuntimeLine parsed = parseRuntimeLine(line);
    switch (parsed.kind) {
    case RuntimeLine::Kind::Ready: {
        if (m_state != State::Starting)
            break;
        m_endpointUrl = parsed.value;
        refreshSlot();
        if (m_slot.current && !m_slot.current->provenReady) {
            if (markProvenReady(m_slotDir))
                refreshSlot();
            else
                logHostMessage(QStringLiteral("could not persist provenReady"));
        }
        m_launchIsFallback = false;
        m_runningSince = QDateTime::currentMSecsSinceEpoch();
        m_backoff.noteRunningSince(m_runningSince);
        setState(State::Running);
        if (m_deployPending)
            finishDeploy(m_deployFellBack ? false : true, m_deployFellBack, m_deployFellBack ? m_deployError : QString());
        break;
    }
    case RuntimeLine::Kind::Control:
        connectControl(parsed.value);
        break;
    case RuntimeLine::Kind::Error:
        m_errorLines.append(parsed.value);
        while (m_errorLines.size() > kMaxErrorLines)
            m_errorLines.removeFirst();
        break;
    default:
        break;
    }
}

/*!
 * \brief Handles the end of the runtime process.
 *
 * \param exitCode The process exit code.
 * \param exitStatus Whether it exited normally or crashed.
 */
void RuntimeSupervisor::handleFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    handleExit(exitStatus == QProcess::CrashExit ? -1 : exitCode);
}

/*!
 * \brief Treats a failure to start the runtime like an immediate crash.
 *
 * \param error The process error.
 */
void RuntimeSupervisor::handleProcessError(QProcess::ProcessError error)
{
    if (error != QProcess::FailedToStart)
        return;
    m_errorLines.append(QStringLiteral("failed to start %1").arg(m_runtimeExe));
    handleExit(-1);
}

/*!
 * \brief Common exit path: flushes output, closes the control pipe and dispatches by cause.
 *
 * \param code The exit code, or -1 for a crash.
 */
void RuntimeSupervisor::handleExit(int code)
{
    drainOutput();
    if (!m_pending.isEmpty()) {
        handleLine(QString::fromUtf8(m_pending));
        m_pending.clear();
    }
    m_killTimer.stop();
    if (m_control->state() != QLocalSocket::UnconnectedState)
        m_control->abort();
    m_sessions = 0;
    m_channels = 0;
    m_uptimeMs = 0;
    m_endpointUrl.clear();

    const StopReason reason = std::exchange(m_stopReason, StopReason::None);
    switch (reason) {
    case StopReason::Stop:
        failPendingDeploy(QStringLiteral("the host is stopping"));
        setState(State::Stopped);
        emit stopped();
        return;
    case StopReason::Restart:
        launch();
        return;
    case StopReason::Deploy:
        commitAndLaunch();
        return;
    case StopReason::None:
        handleUnexpectedExit(code);
        return;
    }
}

/*!
 * \brief Applies the restart policy to an exit that nobody asked for.
 *
 * Fresh deployment (never READY): roll back to the previous deployment with the collected ERROR
 * lines as the reason and start it; Failed if there is no previous one or the rollback fails.
 * Proven deployment: exit codes 6..9 give Failed (no retry), anything else Backoff.
 *
 * \param code The exit code, or -1 for a crash.
 */
void RuntimeSupervisor::handleUnexpectedExit(int code)
{
    const QString reason = m_errorLines.isEmpty() ? QStringLiteral("exit code %1").arg(code)
                                                  : m_errorLines.join(QLatin1Char('\n'));
    m_lastError = reason;
    logHostMessage(QStringLiteral("runtime exited unexpectedly: %1").arg(reason));
    refreshSlot();
    if (!m_slot.current) {
        setState(State::Failed);
        failPendingDeploy(reason);
        return;
    }

    // A fallback launched by a rollback is never rolled back again: it follows the proven policy.
    if (!m_slot.current->provenReady && !m_launchIsFallback) {
        QString rollbackError;
        const auto lock = lockDeploy(m_slotDir, 5000);
        if (lock && rollBackFailedDeploy(m_slotDir, reason, &rollbackError)) {
            if (m_deployPending) {
                m_deployFellBack = true;
                m_deployError = reason;
            }
            m_backoff.reset();
            m_launchIsFallback = true;
            launch(); // the previous project, marked with the warning
            return;
        }
        logHostMessage(QStringLiteral("no rollback: %1").arg(lock ? rollbackError
                                                                  : QStringLiteral("deploy lock busy")));
        setState(State::Failed);
        if (m_deployPending)
            finishDeploy(false, m_deployFellBack, m_deployFellBack ? m_deployError : reason);
        return;
    }

    if (isPermanentExitCode(code)) {
        m_lastError = QStringLiteral("%1 (the project ran before; a product update may have changed "
                                     "how projects are validated)").arg(reason);
        setState(State::Failed);
        if (m_deployPending)
            finishDeploy(false, m_deployFellBack, m_deployFellBack ? m_deployError : m_lastError);
        return;
    }
    scheduleRestart();
}

/*!
 * \brief Enters Backoff and arms the restart timer with the next delay.
 */
void RuntimeSupervisor::scheduleRestart()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_backoff.shouldReset(now))
        m_backoff.reset();
    int delay = m_backoff.nextDelayMs();
    if (!m_testDelaysMs.isEmpty()) {
        const int index = std::min<int>(m_backoff.attempts() - 1, int(m_testDelaysMs.size()) - 1);
        delay = m_testDelaysMs.at(std::max(index, 0));
    }
    ++m_restartCount;
    m_nextRestartAt = QDateTime::currentDateTime().addMSecs(delay);
    setState(State::Backoff);
    m_backoffTimer.start(delay);
    if (m_deployPending)
        finishDeploy(false, m_deployFellBack, m_deployFellBack ? m_deployError : m_lastError);
}

/*!
 * \brief Reports the outcome of the pending deploy once.
 *
 * \param ok Whether the new project is running.
 * \param fellBack Whether the previous project was restored.
 * \param error Failure description; empty on success.
 */
void RuntimeSupervisor::finishDeploy(bool ok, bool fellBack, const QString &error)
{
    if (!m_deployPending)
        return;
    m_deployPending = false;
    m_deployFellBack = false;
    m_deployError.clear();
    emit deployFinished(ok, fellBack, error);
}

/*!
 * \brief Reports a pending deploy as failed without a fallback (used when the host stops).
 *
 * \param error The failure description.
 */
void RuntimeSupervisor::failPendingDeploy(const QString &error)
{
    finishDeploy(false, false, error);
}

/*!
 * \brief Connects the diagnostics socket to the runtime's control pipe \a pipeName.
 *
 * \param pipeName The pipe name from the CONTROL line.
 */
void RuntimeSupervisor::connectControl(const QString &pipeName)
{
    if (pipeName.isEmpty())
        return;
    if (m_control->state() != QLocalSocket::UnconnectedState)
        m_control->abort();
    m_controlBuffer.clear();
    m_control->connectToServer(pipeName);
}

/*!
 * \brief Parses diagnostics JSON lines from the control pipe and forwards them.
 */
void RuntimeSupervisor::readControl()
{
    m_controlBuffer += m_control->readAll();
    qsizetype newline = m_controlBuffer.indexOf('\n');
    while (newline >= 0) {
        const QByteArray line = m_controlBuffer.left(newline);
        m_controlBuffer.remove(0, newline + 1);
        const QJsonObject object = QJsonDocument::fromJson(line).object();
        if (object.value(QStringLiteral("type")).toString() == QLatin1String("diagnostics")) {
            m_sessions = object.value(QStringLiteral("sessions")).toInt();
            m_channels = object.value(QStringLiteral("channels")).toInt();
            m_uptimeMs = static_cast<qint64>(object.value(QStringLiteral("uptimeMs")).toDouble());
            emit diagnosticsReceived(object);
        }
        newline = m_controlBuffer.indexOf('\n');
    }
}

/*!
 * \brief Builds the status object owned by the supervisor.
 *
 * hostState is the state name; project, warning and nextRestartAt are JSON null when absent;
 * endpoints holds the runtime's READY URL and opc.tcp://<computer name>:<port> while Running;
 * sessions, channels and uptimeMs come from the last diagnostics line (uptimeMs falls back to
 * the supervisor's own clock before the first line arrives).
 */
QJsonObject RuntimeSupervisor::status() const
{
    QJsonObject object;
    object.insert(QStringLiteral("hostState"), stateName(m_state));

    QJsonValue project = QJsonValue::Null;
    if (m_slot.current) {
        const DeployedProject &p = *m_slot.current;
        project = QJsonObject{{QStringLiteral("name"), p.name},
                              {QStringLiteral("sourcePath"), p.sourcePath},
                              {QStringLiteral("deployedAt"), isoOrNull(p.deployedAt)},
                              {QStringLiteral("port"), int(p.port)},
                              {QStringLiteral("isTwin"), p.isTwin}};
    }
    object.insert(QStringLiteral("project"), project);

    QJsonArray endpoints;
    if (m_state == State::Running && !m_endpointUrl.isEmpty() && m_slot.current) {
        endpoints.append(m_endpointUrl);
        endpoints.append(QStringLiteral("opc.tcp://%1:%2")
                             .arg(QSysInfo::machineHostName()).arg(m_slot.current->port));
    }
    object.insert(QStringLiteral("endpoints"), endpoints);

    qint64 uptime = m_uptimeMs;
    if (m_state == State::Running && uptime == 0 && m_runningSince >= 0)
        uptime = QDateTime::currentMSecsSinceEpoch() - m_runningSince;
    object.insert(QStringLiteral("sessions"), m_sessions);
    object.insert(QStringLiteral("channels"), m_channels);
    object.insert(QStringLiteral("uptimeMs"), double(uptime));
    object.insert(QStringLiteral("restartCount"), m_restartCount);
    object.insert(QStringLiteral("nextRestartAt"),
                  m_state == State::Backoff ? isoOrNull(m_nextRestartAt) : QJsonValue(QJsonValue::Null));
    object.insert(QStringLiteral("lastError"), m_lastError);

    QJsonValue warning = QJsonValue::Null;
    if (m_slot.warning) {
        const DeployWarning &w = *m_slot.warning;
        warning = QJsonObject{{QStringLiteral("failedProject"), w.failedProject},
                              {QStringLiteral("sourcePath"), w.sourcePath},
                              {QStringLiteral("error"), w.error},
                              {QStringLiteral("at"), isoOrNull(w.at)}};
    }
    object.insert(QStringLiteral("warning"), warning);
    object.insert(QStringLiteral("slotDir"), m_slotDir);
    object.insert(QStringLiteral("logDir"), logDir(m_slotDir));
    return object;
}

} // namespace ServerHost
