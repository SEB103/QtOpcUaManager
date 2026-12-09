#ifndef RUNTIMESUPERVISOR_H
#define RUNTIMESUPERVISOR_H

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "backoffschedule.h"
#include "hostslot.h"
#include "hoststate.h"
#include "rotatinglog.h"

class QLocalSocket;

namespace ServerHost {

/** Runs the deployed project in an OpcUaServerRuntime child process and restarts, rolls back or gives up according to the host restart policy. */
class RuntimeSupervisor : public QObject
{
    Q_OBJECT

public:
    /** Supervisor lifecycle state. */
    enum class State { NoProject, Starting, Running, Backoff, Failed, Stopping, Stopped };
    Q_ENUM(State)

    /** Supervises the slot in \a slotDir with the runtime \a runtimeExe and the server PKI \a pkiDir. */
    RuntimeSupervisor(const QString &slotDir, const QString &runtimeExe, const QString &pkiDir,
                      QObject *parent = nullptr);

    /** Kills a still running runtime. */
    ~RuntimeSupervisor() override;

    /** Repairs the slot (recoverSlot) and starts the current project, or enters NoProject. */
    void startCurrent();

    /** Stops the runtime, commits \a staged as the current project and starts it; reports the outcome via deployFinished(). */
    void deploy(const StageResult &staged);

    /** Restarts the current project at once, resetting the backoff schedule. */
    void restart();

    /** Removes the recorded deploy warning from the slot and publishes the changed status. */
    void clearDeployWarning();

    /** Stops the runtime gracefully (STOP, 4 s, kill) and emits stopped(). */
    void stop();

    /** Current lifecycle state. */
    State state() const { return m_state; }

    /** Status object: hostState, project, endpoints, sessions, channels, uptimeMs, restartCount, nextRestartAt, lastError, warning, slotDir, logDir. */
    QJsonObject status() const;

    /** Replaces the backoff delays (the last one repeats); an empty list restores the real schedule. */
    void setBackoffDelaysForTest(const QList<int> &delaysMs);

    /** Appends a timestamped line to logs/host.log (shared with the supervisor's own messages). */
    void logHostMessage(const QString &message);

    /** Process id of the running runtime, 0 when none runs. */
    qint64 runtimePid() const;

    /** Returns the name of \a state as used in the status object. */
    static QString stateName(State state);

signals:
    /** The status object changed (state, warning, restart bookkeeping). */
    void statusChanged();

    /** A diagnostics line (type "diagnostics") arrived on the runtime's control pipe. */
    void diagnosticsReceived(const QJsonObject &diagnostics);

    /** A deploy() finished: \a ok when the new project is running, \a fellBack when the previous project was restored, \a error otherwise describes the failure. */
    void deployFinished(bool ok, bool fellBack, const QString &error);

    /** stop() completed and no runtime is running. */
    void stopped();

private:
    enum class StopReason { None, Stop, Restart, Deploy };

    void launch();
    void requestStop(StopReason reason);
    void setState(State state);
    void refreshSlot();
    void drainOutput();
    void handleLine(const QString &line);
    void handleFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void handleProcessError(QProcess::ProcessError error);
    void handleExit(int code);
    void handleUnexpectedExit(int code);
    void commitAndLaunch();
    void scheduleRestart();
    void connectControl(const QString &pipeName);
    void readControl();
    void finishDeploy(bool ok, bool fellBack, const QString &error);
    void failPendingDeploy(const QString &error);
    void clearRunData();

    QString m_slotDir;
    QString m_runtimeExe;
    QString m_pkiDir;
    QProcess *m_process = nullptr;
    QLocalSocket *m_control = nullptr;
    QTimer m_backoffTimer;
    QTimer m_killTimer;
    RotatingLog m_runtimeLog;
    RotatingLog m_hostLog;
    BackoffSchedule m_backoff;
    QList<int> m_testDelaysMs;
    State m_state = State::NoProject;
    StopReason m_stopReason = StopReason::None;
    SlotState m_slot;
    QByteArray m_pending;
    QByteArray m_controlBuffer;
    QStringList m_errorLines;
    QString m_endpointUrl;
    QString m_lastError;
    QDateTime m_nextRestartAt;
    qint64 m_runningSince = -1;
    qint64 m_uptimeMs = 0;
    int m_sessions = 0;
    int m_channels = 0;
    int m_restartCount = 0;
    StageResult m_staged;
    bool m_launchIsFallback = false; /**< The running/starting project was restored by a rollback; never rolled back again. */
    bool m_deployPending = false;
    bool m_deployFellBack = false;
    QString m_deployError;
};

} // namespace ServerHost

#endif // RUNTIMESUPERVISOR_H
