/*
 * Copyright (C) 2004  Justin Karneges <justin@affinix.com>
 * Copyright (C) 2004-2006  Brad Hards <bradh@frogmouth.net>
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
#include <QDebug>
#include <QElapsedTimer>
#include <QtCrypto>
#include <QtPlugin>

#include <qstringlist.h>

#include <botan/auto_rng.h>
#include <botan/block_cipher.h>
#include <botan/exceptn.h>
#include <botan/filters.h>
#include <botan/hash.h>
#include <botan/kdf.h>
#include <botan/pbkdf.h>
#include <botan/stream_cipher.h>
#include <botan/version.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <utility>

//-----------------------------------------------------------
class botanRandomContext : public QCA::RandomContext
{
    Q_OBJECT
public:
    botanRandomContext(QCA::Provider *p)
        : RandomContext(p)
    {
    }

    Context *clone() const override
    {
        // A detached context must acquire its own independently seeded RNG.
        return new botanRandomContext(provider());
    }

    QCA::SecureArray nextBytes(int size) override
    {
        if (size <= 0)
            return {};
        QCA::SecureArray buf(size);
        try {
            // Retain Botan's seeded state and let it handle periodic
            // reseeding and fork detection. Never copy the RNG state.
            if (!m_rng)
                m_rng = std::make_unique<Botan::AutoSeeded_RNG>();
            m_rng->randomize(reinterpret_cast<Botan::byte *>(buf.data()), buf.size());
        } catch (const Botan::Exception &) {
            m_rng.reset();
            qWarning("qca-botan: native random generation failed");
            return {};
        }
        return buf;
    }

private:
    std::unique_ptr<Botan::AutoSeeded_RNG> m_rng;
};

// Algorithm names are ASCII literals. Match the complete QCA name without
// allocating substrings or converting a QString back to a narrow string.
static const char *qcaHashToBotanHash(const QString &type)
{
    if (type == QLatin1String("md2"))
        return "MD2";
    if (type == QLatin1String("md4"))
        return "MD4";
    if (type == QLatin1String("md5") || type == QLatin1String("hmac(md5)"))
        return "MD5";
    if (type == QLatin1String("sha1") || type == QLatin1String("hmac(sha1)"))
        return "SHA-1";
    if (type == QLatin1String("hmac(sha224)"))
        return "SHA-224";
    if (type == QLatin1String("sha256") || type == QLatin1String("hmac(sha256)"))
        return "SHA-256";
    if (type == QLatin1String("sha384") || type == QLatin1String("hmac(sha384)"))
        return "SHA-384";
    if (type == QLatin1String("sha512") || type == QLatin1String("hmac(sha512)"))
        return "SHA-512";
    if (type == QLatin1String("ripemd160") || type == QLatin1String("hmac(ripemd160)"))
        return "RIPEMD-160";
    return "";
}

//-----------------------------------------------------------
class BotanHashContext : public QCA::HashContext
{
    Q_OBJECT
public:
    BotanHashContext(QCA::Provider *p, const QString &type, bool initialize = true)
        : QCA::HashContext(p, type)
    {
        if (initialize)
            clear();
    }

    bool isOk() const
    {
        return bool(m_hashObj);
    }

    Context *clone() const override
    {
        // copy_state() constructs the native hash; do not create one first.
        auto copy = std::make_unique<BotanHashContext>(provider(), type(), false);
        try {
            copy->m_hashObj = m_hashObj ? m_hashObj->copy_state() : nullptr;
        } catch (const Botan::Exception &) {
            copy->m_hashObj.reset();
        }
        return copy.release();
    }

    void clear() override
    {
        try {
            if (m_hashObj)
                m_hashObj->clear();
            else
                m_hashObj = Botan::HashFunction::create(qcaHashToBotanHash(type()));
        } catch (const Botan::Exception &) {
            m_hashObj.reset();
        }
    }

    void update(const QCA::MemoryRegion &a) override
    {
        if (!m_hashObj || a.isEmpty())
            return;
        try {
            m_hashObj->update(reinterpret_cast<const Botan::byte *>(a.constData()), a.size());
        } catch (const Botan::Exception &) {
            m_hashObj.reset();
        }
    }

    QCA::MemoryRegion final() override
    {
        if (!m_hashObj)
            return {};
        try {
            QCA::SecureArray a(m_hashObj->output_length());
            m_hashObj->final(reinterpret_cast<Botan::byte *>(a.data()));
            return a;
        } catch (const Botan::Exception &) {
            m_hashObj.reset();
            return {};
        }
    }

private:
    std::unique_ptr<Botan::HashFunction> m_hashObj;
};

// Botan's MAC interface creates an unkeyed object when cloned and does not
// expose a state-copy operation. Compose RFC 2104 HMAC using native hash
// states, which Botan can copy, rather than retaining the input message.
class BotanHMACContext : public QCA::MACContext
{
    Q_OBJECT
public:
    BotanHMACContext(QCA::Provider *p, const QString &type)
        : QCA::MACContext(p, type)
    {
    }

    void setup(const QCA::SymmetricKey &key) override
    {
        m_ready = false;
        try {
            // Native hash objects can be reused after
            // clearing. Do not recreate them for every MAC::clear().
            if (!m_inner || !m_outer) {
                m_inner = Botan::HashFunction::create(qcaHashToBotanHash(type()));
                if (!m_inner)
                    return;
                m_outer = m_inner->copy_state();
                if (!m_outer) {
                    reset();
                    return;
                }
            } else {
                m_inner->clear();
                m_outer->clear();
            }
            const auto blockSize = m_inner->hash_block_size();
            const auto digestSize = m_inner->output_length();
            if (!blockSize || !digestSize || digestSize > blockSize) {
                reset();
                return;
            }

            QCA::SecureArray normalized;
            const QCA::SecureArray *effectiveKey = &key;
            if (size_t(key.size()) > blockSize) {
                m_inner->update(reinterpret_cast<const Botan::byte *>(key.constData()), key.size());
                normalized.resize(int(digestSize));
                m_inner->final(reinterpret_cast<Botan::byte *>(normalized.data()));
                effectiveKey = &normalized;
            }
            QCA::SecureArray pad(int(blockSize), char(0x36));
            auto *padData = reinterpret_cast<Botan::byte *>(pad.data());
            const auto *keyData = reinterpret_cast<const Botan::byte *>(effectiveKey->constData());
            for (int i = 0; i < effectiveKey->size(); ++i)
                padData[i] ^= keyData[i];
            m_inner->update(padData, blockSize);
            for (size_t i = 0; i < blockSize; ++i)
                padData[i] ^= 0x36 ^ 0x5c;
            m_outer->update(padData, blockSize);
            m_ready = true;
        } catch (const Botan::Exception &) {
            reset();
        }
    }

    Context *clone() const override
    {
        auto copy = std::make_unique<BotanHMACContext>(provider(), type());
        if (m_ready) {
            try {
                copy->m_inner = m_inner->copy_state();
                copy->m_outer = m_outer->copy_state();
                copy->m_ready = copy->m_inner && copy->m_outer;
                if (!copy->m_ready)
                    copy->reset();
            } catch (const Botan::Exception &) {
                copy->reset();
            }
        }
        return copy.release();
    }

    QCA::KeyLength keyLength() const override
    {
        return anyKeyLength();
    }

    void update(const QCA::MemoryRegion &a) override
    {
        if (!m_ready || a.isEmpty())
            return;
        try {
            m_inner->update(reinterpret_cast<const Botan::byte *>(a.constData()), a.size());
        } catch (const Botan::Exception &) {
            reset();
        }
    }

    void final(QCA::MemoryRegion *out) override
    {
        *out = QCA::SecureArray();
        if (!m_ready)
            return;
        m_ready = false;
        try {
            // The inner and outer digest sizes are identical. The outer
            // hash consumes the inner digest before overwriting its buffer.
            QCA::SecureArray result(m_inner->output_length());
            auto *data = reinterpret_cast<Botan::byte *>(result.data());
            m_inner->final(data);
            m_outer->update(data, result.size());
            m_outer->final(data);
            *out = result;
        } catch (const Botan::Exception &) {
            reset();
        }
    }

private:
    void reset()
    {
        m_ready = false;
        m_inner.reset();
        m_outer.reset();
    }

    std::unique_ptr<Botan::HashFunction> m_inner, m_outer;
    bool m_ready = false;
};

static const char * qcaPbkdfToBotanPbkdf(const QString &pbkdf)
{
    if (pbkdf == QLatin1String("pbkdf1(sha1)"))
        return "PBKDF1(SHA-1)";
    else if (pbkdf == QLatin1String("pbkdf1(md2)"))
        return "PBKDF1(MD2)";
    else if (pbkdf == QLatin1String("pbkdf2(sha1)"))
        return "PBKDF2(SHA-1)";

    return "";
}

//-----------------------------------------------------------
class BotanPBKDFContext : public QCA::KDFContext
{
    Q_OBJECT
public:
    BotanPBKDFContext(QCA::Provider *p, const QString &type)
        : QCA::KDFContext(p, type)
    {
        try {
            m_s2k = Botan::get_s2k(qcaPbkdfToBotanPbkdf(type));
        } catch (Botan::Exception &e) {
            m_s2k = nullptr;
        }
    }

    ~BotanPBKDFContext() override
    {
        delete m_s2k;
    }

    bool isOk() const
    {
        return m_s2k;
    }

    Context *clone() const override
    {
        return new BotanPBKDFContext(provider(), type());
    }

    QCA::SymmetricKey makeKey(const QCA::SecureArray          &secret,
                              const QCA::InitializationVector &salt,
                              unsigned int                     keyLength,
                              unsigned int                     iterationCount) override
    {
        if (!m_s2k)
            return {};

        const std::string        secretString(secret.data(), secret.size());
        const Botan::OctetString key =
            m_s2k->derive_key(keyLength, secretString, (const Botan::byte *)salt.data(), salt.size(), iterationCount);
        const QCA::SecureArray retval(QByteArray((const char *)key.begin(), key.length()));
        return QCA::SymmetricKey(retval);
    }

    QCA::SymmetricKey makeKey(const QCA::SecureArray          &secret,
                              const QCA::InitializationVector &salt,
                              unsigned int                     keyLength,
                              int                              msecInterval,
                              unsigned int                    *iterationCount) override
    {
        Q_ASSERT(iterationCount != nullptr);
        Botan::OctetString key;
        QElapsedTimer      timer;
        const std::string  secretString(secret.data(), secret.size());

        *iterationCount = 0;
        timer.start();
        while (timer.elapsed() < msecInterval) {
            key = m_s2k->derive_key(keyLength, secretString, (const Botan::byte *)salt.data(), salt.size(), 1);
            ++(*iterationCount);
        }
        return makeKey(secret, salt, keyLength, *iterationCount);
    }

protected:
    Botan::S2K *m_s2k;
};

static const char * qcaHkdfToBotanHkdf(const QString &type)
{
    if (type == QLatin1String("hkdf(sha256)"))
        return "HKDF(SHA-256)";

    return "";
}

//-----------------------------------------------------------
class BotanHKDFContext : public QCA::HKDFContext
{
    Q_OBJECT
public:
    BotanHKDFContext(QCA::Provider *p, const QString &type)
        : QCA::HKDFContext(p, type)
        , m_hkdf(Botan::KDF::create(qcaHkdfToBotanHkdf(type)))
    {
    }

    ~BotanHKDFContext() override
    {
    }

    Context *clone() const override
    {
        return new BotanHKDFContext(provider(), type());
    }

    QCA::SymmetricKey makeKey(const QCA::SecureArray          &secret,
                              const QCA::InitializationVector &salt,
                              const QCA::InitializationVector &info,
                              unsigned int                     keyLength) override
    {
        Botan::secure_vector<uint8_t> key(keyLength);
        m_hkdf->kdf(key.data(),
                    keyLength,
                    reinterpret_cast<const Botan::byte *>(secret.data()),
                    secret.size(),
                    reinterpret_cast<const Botan::byte *>(salt.data()),
                    salt.size(),
                    reinterpret_cast<const Botan::byte *>(info.data()),
                    info.size());
        QCA::SecureArray retval(QByteArray::fromRawData(reinterpret_cast<const char *>(key.data()), key.size()));
        return QCA::SymmetricKey(retval);
    }

protected:
    std::unique_ptr<Botan::KDF> m_hkdf;
};

struct BotanCipherName
{
    const char *name;
    const char *spec;
};

static BotanCipherName qcaCipherToBotanCipher(const QString &type)
{
    if (type == QLatin1String("aes128-ecb"))
        return {"AES-128", "AES-128/ECB/NoPadding"};
    if (type == QLatin1String("aes128-cbc"))
        return {"AES-128", "AES-128/CBC/NoPadding"};
    if (type == QLatin1String("aes128-cfb"))
        return {"AES-128", "AES-128/CFB/NoPadding"};
    if (type == QLatin1String("aes128-ofb"))
        return {"AES-128", "AES-128/OFB/NoPadding"};
    if (type == QLatin1String("aes192-ecb"))
        return {"AES-192", "AES-192/ECB/NoPadding"};
    if (type == QLatin1String("aes192-cbc"))
        return {"AES-192", "AES-192/CBC/NoPadding"};
    if (type == QLatin1String("aes192-cfb"))
        return {"AES-192", "AES-192/CFB/NoPadding"};
    if (type == QLatin1String("aes192-ofb"))
        return {"AES-192", "AES-192/OFB/NoPadding"};
    if (type == QLatin1String("aes256-ecb"))
        return {"AES-256", "AES-256/ECB/NoPadding"};
    if (type == QLatin1String("aes256-cbc"))
        return {"AES-256", "AES-256/CBC/NoPadding"};
    if (type == QLatin1String("aes256-cfb"))
        return {"AES-256", "AES-256/CFB/NoPadding"};
    if (type == QLatin1String("aes256-ofb"))
        return {"AES-256", "AES-256/OFB/NoPadding"};
    if (type == QLatin1String("blowfish-ecb"))
        return {"Blowfish", "Blowfish/ECB/NoPadding"};
    if (type == QLatin1String("blowfish-cbc"))
        return {"Blowfish", "Blowfish/CBC/NoPadding"};
    if (type == QLatin1String("blowfish-cbc-pkcs7"))
        return {"Blowfish", "Blowfish/CBC/PKCS7"};
    if (type == QLatin1String("blowfish-cfb"))
        return {"Blowfish", "Blowfish/CFB/NoPadding"};
    if (type == QLatin1String("blowfish-ofb"))
        return {"Blowfish", "Blowfish/OFB/NoPadding"};
    if (type == QLatin1String("des-ecb"))
        return {"DES", "DES/ECB/NoPadding"};
    if (type == QLatin1String("des-ecb-pkcs7"))
        return {"DES", "DES/ECB/PKCS7"};
    if (type == QLatin1String("des-cbc"))
        return {"DES", "DES/CBC/NoPadding"};
    if (type == QLatin1String("des-cbc-pkcs7"))
        return {"DES", "DES/CBC/PKCS7"};
    if (type == QLatin1String("des-cfb"))
        return {"DES", "DES/CFB/NoPadding"};
    if (type == QLatin1String("des-ofb"))
        return {"DES", "DES/OFB/NoPadding"};
    if (type == QLatin1String("tripledes-ecb"))
        return {"TripleDES", "TripleDES/ECB/NoPadding"};
    return {"", ""};
}

#if BOTAN_VERSION_MAJOR == 2
#define BOTAN_CIPHER_DIR_ENCRYPTION Botan::ENCRYPTION
#define BOTAN_CIPHER_DIR_DECRYPTION Botan::DECRYPTION
#elif BOTAN_VERSION_MAJOR == 3
#define BOTAN_CIPHER_DIR_ENCRYPTION Botan::Cipher_Dir::Encryption
#define BOTAN_CIPHER_DIR_DECRYPTION Botan::Cipher_Dir::Decryption
#endif

//-----------------------------------------------------------
class BotanCipherContext : public QCA::CipherContext
{
    Q_OBJECT
public:
    BotanCipherContext(QCA::Provider *p, const QString &type)
        : QCA::CipherContext(p, type)
        , m_algorithm(qcaCipherToBotanCipher(type))
    {
    }

    void setup(QCA::Direction                   dir,
               const QCA::SymmetricKey         &key,
               const QCA::InitializationVector &iv,
               const QCA::AuthTag              &tag) override
    {
        Q_UNUSED(tag);
        try {
            m_dir = dir;
            const Botan::SymmetricKey keyCopy((Botan::byte *)key.data(), key.size());

            if (iv.size() == 0) {
                if (QCA::Encode == dir) {
                    m_crypter = new Botan::Pipe(Botan::get_cipher(
                        m_algorithm.spec, keyCopy, BOTAN_CIPHER_DIR_ENCRYPTION));
                } else {
                    m_crypter = new Botan::Pipe(Botan::get_cipher(
                        m_algorithm.spec, keyCopy, BOTAN_CIPHER_DIR_DECRYPTION));
                }
            } else {
                const Botan::InitializationVector ivCopy((Botan::byte *)iv.data(), iv.size());
                if (QCA::Encode == dir) {
                    m_crypter = new Botan::Pipe(Botan::get_cipher(m_algorithm.spec,
                                                                  keyCopy,
                                                                  ivCopy,
                                                                  BOTAN_CIPHER_DIR_ENCRYPTION));
                } else {
                    m_crypter = new Botan::Pipe(Botan::get_cipher(m_algorithm.spec,
                                                                  keyCopy,
                                                                  ivCopy,
                                                                  BOTAN_CIPHER_DIR_DECRYPTION));
                }
            }
            m_crypter->start_msg();
        } catch (Botan::Exception &e) {
            m_crypter = nullptr;
            std::cout << "caught: " << e.what() << std::endl;
        }
    }

    Context *clone() const override
    {
        return new BotanCipherContext(*this);
    }

    int blockSize() const override
    {
        if (const std::unique_ptr<Botan::BlockCipher> bc = Botan::BlockCipher::create(m_algorithm.name))
            return bc->block_size();

        throw Botan::Algorithm_Not_Found(m_algorithm.name);
    }

    QCA::AuthTag tag() const override
    {
        // For future implementation
        return QCA::AuthTag();
    }

    bool update(const QCA::SecureArray &in, QCA::SecureArray *out) override
    {
        if (!m_crypter)
            return false;
        m_crypter->write((Botan::byte *)in.data(), in.size());
        QCA::SecureArray result(m_crypter->remaining());
        // Perhaps bytes_read is redundant and can be dropped
        const size_t bytes_read = m_crypter->read((Botan::byte *)result.data(), result.size());
        result.resize(bytes_read);
        *out = result;
        return true;
    }

    bool final(QCA::SecureArray *out) override
    {
        m_crypter->end_msg();
        QCA::SecureArray result(m_crypter->remaining());
        // Perhaps bytes_read is redundant and can be dropped
        const size_t bytes_read = m_crypter->read((Botan::byte *)result.data(), result.size());
        result.resize(bytes_read);
        *out = result;
        return true;
    }

    QCA::KeyLength keyLength() const override
    {
        Botan::Key_Length_Specification kls(0);
        if (const std::unique_ptr<Botan::BlockCipher> bc = Botan::BlockCipher::create(m_algorithm.name))
            kls = bc->key_spec();
        else if (const std::unique_ptr<Botan::StreamCipher> sc = Botan::StreamCipher::create(m_algorithm.name))
            kls = sc->key_spec();
        else if (const std::unique_ptr<Botan::MessageAuthenticationCode> mac =
                     Botan::MessageAuthenticationCode::create(m_algorithm.name))
            kls = mac->key_spec();
        return QCA::KeyLength(kls.minimum_keylength(), kls.maximum_keylength(), kls.keylength_multiple());
    }

    ~BotanCipherContext() override
    {
        delete m_crypter;
    }

protected:
    QCA::Direction       m_dir;
    BotanCipherName      m_algorithm;
    Botan::Keyed_Filter *m_cipher;
    Botan::Pipe         *m_crypter;
};

//==========================================================
class botanProvider : public QCA::Provider
{
public:
    void init() override
    {
    }

    ~botanProvider() override
    {
        // We should be cleaning up there, but
        // this causes the unit tests to segfault
        // delete m_init;
    }

    int qcaVersion() const override
    {
        return QCA_VERSION;
    }

    QString name() const override
    {
        return QStringLiteral("qca-botan");
    }

    const QStringList &pbkdfTypes() const
    {
        static QStringList list;
        if (list.isEmpty()) {
            static const QStringList allTypes = {
                QStringLiteral("pbkdf1(sha1)"), QStringLiteral("pbkdf1(md2)"), QStringLiteral("pbkdf2(sha1)")};
            for (const QString &type : allTypes) {
                std::unique_ptr<BotanPBKDFContext> pbkdf(new BotanPBKDFContext(nullptr, type));
                if (pbkdf->isOk())
                    list += type;
            }
        }
        return list;
    }

    const QStringList &hashTypes() const
    {
        static QStringList supported;
        if (supported.isEmpty()) {
            QStringList list;
            list += QStringLiteral("md2");
            list += QStringLiteral("md4");
            list += QStringLiteral("md5");
            list += QStringLiteral("sha1");
            list += QStringLiteral("sha256");
            list += QStringLiteral("sha384");
            list += QStringLiteral("sha512");
            list += QStringLiteral("ripemd160");

            for (const QString &hash : std::as_const(list)) {
                std::unique_ptr<BotanHashContext> hashContext(new BotanHashContext(nullptr, hash));
                if (hashContext->isOk()) {
                    supported << hash;
                }
            }
        }
        return supported;
    }

    const QStringList &cipherTypes() const
    {
        static QStringList supported;
        if (supported.isEmpty()) {
            QStringList list;
            list += QStringLiteral("aes128-ecb");
            list += QStringLiteral("aes128-cbc");
            list += QStringLiteral("aes128-cfb");
            list += QStringLiteral("aes128-ofb");
            list += QStringLiteral("aes192-ecb");
            list += QStringLiteral("aes192-cbc");
            list += QStringLiteral("aes192-cfb");
            list += QStringLiteral("aes192-ofb");
            list += QStringLiteral("aes256-ecb");
            list += QStringLiteral("aes256-cbc");
            list += QStringLiteral("aes256-cfb");
            list += QStringLiteral("aes256-ofb");
            list += QStringLiteral("des-ecb");
            list += QStringLiteral("des-ecb-pkcs7");
            list += QStringLiteral("des-cbc");
            list += QStringLiteral("des-cbc-pkcs7");
            list += QStringLiteral("des-cfb");
            list += QStringLiteral("des-ofb");
            list += QStringLiteral("tripledes-ecb");
            list += QStringLiteral("blowfish-ecb");
            list += QStringLiteral("blowfish-cbc");
            list += QStringLiteral("blowfish-cbc-pkcs7");
            list += QStringLiteral("blowfish-cfb");
            list += QStringLiteral("blowfish-ofb");

            for (const QString &cipher : std::as_const(list)) {
                const char *botanCipher = qcaCipherToBotanCipher(cipher).spec;
                try {
                    std::unique_ptr<Botan::Keyed_Filter> enc(
                        Botan::get_cipher(botanCipher, BOTAN_CIPHER_DIR_ENCRYPTION));
                    std::unique_ptr<Botan::Keyed_Filter> dec(
                        Botan::get_cipher(botanCipher, BOTAN_CIPHER_DIR_DECRYPTION));
                    supported += cipher;
                } catch (Botan::Exception &e) {
                }
            }
        }
        return supported;
    }

    const QStringList &hmacTypes() const
    {
        static QStringList list;
        if (list.isEmpty()) {
            list += QStringLiteral("hmac(md5)");
            list += QStringLiteral("hmac(sha1)");
            // HMAC with SHA2 doesn't appear to work correctly in Botan.
            list += QStringLiteral("hmac(sha224)");
            list += QStringLiteral("hmac(sha256)");
            list += QStringLiteral("hmac(sha384)");
            list += QStringLiteral("hmac(sha512)");
            list += QStringLiteral("hmac(ripemd160)");
        }
        return list;
    }

    QStringList hkdfTypes() const
    {
        static QStringList list;
        if (list.isEmpty()) {
            list += QStringLiteral("hkdf(sha256)");
        }
        return list;
    }

    QStringList features() const override
    {
        static QStringList list;
        if (list.isEmpty()) {
            list += QStringLiteral("random");
            list += hmacTypes();
            list += pbkdfTypes();
            list += hkdfTypes();
            list += cipherTypes();
            list += hashTypes();
        }
        return list;
    }

    Context *createContext(const QString &type) override
    {
        if (type == QLatin1String("random"))
            return new botanRandomContext(this);
        else if (hashTypes().contains(type))
            return new BotanHashContext(this, type);
        else if (hmacTypes().contains(type))
            return new BotanHMACContext(this, type);
        else if (pbkdfTypes().contains(type))
            return new BotanPBKDFContext(this, type);
        else if (hkdfTypes().contains(type))
            return new BotanHKDFContext(this, type);
        else if (cipherTypes().contains(type))
            return new BotanCipherContext(this, type);
        else
            return nullptr;
    }

private:
};

class qca_botan : public QObject, public QCAPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QCA_PLUGIN_IID)
    Q_INTERFACES(QCAPlugin)
public:
    QCA::Provider *createProvider() override
    {
        return new botanProvider;
    }
};

#include "qca-botan.moc"
