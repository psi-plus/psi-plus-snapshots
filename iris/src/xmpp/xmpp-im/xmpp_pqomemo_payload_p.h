// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include <QByteArray>
#include <QtEndian>
#include <memory>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/params.h>

namespace XMPP::PqPayload {
inline QByteArray number(quint32 n)
{
    auto be = qToBigEndian(n);
    return QByteArray(reinterpret_cast<const char *>(&be), 4);
}
inline QByteArray binding(const QByteArray &from, const QByteArray &to, quint32 device)
{
    return QByteArray("OMEMO2\0", 7) + from + '\0' + to + '\0' + number(device);
}
inline unsigned char       *bytes(QByteArray &b) { return reinterpret_cast<unsigned char *>(b.data()); }
inline const unsigned char *bytes(const QByteArray &b)
{
    return reinterpret_cast<const unsigned char *>(b.constData());
}
inline QByteArray derive(const QByteArray &mk, const QByteArray &aad, QByteArray label, int length)
{
    size_t     size = length, written = 0;
    OSSL_PARAM params[] = { OSSL_PARAM_construct_octet_string(OSSL_MAC_PARAM_CUSTOM, label.data(), label.size()),
                            OSSL_PARAM_construct_size_t(OSSL_MAC_PARAM_SIZE, &size), OSSL_PARAM_construct_end() };
    QByteArray out(length, 0);
    if (mk.size() != 32
        || !EVP_Q_mac(nullptr, "KMAC-256", nullptr, nullptr, params, bytes(mk), mk.size(), bytes(aad), aad.size(),
                      bytes(out), size, &written)
        || written != size)
        return {};
    return out;
}
inline QByteArray commitment(const QByteArray &mk, const QByteArray &aad)
{
    return derive(mk, aad, "monocles:omemo2:key-commitment:v3", 64);
}
// Proto-XEP 0.0.16 sections 5.4 and 5.5. Verify the commitment before
// invoking AES-GCM. Never return unverified plaintext to the XML parser.
inline QByteArray crypt(bool encrypt, const QByteArray &mk, const QByteArray &aad, const QByteArray &input,
                        const QByteArray &commit)
{
    if (input.isEmpty() || input.size() > 16 * 1024 * 1024 || (!encrypt && input.size() <= 16))
        return {};
    if (!encrypt) {
        auto expected = commitment(mk, aad);
        if (expected.size() != 64 || commit.size() != 64
            || CRYPTO_memcmp(expected.constData(), commit.constData(), 64) != 0)
            return {};
    }
    auto key = derive(mk, aad, "monocles:omemo2:payload:v3", 44);
    std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    if (!ctx || key.size() != 44)
        return {};
    auto c  = ctx.get();
    int  ok = EVP_CipherInit_ex(c, EVP_aes_256_gcm(), nullptr, bytes(key), bytes(key) + 32, encrypt);
    OPENSSL_cleanse(key.data(), key.size());
    int        len = 0, last = 0, size = int(input.size()) - (encrypt ? 0 : 16);
    QByteArray out(size + 16, 0);
    auto       tag = input.right(16);
    if (ok != 1 || EVP_CipherUpdate(c, nullptr, &len, bytes(aad), aad.size()) != 1
        || (!encrypt && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag.data()) != 1)
        || EVP_CipherUpdate(c, bytes(out), &len, bytes(input), size) != 1
        || EVP_CipherFinal_ex(c, bytes(out) + len, &last) != 1 || len + last != size
        || (encrypt && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, out.data() + size) != 1)) {
        OPENSSL_cleanse(out.data(), out.size());
        return {};
    }
    out.resize(size + (encrypt ? 16 : 0));
    return out;
}
}
