/*
 * Copyright (C) 2004-2007  Justin Karneges <justin@affinix.com>
 * Copyright (C) 2004-2006  Brad Hards <bradh@frogmouth.net>
 * Copyright (C) 2013-2016  Ivan Romanov <drizt@land.ru>
 * Copyright (C) 2017       Fabian Vogt <fabian@ritter-vogt.de>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA
 *
 */

#pragma once

#include <memory>
#include <openssl/ssl.h>
#include <qcaprovider.h>

using namespace QCA;

namespace opensslQCAPlugin {

QStringList supportedOsslSRTPProfiles();

class OsslSession final : public TLSSessionContext
{
    Q_OBJECT
public:
    explicit OsslSession(Provider *p) : TLSSessionContext(p) {}
    Provider::Context *clone() const override
    {
        auto *copy = new OsslSession(provider());
        copy->ticket = ticket;
        copy->chain = chain;
        copy->host = host;
        copy->alpn = alpn;
        copy->groups = groups;
        return copy;
    }
    std::shared_ptr<SSL_SESSION> ticket;
    CertificateChain chain;
    QString host;
    QByteArray alpn;
    QStringList groups;
};

class BaseOsslTLSContext : public TLSContext
{
    Q_OBJECT
public:
    enum
    {
        Good,
        TryAgain,
        Bad
    };
    enum
    {
        Idle,
        Connect,
        Accept,
        Handshake,
        Active,
        Closing
    };

    bool        applyConstraints();
    bool        constraintSSF = true;
    int         constraintMin = 128, constraintMax = -1;
    QStringList constraintSuites;

    bool serv; // true if we are acting as a server
    int  mode;

    CertificateCollection trusted;
    Certificate           cert, peercert; // TODO: support cert chains
    PrivateKey            key;
    QString               targetHostName;
    QByteArray            alpnOffer;
    QString               receivedHostName;
    QStringList           srtpProfiles;
    bool                  clientHelloSeen;

    Result  result_result;
    int     result_encoded;
    quint64 resultsGeneration = 0;

    SSL              *ssl;
    const SSL_METHOD *method;
    SSL_CTX          *context;
    BIO              *rbio, *wbio;
    Validity          vr;
    bool              v_eof;

    BaseOsslTLSContext(Provider *p, const QString &type);
    ~BaseOsslTLSContext() override;
    Provider::Context *clone() const override;

    void reset() override;
    bool supportsFeature(TLSFeature feature) const override;
    QList<TLS::Version> supportedVersions() const override;
    bool setProtocolRange(TLS::Version minimum, TLS::Version maximum) override;
    QStringList supportedGroups() const override;
    bool setGroups(const QStringList &groups) override;
    SecureArray exportKeyingMaterial(const QByteArray &label, const QByteArray &context, int length) const override;
    TLSSessionContext *takeSession() override;

    int minimumVersion = 0, maximumVersion = 0;
    QStringList selectedGroups;
    std::shared_ptr<SSL_SESSION> offeredTicket, pendingTicket;
    CertificateChain verifiedChain;
    void setClientAlpn(const QByteArray &wireList) override { alpnOffer = wireList; }
    QByteArray selectedAlpn() const override;
    bool                         setServerAlpn(const QByteArray &list, TLS::AlpnPolicy policy) override;
    bool                         setOcspPolicy(TLS::OcspPolicy policy) override;
    bool                         setOcspResponse(const QByteArray &der) override;
    TLS::OcspStatus              ocspStatus() const override
    {
        return ocspResult;
    }
    QByteArray peerOcspResponse() const override
    {
        return peerStaple;
    }

    QByteArray      serverAlpn, staple, peerStaple;
    TLS::AlpnPolicy alpnPolicy = TLS::AlpnPolicy::Optional;
    TLS::OcspPolicy ocspPolicy = TLS::OcspPolicy::Disabled;
    TLS::OcspStatus ocspResult = TLS::OcspStatus::NotChecked;
    static int selectAlpn(SSL *, const unsigned char **, unsigned char *, const unsigned char *, unsigned int, void *);
    static int statusCallback(SSL *, void *);

    // dummy verification function for SSL_set_verify()
    static int ssl_verify_callback(int preverify_ok, X509_STORE_CTX *x509_ctx);
    static int ssl_error_callback(const char *message, size_t len, void *user_data);
    static int ssl_client_hello_callback(SSL *ssl, int *alert, void *user_data);
#ifdef OPENSSL_IS_BORINGSSL
    static ssl_select_cert_result_t ssl_select_certificate_callback(const SSL_CLIENT_HELLO *hello);
#endif
    static int ssl_servername_callback(SSL *ssl, int *alert, void *user_data);

    QStringList                   supportedCipherSuites(const TLS::Version &version) const override;
    int                           maxSSF() const override;
    void                          setConstraints(int minSSF, int maxSSF) override;
    void                          setConstraints(const QStringList &cipherSuiteList) override;
    void                          setup(bool serverMode, const QString &hostName, bool compress) override;
    void                          setTrustedCertificates(const CertificateCollection &_trusted) override;
    void                          setIssuerList(const QList<CertificateInfoOrdered> &issuerList) override;
    void                          setCertificate(const CertificateChain &_cert, const PrivateKey &_key) override;
    void                          setSessionId(const TLSSessionContext &id) override;
    bool                          clientHelloReceived() const override;
    bool                          serverHelloReceived() const override;
    QString                       hostName() const override;
    QStringList                   channelBindingTypes() const override;
    QByteArray                    channelBinding(const QString &type) const override;
    QStringList                   supportedSRTPProfiles() const override;
    void                          setSRTPProfiles(const QStringList &profiles) override;
    QString                       selectedSRTPProfile() const override;
    TLS::SRTPKeyingMaterial       srtpKeyingMaterial() const override;
    bool                          certificateRequested() const override;
    QList<CertificateInfoOrdered> issuerList() const override;
    SessionInfo                   sessionInfo() const override;
    bool                          waitForResultsReady(int msecs) override;
    Result                        result() const override;
    int                           encoded() const override;
    bool                          eof() const override;
    Validity                      peerCertificateValidity() const override;
    CertificateChain              peerCertificateChain() const override;
    void                          shutdown() override;
    QByteArray                    unprocessed() override;

    virtual BIO *makeWriteBIO();
    virtual BIO *makeReadBIO();

    void           doResultsReady();
    bool           init();
    bool           applyCertificate();
    static QString clientHelloHostName(SSL *ssl);
    bool           pauseForClientHello(SSL *ssl);
    void           getCert();
    int            doConnect();
    int            doAccept();
    int            doHandshake();
    int            doShutdown();
    QByteArray     readOutgoing();
};

}
