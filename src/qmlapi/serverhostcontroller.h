#ifndef SERVERHOSTCONTROLLER_H
#define SERVERHOSTCONTROLLER_H

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <memory>

#include "serverhost/hostclient.h"

class QProcess;
class QTimer;
class ServerStudio;

/**
 * QML-facing controller of the per-user autostart server host, exposed as \c cppServerHost.
 *
 * Backs the "Autostart server" dialog of Server Studio: it mirrors the host status (kept live
 * through a subscription while the dialog is open), deploys the open project, starts and stops
 * the host, manages the logon autostart and reports whether a firewall rule is missing.
 */
class ServerHostController : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool hostRunning READ hostRunning NOTIFY changed)
    Q_PROPERTY(QString stateText READ stateText NOTIFY changed)
    Q_PROPERTY(QString projectName READ projectName NOTIFY changed)
    Q_PROPERTY(QString sourcePath READ sourcePath NOTIFY changed)
    Q_PROPERTY(QString deployedAt READ deployedAt NOTIFY changed)
    Q_PROPERTY(QString endpoint READ endpoint NOTIFY changed)
    Q_PROPERTY(QString localEndpoint READ localEndpoint NOTIFY changed)
    Q_PROPERTY(int sessions READ sessions NOTIFY changed)
    Q_PROPERTY(QString uptimeText READ uptimeText NOTIFY changed)
    Q_PROPERTY(int restartCount READ restartCount NOTIFY changed)
    Q_PROPERTY(QString lastError READ lastError NOTIFY changed)
    Q_PROPERTY(QString warningText READ warningText NOTIFY changed)
    Q_PROPERTY(bool autostartEnabled READ autostartEnabled NOTIFY changed)
    Q_PROPERTY(bool autostartMismatch READ autostartMismatch NOTIFY changed)
    Q_PROPERTY(bool firewallHintVisible READ firewallHintVisible NOTIFY changed)
    Q_PROPERTY(QString firewallCommand READ firewallCommand NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)

public:
    /** Outcome of evaluating the output of the firewall rule listing. */
    enum class FirewallCheck {
        RulePresent, /**< An enabled inbound allow rule for the program exists (or cannot be ruled out). */
        NoRule,      /**< The listing was understood and holds no such rule. */
        Unknown      /**< The listing could not be interpreted (for example a localized netsh). */
    };

    /** Creates the controller for \a studio (not owned; supplies the project and the notification path). */
    explicit ServerHostController(ServerStudio *studio, QObject *parent = nullptr);
    ~ServerHostController() override;

    bool hostRunning() const;
    QString stateText() const;
    QString projectName() const;
    QString sourcePath() const;
    QString deployedAt() const;
    QString endpoint() const;
    QString localEndpoint() const;
    int sessions() const;
    QString uptimeText() const;
    int restartCount() const;
    QString lastError() const;
    QString warningText() const;
    bool autostartEnabled() const;
    bool autostartMismatch() const;
    bool firewallHintVisible() const { return m_firewallHint; }
    QString firewallCommand() const;
    bool busy() const { return m_busy; }

    /** Judges the "netsh advfirewall firewall show rule name=all verbose" \a output for \a programPath. */
    static FirewallCheck evaluateFirewallOutput(const QString &output, const QString &programPath);

    /** Subscribes to the host, refreshes the state and starts the asynchronous firewall check. */
    Q_INVOKABLE void open();

    /** Ends the subscription and the polling started by open(). */
    Q_INVOKABLE void close();

    /** Deploys the open (also unsaved) project; starts the host when none runs. */
    Q_INVOKABLE void deployCurrentProject();

    /** Starts the host (no-op when it runs). */
    Q_INVOKABLE void start();

    /** Stops the host and its runtime; blocks until the host is gone (at most 8 s). */
    Q_INVOKABLE void stop();

    /** Restarts the runtime of the deployed project. */
    Q_INVOKABLE void restart();

    /** Clears the recorded deploy warning. */
    Q_INVOKABLE void clearWarning();

    /** Registers (\a enabled) or removes the per-user logon autostart of this copy. */
    Q_INVOKABLE void setAutostart(bool enabled);

    /** Opens the host log folder in the file manager. */
    Q_INVOKABLE void openLogFolder();

    /** Opens the host's local endpoint in the client. */
    Q_INVOKABLE void openInClient();

signals:
    /** Any exposed property may have changed. */
    void changed();

private:
    struct Probe;

    Probe probe(int timeoutMs) const;
    void applyStatus(const QJsonObject &status, bool up);
    void refresh();
    bool ensureSubscription();
    void startFirewallCheck();
    void setBusy(bool busy);
    void notifyError(const QString &text);
    bool startHost(QString *error);
    bool deployViaHost(const QJsonObject &hostStatus, QString *error, bool *inProgress = nullptr);
    bool deployOffline(QString *error, bool *inProgress = nullptr);
    QString hostSlotDir() const;

    ServerStudio *m_studio = nullptr;
    std::unique_ptr<ServerHost::HostClient> m_subscription;
    QTimer *m_poll = nullptr;
    QProcess *m_netsh = nullptr;
    QJsonObject m_status;
    bool m_up = false;
    bool m_subscribed = false;
    bool m_busy = false;
    bool m_firewallHint = false;
    bool m_autostartEnabled = false;
    bool m_autostartMatches = true;
    int m_sessions = 0;
    qint64 m_uptimeMs = 0;
};

#endif // SERVERHOSTCONTROLLER_H
