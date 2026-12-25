/**
 * Copyright (C)  2006  Brad Hards <bradh@frogmouth.net>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *   notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *   notice, this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QTest>
#include <QtCrypto>

#ifdef QT_STATICPLUGIN
#include "import_plugins.h"
#endif

#include <memory>
#ifdef QCA_TEST_OPENSSL_PEER
#include <openssl/ssl.h>
#ifdef QCA_TEST_STAPLING
#include <openssl/ocsp.h>
#endif
#endif

class TLSUnitTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanupTestCase();
    void testCipherList();
    void clientAlpn();
    void features();
#ifdef QCA_TEST_OPENSSL_PEER
    void serverAlpn();
#ifdef QCA_TEST_STAPLING
    void stapling();
#endif
    void nativePeer_data();
    void nativePeer();
#endif
    void resetPendingStart_data();
    void resetPendingStart();
    void resetPendingUpdate_data();
    void resetPendingUpdate();
    void restartBeforePendingCompletion_data();
    void restartBeforePendingCompletion();

private:
    QCA::Initializer *m_init;
};

void TLSUnitTest::initTestCase()
{
    m_init = new QCA::Initializer;
#ifdef QCA_TEST_BORINGSSL
    const QString provider = QStringLiteral("qca-ossl");
    for (const char *feature :
         {"tls", "dtls", "dtls-srtp", "rsa", "ed25519", "dh", "aes128-gcm", "hkdf(sha256)", "pkcs12"})
        QVERIFY2(QCA::isSupported(feature, provider), feature);
    for (const char *feature : {"cms", "dsa", "dsa-raw", "aes128-ccm", "aes128-cfb", "ripemd160", "blowfish-cbc"})
        QVERIFY2(!QCA::isSupported(feature, provider), feature);
    QVERIFY(!QCA::PKey::supportedTypes(provider).contains(QCA::PKey::DSA));
    QVERIFY(!QCA::PKey::supportedIOTypes(provider).contains(QCA::PKey::DSA));
#endif
}

void TLSUnitTest::cleanupTestCase()
{
    delete m_init;
}

void TLSUnitTest::features()
{
    const QString provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported("tls", provider))
        QSKIP("No OpenSSL provider");
    QCA::TLS client(nullptr, provider);
    using Feature = QCA::TLSFeature;
    QVERIFY(client.supportsFeature(Feature::ProtocolRange));
    QVERIFY(client.supportsFeature(Feature::KeyingMaterialExporter));
    QVERIFY(!client.supportsFeature(Feature::SRTP));
    QCOMPARE(client.canSetHostName(), client.supportsFeature(Feature::ServerNameIndication));
    QCOMPARE(client.canCompress(), client.supportsFeature(Feature::Compression));
    QVERIFY(client.supportedVersions().contains(QCA::TLS::TLS_v1_2));
    QVERIFY(client.setProtocolRange(QCA::TLS::TLS_v1_2, QCA::TLS::TLS_v1_2));
    QVERIFY(!client.setProtocolRange(QCA::TLS::TLS_v1_3, QCA::TLS::TLS_v1_2));
    QVERIFY(!client.setProtocolRange(QCA::TLS::DTLS_v1_2, QCA::TLS::DTLS_v1_2));
    QVERIFY(!client.setGroups({QStringLiteral("not-a-group")}));
    QVERIFY(!client.setGroups({QStringLiteral("X25519:P-256")}));
    QVERIFY(!client.setGroups({QStringLiteral("X25519"), QStringLiteral("X25519")}));
    if (client.supportsFeature(Feature::NamedGroups)) {
        QVERIFY(!client.supportedGroups().isEmpty());
        QVERIFY(client.setGroups({client.supportedGroups().first()}));
        QVERIFY(client.setGroups({}));
    }
    QVERIFY(client.exportKeyingMaterial("EXPORTER-test", {}, 32).isEmpty());
    QVERIFY(client.session().isNull());
    QVERIFY(!client.sessionResumed());
    QVERIFY(client.negotiatedGroup().isEmpty());
    if (QCA::isSupported("dtls", provider)) {
        QCA::TLS datagram(QCA::TLS::Datagram, nullptr, provider);
        QVERIFY(!datagram.supportsFeature(Feature::ClientALPN));
        QVERIFY(!datagram.supportsFeature(Feature::ServerALPN));
        QVERIFY(!datagram.setServerApplicationProtocols({"imap"}));
        QVERIFY(!datagram.setOcspPolicy(QCA::TLS::OcspPolicy::Required));
        QVERIFY(!datagram.setOcspResponse("test"));
        QVERIFY(!datagram.supportsFeature(Feature::SessionResumption));
        QVERIFY(!datagram.setProtocolRange(QCA::TLS::TLS_v1_2, QCA::TLS::TLS_v1_2));
        QVERIFY(datagram.setProtocolRange(QCA::TLS::DTLS_v1_2, QCA::TLS::DTLS_v1_2));
    }
}

#ifdef QCA_TEST_OPENSSL_PEER
void TLSUnitTest::nativePeer_data()
{
    QTest::addColumn<int>("version");
    QTest::addColumn<QString>("group");
    QTest::newRow("TLS1.2") << int(QCA::TLS::TLS_v1_2) << QString();
    QTest::newRow("TLS1.3") << int(QCA::TLS::TLS_v1_3) << QStringLiteral("X25519");
    QTest::newRow("hybrid") << int(QCA::TLS::TLS_v1_3) << QStringLiteral("X25519MLKEM768");
}

void TLSUnitTest::nativePeer()
{
    QFETCH(int, version);
    QFETCH(QString, group);
    const auto protocol = static_cast<QCA::TLS::Version>(version);
    const QString provider = QStringLiteral("qca-ossl");
    const QString host = QStringLiteral("default.sni.qca.test");
    QCA::CertificateCollection trust;
    const auto root = QCA::Certificate::fromPEMFile(QStringLiteral("tls-certs/root.crt"), nullptr, provider);
    QVERIFY(!root.isNull());
    trust.addCertificate(root);
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_server_method()), SSL_CTX_free);
    QVERIFY(ctx);
    QVERIFY(SSL_CTX_use_certificate_file(ctx.get(), "tls-certs/default.crt", SSL_FILETYPE_PEM) == 1);
    QVERIFY(SSL_CTX_use_PrivateKey_file(ctx.get(), "tls-certs/default.key", SSL_FILETYPE_PEM) == 1);
    QCA::TLSSession token;
    // A single server context keeps the ticket keys. Each pass creates a fresh client.
    enum Pass { Initial, WrongHost, NoTrust, DifferentAlpn, Resume };
    for (int pass = Initial; pass <= Resume; ++pass) {
        QCA::TLS client(nullptr, provider);
        if (!client.supportedVersions().contains(protocol))
            QSKIP("Protocol unavailable");
        if (!group.isEmpty() && !client.supportedGroups().contains(group, Qt::CaseInsensitive))
            QSKIP("Group unavailable");
        QVERIFY(client.setProtocolRange(protocol, protocol));
        if (!group.isEmpty())
            QVERIFY(client.setGroups({group}));
        if (pass != NoTrust)
            client.setTrustedCertificates(trust);
        const bool tickets = client.supportsFeature(QCA::TLSFeature::SessionResumption);
#if defined(QCA_TEST_SESSION_API) && defined(LIBRESSL_VERSION_NUMBER)
        // Keep checking actual resumption under TLS 1.2, even though
        // LibreSSL's SSL_SESSION_is_resumable() always returns zero.
        QCOMPARE(tickets, protocol == QCA::TLS::TLS_v1_2);
#elif defined(QCA_TEST_SESSION_API)
        QVERIFY(tickets);
#endif
        if (pass == DifferentAlpn && !client.setApplicationProtocols({QByteArrayLiteral("other")}))
            continue;
        if (pass != Initial)
            client.setSession(token);
        QSignalSpy received(&client, &QCA::TLS::sessionTicketReceived);
        std::unique_ptr<SSL, decltype(&SSL_free)> peer(SSL_new(ctx.get()), SSL_free);
        QVERIFY(peer);
        SSL_set_bio(peer.get(), BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
        SSL_set_accept_state(peer.get());
        client.startClient(pass == WrongHost ? QStringLiteral("other.test") : host);
        QVERIFY(!client.setProtocolRange(protocol, protocol));
        QVERIFY(!client.setGroups({}));
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
            QCoreApplication::processEvents();
            const auto outgoing = client.readOutgoing();
            if (!outgoing.isEmpty()) {
                QCOMPARE(BIO_write(SSL_get_rbio(peer.get()), outgoing.constData(), int(outgoing.size())),
                         int(outgoing.size()));
                const int result = SSL_do_handshake(peer.get());
                QVERIFY(result == 1 || SSL_get_error(peer.get(), result) == SSL_ERROR_WANT_READ);
            }
            char buffer[16384];
            const int size = BIO_read(SSL_get_wbio(peer.get()), buffer, sizeof(buffer));
            if (size > 0)
                client.writeIncoming(QByteArray(buffer, size));
            if (client.isHandshaken() && SSL_is_init_finished(peer.get())
                && (pass != Initial || !tickets || !received.isEmpty()))
                break;
            QTest::qWait(1);
        }
        QVERIFY(client.isHandshaken());
        QVERIFY(SSL_is_init_finished(peer.get()));
        QCOMPARE(client.version(), protocol);
        QCOMPARE(client.sessionResumed(), pass == Resume && tickets);
        QCOMPARE(SSL_session_reused(peer.get()) == 1, client.sessionResumed());
        QCOMPARE(client.peerIdentityResult(), pass == WrongHost ? QCA::TLS::HostMismatch
            : pass == NoTrust ? QCA::TLS::InvalidCertificate : QCA::TLS::Valid);
        if (pass == Initial && tickets) {
            QVERIFY(!received.isEmpty());
            token = client.session();
            QVERIFY(!token.isNull());
        }
        if (pass == NoTrust) {
            QVERIFY(client.session().isNull());
            QVERIFY(received.isEmpty());
        }
        if (pass == WrongHost || pass == NoTrust)
            continue;
        if (pass == Initial && !group.isEmpty() && client.supportsFeature(QCA::TLSFeature::NegotiatedGroup))
            QCOMPARE(client.negotiatedGroup().toUpper(), group.toUpper());
        if (pass == Initial && client.supportsFeature(QCA::TLSFeature::PeerSignatureAlgorithm))
            QVERIFY(!client.peerSignatureAlgorithm().isEmpty());

        const QByteArray label("EXPORTER-unit-test");
        for (const auto &context : {QByteArray(), QByteArray(""), QByteArray("abc")}) {
            QCA::SecureArray expected(32);
            QVERIFY(SSL_export_keying_material(peer.get(), reinterpret_cast<unsigned char *>(expected.data()), 32,
                    label.constData(), label.size(), reinterpret_cast<const unsigned char *>(context.constData()),
                    context.size(), !context.isNull()) == 1);
            QVERIFY(client.exportKeyingMaterial(label, context, 32) == expected);
        }
        QVERIFY(client.exportKeyingMaterial("EXPORTER-Channel-Binding", {}, 32).isEmpty());
        QVERIFY(client.exportKeyingMaterial("master secret", {}, 32).isEmpty());
        QVERIFY(client.exportKeyingMaterial(label, {}, 4097).isEmpty());
        client.reset();
        QVERIFY(client.session().isNull());
        QVERIFY(!client.sessionResumed());
        QVERIFY(client.negotiatedGroup().isEmpty());
    }
}
#endif

#ifdef QCA_TEST_OPENSSL_PEER
static bool exchange(QCA::TLS &client, QCA::TLS &server, const QString &host)
{
    QSignalSpy clientError(&client, &QCA::TLS::error);
    QSignalSpy serverError(&server, &QCA::TLS::error);
    server.startServer();
    client.startClient(host);
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000 && clientError.isEmpty() && serverError.isEmpty()) {
        QCoreApplication::processEvents();
        if (client.bytesOutgoingAvailable())
            server.writeIncoming(client.readOutgoing());
        if (server.bytesOutgoingAvailable())
            client.writeIncoming(server.readOutgoing());
        if (client.isHandshaken() && server.isHandshaken())
            return true;
    }
    return false;
}

void TLSUnitTest::serverAlpn()
{
    const QString provider = QStringLiteral("qca-ossl");
    QCA::TLS      client(nullptr, provider), server(nullptr, provider);
    using Policy = QCA::TLS::AlpnPolicy;
    if (!server.supportsFeature(QCA::TLSFeature::ServerALPN))
        QSKIP("No server ALPN");
    const auto cert = QCA::Certificate::fromPEMFile(QStringLiteral("tls-certs/default.crt"), nullptr, provider);
    const auto key  = QCA::PrivateKey::fromPEMFile(QStringLiteral("tls-certs/default.key"), {}, nullptr, provider);
    QVERIFY(!key.isNull() && !cert.isNull());
    for (auto policy : {Policy::Optional, Policy::Required}) {
        for (int i = 0; i < 4; ++i) {
            server.reset();
            client.reset();
            if (i != 3) {
                QVERIFY(server.setServerApplicationProtocols({"h2", "http/1.1"}, policy));
                QVERIFY(!server.setServerApplicationProtocols({QByteArray()}));
                QVERIFY(!server.setServerApplicationProtocols({QByteArray(256, 'a')}));
                QVERIFY(!server.setServerApplicationProtocols({}, Policy::Required));
            }
            server.setCertificate(QCA::CertificateChain(cert), key);
            if (i != 1)
                QVERIFY(client.setApplicationProtocols(i == 2 ? QList<QByteArray> {"imap"}
                                                              : QList<QByteArray> {"http/1.1", "h2"}));
            const bool ok = exchange(client, server, QStringLiteral("default.sni.qca.test"));
            QCOMPARE(ok, policy == Policy::Optional || i == 0 || i == 3);
            const QByteArray expected = i == 0 ? QByteArray("h2") : QByteArray();
            QCOMPARE(client.negotiatedApplicationProtocol(), expected);
            QCOMPARE(server.negotiatedApplicationProtocol(), expected);
        }
    }
}
#endif

#ifdef QCA_TEST_STAPLING
void TLSUnitTest::stapling()
{
    using Policy           = QCA::TLS::OcspPolicy;
    using Status           = QCA::TLS::OcspStatus;
    const QString provider = QStringLiteral("qca-ossl");
    const QString host     = QStringLiteral("ocsp.example.test");
    QCA::TLS      client(nullptr, provider), server(nullptr, provider);
    QVERIFY(client.supportsFeature(QCA::TLSFeature::ClientOCSP));
    QVERIFY(server.supportsFeature(QCA::TLSFeature::ServerOCSP));
    const auto              now   = QDateTime::currentDateTimeUtc();
    const auto              caKey = QCA::KeyGenerator().createRSA(2048, 65537, provider);
    const auto              key   = QCA::KeyGenerator().createRSA(2048, 65537, provider);
    QCA::CertificateOptions opts;
    QCA::CertificateInfo    info;
    info.insert(QCA::CommonName, QStringLiteral("Test authority"));
    opts.setInfo(info);
    opts.setAsCA();
    opts.setSerialNumber(QCA::BigInteger(1));
    opts.setValidityPeriod(now.addSecs(-600), now.addDays(1));
    const QCA::Certificate ca(opts, caKey, provider);
    QVERIFY(!ca.isNull());
    QCA::CertificateCollection trust;
    trust.addCertificate(ca);
    info.replace(QCA::CommonName, host);
    info.insert(QCA::DNS, host);
    opts.setInfo(info);
    opts.setAsUser();
    const QCA::CertificateRequest request(opts, key, provider);
    const auto cert = QCA::CertificateAuthority(ca, caKey, provider).signRequest(request, now.addSecs(3600));
    QVERIFY(!cert.isNull());
    auto decode = [](const QByteArray &der) {
        auto *p = reinterpret_cast<const unsigned char *>(der.constData());
        return std::unique_ptr<X509, decltype(&X509_free)>(d2i_X509(nullptr, &p, der.size()), X509_free);
    };
    auto                                                issuer = decode(ca.toDER());
    auto                                                leaf   = decode(cert.toDER());
    const auto                                          secret = caKey.toDER();
    auto                                               *p = reinterpret_cast<const unsigned char *>(secret.constData());
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> signer(d2i_AutoPrivateKey(nullptr, &p, secret.size()),
                                                               EVP_PKEY_free);
    QVERIFY(issuer && leaf && signer);
    auto make = [&](int status, bool stale, bool wrong) -> QByteArray {
        std::unique_ptr<OCSP_BASICRESP, decltype(&OCSP_BASICRESP_free)> basic(OCSP_BASICRESP_new(),
                                                                              OCSP_BASICRESP_free);
        std::unique_ptr<OCSP_CERTID, decltype(&OCSP_CERTID_free)>       id(
            OCSP_cert_to_id(EVP_sha256(), wrong ? issuer.get() : leaf.get(), issuer.get()), OCSP_CERTID_free);
        std::unique_ptr<ASN1_TIME, decltype(&ASN1_TIME_free)> start(X509_gmtime_adj(nullptr, -1800), ASN1_TIME_free);
        std::unique_ptr<ASN1_TIME, decltype(&ASN1_TIME_free)> end(X509_gmtime_adj(nullptr, stale ? -900 : 900),
                                                                  ASN1_TIME_free);
        if (!basic || !id || !start || !end ||
            !OCSP_basic_add1_status(basic.get(),
                                    id.get(),
                                    status,
                                    0,
                                    status == V_OCSP_CERTSTATUS_REVOKED ? start.get() : nullptr,
                                    start.get(),
                                    end.get()) ||
            OCSP_basic_sign(basic.get(), issuer.get(), signer.get(), EVP_sha256(), nullptr, OCSP_NOCERTS) != 1)
            return {};
        std::unique_ptr<OCSP_RESPONSE, decltype(&OCSP_RESPONSE_free)> response(
            OCSP_response_create(OCSP_RESPONSE_STATUS_SUCCESSFUL, basic.get()), OCSP_RESPONSE_free);
        if (!response)
            return {};
        unsigned char *data = nullptr;
        const int      size = i2d_OCSP_RESPONSE(response.get(), &data);
        QByteArray     out(reinterpret_cast<const char *>(data), size);
        OPENSSL_free(data);
        return out;
    };
    const auto good = make(V_OCSP_CERTSTATUS_GOOD, false, false);
    QVERIFY(!good.isEmpty());
    auto tampered                 = good;
    tampered[tampered.size() - 1] = char(tampered.back() ^ 1);
    for (auto version : {QCA::TLS::TLS_v1_2, QCA::TLS::TLS_v1_3}) {
        if (!client.supportedVersions().contains(version))
            continue;
        auto check = [&](Policy policy, const QByteArray &response, Status expected, bool accepted) {
            server.reset();
            client.reset();
            QCOMPARE(client.ocspStatus(), Status::NotChecked);
            QVERIFY(client.peerOcspResponse().isEmpty());
            QVERIFY(client.setProtocolRange(version, version));
            client.setTrustedCertificates(trust);
            QVERIFY(client.setOcspPolicy(policy));
            server.setCertificate(QCA::CertificateChain(cert), key);
            QVERIFY(server.setOcspResponse(response));
            const bool ok = exchange(client, server, host);
            QCOMPARE(client.ocspStatus(), expected);
            QCOMPARE(ok, accepted);
            QCOMPARE(client.peerOcspResponse(), policy == Policy::Disabled ? QByteArray() : response);
        };
        check(Policy::Disabled, good, Status::NotChecked, true);
        check(Policy::IfPresent, {}, Status::Missing, true);
        check(Policy::Required, {}, Status::Missing, false);
        check(Policy::Required, good, Status::Good, true);
        check(Policy::IfPresent, tampered, Status::Invalid, false);
        check(Policy::Required, good + "x", Status::Invalid, false);
        check(Policy::Required, make(V_OCSP_CERTSTATUS_GOOD, false, true), Status::Invalid, false);
        check(Policy::Required, make(V_OCSP_CERTSTATUS_GOOD, true, false), Status::Stale, false);
        check(Policy::IfPresent, make(V_OCSP_CERTSTATUS_REVOKED, false, false), Status::Revoked, false);
        check(Policy::Required, make(V_OCSP_CERTSTATUS_UNKNOWN, false, false), Status::Unknown, false);
    }
}
#endif

void TLSUnitTest::clientAlpn()
{
    const QString provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported("tls", provider))
        QSKIP("No OpenSSL provider");
    QCA::TLS tls(nullptr, provider);
    if (!tls.setApplicationProtocols({QByteArrayLiteral("imap")}))
        QSKIP("No client ALPN support");
    QVERIFY(!tls.setApplicationProtocols({QByteArray()}));
    QVERIFY(!tls.setApplicationProtocols({QByteArray(256, 'a')}));
    QList<QByteArray> oversized;
    for (int i = 0; i < 256; ++i)
        oversized.append(QByteArray(255, 'a'));
    QVERIFY(!tls.setApplicationProtocols(oversized));
    const auto extension = QByteArray::fromHex("00100007000504696d6170");
    tls.startClient(QStringLiteral("example.test"));
    QTRY_VERIFY(tls.bytesOutgoingAvailable() > 0);
    QVERIFY(tls.readOutgoing().contains(extension));
    QVERIFY(tls.negotiatedApplicationProtocol().isEmpty());
    tls.reset();
    tls.startClient(QStringLiteral("example.test"));
    QTRY_VERIFY(tls.bytesOutgoingAvailable() > 0);
    QVERIFY(!tls.readOutgoing().contains(extension));
}

void TLSUnitTest::resetPendingStart_data()
{
    QTest::addColumn<int>("mode");
    QTest::newRow("tls") << int(QCA::TLS::Stream);
    QTest::newRow("dtls") << int(QCA::TLS::Datagram);
}

void TLSUnitTest::resetPendingStart()
{
    QFETCH(int, mode);
    const QString provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported(mode == QCA::TLS::Stream ? "tls" : "dtls", provider))
        QSKIP("The OpenSSL provider does not support this TLS mode");
    QCA::TLS   tls(static_cast<QCA::TLS::Mode>(mode), nullptr, provider);
    QSignalSpy outgoing(&tls, &QCA::TLS::readyReadOutgoing);
    QSignalSpy errors(&tls, &QCA::TLS::error);
    tls.startClient(QStringLiteral("localhost"));
    tls.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::processEvents();
    QCOMPARE(outgoing.count(), 0);
    QCOMPARE(errors.count(), 0);
    QVERIFY(!tls.isHandshaken());
}

void TLSUnitTest::resetPendingUpdate_data()
{
    resetPendingStart_data();
}

void TLSUnitTest::resetPendingUpdate()
{
    QFETCH(int, mode);
    const QString provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported(mode == QCA::TLS::Stream ? "tls" : "dtls", provider))
        QSKIP("The OpenSSL provider does not support this TLS mode");
    QCA::TLS   tls(static_cast<QCA::TLS::Mode>(mode), nullptr, provider);
    QSignalSpy outgoing(&tls, &QCA::TLS::readyReadOutgoing);
    QSignalSpy errors(&tls, &QCA::TLS::error);
    tls.startClient(QStringLiteral("localhost"));
    // Deliver the start completion. The first update's completion remains queued.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    tls.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::processEvents();
    QCOMPARE(outgoing.count(), 0);
    QCOMPARE(errors.count(), 0);
    QVERIFY(!tls.isHandshaken());
}

void TLSUnitTest::restartBeforePendingCompletion_data()
{
    resetPendingStart_data();
}

void TLSUnitTest::restartBeforePendingCompletion()
{
    QFETCH(int, mode);
    const QString provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported(mode == QCA::TLS::Stream ? "tls" : "dtls", provider))
        QSKIP("The OpenSSL provider does not support this TLS mode");
    QCA::TLS   tls(static_cast<QCA::TLS::Mode>(mode), nullptr, provider);
    QSignalSpy outgoing(&tls, &QCA::TLS::readyReadOutgoing);
    QSignalSpy errors(&tls, &QCA::TLS::error);
    tls.startClient(QStringLiteral("localhost"));
    tls.reset();
    tls.startClient(QStringLiteral("localhost"));
    QTRY_COMPARE(outgoing.count(), 1);
    QVERIFY(!tls.readOutgoing().isEmpty());
    QCOMPARE(errors.count(), 0);
    tls.reset();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::processEvents();
    QCOMPARE(errors.count(), 0);
}

void TLSUnitTest::testCipherList()
{
    if (!QCA::isSupported("tls", QStringLiteral("qca-ossl")))
        qWarning("TLS not supported for qca-ossl");
    else {
        std::unique_ptr<QCA::TLS> tls(new QCA::TLS(QCA::TLS::Stream, nullptr, QStringLiteral("qca-ossl")));

        // It seems recent openssl removed some insecure TLS<=1.1 ciphers suites. So no tests.
        QStringList cipherList = tls->supportedCipherSuites(QCA::TLS::TLS_v1_2);
        QVERIFY(cipherList.contains(QStringLiteral("TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256")));
#ifdef QCA_TEST_BORINGSSL
        QVERIFY(!cipherList.contains(QStringLiteral("TLS_DHE_RSA_WITH_AES_256_CBC_SHA")));
#else
        QVERIFY(cipherList.contains(QStringLiteral("TLS_DHE_RSA_WITH_AES_256_CBC_SHA")));
        QVERIFY(cipherList.contains(QStringLiteral("TLS_DHE_RSA_WITH_AES_128_CBC_SHA")));
#endif
        QVERIFY(cipherList.contains(QStringLiteral("TLS_RSA_WITH_AES_256_CBC_SHA")));
        QVERIFY(cipherList.contains(QStringLiteral("TLS_RSA_WITH_AES_128_CBC_SHA")));
        QVERIFY(!cipherList.contains(QStringLiteral("TLS_AES_128_GCM_SHA256")));
        QVERIFY(!cipherList.contains(QStringLiteral("TLS_KRB5_WITH_IDEA_CBC_SHA")));
        QVERIFY(!cipherList.contains(QStringLiteral("DHE-RSA-CAMELLIA128-SHA256")));

        cipherList = tls->supportedCipherSuites(QCA::TLS::TLS_v1_3);
        QVERIFY(cipherList.contains(QStringLiteral("TLS_AES_128_GCM_SHA256")));

        cipherList = tls->supportedCipherSuites(QCA::TLS::DTLS_v1_2);
        QVERIFY(cipherList.contains(QStringLiteral("TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256")));
        QVERIFY(!cipherList.contains(QStringLiteral("TLS_AES_128_GCM_SHA256")));
        QVERIFY(tls->supportedCipherSuites(QCA::TLS::DTLS_v1_3).isEmpty());

        // openSUSE TW OpenSSL 1.1 does not have this
        // QVERIFY( cipherList.contains("TLS_DHE_DSS_WITH_AES_256_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_RSA_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_DSS_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_WITH_AES_128_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_DSS_WITH_AES_128_CBC_SHA") );

        // Fedora 26 openssl has no this cipher suites.
        // QVERIFY( cipherList.contains("TLS_RSA_WITH_RC4_128_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_WITH_RC4_128_MD5") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_RC4_128_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_RC4_128_MD5") );

        // Fedora 20 openssl has no this cipher suites.
        // I just believe that F20 has the most strict patent rules
        // and Fedora list is the minimal default list.
        // It should fit for every openssl distribuition.

        // QVERIFY( cipherList.contains("TLS_DHE_RSA_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_DSS_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_RSA_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_DHE_DSS_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("TLS_RSA_EXPORT_WITH_RC2_CBC_40_MD5") );
        // QVERIFY( cipherList.contains("TLS_RSA_EXPORT_WITH_RC4_40_MD5") );

        // OpenSSL 1.1 in openSUSE TW has it disabled by default
        // cipherList = tls->supportedCipherSuites(QCA::TLS::SSL_v3);
        // QVERIFY( cipherList.contains("SSL_DHE_RSA_WITH_AES_256_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_DSS_WITH_AES_256_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_AES_256_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_RSA_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_DSS_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_3DES_EDE_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_RSA_WITH_AES_128_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_DSS_WITH_AES_128_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_AES_128_CBC_SHA") );

        // Fedora 22 has no SSL_RSA_WITH_RC4_128_MD5
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_RC4_128_MD5") );

        // QVERIFY( cipherList.contains("SSL_DHE_RSA_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_DSS_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_WITH_DES_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_RSA_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_DHE_DSS_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_EXPORT_WITH_DES40_CBC_SHA") );
        // QVERIFY( cipherList.contains("SSL_RSA_EXPORT_WITH_RC2_CBC_40_MD5") );
        // QVERIFY( cipherList.contains("SSL_RSA_EXPORT_WITH_RC4_40_MD5") );

        // Debian testing (jessie) has no these ciphers. So disable them.

        // cipherList = tls->supportedCipherSuites(QCA::TLS::SSL_v2);
        // QVERIFY( cipherList.contains("SSL_CK_DES_192_EDE3_CBC_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_RC4_128_EXPORT40_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_RC2_128_CBC_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_RC4_128_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_DES_64_CBC_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_RC2_128_CBC_EXPORT40_WITH_MD5") );
        // QVERIFY( cipherList.contains("SSL_CK_RC4_128_EXPORT40_WITH_MD5") );
    }
}

QTEST_MAIN(TLSUnitTest)

#include "tlsunittest.moc"
