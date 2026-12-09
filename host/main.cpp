// Headless server host. Supervises OpcUaServerRuntime for the deployed project and
// serves the JSON-line control protocol on a per-user local pipe.
//
//   --autostart     the host was started at logon (reported as startedBy)
//   --slot <dir>    host slot directory (default: the per-user data location)
//   --pipe <name>   control pipe name (default: the per-user pipe)
//
// One host runs per slot: a second instance exits quietly with code 0.

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QLockFile>
#include <QTimer>

#include "serverhost/hostpaths.h"
#include "serverhost/hostserver.h"
#include "serverhost/hostslot.h"
#include "productinfo.h"
#include "serverhost/runtimesupervisor.h"

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // Same identity as the GUI application, so the default data locations match.
    QCoreApplication::setOrganizationName(QStringLiteral(PRODUCT_IDENTIFIER));
    QCoreApplication::setOrganizationDomain(QStringLiteral(PRODUCT_ORG_DOMAIN));
    QCoreApplication::setApplicationName(QStringLiteral(PRODUCT_IDENTIFIER));
    QCoreApplication::setApplicationVersion(QStringLiteral(PRODUCT_VERSION));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Headless OPC UA server host."));
    parser.addHelpOption();
    const QCommandLineOption autostartOption(QStringLiteral("autostart"),
                                             QStringLiteral("Started at logon."));
    const QCommandLineOption slotOption(QStringLiteral("slot"),
                                        QStringLiteral("Host slot directory."), QStringLiteral("dir"));
    const QCommandLineOption pipeOption(QStringLiteral("pipe"),
                                        QStringLiteral("Control pipe name."), QStringLiteral("name"));
    parser.addOption(autostartOption);
    parser.addOption(slotOption);
    parser.addOption(pipeOption);
    parser.process(app);

    // Must happen before anything reads slotDir() or controlPipeName().
    if (parser.isSet(slotOption))
        qputenv("OPCUAMANAGER_HOST_DIR", parser.value(slotOption).toLocal8Bit());
    if (parser.isSet(pipeOption))
        qputenv("OPCUAMANAGER_HOST_PIPE", parser.value(pipeOption).toLocal8Bit());

    const QString slot = ServerHost::slotDir();
    if (!QDir().mkpath(slot) || !QDir().mkpath(QDir(slot).filePath(QStringLiteral("logs"))))
        return 1;

    // Single instance per slot. A lock left by a dead process is detected by QLockFile and
    // broken; a held lock of a live process means the host already runs.
    QLockFile lock(QDir(slot).filePath(QStringLiteral("host.lock")));
    if (!lock.tryLock(0))
        return 0;

    ServerHost::RuntimeSupervisor supervisor(slot, ServerHost::runtimeExecutablePath(),
                                             ServerHost::serverPkiDir());
    ServerHost::HostServer server(&supervisor);
    server.setStartedBy(parser.isSet(autostartOption) ? QStringLiteral("autostart")
                                                      : QStringLiteral("manual"));
    QObject::connect(&server, &ServerHost::HostServer::quitRequested, &app, &QCoreApplication::quit);

    if (!server.listen(ServerHost::controlPipeName())) {
        supervisor.logHostMessage(QStringLiteral("cannot listen on the control pipe: %1")
                                      .arg(server.errorString()));
        return 1;
    }
    supervisor.logHostMessage(QStringLiteral("host %1 started (%2)")
                                  .arg(QCoreApplication::applicationVersion(),
                                       parser.isSet(autostartOption) ? QStringLiteral("autostart")
                                                                     : QStringLiteral("manual")));

    if (ServerHost::runtimeExecutablePath().isEmpty())
        supervisor.logHostMessage(QStringLiteral("OpcUaServerRuntime.exe was not found; no project can run"));
    supervisor.startCurrent();

    return app.exec();
}
