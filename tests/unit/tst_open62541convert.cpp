// Unit test for the open62541 <-> Qt OPC UA conversions used by the direct
// Browse path and for the rule that decides whether the direct path may be
// used for a session.

#include <QtTest>

#include <QOpcUaAuthenticationInformation>
#include <QOpcUaEndpointDescription>
#include <QOpcUaLocalizedText>
#include <QOpcUaQualifiedName>
#include <QOpcUaUserTokenPolicy>
#include <QUuid>
#include <QtOpcUa/qopcuatype.h>

#include <open62541/types.h>

#include "core/directbrowseconnection.h"
#include "core/open62541convert.h"

namespace {

const QString kNonePolicy = QStringLiteral("http://opcfoundation.org/UA/SecurityPolicy#None");
const QString kBasic256Sha256 =
    QStringLiteral("http://opcfoundation.org/UA/SecurityPolicy#Basic256Sha256");

/*!
 * \internal
 * \brief Returns a user token policy of \a type with the security policy \a policy.
 * \param type Token type.
 * \param policy Security policy URI of the token; empty means the endpoint's policy.
 */
QOpcUaUserTokenPolicy tokenPolicy(QOpcUaUserTokenPolicy::TokenType type, const QString &policy)
{
    QOpcUaUserTokenPolicy token;
    token.setTokenType(type);
    token.setSecurityPolicy(policy);
    return token;
}

/*!
 * \internal
 * \brief Returns an endpoint with security \a mode offering anonymous login and
 * a user name token whose security policy is \a userTokenPolicy.
 * \param mode Message security mode of the endpoint.
 * \param userTokenPolicy Security policy URI of the user name token.
 */
QOpcUaEndpointDescription endpoint(QOpcUaEndpointDescription::MessageSecurityMode mode,
                                   const QString &userTokenPolicy)
{
    QOpcUaEndpointDescription description;
    description.setEndpointUrl(QStringLiteral("opc.tcp://10.0.0.1:4840"));
    description.setSecurityMode(mode);
    description.setSecurityPolicy(mode == QOpcUaEndpointDescription::None ? kNonePolicy
                                                                           : kBasic256Sha256);
    description.setUserIdentityTokens(
        {tokenPolicy(QOpcUaUserTokenPolicy::TokenType::Anonymous, QString()),
         tokenPolicy(QOpcUaUserTokenPolicy::TokenType::Username, userTokenPolicy)});
    return description;
}

/*!
 * \internal
 * \brief Returns a GUID NodeId with fixed data in namespace 2.
 */
UA_NodeId guidNodeId()
{
    UA_Guid guid;
    guid.data1 = 0x72962B91;
    guid.data2 = 0xFA75;
    guid.data3 = 0x4AE6;
    const UA_Byte data4[8] = {0x8D, 0x28, 0xB4, 0x04, 0xDC, 0x7D, 0xAF, 0x63};
    for (int i = 0; i < 8; ++i)
        guid.data4[i] = data4[i];
    return UA_NODEID_GUID(2, guid);
}

/*!
 * \internal
 * \brief Returns \c true when fromQtNodeId(toQtNodeId(\a id)) equals \a id.
 * \param id NodeId to convert both ways.
 */
bool roundTrips(const UA_NodeId &id)
{
    UA_NodeId back;
    UA_NodeId_init(&back);
    const bool parsed = Open62541Convert::fromQtNodeId(Open62541Convert::toQtNodeId(id), &back);
    const bool equal = parsed && UA_NodeId_equal(&id, &back);
    UA_NodeId_clear(&back);
    return equal;
}

} // namespace

/*! Verifies Open62541Convert and directBrowseConnectionFor(). */
class Open62541ConvertTest : public QObject
{
    Q_OBJECT

private slots:
    /*! A numeric NodeId gets Qt's string format. */
    void numericNodeIdMatchesQt();
    /*! A string NodeId gets Qt's string format. */
    void stringNodeIdMatchesQt();
    /*! A GUID NodeId gets Qt's string format. */
    void guidNodeIdMatchesQt();
    /*! An opaque NodeId gets Qt's string format. */
    void opaqueNodeIdMatchesQt();
    /*! Every NodeId kind survives the round trip through Qt's format. */
    void roundTripsQtNodeIds();
    /*! An unparsable string is rejected. */
    void rejectsGarbage();
    /*! Every field of a ReferenceDescription is converted. */
    void convertsReference();
    /*! None with anonymous login may use the direct path. */
    void eligibleAnonymousNone();
    /*! None with a plain user name token may use the direct path. */
    void eligiblePlainUserName();
    /*! A user name token with an encrypted password needs Qt. */
    void rejectsEncryptedUserToken();
    /*! A signed endpoint needs Qt. */
    void rejectsSignMode();
    /*! Certificate login needs Qt. */
    void rejectsCertificateAuth();
};

void Open62541ConvertTest::numericNodeIdMatchesQt()
{
    const QString converted = Open62541Convert::toQtNodeId(UA_NODEID_NUMERIC(0, 47));
    QCOMPARE(converted, QOpcUa::nodeIdFromInteger(0, 47));
    QCOMPARE(converted, QStringLiteral("ns=0;i=47"));
}

void Open62541ConvertTest::stringNodeIdMatchesQt()
{
    const QString identifier = QStringLiteral("|var|AOPT690 480x1280.Application.V_HMI");
    UA_NodeId id = UA_NODEID_STRING_ALLOC(4, identifier.toUtf8().constData());
    QCOMPARE(Open62541Convert::toQtNodeId(id), QOpcUa::nodeIdFromString(4, identifier));
    UA_NodeId_clear(&id);
}

void Open62541ConvertTest::guidNodeIdMatchesQt()
{
    const QUuid uuid(0x72962B91, 0xFA75, 0x4AE6, 0x8D, 0x28, 0xB4, 0x04, 0xDC, 0x7D, 0xAF, 0x63);
    QCOMPARE(Open62541Convert::toQtNodeId(guidNodeId()), QOpcUa::nodeIdFromGuid(2, uuid));
}

void Open62541ConvertTest::opaqueNodeIdMatchesQt()
{
    const QByteArray bytes("\x01\x02\xFFopaque", 9);
    UA_NodeId id = UA_NODEID_BYTESTRING_ALLOC(3, "");
    UA_ByteString_clear(&id.identifier.byteString);
    UA_ByteString_allocBuffer(&id.identifier.byteString, size_t(bytes.size()));
    memcpy(id.identifier.byteString.data, bytes.constData(), size_t(bytes.size()));
    QCOMPARE(Open62541Convert::toQtNodeId(id), QOpcUa::nodeIdFromByteString(3, bytes));
    UA_NodeId_clear(&id);
}

void Open62541ConvertTest::roundTripsQtNodeIds()
{
    QVERIFY(roundTrips(UA_NODEID_NUMERIC(0, 85)));
    UA_NodeId stringId = UA_NODEID_STRING_ALLOC(4, "|var|PLC.App.V_HMI.stButton");
    QVERIFY(roundTrips(stringId));
    UA_NodeId_clear(&stringId);
    QVERIFY(roundTrips(guidNodeId()));
    UA_NodeId opaque = UA_NODEID_BYTESTRING_ALLOC(5, "raw-bytes");
    QVERIFY(roundTrips(opaque));
    UA_NodeId_clear(&opaque);
}

void Open62541ConvertTest::rejectsGarbage()
{
    UA_NodeId id;
    UA_NodeId_init(&id);
    QVERIFY(!Open62541Convert::fromQtNodeId(QStringLiteral("xyz"), &id));
    UA_NodeId_clear(&id);
}

void Open62541ConvertTest::convertsReference()
{
    UA_ReferenceDescription reference;
    UA_ReferenceDescription_init(&reference);
    reference.referenceTypeId = UA_NODEID_NUMERIC(0, 47);
    reference.isForward = true;
    reference.nodeId.nodeId = UA_NODEID_STRING_ALLOC(4, "|var|A.B");
    reference.nodeId.namespaceUri = UA_STRING_ALLOC("urn:remote");
    reference.nodeId.serverIndex = 2;
    reference.browseName = UA_QUALIFIEDNAME_ALLOC(4, "B");
    reference.displayName = UA_LOCALIZEDTEXT_ALLOC("en", "B display");
    reference.nodeClass = UA_NODECLASS_VARIABLE;
    reference.typeDefinition.nodeId = UA_NODEID_NUMERIC(0, 63);

    const QOpcUaReferenceDescription converted = Open62541Convert::toQtReference(reference);
    QCOMPARE(converted.refTypeId(), QStringLiteral("ns=0;i=47"));
    QVERIFY(converted.isForwardReference());
    QCOMPARE(converted.targetNodeId().nodeId(), QStringLiteral("ns=4;s=|var|A.B"));
    QCOMPARE(converted.targetNodeId().namespaceUri(), QStringLiteral("urn:remote"));
    QCOMPARE(converted.targetNodeId().serverIndex(), quint32(2));
    QCOMPARE(converted.browseName().namespaceIndex(), quint16(4));
    QCOMPARE(converted.browseName().name(), QStringLiteral("B"));
    QCOMPARE(converted.displayName().locale(), QStringLiteral("en"));
    QCOMPARE(converted.displayName().text(), QStringLiteral("B display"));
    QCOMPARE(converted.nodeClass(), QOpcUa::NodeClass::Variable);
    QCOMPARE(converted.typeDefinition().nodeId(), QStringLiteral("ns=0;i=63"));
    QCOMPARE(converted.typeDefinition().serverIndex(), quint32(0));
    UA_ReferenceDescription_clear(&reference);
}

void Open62541ConvertTest::eligibleAnonymousNone()
{
    QOpcUaAuthenticationInformation auth;
    auth.setAnonymousAuthentication();
    const DirectBrowseConnection connection =
        directBrowseConnectionFor(endpoint(QOpcUaEndpointDescription::None, kNonePolicy), auth);
    QVERIFY(connection.usable);
    QVERIFY(connection.reason.isEmpty());
    QCOMPARE(connection.endpointUrl, QStringLiteral("opc.tcp://10.0.0.1:4840"));
    QVERIFY(connection.userName.isEmpty());
}

void Open62541ConvertTest::eligiblePlainUserName()
{
    QOpcUaAuthenticationInformation auth;
    auth.setUsernameAuthentication(QStringLiteral("operator"), QStringLiteral("secret"));
    const DirectBrowseConnection connection =
        directBrowseConnectionFor(endpoint(QOpcUaEndpointDescription::None, kNonePolicy), auth);
    QVERIFY(connection.usable);
    QCOMPARE(connection.userName, QStringLiteral("operator"));
    QCOMPARE(connection.password, QStringLiteral("secret"));
}

void Open62541ConvertTest::rejectsEncryptedUserToken()
{
    QOpcUaAuthenticationInformation auth;
    auth.setUsernameAuthentication(QStringLiteral("operator"), QStringLiteral("secret"));
    const DirectBrowseConnection connection = directBrowseConnectionFor(
        endpoint(QOpcUaEndpointDescription::None, kBasic256Sha256), auth);
    QVERIFY(!connection.usable);
    QCOMPARE(connection.reason, QStringLiteral("user token requires an encrypted password"));
}

void Open62541ConvertTest::rejectsSignMode()
{
    QOpcUaAuthenticationInformation auth;
    auth.setAnonymousAuthentication();
    const DirectBrowseConnection connection =
        directBrowseConnectionFor(endpoint(QOpcUaEndpointDescription::Sign, kNonePolicy), auth);
    QVERIFY(!connection.usable);
    QCOMPARE(connection.reason, QStringLiteral("security mode is not None"));
}

void Open62541ConvertTest::rejectsCertificateAuth()
{
    QOpcUaAuthenticationInformation auth;
    auth.setCertificateAuthentication();
    const DirectBrowseConnection connection =
        directBrowseConnectionFor(endpoint(QOpcUaEndpointDescription::None, kNonePolicy), auth);
    QVERIFY(!connection.usable);
    QCOMPARE(connection.reason, QStringLiteral("authentication type not supported"));
}

QTEST_GUILESS_MAIN(Open62541ConvertTest)

#include "tst_open62541convert.moc"
