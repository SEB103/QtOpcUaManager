#ifndef DIRECTBROWSECONNECTION_H
#define DIRECTBROWSECONNECTION_H

#include <QOpcUaAuthenticationInformation>
#include <QOpcUaEndpointDescription>
#include <QString>

/**
 * Connection data for the traversal's own open62541 Browse session. Never
 * serialized: it may carry the session password.
 */
struct DirectBrowseConnection
{
    /** Endpoint URL of the live Qt session. */
    QString endpointUrl;
    /** User name; empty for anonymous login. */
    QString userName;
    /** Password of \a userName; empty for anonymous login. */
    QString password;
    /** Whether the direct Browse path may be used for this session. */
    bool usable = false;
    /** Why the direct path is not used; empty when usable. */
    QString reason;
};

/**
 * Returns the direct Browse connection for a session on \a endpoint with \a auth:
 * usable only for security mode None with anonymous login or a user name token
 * that sends the password unencrypted.
 */
DirectBrowseConnection directBrowseConnectionFor(const QOpcUaEndpointDescription &endpoint,
                                                 const QOpcUaAuthenticationInformation &auth);

#endif // DIRECTBROWSECONNECTION_H
