/*
 * Copyright (C) 2004-2007  Justin Karneges <justin@affinix.com>
 * Copyright (C) 2004-2006  Brad Hards <bradh@frogmouth.net>
 * Copyright (C) 2013-2016  Ivan Romanov <drizt@land.ru>
 * Copyright (C) 2017       Fabian Vogt <fabian@ritter-vogt.de>
 * Copyright (C) 2020       Sergey Ilinykh <rion4ik@gmail.com>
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

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <arpa/inet.h>
#endif

#include "certcontext.h"

#include "pkeycontext.h"
#include "utils.h"

#include <QDebug>

#include <openssl/rand.h>
#include <openssl/rsa.h>

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>

#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
#define TimeZoneUTC Qt::UTC
#else
#include <QTimeZone>
#define TimeZoneUTC QTimeZone::UTC
#endif

namespace opensslQCAPlugin {

namespace {
QCA::SignatureDigest signatureDigestFromNid(int nid)
{
    switch (nid) {
#ifdef NID_md2
    case NID_md2:
        return QCA::SignatureDigest::MD2;
#endif
    case NID_md5:
        return QCA::SignatureDigest::MD5;
#ifdef NID_ripemd160
    case NID_ripemd160:
        return QCA::SignatureDigest::RIPEMD160;
#endif
    case NID_sha1:
        return QCA::SignatureDigest::SHA1;
    case NID_sha224:
        return QCA::SignatureDigest::SHA224;
    case NID_sha256:
        return QCA::SignatureDigest::SHA256;
    case NID_sha384:
        return QCA::SignatureDigest::SHA384;
    case NID_sha512:
        return QCA::SignatureDigest::SHA512;
#ifdef NID_sha512_224
    case NID_sha512_224:
        return QCA::SignatureDigest::SHA512_224;
#endif
#ifdef NID_sha512_256
    case NID_sha512_256:
        return QCA::SignatureDigest::SHA512_256;
#endif
#ifdef NID_sha3_224
    case NID_sha3_224:
        return QCA::SignatureDigest::SHA3_224;
#endif
#ifdef NID_sha3_256
    case NID_sha3_256:
        return QCA::SignatureDigest::SHA3_256;
#endif
#ifdef NID_sha3_384
    case NID_sha3_384:
        return QCA::SignatureDigest::SHA3_384;
#endif
#ifdef NID_sha3_512
    case NID_sha3_512:
        return QCA::SignatureDigest::SHA3_512;
#endif
    default:
        return QCA::SignatureDigest::Unknown;
    }
}

QCA::SignatureDigest signatureDigestFromX509Alg(const X509_ALGOR *algorithm)
{
    if (!algorithm)
        return QCA::SignatureDigest::Unknown;

    const ASN1_OBJECT *object = nullptr;
    X509_ALGOR_get0(&object, nullptr, nullptr, algorithm);
    return object ? signatureDigestFromNid(OBJ_obj2nid(object)) : QCA::SignatureDigest::Unknown;
}

QCA::SignatureAlgorithm signatureAlgorithmFromNid(int nid)
{
    using QCA::SignatureAlgorithm;
    using QCA::SignatureDigest;
    using QCA::SignatureScheme;

    switch (nid) {
    case NID_sha1WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA1};
    case NID_md5WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::MD5};
#ifdef NID_md2WithRSAEncryption
    case NID_md2WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::MD2};
#endif
#ifdef NID_ripemd160WithRSA
    case NID_ripemd160WithRSA:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::RIPEMD160};
#endif
    case NID_sha224WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA224};
    case NID_sha256WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA256};
    case NID_sha384WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA384};
    case NID_sha512WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA512};
#ifdef NID_sha512_224WithRSAEncryption
    case NID_sha512_224WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA512_224};
#endif
#ifdef NID_sha512_256WithRSAEncryption
    case NID_sha512_256WithRSAEncryption:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA512_256};
#endif
#ifdef NID_RSA_SHA3_224
    case NID_RSA_SHA3_224:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA3_224};
#endif
#ifdef NID_RSA_SHA3_256
    case NID_RSA_SHA3_256:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA3_256};
#endif
#ifdef NID_RSA_SHA3_384
    case NID_RSA_SHA3_384:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA3_384};
#endif
#ifdef NID_RSA_SHA3_512
    case NID_RSA_SHA3_512:
        return {SignatureScheme::RSA_PKCS1v15, SignatureDigest::SHA3_512};
#endif
    case NID_dsaWithSHA1:
        return {SignatureScheme::DSA, SignatureDigest::SHA1};
#ifdef NID_dsa_with_SHA224
    case NID_dsa_with_SHA224:
        return {SignatureScheme::DSA, SignatureDigest::SHA224};
#endif
#ifdef NID_dsa_with_SHA256
    case NID_dsa_with_SHA256:
        return {SignatureScheme::DSA, SignatureDigest::SHA256};
#endif
#ifdef NID_dsa_with_SHA384
    case NID_dsa_with_SHA384:
        return {SignatureScheme::DSA, SignatureDigest::SHA384};
#endif
#ifdef NID_dsa_with_SHA512
    case NID_dsa_with_SHA512:
        return {SignatureScheme::DSA, SignatureDigest::SHA512};
#endif
#ifdef NID_dsa_with_SHA3_224
    case NID_dsa_with_SHA3_224:
        return {SignatureScheme::DSA, SignatureDigest::SHA3_224};
#endif
#ifdef NID_dsa_with_SHA3_256
    case NID_dsa_with_SHA3_256:
        return {SignatureScheme::DSA, SignatureDigest::SHA3_256};
#endif
#ifdef NID_dsa_with_SHA3_384
    case NID_dsa_with_SHA3_384:
        return {SignatureScheme::DSA, SignatureDigest::SHA3_384};
#endif
#ifdef NID_dsa_with_SHA3_512
    case NID_dsa_with_SHA3_512:
        return {SignatureScheme::DSA, SignatureDigest::SHA3_512};
#endif
#ifdef NID_ecdsa_with_SHA1
    case NID_ecdsa_with_SHA1:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA1};
#endif
#ifdef NID_ecdsa_with_SHA224
    case NID_ecdsa_with_SHA224:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA224};
#endif
    case NID_ecdsa_with_SHA256:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA256};
    case NID_ecdsa_with_SHA384:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA384};
#ifdef NID_ecdsa_with_SHA512
    case NID_ecdsa_with_SHA512:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA512};
#endif
#ifdef NID_ecdsa_with_SHA3_224
    case NID_ecdsa_with_SHA3_224:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA3_224};
#endif
#ifdef NID_ecdsa_with_SHA3_256
    case NID_ecdsa_with_SHA3_256:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA3_256};
#endif
#ifdef NID_ecdsa_with_SHA3_384
    case NID_ecdsa_with_SHA3_384:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA3_384};
#endif
#ifdef NID_ecdsa_with_SHA3_512
    case NID_ecdsa_with_SHA3_512:
        return {SignatureScheme::ECDSA, SignatureDigest::SHA3_512};
#endif
#ifdef NID_ED25519
    case NID_ED25519:
        return {SignatureScheme::Ed25519, SignatureDigest::None};
#endif
#ifdef NID_ED448
    case NID_ED448:
        return {SignatureScheme::Ed448, SignatureDigest::None};
#endif
#ifdef NID_rsassaPss
    case NID_rsassaPss:
        return {SignatureScheme::RSA_PSS, SignatureDigest::Unknown};
#endif
    default:
        return {};
    }
}

int nonNegativeAsn1IntegerToInt(const ASN1_INTEGER *value)
{
    if (!value)
        return -1;

    const long decoded = ASN1_INTEGER_get(value);
    if (decoded < 0 ||
        static_cast<unsigned long>(decoded) > static_cast<unsigned long>(std::numeric_limits<int>::max()))
        return -1;
    return static_cast<int>(decoded);
}

QCA::SignatureAlgorithm signatureAlgorithmFromX509Alg(const X509_ALGOR *algorithm)
{
    if (!algorithm)
        return {};

    const ASN1_OBJECT *object         = nullptr;
    int                parameterType  = V_ASN1_UNDEF;
    const void        *parameterValue = nullptr;
    X509_ALGOR_get0(&object, &parameterType, &parameterValue, algorithm);
    if (!object)
        return {};

    const int nid = OBJ_obj2nid(object);
#ifdef NID_rsassaPss
    if (nid == NID_rsassaPss) {
        // RFC 8017 defaults when individual RSASSA-PSS-params fields are absent.
        QCA::SignatureDigest digest       = QCA::SignatureDigest::SHA1;
        QCA::SignatureDigest mgfDigest    = QCA::SignatureDigest::SHA1;
        int                  saltLength   = 20;
        int                  trailerField = 1;

        if (parameterType == V_ASN1_SEQUENCE && parameterValue) {
            const auto          *sequence = static_cast<const ASN1_STRING *>(parameterValue);
            const unsigned char *data     = ASN1_STRING_get0_data(sequence);
            RSA_PSS_PARAMS      *params   = d2i_RSA_PSS_PARAMS(nullptr, &data, qca_ASN1_STRING_length(sequence));
            if (!params)
                return {QCA::SignatureScheme::RSA_PSS, QCA::SignatureDigest::Unknown};

            if (params->hashAlgorithm)
                digest = signatureDigestFromX509Alg(params->hashAlgorithm);

            if (params->maskGenAlgorithm) {
                const ASN1_OBJECT *mgfObject         = nullptr;
                int                mgfParameterType  = V_ASN1_UNDEF;
                const void        *mgfParameterValue = nullptr;
                X509_ALGOR_get0(&mgfObject, &mgfParameterType, &mgfParameterValue, params->maskGenAlgorithm);
                if (!mgfObject || OBJ_obj2nid(mgfObject) != NID_mgf1 || mgfParameterType != V_ASN1_SEQUENCE ||
                    !mgfParameterValue) {
                    mgfDigest = QCA::SignatureDigest::Unknown;
                } else {
                    const auto          *mgfSequence = static_cast<const ASN1_STRING *>(mgfParameterValue);
                    const unsigned char *mgfData     = ASN1_STRING_get0_data(mgfSequence);
                    X509_ALGOR *mgfHashAlgorithm = d2i_X509_ALGOR(nullptr, &mgfData, qca_ASN1_STRING_length(mgfSequence));
                    if (mgfHashAlgorithm) {
                        mgfDigest = signatureDigestFromX509Alg(mgfHashAlgorithm);
                        X509_ALGOR_free(mgfHashAlgorithm);
                    } else {
                        mgfDigest = QCA::SignatureDigest::Unknown;
                    }
                }
            }

            if (params->saltLength)
                saltLength = nonNegativeAsn1IntegerToInt(params->saltLength);
            if (params->trailerField)
                trailerField = nonNegativeAsn1IntegerToInt(params->trailerField);

            RSA_PSS_PARAMS_free(params);
        } else if (parameterType != V_ASN1_UNDEF && parameterType != V_ASN1_NULL) {
            return {QCA::SignatureScheme::RSA_PSS, QCA::SignatureDigest::Unknown};
        }

        return {QCA::SignatureScheme::RSA_PSS, digest, mgfDigest, saltLength, trailerField};
    }
#endif
    return signatureAlgorithmFromNid(nid);
}
} // namespace

// If you get any more crashes in this code, please provide a copy
// of the cert to bradh AT frogmouth.net
static QByteArray get_cert_issuer_key_id(const X509_EXTENSION *ex, bool &valid)
{
    AUTHORITY_KEYID *akid = (AUTHORITY_KEYID *)our_X509V3_EXT_d2i(ex);
    if (!akid) {
        valid = false;
        return {};
    }
    QByteArray       out;
    if (akid->keyid)
        out = qca_ASN1_STRING_toByteArray(akid->keyid);
    AUTHORITY_KEYID_free(akid);
    return out;
}

// (taken from kdelibs) -- Justin
//
// This code is mostly taken from OpenSSL v0.9.5a
// by Eric Young
static QDateTime ASN1_UTCTIME_QDateTime(const ASN1_UTCTIME *asn1_tm)
{
#if defined(OPENSSL_IS_BORINGSSL)
    int64_t seconds;
    if (!asn1_tm || ASN1_TIME_to_posix(asn1_tm, &seconds) != 1)
        return {};
    return QDateTime::fromSecsSinceEpoch(seconds, TimeZoneUTC);
#elif defined(LIBRESSL_VERSION_NUMBER)
    if (!asn1_tm)
        return {};
    auto d = QByteArray::fromRawData(reinterpret_cast<const char *>(asn1_tm->data), asn1_tm->length);
    if (d.size() < 10)
        return QDateTime();
    int tzInd    = 0;
    int fractInd = 0;
    for (int i = 0; i < d.size(); i++) {
        if (d[i] >= '0' && d[i] <= '9')
            continue;
        if (i < 10)
            return QDateTime();
        if (d[i] == 'Z' && i > 0) {
            tzInd = i;
            if (i != d.size() - 1)  // not final Z or invalid fraction
                return QDateTime(); // Z has to be the final char
        } else if ((d[i] == '+' || d[i] == '-') && i > 0 && !tzInd) {
            if (d.size() != i + 5) // not +HHMM or invalid fraction
                return QDateTime();
            tzInd = i;
        } else if (d[i] == '.' && i > 0 && asn1_tm->type == V_ASN1_GENERALIZEDTIME && !fractInd && !tzInd) {
            fractInd = i;
        } else
            return QDateTime();
    }
    int fraction = 0;
    if (fractInd) {
        int fractSize = tzInd ? tzInd - fractInd : d.size() - fractInd;
        if (fractSize < 2 || fractSize > 4) // ".d[d[d]]"
            return QDateTime();
        fraction = QByteArray::fromRawData(d.data() + fractInd + 1, fractSize - 1).toInt();
        if (fractSize == 2) // ".d"
            fraction *= 100;
        if (fractSize == 3) // ".dd"
            fraction *= 10;
    }

    int tzOffset = 0;
    if (tzInd && d[tzInd] != 'Z') {
        tzOffset = (QByteArray::fromRawData(d.data() + tzInd + 1, 2).toInt() * 3600 +
                    QByteArray::fromRawData(d.data() + tzInd + 3, 2).toInt() * 60) *
            (d[tzInd] == '+' ? 1 : -1);
    }

    int year, month, day, hour, minute = 0, second = 0;
    int dateSize = fractInd ? fractInd : tzInd ? tzInd : d.size();
    if (asn1_tm->type == V_ASN1_GENERALIZEDTIME) {
        year  = QByteArray::fromRawData(d.data(), 4).toInt();
        month = QByteArray::fromRawData(d.data() + 4, 2).toInt();
        day   = QByteArray::fromRawData(d.data() + 6, 2).toInt();
        hour  = QByteArray::fromRawData(d.data() + 8, 2).toInt();
        if (dateSize >= 12)
            minute = QByteArray::fromRawData(d.data() + 10, 2).toInt();
        if (dateSize == 14)
            second = QByteArray::fromRawData(d.data() + 12, 2).toInt();
    } else {
        year = 2000 + QByteArray::fromRawData(d.data(), 2).toInt();
        if (year >= 2050)
            year -= 100;
        month  = QByteArray::fromRawData(d.data() + 2, 2).toInt();
        day    = QByteArray::fromRawData(d.data() + 4, 2).toInt();
        hour   = QByteArray::fromRawData(d.data() + 6, 2).toInt();
        minute = QByteArray::fromRawData(d.data() + 8, 2).toInt();
        if (dateSize == 12)
            second = QByteArray::fromRawData(d.data() + 10, 2).toInt();
    }

    return QDateTime(QDate(year, month, day),
                     QTime(hour, minute, second, fraction),
                     tzInd ? Qt::OffsetFromUTC : Qt::LocalTime,
                     tzOffset);
#else
    struct tm t {};
    if (!asn1_tm || ASN1_TIME_to_tm(asn1_tm, &t) != 1)
        return {};
    return QDateTime(
        QDate(1900 + t.tm_year, t.tm_mon + 1, t.tm_mday), QTime(t.tm_hour, t.tm_min, t.tm_sec), TimeZoneUTC);
#endif
}

static X509_EXTENSION *new_subject_key_id(X509 *cert)
{
    // BoringSSL's main libcrypto omits the config-based X509V3_EXT_conf_nid.
    // The typed digest and extension APIs are available in all supported backends.
    // RFC 5280 method 1 hashes the contents of the subjectPublicKey BIT STRING.
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  length = 0;
    if (X509_pubkey_digest(cert, EVP_sha1(), digest, &length) != 1)
        return nullptr;

    std::unique_ptr<ASN1_OCTET_STRING, decltype(&ASN1_OCTET_STRING_free)> id(ASN1_OCTET_STRING_new(),
                                                                             ASN1_OCTET_STRING_free);
    if (!id || ASN1_OCTET_STRING_set(id.get(), digest, length) != 1)
        return nullptr;
    return X509V3_EXT_i2d(NID_subject_key_identifier, 0, id.get());
}

static X509_EXTENSION *new_basic_constraints(bool ca, int pathlen)
{
    BASIC_CONSTRAINTS *bs = BASIC_CONSTRAINTS_new();
    if (!bs)
        return nullptr;
    bs->ca = (ca ? 1 : 0);
    // RFC 5280: pathLenConstraint may only appear in CA certificates.
    if (ca && pathlen >= 0) {
        bs->pathlen = ASN1_INTEGER_new();
        if (!bs->pathlen || ASN1_INTEGER_set(bs->pathlen, pathlen) != 1) {
            BASIC_CONSTRAINTS_free(bs);
            return nullptr;
        }
    }

    X509_EXTENSION *ex = X509V3_EXT_i2d(NID_basic_constraints, 1, bs); // 1 = critical
    BASIC_CONSTRAINTS_free(bs);
    return ex;
}

static void try_get_name_item(const X509_NAME *name, int nid, const CertificateInfoType &t, CertificateInfo *info)
{
    int loc;
    loc = -1;
    while ((loc = our_X509_NAME_get_index_by_NID(name, nid, loc)) != -1) {
        const X509_NAME_ENTRY *ne   = X509_NAME_get_entry(name, loc);
        const ASN1_STRING     *data = X509_NAME_ENTRY_get_data(ne);
        QByteArray             cs((const char *)ASN1_STRING_get0_data(data), qca_ASN1_STRING_length(data));
        info->insert(t, QString::fromLatin1(cs));
    }
}

static void try_get_name_item_by_oid(const X509_NAME           *name,
                                     const QString             &oidText,
                                     const CertificateInfoType &t,
                                     CertificateInfo           *info)
{
    ASN1_OBJECT *oid = OBJ_txt2obj(oidText.toLatin1().data(), 1); // 1 = only accept dotted input
    if (!oid)
        return;

    int loc;
    loc = -1;
    while ((loc = our_X509_NAME_get_index_by_OBJ(name, oid, loc)) != -1) {
        const X509_NAME_ENTRY *ne   = X509_NAME_get_entry(name, loc);
        const ASN1_STRING     *data = X509_NAME_ENTRY_get_data(ne);
        QByteArray             cs((const char *)ASN1_STRING_get0_data(data), qca_ASN1_STRING_length(data));
        info->insert(t, QString::fromLatin1(cs));
        qDebug() << "oid: " << oidText << ",  result: " << cs;
    }
    ASN1_OBJECT_free(oid);
}

static CertificateInfo get_cert_name(const X509_NAME *name)
{
    CertificateInfo info;
    try_get_name_item(name, NID_commonName, CommonName, &info);
    try_get_name_item(name, NID_countryName, Country, &info);
    try_get_name_item_by_oid(name, QStringLiteral("1.3.6.1.4.1.311.60.2.1.3"), IncorporationCountry, &info);
    try_get_name_item(name, NID_localityName, Locality, &info);
    try_get_name_item_by_oid(name, QStringLiteral("1.3.6.1.4.1.311.60.2.1.1"), IncorporationLocality, &info);
    try_get_name_item(name, NID_stateOrProvinceName, State, &info);
    try_get_name_item_by_oid(name, QStringLiteral("1.3.6.1.4.1.311.60.2.1.2"), IncorporationState, &info);
    try_get_name_item(name, NID_organizationName, Organization, &info);
    try_get_name_item(name, NID_organizationalUnitName, OrganizationalUnit, &info);

    // legacy email
    {
        CertificateInfo p9_info;
        try_get_name_item(name, NID_pkcs9_emailAddress, EmailLegacy, &p9_info);
        const QList<QString> emails = info.values(Email);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QMultiMapIterator<CertificateInfoType, QString> it(p9_info);
#else
        QMapIterator<CertificateInfoType, QString> it(p9_info);
#endif
        while (it.hasNext()) {
            it.next();
            if (!emails.contains(it.value()))
                info.insert(Email, it.value());
        }
    }

    return info;
}

static void get_basic_constraints(const X509_EXTENSION *ex, bool *ca, int *pathlen, bool &valid)
{
    const std::unique_ptr<BASIC_CONSTRAINTS, decltype(&BASIC_CONSTRAINTS_free)> bs(
        static_cast<BASIC_CONSTRAINTS *>(our_X509V3_EXT_d2i(ex)), BASIC_CONSTRAINTS_free);
    if (!bs) {
        valid = false;
        return;
    }
    *ca = bs->ca != 0;
    *pathlen = bs->pathlen ? nonNegativeAsn1IntegerToInt(bs->pathlen) : 0;
    if (*pathlen < 0)
        valid = false;
}

// RFC 5280 encodes IP addresses in SAN as exactly 4 or 16 octets.
// Read the ASN.1 buffer directly and format into stack storage.
static QString ipaddress_bytes_to_string(const ASN1_OCTET_STRING *address)
{
    const int size = qca_ASN1_STRING_length(address);
    if (size != 4 && size != 16)
        return {};
    const auto *data = ASN1_STRING_get0_data(address);
    if (!data)
        return {};
    char text[INET6_ADDRSTRLEN];
    if (!inet_ntop(size == 4 ? AF_INET : AF_INET6, data, text, sizeof(text)))
        return {};
    return QString::fromLatin1(text);
}

static QString numericOid(const ASN1_OBJECT *id)
{
    // Common otherName forms share the id-on prefix.
    static constexpr unsigned char prefix[] = {0x2b, 6, 1, 5, 5, 7, 8};
    const auto                    *bytes    = OBJ_get0_data(id);
    if (bytes && OBJ_length(id) == sizeof(prefix) + 1 && std::memcmp(bytes, prefix, sizeof(prefix)) == 0) {
        switch (bytes[sizeof(prefix)]) {
        case 5:
            return QStringLiteral("1.3.6.1.5.5.7.8.5");
        case 7:
            return QStringLiteral("1.3.6.1.5.5.7.8.7");
        case 9:
            return QStringLiteral("1.3.6.1.5.5.7.8.9");
        }
    }
    QByteArray buf(80, 0);
    const int  size = OBJ_obj2txt(buf.data(), buf.size(), id, 1);
    if (size <= 0)
        return {};
    if (size >= buf.size()) {
        buf.resize(size + 1);
        if (OBJ_obj2txt(buf.data(), buf.size(), id, 1) != size)
            return {};
    }
    return QString::fromLatin1(buf.constData(), size);
}

static QByteArray otherValueDer(ASN1_TYPE *value)
{
    const int size = i2d_ASN1_TYPE(value, nullptr);
    if (size <= 0)
        return {};
    QByteArray der(size, Qt::Uninitialized);
    auto      *out = reinterpret_cast<unsigned char *>(der.data());
    return i2d_ASN1_TYPE(value, &out) == size ? der : QByteArray();
}

static CertificateInfo get_cert_alt_name(const X509_EXTENSION *ex, bool &valid, CertContextProps *subject = nullptr)
{
    if (subject)
        subject->subjectAltNameDer =
            qca_ASN1_STRING_toByteArray(X509_EXTENSION_get_data(const_cast<X509_EXTENSION *>(ex)));
    CertificateInfo info;
    const std::unique_ptr<GENERAL_NAMES, decltype(&GENERAL_NAMES_free)> names(
        static_cast<GENERAL_NAMES *>(our_X509V3_EXT_d2i(ex)), GENERAL_NAMES_free);
    if (!names) {
        valid = false;
        return {};
    }

    for (int i = 0; i < sk_GENERAL_NAME_num(names.get()); ++i) {
        const auto *name = sk_GENERAL_NAME_value(names.get(), i);
        switch (name->type) {
        case GEN_EMAIL:
            info.insert(Email, QString::fromLatin1(qca_ASN1_STRING_toByteArray(name->d.rfc822Name)));
            break;
        case GEN_URI:
            info.insert(URI, QString::fromLatin1(qca_ASN1_STRING_toByteArray(name->d.uniformResourceIdentifier)));
            break;
        case GEN_DNS:
            info.insert(DNS, QString::fromLatin1(qca_ASN1_STRING_toByteArray(name->d.dNSName)));
            break;
        case GEN_IPADD: {
            const auto ip = ipaddress_bytes_to_string(name->d.iPAddress);
            if (ip.isEmpty()) {
                valid = false;
                return {};
            }
            info.insert(IPAddress, ip);
            break;
        }
        case GEN_OTHERNAME: {
            const auto *other = name->d.otherName;
            if (!other || !other->type_id) {
                valid = false;
                return {};
            }
            const QString oid = numericOid(other->type_id);
            const auto    der = other->value ? otherValueDer(other->value) : QByteArray();
            if (oid.isEmpty() || der.isEmpty()) {
                valid = false;
                return {};
            }
            if (subject)
                subject->subjectOtherNames.append(CertificateOtherName {oid, der});
            const bool srv     = oid == QLatin1String("1.3.6.1.5.5.7.8.7");
            const bool mailbox = oid == QLatin1String("1.3.6.1.5.5.7.8.9");
            if (!srv && !mailbox && oid != QLatin1String("1.3.6.1.5.5.7.8.5"))
                break;
            if (other->value->type != (srv ? V_ASN1_IA5STRING : V_ASN1_UTF8STRING) ||
                !other->value->value.asn1_string) {
                valid = false;
                return {};
            }
            const auto bytes = qca_ASN1_STRING_toByteArray(other->value->value.asn1_string);
            const auto text  = QString::fromUtf8(bytes);
            if (bytes.isEmpty() || bytes.contains(char(0)) || text.toUtf8() != bytes ||
                (srv && text.size() != bytes.size())) {
                valid = false;
                return {};
            }
            info.insert(srv ? SRVName : mailbox ? SmtpUTF8Mailbox : XMPP, text);
            break;
        }
        default:
            break;
        }
    }
    return info;
}

static GENERAL_NAME *new_general_name(const CertificateInfoType &t, const QString &val)
{
    std::unique_ptr<GENERAL_NAME, decltype(&GENERAL_NAME_free)> allocated(GENERAL_NAME_new(), GENERAL_NAME_free);
    if (!allocated)
        return nullptr;
    auto *name = allocated.get();
    if (t.known() == XMPP || t.known() == SRVName || t.known() == SmtpUTF8Mailbox) {
        OTHERNAME *other = OTHERNAME_new();
        if (!other)
            return nullptr;
        name->type = GEN_OTHERNAME;
        name->d.otherName = other;
        // OTHERNAME_new initializes these members on supported ASN.1 backends.
        ASN1_OBJECT_free(other->type_id);
        const bool srv = t.known() == SRVName;
        other->type_id = OBJ_txt2obj(t.id().toLatin1().constData(), 1);
        if (!other->value)
            other->value = ASN1_TYPE_new();
        if (val.isEmpty() || val.contains(QChar(0)) || (srv && val.toUtf8().size() != val.size()))
            return nullptr;
        const int type = srv ? V_ASN1_IA5STRING : V_ASN1_UTF8STRING;
        ASN1_STRING *str = ASN1_STRING_type_new(type);
        if (!other->type_id || !other->value || !str || qca_ASN1_STRING_set(str, val.toUtf8()) != 1) {
            ASN1_STRING_free(str);
            return nullptr;
        }
        ASN1_TYPE_set(other->value, type, str);
    } else if (t.known() == IPAddress) {
        // Use the native IPv4/IPv6 parser; reject embedded NULs before
        // passing the text to its null-terminated interface.
        const auto bytes = val.toUtf8();
        if (bytes.contains('\0'))
            return nullptr;
        ASN1_OCTET_STRING *ip = a2i_IPADDRESS(bytes.constData());
        if (!ip)
            return nullptr;
        GENERAL_NAME_set0_value(name, GEN_IPADD, ip);
    } else {
        int type;
        switch (t.known()) {
        case Email: type = GEN_EMAIL; break;
        case URI: type = GEN_URI; break;
        case DNS: type = GEN_DNS; break;
        default: return nullptr;
        }
        const auto bytes = val.toLatin1();
        ASN1_STRING *str = ASN1_STRING_type_new(V_ASN1_IA5STRING);
        if (!str || qca_ASN1_STRING_set(str, bytes) != 1) {
            ASN1_STRING_free(str);
            return nullptr;
        }
        GENERAL_NAME_set0_value(name, type, str);
    }
    // Transfer ownership to the caller.
    return allocated.release();
}

static GENERAL_NAME *newOtherName(const CertificateOtherName &entry)
{
    if (entry.oid.isEmpty() || entry.oid.contains(QChar(0)) || entry.valueDer.isEmpty())
        return nullptr;
    std::unique_ptr<GENERAL_NAME, decltype(&GENERAL_NAME_free)> name(GENERAL_NAME_new(), GENERAL_NAME_free);
    if (!name)
        return nullptr;
    OTHERNAME *other = OTHERNAME_new();
    if (!other)
        return nullptr;
    name->type        = GEN_OTHERNAME;
    name->d.otherName = other;
    ASN1_OBJECT_free(other->type_id);
    other->type_id = OBJ_txt2obj(entry.oid.toLatin1().constData(), 1);
    if (!other->type_id || numericOid(other->type_id) != entry.oid)
        return nullptr;
    const auto *start  = reinterpret_cast<const unsigned char *>(entry.valueDer.constData());
    const auto *cursor = start;
    ASN1_TYPE_free(other->value);
    other->value = d2i_ASN1_TYPE(nullptr, &cursor, entry.valueDer.size());
    if (!other->value || cursor != start + entry.valueDer.size() || otherValueDer(other->value) != entry.valueDer)
        return nullptr;
    return name.release();
}

static X509_EXTENSION *new_cert_subject_alt_name(const CertificateInfo &info, const QList<CertificateOtherName> &extra)
{
    const auto freeNames = [](GENERAL_NAMES *names) { sk_GENERAL_NAME_pop_free(names, GENERAL_NAME_free); };
    const std::unique_ptr<GENERAL_NAMES, decltype(freeNames)> names(sk_GENERAL_NAME_new_null(), freeNames);
    if (!names)
        return nullptr;
    for (auto it = info.cbegin(); it != info.cend(); ++it) {
        if (it.key().section() != CertificateInfoType::AlternativeName || it.value().isEmpty())
            continue;
        GENERAL_NAME *name = new_general_name(it.key(), it.value());
        if (!name || !sk_GENERAL_NAME_push(names.get(), name)) {
            GENERAL_NAME_free(name);
            return nullptr;
        }
    }
    for (const auto &entry : extra) {
        auto *name = newOtherName(entry);
        if (!name || !sk_GENERAL_NAME_push(names.get(), name)) {
            GENERAL_NAME_free(name);
            return nullptr;
        }
    }
    if (!sk_GENERAL_NAME_num(names.get()))
        return nullptr;
    return X509V3_EXT_i2d(NID_subject_alt_name, 0, names.get());
}

enum ConstraintBit
{
    Bit_DigitalSignature   = 0,
    Bit_NonRepudiation     = 1,
    Bit_KeyEncipherment    = 2,
    Bit_DataEncipherment   = 3,
    Bit_KeyAgreement       = 4,
    Bit_KeyCertificateSign = 5,
    Bit_CRLSign            = 6,
    Bit_EncipherOnly       = 7,
    Bit_DecipherOnly       = 8
};

static X509_EXTENSION *new_cert_key_usage(const Constraints &constraints)
{
    ASN1_BIT_STRING *keyusage = nullptr;
    for (int n = 0; n < constraints.count(); ++n) {
        int bit = -1;
        switch (constraints[n].known()) {
        case DigitalSignature:
            bit = Bit_DigitalSignature;
            break;
        case NonRepudiation:
            bit = Bit_NonRepudiation;
            break;
        case KeyEncipherment:
            bit = Bit_KeyEncipherment;
            break;
        case DataEncipherment:
            bit = Bit_DataEncipherment;
            break;
        case KeyAgreement:
            bit = Bit_KeyAgreement;
            break;
        case KeyCertificateSign:
            bit = Bit_KeyCertificateSign;
            break;
        case CRLSign:
            bit = Bit_CRLSign;
            break;
        case EncipherOnly:
            bit = Bit_EncipherOnly;
            break;
        case DecipherOnly:
            bit = Bit_DecipherOnly;
            break;
        default:
            break;
        }
        if (bit != -1) {
            if (!keyusage)
                keyusage = ASN1_BIT_STRING_new();
            if (!keyusage || ASN1_BIT_STRING_set_bit(keyusage, bit, 1) != 1) {
                ASN1_BIT_STRING_free(keyusage);
                return nullptr;
            }
        }
    }
    if (!keyusage)
        return nullptr;

    X509_EXTENSION *ex = X509V3_EXT_i2d(NID_key_usage, 1, keyusage); // 1 = critical
    ASN1_BIT_STRING_free(keyusage);
    return ex;
}

static Constraints get_cert_key_usage(const X509_EXTENSION *ex, bool &valid)
{
    Constraints constraints;
    int         bit_table[9] = {DigitalSignature,
                                NonRepudiation,
                                KeyEncipherment,
                                DataEncipherment,
                                KeyAgreement,
                                KeyCertificateSign,
                                CRLSign,
                                EncipherOnly,
                                DecipherOnly};

    ASN1_BIT_STRING *keyusage = (ASN1_BIT_STRING *)our_X509V3_EXT_d2i(ex);
    if (!keyusage) {
        valid = false;
        return {};
    }
    for (int n = 0; n < 9; ++n) {
        if (ASN1_BIT_STRING_get_bit(keyusage, n))
            constraints += ConstraintType((ConstraintTypeKnown)bit_table[n]);
    }
    ASN1_BIT_STRING_free(keyusage);
    return constraints;
}

static X509_EXTENSION *new_cert_ext_key_usage(const Constraints &constraints)
{
    EXTENDED_KEY_USAGE *extkeyusage = nullptr;
    for (int n = 0; n < constraints.count(); ++n) {
        int nid = -1;
        // TODO: don't use known/nid, and instead just use OIDs
        switch (constraints[n].known()) {
        case ServerAuth:
            nid = NID_server_auth;
            break;
        case ClientAuth:
            nid = NID_client_auth;
            break;
        case CodeSigning:
            nid = NID_code_sign;
            break;
        case EmailProtection:
            nid = NID_email_protect;
            break;
        case IPSecEndSystem:
            nid = NID_ipsecEndSystem;
            break;
        case IPSecTunnel:
            nid = NID_ipsecTunnel;
            break;
        case IPSecUser:
            nid = NID_ipsecUser;
            break;
        case TimeStamping:
            nid = NID_time_stamp;
            break;
        case OCSPSigning:
            nid = NID_OCSP_sign;
            break;
        default:
            break;
        }
        if (nid != -1) {
            if (!extkeyusage)
                extkeyusage = sk_ASN1_OBJECT_new_null();
            ASN1_OBJECT *obj = OBJ_nid2obj(nid);
            if (!extkeyusage || !obj || !sk_ASN1_OBJECT_push(extkeyusage, obj)) {
                sk_ASN1_OBJECT_pop_free(extkeyusage, ASN1_OBJECT_free);
                return nullptr;
            }
        }
    }
    if (!extkeyusage)
        return nullptr;

    X509_EXTENSION *ex = X509V3_EXT_i2d(NID_ext_key_usage, 0, extkeyusage); // 0 = not critical
    sk_ASN1_OBJECT_pop_free(extkeyusage, ASN1_OBJECT_free);
    return ex;
}

static Constraints get_cert_ext_key_usage(const X509_EXTENSION *ex, bool &valid)
{
    Constraints constraints;

    EXTENDED_KEY_USAGE *extkeyusage = (EXTENDED_KEY_USAGE *)our_X509V3_EXT_d2i(ex);
    if (!extkeyusage) {
        valid = false;
        return {};
    }
    for (int n = 0; n < sk_ASN1_OBJECT_num(extkeyusage); ++n) {
        ASN1_OBJECT *obj = sk_ASN1_OBJECT_value(extkeyusage, n);
        int          nid = OBJ_obj2nid(obj);
        if (nid == NID_undef)
            continue;

        // TODO: don't use known/nid, and instead just use OIDs
        int t = -1;
        switch (nid) {
        case NID_server_auth:
            t = ServerAuth;
            break;
        case NID_client_auth:
            t = ClientAuth;
            break;
        case NID_code_sign:
            t = CodeSigning;
            break;
        case NID_email_protect:
            t = EmailProtection;
            break;
        case NID_ipsecEndSystem:
            t = IPSecEndSystem;
            break;
        case NID_ipsecTunnel:
            t = IPSecTunnel;
            break;
        case NID_ipsecUser:
            t = IPSecUser;
            break;
        case NID_time_stamp:
            t = TimeStamping;
            break;
        case NID_OCSP_sign:
            t = OCSPSigning;
            break;
        };

        if (t == -1)
            continue;

        constraints.append(ConstraintType((ConstraintTypeKnown)t));
    }
    sk_ASN1_OBJECT_pop_free(extkeyusage, ASN1_OBJECT_free);
    return constraints;
}

static X509_EXTENSION *new_cert_policies(const QStringList &policies)
{
    STACK_OF(POLICYINFO) *pols = nullptr;
    for (int n = 0; n < policies.count(); ++n) {
        const QByteArray cs  = policies[n].toLatin1();
        ASN1_OBJECT     *obj = OBJ_txt2obj(cs.data(), 1); // 1 = only accept dotted input
        if (!pols)
            pols = sk_POLICYINFO_new_null();
        POLICYINFO *pol = POLICYINFO_new();
        if (!obj || !pols || !pol) {
            ASN1_OBJECT_free(obj);
            POLICYINFO_free(pol);
            sk_POLICYINFO_pop_free(pols, POLICYINFO_free);
            return nullptr;
        }
        ASN1_OBJECT_free(pol->policyid);
        pol->policyid = obj;
        if (!sk_POLICYINFO_push(pols, pol)) {
            POLICYINFO_free(pol);
            sk_POLICYINFO_pop_free(pols, POLICYINFO_free);
            return nullptr;
        }
    }
    if (!pols)
        return nullptr;

    X509_EXTENSION *ex = X509V3_EXT_i2d(NID_certificate_policies, 0, pols); // 0 = not critical
    sk_POLICYINFO_pop_free(pols, POLICYINFO_free);
    return ex;
}

static QStringList get_cert_policies(const X509_EXTENSION *ex, bool &valid)
{
    QStringList out;
    STACK_OF(POLICYINFO) *pols = (STACK_OF(POLICYINFO) *)our_X509V3_EXT_d2i(ex);
    if (!pols) {
        valid = false;
        return {};
    }
    for (int n = 0; n < sk_POLICYINFO_num(pols); ++n) {
        POLICYINFO *pol = sk_POLICYINFO_value(pols, n);
        QByteArray  buf(128, 0);
        const auto  len = OBJ_obj2txt((char *)buf.data(), buf.size(), pol->policyid, 1); // 1 = only accept dotted input
        if (len > 0)
            out += QString::fromLatin1(buf.left(len));
    }
    sk_POLICYINFO_pop_free(pols, POLICYINFO_free);
    return out;
}

static QByteArray get_cert_subject_key_id(const X509_EXTENSION *ex, bool &valid)
{
    ASN1_OCTET_STRING *skid = (ASN1_OCTET_STRING *)our_X509V3_EXT_d2i(ex);
    if (!skid) {
        valid = false;
        return {};
    }
    const QByteArray   out  = qca_ASN1_STRING_toByteArray(skid);
    ASN1_OCTET_STRING_free(skid);
    return out;
}

template<typename Add>
static bool addCertificateExtensions(const CertificateInfo             &info,
                                     const Constraints                 &constraints,
                                     const QStringList                 &policies,
                                     bool                               isCA,
                                     int                                pathLimit,
                                     const QList<CertificateOtherName> &extra,
                                     Add                                add)
{
    const auto append = [&](X509_EXTENSION *extension, bool required) {
        std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ex(extension, X509_EXTENSION_free);
        return ex ? add(ex) : !required;
    };
    bool hasAltName = !extra.isEmpty(), hasKeyUsage = false, hasExtendedKeyUsage = false;
    for (auto it = info.cbegin(); it != info.cend(); ++it)
        hasAltName |= it.key().section() == CertificateInfoType::AlternativeName && !it.value().isEmpty();
    for (const auto &constraint : constraints) {
        hasKeyUsage |= constraint.section() == ConstraintType::KeyUsage;
        hasExtendedKeyUsage |= constraint.section() == ConstraintType::ExtendedKeyUsage;
    }
    return append(new_basic_constraints(isCA, pathLimit), true) &&
        append(new_cert_subject_alt_name(info, extra), hasAltName) &&
        append(new_cert_key_usage(constraints), hasKeyUsage) &&
        append(new_cert_ext_key_usage(constraints), hasExtendedKeyUsage) &&
        append(new_cert_policies(policies), !policies.isEmpty());
}

static bool addCertificateExtensions(X509                              *cert,
                                     const CertificateInfo             &info,
                                     const Constraints                 &constraints,
                                     const QStringList                 &policies,
                                     bool                               isCA,
                                     int                                pathLimit,
                                     const QList<CertificateOtherName> &extra)
{
    const std::unique_ptr<X509_EXTENSION, decltype(&X509_EXTENSION_free)> ski(new_subject_key_id(cert),
                                                                            X509_EXTENSION_free);
    return ski && X509_add_ext(cert, ski.get(), -1) == 1 &&
        addCertificateExtensions(info, constraints, policies, isCA, pathLimit, extra, [&](const auto &ex) {
               return X509_add_ext(cert, ex.get(), -1) == 1;
           });
}

bool sameChain(STACK_OF(X509) * ossl, const QList<const MyCertContext *> &qca)
{
    if (sk_X509_num(ossl) != qca.count())
        return false;

    for (int n = 0; n < sk_X509_num(ossl); ++n) {
        X509 *a = sk_X509_value(ossl, n);
        X509 *b = qca[n]->item.cert;
        if (X509_cmp(a, b) != 0)
            return false;
    }

    return true;
}

static bool usage_check(const MyCertContext &cc, UsageMode u)
{
    if (cc._props.constraints.isEmpty()) {
        // then any usage is OK
        return true;
    }

    switch (u) {
    case UsageAny:
        return true;
        break;
    case UsageTLSServer:
        return cc._props.constraints.contains(ServerAuth);
        break;
    case UsageTLSClient:
        return cc._props.constraints.contains(ClientAuth);
        break;
    case UsageCodeSigning:
        return cc._props.constraints.contains(CodeSigning);
        break;
    case UsageEmailProtection:
        return cc._props.constraints.contains(EmailProtection);
        break;
    case UsageTimeStamping:
        return cc._props.constraints.contains(TimeStamping);
        break;
    case UsageCRLSigning:
        return cc._props.constraints.contains(CRLSign);
        break;
    default:
        return true;
    }
}

MyCertContext::MyCertContext(Provider *p)
    : CertContext(p)
{
    // printf("[%p] ** created\n", this);
}

MyCertContext::MyCertContext(const MyCertContext &from)
    : CertContext(from)
    , item(from.item)
    , _props(from._props)
{
    // printf("[%p] ** created as copy (from [%p])\n", this, &from);
}

MyCertContext::~MyCertContext()
{
    // printf("[%p] ** deleted\n", this);
}

Provider::Context *MyCertContext::clone() const
{
    return new MyCertContext(*this);
}

QByteArray MyCertContext::toDER() const
{
    return item.toDER();
}

QString MyCertContext::toPEM() const
{
    return item.toPEM();
}

ConvertResult MyCertContext::fromDER(const QByteArray &a)
{
    _props          = CertContextProps();
    ConvertResult r = item.fromDER(a, X509Item::TypeCert);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

ConvertResult MyCertContext::fromPEM(const QString &s)
{
    _props          = CertContextProps();
    ConvertResult r = item.fromPEM(s, X509Item::TypeCert);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

bool MyCertContext::fromX509(X509 *x)
{
    if (!x || X509_up_ref(x) != 1)
        return false;
    item.reset();
    _props = CertContextProps();
    item.cert = x;
    if (make_props())
        return true;
    item.reset();
    return false;
}

bool MyCertContext::createSelfSigned(const CertificateOptions &opts, const PKeyContext &priv)
{
    _props = CertContextProps();
    item.reset();

    const auto *native = dynamic_cast<const MyPKeyContext *>(&priv);
    if (!native || !native->key() || !native->get_pkey())
        return false;
    if (priv.key()->type() != PKey::RSA && priv.key()->type() != PKey::DSA)
        return false;

    std::unique_ptr<X509, decltype(&X509_free)> x(X509_new(), X509_free);
    const std::unique_ptr<BIGNUM, decltype(&BN_free)> bn(bi2bn(opts.serialNumber()), BN_free);
    const std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)> name(new_cert_name(opts.info()), X509_NAME_free);
    EVP_PKEY *pk = native->get_pkey();
    if (!x || !bn || !name || !opts.notValidBefore().isValid() || !opts.notValidAfter().isValid() ||
        opts.notValidBefore() >= opts.notValidAfter() || X509_set_version(x.get(), 2) != 1 ||
        !BN_to_ASN1_INTEGER(bn.get(), X509_get_serialNumber(x.get())) ||
        !ASN1_TIME_set(X509_getm_notBefore(x.get()), opts.notValidBefore().toSecsSinceEpoch()) ||
        !ASN1_TIME_set(X509_getm_notAfter(x.get()), opts.notValidAfter().toSecsSinceEpoch()) ||
        X509_set_pubkey(x.get(), pk) != 1 || X509_set_subject_name(x.get(), name.get()) != 1 ||
        X509_set_issuer_name(x.get(), name.get()) != 1 ||
        !addCertificateExtensions(x.get(),
                                  opts.info(),
                                  opts.constraints(),
                                  opts.policies(),
                                  opts.isCA(),
                                  opts.pathLimit(),
                                  opts.otherNames()) ||
        X509_sign(x.get(), pk, EVP_sha256()) <= 0) {
        qWarning("qca-ossl: cannot create self-signed certificate");
        return false;
    }
    item.cert = x.release();
    if (make_props())
        return true;
    item.reset();
    return false;
}

const CertContextProps *MyCertContext::props() const
{
    // printf("[%p] grabbing props\n", this);
    return &_props;
}

bool MyCertContext::compare(const CertContext *other) const
{
    const CertContextProps *a = &_props;
    const CertContextProps *b = other->props();

    PublicKey    akey, bkey;
    PKeyContext *ac = subjectPublicKey();
    akey.change(ac);
    PKeyContext *bc = other->subjectPublicKey();
    bkey.change(bc);

    // logic from Botan
    if (a->sig != b->sig || a->sigalgo != b->sigalgo || akey != bkey)
        return false;

    if (a->issuer != b->issuer || a->subject != b->subject)
        return false;
    if (a->serial != b->serial || a->version != b->version)
        return false;
    if (a->start != b->start || a->end != b->end)
        return false;

    return true;
}

PKeyContext *MyCertContext::subjectPublicKey() const
{
    MyPKeyContext *kc   = new MyPKeyContext(provider());
    EVP_PKEY      *pkey = X509_get_pubkey(item.cert);
    PKeyBase      *kb   = kc->pkeyToBase(pkey, false);
    kc->setKey(kb);
    return kc;
}

bool MyCertContext::isIssuerOf(const CertContext *other) const
{
    // to check a single issuer, we make a list of 1
    STACK_OF(X509) *untrusted_list = sk_X509_new_null();

    const MyCertContext *our_cc = this;
    X509                *x      = our_cc->item.cert;
    X509_up_ref(x);
    sk_X509_push(untrusted_list, x);

    const MyCertContext *other_cc = static_cast<const MyCertContext *>(other);
    X509                *ox       = other_cc->item.cert;

    X509_STORE *store = X509_STORE_new();

    X509_STORE_CTX *ctx = X509_STORE_CTX_new();
    X509_STORE_CTX_init(ctx, store, ox, untrusted_list);

    // we don't care about the verify result here
    X509_verify_cert(ctx);

    // grab the chain, which may not be fully populated
    STACK_OF(X509) *chain = X509_STORE_CTX_get0_chain(ctx);

    bool ok = false;

    // chain should be exactly 2 items
    QList<const MyCertContext *> expected;
    expected += other_cc;
    expected += our_cc;
    if (chain && sameChain(chain, expected))
        ok = true;

    // cleanup
    X509_STORE_CTX_free(ctx);
    X509_STORE_free(store);
    sk_X509_pop_free(untrusted_list, X509_free);

    return ok;
}

bool MyCertContext::make_props()
{
    bool valid = true;
    X509            *x = item.cert;
    CertContextProps p;

    p.version = X509_get_version(x);

    ASN1_INTEGER *ai = X509_get_serialNumber(x);
    if (ai) {
        char   *rep = i2s_ASN1_INTEGER(nullptr, ai);
        QString str = QString::fromLatin1(rep);
        OPENSSL_free(rep);
        p.serial.fromString(str);
    }

    p.start = ASN1_UTCTIME_QDateTime(X509_get0_notBefore(x));
    p.end   = ASN1_UTCTIME_QDateTime(X509_get0_notAfter(x));
    // qDebug() << p.start << " - " << p.end;

    CertificateInfo subject, issuer;

    subject = get_cert_name(X509_get_subject_name(x));
    issuer  = get_cert_name(X509_get_issuer_name(x));

    p.isSelfSigned = (X509_V_OK == X509_check_issued(x, x));

    p.isCA      = false;
    p.pathLimit = 0;
    int pos     = X509_get_ext_by_NID(x, NID_basic_constraints, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            get_basic_constraints(ex, &p.isCA, &p.pathLimit, valid);
    }

    pos = X509_get_ext_by_NID(x, NID_subject_alt_name, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            subject.unite(get_cert_alt_name(ex, valid, &p));
    }

    pos = X509_get_ext_by_NID(x, NID_issuer_alt_name, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            issuer.unite(get_cert_alt_name(ex, valid));
    }

    pos = X509_get_ext_by_NID(x, NID_key_usage, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            p.constraints = get_cert_key_usage(ex, valid);
    }

    pos = X509_get_ext_by_NID(x, NID_ext_key_usage, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            p.constraints += get_cert_ext_key_usage(ex, valid);
    }

    pos = X509_get_ext_by_NID(x, NID_certificate_policies, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            p.policies = get_cert_policies(ex, valid);
    }

    const ASN1_BIT_STRING *signature    = nullptr;
    const X509_ALGOR      *signatureAlg = nullptr;

    X509_get0_signature(&signature, &signatureAlg, x);
    p.sig     = qca_ASN1_STRING_toByteArray(signature);
    p.sigalgo = signatureAlgorithmFromX509Alg(signatureAlg);

    pos = X509_get_ext_by_NID(x, NID_subject_key_identifier, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            p.subjectId += get_cert_subject_key_id(ex, valid);
    }

    pos = X509_get_ext_by_NID(x, NID_authority_key_identifier, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_get_ext(x, pos);
        if (ex)
            p.issuerId += get_cert_issuer_key_id(ex, valid);
    }

    // FIXME: super hack
    CertificateOptions opts;
    opts.setInfo(subject);
    p.subject = opts.infoOrdered();
    opts.setInfo(issuer);
    p.issuer = opts.infoOrdered();

    if (!valid) {
        qWarning("qca-ossl: invalid encoded certificate, CSR or CRL extension");
        return false;
    }
    _props = p;
    return true;
    // printf("[%p] made props: [%s]\n", this, qPrintable(_props.subject[CommonName].value()));
}

X509Item::X509Item()
{
    cert = nullptr;
    req  = nullptr;
    crl  = nullptr;
}

X509Item::X509Item(const X509Item &from)
{
    cert  = nullptr;
    req   = nullptr;
    crl   = nullptr;
    *this = from;
}

X509Item::~X509Item()
{
    reset();
}

X509Item &X509Item::operator=(const X509Item &from)
{
    if (this != &from) {
        reset();
        cert = from.cert;
        req  = from.req;
        crl  = from.crl;

        if (cert)
            X509_up_ref(cert);
        if (req) {
            // Not exposed, so copy
            req = X509_REQ_dup(req);
        }
        if (crl)
            X509_CRL_up_ref(crl);
    }

    return *this;
}

void X509Item::reset()
{
    if (cert) {
        X509_free(cert);
        cert = nullptr;
    }
    if (req) {
        X509_REQ_free(req);
        req = nullptr;
    }
    if (crl) {
        X509_CRL_free(crl);
        crl = nullptr;
    }
}

bool X509Item::isNull() const
{
    return (!cert && !req && !crl);
}

QByteArray X509Item::toDER() const
{
    BIO *bo = BIO_new(BIO_s_mem());
    if (cert)
        i2d_X509_bio(bo, cert);
    else if (req)
        i2d_X509_REQ_bio(bo, req);
    else if (crl)
        i2d_X509_CRL_bio(bo, crl);
    const QByteArray buf = bio2ba(bo);
    return buf;
}

QString X509Item::toPEM() const
{
    BIO *bo = BIO_new(BIO_s_mem());
    if (cert)
        PEM_write_bio_X509(bo, cert);
    else if (req)
        PEM_write_bio_X509_REQ(bo, req);
    else if (crl)
        PEM_write_bio_X509_CRL(bo, crl);
    const QByteArray buf = bio2ba(bo);
    return QString::fromLatin1(buf);
}

ConvertResult X509Item::fromDER(const QByteArray &in, X509Item::Type t)
{
    reset();

    BIO *bi = BIO_new(BIO_s_mem());
    BIO_write(bi, in.data(), in.size());

    if (t == TypeCert)
        cert = d2i_X509_bio(bi, nullptr);
    else if (t == TypeReq)
        req = d2i_X509_REQ_bio(bi, nullptr);
    else if (t == TypeCRL)
        crl = d2i_X509_CRL_bio(bi, nullptr);

    BIO_free(bi);

    if (isNull())
        return ErrorDecode;

    return ConvertGood;
}

ConvertResult X509Item::fromPEM(const QString &s, X509Item::Type t)
{
    reset();

    const QByteArray in = s.toLatin1();
    BIO             *bi = BIO_new(BIO_s_mem());
    BIO_write(bi, in.data(), in.size());

    if (t == TypeCert)
        cert = PEM_read_bio_X509(bi, nullptr, passphrase_cb, nullptr);
    else if (t == TypeReq)
        req = PEM_read_bio_X509_REQ(bi, nullptr, passphrase_cb, nullptr);
    else if (t == TypeCRL)
        crl = PEM_read_bio_X509_CRL(bi, nullptr, passphrase_cb, nullptr);

    BIO_free(bi);

    if (isNull())
        return ErrorDecode;

    return ConvertGood;
}

namespace {

bool appendCertificates(STACK_OF(X509) * destination, const QList<CertContext *> &certificates)
{
    for (const auto *certificate : certificates) {
        const auto *native = qobject_cast<const MyCertContext *>(certificate);
        X509Item    imported;
        if (!native && (!certificate || imported.fromDER(certificate->toDER(), X509Item::TypeCert) != ConvertGood))
            return false;

        X509 *x509 = native ? native->item.cert : imported.cert;
        if (!x509 || X509_up_ref(x509) != 1)
            return false;
        if (sk_X509_push(destination, x509) <= 0) {
            X509_free(x509);
            return false;
        }
    }
    return true;
}

Validity verifyCertificate(const MyCertContext        &certificate,
                           const QList<CertContext *> &trusted,
                           const QList<CertContext *> &untrusted,
                           const QList<CRLContext *>  &crls,
                           UsageMode                   usage,
                           bool                        orderedChain)
{
    const auto freeStack = [](STACK_OF(X509) * stack) { sk_X509_pop_free(stack, X509_free); };
    const std::unique_ptr<STACK_OF(X509), decltype(freeStack)>            anchors(sk_X509_new_null(), freeStack);
    const std::unique_ptr<STACK_OF(X509), decltype(freeStack)>            issuers(sk_X509_new_null(), freeStack);
    const std::unique_ptr<X509_STORE, decltype(&X509_STORE_free)>         store(X509_STORE_new(), X509_STORE_free);
    const std::unique_ptr<X509_STORE_CTX, decltype(&X509_STORE_CTX_free)> ctx(X509_STORE_CTX_new(),
                                                                              X509_STORE_CTX_free);
    if (!certificate.item.cert || !anchors || !issuers || !store || !ctx ||
        !appendCertificates(anchors.get(), trusted) || !appendCertificates(issuers.get(), untrusted))
        return ErrorValidityUnknown;

    for (const auto *crl : crls) {
        const auto *native = qobject_cast<const MyCRLContext *>(crl);
        X509Item    imported;
        if (!native && (!crl || imported.fromDER(crl->toDER(), X509Item::TypeCRL) != ConvertGood))
            return ErrorValidityUnknown;
        if (X509_STORE_add_crl(store.get(), native ? native->item.crl : imported.crl) != 1)
            return ErrorValidityUnknown;
    }

    if (X509_STORE_CTX_init(ctx.get(), store.get(), certificate.item.cert, issuers.get()) != 1)
        return ErrorValidityUnknown;
    X509_STORE_CTX_set0_trusted_stack(ctx.get(), anchors.get());

    const int verified = X509_verify_cert(ctx.get());
    const int error    = X509_STORE_CTX_get_error(ctx.get());
    if (verified != 1 || error != X509_V_OK)
        return convert_verify_error(error);

    if (orderedChain) {
        const auto *chain = X509_STORE_CTX_get0_chain(ctx.get());
        // The verifier may append a trusted root. All supplied certificates
        // must appear in order before it.
        const int issuerCount = sk_X509_num(issuers.get());
        if (sk_X509_num(chain) <= issuerCount)
            return ErrorValidityUnknown;
        for (int i = 0; i < issuerCount; ++i) {
            if (X509_cmp(sk_X509_value(chain, i + 1), sk_X509_value(issuers.get(), i)) != 0)
                return ErrorValidityUnknown;
        }
    }

    return usage_check(certificate, usage) ? ValidityGood : ErrorInvalidPurpose;
}

} // namespace

Validity MyCertContext::validate(const QList<CertContext *> &trusted,
                                 const QList<CertContext *> &untrusted,
                                 const QList<CRLContext *>  &crls,
                                 UsageMode                   u,
                                 ValidateFlags               vf) const
{
    Q_UNUSED(vf);
    return verifyCertificate(*this, trusted, untrusted, crls, u, false);
}

Validity MyCertContext::validate_chain(const QList<CertContext *> &chain,
                                       const QList<CertContext *> &trusted,
                                       const QList<CRLContext *>  &crls,
                                       UsageMode                   u,
                                       ValidateFlags               vf) const
{
    Q_UNUSED(vf);
    if (chain.isEmpty())
        return ErrorValidityUnknown;
    const auto *certificate = qobject_cast<const MyCertContext *>(chain.constFirst());
    if (!certificate)
        return ErrorValidityUnknown;
    return verifyCertificate(*certificate, trusted, chain.mid(1), crls, u, true);
}

// ---------------------------------------------------------------------
// MyCRLContext
// ---------------------------------------------------------------------
MyCRLContext::MyCRLContext(Provider *p)
    : CRLContext(p)
{
}

MyCRLContext::MyCRLContext(const MyCRLContext &from)
    : CRLContext(from)
    , item(from.item)
{
}

Provider::Context *MyCRLContext::clone() const
{
    return new MyCRLContext(*this);
}

QByteArray MyCRLContext::toDER() const
{
    return item.toDER();
}

QString MyCRLContext::toPEM() const
{
    return item.toPEM();
}

ConvertResult MyCRLContext::fromDER(const QByteArray &a)
{
    _props          = CRLContextProps();
    ConvertResult r = item.fromDER(a, X509Item::TypeCRL);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

ConvertResult MyCRLContext::fromPEM(const QString &s)
{
    _props = CRLContextProps();
    ConvertResult r = item.fromPEM(s, X509Item::TypeCRL);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

bool MyCRLContext::fromX509(X509_CRL *x)
{
    if (!x || X509_CRL_up_ref(x) != 1)
        return false;
    item.reset();
    _props = CRLContextProps();
    item.crl = x;
    if (make_props())
        return true;
    item.reset();
    return false;
}

const CRLContextProps *MyCRLContext::props() const
{
    return &_props;
}

bool MyCRLContext::compare(const CRLContext *other) const
{
    const CRLContextProps *a = &_props;
    const CRLContextProps *b = other->props();

    if (a->issuer != b->issuer)
        return false;
    if (a->number != b->number)
        return false;
    if (a->thisUpdate != b->thisUpdate)
        return false;
    if (a->nextUpdate != b->nextUpdate)
        return false;
    if (a->revoked != b->revoked)
        return false;
    if (a->sig != b->sig)
        return false;
    if (a->sigalgo != b->sigalgo)
        return false;
    if (a->issuerId != b->issuerId)
        return false;

    return true;
}

bool MyCRLContext::make_props()
{
    bool valid = true;
    X509_CRL *x = item.crl;

    CRLContextProps p;

    CertificateInfo issuer;

    issuer = get_cert_name(X509_CRL_get_issuer(x));

    p.thisUpdate = ASN1_UTCTIME_QDateTime(X509_CRL_get0_lastUpdate(x));
    p.nextUpdate = ASN1_UTCTIME_QDateTime(X509_CRL_get0_nextUpdate(x));

    STACK_OF(X509_REVOKED) *revokeStack = X509_CRL_get_REVOKED(x);

    for (int i = 0; i < sk_X509_REVOKED_num(revokeStack); ++i) {
        X509_REVOKED         *rev    = sk_X509_REVOKED_value(revokeStack, i);
        const std::unique_ptr<BIGNUM, decltype(&BN_free)> serialBn(
            ASN1_INTEGER_to_BN(X509_REVOKED_get0_serialNumber(rev), nullptr), BN_free);
        if (!serialBn)
            return false;
        BigInteger serial = bn2bi(serialBn.get());
        QDateTime             time   = ASN1_UTCTIME_QDateTime(X509_REVOKED_get0_revocationDate(rev));
        QCA::CRLEntry::Reason reason = QCA::CRLEntry::Unspecified;
        int                   pos    = X509_REVOKED_get_ext_by_NID(rev, NID_crl_reason, -1);
        if (pos != -1) {
            const X509_EXTENSION *ex = X509_REVOKED_get_ext(rev, pos);
            if (ex) {
                ASN1_ENUMERATED *result = (ASN1_ENUMERATED *)our_X509V3_EXT_d2i(ex);
                if (!result) {
                    qWarning("qca-ossl: invalid encoded CRL reason");
                    return false;
                }
                switch (ASN1_ENUMERATED_get(result)) {
                case CRL_REASON_UNSPECIFIED:
                    reason = QCA::CRLEntry::Unspecified;
                    break;
                case CRL_REASON_KEY_COMPROMISE:
                    reason = QCA::CRLEntry::KeyCompromise;
                    break;
                case CRL_REASON_CA_COMPROMISE:
                    reason = QCA::CRLEntry::CACompromise;
                    break;
                case CRL_REASON_AFFILIATION_CHANGED:
                    reason = QCA::CRLEntry::AffiliationChanged;
                    break;
                case CRL_REASON_SUPERSEDED:
                    reason = QCA::CRLEntry::Superseded;
                    break;
                case CRL_REASON_CESSATION_OF_OPERATION:
                    reason = QCA::CRLEntry::CessationOfOperation;
                    break;
                case CRL_REASON_CERTIFICATE_HOLD:
                    reason = QCA::CRLEntry::CertificateHold;
                    break;
                case CRL_REASON_REMOVE_FROM_CRL:
                    reason = QCA::CRLEntry::RemoveFromCRL;
                    break;
                case CRL_REASON_PRIVILEGE_WITHDRAWN:
                    reason = QCA::CRLEntry::PrivilegeWithdrawn;
                    break;
                case CRL_REASON_AA_COMPROMISE:
                    reason = QCA::CRLEntry::AACompromise;
                    break;
                default:
                    reason = QCA::CRLEntry::Unspecified;
                    break;
                }
                ASN1_ENUMERATED_free(result);
            }
        }
        CRLEntry thisEntry(serial, time, reason);
        p.revoked.append(thisEntry);
    }

    const ASN1_BIT_STRING *signature    = nullptr;
    const X509_ALGOR      *signatureAlg = nullptr;

    X509_CRL_get0_signature(x, &signature, &signatureAlg);
    p.sig     = qca_ASN1_STRING_toByteArray(signature);
    p.sigalgo = signatureAlgorithmFromX509Alg(signatureAlg);

    int pos = X509_CRL_get_ext_by_NID(x, NID_authority_key_identifier, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_CRL_get_ext(x, pos);
        if (ex)
            p.issuerId += get_cert_issuer_key_id(ex, valid);
    }

    p.number = -1;
    pos      = X509_CRL_get_ext_by_NID(x, NID_crl_number, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509_CRL_get_ext(x, pos);
        if (ex) {
            ASN1_INTEGER *result = (ASN1_INTEGER *)our_X509V3_EXT_d2i(ex);
            if (!result) {
                qWarning("qca-ossl: invalid encoded CRL number");
                return false;
            }
            p.number             = ASN1_INTEGER_get(result);
            ASN1_INTEGER_free(result);
        }
    }

    // FIXME: super hack
    CertificateOptions opts;
    opts.setInfo(issuer);
    p.issuer = opts.infoOrdered();

    if (!valid) {
        qWarning("qca-ossl: invalid encoded certificate, CSR or CRL extension");
        return false;
    }
    _props = p;
    return true;
}

//----------------------------------------------------------------------------
// MyCAContext
//----------------------------------------------------------------------------
MyCAContext::MyCAContext(Provider *p)
    : CAContext(p)
{
    privateKey = nullptr;
}

MyCAContext::MyCAContext(const MyCAContext &from)
    : CAContext(from)
    , caCert(from.caCert)
{
    privateKey = from.privateKey ? static_cast<MyPKeyContext *>(from.privateKey->clone()) : nullptr;
}

MyCAContext::~MyCAContext()
{
    delete privateKey;
}

CertContext *MyCAContext::certificate() const
{
    if (!caCert.cert || !privateKey)
        return nullptr;
    auto cert = std::make_unique<MyCertContext>(provider());
    if (!cert->fromX509(caCert.cert))
        return nullptr;
    return cert.release();
}

CertContext *MyCAContext::createCertificate(const PKeyContext &pub, const CertificateOptions &opts) const
{
    // TODO: implement
    Q_UNUSED(pub)
    Q_UNUSED(opts)
    return nullptr;
}

CRLContext *MyCAContext::createCRL(const QDateTime &nextUpdate) const
{
    // TODO: implement
    Q_UNUSED(nextUpdate)
    return nullptr;
}

void MyCAContext::setup(const CertContext &cert, const PKeyContext &priv)
{
    caCert.reset();
    delete privateKey;
    privateKey = nullptr;

    const auto *nativeCert = dynamic_cast<const MyCertContext *>(&cert);
    const auto *nativeKey  = dynamic_cast<const MyPKeyContext *>(&priv);
    if (!nativeCert || !nativeCert->item.cert || !nativeKey || !nativeKey->key() || !nativeKey->get_pkey()
        || X509_check_private_key(nativeCert->item.cert, nativeKey->get_pkey()) != 1) {
        qWarning("qca-ossl: CA setup requires a matching native certificate and private key");
        return;
    }

    privateKey = static_cast<MyPKeyContext *>(nativeKey->clone());
    if (privateKey && privateKey->get_pkey())
        caCert = nativeCert->item;
}

CertContext *MyCAContext::signRequest(const CSRContext &req, const QDateTime &notValidAfter) const
{
    return issue(req, notValidAfter, nullptr);
}

CertContext *MyCAContext::signRequestWithOtherNames(const CSRContext                  &req,
                                                    const QDateTime                   &end,
                                                    const QList<CertificateOtherName> &approved) const
{
    return issue(req, end, &approved);
}

CertContext *MyCAContext::issue(const CSRContext                  &req,
                                const QDateTime                   &notValidAfter,
                                const QList<CertificateOtherName> *approved) const
{
    const auto *nativeRequest = dynamic_cast<const MyCSRContext *>(&req);
    if (!nativeRequest || !nativeRequest->item.req || !req.props())
        return nullptr;
    const CertContextProps &props = *req.props();
    if (!privateKey || !privateKey->key() || !caCert.cert)
        return nullptr;
    if (privateKey->key()->type() != PKey::RSA && privateKey->key()->type() != PKey::DSA)
        return nullptr;

    X509_REQ *request = nativeRequest->item.req;
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> subjectKey(X509_REQ_get_pubkey(request), EVP_PKEY_free);
    if (!subjectKey)
        return nullptr;
    if (X509_REQ_verify(request, subjectKey.get()) != 1) {
        qWarning("qca-ossl: cannot sign a certificate request with an invalid signature");
        return nullptr;
    }

    // A PKCS#10 request has no certificate serial number. Generate a
    // positive, nonzero, at most 20-octet serial using the issuing backend.
    unsigned char serial[20];
    if (RAND_bytes(serial, sizeof(serial)) != 1) {
        qWarning("qca-ossl: cannot generate a certificate serial number");
        return nullptr;
    }
    serial[0] = (serial[0] & 0x7f) | 0x40;
    const std::unique_ptr<BIGNUM, decltype(&BN_free)> bn(BN_bin2bn(serial, sizeof(serial), nullptr), BN_free);
    const std::unique_ptr<X509, decltype(&X509_free)> x(X509_new(), X509_free);
    const auto now = QDateTime::currentDateTimeUtc();
    if (!x || !bn || !notValidAfter.isValid() || notValidAfter <= now ||
        X509_set_version(x.get(), 2) != 1 ||
        !BN_to_ASN1_INTEGER(bn.get(), X509_get_serialNumber(x.get())) ||
        !ASN1_TIME_set(X509_getm_notBefore(x.get()), now.toSecsSinceEpoch()) ||
        !ASN1_TIME_set(X509_getm_notAfter(x.get()), notValidAfter.toSecsSinceEpoch()) ||
        X509_set_pubkey(x.get(), subjectKey.get()) != 1 ||
        X509_set_subject_name(x.get(), X509_REQ_get_subject_name(request)) != 1 ||
        X509_set_issuer_name(x.get(), X509_get_subject_name(caCert.cert)) != 1) {
        qWarning("qca-ossl: cannot initialize the issued certificate");
        return nullptr;
    }

    CertificateOptions subjectOpts;
    subjectOpts.setInfoOrdered(props.subject);
    // Preserve the legacy issuance policy. Never grant a newly recognized
    // mailbox or an opaque request just because the parser can expose it.
    auto info = subjectOpts.info();
    info.remove(SmtpUTF8Mailbox);
    if (approved) {
        info.remove(XMPP);
        info.remove(SRVName);
    }
    if (!addCertificateExtensions(x.get(),
                                  info,
                                  props.constraints,
                                  props.policies,
                                  props.isCA,
                                  props.pathLimit,
                                  approved ? *approved : QList<CertificateOtherName>())) {
        qWarning("qca-ossl: cannot initialize issued certificate extensions");
        return nullptr;
    }
    if (X509_sign(x.get(), privateKey->get_pkey(), EVP_sha256()) <= 0) {
        qWarning("qca-ossl: cannot sign the issued certificate");
        return nullptr;
    }
    auto cert = std::make_unique<MyCertContext>(provider());
    if (!cert->fromX509(x.get()))
        return nullptr;
    return cert.release();
}

CRLContext *
MyCAContext::updateCRL(const CRLContext &crl, const QList<CRLEntry> &entries, const QDateTime &nextUpdate) const
{
    // TODO: implement
    Q_UNUSED(crl)
    Q_UNUSED(entries)
    Q_UNUSED(nextUpdate)
    return nullptr;
}

Provider::Context *MyCAContext::clone() const
{
    return new MyCAContext(*this);
}

//----------------------------------------------------------------------------
// MyCSRContext
//----------------------------------------------------------------------------
MyCSRContext::MyCSRContext(Provider *p)
    : CSRContext(p)
{
}

MyCSRContext::MyCSRContext(const MyCSRContext &from)
    : CSRContext(from)
    , item(from.item)
    , _props(from._props)
{
}

Provider::Context *MyCSRContext::clone() const
{
    return new MyCSRContext(*this);
}

QByteArray MyCSRContext::toDER() const
{
    return item.toDER();
}

QString MyCSRContext::toPEM() const
{
    return item.toPEM();
}

ConvertResult MyCSRContext::fromDER(const QByteArray &a)
{
    _props          = CertContextProps();
    ConvertResult r = item.fromDER(a, X509Item::TypeReq);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

ConvertResult MyCSRContext::fromPEM(const QString &s)
{
    _props          = CertContextProps();
    ConvertResult r = item.fromPEM(s, X509Item::TypeReq);
    if (r == ConvertGood && !make_props()) {
        item.reset();
        return ErrorDecode;
    }
    return r;
}

bool MyCSRContext::canUseFormat(CertificateRequestFormat f) const
{
    if (f == PKCS10)
        return true;
    return false;
}

bool MyCSRContext::createRequest(const CertificateOptions &opts, const PKeyContext &priv)
{
    _props = CertContextProps();
    item.reset();

    const auto *native = dynamic_cast<const MyPKeyContext *>(&priv);
    if (!native || !native->key() || !native->get_pkey())
        return false;
    if (priv.key()->type() != PKey::RSA && priv.key()->type() != PKey::DSA)
        return false;

    std::unique_ptr<X509_REQ, decltype(&X509_REQ_free)> x(X509_REQ_new(), X509_REQ_free);
    const std::unique_ptr<X509_NAME, decltype(&X509_NAME_free)> name(new_cert_name(opts.info()), X509_NAME_free);
    const auto freeExtensions = [](STACK_OF(X509_EXTENSION) *exts) {
        sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);
    };
    const std::unique_ptr<STACK_OF(X509_EXTENSION), decltype(freeExtensions)> exts(sk_X509_EXTENSION_new_null(),
                                                                                  freeExtensions);
    const QByteArray challenge = opts.challenge().toUtf8();
    EVP_PKEY *pk = native->get_pkey();
    // Explicitly initialize the required PKCS#10 version.
    if (!x || !name || !exts || X509_REQ_set_version(x.get(), 0L) != 1 || X509_REQ_set_pubkey(x.get(), pk) != 1 ||
        X509_REQ_set_subject_name(x.get(), name.get()) != 1 ||
        (!challenge.isEmpty() &&
         X509_REQ_add1_attr_by_NID(x.get(),
                                   NID_pkcs9_challengePassword,
                                   MBSTRING_UTF8,
                                   reinterpret_cast<const unsigned char *>(challenge.constData()),
                                   challenge.size()) != 1) ||
        !addCertificateExtensions(opts.info(),
                                  opts.constraints(),
                                  opts.policies(),
                                  opts.isCA(),
                                  opts.pathLimit(),
                                  opts.otherNames(),
                                  [&](auto &ex) {
                                      if (!sk_X509_EXTENSION_push(exts.get(), ex.get()))
                                          return false;
                                      ex.release();
                                      return true;
                                  }) ||
        X509_REQ_add_extensions(x.get(), exts.get()) != 1 || X509_REQ_sign(x.get(), pk, EVP_sha256()) <= 0) {
        qWarning("qca-ossl: cannot create certificate request");
        return false;
    }
    item.req = x.release();
    if (make_props())
        return true;
    item.reset();
    return false;
}

const CertContextProps *MyCSRContext::props() const
{
    return &_props;
}

bool MyCSRContext::compare(const CSRContext *other) const
{
    const CertContextProps *a = &_props;
    const CertContextProps *b = other->props();

    PublicKey    akey, bkey;
    PKeyContext *ac = subjectPublicKey();
    akey.change(ac);
    PKeyContext *bc = other->subjectPublicKey();
    bkey.change(bc);

    if (a->sig != b->sig || a->sigalgo != b->sigalgo || akey != bkey)
        return false;

    // TODO: Anything else we should compare?

    return true;
}

PKeyContext *MyCSRContext::subjectPublicKey() const // does a new
{
    MyPKeyContext *kc   = new MyPKeyContext(provider());
    EVP_PKEY      *pkey = X509_REQ_get_pubkey(item.req);
    PKeyBase      *kb   = kc->pkeyToBase(pkey, false);
    kc->setKey(kb);
    return kc;
}

QString MyCSRContext::toSPKAC() const
{
    return QString();
}

ConvertResult MyCSRContext::fromSPKAC(const QString &s)
{
    Q_UNUSED(s);
    return ErrorDecode;
}

bool MyCSRContext::make_props()
{
    bool valid = true;
    X509_REQ        *x = item.req;
    CertContextProps p;

    // TODO: QString challenge;

    p.format = PKCS10;

    CertificateInfo subject;

    subject = get_cert_name(X509_REQ_get_subject_name(x));

    STACK_OF(X509_EXTENSION) *exts = X509_REQ_get_extensions(x);
    if (!exts && (X509_REQ_get_attr_by_NID(x, NID_ext_req, -1) >= 0
#ifdef NID_ms_ext_req
                  || X509_REQ_get_attr_by_NID(x, NID_ms_ext_req, -1) >= 0
#endif
                  )) {
        qWarning("qca-ossl: invalid encoded CSR extension request");
        return false;
    }

    p.isCA      = false;
    p.pathLimit = 0;
    int pos     = X509v3_get_ext_by_NID(exts, NID_basic_constraints, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509v3_get_ext(exts, pos);
        if (ex)
            get_basic_constraints(ex, &p.isCA, &p.pathLimit, valid);
    }

    pos = X509v3_get_ext_by_NID(exts, NID_subject_alt_name, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509v3_get_ext(exts, pos);
        if (ex)
            subject.unite(get_cert_alt_name(ex, valid, &p));
    }

    pos = X509v3_get_ext_by_NID(exts, NID_key_usage, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509v3_get_ext(exts, pos);
        if (ex)
            p.constraints = get_cert_key_usage(ex, valid);
    }

    pos = X509v3_get_ext_by_NID(exts, NID_ext_key_usage, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509v3_get_ext(exts, pos);
        if (ex)
            p.constraints += get_cert_ext_key_usage(ex, valid);
    }

    pos = X509v3_get_ext_by_NID(exts, NID_certificate_policies, -1);
    if (pos != -1) {
        const X509_EXTENSION *ex = X509v3_get_ext(exts, pos);
        if (ex)
            p.policies = get_cert_policies(ex, valid);
    }

    sk_X509_EXTENSION_pop_free(exts, X509_EXTENSION_free);

    const ASN1_BIT_STRING *signature    = nullptr;
    const X509_ALGOR      *signatureAlg = nullptr;

    X509_REQ_get0_signature(x, &signature, &signatureAlg);
    p.sig     = qca_ASN1_STRING_toByteArray(signature);
    p.sigalgo = signatureAlgorithmFromX509Alg(signatureAlg);

    // FIXME: super hack
    CertificateOptions opts;
    opts.setInfo(subject);
    p.subject = opts.infoOrdered();

    if (!valid) {
        qWarning("qca-ossl: invalid encoded certificate, CSR or CRL extension");
        return false;
    }
    _props = p;
    return true;
}

}
