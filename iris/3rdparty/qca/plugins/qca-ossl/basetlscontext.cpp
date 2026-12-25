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

#include "basetlscontext.h"

#include "certcontext.h"
#include "pkeycontext.h"
#include "utils.h"

#include <QDebug>
#include <QTimer>
#include <QUrl>
#include <QVarLengthArray>

#include <openssl/err.h>
#ifdef HAVE_OPENSSL_STAPLING
#include <openssl/ocsp.h>
#endif
#include <openssl/srtp.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>

namespace opensslQCAPlugin {

namespace {

struct SRTPProfileInfo
{
    const char   *qcaName;
    const char   *opensslName;
    unsigned long id;
    int           masterKeyLength;
    int           masterSaltLength;
};

// Public QCA names follow the IANA DTLS-SRTP registry.  OpenSSL uses
// historical shortened names for the two RFC 5764 AES-CM profiles and a
// prefixed name for the RFC 8723 double profiles.
static const SRTPProfileInfo srtpProfileInfo[] = {
    {"SRTP_AES128_CM_HMAC_SHA1_80", "SRTP_AES128_CM_SHA1_80", 0x0001, 16, 14},
    {"SRTP_AES128_CM_HMAC_SHA1_32", "SRTP_AES128_CM_SHA1_32", 0x0002, 16, 14},
    {"SRTP_AEAD_AES_128_GCM", "SRTP_AEAD_AES_128_GCM", 0x0007, 16, 12},
    {"SRTP_AEAD_AES_256_GCM", "SRTP_AEAD_AES_256_GCM", 0x0008, 32, 12},
    {"DOUBLE_AEAD_AES_128_GCM_AEAD_AES_128_GCM", "SRTP_DOUBLE_AEAD_AES_128_GCM_AEAD_AES_128_GCM", 0x0009, 32, 24},
    {"DOUBLE_AEAD_AES_256_GCM_AEAD_AES_256_GCM", "SRTP_DOUBLE_AEAD_AES_256_GCM_AEAD_AES_256_GCM", 0x000a, 64, 24},
    {"SRTP_ARIA_128_CTR_HMAC_SHA1_80", "SRTP_ARIA_128_CTR_HMAC_SHA1_80", 0x000b, 16, 14},
    {"SRTP_ARIA_128_CTR_HMAC_SHA1_32", "SRTP_ARIA_128_CTR_HMAC_SHA1_32", 0x000c, 16, 14},
    {"SRTP_ARIA_256_CTR_HMAC_SHA1_80", "SRTP_ARIA_256_CTR_HMAC_SHA1_80", 0x000d, 32, 14},
    {"SRTP_ARIA_256_CTR_HMAC_SHA1_32", "SRTP_ARIA_256_CTR_HMAC_SHA1_32", 0x000e, 32, 14},
    {"SRTP_AEAD_ARIA_128_GCM", "SRTP_AEAD_ARIA_128_GCM", 0x000f, 16, 12},
    {"SRTP_AEAD_ARIA_256_GCM", "SRTP_AEAD_ARIA_256_GCM", 0x0010, 32, 12},
};

const SRTPProfileInfo *srtpProfileByQCAName(const QString &name)
{
    for (const SRTPProfileInfo &profile : srtpProfileInfo) {
        if (name == QLatin1String(profile.qcaName))
            return &profile;
    }
    return nullptr;
}

const SRTPProfileInfo *srtpProfileById(unsigned long id)
{
    for (const SRTPProfileInfo &profile : srtpProfileInfo) {
        if (profile.id == id)
            return &profile;
    }
    return nullptr;
}

SecureArray secureSlice(const SecureArray &source, int offset, int length)
{
    if (offset < 0 || length < 0 || offset + length > source.size())
        return SecureArray();

    SecureArray result(length);
    if (length > 0)
        std::memcpy(result.data(), source.constData() + offset, static_cast<size_t>(length));
    return result;
}

} // namespace

BaseOsslTLSContext::BaseOsslTLSContext(Provider *p, const QString &type)
    : TLSContext(p, type)
{
    ssl     = nullptr;
    context = nullptr;
    rbio    = nullptr;
    wbio    = nullptr;
    reset();
}

BaseOsslTLSContext::~BaseOsslTLSContext()
{
    // usually implementation should call reset() in its destructor
}

Provider::Context *BaseOsslTLSContext::clone() const
{
    return nullptr;
}

bool BaseOsslTLSContext::supportsFeature(TLSFeature feature) const
{
    switch (feature) {
#ifdef HAVE_OPENSSL_SERVER_ALPN
    case TLSFeature::ServerALPN:
        return type() == QLatin1String("tls");
#endif
#ifdef HAVE_OPENSSL_STAPLING
    case TLSFeature::ClientOCSP:
    case TLSFeature::ServerOCSP:
        return type() == QLatin1String("tls");
#endif
#ifdef HAVE_OPENSSL_CLIENT_ALPN
    case TLSFeature::ClientALPN:
        return type() == QLatin1String("tls");
#endif
#if defined(HAVE_SSL_SESSION_DUP) && defined(HAVE_SSL_SESSION_IS_RESUMABLE)
    case TLSFeature::SessionResumption:
#ifdef LIBRESSL_VERSION_NUMBER
        // LibreSSL clients start a fresh TLS 1.3 session even when handed a ticket.
        return type() == QLatin1String("tls") && maximumVersion == TLS1_2_VERSION;
#else
        return type() == QLatin1String("tls");
#endif
#endif
#ifdef HAVE_SSL_CTX_SET1_GROUPS_LIST
    case TLSFeature::NamedGroups:
        return type() == QLatin1String("tls");
#endif
#ifdef HAVE_SSL_GET_PEER_SIGNATURE_TYPE_NID
    case TLSFeature::PeerSignatureAlgorithm:
#endif
#ifdef SSL_CTRL_SET_TLSEXT_HOSTNAME
    case TLSFeature::ServerNameIndication:
#endif
#if defined(HAVE_SSL_GET0_GROUP_NAME) || (defined(HAVE_SSL_GET_NEGOTIATED_GROUP) && defined(HAVE_SSL_GROUP_TO_NAME))
    case TLSFeature::NegotiatedGroup:
#endif
    case TLSFeature::ProtocolRange:
    case TLSFeature::KeyingMaterialExporter:
        return true;
    default:
        return TLSContext::supportsFeature(feature);
    }
}

QList<TLS::Version> BaseOsslTLSContext::supportedVersions() const
{
    if (type() == QLatin1String("dtls"))
        return {TLS::DTLS_v1_2};
    QList<TLS::Version> versions {TLS::TLS_v1_2};
#if defined(TLS1_3_VERSION) && !defined(OPENSSL_NO_TLS1_3) && (defined(HAVE_OPENSSL_SET_CIPHERSUITES) || defined(OPENSSL_IS_BORINGSSL))
    versions.append(TLS::TLS_v1_3);
#endif
    return versions;
}

bool BaseOsslTLSContext::setProtocolRange(TLS::Version minimum, TLS::Version maximum)
{
    const auto versions = supportedVersions();
    if (minimum > maximum || !versions.contains(minimum) || !versions.contains(maximum))
        return false;
    const auto native = [](TLS::Version version) -> int {
#ifdef TLS1_3_VERSION
        if (version == TLS::TLS_v1_3)
            return TLS1_3_VERSION;
#endif
        return version == TLS::DTLS_v1_2 ? DTLS1_2_VERSION : TLS1_2_VERSION;
    };
    minimumVersion = native(minimum);
    maximumVersion = native(maximum);
    return true;
}

QStringList BaseOsslTLSContext::supportedGroups() const
{
    QStringList names;
#ifdef HAVE_SSL_CTX_SET1_GROUPS_LIST
    if (!supportsFeature(TLSFeature::NamedGroups))
        return {};
    std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx(SSL_CTX_new(TLS_method()), SSL_CTX_free);
    if (!ctx)
        return {};
#ifdef HAVE_SSL_CTX_GET0_IMPLEMENTED_GROUPS
    auto *list = sk_OPENSSL_CSTRING_new_null();
    if (list && SSL_CTX_get0_implemented_groups(ctx.get(), 0, list) == 1) {
        for (int i = 0; i < sk_OPENSSL_CSTRING_num(list); ++i)
            names.append(QString::fromLatin1(sk_OPENSSL_CSTRING_value(list, i)));
    }
    sk_OPENSSL_CSTRING_free(list);
#else
    // Older backends cannot enumerate groups. Probe individual standard names.
    for (const char *name : {"X25519MLKEM768", "SecP256r1MLKEM768", "SecP384r1MLKEM1024",
                             "X25519", "X448", "P-256", "P-384", "P-521", "ffdhe2048", "ffdhe3072", "ffdhe4096"}) {
        if (SSL_CTX_set1_groups_list(ctx.get(), name) == 1)
            names.append(QString::fromLatin1(name));
        else
            ERR_clear_error();
    }
#endif
#endif
    return names;
}

bool BaseOsslTLSContext::setGroups(const QStringList &groups)
{
    if (!supportsFeature(TLSFeature::NamedGroups))
        return false;
    selectedGroups = groups;
    return true;
}

SecureArray BaseOsslTLSContext::exportKeyingMaterial(const QByteArray &label, const QByteArray &ctx, int length) const
{
    if (!ssl || mode != Active || !SSL_is_init_finished(ssl) || length <= 0 || length > 4096)
        return {};
    SecureArray result(length);
    if (SSL_export_keying_material(ssl, reinterpret_cast<unsigned char *>(result.data()), size_t(length),
                                   label.constData(), size_t(label.size()),
                                   reinterpret_cast<const unsigned char *>(ctx.constData()), size_t(ctx.size()),
                                   ctx.isNull() ? 0 : 1) != 1)
        return {};
    return result;
}

bool BaseOsslTLSContext::setServerAlpn(const QByteArray &list, TLS::AlpnPolicy policy)
{
    if (!serv || !supportsFeature(TLSFeature::ServerALPN))
        return false;
    serverAlpn = list;
    alpnPolicy = policy;
    return true;
}

#ifdef HAVE_OPENSSL_SERVER_ALPN
int BaseOsslTLSContext::selectAlpn(SSL *,
                                   const unsigned char **out,
                                   unsigned char        *length,
                                   const unsigned char  *in,
                                   unsigned int          size,
                                   void                 *arg)
{
    auto          *self     = static_cast<BaseOsslTLSContext *>(arg);
    const auto    &list     = self->serverAlpn;
    const auto    *data     = reinterpret_cast<const unsigned char *>(list.constData());
    unsigned char *selected = nullptr;
    if (SSL_select_next_proto(&selected, length, data, unsigned(list.size()), in, size) == OPENSSL_NPN_NEGOTIATED) {
        *out = selected;
        return SSL_TLSEXT_ERR_OK;
    }
    return self->alpnPolicy == TLS::AlpnPolicy::Required ? SSL_TLSEXT_ERR_ALERT_FATAL : SSL_TLSEXT_ERR_NOACK;
}
#endif

bool BaseOsslTLSContext::setOcspPolicy(TLS::OcspPolicy policy)
{
    if (serv || !supportsFeature(TLSFeature::ClientOCSP))
        return false;
    ocspPolicy = policy;
    return true;
}

bool BaseOsslTLSContext::setOcspResponse(const QByteArray &der)
{
    if (!serv || !supportsFeature(TLSFeature::ServerOCSP))
        return false;
    staple = der;
    return true;
}

#ifdef HAVE_OPENSSL_STAPLING
static TLS::OcspStatus verifyStaple(SSL *connection, const unsigned char *data, long size)
{
    using Status = TLS::OcspStatus;
    auto *chain  = SSL_get0_verified_chain(connection);
    if (!chain || sk_X509_num(chain) < 2 || SSL_get_verify_result(connection) != X509_V_OK)
        return Status::Invalid;
    auto                                                         *leaf   = sk_X509_value(chain, 0);
    auto                                                         *issuer = sk_X509_value(chain, 1);
    const auto                                                   *end    = data + size;
    std::unique_ptr<OCSP_RESPONSE, decltype(&OCSP_RESPONSE_free)> response(d2i_OCSP_RESPONSE(nullptr, &data, size),
                                                                           OCSP_RESPONSE_free);
    if (!response || data != end || OCSP_response_status(response.get()) != OCSP_RESPONSE_STATUS_SUCCESSFUL)
        return Status::Invalid;
    std::unique_ptr<OCSP_BASICRESP, decltype(&OCSP_BASICRESP_free)> basic(OCSP_response_get1_basic(response.get()),
                                                                          OCSP_BASICRESP_free);
    auto *store = SSL_CTX_get_cert_store(SSL_get_SSL_CTX(connection));
    if (!basic || OCSP_basic_verify(basic.get(), chain, store, 0) != 1)
        return Status::Invalid;

    // Bind both issuer hashes and the serial using the response's CertID digest.
    OCSP_SINGLERESP *match = nullptr;
    for (int i = 0; i < OCSP_resp_count(basic.get()); ++i) {
        auto        *single    = OCSP_resp_get0(basic.get(), i);
        const auto  *id        = OCSP_SINGLERESP_get0_id(single);
        ASN1_OBJECT *algorithm = nullptr;
        if (!id || !OCSP_id_get0_info(nullptr, &algorithm, nullptr, nullptr, const_cast<OCSP_CERTID *>(id)))
            return Status::Invalid;
        const auto *md = EVP_get_digestbyobj(algorithm);
        if (!md)
            return Status::Invalid;
        std::unique_ptr<OCSP_CERTID, decltype(&OCSP_CERTID_free)> expected(OCSP_cert_to_id(md, leaf, issuer),
                                                                           OCSP_CERTID_free);
        if (!expected)
            return Status::Invalid;
        if (OCSP_id_cmp(expected.get(), const_cast<OCSP_CERTID *>(id)) == 0) {
            if (match)
                return Status::Invalid;
            match = single;
        }
    }
    if (!match)
        return Status::Invalid;
    ASN1_GENERALIZEDTIME *thisUpdate = nullptr, *nextUpdate = nullptr;
    const int             status = OCSP_single_get0_status(match, nullptr, nullptr, &thisUpdate, &nextUpdate);
    // Five minutes of clock skew. Bound responses without nextUpdate to seven days.
    if (!thisUpdate || !OCSP_check_validity(thisUpdate, nextUpdate, 300, nextUpdate ? -1 : 604800))
        return Status::Stale;
    switch (status) {
    case V_OCSP_CERTSTATUS_GOOD:
        return Status::Good;
    case V_OCSP_CERTSTATUS_REVOKED:
        return Status::Revoked;
    case V_OCSP_CERTSTATUS_UNKNOWN:
        return Status::Unknown;
    default:
        return Status::Invalid;
    }
}

int BaseOsslTLSContext::statusCallback(SSL *connection, void *arg)
{
    auto *self = static_cast<BaseOsslTLSContext *>(arg);
    if (self->serv) {
        const auto &der  = self->staple;
        auto       *copy = static_cast<unsigned char *>(OPENSSL_memdup(der.constData(), der.size()));
        if (!copy || SSL_set_tlsext_status_ocsp_resp(connection, copy, int(der.size())) != 1) {
            OPENSSL_free(copy);
            return SSL_TLSEXT_ERR_ALERT_FATAL;
        }
        return SSL_TLSEXT_ERR_OK;
    }
    const unsigned char *data = nullptr;
    const long           size = SSL_get_tlsext_status_ocsp_resp(connection, &data);
    if (!data || size <= 0) {
        self->ocspResult = TLS::OcspStatus::Missing;
        return self->ocspPolicy == TLS::OcspPolicy::IfPresent;
    }
    self->ocspResult = TLS::OcspStatus::Invalid;
    if (size > 65531)
        return 0;
    self->peerStaple = QByteArray(reinterpret_cast<const char *>(data), int(size));
    self->ocspResult = verifyStaple(connection, data, size);
    return self->ocspResult == TLS::OcspStatus::Good;
}
#endif

QByteArray BaseOsslTLSContext::selectedAlpn() const
{
#if defined(HAVE_OPENSSL_CLIENT_ALPN) || defined(HAVE_OPENSSL_SERVER_ALPN)
    if (ssl && SSL_is_init_finished(ssl)) {
        const unsigned char *data = nullptr;
        unsigned int length = 0;
        SSL_get0_alpn_selected(ssl, &data, &length);
        return QByteArray(reinterpret_cast<const char *>(data), int(length));
    }
#endif
    return {};
}

int BaseOsslTLSContext::maxSSF() const
{
    // TODO
    return 256;
}

void BaseOsslTLSContext::setConstraints(int minSSF, int maxSSF)
{
    constraintSSF = true;
    constraintMin = minSSF;
    constraintMax = maxSSF;
    constraintSuites.clear();
}

void BaseOsslTLSContext::setConstraints(const QStringList &cipherSuiteList)
{
    constraintSSF    = false;
    constraintSuites = cipherSuiteList;
}

void BaseOsslTLSContext::setup(bool serverMode, const QString &hostName, bool compress)
{
    ocspResult = TLS::OcspStatus::NotChecked;
    peerStaple.clear();
    serv           = serverMode;
    targetHostName = serverMode ? QString() : hostName;
    receivedHostName.clear();
    clientHelloSeen = false;
    Q_UNUSED(compress); // TODO
}

void BaseOsslTLSContext::setTrustedCertificates(const CertificateCollection &_trusted)
{
    trusted = _trusted;
}

void BaseOsslTLSContext::setIssuerList(const QList<CertificateInfoOrdered> &issuerList)
{
    Q_UNUSED(issuerList); // TODO
}

void BaseOsslTLSContext::setCertificate(const CertificateChain &_cert, const PrivateKey &_key)
{
    if (!_cert.isEmpty())
        cert = _cert.primary(); // TODO: take the whole chain

    key = _key;

    if (ssl && !cert.isNull() && !key.isNull() && !applyCertificate()) {
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
    }
}

void BaseOsslTLSContext::setSessionId(const TLSSessionContext &id)
{
#if defined(HAVE_SSL_SESSION_DUP) && defined(HAVE_SSL_SESSION_IS_RESUMABLE)
    const auto *token = qobject_cast<const OsslSession *>(&id);
    if (!token || !token->ticket || serv || !cert.isNull() || targetHostName.isEmpty()
        || token->host != targetHostName || token->alpn != alpnOffer || token->groups != selectedGroups
        || token->chain.isEmpty() || token->chain.validate(trusted, {}, UsageTLSServer) != ValidityGood)
        return;
    // Each connection owns a new SSL_CTX. Never share its session cache links.
    offeredTicket.reset(SSL_SESSION_dup(token->ticket.get()), SSL_SESSION_free);
    if (offeredTicket)
        verifiedChain = token->chain;
#else
    Q_UNUSED(id);
#endif
}

TLSSessionContext *BaseOsslTLSContext::takeSession()
{
    if (!pendingTicket)
        return nullptr;
    if (vr != ValidityGood || verifiedChain.isEmpty() || !cert.isNull() || targetHostName.isEmpty()) {
        pendingTicket.reset();
        return nullptr;
    }
    auto *token = new OsslSession(provider());
    token->ticket = std::move(pendingTicket);
    token->host = targetHostName;
    token->chain = verifiedChain;
    token->alpn = alpnOffer;
    token->groups = selectedGroups;
    return token;
}

bool BaseOsslTLSContext::clientHelloReceived() const
{
    return clientHelloSeen;
}

bool BaseOsslTLSContext::serverHelloReceived() const
{
    // TODO
    return false;
}

QString BaseOsslTLSContext::hostName() const
{
    return receivedHostName;
}

QStringList BaseOsslTLSContext::channelBindingTypes() const
{
    QStringList types;
    if (!ssl || mode != Active || SSL_is_init_finished(ssl) != 1)
        return types;

    const int version = SSL_version(ssl);
#ifdef TLS1_3_VERSION
    if (version == TLS1_3_VERSION) {
        types += QStringLiteral("tls-exporter");
        return types;
    }
#endif
#ifdef DTLS1_3_VERSION
    if (version == DTLS1_3_VERSION) {
        types += QStringLiteral("tls-exporter");
        return types;
    }
#endif

    // RFC 7677 permits tls-unique when the extended master secret was
    // negotiated, or when session resumption was not used.  tls-unique is
    // not defined for TLS 1.3.
    bool uniqueAllowed = SSL_session_reused(ssl) != 1;
#ifdef HAVE_OPENSSL_EXTMS_SUPPORT
    uniqueAllowed = uniqueAllowed || SSL_get_extms_support(ssl) == 1;
#endif
    if (type() == QLatin1String("tls") && uniqueAllowed) {
        types += QStringLiteral("tls-unique");
    }

    return types;
}

QByteArray BaseOsslTLSContext::channelBinding(const QString &type) const
{
    if (!ssl || mode != Active || SSL_is_init_finished(ssl) != 1)
        return QByteArray();

    if (type == QLatin1String("tls-exporter")) {
        const int version   = SSL_version(ssl);
        bool      supported = false;
#ifdef TLS1_3_VERSION
        supported = (version == TLS1_3_VERSION);
#endif
#ifdef DTLS1_3_VERSION
        supported = supported || (version == DTLS1_3_VERSION);
#endif
        if (!supported)
            return QByteArray();

        return exportKeyingMaterial(QByteArrayLiteral("EXPORTER-Channel-Binding"), {}, 32).toByteArray();
    }

    if (type == QLatin1String("tls-unique")) {
        if (!channelBindingTypes().contains(QStringLiteral("tls-unique")))
            return QByteArray();

        // tls-unique is the first Finished message sent in the most recent
        // handshake.  The client sends it first in a full handshake; the
        // server sends it first in an abbreviated (resumed) handshake.
        const bool resumed            = SSL_session_reused(ssl) == 1;
        const bool localFinishedFirst = serv ? resumed : !resumed;

        unsigned char finished[64];
        const size_t  size = localFinishedFirst ? SSL_get_finished(ssl, finished, sizeof(finished))
                                                : SSL_get_peer_finished(ssl, finished, sizeof(finished));
        if (size == 0 || size > sizeof(finished))
            return QByteArray();

        return QByteArray(reinterpret_cast<const char *>(finished), static_cast<int>(size));
    }

    return QByteArray();
}

QStringList supportedOsslSRTPProfiles()
{
    static const QStringList profiles = []() {
        QStringList result;
#if !defined(OPENSSL_NO_SRTP)
        for (const SRTPProfileInfo &profile : srtpProfileInfo) {
            SSL_CTX *testContext = SSL_CTX_new(DTLS_method());
            if (!testContext)
                break;

            const int setResult = SSL_CTX_set_tlsext_use_srtp(testContext, profile.opensslName);
            SSL_CTX_free(testContext);
            ERR_clear_error();

            if (setResult == 0)
                result += QLatin1String(profile.qcaName);
        }
#endif
        return result;
    }();

    return profiles;
}

QStringList BaseOsslTLSContext::supportedSRTPProfiles() const
{
    if (type() != QLatin1String("dtls"))
        return QStringList();

    return supportedOsslSRTPProfiles();
}

void BaseOsslTLSContext::setSRTPProfiles(const QStringList &profiles)
{
    srtpProfiles = profiles;
}

QString BaseOsslTLSContext::selectedSRTPProfile() const
{
#if !defined(OPENSSL_NO_SRTP)
    if (!ssl || mode != Active || type() != QLatin1String("dtls") || SSL_is_init_finished(ssl) != 1)
        return QString();

    const SRTP_PROTECTION_PROFILE *selected = SSL_get_selected_srtp_profile(ssl);
    if (!selected)
        return QString();

    const SRTPProfileInfo *profile = srtpProfileById(selected->id);
    return profile ? QLatin1String(profile->qcaName) : QString();
#else
    return QString();
#endif
}

TLS::SRTPKeyingMaterial BaseOsslTLSContext::srtpKeyingMaterial() const
{
#if !defined(OPENSSL_NO_SRTP)
    if (!ssl || mode != Active || type() != QLatin1String("dtls") || SSL_is_init_finished(ssl) != 1)
        return TLS::SRTPKeyingMaterial();

    const SRTP_PROTECTION_PROFILE *selected = SSL_get_selected_srtp_profile(ssl);
    if (!selected)
        return TLS::SRTPKeyingMaterial();

    const SRTPProfileInfo *profile = srtpProfileById(selected->id);
    if (!profile)
        return TLS::SRTPKeyingMaterial();

    const int halfLength  = profile->masterKeyLength + profile->masterSaltLength;
    const int totalLength = 2 * halfLength;
    if (totalLength <= 0)
        return TLS::SRTPKeyingMaterial();

    auto material = exportKeyingMaterial(QByteArrayLiteral("EXTRACTOR-dtls_srtp"), {}, totalLength);
    if (material.size() != totalLength)
        return {};

    int               offset          = 0;
    const SecureArray clientMasterKey = secureSlice(material, offset, profile->masterKeyLength);
    offset += profile->masterKeyLength;
    const SecureArray serverMasterKey = secureSlice(material, offset, profile->masterKeyLength);
    offset += profile->masterKeyLength;
    const SecureArray clientMasterSalt = secureSlice(material, offset, profile->masterSaltLength);
    offset += profile->masterSaltLength;
    const SecureArray serverMasterSalt = secureSlice(material, offset, profile->masterSaltLength);
    material.clear();

    if (serv) {
        return TLS::SRTPKeyingMaterial(
            QLatin1String(profile->qcaName), serverMasterKey, serverMasterSalt, clientMasterKey, clientMasterSalt);
    }

    return TLS::SRTPKeyingMaterial(
        QLatin1String(profile->qcaName), clientMasterKey, clientMasterSalt, serverMasterKey, serverMasterSalt);
#else
    return TLS::SRTPKeyingMaterial();
#endif
}

bool BaseOsslTLSContext::certificateRequested() const
{
    // TODO
    return false;
}

QList<CertificateInfoOrdered> BaseOsslTLSContext::issuerList() const
{
    // TODO
    return QList<CertificateInfoOrdered>();
}

bool BaseOsslTLSContext::waitForResultsReady(int msecs)
{
    // TODO: for now, all operations block anyway
    Q_UNUSED(msecs);
    return true;
}

TLSContext::Result BaseOsslTLSContext::result() const
{
    return result_result;
}

int BaseOsslTLSContext::encoded() const
{
    return result_encoded;
}

bool BaseOsslTLSContext::eof() const
{
    return v_eof;
}

Validity BaseOsslTLSContext::peerCertificateValidity() const
{
    return vr;
}

CertificateChain BaseOsslTLSContext::peerCertificateChain() const
{
    // TODO: support whole chain
    CertificateChain chain;
    if (!peercert.isNull())
        chain.append(peercert);
    return chain;
}

void BaseOsslTLSContext::doResultsReady()
{
    const auto generation = resultsGeneration;
    QTimer::singleShot(0, this, [this, generation] {
        if (generation == resultsGeneration)
            emit resultsReady();
    });
}

int BaseOsslTLSContext::doConnect()
{
    ERR_clear_error();
    int ret = SSL_connect(ssl);
    if (ret < 0) {
        int x = SSL_get_error(ssl, ret);
        if (x == SSL_ERROR_WANT_CONNECT || x == SSL_ERROR_WANT_READ || x == SSL_ERROR_WANT_WRITE)
            return TryAgain;
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    } else if (ret == 0) {
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    }
    // Never allow a resumed or callback-less handshake to bypass policy.
    if (ocspPolicy != TLS::OcspPolicy::Disabled && ocspResult == TLS::OcspStatus::NotChecked)
        return Bad;
    return Good;
}

int BaseOsslTLSContext::doAccept()
{
    ERR_clear_error();
    int ret = SSL_accept(ssl);
    if (ret < 0) {
        int x = SSL_get_error(ssl, ret);
        if (x == SSL_ERROR_WANT_CONNECT || x == SSL_ERROR_WANT_READ || x == SSL_ERROR_WANT_WRITE
#ifdef SSL_ERROR_WANT_CLIENT_HELLO_CB
            || x == SSL_ERROR_WANT_CLIENT_HELLO_CB
#endif
#ifdef OPENSSL_IS_BORINGSSL
            || x == SSL_ERROR_PENDING_CERTIFICATE
#endif
        )
            return TryAgain;
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    } else if (ret == 0) {
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    }
    if (alpnPolicy == TLS::AlpnPolicy::Required && selectedAlpn().isEmpty())
        return Bad;
    return Good;
}

int BaseOsslTLSContext::doHandshake()
{
    ERR_clear_error();
    int ret = SSL_do_handshake(ssl);
    if (ret < 0) {
        int x = SSL_get_error(ssl, ret);
        if (x == SSL_ERROR_WANT_READ || x == SSL_ERROR_WANT_WRITE)
            return TryAgain;
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    } else if (ret == 0) {
        ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
        return Bad;
    }
    return Good;
}

void BaseOsslTLSContext::shutdown()
{
    mode = Closing;
}

int BaseOsslTLSContext::doShutdown()
{
    int ret = SSL_shutdown(ssl);
    if (ret >= 1)
        return Good;
    else {
        if (ret == 0)
            return TryAgain;
        int x = SSL_get_error(ssl, ret);
        if (x == SSL_ERROR_WANT_READ || x == SSL_ERROR_WANT_WRITE)
            return TryAgain;
        return Bad;
    }
}

QByteArray BaseOsslTLSContext::unprocessed()
{
    QByteArray a;
    int        size = BIO_pending(rbio);
    if (size <= 0)
        return a;
    a.resize(size);

    int r = BIO_read(rbio, a.data(), size);
    if (r <= 0) {
        a.resize(0);
        return a;
    }
    if (r != size)
        a.resize(r);
    return a;
}

BIO *BaseOsslTLSContext::makeWriteBIO()
{
    return BIO_new(BIO_s_mem());
}

BIO *BaseOsslTLSContext::makeReadBIO()
{
    return BIO_new(BIO_s_mem());
}

void BaseOsslTLSContext::reset()
{
    // A reset cancels the previous operation, including its queued completion.
    // A stale completion must not consume a newly started TLS operation.
    ++resultsGeneration;
    if (ssl) {
        SSL_free(ssl);
        ssl  = nullptr;
        rbio = nullptr;
        wbio = nullptr;
    }
    if (context) {
        SSL_CTX_free(context);
        context = nullptr;
    }

    cert = Certificate();
    key  = PrivateKey();

    targetHostName.clear();
    alpnOffer.clear();
    serverAlpn.clear();
    staple.clear();
    alpnPolicy     = TLS::AlpnPolicy::Optional;
    ocspPolicy     = TLS::OcspPolicy::Disabled;
    minimumVersion = maximumVersion = 0;
    selectedGroups.clear();
    verifiedChain.clear();
    offeredTicket.reset();
    pendingTicket.reset();
    receivedHostName.clear();
    srtpProfiles.clear();
    clientHelloSeen = false;

    mode     = Idle;
    peercert = Certificate();
    vr       = ErrorValidityUnknown;
    v_eof    = false;
}

int BaseOsslTLSContext::ssl_verify_callback(int preverify_ok, X509_STORE_CTX *x509_ctx)
{
    Q_UNUSED(preverify_ok);
    Q_UNUSED(x509_ctx);

    // don't terminate handshake in case of verification failure
    return 1;
}

int BaseOsslTLSContext::ssl_error_callback(const char *message, size_t len, void *user_data)
{
    Q_UNUSED(len)
    auto context = reinterpret_cast<BaseOsslTLSContext *>(user_data);
    QCA_logTextMessage(
        QStringLiteral("%1: ssl_error_callback: %2").arg(context->type(), QString::fromLocal8Bit(message, len)),
        Logger::Error);
    return 1;
}

QString BaseOsslTLSContext::clientHelloHostName(SSL *ssl)
{
#if defined(OPENSSL_IS_BORINGSSL)
    const char *hostname = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (hostname)
        return QUrl::fromAce(QByteArray(hostname));
#elif defined(HAVE_OPENSSL_CLIENT_HELLO_CB)
    const unsigned char *extension       = nullptr;
    size_t               extensionLength = 0;

    if (SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_server_name, &extension, &extensionLength) != 1 ||
        extensionLength < 2) {
        return QString();
    }

    const size_t listLength = (static_cast<size_t>(extension[0]) << 8) | extension[1];
    if (listLength + 2 != extensionLength)
        return QString();

    const unsigned char *position  = extension + 2;
    size_t               remaining = listLength;

    while (remaining >= 3) {
        const unsigned int nameType   = position[0];
        const size_t       nameLength = (static_cast<size_t>(position[1]) << 8) | position[2];
        position += 3;
        remaining -= 3;

        if (nameLength > remaining)
            return QString();

        if (nameType == TLSEXT_NAMETYPE_host_name) {
            const QByteArray aceName(reinterpret_cast<const char *>(position), static_cast<int>(nameLength));
            if (aceName.isEmpty() || aceName.contains('\0'))
                return QString();
            return QUrl::fromAce(aceName);
        }

        position += nameLength;
        remaining -= nameLength;
    }
#else
    Q_UNUSED(ssl);
#endif

    return QString();
}

bool BaseOsslTLSContext::pauseForClientHello(SSL *ssl)
{
    if (!serv || clientHelloSeen)
        return false;

    clientHelloSeen  = true;
    receivedHostName = clientHelloHostName(ssl);
    return !receivedHostName.isEmpty();
}

int BaseOsslTLSContext::ssl_client_hello_callback(SSL *ssl, int *alert, void *user_data)
{
    Q_UNUSED(alert);

#ifdef HAVE_OPENSSL_CLIENT_HELLO_CB
    auto *tlsContext = static_cast<BaseOsslTLSContext *>(user_data);
    if (tlsContext && tlsContext->alpnPolicy == TLS::AlpnPolicy::Required) {
        const unsigned char *data   = nullptr;
        size_t               length = 0;
        if (!SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_application_layer_protocol_negotiation, &data, &length)) {
            *alert = SSL_AD_NO_APPLICATION_PROTOCOL;
            return SSL_CLIENT_HELLO_ERROR;
        }
    }
    return tlsContext && tlsContext->pauseForClientHello(ssl) ? SSL_CLIENT_HELLO_RETRY : SSL_CLIENT_HELLO_SUCCESS;
#else
    Q_UNUSED(ssl);
    Q_UNUSED(user_data);
    return 1;
#endif
}

#ifdef OPENSSL_IS_BORINGSSL
ssl_select_cert_result_t BaseOsslTLSContext::ssl_select_certificate_callback(const SSL_CLIENT_HELLO *hello)
{
    auto *tlsContext = static_cast<BaseOsslTLSContext *>(SSL_get_app_data(hello->ssl));
    return tlsContext && tlsContext->pauseForClientHello(hello->ssl) ? ssl_select_cert_retry : ssl_select_cert_success;
}

static std::array<const SSL_CIPHER *, 3> boringSslTls13Ciphers()
{
    // BoringSSL keeps TLS 1.3 suites outside SSL_CTX_get_ciphers().
    return {SSL_get_cipher_by_value(SSL_CIPHER_AES_128_GCM_SHA256),
            SSL_get_cipher_by_value(SSL_CIPHER_AES_256_GCM_SHA384),
            SSL_get_cipher_by_value(SSL_CIPHER_CHACHA20_POLY1305_SHA256)};
}
#endif

int BaseOsslTLSContext::ssl_servername_callback(SSL *ssl, int *alert, void *user_data)
{
    Q_UNUSED(ssl);
    Q_UNUSED(alert);

    const auto *tlsContext = static_cast<const BaseOsslTLSContext *>(user_data);
    return tlsContext && !tlsContext->receivedHostName.isEmpty() ? SSL_TLSEXT_ERR_OK : SSL_TLSEXT_ERR_NOACK;
}

static bool isTls13Cipher(const SSL_CIPHER *cipher)
{
#if defined(OPENSSL_IS_BORINGSSL)
    return SSL_CIPHER_get_min_version(cipher) == TLS1_3_VERSION;
#elif defined(LIBRESSL_VERSION_NUMBER)
    // SSL_CIPHER_get_version() returns the same string for every LibreSSL
    // cipher. Identify its TLS 1.3 suites by their IANA wire values.
    const auto id = SSL_CIPHER_get_id(cipher) & 0xffff;
    return id >= 0x1301 && id <= 0x1305;
#else
    return qstrcmp(SSL_CIPHER_get_version(cipher), "TLSv1.3") == 0;
#endif
}

// LibreSSL has no SSL_CIPHER_standard_name(). Map its aliases by wire ID
// and preserve the native name for any suite missing from the table.
static const char *cipherStandardName(const SSL_CIPHER *cipher)
{
    if (!cipher)
        return "";
#ifndef LIBRESSL_VERSION_NUMBER
    return SSL_CIPHER_standard_name(cipher);
#else
    static constexpr struct
    {
        unsigned long id;
        const char   *name;
    } suites[] = {
#include "libressl-cipher-names.inc"
    };
    const auto id    = SSL_CIPHER_get_id(cipher) & 0xffff;
    const auto end   = std::end(suites);
    const auto suite = std::lower_bound(
        std::begin(suites), end, id, [](const auto &entry, unsigned long value) { return entry.id < value; });
    return suite != end && suite->id == id ? suite->name : SSL_CIPHER_get_name(cipher);
#endif
}

QStringList BaseOsslTLSContext::supportedCipherSuites(const TLS::Version &version) const
{
    SSL_CTX *ctx = nullptr;
#ifdef OPENSSL_IS_BORINGSSL
    if (version == TLS::TLS_v1_3) {
        QStringList cipherList;
        for (const SSL_CIPHER *cipher : boringSslTls13Ciphers())
            cipherList += QString::fromLatin1(cipherStandardName(cipher));
        return cipherList;
    }
#endif

    // most likely scenario first
    if ((version >= TLS::TLS_vMIN && version <= TLS::TLS_vMAX) ||
        (version >= TLS::DTLS_vMIN && version <= TLS::DTLS_vMAX) || version == TLS::TLS_v1) {
        static struct
        {
            TLS::Version ver;
            int          ssl_ver;
        } limits[] = {
            {TLS::TLS_v1, TLS1_VERSION},
            {TLS::TLS_v1_1, TLS1_1_VERSION},
            {TLS::TLS_v1_2, TLS1_2_VERSION},
            {TLS::DTLS_v1, DTLS1_VERSION},
            {TLS::DTLS_v1_2, DTLS1_2_VERSION},
#if defined(TLS1_3_VERSION) && defined(HAVE_OPENSSL_SET_CIPHERSUITES)
            {TLS::TLS_v1_3, TLS1_3_VERSION},
#endif
        };
        for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
            if (limits[i].ver == version) {
                auto method = (limits[i].ver >= TLS::DTLS_v1 && limits[i].ver <= TLS::DTLS_vMAX) ? DTLS_client_method()
                                                                                                 : TLS_client_method();
                ctx         = SSL_CTX_new(method);
                if (ctx &&
                    (SSL_CTX_set_min_proto_version(ctx, limits[i].ssl_ver) != 1 ||
                     SSL_CTX_set_max_proto_version(ctx, limits[i].ssl_ver) != 1)) {
                    SSL_CTX_free(ctx);
                    ctx = nullptr;
                }
                break;
            }
        }
    }
#if !defined(OPENSSL_NO_SSL3_METHOD) && (OPENSSL_VERSION_NUMBER < 0x40000000L)
    else if (version == TLS::SSL_v3) {
        // Here should be used TLS_client_method() but on Fedora
        // it doesn't return any SSL ciphers.
        ctx = SSL_CTX_new(SSLv3_client_method());
    }
#endif
    else {
        qWarning("Unexpected enum in cipherSuites");
        ctx = nullptr;
    }

    if (nullptr == ctx)
        return QStringList();

    SSL *ssl = SSL_new(ctx);
    if (nullptr == ssl) {
        SSL_CTX_free(ctx);
        return QStringList();
    }

#ifdef OPENSSL_IS_BORINGSSL
    const auto  protocolVersion = SSL_get_min_proto_version(ssl);
    const auto  tlsVersion      = protocolVersion == DTLS1_2_VERSION ? TLS1_2_VERSION
              : protocolVersion == DTLS1_VERSION                     ? TLS1_VERSION
                                                                     : protocolVersion;
    const auto *sk              = SSL_get_ciphers(ssl);
#else
    STACK_OF(SSL_CIPHER) *sk = SSL_get1_supported_ciphers(ssl);
#endif
    QStringList cipherList;
    for (decltype(sk_SSL_CIPHER_num(sk)) i = 0; i < sk_SSL_CIPHER_num(sk); ++i) {
        const SSL_CIPHER *thisCipher = sk_SSL_CIPHER_value(sk, i);
#ifdef OPENSSL_IS_BORINGSSL
        if (tlsVersion < SSL_CIPHER_get_min_version(thisCipher) || tlsVersion > SSL_CIPHER_get_max_version(thisCipher))
            continue;
#endif
        cipherList += QString::fromLatin1(cipherStandardName(thisCipher));
    }
#ifndef OPENSSL_IS_BORINGSSL
    sk_SSL_CIPHER_free(sk);
#endif

    SSL_free(ssl);
    SSL_CTX_free(ctx);

    return cipherList;
}

TLSContext::SessionInfo BaseOsslTLSContext::sessionInfo() const
{
    SessionInfo sessInfo;

#ifdef OPENSSL_IS_BORINGSSL
    sessInfo.isCompressed = false;
#else
    SSL_SESSION *session  = SSL_get0_session(ssl);
    sessInfo.isCompressed = (0 != SSL_SESSION_get_compress_id(session));
#endif
    int ssl_version       = SSL_version(ssl);

#ifdef TLS1_3_VERSION
    if (ssl_version == TLS1_3_VERSION)
        sessInfo.version = TLS::TLS_v1_3;
    else
#endif
        if (ssl_version == TLS1_2_VERSION)
        sessInfo.version = TLS::TLS_v1_2;
    else if (ssl_version == TLS1_1_VERSION)
        sessInfo.version = TLS::TLS_v1_1;
    else if (ssl_version == DTLS1_VERSION)
        sessInfo.version = TLS::DTLS_v1;
#ifdef DTLS1_2_VERSION
    else if (ssl_version == DTLS1_2_VERSION)
        sessInfo.version = TLS::DTLS_v1_2;
#endif
    else if (ssl_version == TLS1_VERSION)
        sessInfo.version = TLS::TLS_v1;
    else if (ssl_version == SSL3_VERSION)
        sessInfo.version = TLS::SSL_v3;
    else if (ssl_version == SSL2_VERSION)
        sessInfo.version = TLS::SSL_v2;
    else {
        qDebug("unexpected version response: %s", SSL_get_version(ssl));
        sessInfo.version = TLS::TLS_v1_2;
    }

    sessInfo.cipherSuite = QString::fromLatin1(cipherStandardName(SSL_get_current_cipher(ssl)));

    sessInfo.cipherMaxBits = SSL_get_cipher_bits(ssl, &(sessInfo.cipherBits));

    sessInfo.resumed = SSL_session_reused(ssl) == 1;
#ifdef HAVE_SSL_GET0_GROUP_NAME
    if (const auto *group = SSL_get0_group_name(ssl))
        sessInfo.negotiatedGroup = QString::fromLatin1(group);
#elif defined(HAVE_SSL_GET_NEGOTIATED_GROUP) && defined(HAVE_SSL_GROUP_TO_NAME)
    if (const auto *group = SSL_group_to_name(ssl, SSL_get_negotiated_group(ssl)))
        sessInfo.negotiatedGroup = QString::fromLatin1(group);
#endif
#ifdef HAVE_SSL_GET_PEER_SIGNATURE_TYPE_NID
    int signature = NID_undef;
    if (!sessInfo.resumed && SSL_get_peer_signature_type_nid(ssl, &signature) == 1 && signature != NID_undef) {
        sessInfo.peerSignatureAlgorithm = QString::fromLatin1(OBJ_nid2sn(signature));
#ifdef HAVE_SSL_GET_PEER_SIGNATURE_NID
        int digest = NID_undef;
        if (SSL_get_peer_signature_nid(ssl, &digest) == 1 && digest != NID_undef)
            sessInfo.peerSignatureAlgorithm += QLatin1Char('/') + QString::fromLatin1(OBJ_nid2sn(digest));
#endif
    }
#endif

    return sessInfo;
}

bool BaseOsslTLSContext::applyCertificate()
{
    if (!ssl || cert.isNull() || key.isNull())
        return true;

    PrivateKey nkey = key;

    const PKeyContext *tmp_kc = static_cast<const PKeyContext *>(nkey.context());

    if (!tmp_kc->sameProvider(this)) {
        EVP_PKEY *pkey = createPkeyFromExisting(key.toRSA());
        if (!pkey)
            return false;

        MyPKeyContext *pk = new MyPKeyContext(provider());
        PKeyBase      *k  = pk->pkeyToBase(pkey, true); // does an EVP_PKEY_free()
        if (!k) {
            delete pk;
            return false;
        }
        pk->setKey(k);
        nkey.change(pk);
    }

    const MyCertContext *cc = static_cast<const MyCertContext *>(cert.context());
    const MyPKeyContext *kc = static_cast<const MyPKeyContext *>(nkey.context());

    return SSL_use_certificate(ssl, cc->item.cert) == 1 && SSL_use_PrivateKey(ssl, kc->get_pkey()) == 1 &&
        SSL_check_private_key(ssl) == 1;
}

bool BaseOsslTLSContext::applyConstraints()
{
    if (constraintSSF && (constraintMin < 0 || (constraintMax != -1 && constraintMax < constraintMin)))
        return false;
    QByteArray  legacy;
    QStringList matched;
    const bool  datagram = type() == QLatin1String("dtls");
#ifdef OPENSSL_IS_BORINGSSL
    QVarLengthArray<uint16_t, 3> modern;
    const auto                   tls13Ciphers = boringSslTls13Ciphers();
#else
    QByteArray modern;
#endif
#if defined(HAVE_OPENSSL_SET_CIPHERSUITES) || defined(OPENSSL_IS_BORINGSSL)
    const bool allowTls13 = !datagram;
#else
    const bool allowTls13 = false;
#endif
    const auto append = [&](const SSL_CIPHER *cipher) {
        if (isTls13Cipher(cipher)) {
#ifdef OPENSSL_IS_BORINGSSL
            modern.append(SSL_CIPHER_get_protocol_id(cipher));
#else
            if (!modern.isEmpty())
                modern += ':';
            modern += cipherStandardName(cipher);
#endif
        } else {
            if (!legacy.isEmpty())
                legacy += ':';
            legacy += SSL_CIPHER_get_name(cipher);
        }
    };
    // Restrict the backend's defaults at its configured security level.
    const auto                              *ciphers = SSL_CTX_get_ciphers(context);
    QVarLengthArray<const SSL_CIPHER *, 128> available;
    for (decltype(sk_SSL_CIPHER_num(ciphers)) i = 0; i < sk_SSL_CIPHER_num(ciphers); ++i)
        available.append(sk_SSL_CIPHER_value(ciphers, i));
#ifdef OPENSSL_IS_BORINGSSL
    if (allowTls13) {
        for (const SSL_CIPHER *cipher : tls13Ciphers)
            available.append(cipher);
    }
#endif
    if (constraintSSF) {
        for (const auto *cipher : available) {
            if (!allowTls13 && isTls13Cipher(cipher))
                continue;
            const int bits = SSL_CIPHER_get_bits(cipher, nullptr);
            if (bits >= constraintMin && (constraintMax == -1 || bits <= constraintMax))
                append(cipher);
        }
    } else {
        // Preserve caller preference order and reject unknown names atomically.
        for (const auto &requested : constraintSuites) {
            bool found = false;
            for (const auto *cipher : available) {
                if (!allowTls13 && isTls13Cipher(cipher))
                    continue;
                const bool matches = requested == QLatin1String(SSL_CIPHER_get_name(cipher)) ||
                    requested == QLatin1String(cipherStandardName(cipher));
                if (matches) {
                    const auto standardName = QString::fromLatin1(cipherStandardName(cipher));
                    if (!matched.contains(standardName))
                        append(cipher);
                    matched.append(standardName);
                    found = true;
                    break;
                }
            }
            if (!found)
                return false;
        }
    }
    if (legacy.isEmpty() && modern.isEmpty())
        return false;
    // A modern-only configuration does not need to replace the legacy list:
    // the minimum protocol version makes it unreachable.
    if (!legacy.isEmpty() && SSL_CTX_set_cipher_list(context, legacy.constData()) != 1)
        return false;

#if defined(OPENSSL_IS_BORINGSSL)
    // Preserve the backend's hardware-dependent preference order if the SSF
    // permits all of its TLS 1.3 suites. An empty list selects its defaults.
    if (!modern.isEmpty() && (!constraintSSF || size_t(modern.size()) != tls13Ciphers.size()) &&
        SSL_CTX_set1_tls13_ciphers(context, modern.constData(), nullptr, modern.size()) != 1)
        return false;
#elif defined(HAVE_OPENSSL_SET_CIPHERSUITES)
    if (!datagram && SSL_CTX_set_ciphersuites(context, modern.constData()) != 1)
        return false;
#endif
    int lower = minimumVersion;
    int upper = maximumVersion;
    if (modern.isEmpty())
        upper = datagram ? DTLS1_2_VERSION : TLS1_2_VERSION;
#ifdef TLS1_3_VERSION
    if (legacy.isEmpty())
        lower = TLS1_3_VERSION;
#endif
    if ((!datagram && lower && upper && lower > upper)
        || (lower && SSL_CTX_set_min_proto_version(context, lower) != 1)
        || (upper && SSL_CTX_set_max_proto_version(context, upper) != 1))
        return false;
#ifdef HAVE_SSL_CTX_SET1_GROUPS_LIST
    if (!selectedGroups.isEmpty()) {
        const auto names = selectedGroups.join(QLatin1Char(':')).toLatin1();
        if (SSL_CTX_set1_groups_list(context, names.constData()) != 1)
            return false;
    }
#endif
    return true;
}

bool BaseOsslTLSContext::init()
{
    context = SSL_CTX_new(method);
    if (!context)
        return false;
    if (!applyConstraints()) {
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }

#if defined(OPENSSL_IS_BORINGSSL)
    if (serv)
        SSL_CTX_set_select_certificate_cb(context, &BaseOsslTLSContext::ssl_select_certificate_callback);
#elif defined(HAVE_OPENSSL_CLIENT_HELLO_CB)
    if (serv) {
        SSL_CTX_set_client_hello_cb(context, &BaseOsslTLSContext::ssl_client_hello_callback, this);
        SSL_CTX_set_tlsext_servername_callback(context, &BaseOsslTLSContext::ssl_servername_callback);
        SSL_CTX_set_tlsext_servername_arg(context, this);
    }
#endif

#if !defined(OPENSSL_NO_SRTP)
    if (!srtpProfiles.isEmpty()) {
        if (type() != QLatin1String("dtls")) {
            SSL_CTX_free(context);
            context = nullptr;
            return false;
        }

        QByteArray profileList;
        for (const QString &name : srtpProfiles) {
            const SRTPProfileInfo *profile = srtpProfileByQCAName(name);
            if (!profile) {
                SSL_CTX_free(context);
                context = nullptr;
                return false;
            }
            if (!profileList.isEmpty())
                profileList += ':';
            profileList += profile->opensslName;
        }

        if (SSL_CTX_set_tlsext_use_srtp(context, profileList.constData()) != 0) {
            ERR_print_errors_cb(&BaseOsslTLSContext::ssl_error_callback, this);
            SSL_CTX_free(context);
            context = nullptr;
            return false;
        }
    }
#else
    if (!srtpProfiles.isEmpty()) {
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }
#endif

    // setup the cert store
    {
        X509_STORE              *store     = SSL_CTX_get_cert_store(context);
        const QList<Certificate> cert_list = trusted.certificates();
        const QList<CRL>         crl_list  = trusted.crls();
        int                      n;
        for (n = 0; n < cert_list.count(); ++n) {
            const MyCertContext *cc = static_cast<const MyCertContext *>(cert_list[n].context());
            X509                *x  = cc->item.cert;
            // X509_STORE_add_cert() increments the certificate reference count.
            X509_STORE_add_cert(store, x);
        }
        for (n = 0; n < crl_list.count(); ++n) {
            const MyCRLContext *cc = static_cast<const MyCRLContext *>(crl_list[n].context());
            X509_CRL           *x  = cc->item.crl;
            // X509_STORE_add_crl() increments the CRL reference count.
            X509_STORE_add_crl(store, x);
        }
    }

#if defined(HAVE_SSL_SESSION_DUP) && defined(HAVE_SSL_SESSION_IS_RESUMABLE)
    if (!serv && supportsFeature(TLSFeature::SessionResumption)) {
        SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_CLIENT | SSL_SESS_CACHE_NO_INTERNAL_STORE);
        SSL_CTX_sess_set_new_cb(context, [](SSL *connection, SSL_SESSION *session) -> int {
            auto *self = static_cast<BaseOsslTLSContext *>(SSL_get_app_data(connection));
            // No signals inside OpenSSL. Keep only the latest ticket per update.
#ifdef LIBRESSL_VERSION_NUMBER
            // SSL_SESSION_is_resumable() is a stub in LibreSSL 4.4.1.
            // Its new-session callback supplies a nonempty TLS 1.2 session ID
            // for both stateful sessions and tickets.
            unsigned int idLength = 0;
            SSL_SESSION_get_id(session, &idLength);
            const bool resumable = SSL_version(connection) == TLS1_2_VERSION && idLength != 0;
#else
            const bool resumable = SSL_SESSION_is_resumable(session) == 1;
#endif
            if (self && resumable)
                self->pendingTicket.reset(SSL_SESSION_dup(session), SSL_SESSION_free);
            return 0;
        });
    }
#endif
#ifdef HAVE_OPENSSL_SERVER_ALPN
    if (serv && !serverAlpn.isEmpty())
        SSL_CTX_set_alpn_select_cb(context, selectAlpn, this);
#endif
#ifdef HAVE_OPENSSL_STAPLING
    if ((!staple.isEmpty() || ocspPolicy != TLS::OcspPolicy::Disabled) &&
        (SSL_CTX_set_tlsext_status_cb(context, statusCallback) != 1 ||
         SSL_CTX_set_tlsext_status_arg(context, this) != 1))
        return false;
#endif
    ssl = SSL_new(context);
    if (!ssl) {
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }
#if defined(OPENSSL_IS_BORINGSSL) || (defined(HAVE_SSL_SESSION_DUP) && defined(HAVE_SSL_SESSION_IS_RESUMABLE))
    if (SSL_set_app_data(ssl, this) != 1 || (offeredTicket && SSL_set_session(ssl, offeredTicket.get()) != 1)) {
        SSL_free(ssl);
        ssl = nullptr;
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }
#endif

#ifdef SSL_CTRL_SET_TLSEXT_HOSTNAME
    if (!targetHostName.isEmpty()) {
        const QByteArray hostname = QUrl::toAce(targetHostName);
        if (SSL_set_tlsext_host_name(ssl, hostname.constData()) != 1) {
            SSL_free(ssl);
            ssl  = nullptr;
            rbio = nullptr;
            wbio = nullptr;
            SSL_CTX_free(context);
            context = nullptr;
            return false;
        }
    }
#endif

#ifdef HAVE_OPENSSL_CLIENT_ALPN
    if (!alpnOffer.isEmpty()
        && SSL_set_alpn_protos(ssl, reinterpret_cast<const unsigned char *>(alpnOffer.constData()), alpnOffer.size()) != 0) {
        SSL_free(ssl);
        ssl = nullptr;
        return false;
    }
#endif

    rbio = makeReadBIO();
    wbio = makeWriteBIO();
    if (!rbio || !wbio) {
        BIO_free(rbio);
        BIO_free(wbio);
        rbio = nullptr;
        wbio = nullptr;
        SSL_free(ssl);
        ssl = nullptr;
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }

    // this passes control of the bios to ssl. we don't need to free them.
    SSL_set_bio(ssl, rbio, wbio);

    if (!applyCertificate()) {
        SSL_free(ssl);
        ssl  = nullptr;
        rbio = nullptr;
        wbio = nullptr;
        SSL_CTX_free(context);
        context = nullptr;
        return false;
    }

#ifdef HAVE_OPENSSL_STAPLING
    if (!serv && ocspPolicy != TLS::OcspPolicy::Disabled &&
        SSL_set_tlsext_status_type(ssl, TLSEXT_STATUSTYPE_ocsp) != 1)
        return false;
#endif
    // request a certificate from the client, if in server mode
    if (serv)
        SSL_set_verify(ssl, SSL_VERIFY_PEER | SSL_VERIFY_CLIENT_ONCE, ssl_verify_callback);

    return true;
}

void BaseOsslTLSContext::getCert()
{
    const bool resumed = !serv && offeredTicket && SSL_session_reused(ssl) == 1;
    offeredTicket.reset();
    if (resumed) {
        peercert = verifiedChain.primary();
        vr = verifiedChain.validate(trusted, {}, UsageTLSServer);
        return;
    }
    verifiedChain.clear();
    // verify the certificate
    Validity code           = ErrorValidityUnknown;
    STACK_OF(X509) *x_chain = SSL_get_peer_cert_chain(ssl);
    // X509 *x = SSL_get_peer_certificate(ssl);
    if (x_chain) {
        CertificateChain chain;

        if (serv) {
            X509 *x = SSL_get_peer_certificate(ssl);
            if (!x) {
                vr       = code;
                peercert = Certificate();
                return;
            }
            MyCertContext *cc = new MyCertContext(provider());
            const bool parsed = cc->fromX509(x);
            // SSL_get_peer_certificate() returns an owned reference.
            X509_free(x);
            if (!parsed) {
                delete cc;
                vr = code;
                peercert = Certificate();
                return;
            }
            Certificate cert;
            cert.change(cc);
            chain += cert;
        }

        for (int n = 0; n < sk_X509_num(x_chain); ++n) {
            X509          *x  = sk_X509_value(x_chain, n);
            MyCertContext *cc = new MyCertContext(provider());
            if (!cc->fromX509(x)) {
                delete cc;
                vr = code;
                peercert = Certificate();
                return;
            }
            Certificate cert;
            cert.change(cc);
            chain += cert;
        }

        if (chain.isEmpty())
            return;
        peercert = chain.primary();
        if (!serv)
            verifiedChain = chain;

#ifdef Q_OS_MACOS
        code = chain.validate(trusted);
#else
        int ret = SSL_get_verify_result(ssl);
        if (ret == X509_V_OK)
            code = ValidityGood;
        else {
            QCA_logTextMessage(
                QStringLiteral("%1: getCert: SSL_get_verify_result failed: %2").arg(type(), QString::number(ret)),
                Logger::Warning);
            code = convert_verify_error(ret);
        }
#endif
    } else {
        peercert = Certificate();
    }
    vr = code;
}

QByteArray BaseOsslTLSContext::readOutgoing()
{
    QByteArray a;
    int        size = BIO_pending(wbio);
    if (size <= 0)
        return a;
    a.resize(size);

    int r = BIO_read(wbio, a.data(), size);
    if (r <= 0) {
        a.resize(0);
        return a;
    }
    if (r != size)
        a.resize(r);
    return a;
}

}
