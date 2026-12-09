#include "serverhostcontroller.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QLockFile>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "core/diagnosticslevel.h"
#include "serverhost/autostart.h"
#include "serverhost/hostlaunch.h"
#include "serverhost/hostpaths.h"
#include "serverhost/hostprotocol.h"
#include "serverhost/hostslot.h"
#include "serverhost/hoststate.h"
#include "serverstudio.h"

/*!
 * \internal
 * \brief Result of asking the control pipe for the host status (see ServerHost::HostProbe).
 */
struct ServerHostController::Probe : ServerHost::HostProbe
{
};

namespace {

using namespace ServerHost;

/*!
 * \internal
 * \brief Builds a control request for \a cmd that carries the protocol version.
 * \param cmd The protocol command name.
 */
QJsonObject makeRequest(const char *cmd)
{
    return QJsonObject{{QStringLiteral("protocol"), kProtocolVersion},
                       {QStringLiteral("cmd"), QLatin1String(cmd)}};
}

/*!
 * \internal
 * \brief Returns true if \a answer is the host's protocol-mismatch refusal.
 * \param answer The answer object.
 */
bool isMismatch(const QJsonObject &answer)
{
    return isProtocolMismatch(answer);
}

/*!
 * \internal
 * \brief Returns true if the process \a pid still exists.
 * \param pid The process id.
 */
bool processAlive(qint64 pid)
{
#ifdef Q_OS_WIN
    if (pid <= 0)
        return false;
    HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!handle)
        return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(handle, &code) && code == STILL_ACTIVE;
    CloseHandle(handle);
    return alive;
#else
    return pid > 0;
#endif
}

/*!
 * \internal
 * \brief Normalizes \a path for case-insensitive comparison (clean, forward slashes, lower case).
 * \param path The file path.
 */
QString normalizedPath(const QString &path)
{
    return QDir::cleanPath(QDir::fromNativeSeparators(path.trimmed())).toLower();
}

/*!
 * \internal
 * \brief Returns the value of a "Key:   value" line, with the key compared case-insensitively.
 * \param line The listing line.
 * \param key The English key without the colon.
 * \param value Receives the trimmed value.
 */
bool keyValue(const QString &line, const QString &key, QString *value)
{
    const qsizetype colon = line.indexOf(QLatin1Char(':'));
    if (colon < 0 || line.left(colon).trimmed().compare(key, Qt::CaseInsensitive) != 0)
        return false;
    *value = line.mid(colon + 1).trimmed();
    return true;
}

/*!
 * \internal
 * \brief Formats \a ms as H:MM:SS (hours may exceed 24).
 * \param ms The duration in milliseconds.
 */
QString formatUptime(qint64 ms)
{
    const qint64 total = qMax<qint64>(0, ms) / 1000;
    return QStringLiteral("%1:%2:%3")
        .arg(total / 3600)
        .arg((total / 60) % 60, 2, 10, QLatin1Char('0'))
        .arg(total % 60, 2, 10, QLatin1Char('0'));
}

/*!
 * \internal
 * \brief Formats the ISO 8601 time \a iso as a short local date and time; empty if invalid.
 * \param iso The ISO 8601 string from the status object.
 */
QString formatDeployedAt(const QString &iso)
{
    const QDateTime time = QDateTime::fromString(iso, Qt::ISODate);
    return time.isValid() ? QLocale().toString(time.toLocalTime(), QLocale::ShortFormat) : QString();
}

} // namespace

/*!
 * \brief Creates the controller for \a studio.
 *
 * \param studio The Studio facade (project source and notification path); not owned.
 * \param parent The QObject parent.
 */
ServerHostController::ServerHostController(ServerStudio *studio, QObject *parent)
    : QObject(parent)
    , m_studio(studio)
    , m_poll(new QTimer(this))
{
    // While the dialog is open, a host that starts or ends outside this process is noticed by polling.
    m_poll->setInterval(2000);
    connect(m_poll, &QTimer::timeout, this, [this] {
        if (!m_busy && !m_up)
            refresh();
    });
}

ServerHostController::~ServerHostController()
{
    // A still running netsh listing must not outlive its QProcess.
    if (m_netsh && m_netsh->state() != QProcess::NotRunning) {
        m_netsh->kill();
        m_netsh->waitForFinished(1000);
    }
}

bool ServerHostController::hostRunning() const
{
    return m_up;
}

/*!
 * \brief Returns the host state as text, or "Not running" while no host answers.
 */
QString ServerHostController::stateText() const
{
    if (!m_up)
        return tr("Not running");
    const QString state = m_status.value(QStringLiteral("hostState")).toString();
    if (state == QLatin1String("Running"))
        return tr("Running");
    if (state == QLatin1String("Starting"))
        return tr("Starting…");
    if (state == QLatin1String("Backoff"))
        return tr("Waiting to restart");
    if (state == QLatin1String("Failed"))
        return tr("Failed");
    if (state == QLatin1String("Stopping"))
        return tr("Stopping…");
    if (state == QLatin1String("Stopped"))
        return tr("Stopped");
    if (state == QLatin1String("NoProject"))
        return tr("No project deployed");
    return state;
}

/*!
 * \brief Returns the deployed project's name; read from the slot while no host runs.
 */
QString ServerHostController::projectName() const
{
    return m_status.value(QStringLiteral("project")).toObject().value(QStringLiteral("name")).toString();
}

QString ServerHostController::sourcePath() const
{
    return QDir::toNativeSeparators(
        m_status.value(QStringLiteral("project")).toObject().value(QStringLiteral("sourcePath")).toString());
}

QString ServerHostController::deployedAt() const
{
    return formatDeployedAt(
        m_status.value(QStringLiteral("project")).toObject().value(QStringLiteral("deployedAt")).toString());
}

/*!
 * \brief Returns the endpoint for remote clients (opc.tcp://<computer>:<port>); empty unless Running.
 */
QString ServerHostController::endpoint() const
{
    return m_status.value(QStringLiteral("endpoints")).toArray().at(1).toString();
}

/*!
 * \brief Returns the runtime's own (127.0.0.1) endpoint; empty unless Running.
 */
QString ServerHostController::localEndpoint() const
{
    return m_status.value(QStringLiteral("endpoints")).toArray().at(0).toString();
}

int ServerHostController::sessions() const
{
    return m_up ? m_sessions : 0;
}

QString ServerHostController::uptimeText() const
{
    return m_up && m_status.value(QStringLiteral("hostState")).toString() == QLatin1String("Running")
               ? formatUptime(m_uptimeMs)
               : QString();
}

int ServerHostController::restartCount() const
{
    return m_status.value(QStringLiteral("restartCount")).toInt();
}

QString ServerHostController::lastError() const
{
    return m_status.value(QStringLiteral("lastError")).toString();
}

/*!
 * \brief Returns the text of the recorded deploy warning, or an empty string.
 *
 * Mentions that the previous project runs only while the host reports Running or Starting;
 * otherwise (no host, Backoff, Failed, ...) the text only names the failed deploy.
 */
QString ServerHostController::warningText() const
{
    const QJsonValue warning = m_status.value(QStringLiteral("warning"));
    if (!warning.isObject())
        return {};
    const QJsonObject object = warning.toObject();
    const QString failedProject = object.value(QStringLiteral("failedProject")).toString();
    const QString error = object.value(QStringLiteral("error")).toString();
    const QString state = m_status.value(QStringLiteral("hostState")).toString();
    if (m_up && (state == QLatin1String("Running") || state == QLatin1String("Starting")))
        return tr("Deploy of \"%1\" failed: %2. Running the previous project.").arg(failedProject, error);
    return tr("Deploy of \"%1\" failed: %2.").arg(failedProject, error);
}

bool ServerHostController::autostartEnabled() const
{
    return m_autostartEnabled;
}

/*!
 * \brief Returns true when the registration exists but points at another copy or a missing exe.
 */
bool ServerHostController::autostartMismatch() const
{
    return m_autostartEnabled && !m_autostartMatches;
}

/*!
 * \brief Returns the PowerShell command that adds the inbound allow rule for the runtime.
 */
QString ServerHostController::firewallCommand() const
{
    return QStringLiteral("New-NetFirewallRule -DisplayName \"OpcUaManager OPC UA Server\" "
                          "-Direction Inbound -Action Allow -Program \"%1\" -Profile Domain,Private")
        .arg(QDir::toNativeSeparators(runtimeExecutablePath()));
}

/*!
 * \brief Judges the output of "netsh advfirewall firewall show rule name=all verbose".
 *
 * The listing is split into rule blocks. A block belongs to the program when any of its lines
 * contains the program path (case-insensitive, separators normalized), whatever the localized
 * label is. Such a block counts as an enabled inbound allow rule when its English fields read
 * Enabled=Yes, Direction=In and Action=Allow; fields that are missing (a localized netsh) are
 * not held against the rule. When no block matches, the listing is only trusted ("no rule") if
 * it carries English "Rule Name:" labels; otherwise the result is Unknown and the UI shows no
 * hint rather than a possibly wrong one.
 *
 * \param output The netsh output.
 * \param programPath The runtime executable path.
 */
ServerHostController::FirewallCheck ServerHostController::evaluateFirewallOutput(const QString &output,
                                                                                const QString &programPath)
{
    const QString wanted = normalizedPath(programPath);
    if (output.trimmed().isEmpty() || wanted.isEmpty())
        return FirewallCheck::Unknown;

    bool englishListing = false;
    QStringList block;
    bool matched = false;
    const auto flush = [&]() {
        if (!block.isEmpty()) {
            bool blockMatches = false;
            QString enabled, direction, action;
            for (const QString &line : std::as_const(block)) {
                QString value;
                if (keyValue(line, QStringLiteral("Enabled"), &value))
                    enabled = value;
                else if (keyValue(line, QStringLiteral("Direction"), &value))
                    direction = value;
                else if (keyValue(line, QStringLiteral("Action"), &value))
                    action = value;
                const qsizetype colon = line.indexOf(QLatin1Char(':'));
                if (colon >= 0
                    && normalizedPath(line.mid(colon + 1)) == wanted)
                    blockMatches = true;
            }
            const auto differs = [](const QString &value, const char *expected) {
                return !value.isEmpty() && value.compare(QLatin1String(expected), Qt::CaseInsensitive) != 0;
            };
            if (blockMatches && !differs(enabled, "Yes") && !differs(direction, "In")
                && !differs(action, "Allow"))
                matched = true;
        }
        block.clear();
    };

    const QStringList lines = output.split(QRegularExpression(QStringLiteral("\\r?\\n")));
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        QString value;
        if (keyValue(line, QStringLiteral("Rule Name"), &value)) {
            flush();
            englishListing = true;
        }
        if (!line.isEmpty())
            block.append(line);
    }
    flush();

    if (matched)
        return FirewallCheck::RulePresent;
    return englishListing ? FirewallCheck::NoRule : FirewallCheck::Unknown;
}

/*!
 * \internal
 * \brief Asks the control pipe for the host status; a connected host without an answer is busy, not down.
 * \param timeoutMs Maximum time to wait for the answer.
 */
ServerHostController::Probe ServerHostController::probe(int timeoutMs) const
{
    return Probe{ServerHost::probeHost(timeoutMs)};
}

/*!
 * \internal
 * \brief Stores a new host status and refreshes the autostart registration.
 *
 * With no host (\a up false) the project and warning are read from the slot of this copy, so the
 * dialog still shows what will run at the next start.
 *
 * \param status The host's status object (ignored when \a up is false).
 * \param up Whether a host answered.
 */
void ServerHostController::applyStatus(const QJsonObject &status, bool up)
{
    m_up = up;
    if (up) {
        m_status = status;
        m_sessions = status.value(QStringLiteral("sessions")).toInt();
        m_uptimeMs = qint64(status.value(QStringLiteral("uptimeMs")).toDouble());
    } else {
        const QJsonObject state = toJson(loadSlotState(slotDir()));
        m_status = QJsonObject{{QStringLiteral("project"), state.value(QStringLiteral("current"))},
                               {QStringLiteral("warning"), state.value(QStringLiteral("warning"))},
                               {QStringLiteral("slotDir"), slotDir()},
                               {QStringLiteral("logDir"), QDir(slotDir()).filePath(QStringLiteral("logs"))}};
        m_sessions = 0;
        m_uptimeMs = 0;
        m_subscribed = false;
    }
    const QString hostExe = hostExecutablePath();
    const AutostartInfo info = autostartInfo(hostExe);
    m_autostartEnabled = info.enabled;
    // A missing host executable cannot be compared; do not claim a mismatch then.
    m_autostartMatches = hostExe.isEmpty() || info.matches;
    emit changed();
}

/*!
 * \internal
 * \brief Queries the host once and applies the result; re-subscribes when a host is up.
 *
 * A busy host (connected, no answer in time) is alive: the last known status is kept instead
 * of showing the host as not running.
 */
void ServerHostController::refresh()
{
    const Probe now = probe(500);
    if (now.busy)
        return;
    applyStatus(now.status, now.up);
    if (now.up && m_poll->isActive())
        ensureSubscription();
}

/*!
 * \internal
 * \brief Makes sure a subscription to the running host exists; returns whether it does.
 */
bool ServerHostController::ensureSubscription()
{
    if (m_subscribed)
        return true;
    if (!m_subscription) {
        m_subscription = std::make_unique<ServerHost::HostClient>();
        connect(m_subscription.get(), &ServerHost::HostClient::statusReceived, this,
                [this](const QJsonObject &status) { applyStatus(status, true); });
        connect(m_subscription.get(), &ServerHost::HostClient::diagnosticsReceived, this,
                [this](const QJsonObject &diagnostics) {
                    m_sessions = diagnostics.value(QStringLiteral("sessions")).toInt();
                    if (diagnostics.contains(QStringLiteral("uptimeMs")))
                        m_uptimeMs = qint64(diagnostics.value(QStringLiteral("uptimeMs")).toDouble());
                    emit changed();
                });
        connect(m_subscription.get(), &ServerHost::HostClient::disconnected, this, [this] {
            m_subscribed = false;
            if (!m_busy)
                refresh();
        });
    }
    m_subscribed = m_subscription->subscribe();
    return m_subscribed;
}

/*!
 * \brief Subscribes to the host, refreshes the state and starts the asynchronous firewall check.
 */
void ServerHostController::open()
{
    m_poll->start();
    refresh();
    startFirewallCheck();
}

/*!
 * \brief Ends the subscription and the polling.
 */
void ServerHostController::close()
{
    m_poll->stop();
    m_subscription.reset();
    m_subscribed = false;
}

/*!
 * \internal
 * \brief Lists the firewall rules with netsh without blocking the UI and sets the hint.
 *
 * The hint is shown only when the listing was understood and holds no enabled inbound allow rule
 * for the runtime; a failing or unintelligible netsh leaves it hidden.
 */
void ServerHostController::startFirewallCheck()
{
    const QString runtime = runtimeExecutablePath();
    if (runtime.isEmpty()) {
        m_firewallHint = false;
        emit changed();
        return;
    }
#ifdef Q_OS_WIN
    if (m_netsh && m_netsh->state() != QProcess::NotRunning)
        return;
    if (!m_netsh) {
        // One persistent wiring; every run reuses it.
        m_netsh = new QProcess(this);
        m_netsh->setProcessChannelMode(QProcess::MergedChannels);
        connect(m_netsh, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
            const QString output = QString::fromLocal8Bit(m_netsh->readAllStandardOutput());
            const bool hint = status == QProcess::NormalExit && exitCode == 0
                              && evaluateFirewallOutput(output, runtimeExecutablePath()) == FirewallCheck::NoRule;
            if (hint != m_firewallHint) {
                m_firewallHint = hint;
                emit changed();
            }
        });
        // A failed start (netsh missing) keeps the hint hidden.
        connect(m_netsh, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && m_firewallHint) {
                m_firewallHint = false;
                emit changed();
            }
        });
    }
    m_netsh->start(QStringLiteral("netsh"),
                   {QStringLiteral("advfirewall"), QStringLiteral("firewall"), QStringLiteral("show"),
                    QStringLiteral("rule"), QStringLiteral("name=all"), QStringLiteral("verbose")});
    // Bound the check so a hung netsh cannot linger.
    QTimer::singleShot(30000, m_netsh, [process = QPointer<QProcess>(m_netsh)] {
        if (process && process->state() != QProcess::NotRunning)
            process->kill();
    });
#endif
}

/*!
 * \internal
 * \brief Sets the busy flag and lets the UI paint it before a blocking call.
 * \param busy The new value.
 */
void ServerHostController::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit changed();
    if (busy)
        QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
}

/*!
 * \internal
 * \brief Reports \a text as a Studio error notification.
 * \param text The already translated message.
 */
void ServerHostController::notifyError(const QString &text)
{
    m_studio->postNotification(Diagnostics::Error, [text] { return text; });
}

/*!
 * \internal
 * \brief Returns the slot directory deployments go to: the running host's, else this copy's.
 */
QString ServerHostController::hostSlotDir() const
{
    const QString running = m_status.value(QStringLiteral("slotDir")).toString();
    return m_up && !running.isEmpty() ? running : slotDir();
}

/*!
 * \internal
 * \brief Starts the host detached and waits up to 5 s until its pipe answers.
 *
 * The child inherits this process's environment but none of its handles. An already running
 * host is a success; a busy one is reported as such.
 *
 * \param error Receives the failure text.
 * \return True if a host is running afterwards.
 */
bool ServerHostController::startHost(QString *error)
{
    const Probe running = probe(2000);
    if (running.mismatch) {
        *error = tr("The running server host is a different version (%1); stop it and start this one.")
                     .arg(running.hostVersion.isEmpty() ? tr("unknown") : running.hostVersion);
        return false;
    }
    if (running.up)
        return true;
    if (running.busy) {
        *error = tr("The server host is busy; try again.");
        return false;
    }
    const QString exe = hostExecutablePath();
    if (exe.isEmpty()) {
        *error = tr("OpcUaServerHost.exe was not found next to the application.");
        return false;
    }
    QString startError;
    if (!ServerHost::startDetachedHost(exe, {}, nullptr, &startError)) {
        *error = tr("Cannot start %1.").arg(QDir::toNativeSeparators(exe)) + QLatin1Char(' ') + startError;
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        if (probe(500).up)
            return true;
        QThread::msleep(100);
    }
    *error = tr("The server host did not answer within 5 s.");
    return false;
}

/*!
 * \internal
 * \brief Deploys the open project through the running host \a hostStatus.
 *
 * Stages into the host's own slot directory (it may belong to another copy) and waits for the
 * deploy answer. A fall back to the previous project is reported as a failure. When the
 * answer does not arrive within 60 s the deploy is still running in the host: \a inProgress
 * is set and the outcome is left to the dialog (the subscription shows it). When the host did
 * not take the staging directory over (no connection, a protocol mismatch, or a refusal without
 * a fellBack member) the staging directory is deleted again.
 *
 * \param hostStatus Status of the running host.
 * \param error Receives the failure text.
 * \param inProgress Set to true when the answer timed out; may be null.
 * \return True when the host now serves the project.
 */
bool ServerHostController::deployViaHost(const QJsonObject &hostStatus, QString *error, bool *inProgress)
{
    const QString hostSlot = hostStatus.value(QStringLiteral("slotDir")).toString();
    if (hostSlot.isEmpty()) {
        *error = tr("The running server host does not report its slot directory; stop it and start this one.");
        return false;
    }
    const StageResult staged = stageProject(hostSlot, m_studio->projectData(), m_studio->projectPath());
    if (!staged.ok) {
        *error = staged.error;
        return false;
    }
    QJsonObject request = makeRequest(Command::Deploy);
    request.insert(QStringLiteral("staging"), staged.stagingDir);
    ServerHost::HostClient client;
    QString callError;
    ServerHost::CallFailure failure = ServerHost::CallFailure::None;
    const std::optional<QJsonObject> answer = client.call(request, 60000, &callError, &failure);
    if (!answer) {
        if (failure == ServerHost::CallFailure::Timeout && inProgress)
            *inProgress = true;
        else if (failure == ServerHost::CallFailure::NotConnected)
            discardStaged(hostSlot, staged);
        *error = callError;
        return false;
    }
    if (!answer->value(QStringLiteral("ok")).toBool() && !answer->contains(QStringLiteral("fellBack")))
        discardStaged(hostSlot, staged); // refused before the host took the staging directory
    if (isMismatch(*answer)) {
        *error = tr("The running server host is a different version (%1); stop it and start this one.")
                     .arg(answer->value(QStringLiteral("hostVersion")).toString(tr("unknown")));
        return false;
    }
    const QJsonObject status = answer->value(QStringLiteral("status")).toObject();
    if (!status.isEmpty())
        applyStatus(status, true);
    if (answer->value(QStringLiteral("ok")).toBool())
        return true;
    *error = answer->value(QStringLiteral("error")).toString(tr("The deploy failed."));
    if (answer->value(QStringLiteral("fellBack")).toBool())
        *error += QLatin1Char(' ') + tr("The previous project keeps running.");
    return false;
}

/*!
 * \internal
 * \brief Deploys the open project into this copy's slot while no host runs, then starts the host.
 *
 * Takes the deploy lock and re-checks that no host came up meanwhile. A host that answers gets
 * the deploy through the pipe. A host that is busy, or that holds the slot's host.lock without
 * answering yet, owns the slot: the deploy goes through the pipe if it answers within a few
 * seconds and fails as busy otherwise; the slot is never committed behind a running host.
 * Without a host the project is staged and committed (a failed commit is repaired with
 * recoverSlot() and still counts when current/ holds the staged project).
 *
 * \param error Receives the failure text.
 * \param inProgress Passed on to deployViaHost() when the deploy goes through the pipe.
 * \return True when the project is committed and the host runs.
 */
bool ServerHostController::deployOffline(QString *error, bool *inProgress)
{
    const QString slot = slotDir();
    std::unique_ptr<QLockFile> lock = lockDeploy(slot, 5000);
    if (!lock) {
        *error = tr("Cannot take the deploy lock of %1.").arg(QDir::toNativeSeparators(slot));
        return false;
    }
    Probe now = probe(1000);
    if (!now.mismatch && !now.up && (now.busy || hostOwnsSlot(slot))) {
        // Let the owning host finish whatever blocks it before asking again.
        lock.reset();
        now = probe(3000);
        if (!now.up && !now.mismatch) {
            *error = tr("The server host is busy; try again.");
            return false;
        }
    }
    if (now.mismatch) {
        *error = tr("The running server host is a different version (%1); stop it and start this one.")
                     .arg(now.hostVersion.isEmpty() ? tr("unknown") : now.hostVersion);
        return false;
    }
    if (now.up) {
        lock.reset();
        return deployViaHost(now.status, error, inProgress);
    }
    const StageResult staged = stageProject(slot, m_studio->projectData(), m_studio->projectPath());
    if (!staged.ok) {
        *error = staged.error;
        return false;
    }
    QString commitError;
    if (!commitStagedOrRecover(slot, staged, &commitError)) {
        *error = tr("Cannot commit the project: %1").arg(commitError);
        return false;
    }
    lock.reset();
    return startHost(error);
}

/*!
 * \brief Deploys the open (also unsaved) project; starts the host when none runs.
 *
 * Blocks while the host applies the project (at most 60 s for the answer). Failures and a fall
 * back to the previous project are reported as a Studio notification and stay visible as the
 * dialog's warning row. A deploy that is still running when the wait ends is not a failure: an
 * informational notice points to the dialog, whose subscription shows the outcome.
 */
void ServerHostController::deployCurrentProject()
{
    if (m_busy)
        return;
    if (!m_studio->hasProject()) {
        m_studio->postNotification(Diagnostics::Warning, [this] {
            return tr("Create or open a server project first.");
        });
        return;
    }
    // Compare with the port Studio's runtime actually serves, not with the open project's.
    const int runtimePort = m_studio->runtimePort();
    if (runtimePort != 0 && runtimePort == m_studio->projectData().server.endpoint.port) {
        m_studio->postNotification(Diagnostics::Warning, [runtimePort] {
            return tr("Stop the Studio server first: it uses port %1.").arg(runtimePort);
        });
        return;
    }
    setBusy(true);
    QString error;
    const Probe now = probe(2000);
    bool ok = false;
    bool inProgress = false;
    if (now.mismatch)
        error = tr("The running server host is a different version (%1); stop it and start this one.")
                    .arg(now.hostVersion.isEmpty() ? tr("unknown") : now.hostVersion);
    else if (now.busy)
        error = tr("The server host is busy; try again.");
    else
        ok = now.up ? deployViaHost(now.status, &error, &inProgress) : deployOffline(&error, &inProgress);
    setBusy(false);
    refresh();
    if (inProgress) {
        // The host still works on it; the dialog's subscription reports the outcome.
        if (m_poll->isActive())
            ensureSubscription();
        m_studio->postNotification(Diagnostics::Info, [this] {
            return tr("The deploy is still in progress; see the Autostart server dialog for the result.");
        });
    } else if (ok) {
        m_studio->postNotification(Diagnostics::Info, [this, name = m_studio->projectName()] {
            return tr("Project \"%1\" deployed to the autostart server.").arg(name);
        });
    } else {
        notifyError(tr("Autostart server: %1").arg(error));
    }
}

/*!
 * \brief Starts the host (no-op when it runs).
 */
void ServerHostController::start()
{
    if (m_busy)
        return;
    setBusy(true);
    QString error;
    const bool ok = startHost(&error);
    setBusy(false);
    refresh();
    if (!ok)
        notifyError(tr("Autostart server: %1").arg(error));
}

/*!
 * \brief Stops the host and its runtime and blocks until the host is gone.
 *
 * Sends the stop request, then waits up to 8 s until the control pipe no longer answers and the
 * host process has ended. A host that is not running is a success.
 */
void ServerHostController::stop()
{
    if (m_busy)
        return;
    const Probe now = probe(2000);
    if (now.busy) {
        notifyError(tr("Autostart server: %1").arg(tr("The server host is busy; try again.")));
        return;
    }
    if (!now.up) {
        refresh();
        return;
    }
    setBusy(true);
    const qint64 hostPid = now.status.value(QStringLiteral("hostPid")).toInteger();
    ServerHost::HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(makeRequest(Command::Stop), 5000, &error);
    QString failure;
    if (!answer) {
        failure = error;
    } else if (!answer->value(QStringLiteral("ok")).toBool()) {
        failure = answer->value(QStringLiteral("error")).toString(tr("The host refused to stop."));
    } else {
        failure = tr("The server host did not stop within 8 s.");
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 8000) {
            if (!probe(300).up && !processAlive(hostPid)) {
                failure.clear();
                break;
            }
            QThread::msleep(100);
        }
    }
    m_subscribed = false;
    m_subscription.reset();
    setBusy(false);
    refresh();
    if (!failure.isEmpty())
        notifyError(tr("Autostart server: %1").arg(failure));
}

/*!
 * \brief Restarts the runtime of the deployed project.
 */
void ServerHostController::restart()
{
    if (m_busy)
        return;
    if (!m_up) {
        notifyError(tr("Autostart server: %1").arg(tr("The server host is not running.")));
        return;
    }
    setBusy(true);
    ServerHost::HostClient client;
    QString error;
    const std::optional<QJsonObject> answer = client.call(makeRequest(Command::Restart), 10000, &error);
    setBusy(false);
    refresh();
    if (!answer)
        notifyError(tr("Autostart server: %1").arg(error));
    else if (!answer->value(QStringLiteral("ok")).toBool())
        notifyError(tr("Autostart server: %1")
                        .arg(answer->value(QStringLiteral("error")).toString(tr("The host refused the request."))));
}

/*!
 * \brief Clears the recorded deploy warning.
 *
 * Through the pipe while a host runs; otherwise edited in the slot under the deploy lock, but
 * never while a host owns the slot (holds its host.lock) without answering yet.
 */
void ServerHostController::clearWarning()
{
    if (m_busy)
        return;
    if (m_up) {
        ServerHost::HostClient client;
        QString error;
        const std::optional<QJsonObject> answer = client.call(makeRequest(Command::ClearWarning), 5000, &error);
        if (!answer || !answer->value(QStringLiteral("ok")).toBool())
            notifyError(tr("Autostart server: %1")
                            .arg(answer ? answer->value(QStringLiteral("error")).toString() : error));
    } else {
        const std::unique_ptr<QLockFile> lock = lockDeploy(slotDir(), 5000);
        if (lock && hostOwnsSlot(slotDir()))
            notifyError(tr("Autostart server: %1").arg(tr("The server host is busy; try again.")));
        else if (!lock || !ServerHost::clearWarning(slotDir()))
            notifyError(tr("Autostart server: %1").arg(tr("Cannot clear the warning.")));
    }
    refresh();
}

/*!
 * \brief Registers or removes the per-user autostart for this copy of the host.
 *
 * Neither starts nor stops the host.
 *
 * \param enabled True to register, false to remove.
 */
void ServerHostController::setAutostart(bool enabled)
{
    if (m_busy)
        return;
    const QString exe = hostExecutablePath();
    if (enabled && exe.isEmpty()) {
        notifyError(tr("Autostart server: %1").arg(tr("OpcUaServerHost.exe was not found next to the application.")));
        refresh();
        return;
    }
    QString error;
    if (!ServerHost::setAutostart(enabled, exe, &error))
        notifyError(tr("Autostart server: %1").arg(error));
    refresh();
}

/*!
 * \brief Opens the host log folder in the file manager.
 */
void ServerHostController::openLogFolder()
{
    const QString dir = m_status.value(QStringLiteral("logDir")).toString(
        QDir(slotDir()).filePath(QStringLiteral("logs")));
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

/*!
 * \brief Opens the host's local endpoint in the OPC UA client.
 */
void ServerHostController::openInClient()
{
    m_studio->openEndpointInClient(localEndpoint());
}
