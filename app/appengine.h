#ifndef APPENGINE_H
#define APPENGINE_H

#include <QQmlApplicationEngine>
#include <QString>

#include "models/logfiltermodel.h"

class AppInfo;
class LicenseModel;
class LocaleController;
class LogModel;
class NetworkScanController;
class OpcUaManager;
class OpcUaService;
class ProjectManager;
class ServerSnapshotController;
class ServerHostController;
class ServerStudio;
class ThemeController;
class UiLayoutController;
class UiZoomController;
class UpdateController;
class QThread;

QT_BEGIN_NAMESPACE
class QSettings;
QT_END_NAMESPACE

/**
 * QML engine wrapper that owns application-level C++ services.
 */
class AppEngine : public QQmlApplicationEngine
{
    Q_OBJECT
    Q_DISABLE_COPY(AppEngine)

    /** Filtered application log shown by the log panel; owned by this engine. */
    Q_PROPERTY(LogFilterModel *logModel READ logModel CONSTANT)

public:
    /** Creates the engine for \a initialUrl and exposes application services to QML. */
    explicit AppEngine(const QString& initialUrl, QObject* parent = nullptr);

    /** Stops the OPC UA worker thread and releases application-level service references. */
    ~AppEngine() override;

    /** Starts asynchronous creation and initialization of the OPC UA backend once. */
    bool startOpcUaBackend();

    /** Injects the INI \a settings store into the OPC UA facade for persistence. */
    void setSettings(QSettings* settings);

    /**
     * Publishes the language \a controller to QML as \c cppLocale and refreshes
     * C++-side model text when it reports a live language switch.
     */
    void setLocaleController(LocaleController* controller);

    /** Publishes the update \a controller to QML as \c cppUpdate. */
    void setUpdateController(UpdateController* controller);

    /** Publishes the global UI zoom \a controller to QML as \c cppUiZoom. */
    void setUiZoomController(UiZoomController* controller);

    /** Publishes the UI theme \a controller to QML as \c cppTheme. */
    void setThemeController(ThemeController* controller);

    /** Publishes the window and splitter layout \a controller to QML as \c cppUiLayout. */
    void setUiLayoutController(UiLayoutController* controller);

    /** Returns the filtered application log exposed to QML. */
    LogFilterModel* logModel() const { return m_logFilterModel; }

    /** Removes every entry from the in-memory application log. */
    Q_INVOKABLE void clearLog();

    /**
     * Opens the directory holding the log file in the system file manager.
     * \return \c false when no log file has been written in this session.
     */
    Q_INVOKABLE bool showLogFileLocation();

private:
    /** Creates the worker-thread OPC UA service and connects it to the QML facade. */
    void createOpcUaRuntime();

    /** Initial discovery URL passed from the command line or the default startup value. */
    QString m_initialUrl;

    /** Worker thread that owns OpcUaService and Qt OPC UA runtime objects. */
    QThread* m_opcUaThread = nullptr;

    /** GUI-thread facade exposed to QML as \c cppManagerOpcUa; owned by this engine. */
    OpcUaManager* m_opcUaManager = nullptr;

    /** Project facade exposed to QML as \c cppProjectManager; owned by this engine. */
    ProjectManager* m_projectManager = nullptr;

    /** Server Studio facade exposed to QML as \c cppServerStudio; owned by this engine. */
    ServerStudio* m_serverStudio = nullptr;

    /** Autostart server host controller exposed to QML as \c cppServerHost; owned by this engine. */
    ServerHostController* m_serverHost = nullptr;

    /** Address-space snapshot controller exposed to QML as \c cppServerSnapshot; owned by this engine. */
    ServerSnapshotController* m_serverSnapshot = nullptr;

    /** Network scanner facade exposed to QML as \c cppNetworkScanner; owned by this engine. */
    NetworkScanController* m_networkScanController = nullptr;

    /** Application/build metadata exposed to QML as \c cppAppInfo; owned by this engine. */
    AppInfo* m_appInfo = nullptr;

    /** Bundled license documents exposed to QML as \c cppLicenseModel; owned by this engine. */
    LicenseModel* m_licenseModel = nullptr;

    /** UI language selector exposed to QML as \c cppLocale; owned by main(). */
    LocaleController* m_localeController = nullptr;

    /** Update checker exposed to QML as \c cppUpdate; owned by main(). */
    UpdateController* m_updateController = nullptr;

    /** Global UI zoom exposed to QML as \c cppUiZoom; owned by main(). */
    UiZoomController* m_uiZoomController = nullptr;

    /** UI theme selector exposed to QML as \c cppTheme; owned by main(). */
    ThemeController* m_themeController = nullptr;

    /** Window and splitter layout store exposed to QML as \c cppUiLayout; owned by main(). */
    UiLayoutController* m_uiLayoutController = nullptr;

    /** Worker-thread backend service; deleted through the worker thread shutdown path. */
    OpcUaService* m_opcUaService = nullptr;

    /** In-memory application log fed by the installed Qt message handler. */
    LogModel* m_logModel = nullptr;

    /** Severity and text filter over m_logModel, exposed to QML. */
    LogFilterModel* m_logFilterModel = nullptr;

    /** Tracks whether backend startup was already requested. */
    bool m_opcUaBackendStartRequested = false;
};

#endif // APPENGINE_H
