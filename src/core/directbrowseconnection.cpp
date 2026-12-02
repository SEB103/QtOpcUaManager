#include "directbrowseconnection.h"

#include <QOpcUaUserTokenPolicy>

#include <utility>

namespace {

const QLatin1StringView kNoneSecurityPolicy("http://opcfoundation.org/UA/SecurityPolicy#None");

/*!
 * \internal
 * \brief Returns \c true when \a endpoint offers a user name token that sends the
 * password without encryption.
 * \param endpoint The endpoint of the live session.
 *
 * An empty token security policy means the endpoint's own policy, which is None
 * for a None endpoint; the same rule the Qt OPC UA backend applies.
 */
bool hasPlainUserNameToken(const QOpcUaEndpointDescription &endpoint)
{
    const QList<QOpcUaUserTokenPolicy> tokens = endpoint.userIdentityTokens();
    for (const QOpcUaUserTokenPolicy &token : tokens) {
        if (token.tokenType() != QOpcUaUserTokenPolicy::TokenType::Username)
            continue;
        const QString policy =
            token.securityPolicy().isEmpty() ? endpoint.securityPolicy() : token.securityPolicy();
        if (policy.isEmpty() || policy == kNoneSecurityPolicy)
            return true;
    }
    return false;
}

} // namespace

/*!
 * \brief Returns the direct Browse connection for a session on \a endpoint with \a auth.
 * \param endpoint The endpoint the live Qt session is connected to.
 * \param auth The authentication of the live Qt session.
 *
 * The direct open62541 session is limited to message security mode None with
 * anonymous login or a user name token whose security policy is None: an
 * encrypted password or any signed/encrypted channel needs a client
 * certificate, and those sessions keep browsing through Qt OPC UA. When the
 * connection is not usable, \c reason says why and no credentials are copied.
 */
DirectBrowseConnection directBrowseConnectionFor(const QOpcUaEndpointDescription &endpoint,
                                                 const QOpcUaAuthenticationInformation &auth)
{
    DirectBrowseConnection connection;
    connection.endpointUrl = endpoint.endpointUrl();

    if (endpoint.securityMode() != QOpcUaEndpointDescription::None) {
        connection.reason = QStringLiteral("security mode is not None");
        return connection;
    }

    switch (auth.authenticationType()) {
    case QOpcUaUserTokenPolicy::TokenType::Anonymous:
        connection.usable = true;
        return connection;
    case QOpcUaUserTokenPolicy::TokenType::Username: {
        if (!hasPlainUserNameToken(endpoint)) {
            connection.reason = QStringLiteral("user token requires an encrypted password");
            return connection;
        }
        const auto credentials = auth.authenticationData().value<std::pair<QString, QString>>();
        connection.userName = credentials.first;
        connection.password = credentials.second;
        connection.usable = true;
        return connection;
    }
    default:
        connection.reason = QStringLiteral("authentication type not supported");
        return connection;
    }
}
