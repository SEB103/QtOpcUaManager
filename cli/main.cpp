#include <QCoreApplication>
#include <QString>

#include "clicommands.h"
#include "productinfo.h"

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // Same identity as the GUI application, so both use the same client PKI.
    QCoreApplication::setOrganizationName(QStringLiteral(PRODUCT_IDENTIFIER));
    QCoreApplication::setOrganizationDomain(QStringLiteral(PRODUCT_ORG_DOMAIN));
    QCoreApplication::setApplicationName(QStringLiteral(PRODUCT_IDENTIFIER));
    QCoreApplication::setApplicationVersion(QStringLiteral(PRODUCT_VERSION));

    Cli::installMessageHandler();
    return Cli::run(QCoreApplication::arguments());
}
