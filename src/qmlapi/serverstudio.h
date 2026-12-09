#ifndef SERVERSTUDIO_H
#define SERVERSTUDIO_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "core/clonebrowser.h"
#include "core/diagnosticslevel.h"
#include "core/retranslatablestatus.h"
#include "serverproject/serverprojectdata.h"
#include "serverruntimecontroller.h"

class OpcUaManager;
class ServerNodeModel;

/**
 * QML-facing facade for the Server Studio mode, exposed as \c cppServerStudio.
 *
 * Owns the in-memory server project (create/open/save/close), the design-time
 * address-space tree model, the node create/edit/remove operations, and the
 * headless runtime lifecycle. "Open in Client" connects the existing OPC UA
 * client to the running local endpoint through the ordinary client path.
 */
class ServerStudio : public QObject
{
    Q_OBJECT

    // Runtime lifecycle.
    Q_PROPERTY(ServerRuntimeController::State state READ state NOTIFY stateChanged)
    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool crashed READ crashed NOTIFY stateChanged)
    Q_PROPERTY(QString stateText READ stateText NOTIFY stateChanged)
    Q_PROPERTY(QString endpointUrl READ endpointUrl NOTIFY endpointUrlChanged)
    Q_PROPERTY(bool restartRequired READ restartRequired NOTIFY restartRequiredChanged)

    // Live diagnostics reported by a running runtime.
    Q_PROPERTY(int sessionCount READ sessionCount NOTIFY diagnosticsChanged)
    Q_PROPERTY(int secureChannelCount READ secureChannelCount NOTIFY diagnosticsChanged)
    Q_PROPERTY(QString diagnosticsText READ diagnosticsText NOTIFY diagnosticsChanged)

    // Project state.
    Q_PROPERTY(bool hasProject READ hasProject NOTIFY projectChanged)
    Q_PROPERTY(QString projectName READ projectName NOTIFY projectChanged)
    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectChanged)
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    Q_PROPERTY(int port READ port NOTIFY projectChanged)
    /** Whether the open project is a static twin that serves a snapshot. */
    Q_PROPERTY(bool isTwin READ isTwin NOTIFY projectChanged)
    /** What the open twin serves; empty for a designed project. */
    Q_PROPERTY(QString twinSummary READ twinSummary NOTIFY projectChanged)

    // Address-space editing.
    Q_PROPERTY(QObject *nodeModel READ nodeModel CONSTANT)
    Q_PROPERTY(QStringList dataTypeNames READ dataTypeNames CONSTANT)
    Q_PROPERTY(QStringList simulationKindNames READ simulationKindNames CONSTANT)
    Q_PROPERTY(QStringList enumTypeNames READ enumTypeNames NOTIFY enumsChanged)
    Q_PROPERTY(QVariantList enumTypes READ enumTypes NOTIFY enumsChanged)
    Q_PROPERTY(QVariantList rules READ rules NOTIFY rulesChanged)
    Q_PROPERTY(QStringList variableNodeIds READ variableNodeIds NOTIFY nodesChanged)
    Q_PROPERTY(QStringList ruleValueModeNames READ ruleValueModeNames CONSTANT)
    Q_PROPERTY(QString selectedNodeId READ selectedNodeId WRITE setSelectedNodeId
                   NOTIFY selectedNodeChanged)
    Q_PROPERTY(QVariantMap selectedNode READ selectedNode NOTIFY selectedNodeChanged)

    // Security configuration.
    Q_PROPERTY(QVariantMap security READ security NOTIFY securityChanged)

    // Clone in progress.
    Q_PROPERTY(bool cloneInProgress READ cloneInProgress NOTIFY cloneProgressChanged)
    Q_PROPERTY(QString cloneProgressText READ cloneProgressText NOTIFY cloneProgressChanged)

public:
    /** Creates the facade, its runtime controller and its tree model. */
    explicit ServerStudio(QObject *parent = nullptr);
    ~ServerStudio() override;

    /** Injects the client \a manager used by openInClient(); non-owning. */
    void setOpcUaManager(OpcUaManager *manager);

    // Runtime lifecycle accessors.
    ServerRuntimeController::State state() const;
    bool running() const;
    bool busy() const;
    bool crashed() const;
    QString stateText() const;
    QString endpointUrl() const;

    /**
     * Whether the running server's started configuration diverges from the
     * current in-memory project, i.e. edits are pending a restart to apply.
     * Always false while the server is not running.
     */
    bool restartRequired() const;

    int sessionCount() const;
    int secureChannelCount() const;
    QString diagnosticsText() const;

    // Project accessors.
    bool hasProject() const { return m_hasProject; }
    /** Returns whether the open project is a static twin. */
    bool isTwin() const { return m_hasProject && m_project.isTwin(); }
    /** Returns what the open twin serves; empty for a designed project. */
    QString twinSummary() const { return isTwin() ? m_twinSummary : QString(); }
    QString projectName() const { return m_project.displayName; }
    QString projectPath() const { return m_projectPath; }
    /** Port the Studio runtime is serving or starting on; 0 while it is not running. */
    int runtimePort() const;
    /** Returns a copy of the in-memory project (also with unsaved edits). */
    ServerProject::ProjectData projectData() const { return m_project; }
    bool dirty() const { return m_dirty; }
    int port() const { return m_project.server.endpoint.port; }

    // Editing accessors.
    QObject *nodeModel() const;
    QStringList dataTypeNames() const;
    QStringList simulationKindNames() const;
    QStringList enumTypeNames() const;
    QVariantList enumTypes() const;
    QVariantList rules() const;
    QStringList variableNodeIds() const;
    QStringList ruleValueModeNames() const;
    QString selectedNodeId() const { return m_selectedNodeId; }
    void setSelectedNodeId(const QString &nodeId);
    QVariantMap selectedNode() const;

    // Project lifecycle.
    /** Creates a new empty project named \a displayName with one namespace. */
    Q_INVOKABLE void newProject(const QString &displayName);

    /** Opens the .uaserver project at \a path (a local path or file URL). */
    Q_INVOKABLE bool openProject(const QString &path);

    /**
     * Creates a static twin project at \a projectPath that serves the snapshot
     * \a snapshotPath (local paths or file URLs), saves it and opens it.
     */
    Q_INVOKABLE bool newTwinFromSnapshot(const QString &snapshotPath, const QString &projectPath);

    /** Saves the project to its current path; false when it has no path yet. */
    Q_INVOKABLE bool saveProject();

    /** Saves the project to \a path (a local path or file URL) and adopts it. */
    Q_INVOKABLE bool saveProjectAs(const QString &path);

    /** Closes the project, stopping the runtime if it is running. */
    Q_INVOKABLE void closeProject();

    /** Exports the current address space to \a path as NodeSet2 XML. */
    Q_INVOKABLE bool exportNodeSet(const QString &path);

    /** Imports a NodeSet2 XML file at \a path into the project's address space. */
    Q_INVOKABLE bool importNodeSet(const QString &path);

    /**
     * Starts cloning the connected server's whole Objects address space into a
     * new server project. The worker recursively browses the server and reads
     * every variable's value (scalars and arrays). When \a preserveOriginalIds
     * is true the original namespace URIs and node identifiers are kept;
     * otherwise nodes are renamed to a single clone namespace by browse path.
     * \a maxNodes limits the browse (0: default); \a maxArrayElements, when
     * positive, clones only that many elements of each array.
     *
     * The clone is asynchronous: this returns whether the request was started;
     * the project is built when the browse completes (a notification reports the
     * outcome).
     */
    Q_INVOKABLE bool cloneFromClient(bool preserveOriginalIds, int maxNodes = 0,
                                     int maxArrayElements = 0);

    /** Cancels the clone in progress; the current project stays unchanged. */
    Q_INVOKABLE void cancelClone();

    /** Returns whether a clone browse is in flight. */
    bool cloneInProgress() const { return m_cloneInProgress; }

    /** Returns a short progress text for the clone in flight, e.g. "1200 nodes captured". */
    QString cloneProgressText() const;

    // Address-space editing.
    /** Adds a folder under \a parentNodeId (empty = Objects root); returns its id. */
    Q_INVOKABLE QString addFolder(const QString &parentNodeId, const QString &browseName);

    /** Adds an object under \a parentNodeId; returns its id. */
    Q_INVOKABLE QString addObject(const QString &parentNodeId, const QString &browseName);

    /**
     * Adds a variable under \a parentNodeId with the given \a dataType and
     * \a valueRank (-1 scalar, 1 array), writable per \a writable; returns its id.
     */
    Q_INVOKABLE QString addVariable(const QString &parentNodeId, const QString &browseName,
                                    const QString &dataType, int valueRank, bool writable);

    /**
     * Applies \a fields to the node \a nodeId. Recognized keys: displayName,
     * description, dataType, valueRank, writable, initialValue (a string parsed
     * according to the data type and value rank).
     */
    Q_INVOKABLE void updateNode(const QString &nodeId, const QVariantMap &fields);

    /** Removes \a nodeId and all of its descendants. */
    Q_INVOKABLE void removeNode(const QString &nodeId);

    // Enumeration types.
    /** Adds a new empty enumeration type named \a name; returns its node id. */
    Q_INVOKABLE QString addEnumType(const QString &name);

    /** Adds an entry (\a value, \a entryName) to the enum named \a enumName. */
    Q_INVOKABLE void addEnumEntry(const QString &enumName, int value, const QString &entryName);

    /** Removes the enum type \a enumName and clears variables that referenced it. */
    Q_INVOKABLE void removeEnumType(const QString &enumName);

    // Behavior rules.
    /** Adds a rule triggered by writes to \a triggerNodeId; returns its index. */
    Q_INVOKABLE int addRule(const QString &triggerNodeId);

    /** Removes the rule at \a index. */
    Q_INVOKABLE void removeRule(int index);

    /** Sets the trigger variable of the rule at \a index. */
    Q_INVOKABLE void setRuleTrigger(int index, const QString &triggerNodeId);

    /** Adds an action writing \a targetNodeId to the rule at \a ruleIndex. */
    Q_INVOKABLE void addRuleAction(int ruleIndex, const QString &targetNodeId);

    /** Removes action \a actionIndex from the rule at \a ruleIndex. */
    Q_INVOKABLE void removeRuleAction(int ruleIndex, int actionIndex);

    /**
     * Applies \a fields to action \a actionIndex of rule \a ruleIndex. Recognized
     * keys: targetNodeId, valueMode ("Literal"/"CopyTrigger"), literalValue (a
     * string parsed to the target's data type) and delayMs.
     */
    Q_INVOKABLE void updateRuleAction(int ruleIndex, int actionIndex, const QVariantMap &fields);

    // Security editing.
    /** Returns the security configuration as a map for the security panel. */
    QVariantMap security() const;

    /** Sets the endpoint/authentication flags. */
    Q_INVOKABLE void setSecurityFlags(bool allowAnonymous, bool allowNone, bool enableSecurity);

    /**
     * Sets whether the server accepts any client certificate. When false, the
     * runtime enforces a real trust list from the server PKI.
     */
    Q_INVOKABLE void setAcceptAllClientCerts(bool acceptAll);

    /** Adds or updates a username/password test login. */
    Q_INVOKABLE void addUser(const QString &username, const QString &password);

    /** Removes the test login \a username. */
    Q_INVOKABLE void removeUser(const QString &username);

    /** Returns the file names of certificates the server has rejected. */
    Q_INVOKABLE QStringList rejectedCertificates() const;

    /**
     * Moves the rejected certificate \a fileName into the trusted store, so the
     * next connection from that client is accepted. Returns whether it moved.
     */
    Q_INVOKABLE bool trustRejectedCertificate(const QString &fileName);

    // Runtime control.
    /** Starts the runtime serving the current project (auto-saving a snapshot). */
    Q_INVOKABLE void startServer();

    /** Requests a graceful runtime shutdown. */
    Q_INVOKABLE void stop();

    /** Restarts the runtime on the same project. */
    Q_INVOKABLE void restart();

    /** Kills the runtime process immediately (for failure testing). */
    Q_INVOKABLE void kill();

    /** Connects the existing OPC UA client to the running local endpoint. */
    Q_INVOKABLE void openInClient();

    /** Connects the existing OPC UA client to the local endpoint \a url (Studio's own runtime or the host's). */
    void openEndpointInClient(const QString &url);

    /** Raises a notification at \a level; \a render is re-run on a language switch. */
    void postNotification(Diagnostics::Level level, std::function<QString()> render);

    /**
     * Rebuilds the last notification's text in the active language after a UI
     * language switch, so the persistent status bar re-translates live. Emits
     * statusRetranslated() without re-raising the transient notification banner.
     */
    void retranslate();

signals:
    void stateChanged();
    void endpointUrlChanged();
    void restartRequiredChanged();
    void diagnosticsChanged();
    void projectChanged();
    void dirtyChanged();
    void selectedNodeChanged();
    void securityChanged();
    void enumsChanged();
    void rulesChanged();
    void nodesChanged();
    void cloneProgressChanged();
    /** Emitted after an incomplete clone was adopted; the report explains what is missing. */
    void cloneIncomplete(const QString &report);
    void notification(int level, const QString &message);
    /**
     * Re-emits the last notification's text rebuilt in the active language for
     * the persistent status bar only; emitted from retranslate() and must not
     * re-raise the transient notification banner.
     */
    void statusRetranslated(int level, const QString &message);
    void openInClientRequested();
    /** Emitted instead of starting the runtime when the autostart host already serves \a port with the project \a hostProject. */
    void hostPortConflict(int port, const QString &hostProject);

private:
    /**
     * Emits a notification built by \a render at severity \a level and stores the
     * renderer so retranslate() can rebuild the status bar text after a live UI
     * language switch.
     */
    void notify(Diagnostics::Level level, std::function<QString()> render);

    /** Marks the project modified and notifies observers. */
    void setDirty(bool dirty);

    /** Rebuilds the tree model from the current node list. */
    void refreshModel();

    /** Returns a unique node id in the first custom namespace derived from \a base. */
    QString makeUniqueNodeId(const QString &base) const;

    /** Returns a pointer to the node with \a nodeId, or nullptr. */
    const ServerProject::Node *findNode(const QString &nodeId) const;

    /** Converts \a text to a value of \a dataType with \a valueRank. */
    static QVariant parseInitialValue(const QString &dataType, int valueRank, const QString &text);

    /** Converts \a value to its editable string form. */
    static QString initialValueToText(const QVariant &value);

    /** Writes the current project to a snapshot file for the runtime; empty on error. */
    QString writeRuntimeSnapshot();

    /**
     * Builds a cloned project from the worker's clone result and adopts it.
     * \a nodes is the captured address space, \a namespaceUris the server's
     * NamespaceArray (for the preserve-ids mode), \a completion whether the
     * result is complete; a cancelled clone leaves the current project unchanged.
     */
    void applyCloneSnapshot(const QList<CloneNode> &nodes, const QStringList &namespaceUris,
                            const CloneCompletion &completion);

    /** Sets whether a clone is in flight, resets its counters and notifies QML. */
    void setCloneInProgress(bool inProgress);

    /** Returns the independent server PKI directory used by the runtime. */
    QString serverPkiDir() const;

    /** Supervises the headless runtime process; owned by this facade. */
    ServerRuntimeController m_controller;

    /** Design-time address-space tree model; owned by this facade. */
    ServerNodeModel *m_nodeModel = nullptr;

    /** Client facade used to connect on openInClient(); not owned. */
    OpcUaManager *m_opcUaManager = nullptr;

    /** The in-memory project being edited. */
    ServerProject::ProjectData m_project;

    /** Whether a project is currently open. */
    bool m_hasProject = false;

    /** On-disk path of the project, empty when never saved. */
    QString m_projectPath;
    QString m_twinSummary;                   //!< Summary of the open twin project.
    void updateTwinSummary();
    bool refuseTwinEdit();

    /** Whether the project has unsaved changes. */
    bool m_dirty = false;

    /** Last notification, kept re-buildable so retranslate() can refresh it. */
    RetranslatableStatus m_lastStatus;

    /**
     * Whether the project was edited since the running server last (re)started.
     * Combined with the running state to drive restartRequired().
     */
    bool m_configChangedSinceStart = false;

    /** Node id currently selected in the editor. */
    QString m_selectedNodeId;

    /** Whether the pending clone should preserve original node ids and namespaces. */
    bool m_clonePreserveIds = false;

    /** Whether a clone browse is currently in flight. */
    bool m_cloneInProgress = false;

    /** Request id of this studio's clone browse; results of other requests are ignored. */
    quint64 m_cloneRequestId = 0;

    /** Whether cancelling the clone in flight was requested. */
    bool m_cloneCancelling = false;

    /** Latest progress breakdown of the clone in flight. */
    CloneProgress m_cloneProgress;
};

#endif // SERVERSTUDIO_H
