/*
 * xmpp_omemo.cpp - XEP-0384 OMEMO encryption method
 * Copyright (C) 2018-2024 Vyacheslav Karpukhin, Psi IM team
 * Copyright (C) 2020 Boris Pek
 * Copyright (C) 2026 Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * as published by the Free Software Foundation; either version 2.1
 * of the License, or (at your option) any later version.
 */

#include "xmpp_omemo.h"

#include "xmpp_caps.h"
#include "xmpp_carbons.h"
#include "xmpp_client.h"
#include "xmpp_pubsub.h"
#include "xmpp_sce.h"
#include "../xmpp-core/parser.h"
#include "xmpp_serverinfomanager.h"

#include <QtCrypto>

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QHash>
#include <QScopedValueRollback>
#include <QIODevice>
#include <QLoggingCategory>
#include <QPointer>
#include <QSet>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

extern "C" {
#include <curve.h>
#include <key_helper.h>
#include <protocol.h>
#include <ratchet.h>
#include <session_builder.h>
#include <session_cipher.h>
#include <session_pre_key.h>
#include <signal_protocol.h>
}

namespace XMPP {
namespace {
    Q_LOGGING_CATEGORY(signalLogCategory, "iris.omemo.signal")
    Q_LOGGING_CATEGORY(omemoTiming, "iris.omemo.timing", QtWarningMsg)

    using JobError        = EncryptionJob::Error;
    using PepResult       = std::function<void(JobError, const QString &)>;
    using StanzaCondition = Stanza::Error::ErrorCond;

    constexpr auto OmemoNs               = "urn:xmpp:omemo:2";
    constexpr auto DevicesNode           = "urn:xmpp:omemo:2:devices";
    constexpr auto BundlesNode           = "urn:xmpp:omemo:2:bundles";
    constexpr auto LegacyOmemoNs         = "eu.siacs.conversations.axolotl";
    constexpr auto LegacyDevicesNode     = "eu.siacs.conversations.axolotl.devicelist";
    constexpr auto LegacyBundlesPrefix   = "eu.siacs.conversations.axolotl.bundles:";
    constexpr auto EmeNs                 = "urn:xmpp:eme:0";
    constexpr auto HintsNs               = "urn:xmpp:hints";
    constexpr auto OmemoName             = "OMEMO";
    constexpr auto OmemoProtocolOption   = "omemoProtocol";
    constexpr auto OmemoDevicesOption    = "omemoDevices";    // only these devices of the recipient
    constexpr auto OmemoOwnDevicesOption = "omemoOwnDevices"; // false: no copies for own devices
    constexpr auto TransportKeyDetail    = "transportKey";
    constexpr auto TransportIvDetail     = "transportIv";
    constexpr int  PreKeyTarget          = 100;
    constexpr int  PreKeyMinimum         = 25;
    constexpr int  SignedPreKeyRotationDays = 14;
    constexpr int  SignedPreKeyCheckInterval = 60 * 60 * 1000;

    template <typename Callback> void onJobFinished(EncryptionJob *job, QObject *context, const Callback &callback)
    {
        if (job->isFinished())
            callback();
        else
            QObject::connect(job, &EncryptionJob::finished, context, callback);
    }

    void finishJob(EncryptionJob *job, JobError error, const QString &message)
    {
        if (error == JobError::None)
            job->complete(QByteArray());
        else
            job->fail(error, message);
    }

    QString localName(const QDomElement &element)
    {
        return element.localName().isEmpty() ? element.tagName().section(QLatin1Char(':'), -1) : element.localName();
    }

    QString protocolNamespace(OmemoProtocol protocol)
    {
        return protocol == OmemoProtocol::Legacy ? QLatin1String(LegacyOmemoNs) : QLatin1String(OmemoNs);
    }

    QString protocolDevicesNode(OmemoProtocol protocol)
    {
        return protocol == OmemoProtocol::Legacy ? QLatin1String(LegacyDevicesNode) : QLatin1String(DevicesNode);
    }

    QString protocolBundleNode(OmemoProtocol protocol, uint32_t deviceId)
    {
        if (protocol == OmemoProtocol::Legacy)
            return QLatin1String(LegacyBundlesPrefix) + QString::number(deviceId);
        return QLatin1String(BundlesNode);
    }

    QString protocolName(OmemoProtocol protocol)
    {
        return protocol == OmemoProtocol::Legacy ? QStringLiteral("legacy") : QStringLiteral("omemo2");
    }

    std::optional<OmemoProtocol> protocolFromName(const QVariant &value)
    {
        if (!value.isValid())
            return std::nullopt;
        const auto text = value.toString().trimmed().toLower();
        if (text == QLatin1String("legacy") || text == QLatin1String("omemo03") || text == QLatin1String("0.3"))
            return OmemoProtocol::Legacy;
        if (text == QLatin1String("omemo2") || text == QLatin1String("modern") || text == QLatin1String("2"))
            return OmemoProtocol::Omemo2;
        bool      ok  = false;
        const int raw = value.toInt(&ok);
        if (ok && raw == static_cast<int>(OmemoProtocol::Legacy))
            return OmemoProtocol::Legacy;
        if (ok && raw == static_cast<int>(OmemoProtocol::Omemo2))
            return OmemoProtocol::Omemo2;
        return std::nullopt;
    }

    QDomElement directChildNS(const QDomElement &parent, const QString &name, const QString &ns)
    {
        for (auto child = parent.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
            if (localName(child) == name && child.namespaceURI() == ns)
                return child;
        }
        return {};
    }

    QList<QDomElement> directChildrenNS(const QDomElement &parent, const QString &name, const QString &ns)
    {
        QList<QDomElement> result;
        for (auto child = parent.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
            if (localName(child) == name && child.namespaceURI() == ns)
                result.append(child);
        }
        return result;
    }

    QByteArray fromSignalBuffer(const signal_buffer *buffer)
    {
        if (!buffer)
            return {};
        return QByteArray(reinterpret_cast<const char *>(signal_buffer_data(const_cast<signal_buffer *>(buffer))),
                          static_cast<int>(signal_buffer_len(const_cast<signal_buffer *>(buffer))));
    }

    signal_buffer *toSignalBuffer(const QByteArray &data)
    {
        return signal_buffer_create(reinterpret_cast<const uint8_t *>(data.constData()),
                                    static_cast<size_t>(data.size()));
    }

    QByteArray bytes(const uint8_t *data, size_t size)
    {
        return data ? QByteArray(reinterpret_cast<const char *>(data), static_cast<int>(size)) : QByteArray();
    }

    QString addressName(const signal_protocol_address *address)
    {
        return address ? QString::fromUtf8(address->name, static_cast<qsizetype>(address->name_len)) : QString();
    }

    signal_protocol_address signalAddress(const QByteArray &bareJid, uint32_t deviceId)
    {
        signal_protocol_address address {};
        address.name      = bareJid.constData();
        address.name_len  = static_cast<size_t>(bareJid.size());
        address.device_id = static_cast<int32_t>(deviceId);
        return address;
    }

    QString cipherName(size_t keyLength)
    {
        switch (keyLength) {
        case 16:
            return QStringLiteral("aes128");
        case 24:
            return QStringLiteral("aes192");
        case 32:
            return QStringLiteral("aes256");
        default:
            return {};
        }
    }

    bool constantEqual(const QByteArray &left, const QByteArray &right)
    {
        if (left.size() != right.size())
            return false;
        unsigned char difference = 0;
        for (qsizetype i = 0; i < left.size(); ++i)
            difference |= static_cast<unsigned char>(left.at(i)) ^ static_cast<unsigned char>(right.at(i));
        return difference == 0;
    }

    QByteArray qcaHmacSha256(const QByteArray &key, const QByteArray &input)
    {
        QCA::MessageAuthenticationCode mac(QStringLiteral("hmac(sha256)"), QCA::SymmetricKey(key));
        mac.update(QCA::MemoryRegion(input));
        return mac.final().toByteArray();
    }

    QByteArray qcaHkdfSha256(const QByteArray &ikm, QByteArray salt, const QByteArray &info, int outputLength)
    {
        constexpr int HashLength = 32;
        if (outputLength <= 0 || outputLength > 255 * HashLength)
            return {};
        if (salt.isEmpty())
            salt = QByteArray(HashLength, '\0');

        const QByteArray prk = qcaHmacSha256(salt, ikm);
        if (prk.size() != HashLength)
            return {};

        QByteArray output;
        QByteArray previous;
        for (quint8 counter = 1; output.size() < outputLength; ++counter) {
            QByteArray input = previous;
            input += info;
            input.append(static_cast<char>(counter));
            previous = qcaHmacSha256(prk, input);
            if (previous.size() != HashLength)
                return {};
            output += previous;
        }
        output.truncate(outputLength);
        return output;
    }

    QByteArray qcaAesCbc(bool encrypt, const QByteArray &key, const QByteArray &iv, const QByteArray &input)
    {
        QCA::Cipher cipher(QStringLiteral("aes256"), QCA::Cipher::CBC, QCA::Cipher::PKCS7,
                           encrypt ? QCA::Encode : QCA::Decode, QCA::SymmetricKey(key), QCA::InitializationVector(iv));
        const auto  result = cipher.process(QCA::MemoryRegion(input));
        return cipher.ok() ? result.toByteArray() : QByteArray();
    }

    struct GcmResult {
        QByteArray data;
        QByteArray tag;
    };

    std::optional<GcmResult> qcaAesGcm(bool encrypt, const QByteArray &key, const QByteArray &iv,
                                       const QByteArray &input, const QByteArray &tag = {})
    {
        // QCA uses the supplied AuthTag size as the requested output tag size
        // when encoding.  An empty tag therefore makes encryption succeed but
        // leaves Cipher::tag() empty.
        const QByteArray authTag = encrypt && tag.isEmpty() ? QByteArray(16, '\0') : tag;
        QCA::Cipher      cipher(QStringLiteral("aes128"), QCA::Cipher::GCM, QCA::Cipher::NoPadding,
                           encrypt ? QCA::Encode : QCA::Decode, QCA::SymmetricKey(key), QCA::InitializationVector(iv),
                                QCA::AuthTag(authTag));
        const auto       result = cipher.process(QCA::MemoryRegion(input));
        if (!cipher.ok())
            return std::nullopt;
        return GcmResult { result.toByteArray(), cipher.tag().toByteArray() };
    }

    struct PayloadMaterial {
        QByteArray encryptionKey;
        QByteArray authenticationKey;
        QByteArray iv;
    };

    std::optional<PayloadMaterial> payloadMaterial(const QByteArray &key)
    {
        if (key.size() != 32)
            return std::nullopt;
        const auto material = qcaHkdfSha256(key, QByteArray(32, '\0'), QByteArrayLiteral("OMEMO Payload"), 80);
        if (material.size() != 80)
            return std::nullopt;
        return PayloadMaterial { material.mid(0, 32), material.mid(32, 32), material.mid(64, 16) };
    }

    QByteArray randomBytes(int length)
    {
        return length > 0 ? QCA::Random::randomArray(length).toByteArray() : QByteArray();
    }

    uint32_t randomIndex(uint32_t upperExclusive)
    {
        if (upperExclusive <= 1)
            return 0;
        const auto bytes = QCA::Random::randomArray(4).toByteArray();
        if (bytes.size() != 4)
            return 0;
        const auto value = (static_cast<uint32_t>(static_cast<unsigned char>(bytes.at(0))) << 24)
            | (static_cast<uint32_t>(static_cast<unsigned char>(bytes.at(1))) << 16)
            | (static_cast<uint32_t>(static_cast<unsigned char>(bytes.at(2))) << 8)
            | static_cast<uint32_t>(static_cast<unsigned char>(bytes.at(3)));
        return value % upperExclusive;
    }

    bool parsePositiveInt32(const QString &text, uint32_t *value)
    {
        bool       ok     = false;
        const auto number = text.toULongLong(&ok);
        if (!ok || number == 0 || number > static_cast<qulonglong>(INT32_MAX))
            return false;
        if (value)
            *value = static_cast<uint32_t>(number);
        return true;
    }

    QByteArray base64Element(const QDomElement &element, bool *ok = nullptr, bool allowEmpty = false)
    {
        const QByteArray encoded = element.text().trimmed().toLatin1();
        if (encoded.isEmpty()) {
            const bool valid = allowEmpty && !element.isNull() && element.firstChildElement().isNull();
            if (ok)
                *ok = valid;
            return valid ? QByteArrayLiteral("") : QByteArray();
        }
        const QByteArray decoded = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
        const bool       valid   = !decoded.isNull();
        if (ok)
            *ok = valid;
        return valid ? decoded : QByteArray();
    }

    QDomElement appendBase64(QDomDocument &document, QDomElement &parent, const QString &name, const QByteArray &value,
                             const QString &ns = QLatin1String(OmemoNs))
    {
        auto element = document.createElementNS(ns, name);
        element.appendChild(document.createTextNode(QString::fromLatin1(value.toBase64())));
        parent.appendChild(element);
        return element;
    }

    struct EncryptedElement {
        OmemoProtocol protocol = OmemoProtocol::Omemo2;
        QDomElement   element;
    };

    std::optional<EncryptedElement> findOmemoElement(const QDomElement &stanza)
    {
        auto element = directChildNS(stanza, QStringLiteral("encrypted"), QLatin1String(OmemoNs));
        if (!element.isNull())
            return EncryptedElement { OmemoProtocol::Omemo2, element };
        element = directChildNS(stanza, QStringLiteral("encrypted"), QLatin1String(LegacyOmemoNs));
        if (!element.isNull())
            return EncryptedElement { OmemoProtocol::Legacy, element };
        return std::nullopt;
    }

    QDomElement recipientKey(const EncryptedElement &block, const QString &owner, uint32_t device)
    {
        const auto ns = protocolNamespace(block.protocol);
        const auto header = directChildNS(block.element, QStringLiteral("header"), ns);
        const auto keyForDevice = [&](const QDomElement &parent) -> QDomElement {
            for (const auto &key : directChildrenNS(parent, QStringLiteral("key"), ns)) {
                uint32_t rid = 0;
                if (parsePositiveInt32(key.attribute(QStringLiteral("rid")), &rid) && rid == device)
                    return key;
            }
            return {};
        };
        if (block.protocol == OmemoProtocol::Legacy)
            return keyForDevice(header);
        for (const auto &keys : directChildrenNS(header, QStringLiteral("keys"), ns)) {
            if (Jid(keys.attribute(QStringLiteral("jid"))).bare() == owner) {
                auto key = keyForDevice(keys);
                if (!key.isNull())
                    return key;
            }
        }
        return {};
    }

    bool appendCiphertextElement(QDataStream &data, const QDomElement &element, int depth)
    {
        // encrypted/header/keys/key is the deepest OMEMO 2 path. Do not
        // recurse into arbitrarily nested input from an archived stanza.
        if (depth > 3)
            return false;
        QMap<QPair<QString, QString>, QString> attributes;
        const auto                             map = element.attributes();
        for (int i = 0; i < map.size(); ++i) {
            const auto attr = map.item(i).toAttr();
            if (attr.name() == QLatin1String("xmlns") || attr.prefix() == QLatin1String("xmlns"))
                continue;
            const auto ns   = attr.namespaceURI();
            const auto name = attr.localName().isEmpty() ? attr.name() : attr.localName();
            attributes.insert({ ns.isEmpty() ? QStringLiteral("") : ns, name }, attr.value());
        }
        // QDataStream container iteration differs between Qt 5 and Qt 6.
        data << element.namespaceURI() << localName(element) << quint32(attributes.size());
        for (auto it = attributes.cbegin(); it != attributes.cend(); ++it)
            data << it.key().first << it.key().second << it.value();
        QString text;
        for (auto child = element.firstChild(); !child.isNull(); child = child.nextSibling()) {
            if (child.isElement()) {
                data << true;
                if (!appendCiphertextElement(data, child.toElement(), depth + 1))
                    return false;
            } else if (child.isText() || child.isCDATASection()) {
                text.append(child.nodeValue());
            }
        }
        // XML formatting and whitespace in base64 do not change the ciphertext.
        text = text.simplified().remove(QLatin1Char(' '));
        data << false << (text.isEmpty() ? QStringLiteral("") : text);
        return true;
    }

    EncryptionJob::Error signalErrorToJob(int error)
    {
        switch (error) {
        case SG_ERR_UNTRUSTED_IDENTITY:
            return EncryptionJob::Error::UntrustedIdentity;
        case SG_ERR_NO_SESSION:
        case SG_ERR_INVALID_KEY_ID:
            return EncryptionJob::Error::NoSession;
        case SG_ERR_INVALID_MESSAGE:
        case SG_ERR_INVALID_KEY:
        case SG_ERR_LEGACY_MESSAGE:
            return EncryptionJob::Error::ProtocolError;
        case SG_ERR_DUPLICATE_MESSAGE:
            return EncryptionJob::Error::DuplicateMessage;
        default:
            return EncryptionJob::Error::CryptoError;
        }
    }

    QString signalErrorString(const QString &operation, int code)
    {
        return QStringLiteral("%1 failed in libomemo-c (error %2)").arg(operation).arg(code);
    }

} // namespace

class OmemoEncryption::Private {
public:
    struct Bundle {
        OmemoProtocol                      protocol       = OmemoProtocol::Omemo2;
        uint32_t                           signedPreKeyId = 0;
        QByteArray                         signedPreKey;
        QByteArray                         signedPreKeySignature;
        QByteArray                         identityKey;
        QList<QPair<uint32_t, QByteArray>> preKeys;
    };

    struct EncryptedKey {
        QString    owner;
        uint32_t   deviceId    = 0;
        bool       keyExchange = false;
        QByteArray data;
    };

    OmemoEncryption                              *q            = nullptr;
    Client                                       *client       = nullptr;
    OmemoStorage                                 *storage      = nullptr;
    EncryptionTrustStorage                       *trustStorage = nullptr;
    std::unique_ptr<MemoryOmemoStorage>           ownedStorage;
    std::unique_ptr<MemoryEncryptionTrustStorage> ownedTrustStorage;
    OmemoStorage::OmemoData                       data;
    EncryptionTrustLevels                         acceptedTrust = EncryptionTrustLevel::AutomaticallyTrusted
        | EncryptionTrustLevel::ManuallyTrusted | EncryptionTrustLevel::Authenticated;
    EncryptionTrustLevel newIdentityTrust = EncryptionTrustLevel::AutomaticallyTrusted;
    QSet<QString>        fetchedDeviceLists;
    using DeviceListCallback = std::function<void(bool, QString)>;
    struct DeviceListRequest {
        QList<DeviceListCallback> callbacks;
        PubSubItemsTask          *task = nullptr;
    };
    QHash<QString, std::shared_ptr<DeviceListRequest>> pendingDeviceLists;
    // Keep the PEP owner's exact payload for merging updates. Labels that have
    // not been verified are still part of that device's published metadata.
    QMap<OmemoProtocol, QDomDocument>        ownDeviceLists;
    QSet<QString>                            configuredNodes;
    QHash<Task *, std::function<void(bool)>> pepTasks;
    bool                                     cancellingPep = false;
    QList<QPointer<EncryptionJob>>           discoveryWaiters;
    std::unique_ptr<QObject>                 queuedWork;
    struct Publication {
        QPointer<EncryptionJob> setup;
        QPointer<EncryptionJob> bundle;
        QPointer<EncryptionJob> devices;
        QDomDocument            checkedList;
        uint32_t                publishedSignedPreKeyId = 0;
        bool                    bundlePublished      = false;
        bool                    listPublished        = false;
        bool                    bundleFailed         = false;
        bool                    listFailed           = false;
        bool                    unsupported          = false;
        bool                    bundleRefreshPending = false;
        ProfileState            reportedState        = ProfileState::ServerUnknown;
    };
    QMap<OmemoProtocol, Publication> publications;
    Features                         announcedFeatures;
    bool                             replenishmentScheduled = false;
    QTimer                           signedPreKeyMaintenance;
    // OMEMO 2 identities shared by two devices of one owner: pinned from another device's bundle by an earlier
    // build, for all but one of them. Each is checked against the device's own bundle before it is trusted again.
    QSet<QPair<QString, uint32_t>> ambiguousPins;
    int                            minimumEnvelopeSize = 256;
    bool                           ready               = false;
    OmemoProtocols                 supportedProtocols;

    struct SignalStore {
        Private                       *owner    = nullptr;
        OmemoProtocol                  protocol = OmemoProtocol::Omemo2;
        signal_protocol_store_context *context  = nullptr;
        QList<OmemoBatchStorage::Update> *pending = nullptr;
    };

    signal_context            *signalContext = nullptr;
    std::array<SignalStore, 2> signalStores;
    std::recursive_mutex       signalMutex;

    explicit Private(OmemoEncryption *q_, Client *client_, OmemoStorage *storage_, EncryptionTrustStorage *trust_) :
        q(q_), client(client_), storage(storage_), trustStorage(trust_)
    {
        if (!storage) {
            ownedStorage = std::make_unique<MemoryOmemoStorage>();
            storage      = ownedStorage.get();
        }
        if (!trustStorage) {
            ownedTrustStorage = std::make_unique<MemoryEncryptionTrustStorage>();
            trustStorage      = ownedTrustStorage.get();
        }
        data = storage->allData();
        initSignal();
        markAmbiguousIdentities();
    }

    // Earlier builds could pin an OMEMO 2 bundle of one device for another device of the same account
    // (see fetchBundle). Two devices never share an identity key, so all but one such pin are wrong. They are not
    // dropped blindly: the right one carries a working session. Each is checked against the device's own bundle
    // first (fetchBundle, ensureSessions) or dropped when the device's messages prove it wrong (decrypt).
    void markAmbiguousIdentities()
    {
        for (auto owner = data.devices.cbegin(); owner != data.devices.cend(); ++owner) {
            QHash<QByteArray, QList<uint32_t>> byKey;
            for (auto it = owner->cbegin(); it != owner->cend(); ++it) {
                const auto state = it.value().protocols.value(OmemoProtocol::Omemo2);
                if (!state.keyId.isEmpty())
                    byKey[state.keyId].append(it.key());
            }
            for (const auto &ids : std::as_const(byKey)) {
                if (ids.size() < 2)
                    continue;
                for (const auto id : ids) {
                    ambiguousPins.insert(qMakePair(owner.key(), id));
                    qWarning("OMEMO 2 identity of %s device %u is shared with another device; it is checked "
                             "against the device's own bundle before use",
                             qUtf8Printable(owner.key()), id);
                }
            }
        }
    }

    // Forgets a pin proved wrong, with the session built on it.
    bool forgetPin(const QString &owner, uint32_t id, OmemoProtocol protocol)
    {
        auto device = data.devices.value(owner).value(id);
        auto state  = device.protocols.value(protocol);
        state.keyId.clear();
        state.session.clear();
        state.lastReceivedRatchetKey.clear();
        state.unrespondedSentStanzasCount     = 0;
        state.unrespondedReceivedStanzasCount = 0;
        device.protocols.insert(protocol, state);
        ambiguousPins.remove(qMakePair(owner, id));
        qWarning("OMEMO 2 identity of %s device %u was pinned from another device's bundle; forgotten",
                 qUtf8Printable(owner), id);
        return setDevice(owner, id, device);
    }

    static Private      *self(void *userData) { return static_cast<Private *>(userData); }
    static SignalStore  *signalStore(void *userData) { return static_cast<SignalStore *>(userData); }
    static Private      *storeSelf(void *userData) { return signalStore(userData)->owner; }
    static OmemoProtocol storeProtocol(void *userData) { return signalStore(userData)->protocol; }

    SignalStore &store(OmemoProtocol protocol) { return signalStores[protocol == OmemoProtocol::Legacy ? 0 : 1]; }

    const SignalStore &store(OmemoProtocol protocol) const
    {
        return signalStores[protocol == OmemoProtocol::Legacy ? 0 : 1];
    }

    static QString fetchedListKey(const QString &bare, OmemoProtocol protocol)
    {
        return bare + QLatin1Char('\n') + protocolName(protocol);
    }

    static OmemoStorage::DeviceProtocolState protocolState(const OmemoStorage::Device &device, OmemoProtocol protocol)
    {
        return device.protocols.value(protocol);
    }

    bool setDevice(const QString &owner, uint32_t id, const OmemoStorage::Device &device, bool notify = true)
    {
        auto bare = Jid(owner).bare();
        if (bare.isEmpty())
            bare = owner;
        if (!storage->addDevice(bare, id, device))
            return false;
        data.devices[bare][id] = device;
        if (notify)
            emit q->deviceChanged(Jid(bare), id);
        return true;
    }

    bool setOwn(const OmemoStorage::OwnDevice &device)
    {
        if (!storage->setOwnDevice(device))
            return false;
        data.ownDevice = device;
        updateReady();
        return true;
    }

    void updateReady()
    {
        const bool value = data.ownDevice.has_value() && data.ownDevice->id > 0
            && !data.ownDevice->privateIdentityKey.isEmpty() && !data.ownDevice->publicIdentityKey.isEmpty()
            && data.signedPreKeyPairs.contains(data.ownDevice->latestSignedPreKeyId)
            && data.preKeyPairs.size() >= PreKeyMinimum;
        if (ready == value)
            return;
        ready = value;
        emit q->readyChanged(ready);
    }

    bool pepConnected() const { return client && client->hasStream() && client->isActive() && !cancellingPep; }

    bool accountDiscovered() const
    {
        return client
            && client->serverInfoManager()->accountDiscovery() == ServerInfoManager::AccountDiscovery::Succeeded;
    }

    bool pepFeature(const char *feature) const
    {
        return accountDiscovered()
            && client->serverInfoManager()->accountFeatures().test(QStringLiteral("http://jabber.org/protocol/pubsub#")
                                                                   + QLatin1String(feature));
    }

    bool serverSupportsPublication(OmemoProtocol protocol) const
    {
        if (publications.value(protocol).unsupported)
            return false;
        if (!accountDiscovered())
            return true; // An unavailable disco result is inconclusive.
        if (!client->serverInfoManager()->hasPEP())
            return false;
        // No single optional feature is required. Some PEP implementations
        // advertise only the configuration path or only their storage capability.
        if (protocol == OmemoProtocol::Legacy || pepFeature("publish-options") || ownerConfigurationAdvertised())
            return true;
        // Treat a sparse disco response as inconclusive. A PEP service which
        // advertises ordinary persistent publication without any of the above
        // only offers the PEP default of a single item per node.
        return !(pepFeature("publish") && pepFeature("persistent-items") && pepFeature("retrieve-items"));
    }

    ProfileState profileState(OmemoProtocol protocol) const
    {
        if (!supportedProtocols.testFlag(protocol))
            return ProfileState::LocalUnavailable;
        if (!serverSupportsPublication(protocol))
            return ProfileState::ServerUnsupported;
        const auto publication = publications.value(protocol);
        if (publication.bundlePublished && publication.listPublished && ready)
            return ProfileState::Ready;
        if (publication.setup || publication.bundle || publication.devices)
            return ProfileState::Initializing;
        if (publication.bundleFailed || publication.listFailed)
            return ProfileState::PublicationError;
        return accountDiscovered() ? ProfileState::NeedsSetup : ProfileState::ServerUnknown;
    }

    void updateProfileStates()
    {
        if (cancellingPep)
            return;
        const auto features = q->features();
        if (!(announcedFeatures == features)) {
            announcedFeatures = features;
            emit q->featuresChanged();
        }
        for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
            const auto state    = profileState(protocol);
            auto      &reported = publications[protocol].reportedState;
            if (reported != state) {
                reported = state;
                emit q->profileStateChanged(protocol);
            }
        }
    }

    template <typename Reply> void runPepTask(Task *task, Reply callback)
    {
        if (!pepConnected()) {
            task->safeDelete();
            callback(false);
            return;
        }
        pepTasks.insert(task, std::move(callback));
        connect(task, &Task::finished, q, [this, task]() {
            if (const auto callback = pepTasks.take(task))
                callback(true);
        });
        task->go(true);
    }

    void invalidatePep()
    {
        cancellingPep = true;
        signedPreKeyMaintenance.stop();
        queuedWork.reset();
        auto tasks   = std::exchange(pepTasks, {});
        auto waiters = std::exchange(discoveryWaiters, {});
        for (auto it = tasks.cbegin(); it != tasks.cend(); ++it)
            it.key()->safeDelete();
        ownDeviceLists.clear();
        fetchedDeviceLists.clear();
        pendingDeviceLists.clear();
        configuredNodes.clear();
        replenishmentScheduled = false;
        for (const auto &callback : std::as_const(tasks))
            callback(false);
        for (const auto &job : std::as_const(waiters)) {
            if (job)
                job->fail(JobError::Cancelled, QStringLiteral("OMEMO setup was cancelled"));
        }
        for (auto &publication : publications) {
            const auto previous       = publication.reportedState;
            publication               = {};
            publication.reportedState = previous;
        }
        cancellingPep = false;
    }

    template <typename Work> void queueWork(Work work)
    {
        if (!queuedWork)
            queuedWork = std::make_unique<QObject>();
        QMetaObject::invokeMethod(queuedWork.get(), std::move(work), Qt::QueuedConnection);
    }

    void refreshPublishedBundle(OmemoProtocol protocol)
    {
        auto &publication = publications[protocol];
        if (!pepConnected() || !supportedProtocols.testFlag(protocol) || !serverSupportsPublication(protocol))
            return;
        if (const auto running = publication.bundle) {
            if (!publication.bundleRefreshPending) {
                publication.bundleRefreshPending = true;
                onJobFinished(running, q, [this, running, protocol]() {
                    publications[protocol].bundleRefreshPending = false;
                    if (running->error() != JobError::Cancelled)
                        refreshPublishedBundle(protocol);
                });
            }
            return;
        }
        auto *job = q->publishOwnBundle(protocol);
        onJobFinished(job, q, [this, job, protocol]() {
            job->deleteLater();
            if (!job->success() && job->error() != JobError::Cancelled)
                emit q->warning(QStringLiteral("%1 OMEMO bundle refresh failed: %2")
                                    .arg(protocolName(protocol), job->errorString()));
        });
    }

    void replenishPreKeys()
    {
        if (replenishmentScheduled)
            return;
        replenishmentScheduled = true;
        // Defer network work until the libomemo-c storage callback has returned.
        queueWork([this]() {
            replenishmentScheduled = false;
            QString error;
            if (!data.ownDevice || !ensurePreKeys(&error)) {
                if (!error.isEmpty())
                    emit q->warning(QStringLiteral("OMEMO pre-key replenishment failed: %1").arg(error));
                return;
            }
            for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy })
                refreshPublishedBundle(protocol);
        });
    }

    static int cryptoRandom(uint8_t *out, size_t length, void *)
    {
        const auto array = QCA::Random::randomArray(static_cast<int>(length));
        if (array.size() != static_cast<int>(length))
            return SG_ERR_UNKNOWN;
        std::memcpy(out, array.constData(), length);
        return SG_SUCCESS;
    }

    static int hmacInit(void **context, const uint8_t *key, size_t keyLength, void *)
    {
        try {
            *context = new QCA::MessageAuthenticationCode(QStringLiteral("hmac(sha256)"),
                                                          QCA::SymmetricKey(bytes(key, keyLength)));
            return SG_SUCCESS;
        } catch (...) {
            return SG_ERR_NOMEM;
        }
    }
    static int hmacUpdate(void *context, const uint8_t *input, size_t length, void *)
    {
        if (!context)
            return SG_ERR_INVAL;
        static_cast<QCA::MessageAuthenticationCode *>(context)->update(QCA::MemoryRegion(bytes(input, length)));
        return SG_SUCCESS;
    }
    static int hmacFinal(void *context, signal_buffer **output, void *)
    {
        if (!context || !output)
            return SG_ERR_INVAL;
        const auto result = static_cast<QCA::MessageAuthenticationCode *>(context)->final().toByteArray();
        *output           = toSignalBuffer(result);
        return *output ? SG_SUCCESS : SG_ERR_NOMEM;
    }
    static void hmacCleanup(void *context, void *) { delete static_cast<QCA::MessageAuthenticationCode *>(context); }

    static int sha512Init(void **context, void *)
    {
        try {
            *context = new QCA::Hash(QStringLiteral("sha512"));
            return SG_SUCCESS;
        } catch (...) {
            return SG_ERR_NOMEM;
        }
    }
    static int sha512Update(void *context, const uint8_t *input, size_t length, void *)
    {
        if (!context)
            return SG_ERR_INVAL;
        static_cast<QCA::Hash *>(context)->update(QCA::MemoryRegion(bytes(input, length)));
        return SG_SUCCESS;
    }
    static int sha512Final(void *context, signal_buffer **output, void *)
    {
        if (!context || !output)
            return SG_ERR_INVAL;
        const auto result = static_cast<QCA::Hash *>(context)->final().toByteArray();
        *output           = toSignalBuffer(result);
        return *output ? SG_SUCCESS : SG_ERR_NOMEM;
    }
    static void sha512Cleanup(void *context, void *) { delete static_cast<QCA::Hash *>(context); }

    static int aes(bool encrypt, signal_buffer **output, int cipherMode, const uint8_t *key, size_t keyLength,
                   const uint8_t *iv, size_t ivLength, const uint8_t *input, size_t inputLength)
    {
        const auto algorithm = cipherName(keyLength);
        if (algorithm.isEmpty() || !output)
            return SG_ERR_INVAL;

        QCA::Cipher::Mode    mode;
        QCA::Cipher::Padding padding;
        switch (cipherMode) {
        case SG_CIPHER_AES_CBC_PKCS5:
            mode    = QCA::Cipher::CBC;
            padding = QCA::Cipher::PKCS7;
            break;
        case SG_CIPHER_AES_CTR_NOPADDING:
            mode    = QCA::Cipher::CTR;
            padding = QCA::Cipher::NoPadding;
            break;
        default:
            return SG_ERR_INVAL;
        }

        QCA::Cipher cipher(algorithm, mode, padding, encrypt ? QCA::Encode : QCA::Decode,
                           QCA::SymmetricKey(bytes(key, keyLength)), QCA::InitializationVector(bytes(iv, ivLength)));
        const auto  result = cipher.process(QCA::MemoryRegion(bytes(input, inputLength)));
        if (!cipher.ok())
            return SG_ERR_UNKNOWN;
        const auto array = result.toByteArray();
        *output          = toSignalBuffer(array);
        return *output ? SG_SUCCESS : SG_ERR_NOMEM;
    }
    static int aesEncrypt(signal_buffer **output, int cipher, const uint8_t *key, size_t keyLength, const uint8_t *iv,
                          size_t ivLength, const uint8_t *input, size_t inputLength, void *)
    {
        return aes(true, output, cipher, key, keyLength, iv, ivLength, input, inputLength);
    }
    static int aesDecrypt(signal_buffer **output, int cipher, const uint8_t *key, size_t keyLength, const uint8_t *iv,
                          size_t ivLength, const uint8_t *input, size_t inputLength, void *)
    {
        return aes(false, output, cipher, key, keyLength, iv, ivLength, input, inputLength);
    }

    static void lockSignal(void *userData) { self(userData)->signalMutex.lock(); }
    static void unlockSignal(void *userData) { self(userData)->signalMutex.unlock(); }
    static void signalLog(int level, const char *message, size_t length, void *)
    {
        // Backend diagnostics are not user-facing encryption failures.
        // The operation's structured result is reported by EncryptionJob.
        if (level <= SG_LOG_WARNING)
            qCWarning(signalLogCategory).noquote() << QString::fromUtf8(message, static_cast<qsizetype>(length));
    }

    static int loadSession(signal_buffer **record, signal_buffer **userRecord, const signal_protocol_address *address,
                           void *userData)
    {
        if (userRecord)
            *userRecord = nullptr;
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        const auto state
            = d->data.devices.value(owner).value(static_cast<uint32_t>(address->device_id)).protocols.value(protocol);
        if (state.session.isEmpty())
            return 0;
        *record = toSignalBuffer(state.session);
        return *record ? 1 : SG_ERR_NOMEM;
    }

    static int getSubDeviceSessions(signal_int_list **sessions, const char *name, size_t nameLength, void *userData)
    {
        auto d        = storeSelf(userData);
        auto protocol = storeProtocol(userData);
        auto list     = signal_int_list_alloc();
        if (!list)
            return SG_ERR_NOMEM;
        const auto owner   = Jid(QString::fromUtf8(name, static_cast<qsizetype>(nameLength))).bare();
        int        count   = 0;
        const auto devices = d->data.devices.value(owner);
        for (auto it = devices.cbegin(); it != devices.cend(); ++it) {
            if (!it.value().protocols.value(protocol).session.isEmpty()) {
                signal_int_list_push_back(list, static_cast<int>(it.key()));
                ++count;
            }
        }
        *sessions = list;
        return count;
    }

    static int storeSession(const signal_protocol_address *address, uint8_t *record, size_t recordLength, uint8_t *,
                            size_t, void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        const auto id       = static_cast<uint32_t>(address->device_id);
        auto       device   = d->data.devices.value(owner).value(id);
        auto       state    = device.protocols.value(protocol);
        const bool wasEmpty = state.session.isEmpty();
        state.session       = bytes(record, recordLength);
        device.protocols.insert(protocol, state);
        if (auto *pending = signalStore(userData)->pending) {
            if (wasEmpty || state.session.isEmpty())
                return SG_ERR_UNKNOWN;
            pending->append(OmemoBatchStorage::Update { owner, id, device });
            return SG_SUCCESS;
        }
        const bool changed = wasEmpty != state.session.isEmpty();
        return d->setDevice(owner, id, device, changed) ? SG_SUCCESS : SG_ERR_UNKNOWN;
    }

    static int containsSession(const signal_protocol_address *address, void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        return !d->data.devices.value(owner)
                    .value(static_cast<uint32_t>(address->device_id))
                    .protocols.value(protocol)
                    .session.isEmpty();
    }

    static int deleteSession(const signal_protocol_address *address, void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        const auto id       = static_cast<uint32_t>(address->device_id);
        auto       device   = d->data.devices.value(owner).value(id);
        auto       state    = device.protocols.value(protocol);
        if (state.session.isEmpty())
            return 0;
        state.session.clear();
        device.protocols.insert(protocol, state);
        return d->setDevice(owner, id, device) ? 1 : SG_ERR_UNKNOWN;
    }

    static int deleteAllSessions(const char *name, size_t nameLength, void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(QString::fromUtf8(name, static_cast<qsizetype>(nameLength))).bare();
        int        count    = 0;
        auto       devices  = d->data.devices.value(owner);
        for (auto it = devices.begin(); it != devices.end(); ++it) {
            auto state = it->protocols.value(protocol);
            if (!state.session.isEmpty()) {
                state.session.clear();
                it->protocols.insert(protocol, state);
                if (!d->setDevice(owner, it.key(), *it))
                    return SG_ERR_UNKNOWN;
                ++count;
            }
        }
        return count;
    }

    static int loadPreKey(signal_buffer **record, uint32_t id, void *userData)
    {
        const auto value = storeSelf(userData)->data.preKeyPairs.value(id);
        if (value.isEmpty())
            return SG_ERR_INVALID_KEY_ID;
        *record = toSignalBuffer(value);
        return *record ? SG_SUCCESS : SG_ERR_NOMEM;
    }
    static int storePreKey(uint32_t id, uint8_t *record, size_t length, void *userData)
    {
        auto                        d = storeSelf(userData);
        QHash<uint32_t, QByteArray> one;
        one.insert(id, bytes(record, length));
        if (!d->storage->addPreKeyPairs(one))
            return SG_ERR_UNKNOWN;
        d->data.preKeyPairs.insert(id, one.value(id));
        return SG_SUCCESS;
    }
    static int containsPreKey(uint32_t id, void *userData)
    {
        return storeSelf(userData)->data.preKeyPairs.contains(id);
    }
    static int removePreKey(uint32_t id, void *userData)
    {
        auto d = storeSelf(userData);
        if (!d->storage->removePreKeyPair(id))
            return SG_ERR_UNKNOWN;
        d->data.preKeyPairs.remove(id);
        d->updateReady();
        if (d->data.preKeyPairs.size() < PreKeyTarget)
            d->replenishPreKeys();
        return SG_SUCCESS;
    }

    static int loadSignedPreKey(signal_buffer **record, uint32_t id, void *userData)
    {
        const auto value = storeSelf(userData)->data.signedPreKeyPairs.value(id).data;
        if (value.isEmpty())
            return SG_ERR_INVALID_KEY_ID;
        *record = toSignalBuffer(value);
        return *record ? SG_SUCCESS : SG_ERR_NOMEM;
    }
    static int storeSignedPreKey(uint32_t id, uint8_t *record, size_t length, void *userData)
    {
        auto                           d = storeSelf(userData);
        OmemoStorage::SignedPreKeyPair pair { QDateTime::currentDateTimeUtc(), bytes(record, length), {} };
        if (!d->storage->addSignedPreKeyPair(id, pair))
            return SG_ERR_UNKNOWN;
        d->data.signedPreKeyPairs.insert(id, pair);
        d->updateReady();
        return SG_SUCCESS;
    }
    static int containsSignedPreKey(uint32_t id, void *userData)
    {
        return storeSelf(userData)->data.signedPreKeyPairs.contains(id);
    }
    static int removeSignedPreKey(uint32_t id, void *userData)
    {
        auto d = storeSelf(userData);
        if (!d->storage->removeSignedPreKeyPair(id))
            return SG_ERR_UNKNOWN;
        d->data.signedPreKeyPairs.remove(id);
        d->updateReady();
        return SG_SUCCESS;
    }

    static int getIdentityKeyPair(signal_buffer **publicData, signal_buffer **privateData, void *userData)
    {
        auto d = storeSelf(userData);
        if (!d->data.ownDevice || d->data.ownDevice->publicIdentityKey.isEmpty()
            || d->data.ownDevice->privateIdentityKey.isEmpty()) {
            return SG_ERR_INVALID_KEY_ID;
        }
        *publicData  = toSignalBuffer(d->data.ownDevice->publicIdentityKey);
        *privateData = toSignalBuffer(d->data.ownDevice->privateIdentityKey);
        if (!*publicData || !*privateData) {
            if (*publicData)
                signal_buffer_free(*publicData);
            if (*privateData)
                signal_buffer_bzero_free(*privateData);
            *publicData  = nullptr;
            *privateData = nullptr;
            return SG_ERR_NOMEM;
        }
        return SG_SUCCESS;
    }
    static int getRegistrationId(void *userData, uint32_t *id)
    {
        auto d = storeSelf(userData);
        if (!d->data.ownDevice || d->data.ownDevice->id == 0)
            return SG_ERR_INVALID_KEY_ID;
        *id = d->data.ownDevice->id;
        return SG_SUCCESS;
    }
    static int saveIdentity(const signal_protocol_address *address, uint8_t *keyData, size_t keyLength, void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        const auto id       = static_cast<uint32_t>(address->device_id);
        auto       device   = d->data.devices.value(owner).value(id);
        auto       state    = device.protocols.value(protocol);
        if (!keyData) {
            state.keyId.clear();
            device.protocols.insert(protocol, state);
            return d->setDevice(owner, id, device) ? SG_SUCCESS : SG_ERR_UNKNOWN;
        }
        const QByteArray incoming = bytes(keyData, keyLength);
        if (state.keyId == incoming)
            return SG_SUCCESS;
        if (!state.keyId.isEmpty())
            return SG_ERR_UNTRUSTED_IDENTITY;
        state.keyId = incoming;
        device.protocols.insert(protocol, state);
        return d->setDevice(owner, id, device) ? SG_SUCCESS : SG_ERR_UNKNOWN;
    }
    static int isTrustedIdentity(const signal_protocol_address *address, uint8_t *keyData, size_t keyLength,
                                 void *userData)
    {
        auto       d        = storeSelf(userData);
        const auto protocol = storeProtocol(userData);
        const auto owner    = Jid(addressName(address)).bare();
        const auto existing = d->data.devices.value(owner)
                                  .value(static_cast<uint32_t>(address->device_id))
                                  .protocols.value(protocol)
                                  .keyId;
        return existing.isEmpty() || existing == bytes(keyData, keyLength);
    }

    bool initSignal()
    {
        const QStringList required {
            QStringLiteral("hmac(sha256)"),
            QStringLiteral("sha512"),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes128"), QCA::Cipher::CBC, QCA::Cipher::PKCS7),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes192"), QCA::Cipher::CBC, QCA::Cipher::PKCS7),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes256"), QCA::Cipher::CBC, QCA::Cipher::PKCS7),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes128"), QCA::Cipher::CTR, QCA::Cipher::NoPadding),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes192"), QCA::Cipher::CTR, QCA::Cipher::NoPadding),
            QCA::Cipher::withAlgorithms(QStringLiteral("aes256"), QCA::Cipher::CTR, QCA::Cipher::NoPadding),
        };
        if (!QCA::isSupported(required)) {
            emit q->warning(QStringLiteral("OMEMO cannot start: required QCA algorithms are unavailable"));
            return false;
        }

        supportedProtocols = OmemoProtocol::Omemo2;
        const auto legacyCipher
            = QCA::Cipher::withAlgorithms(QStringLiteral("aes128"), QCA::Cipher::GCM, QCA::Cipher::NoPadding);
        if (QCA::isSupported(QStringList { legacyCipher })) {
            supportedProtocols |= OmemoProtocol::Legacy;
        } else {
            emit q->warning(QStringLiteral("Legacy OMEMO is disabled: QCA AES-128-GCM is unavailable"));
        }

        if (signal_context_create(&signalContext, this) != SG_SUCCESS)
            return false;
        signal_crypto_provider cryptoProvider { &cryptoRandom,  &hmacInit,   &hmacUpdate,   &hmacFinal,
                                                &hmacCleanup,   &sha512Init, &sha512Update, &sha512Final,
                                                &sha512Cleanup, &aesEncrypt, &aesDecrypt,   this };
        if (signal_context_set_crypto_provider(signalContext, &cryptoProvider) != SG_SUCCESS
            || signal_context_set_locking_functions(signalContext, &lockSignal, &unlockSignal) != SG_SUCCESS
            || signal_context_set_log_function(signalContext, &signalLog) != SG_SUCCESS) {
            return false;
        }

        signalStores[0].owner    = this;
        signalStores[0].protocol = OmemoProtocol::Legacy;
        signalStores[1].owner    = this;
        signalStores[1].protocol = OmemoProtocol::Omemo2;
        for (auto &signalStore : signalStores) {
            if (signal_protocol_store_context_create(&signalStore.context, signalContext) != SG_SUCCESS)
                return false;

            signal_protocol_session_store        sessionStore { &loadSession,     &getSubDeviceSessions, &storeSession,
                                                         &containsSession, &deleteSession,        &deleteAllSessions,
                                                         nullptr,          &signalStore };
            signal_protocol_pre_key_store        preKeyStore { &loadPreKey,   &storePreKey, &containsPreKey,
                                                        &removePreKey, nullptr,      &signalStore };
            signal_protocol_signed_pre_key_store signedStore {
                &loadSignedPreKey, &storeSignedPreKey, &containsSignedPreKey, &removeSignedPreKey, nullptr, &signalStore
            };
            signal_protocol_identity_key_store identityStore {
                &getIdentityKeyPair, &getRegistrationId, &saveIdentity, &isTrustedIdentity, nullptr, &signalStore
            };
            if (signal_protocol_store_context_set_session_store(signalStore.context, &sessionStore) != SG_SUCCESS
                || signal_protocol_store_context_set_pre_key_store(signalStore.context, &preKeyStore) != SG_SUCCESS
                || signal_protocol_store_context_set_signed_pre_key_store(signalStore.context, &signedStore)
                    != SG_SUCCESS
                || signal_protocol_store_context_set_identity_key_store(signalStore.context, &identityStore)
                    != SG_SUCCESS) {
                return false;
            }
        }
        updateReady();
        return true;
    }

    QByteArray wireIdentityFromStored(const QByteArray &stored, OmemoProtocol protocol = OmemoProtocol::Omemo2) const
    {
        if (stored.isEmpty())
            return {};
        ec_public_key *key = nullptr;
        if (curve_decode_point(&key, reinterpret_cast<const uint8_t *>(stored.constData()),
                               static_cast<size_t>(stored.size()), signalContext)
            != SG_SUCCESS) {
            return {};
        }

        signal_buffer *buffer = nullptr;
        if (protocol == OmemoProtocol::Legacy) {
            if (ec_public_key_serialize(&buffer, key) != SG_SUCCESS)
                buffer = nullptr;
        } else {
            buffer = ec_public_key_get_ed(key);
        }
        const QByteArray result = fromSignalBuffer(buffer);
        if (buffer)
            signal_buffer_free(buffer);
        SIGNAL_UNREF(key);
        return result;
    }

    QByteArray storedIdentityFromWire(const QByteArray &wire, OmemoProtocol protocol) const
    {
        if (wire.isEmpty())
            return {};
        ec_public_key *key          = nullptr;
        const int      decodeResult = protocol == OmemoProtocol::Legacy
                 ? curve_decode_point(&key, reinterpret_cast<const uint8_t *>(wire.constData()),
                                      static_cast<size_t>(wire.size()), signalContext)
                 : curve_decode_point_ed(&key, reinterpret_cast<const uint8_t *>(wire.constData()),
                                         static_cast<size_t>(wire.size()), signalContext);
        if (decodeResult != SG_SUCCESS)
            return {};

        signal_buffer *buffer = nullptr;
        const int      result = ec_public_key_serialize(&buffer, key);
        SIGNAL_UNREF(key);
        if (result != SG_SUCCESS)
            return {};
        const QByteArray serialized = fromSignalBuffer(buffer);
        signal_buffer_free(buffer);
        return serialized;
    }

    QByteArray ownWireIdentity(OmemoProtocol protocol = OmemoProtocol::Omemo2) const
    {
        return data.ownDevice ? wireIdentityFromStored(data.ownDevice->publicIdentityKey, protocol) : QByteArray();
    }

    QByteArray canonicalIdentityFromWire(const QByteArray &wire, OmemoProtocol protocol) const
    {
        const auto stored = storedIdentityFromWire(wire, protocol);
        return wireIdentityFromStored(stored, OmemoProtocol::Omemo2);
    }

    EncryptionTrustLevel trustLevel(const QString &owner, const QByteArray &wireIdentity) const
    {
        if (owner.isEmpty() || wireIdentity.isEmpty())
            return EncryptionTrustLevel::Undecided;
        return trustStorage->trustLevel(OmemoEncryption::methodId(), Jid(owner).bare(), wireIdentity);
    }

    bool identityAccepted(const QString &owner, const QByteArray &wireIdentity) const
    {
        return acceptedTrust.testFlag(trustLevel(owner, wireIdentity));
    }

    uint32_t newDeviceId() const
    {
        uint32_t deviceId = 0;
        if (signal_protocol_key_helper_generate_registration_id(&deviceId, 1, signalContext) != SG_SUCCESS
            || deviceId > static_cast<uint32_t>(INT32_MAX))
            return 0;
        return deviceId;
    }

    bool createOwnIdentity(const QString &label, QString *error)
    {
        const auto deviceId = newDeviceId();
        if (!deviceId) {
            if (error)
                *error = QStringLiteral("Could not generate an OMEMO device id");
            return false;
        }

        ratchet_identity_key_pair *identity = nullptr;
        if (signal_protocol_key_helper_generate_identity_key_pair(&identity, signalContext) != SG_SUCCESS) {
            if (error)
                *error = QStringLiteral("Could not generate an OMEMO identity key");
            return false;
        }

        signal_buffer *publicBuffer  = nullptr;
        signal_buffer *privateBuffer = nullptr;
        const int pubResult = ec_public_key_serialize(&publicBuffer, ratchet_identity_key_pair_get_public(identity));
        const int privResult
            = ec_private_key_serialize(&privateBuffer, ratchet_identity_key_pair_get_private(identity));
        OmemoStorage::OwnDevice own;
        own.id                   = deviceId;
        own.label                = label;
        own.publicIdentityKey    = pubResult == SG_SUCCESS ? fromSignalBuffer(publicBuffer) : QByteArray();
        own.privateIdentityKey   = privResult == SG_SUCCESS ? fromSignalBuffer(privateBuffer) : QByteArray();
        own.latestSignedPreKeyId = 1;
        own.latestPreKeyId       = 1;
        own.registrationAttempts = {};
        signal_buffer_free(publicBuffer);
        signal_buffer_bzero_free(privateBuffer);
        SIGNAL_UNREF(identity);

        if (own.publicIdentityKey.isEmpty() || own.privateIdentityKey.isEmpty() || !setOwn(own)) {
            if (error)
                *error = QStringLiteral("Could not persist the OMEMO identity key");
            return false;
        }
        return true;
    }

    bool ensureSignedPreKey(QString *error)
    {
        if (!data.ownDevice)
            return false;
        const auto now = QDateTime::currentDateTimeUtc();
        const auto currentId = data.ownDevice->latestSignedPreKeyId;
        const auto current = data.signedPreKeyPairs.constFind(currentId);
        if (current != data.signedPreKeyPairs.cend()) {
            if (current->creationDate.isValid() && current->creationDate.addDays(SignedPreKeyRotationDays) > now)
                return true;
            // Do not change the selected key while a bundle IQ (or a retry) is in flight.
            for (const auto &publication : std::as_const(publications)) {
                if (publication.bundle)
                    return true;
            }
        }

        // Persist the new record before selecting it, never overwriting a live
        // key (including an orphan left by a failed metadata write).
        constexpr uint32_t maxId = INT32_MAX;
        uint32_t id = currentId;
        if (!data.signedPreKeyPairs.isEmpty() || data.ownDevice->registeredProtocols
            || data.ownDevice->registrationAttempts)
            id = id >= maxId ? 1 : id + 1;
        id = std::max<uint32_t>(1, std::min(id, maxId));
        const auto firstId = id;
        while (data.signedPreKeyPairs.contains(id)) {
            id = id >= maxId ? 1 : id + 1;
            if (id == firstId) {
                if (error)
                    *error = QStringLiteral("No free OMEMO signed pre-key id");
                return false;
            }
        }

        ratchet_identity_key_pair *identity = nullptr;
        int result = signal_protocol_identity_get_key_pair(store(OmemoProtocol::Omemo2).context, &identity);
        if (result != SG_SUCCESS) {
            if (error)
                *error = signalErrorString(QStringLiteral("load local identity"), result);
            return false;
        }

        session_signed_pre_key *signedPreKey = nullptr;
        result                               = signal_protocol_key_helper_generate_signed_pre_key(
            &signedPreKey, identity, id, static_cast<uint64_t>(QDateTime::currentMSecsSinceEpoch()), signalContext);
        SIGNAL_UNREF(identity);
        if (result != SG_SUCCESS) {
            if (error)
                *error = signalErrorString(QStringLiteral("generate signed pre-key"), result);
            return false;
        }

        signal_buffer *serialized = nullptr;
        result                    = session_signed_pre_key_serialize(&serialized, signedPreKey);
        SIGNAL_UNREF(signedPreKey);
        if (result != SG_SUCCESS || !serialized) {
            if (error)
                *error = signalErrorString(QStringLiteral("serialize signed pre-key"), result);
            return false;
        }
        OmemoStorage::SignedPreKeyPair pair { QDateTime::currentDateTimeUtc(), fromSignalBuffer(serialized), {} };
        signal_buffer_free(serialized);
        if (!storage->addSignedPreKeyPair(id, pair)) {
            if (error)
                *error = QStringLiteral("Could not persist the OMEMO signed pre-key");
            return false;
        }
        data.signedPreKeyPairs.insert(id, pair);
        auto own                 = *data.ownDevice;
        own.latestSignedPreKeyId = id;
        if (!setOwn(own)) {
            if (error)
                *error = QStringLiteral("Could not persist signed pre-key metadata");
            return false;
        }
        return true;
    }

    void retireObsoleteSignedPreKeys()
    {
        if (!data.ownDevice)
            return;
        const auto currentId = data.ownDevice->latestSignedPreKeyId;
        const auto advertised = data.ownDevice->registeredProtocols | data.ownDevice->registrationAttempts;
        bool replacementConfirmed = bool(advertised);
        for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
            if (advertised.testFlag(protocol)
                && publications.value(protocol).publishedSignedPreKeyId != currentId)
                replacementConfirmed = false;
        }

        const auto now = QDateTime::currentDateTimeUtc();
        const auto ids = data.signedPreKeyPairs.keys();
        for (const auto id : ids) {
            if (id == currentId)
                continue;
            auto pair = data.signedPreKeyPairs.value(id);
            if (!pair.retiredAt.isValid()) {
                if (!replacementConfirmed)
                    continue;
                pair.retiredAt = now;
                if (!storage->addSignedPreKeyPair(id, pair)) {
                    emit q->warning(QStringLiteral("Could not persist OMEMO signed pre-key retirement"));
                    continue;
                }
                data.signedPreKeyPairs.insert(id, pair);
            } else if (pair.retiredAt.addDays(SignedPreKeyRotationDays) <= now) {
                if (!storage->removeSignedPreKeyPair(id)) {
                    emit q->warning(QStringLiteral("Could not remove a retired OMEMO signed pre-key"));
                    continue;
                }
                data.signedPreKeyPairs.remove(id);
            }
        }
    }

    void maintainSignedPreKeys()
    {
        if (!pepConnected() || !ready)
            return;
        QString error;
        if (!ensureSignedPreKey(&error)) {
            emit q->warning(QStringLiteral("OMEMO signed pre-key rotation failed: %1").arg(error));
            return;
        }
        retireObsoleteSignedPreKeys();
        const auto id = data.ownDevice->latestSignedPreKeyId;
        // Also retry an earlier failed publication, even if rotation is no
        // longer due. Old private keys remain available until it succeeds.
        for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
            const auto publication = publications.value(protocol);
            if (!publication.bundle && !publication.setup
                && (!publication.bundlePublished || publication.publishedSignedPreKeyId != id))
                refreshPublishedBundle(protocol);
        }
    }

    bool ensurePreKeys(QString *error)
    {
        if (!data.ownDevice)
            return false;
        if (data.preKeyPairs.size() >= PreKeyTarget)
            return true;

        const uint32_t count = static_cast<uint32_t>(PreKeyTarget - data.preKeyPairs.size());
        uint32_t       start = std::max<uint32_t>(1, data.ownDevice->latestPreKeyId + 1);
        if (start > PRE_KEY_MEDIUM_MAX_VALUE || count > PRE_KEY_MEDIUM_MAX_VALUE - start + 1)
            start = 1;

        // Avoid overwriting a live local pre-key when IDs eventually wrap.
        while (data.preKeyPairs.contains(start) && start < PRE_KEY_MEDIUM_MAX_VALUE)
            ++start;

        signal_protocol_key_helper_pre_key_list_node *head = nullptr;
        int result = signal_protocol_key_helper_generate_pre_keys(&head, start, count, signalContext);
        if (result != SG_SUCCESS) {
            if (error)
                *error = signalErrorString(QStringLiteral("generate pre-keys"), result);
            return false;
        }

        QHash<uint32_t, QByteArray> generated;
        uint32_t                    last = start;
        for (auto node = head; node; node = signal_protocol_key_helper_key_list_next(node)) {
            auto           preKey     = signal_protocol_key_helper_key_list_element(node);
            signal_buffer *serialized = nullptr;
            if (session_pre_key_serialize(&serialized, preKey) != SG_SUCCESS || !serialized) {
                signal_protocol_key_helper_key_list_free(head);
                if (error)
                    *error = QStringLiteral("Could not serialize an OMEMO pre-key");
                return false;
            }
            const auto id = session_pre_key_get_id(preKey);
            generated.insert(id, fromSignalBuffer(serialized));
            signal_buffer_free(serialized);
            last = id;
        }
        signal_protocol_key_helper_key_list_free(head);

        if (generated.isEmpty() || !storage->addPreKeyPairs(generated)) {
            if (error)
                *error = QStringLiteral("Could not persist OMEMO pre-keys");
            return false;
        }
        for (auto it = generated.cbegin(); it != generated.cend(); ++it)
            data.preKeyPairs.insert(it.key(), it.value());
        auto own           = *data.ownDevice;
        own.latestPreKeyId = last;
        if (!setOwn(own)) {
            if (error)
                *error = QStringLiteral("Could not persist pre-key metadata");
            return false;
        }
        updateReady();
        return true;
    }

    bool ensureLocalKeyMaterial(const QString &deviceLabel, QString *error)
    {
        if (!data.ownDevice) {
            if (!createOwnIdentity(deviceLabel, error))
                return false;
        } else if (!deviceLabel.isNull() && data.ownDevice->label != deviceLabel) {
            auto own  = *data.ownDevice;
            own.label = deviceLabel;
            if (!setOwn(own)) {
                if (error)
                    *error = QStringLiteral("Could not persist the OMEMO device label");
                return false;
            }
        }
        return ensureSignedPreKey(error) && ensurePreKeys(error);
    }

    QByteArray publicKeyWire(const ec_public_key *key, OmemoProtocol protocol) const
    {
        if (!key)
            return {};
        signal_buffer *buffer = nullptr;
        if (protocol == OmemoProtocol::Legacy) {
            if (ec_public_key_serialize(&buffer, const_cast<ec_public_key *>(key)) != SG_SUCCESS)
                return {};
        } else {
            buffer = ec_public_key_get_mont(const_cast<ec_public_key *>(key));
        }
        const auto result = fromSignalBuffer(buffer);
        if (buffer)
            signal_buffer_free(buffer);
        return result;
    }

    std::optional<Bundle> ownBundle(OmemoProtocol protocol, QString *error) const
    {
        if (!data.ownDevice || data.signedPreKeyPairs.isEmpty() || data.preKeyPairs.isEmpty()) {
            if (error)
                *error = QStringLiteral("Local OMEMO key material is incomplete");
            return std::nullopt;
        }

        Bundle bundle;
        bundle.protocol       = protocol;
        bundle.identityKey    = ownWireIdentity(protocol);
        bundle.signedPreKeyId = data.ownDevice->latestSignedPreKeyId;

        const auto              signedData   = data.signedPreKeyPairs.value(bundle.signedPreKeyId).data;
        session_signed_pre_key *signedPreKey = nullptr;
        int                     result       = session_signed_pre_key_deserialize(&signedPreKey,
                                                                                  reinterpret_cast<const uint8_t *>(signedData.constData()),
                                                                                  static_cast<size_t>(signedData.size()), signalContext);
        if (result != SG_SUCCESS) {
            if (error)
                *error = signalErrorString(QStringLiteral("deserialize signed pre-key"), result);
            return std::nullopt;
        }
        const auto signedPair = session_signed_pre_key_get_key_pair(signedPreKey);
        bundle.signedPreKey   = signedPair ? publicKeyWire(ec_key_pair_get_public(signedPair), protocol) : QByteArray();
        if (protocol == OmemoProtocol::Legacy) {
            bundle.signedPreKeySignature = bytes(session_signed_pre_key_get_signature(signedPreKey),
                                                 session_signed_pre_key_get_signature_len(signedPreKey));
        } else {
            bundle.signedPreKeySignature = bytes(session_signed_pre_key_get_signature_omemo(signedPreKey),
                                                 session_signed_pre_key_get_signature_omemo_len(signedPreKey));
        }
        SIGNAL_UNREF(signedPreKey);

        QList<uint32_t> ids = data.preKeyPairs.keys();
        std::sort(ids.begin(), ids.end());
        for (const auto id : std::as_const(ids)) {
            const auto       record = data.preKeyPairs.value(id);
            session_pre_key *preKey = nullptr;
            result = session_pre_key_deserialize(&preKey, reinterpret_cast<const uint8_t *>(record.constData()),
                                                 static_cast<size_t>(record.size()), signalContext);
            if (result != SG_SUCCESS)
                continue;
            const auto pair = session_pre_key_get_key_pair(preKey);
            const auto wire = pair ? publicKeyWire(ec_key_pair_get_public(pair), protocol) : QByteArray();
            SIGNAL_UNREF(preKey);
            if (!wire.isEmpty())
                bundle.preKeys.append(qMakePair(id, wire));
        }

        const int expectedKeySize = protocol == OmemoProtocol::Legacy ? 33 : 32;
        if (bundle.identityKey.size() != expectedKeySize || bundle.signedPreKey.size() != expectedKeySize
            || bundle.signedPreKeySignature.size() != CURVE_SIGNATURE_LEN || bundle.preKeys.isEmpty()) {
            if (error)
                *error
                    = QStringLiteral("Local %1 OMEMO bundle contains invalid key material").arg(protocolName(protocol));
            return std::nullopt;
        }
        return bundle;
    }

    static std::optional<Bundle> parseBundle(const QDomElement &element, OmemoProtocol protocol, QString *error)
    {
        const auto ns = protocolNamespace(protocol);
        if (element.isNull() || localName(element) != QLatin1String("bundle") || element.namespaceURI() != ns) {
            if (error)
                *error = QStringLiteral("OMEMO PEP item is not a %1 bundle").arg(protocolName(protocol));
            return std::nullopt;
        }

        Bundle bundle;
        bundle.protocol = protocol;
        bool        ok  = false;
        QDomElement prekeys;
        const auto  malformed = [error, protocol]() -> std::optional<Bundle> {
            if (error)
                *error = QStringLiteral("%1 OMEMO bundle contains malformed key material").arg(protocolName(protocol));
            return std::nullopt;
        };
        const auto parseKey = [&ok](const QDomElement &keyElement, int expectedSize, QByteArray *key) {
            *key = base64Element(keyElement, &ok);
            return ok && key->size() == expectedSize;
        };
        if (protocol == OmemoProtocol::Legacy) {
            const auto spk  = directChildNS(element, QStringLiteral("signedPreKeyPublic"), ns);
            const auto spks = directChildNS(element, QStringLiteral("signedPreKeySignature"), ns);
            const auto ik   = directChildNS(element, QStringLiteral("identityKey"), ns);
            prekeys         = directChildNS(element, QStringLiteral("prekeys"), ns);
            if (spk.isNull() || spks.isNull() || ik.isNull() || prekeys.isNull()
                || !parsePositiveInt32(spk.attribute(QStringLiteral("signedPreKeyId")), &bundle.signedPreKeyId)) {
                if (error)
                    *error = QStringLiteral("Legacy OMEMO bundle is missing mandatory fields");
                return std::nullopt;
            }
            if (!parseKey(spk, 33, &bundle.signedPreKey)
                || !parseKey(spks, CURVE_SIGNATURE_LEN, &bundle.signedPreKeySignature)
                || !parseKey(ik, 33, &bundle.identityKey)) {
                return malformed();
            }
            for (const auto &pk : directChildrenNS(prekeys, QStringLiteral("preKeyPublic"), ns)) {
                uint32_t id = 0;
                if (!parsePositiveInt32(pk.attribute(QStringLiteral("preKeyId")), &id))
                    return malformed();
                QByteArray key;
                if (!parseKey(pk, 33, &key))
                    return malformed();
                bundle.preKeys.append(qMakePair(id, key));
            }
        } else {
            const auto spk  = directChildNS(element, QStringLiteral("spk"), ns);
            const auto spks = directChildNS(element, QStringLiteral("spks"), ns);
            const auto ik   = directChildNS(element, QStringLiteral("ik"), ns);
            prekeys         = directChildNS(element, QStringLiteral("prekeys"), ns);
            if (spk.isNull() || spks.isNull() || ik.isNull() || prekeys.isNull()
                || !parsePositiveInt32(spk.attribute(QStringLiteral("id")), &bundle.signedPreKeyId)) {
                if (error)
                    *error = QStringLiteral("OMEMO 2 bundle is missing mandatory fields");
                return std::nullopt;
            }
            if (!parseKey(spk, 32, &bundle.signedPreKey)
                || !parseKey(spks, CURVE_SIGNATURE_LEN, &bundle.signedPreKeySignature)
                || !parseKey(ik, 32, &bundle.identityKey)) {
                return malformed();
            }
            for (const auto &pk : directChildrenNS(prekeys, QStringLiteral("pk"), ns)) {
                uint32_t id = 0;
                if (!parsePositiveInt32(pk.attribute(QStringLiteral("id")), &id))
                    return malformed();
                QByteArray key;
                if (!parseKey(pk, 32, &key))
                    return malformed();
                bundle.preKeys.append(qMakePair(id, key));
            }
        }
        if (bundle.preKeys.isEmpty())
            return malformed();
        return bundle;
    }

    bool verifyDeviceLabel(const QByteArray &wireIdentity, const QString &label, const QByteArray &signature) const
    {
        if (label.isEmpty() || signature.size() != CURVE_SIGNATURE_LEN || wireIdentity.size() != 32)
            return false;
        ec_public_key *identity = nullptr;
        if (curve_decode_point_ed(&identity, reinterpret_cast<const uint8_t *>(wireIdentity.constData()),
                                  static_cast<size_t>(wireIdentity.size()), signalContext)
            != SG_SUCCESS) {
            return false;
        }
        const auto message = label.toUtf8();
        const int  result  = curve_verify_signature(
            identity, reinterpret_cast<const uint8_t *>(message.constData()), static_cast<size_t>(message.size()),
            reinterpret_cast<const uint8_t *>(signature.constData()), static_cast<size_t>(signature.size()));
        SIGNAL_UNREF(identity);
        return result == 1;
    }

    QByteArray signOwnLabel() const
    {
        if (!data.ownDevice || data.ownDevice->label.isEmpty())
            return {};
        ec_private_key *privateKey = nullptr;
        const auto      stored     = data.ownDevice->privateIdentityKey;
        if (curve_decode_private_point(&privateKey, reinterpret_cast<const uint8_t *>(stored.constData()),
                                       static_cast<size_t>(stored.size()), signalContext)
            != SG_SUCCESS) {
            return {};
        }
        signal_buffer *signature = nullptr;
        const auto     label     = data.ownDevice->label.toUtf8();
        const int      result    = curve_calculate_signature(signalContext, &signature, privateKey,
                                                             reinterpret_cast<const uint8_t *>(label.constData()),
                                                             static_cast<size_t>(label.size()));
        SIGNAL_UNREF(privateKey);
        if (result != SG_SUCCESS)
            return {};
        const auto output = fromSignalBuffer(signature);
        signal_buffer_free(signature);
        return output;
    }

    static bool protocolActive(const OmemoStorage::Device &device, OmemoProtocol protocol)
    {
        const auto it = device.protocols.constFind(protocol);
        return it != device.protocols.cend() && !it->removalFromDeviceListDate.isValid();
    }

    static bool deviceActive(const OmemoStorage::Device &device)
    {
        for (auto it = device.protocols.cbegin(); it != device.protocols.cend(); ++it) {
            if (!it->removalFromDeviceListDate.isValid())
                return true;
        }
        return false;
    }

    bool mergeDeviceList(const QString &owner, OmemoProtocol protocol, const QDomElement &devicesElement,
                         QString *error)
    {
        const auto ns       = protocolNamespace(protocol);
        const auto rootName = protocol == OmemoProtocol::Legacy ? QStringLiteral("list") : QStringLiteral("devices");
        if (devicesElement.isNull() || localName(devicesElement) != rootName || devicesElement.namespaceURI() != ns) {
            if (error)
                *error = QStringLiteral("%1 OMEMO device-list item has invalid XML").arg(protocolName(protocol));
            return false;
        }

        const QString bare = Jid(owner).bare();
        if (bare.isEmpty()) {
            if (error)
                *error = QStringLiteral("OMEMO device-list owner is invalid");
            return false;
        }
        auto           previous = data.devices.value(bare);
        auto           next     = previous;
        QSet<uint32_t> activeIds;

        for (const auto &deviceElement : directChildrenNS(devicesElement, QStringLiteral("device"), ns)) {
            uint32_t id = 0;
            if (!parsePositiveInt32(deviceElement.attribute(QStringLiteral("id")), &id) || activeIds.contains(id)) {
                if (error)
                    *error = QStringLiteral("OMEMO device list contains an invalid or duplicate id");
                return false;
            }
            activeIds.insert(id);
            auto device                     = previous.value(id);
            auto state                      = device.protocols.value(protocol);
            state.removalFromDeviceListDate = {};

            const QString label = deviceElement.attribute(QStringLiteral("label"));
            if (protocol == OmemoProtocol::Omemo2) {
                const auto signature
                    = QByteArray::fromBase64(deviceElement.attribute(QStringLiteral("labelsig")).toLatin1(),
                                             QByteArray::AbortOnBase64DecodingErrors);
                if (!label.isEmpty() && signature.size() == CURVE_SIGNATURE_LEN) {
                    if (state.label != label || state.labelSignature != signature) {
                        state.label          = label;
                        state.labelSignature = signature;
                        state.labelVerified  = false;
                    }
                } else {
                    state.label.clear();
                    state.labelSignature.clear();
                    state.labelVerified = false;
                }
            } else {
                // Legacy labels are unverified metadata and belong only to the
                // legacy wire-profile record.
                state.label          = label;
                state.labelSignature = {};
                state.labelVerified  = false;
            }
            device.protocols.insert(protocol, state);
            next.insert(id, device);
        }

        const auto     now        = QDateTime::currentDateTimeUtc();
        QSet<uint32_t> changedIds = activeIds;
        QSet<uint32_t> fullyRemovedIds;
        for (auto it = next.begin(); it != next.end(); ++it) {
            auto stateIt = it->protocols.find(protocol);
            if (stateIt == it->protocols.end() || activeIds.contains(it.key())
                || stateIt->removalFromDeviceListDate.isValid()) {
                continue;
            }
            const bool wasActive               = deviceActive(*it);
            stateIt->removalFromDeviceListDate = now;
            changedIds.insert(it.key());
            if (wasActive && !deviceActive(*it))
                fullyRemovedIds.insert(it.key());
        }
        for (auto it = next.cbegin(); it != next.cend(); ++it) {
            if (!storage->addDevice(bare, it.key(), it.value())) {
                if (error)
                    *error = QStringLiteral("Could not persist the OMEMO device list");
                return false;
            }
        }
        data.devices.insert(bare, next);
        fetchedDeviceLists.insert(fetchedListKey(bare, protocol));
        if (bare == client->jid().bare()) {
            QDomDocument snapshot;
            snapshot.appendChild(snapshot.importNode(devicesElement, true));
            ownDeviceLists.insert(protocol, snapshot);
        }
        for (const auto id : changedIds) {
            if (fullyRemovedIds.contains(id))
                emit q->deviceRemoved(Jid(bare), id);
            else
                emit q->deviceChanged(Jid(bare), id);
        }
        return true;
    }

    static QDomElement listedDevice(const QDomElement &list, uint32_t deviceId)
    {
        for (const auto &device : directChildrenNS(list, QStringLiteral("device"), list.namespaceURI())) {
            if (device.attribute(QStringLiteral("id")).toUInt() == deviceId)
                return device;
        }
        return {};
    }

    static QByteArray labelSignature(const QDomElement &device)
    {
        return QByteArray::fromBase64(device.attribute(QStringLiteral("labelsig")).toLatin1(),
                                      QByteArray::AbortOnBase64DecodingErrors);
    }

    bool ownDeviceMatches(OmemoProtocol protocol, const QDomElement &list) const
    {
        const auto device = listedDevice(list, data.ownDevice->id);
        const auto label  = device.attribute(QStringLiteral("label"));
        if (device.isNull() || label != data.ownDevice->label)
            return false;
        if (protocol == OmemoProtocol::Legacy)
            return true;
        return label.isEmpty() ? !device.hasAttribute(QStringLiteral("labelsig"))
                               : verifyDeviceLabel(ownWireIdentity(), label, labelSignature(device));
    }

    QDomDocument makeDeviceListDocument(OmemoProtocol protocol, const QDomElement &snapshot,
                                        std::optional<uint32_t> excludedDeviceId, QString *error) const
    {
        const bool updateOwn = !ownDeviceMatches(protocol, snapshot);
        if (!updateOwn && (!excludedDeviceId || listedDevice(snapshot, *excludedDeviceId).isNull()))
            return {};

        QDomDocument document;
        auto         list = document.importNode(snapshot, true).toElement();
        document.appendChild(list);
        if (excludedDeviceId)
            list.removeChild(listedDevice(list, *excludedDeviceId));
        if (updateOwn) {
            auto own = listedDevice(list, data.ownDevice->id);
            if (own.isNull()) {
                own = document.createElementNS(protocolNamespace(protocol), QStringLiteral("device"));
                own.setAttribute(QStringLiteral("id"), QString::number(data.ownDevice->id));
                list.appendChild(own);
            }
            own.removeAttribute(QStringLiteral("label"));
            own.removeAttribute(QStringLiteral("labelsig"));
            const auto label = data.ownDevice->label;
            if (!label.isEmpty()) {
                own.setAttribute(QStringLiteral("label"), label);
                if (protocol == OmemoProtocol::Omemo2) {
                    const auto signature = signOwnLabel();
                    if (signature.size() != CURVE_SIGNATURE_LEN) {
                        *error = QStringLiteral("Could not sign the local OMEMO device label");
                        return {};
                    }
                    own.setAttribute(QStringLiteral("labelsig"), QString::fromLatin1(signature.toBase64()));
                }
            }
        }
        return document;
    }

    QDomDocument makeBundleDocument(OmemoProtocol protocol, QString *error) const
    {
        QDomDocument document;
        const auto   bundleValue = ownBundle(protocol, error);
        if (!bundleValue)
            return document;
        const auto &value  = *bundleValue;
        const auto  ns     = protocolNamespace(protocol);
        auto        bundle = document.createElementNS(ns, QStringLiteral("bundle"));
        document.appendChild(bundle);

        if (protocol == OmemoProtocol::Legacy) {
            auto spk = appendBase64(document, bundle, QStringLiteral("signedPreKeyPublic"), value.signedPreKey, ns);
            spk.setAttribute(QStringLiteral("signedPreKeyId"), QString::number(value.signedPreKeyId));
            appendBase64(document, bundle, QStringLiteral("signedPreKeySignature"), value.signedPreKeySignature, ns);
            appendBase64(document, bundle, QStringLiteral("identityKey"), value.identityKey, ns);
            auto prekeys = document.createElementNS(ns, QStringLiteral("prekeys"));
            bundle.appendChild(prekeys);
            for (const auto &entry : value.preKeys) {
                auto pk = appendBase64(document, prekeys, QStringLiteral("preKeyPublic"), entry.second, ns);
                pk.setAttribute(QStringLiteral("preKeyId"), QString::number(entry.first));
            }
        } else {
            auto spk = appendBase64(document, bundle, QStringLiteral("spk"), value.signedPreKey, ns);
            spk.setAttribute(QStringLiteral("id"), QString::number(value.signedPreKeyId));
            appendBase64(document, bundle, QStringLiteral("spks"), value.signedPreKeySignature, ns);
            appendBase64(document, bundle, QStringLiteral("ik"), value.identityKey, ns);
            auto prekeys = document.createElementNS(ns, QStringLiteral("prekeys"));
            bundle.appendChild(prekeys);
            for (const auto &entry : value.preKeys) {
                auto pk = appendBase64(document, prekeys, QStringLiteral("pk"), entry.second, ns);
                pk.setAttribute(QStringLiteral("id"), QString::number(entry.first));
            }
        }
        return document;
    }

    bool hasSession(const QString &owner, uint32_t id, OmemoProtocol protocol) const
    {
        const auto device = data.devices.value(Jid(owner).bare()).value(id);
        return !device.protocols.value(protocol).session.isEmpty();
    }

    int buildSession(const QString &owner, uint32_t id, OmemoProtocol protocol, const Bundle &bundle, QString *error)
    {
        const QString bare = Jid(owner).bare();
        if (bare.isEmpty() || id == 0 || id > static_cast<uint32_t>(INT32_MAX) || bundle.protocol != protocol)
            return SG_ERR_INVAL;

        const auto storedIdentity    = storedIdentityFromWire(bundle.identityKey, protocol);
        const auto canonicalIdentity = wireIdentityFromStored(storedIdentity, OmemoProtocol::Omemo2);
        if (storedIdentity.isEmpty() || canonicalIdentity.isEmpty()) {
            if (error)
                *error = QStringLiteral("Remote OMEMO identity key could not be decoded");
            return SG_ERR_INVALID_KEY;
        }
        auto device = data.devices.value(bare).value(id);
        auto state  = device.protocols.value(protocol);
        if (!state.keyId.isEmpty() && state.keyId != storedIdentity) {
            if (error)
                *error = QStringLiteral("Remote %1 OMEMO identity key changed").arg(protocolName(protocol));
            return SG_ERR_UNTRUSTED_IDENTITY;
        }
        state.keyId = storedIdentity;
        if (protocol == OmemoProtocol::Omemo2 && !state.label.isEmpty() && !state.labelSignature.isEmpty())
            state.labelVerified = verifyDeviceLabel(bundle.identityKey, state.label, state.labelSignature);
        device.protocols.insert(protocol, state);
        if (!setDevice(bare, id, device)) {
            if (error)
                *error = QStringLiteral("Could not persist the remote OMEMO identity");
            return SG_ERR_UNKNOWN;
        }

        if (!identityAccepted(bare, canonicalIdentity)) {
            if (error)
                *error = QStringLiteral("Remote OMEMO identity is not trusted by policy");
            return SG_ERR_UNTRUSTED_IDENTITY;
        }

        ec_public_key *identity     = nullptr;
        ec_public_key *signedPreKey = nullptr;
        ec_public_key *preKey       = nullptr;
        int            result       = SG_SUCCESS;
        if (protocol == OmemoProtocol::Legacy) {
            result = curve_decode_point(&identity, reinterpret_cast<const uint8_t *>(bundle.identityKey.constData()),
                                        static_cast<size_t>(bundle.identityKey.size()), signalContext);
            if (result == SG_SUCCESS)
                result = curve_decode_point(&signedPreKey,
                                            reinterpret_cast<const uint8_t *>(bundle.signedPreKey.constData()),
                                            static_cast<size_t>(bundle.signedPreKey.size()), signalContext);
        } else {
            result = curve_decode_point_ed(&identity, reinterpret_cast<const uint8_t *>(bundle.identityKey.constData()),
                                           static_cast<size_t>(bundle.identityKey.size()), signalContext);
            if (result == SG_SUCCESS)
                result = curve_decode_point_mont(&signedPreKey,
                                                 reinterpret_cast<const uint8_t *>(bundle.signedPreKey.constData()),
                                                 static_cast<size_t>(bundle.signedPreKey.size()), signalContext);
        }

        const auto chosen
            = bundle.preKeys.at(static_cast<int>(randomIndex(static_cast<uint32_t>(bundle.preKeys.size()))));
        if (result == SG_SUCCESS) {
            result = protocol == OmemoProtocol::Legacy
                ? curve_decode_point(&preKey, reinterpret_cast<const uint8_t *>(chosen.second.constData()),
                                     static_cast<size_t>(chosen.second.size()), signalContext)
                : curve_decode_point_mont(&preKey, reinterpret_cast<const uint8_t *>(chosen.second.constData()),
                                          static_cast<size_t>(chosen.second.size()), signalContext);
        }

        session_pre_key_bundle *signalBundle = nullptr;
        if (result == SG_SUCCESS) {
            result = session_pre_key_bundle_create(
                &signalBundle, id, 0, chosen.first, preKey, bundle.signedPreKeyId, signedPreKey,
                reinterpret_cast<const uint8_t *>(bundle.signedPreKeySignature.constData()),
                static_cast<size_t>(bundle.signedPreKeySignature.size()), identity);
        }
        SIGNAL_UNREF(identity);
        SIGNAL_UNREF(signedPreKey);
        SIGNAL_UNREF(preKey);
        if (result != SG_SUCCESS) {
            if (error)
                *error = signalErrorString(QStringLiteral("create remote pre-key bundle"), result);
            return result;
        }

        const auto       name    = bare.toUtf8();
        auto             address = signalAddress(name, id);
        session_builder *builder = nullptr;
        result                   = session_builder_create(&builder, store(protocol).context, &address, signalContext);
        if (result == SG_SUCCESS) {
            if (protocol == OmemoProtocol::Omemo2)
                session_builder_set_version(builder, CIPHERTEXT_OMEMO_VERSION);
            result = session_builder_process_pre_key_bundle(builder, signalBundle);
        }
        session_builder_free(builder);
        SIGNAL_UNREF(signalBundle);
        if (result != SG_SUCCESS && error)
            *error = signalErrorString(QStringLiteral("build %1 OMEMO session").arg(protocolName(protocol)), result);
        return result;
    }

    int encryptKey(const QString &owner, uint32_t id, OmemoProtocol protocol, const QByteArray &keyMaterial,
                   EncryptedKey *result, QString *error, QList<OmemoBatchStorage::Update> *pending = nullptr)
    {
        QScopedValueRollback<QList<OmemoBatchStorage::Update> *> scope(store(protocol).pending, pending);
        const auto      bare    = Jid(owner).bare();
        const auto      name    = bare.toUtf8();
        auto            address = signalAddress(name, id);
        session_cipher *cipher  = nullptr;
        int             code    = session_cipher_create(&cipher, store(protocol).context, &address, signalContext);
        if (code == SG_SUCCESS) {
            if (protocol == OmemoProtocol::Omemo2)
                session_cipher_set_version(cipher, CIPHERTEXT_OMEMO_VERSION);
            ciphertext_message *message = nullptr;
            code = session_cipher_encrypt(cipher, reinterpret_cast<const uint8_t *>(keyMaterial.constData()),
                                          static_cast<size_t>(keyMaterial.size()), &message);
            if (code == SG_SUCCESS && message) {
                if (result) {
                    result->owner       = bare;
                    result->deviceId    = id;
                    result->keyExchange = ciphertext_message_get_type(message) == CIPHERTEXT_PREKEY_TYPE;
                    result->data        = fromSignalBuffer(ciphertext_message_get_serialized(message));
                }
                SIGNAL_UNREF(message);
            }
        }
        session_cipher_free(cipher);
        if (code != SG_SUCCESS && error)
            *error
                = signalErrorString(QStringLiteral("encrypt %1 OMEMO content key").arg(protocolName(protocol)), code);
        return code;
    }

    int decryptKey(const QString &owner, uint32_t id, OmemoProtocol protocol, bool keyExchange,
                   const QByteArray &ciphertext, QByteArray *plaintext, uint32_t *messageCounter,
                   QByteArray *ratchetKey, QString *error, bool *recoverySuggested)
    {
        *recoverySuggested = false;
        const auto      bare    = Jid(owner).bare();
        const auto      name    = bare.toUtf8();
        auto            address = signalAddress(name, id);
        session_cipher *cipher  = nullptr;
        int             code    = session_cipher_create(&cipher, store(protocol).context, &address, signalContext);
        signal_buffer  *plain   = nullptr;
        if (messageCounter)
            *messageCounter = 0;
        if (ratchetKey)
            ratchetKey->clear();
        if (code == SG_SUCCESS) {
            if (protocol == OmemoProtocol::Omemo2)
                session_cipher_set_version(cipher, CIPHERTEXT_OMEMO_VERSION);
            if (keyExchange) {
                pre_key_signal_message *message = nullptr;
                if (protocol == OmemoProtocol::Omemo2) {
                    code = pre_key_signal_message_deserialize_omemo(
                        &message, reinterpret_cast<const uint8_t *>(ciphertext.constData()),
                        static_cast<size_t>(ciphertext.size()), data.ownDevice ? data.ownDevice->id : 0, signalContext);
                } else {
                    code = pre_key_signal_message_deserialize(&message,
                                                              reinterpret_cast<const uint8_t *>(ciphertext.constData()),
                                                              static_cast<size_t>(ciphertext.size()), signalContext);
                }
                if (code == SG_SUCCESS && message) {
                    const auto inner = pre_key_signal_message_get_signal_message(message);
                    if (inner) {
                        if (messageCounter)
                            *messageCounter = signal_message_get_counter(inner);
                        if (ratchetKey && signal_message_get_sender_ratchet_key(inner)) {
                            signal_buffer *serializedRatchet = nullptr;
                            if (ec_public_key_serialize(&serializedRatchet,
                                                        signal_message_get_sender_ratchet_key(inner))
                                == SG_SUCCESS) {
                                *ratchetKey = fromSignalBuffer(serializedRatchet);
                            }
                            if (serializedRatchet)
                                signal_buffer_free(serializedRatchet);
                        }
                    }
                    code = session_cipher_decrypt_pre_key_signal_message(cipher, message, nullptr, &plain);
                    *recoverySuggested = code == SG_ERR_INVALID_MAC || code == SG_ERR_INVALID_MESSAGE;
                }
                SIGNAL_UNREF(message);
            } else {
                signal_message *message = nullptr;
                if (protocol == OmemoProtocol::Omemo2) {
                    code = signal_message_deserialize_omemo(&message,
                                                            reinterpret_cast<const uint8_t *>(ciphertext.constData()),
                                                            static_cast<size_t>(ciphertext.size()), signalContext);
                } else {
                    code = signal_message_deserialize(&message,
                                                      reinterpret_cast<const uint8_t *>(ciphertext.constData()),
                                                      static_cast<size_t>(ciphertext.size()), signalContext);
                }
                if (code == SG_SUCCESS && message) {
                    if (messageCounter)
                        *messageCounter = signal_message_get_counter(message);
                    if (ratchetKey && signal_message_get_sender_ratchet_key(message)) {
                        signal_buffer *serializedRatchet = nullptr;
                        if (ec_public_key_serialize(&serializedRatchet, signal_message_get_sender_ratchet_key(message))
                            == SG_SUCCESS) {
                            *ratchetKey = fromSignalBuffer(serializedRatchet);
                        }
                        if (serializedRatchet)
                            signal_buffer_free(serializedRatchet);
                    }
                    code = session_cipher_decrypt_signal_message(cipher, message, nullptr, &plain);
                    *recoverySuggested = code == SG_ERR_INVALID_MAC || code == SG_ERR_INVALID_MESSAGE;
                }
                SIGNAL_UNREF(message);
            }
        }
        session_cipher_free(cipher);
        if (code == SG_SUCCESS && plaintext)
            *plaintext = fromSignalBuffer(plain);
        if (plain)
            signal_buffer_bzero_free(plain);
        if (code != SG_SUCCESS && error)
            *error
                = signalErrorString(QStringLiteral("decrypt %1 OMEMO content key").arg(protocolName(protocol)), code);
        return code;
    }

    bool encryptPayload(const QByteArray &plaintext, QByteArray *contentKeyAndMac, QByteArray *ciphertext,
                        QString *error) const
    {
        const auto contentKey = randomBytes(32);
        const auto material   = payloadMaterial(contentKey);
        if (!material) {
            if (error)
                *error = QStringLiteral("Could not derive OMEMO payload keys");
            return false;
        }
        const auto encrypted = qcaAesCbc(true, material->encryptionKey, material->iv, plaintext);
        if (encrypted.isEmpty()) {
            if (error)
                *error = QStringLiteral("QCA AES-256-CBC encryption failed");
            return false;
        }
        const auto mac = qcaHmacSha256(material->authenticationKey, encrypted).left(16);
        if (mac.size() != 16) {
            if (error)
                *error = QStringLiteral("QCA HMAC-SHA256 calculation failed");
            return false;
        }
        if (contentKeyAndMac)
            *contentKeyAndMac = contentKey + mac;
        if (ciphertext)
            *ciphertext = encrypted;
        return true;
    }

    bool decryptPayload(const QByteArray &contentKeyAndMac, const QByteArray &ciphertext, QByteArray *plaintext,
                        QString *error) const
    {
        if (contentKeyAndMac.size() != 48) {
            if (error)
                *error = QStringLiteral("OMEMO content key has an invalid size");
            return false;
        }
        const auto material = payloadMaterial(contentKeyAndMac.left(32));
        if (!material)
            return false;
        const auto expected = qcaHmacSha256(material->authenticationKey, ciphertext).left(16);
        if (!constantEqual(expected, contentKeyAndMac.mid(32, 16))) {
            if (error)
                *error = QStringLiteral("OMEMO payload authentication failed");
            return false;
        }
        const auto plain = qcaAesCbc(false, material->encryptionKey, material->iv, ciphertext);
        if (plain.isNull()) {
            if (error)
                *error = QStringLiteral("QCA AES-256-CBC decryption failed");
            return false;
        }
        if (plaintext)
            *plaintext = plain;
        return true;
    }

    OmemoProtocols knownProtocolsFor(const QString &owner) const
    {
        OmemoProtocols result;
        const auto     bare    = Jid(owner).bare();
        const auto     devices = data.devices.value(bare);
        for (auto it = devices.cbegin(); it != devices.cend(); ++it) {
            if (supportedProtocols.testFlag(OmemoProtocol::Omemo2)
                && protocolActive(it.value(), OmemoProtocol::Omemo2)) {
                result |= OmemoProtocol::Omemo2;
            }
            if (supportedProtocols.testFlag(OmemoProtocol::Legacy)
                && protocolActive(it.value(), OmemoProtocol::Legacy)) {
                result |= OmemoProtocol::Legacy;
            }
        }
        return result;
    }

    OmemoProtocols advertisedProtocols(const Jid &fullJid) const
    {
        OmemoProtocols result;
        if (!client || !fullJid.isValid() || fullJid.resource().isEmpty())
            return result;
        const auto features = client->capsManager()->features(fullJid);
        if (features.test(QLatin1String(OmemoNs))
            || features.test(protocolDevicesNode(OmemoProtocol::Omemo2) + QStringLiteral("+notify")))
            result |= OmemoProtocol::Omemo2;
        if (features.test(protocolDevicesNode(OmemoProtocol::Legacy) + QStringLiteral("+notify")))
            result |= OmemoProtocol::Legacy;
        return result;
    }

    static std::optional<OmemoProtocol> preferredProtocol(OmemoProtocols protocols)
    {
        if (protocols.testFlag(OmemoProtocol::Omemo2))
            return OmemoProtocol::Omemo2;
        if (protocols.testFlag(OmemoProtocol::Legacy))
            return OmemoProtocol::Legacy;
        return std::nullopt;
    }

    QList<QPair<QString, uint32_t>> activeDevicesFor(const QString &owner, OmemoProtocol protocol) const
    {
        QList<QPair<QString, uint32_t>> result;
        const auto                      bare    = Jid(owner).bare();
        const auto                      devices = data.devices.value(bare);
        for (auto it = devices.cbegin(); it != devices.cend(); ++it) {
            if (!protocolActive(it.value(), protocol))
                continue;

            // An explicitly distrusted device is not a recipient. Keep
            // unknown/undecided devices in the target set so fetching their
            // bundle can surface the identity to the application's trust UI.
            const auto state = it->protocols.value(protocol);
            const auto wire  = wireIdentityFromStored(state.keyId, OmemoProtocol::Omemo2);
            if (!wire.isEmpty() && trustLevel(bare, wire) == EncryptionTrustLevel::Distrusted)
                continue;

            result.append(qMakePair(bare, it.key()));
        }
        if (data.ownDevice && bare == client->jid().bare() && !result.contains(qMakePair(bare, data.ownDevice->id)))
            result.append(qMakePair(bare, data.ownDevice->id));
        return result;
    }

    void runProfileJobs(EncryptionJob *job, const std::function<EncryptionJob *(OmemoProtocol)> &start)
    {
        struct Result {
            int                  pending = 0;
            EncryptionJob::Error error   = EncryptionJob::Error::None;
            QStringList          succeeded;
            QVariantMap          errors;
        };
        const auto           result = std::make_shared<Result>();
        QList<OmemoProtocol> protocols;
        for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
            if (supportedProtocols.testFlag(protocol))
                protocols.append(protocol);
        }
        result->pending = protocols.size();
        if (protocols.isEmpty()) {
            job->fail(EncryptionJob::Error::Unsupported, QStringLiteral("No OMEMO wire profile is available"));
            return;
        }
        const QPointer<EncryptionJob> guarded(job);
        for (const auto protocol : protocols) {
            auto      *child = start(protocol);
            const auto done  = [guarded, child, protocol, result]() {
                const auto name = protocolName(protocol);
                if (child->success()) {
                    result->succeeded.append(name);
                } else {
                    if (result->error == EncryptionJob::Error::None)
                        result->error = child->error();
                    result->errors.insert(name, child->errorString());
                }
                child->deleteLater();
                if (--result->pending || !guarded)
                    return;
                EncryptionMetadata metadata;
                metadata.details.insert(QStringLiteral("successfulProfiles"), result->succeeded);
                metadata.details.insert(QStringLiteral("profileErrors"), result->errors);
                if (result->errors.isEmpty()) {
                    guarded->complete(QByteArray(), metadata);
                } else {
                    QStringList messages;
                    for (auto it = result->errors.cbegin(); it != result->errors.cend(); ++it)
                        messages.append(it.key() + QStringLiteral(": ") + it.value().toString());
                    guarded->fail(result->error, messages.join(QStringLiteral("; ")), metadata);
                }
            };
            if (child->isFinished())
                done();
            else
                QObject::connect(child, &EncryptionJob::finished, q, done);
        }
    }

    bool ownerConfigurationAdvertised() const
    {
        return pepFeature("config-node") || pepFeature("config-node-max") || pepFeature("multi-items")
            || pepFeature("create-and-configure");
    }

    PubSubOptions optionsFor(OmemoProtocol protocol, bool bundle = false) const
    {
        PubSubOptions options;
        if (protocol == OmemoProtocol::Omemo2 || pepFeature("publish-options") || ownerConfigurationAdvertised())
            options.insert(QStringLiteral("pubsub#access_model"), { QStringLiteral("open") });
        if (bundle && protocol == OmemoProtocol::Omemo2)
            options.insert(QStringLiteral("pubsub#max_items"), { QStringLiteral("max") });
        return options;
    }

    static bool pubSubError(const Task *task, const char *condition)
    {
        const auto &element = task->error().appSpec;
        return element.namespaceURI() == QLatin1String("http://jabber.org/protocol/pubsub#errors")
            && localName(element) == QLatin1String(condition);
    }

    static JobError pepTaskError(const Task *task)
    {
        if (task->success())
            return JobError::None;
        if (task->error().condition == StanzaCondition::FeatureNotImplemented || pubSubError(task, "unsupported")
            || pubSubError(task, "unsupported-access-model"))
            return JobError::Unsupported;
        return JobError::NetworkError;
    }

    void ensureNodeOptions(const QString &node, const PubSubOptions &options, bool createIfMissing,
                           const PepResult &done)
    {
        if (options.isEmpty() || configuredNodes.contains(node)) {
            done(JobError::None, {});
            return;
        }
        const auto service    = client->jid().bare();
        auto      *read       = client->pubSubManager()->nodeConfig(service, node);
        const auto configured = [this, node, done](Task *task, bool current) {
            if (!current) {
                done(JobError::Cancelled, QStringLiteral("OMEMO PEP operation cancelled"));
                return;
            }
            if (task->success())
                configuredNodes.insert(node);
            const auto error = task->error().condition == StanzaCondition::NotAcceptable ? JobError::Unsupported
                                                                                         : pepTaskError(task);
            done(error, task->statusString());
        };
        runPepTask(read, [this, read, service, node, options, createIfMissing, configured, done](bool current) {
            if (!current) {
                done(JobError::Cancelled, QStringLiteral("OMEMO PEP operation cancelled"));
                return;
            }
            const auto error = pepTaskError(read);
            if (!read->success()) {
                if (createIfMissing
                    && (read->error().condition == StanzaCondition::ItemNotFound
                        || (error == JobError::Unsupported && pepFeature("create-and-configure")))) {
                    auto *create = client->pubSubManager()->createNode(service, node, options);
                    runPepTask(create, [this, create, node, options, configured, done](bool active) {
                        if (active && create->success() && !pepFeature("create-and-configure"))
                            ensureNodeOptions(node, options, false, done);
                        else
                            configured(create, active);
                    });
                } else {
                    done(error, read->statusString());
                }
                return;
            }
            const auto    existing = read->options();
            PubSubOptions changes;
            for (auto it = options.cbegin(); it != options.cend(); ++it) {
                if (!existing.contains(it.key())) {
                    done(JobError::Unsupported, QStringLiteral("The PEP node does not expose %1").arg(it.key()));
                    return;
                }
                if (existing.value(it.key()) != it.value())
                    changes.insert(it.key(), it.value());
            }
            if (changes.isEmpty()) {
                configuredNodes.insert(node);
                done(JobError::None, {});
                return;
            }
            auto *write = client->pubSubManager()->configureNode(service, node, changes);
            runPepTask(write, [write, configured](bool active) { configured(write, active); });
        });
    }

    void publishPepItem(OmemoProtocol protocol, const QString &node, const QString &itemId,
                        const PubSubOptions &options, const std::function<QDomDocument(QString *)> &makeDocument,
                        const PepResult &done)
    {
        const auto send = [this, protocol, node, itemId, makeDocument,
                           done](const PubSubOptions                            &preconditions,
                                 const std::function<void(PubSubPublishTask *)> &reply) {
            if (!serverSupportsPublication(protocol)) {
                done(JobError::Unsupported, QStringLiteral("The account's PEP service cannot publish this profile"));
                return;
            }
            QString    error;
            const auto document = makeDocument(&error);
            if (document.documentElement().isNull()) {
                done(error.isEmpty() ? JobError::None : JobError::CryptoError, error);
                return;
            }
            auto *task = client->pubSubManager()->publish(
                client->jid().bare(), node, PubSubItem(itemId, document.documentElement()), preconditions);
            runPepTask(task, [task, reply, done](bool current) {
                if (current)
                    reply(task);
                else
                    done(JobError::Cancelled, QStringLiteral("OMEMO PEP operation cancelled"));
            });
        };
        const auto finish = [this, node, done](PubSubPublishTask *task) {
            if (pubSubError(task, "precondition-not-met"))
                configuredNodes.remove(node);
            const auto error = pepTaskError(task);
            done(error, error == JobError::None
                            ? QString()
                            : QStringLiteral("PEP publication of %1 failed: %2").arg(node, task->statusString()));
        };
        if (options.isEmpty()) {
            send({}, finish);
            return;
        }

        const auto configureThenPublish = [this, protocol, node, options, send, finish, done](bool keepPreconditions) {
            ensureNodeOptions(
                node, options, true,
                [protocol, options, keepPreconditions, send, finish, done](JobError error, const QString &text) {
                    if (error == JobError::None)
                        send(keepPreconditions ? options : PubSubOptions(), finish);
                    else if (error == JobError::Unsupported && protocol == OmemoProtocol::Legacy)
                        send({}, finish);
                    else
                        done(error, text);
                });
        };
        if (accountDiscovered() && !pepFeature("publish-options") && ownerConfigurationAdvertised()) {
            configureThenPublish(false);
            return;
        }

        send(options, [this, protocol, node, configureThenPublish, send, finish](PubSubPublishTask *task) {
            if (task->success()) {
                configuredNodes.insert(node);
                finish(task);
                return;
            }
            const bool  unmetPrecondition = pubSubError(task, "precondition-not-met");
            const auto &error             = task->error();
            const bool  missingNode       = error.condition == StanzaCondition::ItemNotFound;
            const bool  optionsRejected   = pubSubError(task, "unsupported-access-model")
                || (pubSubError(task, "unsupported")
                    && error.appSpec.attribute(QStringLiteral("feature")) == QLatin1String("publish-options"))
                || (error.condition == StanzaCondition::FeatureNotImplemented && error.appSpec.isNull());
            if (unmetPrecondition || missingNode || optionsRejected) {
                configuredNodes.remove(node);
                if (!accountDiscovered() || ownerConfigurationAdvertised() || unmetPrecondition) {
                    configureThenPublish(unmetPrecondition || (missingNode && pepFeature("publish-options")));
                    return;
                }
                if (protocol == OmemoProtocol::Legacy && optionsRejected) {
                    send({}, finish);
                    return;
                }
            }
            finish(task);
        });
    }

    QDomDocument emptyDeviceList(OmemoProtocol protocol) const
    {
        QDomDocument document;
        const auto   rootName = protocol == OmemoProtocol::Legacy ? QStringLiteral("list") : QStringLiteral("devices");
        document.appendChild(document.createElementNS(protocolNamespace(protocol), rootName));
        return document;
    }

    void fetchDeviceList(const QString &owner, OmemoProtocol protocol, const DeviceListCallback &callback)
    {
        if (!pepConnected()) {
            callback(false, QStringLiteral("Disconnected"));
            return;
        }
        const auto key = fetchedListKey(Jid(owner).bare(), protocol);
        if (const auto pending = pendingDeviceLists.value(key)) {
            pending->callbacks.append(callback);
            return;
        }
        const auto request = std::make_shared<DeviceListRequest>();
        request->callbacks.append(callback);
        pendingDeviceLists.insert(key, request);
        // Both profiles publish one logical list. Fetch the latest item even
        // when an older client used an item id other than "current".
        auto task     = client->pubSubManager()->items(Jid(owner).bare(), protocolDevicesNode(protocol), {}, 1);
        request->task = task;
        runPepTask(task, [this, task, owner, protocol, key, request](bool current) {
            const auto finish = [this, key, request](bool ok, const QString &error) {
                if (pendingDeviceLists.value(key) == request)
                    pendingDeviceLists.remove(key);
                const auto callbacks = std::exchange(request->callbacks, {});
                for (const auto &done : callbacks)
                    done(ok, error);
            };
            if (!current || pendingDeviceLists.value(key) != request) {
                finish(false, QStringLiteral("Device list request invalidated"));
                return;
            }
            if (!task->success()) {
                if (task->error().condition == Stanza::Error::ErrorCond::ItemNotFound) {
                    auto       empty = emptyDeviceList(protocol);
                    QString    mergeError;
                    const bool ok = mergeDeviceList(owner, protocol, empty.documentElement(), &mergeError);
                    finish(ok, mergeError);
                    return;
                }
                finish(false,
                       task->statusString().isEmpty()
                           ? QStringLiteral("Could not fetch %1 OMEMO device list").arg(protocolName(protocol))
                           : task->statusString());
                return;
            }
            const auto items = task->items();
            if (items.size() > 1) {
                finish(false, QStringLiteral("The PEP service returned multiple OMEMO device-list items"));
                return;
            }
            const auto empty   = items.isEmpty() ? emptyDeviceList(protocol) : QDomDocument();
            const auto payload = items.isEmpty() ? empty.documentElement() : items.constFirst().payload();
            QString    mergeError;
            const bool ok = mergeDeviceList(owner, protocol, payload, &mergeError);
            finish(ok, mergeError);
        });
    }

    void acceptDeviceListEvent(const QString &owner, OmemoProtocol protocol, const QDomElement &payload)
    {
        QString error;
        if (!mergeDeviceList(owner, protocol, payload, &error)) {
            emit q->warning(error);
            return;
        }
        // The authoritative event also satisfies callers waiting for the GET.
        // Cancel that Task so a late result cannot apply an older snapshot.
        if (const auto request = pendingDeviceLists.take(fetchedListKey(owner, protocol))) {
            pepTasks.remove(request->task);
            request->task->safeDelete();
            const auto callbacks = std::exchange(request->callbacks, {});
            for (const auto &done : callbacks)
                done(true, {});
        }
        if (owner != client->jid().bare() || !data.ownDevice || !data.ownDevice->registeredProtocols.testFlag(protocol)
            || !serverSupportsPublication(protocol)
            || ownDeviceMatches(protocol, ownDeviceLists.value(protocol).documentElement()))
            return;

        auto &publication         = publications[protocol];
        publication.listPublished = false;
        if (publication.bundlePublished && !publication.setup && !publication.devices) {
            auto *job = q->publishOwnDevice(protocol);
            onJobFinished(job, q, [this, job, protocol]() {
                job->deleteLater();
                if (!job->success() && job->error() != JobError::Cancelled)
                    emit q->warning(QStringLiteral("%1 OMEMO device reannouncement failed: %2")
                                        .arg(protocolName(protocol), job->errorString()));
            });
        }
        updateProfileStates();
    }

    void ensureOwnDeviceList(OmemoProtocol protocol, const DeviceListCallback &callback)
    {
        const auto owner = client->jid().bare();
        if (fetchedDeviceLists.contains(fetchedListKey(owner, protocol))) {
            callback(true, {});
            return;
        }
        fetchDeviceList(owner, protocol, callback);
    }

    static QString missingBundle(OmemoProtocol protocol, uint32_t id)
    {
        return QStringLiteral("No %1 OMEMO bundle is published for device %2")
            .arg(protocolName(protocol), QString::number(id));
    }
    static bool isMissingBundle(const QString &error)
    {
        return error.contains(QLatin1String(" OMEMO bundle is published for device "));
    }

    void requestBundle(const QString &owner, uint32_t id, OmemoProtocol protocol,
                       const std::function<void(std::optional<Bundle>, JobError, const QString &)> &callback)
    {
        const QStringList ids
            = protocol == OmemoProtocol::Omemo2 ? QStringList { QString::number(id) } : QStringList {};
        const int maxItems = protocol == OmemoProtocol::Legacy ? 1 : 0;
        auto task = client->pubSubManager()->items(Jid(owner).bare(), protocolBundleNode(protocol, id), ids, maxItems);
        runPepTask(task, [this, task, id, protocol, callback](bool current) {
            if (!current) {
                callback({}, JobError::Cancelled, QStringLiteral("OMEMO bundle request cancelled"));
                return;
            }
            if (!task->success()) {
                if (task->error().condition == StanzaCondition::ItemNotFound)
                    callback({}, JobError::None, missingBundle(protocol, id));
                else
                    callback({}, JobError::NetworkError, task->statusString());
                return;
            }

            // A server that ignores item ids must not cause a pin to another
            // device's bundle. Legacy nodes contain one logical bundle each.
            QDomElement payload;
            const auto  items = task->items();
            for (const auto &item : items) {
                if (protocol == OmemoProtocol::Omemo2 && item.id() != QString::number(id))
                    continue;
                if (!payload.isNull() || item.payload().isNull()) {
                    callback({}, JobError::ProtocolError, QStringLiteral("Invalid OMEMO bundle items"));
                    return;
                }
                payload = item.payload();
            }
            if (payload.isNull()) {
                callback({}, JobError::None, missingBundle(protocol, id));
                return;
            }
            QString    parseError;
            const auto bundle = parseBundle(payload, protocol, &parseError);
            callback(bundle, bundle ? JobError::None : JobError::ProtocolError, parseError);
        });
    }

    void fetchBundle(const QString &owner, uint32_t id, OmemoProtocol protocol, bool build,
                     const std::function<void(bool, JobError, QString)> &callback)
    {
        requestBundle(owner, id, protocol,
                      [this, owner, id, protocol, build, callback](const std::optional<Bundle> &bundle, JobError error,
                                                                   const QString &message) {
                          if (!bundle) {
                              callback(false, error == JobError::None ? JobError::ProtocolError : error, message);
                              return;
                          }

                          const auto bare      = Jid(owner).bare();
                          const auto stored    = storedIdentityFromWire(bundle->identityKey, protocol);
                          const auto canonical = wireIdentityFromStored(stored, OmemoProtocol::Omemo2);
                          if (stored.isEmpty() || canonical.isEmpty()) {
                              callback(false, JobError::ProtocolError,
                                       QStringLiteral("Remote OMEMO identity key could not be decoded"));
                              return;
                          }
                          const auto pin    = qMakePair(bare, id);
                          auto       device = data.devices.value(bare).value(id);
                          auto       state  = device.protocols.value(protocol);
                          if (protocol == OmemoProtocol::Omemo2 && ambiguousPins.contains(pin)) {
                              if (!state.keyId.isEmpty() && state.keyId != stored) {
                                  if (!forgetPin(bare, id, protocol)) {
                                      callback(false, JobError::StorageError,
                                               QStringLiteral("Could not forget a wrong OMEMO identity"));
                                      return;
                                  }
                                  device = data.devices.value(bare).value(id);
                                  state  = device.protocols.value(protocol);
                              } else {
                                  ambiguousPins.remove(pin); // the device's own bundle confirms it
                              }
                          }
                          if (!state.keyId.isEmpty() && state.keyId != stored) {
                              callback(
                                  false, JobError::AuthenticationFailed,
                                  QStringLiteral("Remote %1 OMEMO identity key changed").arg(protocolName(protocol)));
                              return;
                          }
                          const bool newIdentity = state.keyId.isEmpty();
                          const bool verified    = protocol == OmemoProtocol::Omemo2
                              && verifyDeviceLabel(bundle->identityKey, state.label, state.labelSignature);
                          if (newIdentity || verified != state.labelVerified) {
                              state.keyId         = stored;
                              state.labelVerified = verified;
                              device.protocols.insert(protocol, state);
                              if (!setDevice(bare, id, device)) {
                                  callback(false, JobError::StorageError,
                                           QStringLiteral("Could not persist remote OMEMO identity"));
                                  return;
                              }
                              if (newIdentity && trustLevel(bare, canonical) == EncryptionTrustLevel::Undecided
                                  && newIdentityTrust != EncryptionTrustLevel::Undecided) {
                                  if (!trustStorage->setTrustLevel(OmemoEncryption::methodId(), Jid(bare), canonical,
                                                                   newIdentityTrust)) {
                                      callback(false, JobError::StorageError,
                                               QStringLiteral("Could not persist OMEMO trust state"));
                                      return;
                                  }
                                  emit q->trustChanged(Jid(bare), canonical, newIdentityTrust);
                              }
                          }
                          if (!build) {
                              callback(true, JobError::None, {});
                              return;
                          }
                          if (!identityAccepted(bare, canonical)) {
                              callback(false, JobError::UntrustedIdentity,
                                       QStringLiteral("Remote OMEMO identity is not trusted by policy"));
                              return;
                          }
                          QString   buildError;
                          const int code = buildSession(owner, id, protocol, *bundle, &buildError);
                          callback(code == SG_SUCCESS, signalErrorToJob(code), buildError);
                      });
    }

    void fetchBundleIdentities(const QList<QPair<QString, uint32_t>> &targets, OmemoProtocol protocol, int index,
                               const PepResult &done)
    {
        if (index == targets.size()) {
            done(JobError::None, {});
            return;
        }
        const auto &target = targets.at(index);
        fetchBundle(target.first, target.second, protocol, false,
                    [this, targets, protocol, index, done](bool ok, JobError error, const QString &message) {
                        if (ok)
                            fetchBundleIdentities(targets, protocol, index + 1, done);
                        else
                            done(error, message);
                    });
    }

    void prepareRegistration(OmemoProtocol protocol, const PepResult &done)
    {
        if (data.ownDevice->registeredProtocols.testFlag(protocol)) {
            done(JobError::None, {});
            return;
        }
        ensureOwnDeviceList(protocol, [this, protocol, done](bool ok, const QString &error) {
            if (!ok || !data.ownDevice) {
                done(pepConnected() ? JobError::NetworkError : JobError::Cancelled, error);
                return;
            }
            const auto snapshot = ownDeviceLists.value(protocol);
            auto       own      = *data.ownDevice;
            const auto listed   = listedDevice(snapshot.documentElement(), own.id);
            const auto checked  = [this, protocol, snapshot, done]() {
                publications[protocol].checkedList = snapshot;
                done(JobError::None, {});
            };
            if (!listed.isNull() && own.registrationAttempts.testFlag(protocol)) {
                // If a reply was lost (or an older client wrote the store), prove
                // that the id already in PEP belongs to this identity.
                if (publications.value(protocol).bundlePublished
                    && publications.value(protocol).checkedList == snapshot) {
                    checked();
                    return;
                }
                requestBundle(
                    client->jid().bare(), own.id, protocol,
                    [this, protocol, snapshot, listed, checked, done](const std::optional<Bundle> &bundle,
                                                                      JobError error, const QString &message) {
                        if (error != JobError::None) {
                            done(error, message);
                            return;
                        }
                        if (snapshot != ownDeviceLists.value(protocol)) {
                            done(JobError::NetworkError,
                                 QStringLiteral("The OMEMO device list changed during registration"));
                            return;
                        }
                        const bool ours = bundle ? bundle->identityKey == ownWireIdentity(protocol)
                                                 : protocol == OmemoProtocol::Omemo2
                                && verifyDeviceLabel(ownWireIdentity(), listed.attribute(QStringLiteral("label")),
                                                     labelSignature(listed));
                        if (ours) {
                            checked();
                        } else {
                            done(JobError::ProtocolError,
                                 bundle ? QStringLiteral("The OMEMO device id belongs to another identity") : message);
                        }
                    });
                return;
            }
            if (!listed.isNull()) {
                if (own.registeredProtocols || own.registrationAttempts) {
                    done(JobError::ProtocolError,
                         QStringLiteral("The device id is already used in %1 OMEMO").arg(protocolName(protocol)));
                    return;
                }
                // Only a device id which could never have reached PEP can be changed.
                constexpr int MaxCollisionRetries = 32;
                for (int attempt = 0; attempt < MaxCollisionRetries; ++attempt) {
                    own.id = newDeviceId();
                    if (own.id
                        && std::none_of(ownDeviceLists.cbegin(), ownDeviceLists.cend(), [&own](const auto &list) {
                               return !listedDevice(list.documentElement(), own.id).isNull();
                           }))
                        break;
                    own.id = 0;
                }
                if (!own.id) {
                    done(JobError::CryptoError, QStringLiteral("Could not generate a unique OMEMO device id"));
                    return;
                }
            }
            if (!own.registrationAttempts.testFlag(protocol)) {
                own.registrationAttempts |= protocol;
                if (!setOwn(own)) {
                    done(JobError::StorageError, QStringLiteral("Could not persist the OMEMO registration attempt"));
                    return;
                }
            }
            checked();
        });
    }

    bool publicationAllowed(OmemoProtocol protocol, EncryptionJob *job) const
    {
        if (!supportedProtocols.testFlag(protocol)) {
            job->fail(JobError::Unsupported,
                      QStringLiteral("The %1 OMEMO wire profile is unavailable locally").arg(protocolName(protocol)));
        } else if (!pepConnected()) {
            job->fail(JobError::NetworkError, QStringLiteral("No active XMPP connection for OMEMO publication"));
        } else if (!serverSupportsPublication(protocol)) {
            job->fail(JobError::Unsupported,
                      QStringLiteral("The account's PEP service cannot publish %1 OMEMO").arg(protocolName(protocol)));
        } else if (!ready) {
            job->fail(JobError::NoSession, QStringLiteral("The local OMEMO key material is incomplete"));
        }
        return !job->isFinished();
    }

    EncryptionJob *followJob(EncryptionJob *running)
    {
        auto *job = new EncryptionJob(q);
        onJobFinished(running, job, [job, running]() {
            if (running->success())
                job->complete(running->data(), running->metadata());
            else
                job->fail(running->error(), running->errorString(), running->metadata());
        });
        return job;
    }

    void writeOwnDeviceList(OmemoProtocol protocol, std::optional<uint32_t> excluded, int retries,
                            const PepResult &done)
    {
        const auto node     = protocolDevicesNode(protocol);
        const auto options  = optionsFor(protocol);
        const auto snapshot = ownDeviceLists.value(protocol);
        const auto matches  = [this, protocol, excluded](const QDomElement &list) {
            return ownDeviceMatches(protocol, list) && (!excluded || listedDevice(list, *excluded).isNull());
        };
        const bool verifyOpen = ownerConfigurationAdvertised()
            || (protocol == OmemoProtocol::Omemo2 && !data.ownDevice->registeredProtocols.testFlag(protocol));
        if (matches(snapshot.documentElement()) && !configuredNodes.contains(node) && verifyOpen) {
            // The contents need no write, but an existing node may still have
            // presence-only access. Repair its configuration independently.
            ensureNodeOptions(node, options, false,
                              [this, protocol, excluded, retries, done](JobError error, const QString &message) {
                                  if (error == JobError::None
                                      || (error == JobError::Unsupported && protocol == OmemoProtocol::Legacy)) {
                                      // Legacy can keep operating with the service's access policy if open is
                                      // unavailable.
                                      if (error == JobError::Unsupported) {
                                          done(JobError::None, {});
                                          return;
                                      }
                                      writeOwnDeviceList(protocol, excluded, retries, done);
                                  } else {
                                      done(error, message);
                                  }
                              });
            return;
        }

        struct Write {
            QDomDocument base;
            QDomDocument document;
        };
        const auto write = std::make_shared<Write>();
        publishPepItem(
            protocol, node, QStringLiteral("current"), options,
            [this, protocol, excluded, write](QString *error) {
                write->base = ownDeviceLists.value(protocol);
                if (!data.ownDevice->registeredProtocols.testFlag(protocol)
                    && publications.value(protocol).checkedList != write->base
                    && !listedDevice(write->base.documentElement(), data.ownDevice->id).isNull()) {
                    *error = QStringLiteral("The device id appeared in the OMEMO device list during registration");
                    return QDomDocument();
                }
                write->document = makeDeviceListDocument(protocol, write->base.documentElement(), excluded, error);
                return write->document;
            },
            [this, protocol, excluded, retries, write, matches, done](JobError error, const QString &message) {
                if (error != JobError::None) {
                    done(error, message);
                    return;
                }
                const auto payload = write->document.documentElement();
                if (!payload.isNull() && ownDeviceLists.value(protocol) == write->base) {
                    QString mergeError;
                    if (!mergeDeviceList(client->jid().bare(), protocol, payload, &mergeError)) {
                        done(JobError::StorageError, mergeError);
                        return;
                    }
                }
                // A PEP event supersedes the base of an outstanding SET even if
                // the SET succeeded. Recompute a needed correction from that event.
                if (matches(ownDeviceLists.value(protocol).documentElement())) {
                    done(JobError::None, {});
                } else if (retries) {
                    writeOwnDeviceList(protocol, excluded, retries - 1, done);
                } else {
                    done(JobError::NetworkError, QStringLiteral("The OMEMO device list changed during publication"));
                }
            });
    }

    EncryptionJob *setUpProfile(OmemoProtocol protocol)
    {
        if (const auto running = publications.value(protocol).setup)
            return followJob(running);
        auto *job = new EncryptionJob(q);
        if (!publicationAllowed(protocol, job))
            return job;
        publications[protocol].setup = job;
        updateProfileStates();
        const auto done = [this, job, protocol](JobError error, const QString &message) {
            publications[protocol].setup.clear();
            updateProfileStates();
            finishJob(job, error, message);
        };
        auto *bundle = q->publishOwnBundle(protocol);
        onJobFinished(bundle, job, [this, job, bundle, protocol, done]() {
            bundle->deleteLater();
            if (!bundle->success()) {
                done(bundle->error(), bundle->errorString());
                return;
            }
            auto *list = q->publishOwnDevice(protocol);
            onJobFinished(list, job, [list, done]() {
                list->deleteLater();
                done(list->error(), list->errorString());
            });
        });
        return job;
    }

    EncryptionJob *updateOwnDeviceList(OmemoProtocol protocol, std::optional<uint32_t> excluded = {})
    {
        auto *job = new EncryptionJob(q);
        if (!publicationAllowed(protocol, job))
            return job;
        if (const auto running = publications.value(protocol).devices) {
            onJobFinished(running, job, [this, job, running, protocol, excluded]() {
                if (!running->success()) {
                    finishJob(job, running->error(), running->errorString());
                } else {
                    auto *next = updateOwnDeviceList(protocol, excluded);
                    onJobFinished(next, job, [next, job]() {
                        next->deleteLater();
                        finishJob(job, next->error(), next->errorString());
                    });
                }
            });
            return job;
        }
        if (!publications.value(protocol).bundlePublished) {
            job->fail(JobError::NoSession, QStringLiteral("Publish the OMEMO bundle before announcing its device"));
            return job;
        }

        auto *worker                   = new EncryptionJob(q);
        publications[protocol].devices = worker;
        onJobFinished(worker, job, [job, worker]() { finishJob(job, worker->error(), worker->errorString()); });
        updateProfileStates();
        const auto done = [this, worker, protocol](JobError error, const QString &message) {
            auto &publication = publications[protocol];
            publication.devices.clear();
            publication.listPublished = error == JobError::None;
            publication.listFailed    = error != JobError::None && error != JobError::Cancelled;
            publication.unsupported |= error == JobError::Unsupported;
            updateProfileStates();
            worker->deleteLater();
            finishJob(worker, error, message);
        };

        ensureOwnDeviceList(protocol, [this, protocol, excluded, done](bool ok, const QString &error) {
            if (!ok) {
                done(pepConnected() ? JobError::NetworkError : JobError::Cancelled, error);
                return;
            }
            prepareRegistration(protocol, [this, protocol, excluded, done](JobError error, const QString &message) {
                if (error != JobError::None) {
                    done(error, message);
                    return;
                }
                writeOwnDeviceList(
                    protocol, excluded, 1, [this, protocol, done](JobError error, const QString &message) {
                        if (error == JobError::None && !data.ownDevice->registeredProtocols.testFlag(protocol)) {
                            auto own = *data.ownDevice;
                            own.registeredProtocols |= protocol;
                            own.registrationAttempts &= ~OmemoProtocols(protocol);
                            if (!setOwn(own)) {
                                done(JobError::StorageError,
                                     QStringLiteral("Could not persist the OMEMO registration"));
                                return;
                            }
                        }
                        done(error, message);
                    });
            });
        });
        return job;
    }

    void
    resolveRecoveryTarget(const EncryptionMetadata &metadata, bool buildSession,
                          const std::function<void(bool, EncryptionJob::Error, QString, EncryptionMetadata)> &callback)
    {
        if (metadata.methodId != OmemoEncryption::methodId() || !metadata.sender.isValid()
            || metadata.senderDeviceId == 0) {
            callback(false, EncryptionJob::Error::InvalidInput, QStringLiteral("Invalid OMEMO recovery context"),
                     metadata);
            return;
        }

        const auto protocol = protocolFromName(metadata.details.value(QLatin1String(OmemoProtocolOption)));
        if (!protocol || !supportedProtocols.testFlag(*protocol)) {
            callback(false, EncryptionJob::Error::Unsupported,
                     QStringLiteral("OMEMO recovery context has no supported wire profile"), metadata);
            return;
        }
        if (buildSession && profileState(*protocol) != ProfileState::Ready) {
            callback(false, JobError::NoSession, QStringLiteral("The OMEMO wire profile is not ready for recovery"),
                     metadata);
            return;
        }

        const Jid      sender   = metadata.sender;
        const uint32_t deviceId = metadata.senderDeviceId;
        if (data.ownDevice && sender.bare() == client->jid().bare() && deviceId == data.ownDevice->id) {
            callback(false, EncryptionJob::Error::InvalidInput,
                     QStringLiteral("Cannot recover an OMEMO session with the local device itself"), metadata);
            return;
        }

        fetchDeviceList(
            sender.bare(), *protocol,
            [this, metadata, sender, deviceId, protocol = *protocol, buildSession, callback](bool           listOk,
                                                                                             const QString &listError) {
                const auto target = qMakePair(sender.bare(), deviceId);
                if (!listOk) {
                    callback(false, EncryptionJob::Error::NetworkError, listError, metadata);
                    return;
                }
                if (!activeDevicesFor(sender.bare(), protocol).contains(target)) {
                    callback(false, EncryptionJob::Error::NoRecipients,
                             QStringLiteral("OMEMO recovery device is not in the sender's active device list"),
                             metadata);
                    return;
                }

                fetchBundle(sender.bare(), deviceId, protocol, buildSession,
                            [this, metadata, sender, deviceId, protocol, callback](bool ok, EncryptionJob::Error error,
                                                                                   const QString &message) {
                                if (!ok) {
                                    callback(false, error, message, metadata);
                                    return;
                                }

                                auto       prepared = metadata;
                                const auto device   = data.devices.value(sender.bare()).value(deviceId);
                                const auto state    = device.protocols.value(protocol);
                                const auto identity = wireIdentityFromStored(state.keyId, OmemoProtocol::Omemo2);
                                if (identity.isEmpty()) {
                                    callback(false, EncryptionJob::Error::ProtocolError,
                                             QStringLiteral("OMEMO recovery device has no usable identity key"),
                                             metadata);
                                    return;
                                }
                                prepared.senderKey = identity;
                                prepared.details.insert(QStringLiteral("trustLevel"),
                                                        static_cast<int>(trustLevel(sender.bare(), identity)));
                                if (state.labelVerified && !state.label.isEmpty())
                                    prepared.details.insert(QStringLiteral("deviceLabel"), state.label);
                                callback(true, EncryptionJob::Error::None, {}, prepared);
                            });
            });
    }

    void ensureDeviceLists(const QStringList &owners, OmemoProtocol protocol, int index,
                           const std::function<void(bool, QString)> &callback)
    {
        if (index >= owners.size()) {
            callback(true, {});
            return;
        }

        // For MUC a recipient list can contain many offline members. Network
        // latency must not accumulate one RTT at a time, but avoid flooding
        // PEP services with an unlimited number of simultaneous requests.
        constexpr int MaxConcurrentDeviceLists = 4;
        const int     end                      = qMin(index + MaxConcurrentDeviceLists, owners.size());
        struct Batch {
            int     pending = 0;
            QString firstError;
        };
        auto batch     = std::make_shared<Batch>();
        batch->pending = end - index;

        const auto completed = [this, batch, owners, protocol, end, callback](bool ok, const QString &error) {
            if (!ok && batch->firstError.isEmpty())
                batch->firstError = error.isEmpty() ? QStringLiteral("OMEMO device-list request failed") : error;
            if (--batch->pending != 0)
                return;
            if (!batch->firstError.isEmpty()) {
                callback(false, batch->firstError);
                return;
            }
            ensureDeviceLists(owners, protocol, end, callback);
        };

        for (int i = index; i < end; ++i) {
            const auto owner = Jid(owners.at(i)).bare();
            if (fetchedDeviceLists.contains(fetchedListKey(owner, protocol))) {
                completed(true, {});
            } else {
                fetchDeviceList(owner, protocol, [completed](bool ok, const QString &error) { completed(ok, error); });
            }
        }
    }

    void ensureSessions(
        const QList<QPair<QString, uint32_t>> &targets, OmemoProtocol protocol, int index, bool skipUnusableBundles,
        const std::function<void(bool, EncryptionJob::Error, QString, QList<QPair<QString, uint32_t>>, QStringList)>
                                       &callback,
        QList<QPair<QString, uint32_t>> readyTargets = {}, QStringList skippedTargets = {}, QString trustError = {})
    {
        if (index >= targets.size()) {
            // Discover every pending identity before asking the host for a
            // trust decision. No stanza may be sent with incomplete trust.
            const bool trusted = trustError.isEmpty();
            callback(trusted, trusted ? EncryptionJob::Error::None : EncryptionJob::Error::UntrustedIdentity,
                     trustError, readyTargets, skippedTargets);
            return;
        }
        const auto target = targets.at(index);
        if (data.ownDevice && target.first == client->jid().bare() && target.second == data.ownDevice->id) {
            ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets, skippedTargets,
                           trustError);
            return;
        }
        if (protocol == OmemoProtocol::Omemo2 && ambiguousPins.contains(target)
            && hasSession(target.first, target.second, protocol)) {
            // Check the pin against the device's own bundle; without one, keep the session as it was.
            fetchBundle(target.first, target.second, protocol, false,
                        [this, targets, protocol, index, skipUnusableBundles, callback, readyTargets, skippedTargets,
                         trustError, target](bool, EncryptionJob::Error, const QString &) {
                            ambiguousPins.remove(target);
                            ensureSessions(targets, protocol, index, skipUnusableBundles, callback, readyTargets,
                                           skippedTargets, trustError);
                        });
            return;
        }
        if (hasSession(target.first, target.second, protocol)) {
            const auto device = data.devices.value(target.first).value(target.second);
            const auto state  = device.protocols.value(protocol);
            const auto wire   = wireIdentityFromStored(state.keyId, OmemoProtocol::Omemo2);
            if (!wire.isEmpty() && identityAccepted(target.first, wire)) {
                readyTargets.append(target);
                ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets,
                               skippedTargets, trustError);
                return;
            }
            if (trustError.isEmpty())
                trustError = QStringLiteral("An existing %1 OMEMO session is not trusted by policy")
                                 .arg(protocolName(protocol));
            ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets, skippedTargets,
                           trustError);
            return;
        }
        fetchBundle(
            target.first, target.second, protocol, true,
            [this, targets, protocol, index, skipUnusableBundles, callback, readyTargets, skippedTargets, trustError,
             target](bool ok, EncryptionJob::Error jobError, const QString &error) mutable {
                if (!ok) {
                    if (jobError == EncryptionJob::Error::UntrustedIdentity) {
                        if (trustError.isEmpty())
                            trustError = error;
                        ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets,
                                       skippedTargets, trustError);
                        return;
                    }
                    // A stale device id without a bundle cannot receive a new OMEMO session.  It is safe to omit
                    // it from this stanza as long as every logical remote recipient still has another target.
                    if (skipUnusableBundles && jobError == EncryptionJob::Error::ProtocolError) {
                        skippedTargets.append(
                            QStringLiteral("%1/%2: %3").arg(target.first, QString::number(target.second), error));
                        ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets,
                                       skippedTargets, trustError);
                        return;
                    }
                    callback(false, jobError, error, readyTargets, skippedTargets);
                    return;
                }
                readyTargets.append(target);
                ensureSessions(targets, protocol, index + 1, skipUnusableBundles, callback, readyTargets,
                               skippedTargets, trustError);
            });
    }

    std::optional<OmemoProtocol> selectProtocol(const QDomElement &stanza, const EncryptionContext &context,
                                                OmemoProtocols *available, QString *error) const
    {
        *available = q->readyProtocols();
        if (localName(stanza) != QLatin1String("message"))
            *available &= ~OmemoProtocols(OmemoProtocol::Legacy);
        if (context.replyTo) {
            if (const auto explicitReply
                = protocolFromName(context.replyTo->details.value(QLatin1String(OmemoProtocolOption)))) {
                if (!available->testFlag(*explicitReply)) {
                    *error = QStringLiteral("The requested OMEMO wire profile is not ready");
                    return std::nullopt;
                }
                return explicitReply;
            }
        }
        if (const auto explicitProtocol = protocolFromName(context.options.value(QLatin1String(OmemoProtocolOption)))) {
            if (!available->testFlag(*explicitProtocol)) {
                *error = QStringLiteral("The requested OMEMO wire profile is not ready");
                return std::nullopt;
            }
            return explicitProtocol;
        }

        QList<Jid> resources;
        for (const auto &jid : context.recipients) {
            if (jid.isValid() && !jid.resource().isEmpty() && !resources.contains(jid))
                resources.append(jid);
        }
        if (resources.isEmpty()) {
            const Jid to(stanza.attribute(QStringLiteral("to")));
            if (to.isValid() && !to.resource().isEmpty())
                resources.append(to);
        }

        bool hasAdvertisement = false;
        for (const auto &resource : resources) {
            // Wire-profile selection for a concrete online resource must use
            // that resource's entity capabilities first. PEP device lists are
            // account-wide: preferring them here could select OMEMO 2 for a
            // legacy-only resource merely because the bare JID has an OMEMO 2
            // device entry belonging to another resource. If resource caps are
            // unavailable, fall back to the cached PEP device state.
            const auto advertised = advertisedProtocols(resource);
            if (advertised) {
                hasAdvertisement = true;
                *available &= advertised;
            }
        }
        if (!*available) {
            *error = QStringLiteral("No ready OMEMO wire profile is shared with the recipients");
            return std::nullopt;
        }
        if (hasAdvertisement)
            return preferredProtocol(*available);

        // A bare/offline JID may still have a cached PEP device list.  Prefer
        // that information before choosing the modern profile as the default.
        QStringList owners;
        for (const auto &jid : context.recipients) {
            const auto bare = jid.bare();
            if (!bare.isEmpty() && !owners.contains(bare))
                owners.append(bare);
        }
        if (owners.isEmpty()) {
            const Jid to(stanza.attribute(QStringLiteral("to")));
            if (to.isValid())
                owners.append(to.bare());
        }
        for (const auto &owner : owners) {
            if (const auto known = preferredProtocol(knownProtocolsFor(owner) & *available))
                return known;
        }
        return preferredProtocol(*available);
    }

    // Only a confirmed empty device list can justify omitting an absent
    // room member. A list containing distrusted devices is not empty.
    bool mayOmitRoomRecipient(const QDomElement &stanza, const EncryptionContext &context, const QString &owner,
                              OmemoProtocol protocol) const
    {
        if (stanza.attribute(QStringLiteral("type")) != QLatin1String("groupchat")
            || !context.options.value(QStringLiteral("offlineRecipients")).toStringList().contains(owner)
            || !fetchedDeviceLists.contains(fetchedListKey(owner, protocol)))
            return false;
        const auto devices = data.devices.value(owner);
        return std::none_of(devices.cbegin(), devices.cend(),
                            [protocol](const auto &device) { return protocolActive(device, protocol); });
    }

    QList<QPair<QString, uint32_t>> selectTargets(const QDomElement &stanza, const EncryptionContext &context,
                                                  OmemoProtocol protocol, QStringList *owners, QString *error,
                                                  bool partial = false) const
    {
        QStringList logicalOwners;
        for (const auto &jid : context.recipients) {
            const auto bare = jid.bare();
            if (!bare.isEmpty() && !logicalOwners.contains(bare))
                logicalOwners.append(bare);
        }
        if (logicalOwners.isEmpty()) {
            const Jid to(stanza.attribute(QStringLiteral("to")));
            if (to.isValid())
                logicalOwners.append(to.bare());
        }
        if (logicalOwners.isEmpty()) {
            if (error)
                *error = QStringLiteral("OMEMO encryption has no logical recipient");
            return {};
        }
        const auto ownBare = client->jid().bare();
        // Elements encrypted for a peer outside of messages (Jingle) are not copied to our devices.
        const bool ownDevices = context.options.value(QLatin1String(OmemoOwnDevicesOption), true).toBool();
        if (ownDevices && !ownBare.isEmpty() && !logicalOwners.contains(ownBare))
            logicalOwners.append(ownBare);
        if (owners)
            *owners = logicalOwners;
        QSet<uint32_t> onlyDevices;
        for (const auto &device : context.options.value(QLatin1String(OmemoDevicesOption)).toList())
            onlyDevices.insert(device.toUInt());

        QList<QPair<QString, uint32_t>> targets;
        const bool                      replyOnlySender = context.replyTo.has_value()
            && context.options.value(QStringLiteral("replyOnlySenderDevice"), true).toBool();
        for (const auto &owner : std::as_const(logicalOwners)) {
            if (replyOnlySender && context.replyTo && owner == context.replyTo->sender.bare()
                && context.replyTo->senderDeviceId > 0) {
                targets.append(qMakePair(owner, context.replyTo->senderDeviceId));
                continue;
            }
            for (const auto &target : activeDevicesFor(owner, protocol)) {
                if (data.ownDevice && target.first == ownBare && target.second == data.ownDevice->id)
                    continue;
                if (!onlyDevices.isEmpty() && owner != ownBare && !onlyDevices.contains(target.second))
                    continue;
                if (!targets.contains(target))
                    targets.append(target);
            }
        }

        if (partial)
            return targets; // Check coverage across both profiles after session setup.

        // It is valid to have no secondary device for our own account, but an
        // outgoing OMEMO stanza must cover at least one device of every remote
        // logical recipient. Otherwise a contact whose devices were all
        // explicitly distrusted would receive an undecryptable stanza that was
        // encrypted only for our own carbon devices.
        for (const auto &owner : std::as_const(logicalOwners)) {
            if (owner == ownBare)
                continue;
            const bool covered = std::any_of(targets.cbegin(), targets.cend(),
                                             [&owner](const auto &target) { return target.first == owner; });
            if (!covered && !mayOmitRoomRecipient(stanza, context, owner, protocol)) {
                if (error)
                    *error = QStringLiteral("No trusted or undecided active OMEMO devices for %1").arg(owner);
                return {};
            }
        }
        return targets;
    }
};

// The host establishes the routing facts. Only OMEMO needs to use the
// underlying account for device discovery, trust and SCE verification.
static const auto OmemoRouteOption = QStringLiteral("omemoRoute");

Jid OmemoEncryption::prepareRoutedMessage(const Jid &address, const Jid &identity, EncryptionContext &operation) const
{
    if (!address.isValid() || address.resource().isEmpty() || !identity.isValid() || identity.node().isEmpty()
        || address.compare(identity, false) || operation.isArchiveReplay())
        return {};
    operation.recipients = { identity };
    operation.options.insert(OmemoRouteOption, address.full());
    return identity;
}

QString OmemoEncryption::liveMessageKey(const QDomElement &stanza) const
{
    return isProtocolOnlyStanza(stanza) ? QString() : ciphertextFingerprint(stanza);
}

class OmemoEncryptedSession final : public EncryptedSession {
public:
    OmemoEncryptedSession(OmemoEncryption *method, const EncryptionContext &context) :
        EncryptedSession(OmemoEncryption::methodId(), context), method_(method)
    {
    }

    EncryptionJob *doEncrypt(const QDomElement &xml, const EncryptionContext &context) override
    {
        auto job = new EncryptionJob(this);
        auto d   = method_->d.get();
        if (!d->ready) {
            job->fail(EncryptionJob::Error::NoSession, QStringLiteral("OMEMO has not been set up locally"));
            return job;
        }
        if (xml.isNull()) {
            job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Cannot OMEMO-encrypt a null stanza"));
            return job;
        }

        if (context.options.contains(OmemoRouteOption)
            && (context.isArchiveReplay() || Jid(xml.attribute(QStringLiteral("to"))).full()
                    != context.options.value(OmemoRouteOption).toString())) {
            job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Stale OMEMO recipient route"));
            return job;
        }
        const bool groupchat = xml.attribute(QStringLiteral("type")) == QLatin1String("groupchat");
        if (groupchat && context.recipients.isEmpty()) {
            job->fail(EncryptionJob::Error::NoRecipients, QStringLiteral("OMEMO groupchat requires member JIDs"));
            return job;
        }
        QString        protocolError;
        OmemoProtocols available;
        std::optional<OmemoProtocol> protocolValue;
        if (groupchat) {
            // A room has one wire format per send. Never infer it from a member's caps.
            protocolValue = protocolFromName(context.options.value(QLatin1String(OmemoProtocolOption),
                                                                   QStringLiteral("omemo2")));
            if (!protocolValue || !method_->readyProtocols().testFlag(*protocolValue)) {
                job->fail(EncryptionJob::Error::Unsupported,
                          QStringLiteral("The requested groupchat OMEMO profile is unknown or not ready"));
                return job;
            }
        } else {
            protocolValue = d->selectProtocol(xml, context, &available, &protocolError);
        }
        if (!protocolValue) {
            job->fail(EncryptionJob::Error::Unsupported, protocolError);
            return job;
        }
        // Discovery for one online resource cannot describe its offline siblings.
        // Only ordinary direct text has a representation in both wire formats.
        const auto ready = method_->readyProtocols();
        const bool mixed = !groupchat && localName(xml) == QLatin1String("message") && !context.replyTo
            && !context.options.contains(QLatin1String(OmemoProtocolOption))
            && !context.options.contains(QLatin1String(OmemoDevicesOption)) && !context.requireFullContent
            && ready.testFlag(OmemoProtocol::Omemo2) && ready.testFlag(OmemoProtocol::Legacy)
            && !xml.firstChildElement(QStringLiteral("body")).isNull();
        encryptWith(xml, mixed ? OmemoProtocol::Omemo2 : *protocolValue, mixed, context, job);
        return job;
    }

    using Targets = QList<QPair<QString, uint32_t>>;
    using Prepared = std::function<void(const Targets &, const Targets &, const QStringList &)>;

    // Finish discovery and trust checks for both device sets before wrapping
    // any keys. Device IDs are scoped to one account, not to the whole chat.
    void prepareRecipients(QPointer<EncryptionJob> job, const QDomDocument &input, const EncryptionContext &context,
                           const QStringList &owners, OmemoProtocol protocol, bool mixed, Targets modern,
                           const Prepared &done)
    {
        auto *d = method_->d.get();
        d->ensureDeviceLists(owners, protocol, 0, [this, job, input, context, owners, protocol, mixed, modern, done](
                                                      bool ok, const QString &error) {
            if (!job)
                return;
            if (!ok) {
                job->fail(JobError::NetworkError, error);
                return;
            }
            auto *d = method_->d.get();
            QStringList ignored;
            QString reason;
            auto targets = d->selectTargets(input.documentElement(), context, protocol, &ignored, &reason, mixed);
            for (const auto &target : modern)
                targets.removeAll(target);
            if (!mixed && targets.isEmpty()) {
                job->fail(JobError::NoRecipients, reason.isEmpty() ? QStringLiteral("No active OMEMO recipient devices")
                                                                  : reason);
                return;
            }
            d->ensureSessions(targets, protocol, 0, true,
                [this, job, input, context, owners, protocol, mixed, modern, done](
                    bool success, JobError code, const QString &error, const Targets &ready, const QStringList &skipped) {
                    if (!job)
                        return;
                    if (!success) {
                        EncryptionMetadata metadata;
                        metadata.methodId = OmemoEncryption::methodId();
                        metadata.details.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));
                        job->fail(code, error, metadata);
                        return;
                    }
                    if (mixed && protocol == OmemoProtocol::Omemo2) {
                        prepareRecipients(job, input, context, owners, OmemoProtocol::Legacy, true, ready,
                            [done, skipped](const Targets &first, const Targets &second, const QStringList &missing) {
                                done(first, second, skipped + missing);
                            });
                    } else if (mixed) {
                        done(modern, ready, skipped);
                    } else {
                        done(ready, {}, skipped);
                    }
                });
        });
    }

    bool appendBlock(QDomDocument &outputDocument, OmemoProtocol protocol, const QByteArray &plaintext,
                     bool legacyHasPayload, const Targets &readyTargets, QList<OmemoBatchStorage::Update> *updates,
                     EncryptionMetadata &result, EncryptionJob *job)
    {
        auto *d = method_->d.get();
        QByteArray keyMaterial;
        QByteArray payload;
        QByteArray legacyIv;
        QString    cryptoError;
        if (protocol == OmemoProtocol::Omemo2) {
            if (!d->encryptPayload(plaintext, &keyMaterial, &payload, &cryptoError)) {
                job->fail(EncryptionJob::Error::CryptoError, cryptoError);
                return false;
            }
        } else {
            keyMaterial = randomBytes(16);
            legacyIv    = randomBytes(12);
            if (keyMaterial.size() != 16 || legacyIv.size() != 12) {
                job->fail(EncryptionJob::Error::CryptoError,
                                 QStringLiteral("Could not generate legacy OMEMO payload material"));
                return false;
            }
            if (legacyHasPayload) {
                const auto encrypted = qcaAesGcm(true, keyMaterial, legacyIv, plaintext);
                if (!encrypted || encrypted->tag.size() != 16) {
                    job->fail(EncryptionJob::Error::CryptoError,
                                     QStringLiteral("QCA AES-128-GCM encryption failed"));
                    return false;
                }
                payload = encrypted->data;
                keyMaterial += encrypted->tag;
            }
        }

        QList<OmemoEncryption::Private::EncryptedKey> keys;
        for (const auto &target : readyTargets) {
            OmemoEncryption::Private::EncryptedKey encrypted;
            const int code = d->encryptKey(target.first, target.second, protocol, keyMaterial,
                                           &encrypted, &cryptoError, updates);
            if (code != SG_SUCCESS) {
                EncryptionMetadata metadata;
                metadata.methodId = OmemoEncryption::methodId();
                metadata.details.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));
                job->fail(signalErrorToJob(code), cryptoError, metadata);
                return false;
            }
            keys.append(encrypted);
        }

        const auto ns        = protocolNamespace(protocol);
        auto       encrypted = outputDocument.createElementNS(ns, QStringLiteral("encrypted"));
        auto       header    = outputDocument.createElementNS(ns, QStringLiteral("header"));
        header.setAttribute(QStringLiteral("sid"), QString::number(d->data.ownDevice->id));

        if (protocol == OmemoProtocol::Legacy) {
            appendBase64(outputDocument, header, QStringLiteral("iv"), legacyIv, ns);
            for (const auto &keyValue : keys) {
                auto key = outputDocument.createElementNS(ns, QStringLiteral("key"));
                key.setAttribute(QStringLiteral("rid"), QString::number(keyValue.deviceId));
                if (keyValue.keyExchange)
                    key.setAttribute(QStringLiteral("prekey"), QStringLiteral("true"));
                key.appendChild(
                    outputDocument.createTextNode(QString::fromLatin1(keyValue.data.toBase64())));
                header.appendChild(key);
            }
        } else {
            QMap<QString, QList<OmemoEncryption::Private::EncryptedKey>> byOwner;
            for (const auto &key : keys)
                byOwner[key.owner].append(key);
            for (auto it = byOwner.cbegin(); it != byOwner.cend(); ++it) {
                auto ownerKeys = outputDocument.createElementNS(ns, QStringLiteral("keys"));
                ownerKeys.setAttribute(QStringLiteral("jid"), it.key());
                for (const auto &keyValue : it.value()) {
                    auto key = outputDocument.createElementNS(ns, QStringLiteral("key"));
                    key.setAttribute(QStringLiteral("rid"), QString::number(keyValue.deviceId));
                    if (keyValue.keyExchange)
                        key.setAttribute(QStringLiteral("kex"), QStringLiteral("true"));
                    key.appendChild(
                        outputDocument.createTextNode(QString::fromLatin1(keyValue.data.toBase64())));
                    ownerKeys.appendChild(key);
                }
                header.appendChild(ownerKeys);
            }
        }
        encrypted.appendChild(header);
        if (protocol == OmemoProtocol::Omemo2 || legacyHasPayload)
            appendBase64(outputDocument, encrypted, QStringLiteral("payload"), payload, ns);

        outputDocument.documentElement().appendChild(encrypted);
        if (protocol == OmemoProtocol::Legacy && !legacyHasPayload) {
            result.details.insert(QLatin1String(TransportKeyDetail), keyMaterial);
            result.details.insert(QLatin1String(TransportIvDetail), legacyIv);
        }
        return true;
    }

    void encryptWith(const QDomElement &xml, OmemoProtocol protocol, bool mixed,
                     const EncryptionContext &context, EncryptionJob *job)
    {
        auto d = method_->d.get();
        if (protocol == OmemoProtocol::Legacy && context.requireFullContent) {
            job->fail(EncryptionJob::Error::Unsupported,
                      QStringLiteral("This stanza requires full-content encryption; body-only fallback is forbidden"));
            return;
        }
        if (protocol == OmemoProtocol::Legacy && localName(xml) != QLatin1String("message")) {
            job->fail(EncryptionJob::Error::Unsupported, QStringLiteral("Legacy OMEMO supports message stanzas only"));
            return;
        }

        QDomDocument inputDocument;
        auto         stanza = inputDocument.importNode(xml, true).toElement();
        inputDocument.appendChild(stanza);
        if (stanza.attribute(QStringLiteral("from")).isEmpty() && d->client->jid().isValid())
            stanza.setAttribute(QStringLiteral("from"), d->client->jid().full());

        // Never copy arbitrary unencrypted extensions into a legacy room message.
        const bool room = stanza.attribute(QStringLiteral("type")) == QLatin1String("groupchat");
        if (protocol == OmemoProtocol::Legacy && room && !stanza.firstChildElement(QStringLiteral("replace")).isNull()) {
            job->fail(JobError::Unsupported, QStringLiteral("Legacy OMEMO cannot protect room corrections"));
            return;
        }
        if (protocol == OmemoProtocol::Legacy && (room || context.bodyOnlyFallback())) {
            const auto fallback = bodyOnlyMessage(stanza);
            if (fallback.isNull()) {
                job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Missing complete encrypted message body fallback"));
                return;
            }
            inputDocument = fallback;
            stanza = inputDocument.documentElement();
        }

        QDomDocument preparedOuter = inputDocument;
        QByteArray   plaintext;
        bool         legacyHasPayload = false;
        if (protocol == OmemoProtocol::Omemo2) {
            StanzaContentEncryption::Profile profile;
            profile.affixes = StanzaContentEncryption::RandomPadding | StanzaContentEncryption::From;
            if (!stanza.attribute(QStringLiteral("to")).isEmpty())
                profile.affixes |= StanzaContentEncryption::To;
            profile.minimumEnvelopeSize = d->minimumEnvelopeSize;
            QString sceError;
            auto    prepared = StanzaContentEncryption::prepare(stanza, profile, &sceError);
            if (!prepared) {
                job->fail(EncryptionJob::Error::InvalidInput, sceError);
                return;
            }
            preparedOuter = prepared->outerDocument;
            plaintext     = prepared->envelopeDocument.toByteArray(-1);
        } else {
            const auto body = stanza.firstChildElement(QStringLiteral("body"));
            if (!body.isNull()) {
                legacyHasPayload = true;
                plaintext        = body.firstChild().nodeValue().toUtf8();
            }
        }

        QStringList owners;
        QString     targetError;
        d->selectTargets(stanza, context, protocol, &owners, &targetError); // recomputed after PEP fetch.
        if (owners.isEmpty()) {
            job->fail(EncryptionJob::Error::NoRecipients, targetError);
            return;
        }

        QPointer<EncryptionJob> guardedJob(job);
        prepareRecipients(guardedJob, inputDocument, context, owners, protocol, mixed, {},
            [this, guardedJob, preparedOuter, plaintext, legacyHasPayload, owners, protocol, mixed, context,
             inputDocument](const Targets &primary, const Targets &legacy, const QStringList &skippedTargets) {
                auto *d = method_->d.get();
                if (primary.isEmpty() && legacy.isEmpty()) {
                    guardedJob->fail(JobError::NoRecipients, QStringLiteral("No active OMEMO recipient devices"));
                    return;
                }
                if (mixed && primary.isEmpty()) {
                    // Keep legacy-only body fallback and its normal outer extensions.
                    encryptWith(inputDocument.documentElement(), OmemoProtocol::Legacy, false, context, guardedJob);
                    return;
                }
                if (d->profileState(protocol) != OmemoEncryption::ProfileState::Ready
                    || (!legacy.isEmpty() && d->profileState(OmemoProtocol::Legacy) != OmemoEncryption::ProfileState::Ready)) {
                    guardedJob->fail(JobError::NoSession, QStringLiteral("The OMEMO wire profile is not ready"));
                    return;
                }
                const auto readyTargets = primary + legacy;
                const auto  ownBare = d->client->jid().bare();
                QStringList omittedRecipients;
                bool        remoteCovered = false;
                for (const auto &owner : owners) {
                    if (owner == ownBare)
                        continue;
                    const bool covered
                        = std::any_of(readyTargets.cbegin(), readyTargets.cend(),
                                      [&owner](const auto &target) { return target.first == owner; });
                    if (covered) {
                        remoteCovered = true;
                    } else if (d->mayOmitRoomRecipient(preparedOuter.documentElement(), context, owner,
                                                       protocol)) {
                        omittedRecipients.append(owner);
                    } else {
                        guardedJob->fail(EncryptionJob::Error::NoRecipients,
                                         QStringLiteral("No usable OMEMO bundle for %1").arg(owner));
                        return;
                    }
                }
                if (!omittedRecipients.isEmpty() && !remoteCovered) {
                    guardedJob->fail(EncryptionJob::Error::NoRecipients,
                                     QStringLiteral("No remote OMEMO recipient devices"));
                    return;
                }
                // A device without a bundle cannot receive anything (a stale device id, or a bundle the
                // server no longer holds): it is left out quietly. A broken bundle is worth a warning.
                QStringList broken;
                for (const auto &skipped : skippedTargets) {
                    if (OmemoEncryption::Private::isMissingBundle(skipped))
                        qInfo("OMEMO skipped a recipient device: %s", qUtf8Printable(skipped));
                    else
                        broken.append(skipped);
                }
                if (!broken.isEmpty()) {
                    emit method_->warning(QStringLiteral("OMEMO skipped unusable recipient device(s): %1")
                                              .arg(broken.join(QStringLiteral("; "))));
                }

                // selectTargets deduplicates addresses. Stage only the synchronous
                // ratchet advances, never device discovery or session creation.
                auto *batch = dynamic_cast<OmemoBatchStorage *>(d->storage);
                QList<OmemoBatchStorage::Update> updates;
                QElapsedTimer timer;
                timer.start();
                QDomDocument outputDocument;
                auto outer = outputDocument.importNode(preparedOuter.documentElement(), true).toElement();
                outputDocument.appendChild(outer);
                if (protocol == OmemoProtocol::Legacy && legacyHasPayload) {
                    const auto body = outer.firstChildElement(QStringLiteral("body"));
                    if (!body.isNull())
                        outer.removeChild(body);
                    const auto html = outer.firstChildElement(QStringLiteral("html"));
                    if (!html.isNull())
                        outer.removeChild(html);
                }

                EncryptionMetadata metadata;
                auto *pending = batch ? &updates : nullptr;
                if (!appendBlock(outputDocument, protocol, plaintext, legacyHasPayload, primary, pending,
                                 metadata, guardedJob))
                    return;
                if (!legacy.isEmpty()) {
                    const auto body = inputDocument.documentElement().firstChildElement(QStringLiteral("body"));
                    if (!appendBlock(outputDocument, OmemoProtocol::Legacy, body.text().toUtf8(), true,
                                     legacy, pending, metadata, guardedJob))
                        return;
                }

                const auto encryptMs = timer.restart();
                if (batch) {
                    // Do not publish ciphertext or advance the in-memory sessions
                    // until the complete set is durable. No UI metadata changed.
                    if (updates.size() != readyTargets.size() || !batch->storeDevices(updates)) {
                        guardedJob->fail(EncryptionJob::Error::StorageError,
                                         QStringLiteral("Could not persist outgoing OMEMO sessions"));
                        return;
                    }
                    for (const auto &update : std::as_const(updates))
                        d->data.devices[update.owner][update.id] = update.device;
                }
                qCDebug(omemoTiming) << "devices" << readyTargets.size() << "batched" << bool(batch)
                                     << "wrapMs" << encryptMs << "commitMs" << timer.elapsed();

                const auto ns = protocolNamespace(protocol);
                // Message Processing Hints and EME are message-only extensions.
                // An IQ must have exactly one direct child payload; adding either
                // alongside OMEMO's <encrypted/> makes compliant IQ parsers reject
                // the stanza before its encrypted content can be decrypted.
                if (localName(outer) == QLatin1String("message")) {
                    // Preserve explicit ephemeral-message policy. Adding
                    // store alongside no-store/no-permanent-store is contradictory.
                    if (directChildNS(outer, QStringLiteral("store"), QLatin1String(HintsNs)).isNull()
                        && directChildNS(outer, QStringLiteral("no-store"), QLatin1String(HintsNs)).isNull()
                        && directChildNS(outer, QStringLiteral("no-permanent-store"),
                                         QLatin1String(HintsNs)).isNull())
                        outer.appendChild(
                            outputDocument.createElementNS(QLatin1String(HintsNs), QStringLiteral("store")));
                    if (directChildNS(outer, QStringLiteral("encryption"), QLatin1String(EmeNs)).isNull()) {
                        auto eme = outputDocument.createElementNS(QLatin1String(EmeNs),
                                                                  QStringLiteral("encryption"));
                        eme.setAttribute(QStringLiteral("namespace"), ns);
                        eme.setAttribute(QStringLiteral("name"), QLatin1String(OmemoName));
                        outer.appendChild(eme);
                    }
                }
                if (protocol == OmemoProtocol::Legacy && legacyHasPayload) {
                    auto fallback = outputDocument.createElement(QStringLiteral("body"));
                    fallback.appendChild(outputDocument.createTextNode(QStringLiteral(
                        "You received a message encrypted with OMEMO but your client does not support it.")));
                    outer.appendChild(fallback);
                }

                metadata.methodId = OmemoEncryption::methodId();
                metadata.protocolOnly = protocol == OmemoProtocol::Legacy && !legacyHasPayload;
                metadata.details.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));
                if (localName(outer) == QLatin1String("message"))
                    metadata.ciphertextFingerprint = OmemoEncryption::ciphertextFingerprint(outer);
                if (!omittedRecipients.isEmpty())
                    metadata.details.insert(QStringLiteral("uncoveredRecipients"), omittedRecipients);
                guardedJob->complete(outer, metadata);
            });
    }

    EncryptionJob *doDecrypt(const QDomElement &xml, const EncryptionContext &context) override
    {
        auto job = new EncryptionJob(this);
        auto d   = method_->d.get();
        if (!d->data.ownDevice) {
            job->fail(EncryptionJob::Error::NoSession, QStringLiteral("OMEMO local device is unavailable"));
            return job;
        }
        auto encryptedInfo = findOmemoElement(xml);
        // Select by addressed device before touching either session. Never
        // retry the other profile after a decryption or authentication error.
        const auto legacy = directChildNS(xml, QStringLiteral("encrypted"), QLatin1String(LegacyOmemoNs));
        if (!legacy.isNull() && encryptedInfo && encryptedInfo->protocol == OmemoProtocol::Omemo2
            && d->supportedProtocols.testFlag(OmemoProtocol::Legacy)
            && (!d->supportedProtocols.testFlag(OmemoProtocol::Omemo2)
                || recipientKey(*encryptedInfo, d->client->jid().bare(), d->data.ownDevice->id).isNull()))
            encryptedInfo = EncryptedElement { OmemoProtocol::Legacy, legacy };
        if (!encryptedInfo) {
            job->fail(EncryptionJob::Error::ProtocolError, QStringLiteral("Stanza does not contain OMEMO"));
            return job;
        }
        const auto protocol = encryptedInfo->protocol;
        if (!d->supportedProtocols.testFlag(protocol)) {
            job->fail(EncryptionJob::Error::Unsupported,
                      QStringLiteral("The incoming OMEMO wire profile is unavailable locally"));
            return job;
        }
        const auto encrypted      = encryptedInfo->element;
        const auto ns             = protocolNamespace(protocol);
        const auto header         = directChildNS(encrypted, QStringLiteral("header"), ns);
        const auto payloadElement = directChildNS(encrypted, QStringLiteral("payload"), ns);
        uint32_t   senderDevice   = 0;
        if (header.isNull() || !parsePositiveInt32(header.attribute(QStringLiteral("sid")), &senderDevice)) {
            job->fail(EncryptionJob::Error::ProtocolError, QStringLiteral("Malformed OMEMO encrypted stanza"));
            return job;
        }
        const Jid  outerSender(xml.attribute(QStringLiteral("from")));
        const bool isMuc = xml.attribute(QStringLiteral("type")) == QLatin1String("groupchat");
        if (!outerSender.isValid()) {
            job->fail(EncryptionJob::Error::AuthenticationFailed, QStringLiteral("OMEMO stanza has no valid sender"));
            return job;
        }
        Jid sender = outerSender;
        const bool routed = context.options.contains(OmemoRouteOption);
        if (routed) {
            if (context.isArchiveReplay() || xml.attribute(QStringLiteral("type")) != QLatin1String("chat")
                || outerSender.full() != context.options.value(OmemoRouteOption).toString()
                || context.recipients.size() != 1 || context.recipients.first().node().isEmpty()
                || context.recipients.first().compare(outerSender, false)) {
                job->fail(EncryptionJob::Error::AuthenticationFailed, QStringLiteral("Invalid OMEMO sender route"));
                return job;
            }
            sender = context.recipients.first();
        } else if (isMuc) {
            sender = Jid(context.options.value(QStringLiteral("mucRealSender")).toString());
            if (outerSender.resource().isEmpty() || !sender.isValid() || sender.node().isEmpty()
                || !sender.resource().isEmpty()) {
                job->fail(EncryptionJob::Error::AuthenticationFailed,
                          QStringLiteral("OMEMO groupchat sender has no verified real bare JID"));
                return job;
            }
        }

        const auto ourKey = recipientKey(*encryptedInfo, d->client->jid().bare(), d->data.ownDevice->id);
        if (ourKey.isNull()) {
            job->fail(EncryptionJob::Error::NoRecipients,
                      QStringLiteral("OMEMO stanza has no encrypted key for this device"));
            return job;
        }

        bool       keyOk        = false;
        const auto encryptedKey = base64Element(ourKey, &keyOk);
        QByteArray payload;
        bool       payloadOk = true;
        // Legacy AES-GCM can have zero ciphertext bytes; its authentication tag
        // travels with the encrypted key. An absent payload is still key transport.
        if (!payloadElement.isNull())
            payload = base64Element(payloadElement, &payloadOk, protocol == OmemoProtocol::Legacy);
        if (!keyOk || !payloadOk) {
            job->fail(EncryptionJob::Error::ProtocolError, QStringLiteral("OMEMO stanza contains invalid base64"));
            return job;
        }
        const bool keyExchange = protocol == OmemoProtocol::Legacy
            ? (ourKey.attribute(QStringLiteral("prekey")) == QLatin1String("true")
               || ourKey.attribute(QStringLiteral("prekey")) == QLatin1String("1"))
            : (ourKey.attribute(QStringLiteral("kex")) == QLatin1String("true")
               || ourKey.attribute(QStringLiteral("kex")) == QLatin1String("1"));

        EncryptionMetadata metadata;
        metadata.methodId       = OmemoEncryption::methodId();
        metadata.sender         = sender;
        metadata.senderDeviceId = senderDevice;
        metadata.details.insert(QStringLiteral("keyExchange"), keyExchange);
        metadata.details.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));

        QByteArray keyMaterial;
        uint32_t   messageCounter = 0;
        QByteArray ratchetKey;
        QString    cryptoError;
        bool       recoverySuggested = false;
        int        code = d->decryptKey(sender.bare(), senderDevice, protocol, keyExchange, encryptedKey, &keyMaterial,
                                        &messageCounter, &ratchetKey, &cryptoError, &recoverySuggested);
        if (code == SG_ERR_UNTRUSTED_IDENTITY && protocol == OmemoProtocol::Omemo2
            && d->ambiguousPins.contains(qMakePair(sender.bare(), senderDevice))
            && d->forgetPin(sender.bare(), senderDevice, protocol)) {
            // The device's own key exchange proves the shared pin wrong for it.
            code = d->decryptKey(sender.bare(), senderDevice, protocol, keyExchange, encryptedKey, &keyMaterial,
                                 &messageCounter, &ratchetKey, &cryptoError, &recoverySuggested);
        }
        if (code != SG_SUCCESS) {
            // Only a parsed ratchet message that reaches the cipher can
            // suggest session recovery. Malformed wire data is a protocol error.
            metadata.details.insert(QStringLiteral("signalError"), code);
            job->fail(recoverySuggested ? EncryptionJob::Error::SessionRecoverySuggested : signalErrorToJob(code),
                      cryptoError, metadata);
            return job;
        }

        QDomDocument restoredDocument;
        QDomElement  restoredStanza;
        bool         protocolOnly = false;
        if (protocol == OmemoProtocol::Legacy) {
            protocolOnly   = payloadElement.isNull();
            restoredStanza = restoredDocument.importNode(xml, true).toElement();
            restoredDocument.appendChild(restoredStanza);
            const auto encryptedCopy = directChildNS(restoredStanza, QStringLiteral("encrypted"), ns);
            if (!encryptedCopy.isNull())
                restoredStanza.removeChild(encryptedCopy);

            const auto modern = directChildNS(restoredStanza, QStringLiteral("encrypted"), QLatin1String(OmemoNs));
            if (!modern.isNull())
                restoredStanza.removeChild(modern);

            if (payloadElement.isNull()) {
                // A key transport message: its key and IV may key another channel (JET).
                const auto ivElement = directChildNS(header, QStringLiteral("iv"), ns);
                bool       ivOk      = false;
                const auto iv        = base64Element(ivElement, &ivOk);
                if (ivOk && iv.size() == 12 && keyMaterial.size() >= 16) {
                    metadata.details.insert(QLatin1String(TransportKeyDetail), keyMaterial.left(16));
                    metadata.details.insert(QLatin1String(TransportIvDetail), iv);
                }
            } else {
                const auto ivElement = directChildNS(header, QStringLiteral("iv"), ns);
                bool       ivOk      = false;
                const auto iv        = base64Element(ivElement, &ivOk);
                if (!ivOk || iv.size() != 12 || keyMaterial.size() < 16) {
                    job->fail(EncryptionJob::Error::ProtocolError,
                              QStringLiteral("Legacy OMEMO payload material is malformed"));
                    return job;
                }
                QByteArray key = keyMaterial.left(16);
                QByteArray tag;
                QByteArray encryptedPayload = payload;
                if (keyMaterial.size() > 16) {
                    tag = keyMaterial.mid(16);
                } else if (encryptedPayload.size() >= 16) {
                    tag = encryptedPayload.right(16);
                    encryptedPayload.chop(16);
                }
                if (tag.size() != 16) {
                    job->fail(EncryptionJob::Error::AuthenticationFailed,
                              QStringLiteral("Legacy OMEMO payload has no valid authentication tag"));
                    return job;
                }
                const auto decrypted = qcaAesGcm(false, key, iv, encryptedPayload, tag);
                if (!decrypted) {
                    job->fail(EncryptionJob::Error::AuthenticationFailed,
                              QStringLiteral("Legacy OMEMO payload authentication failed"));
                    return job;
                }
                const auto oldBody = restoredStanza.firstChildElement(QStringLiteral("body"));
                if (!oldBody.isNull())
                    restoredStanza.removeChild(oldBody);
                auto body = restoredDocument.createElementNS(restoredStanza.namespaceURI(), QStringLiteral("body"));
                body.appendChild(restoredDocument.createTextNode(QString::fromUtf8(decrypted->data)));
                restoredStanza.appendChild(body);
            }
        } else if (payloadElement.isNull()) {
            protocolOnly = true;
            if (keyMaterial.size() != 32 || keyMaterial != QByteArray(32, '\0')) {
                job->fail(EncryptionJob::Error::AuthenticationFailed,
                          QStringLiteral("Malformed empty OMEMO protocol message"));
                return job;
            }
            restoredStanza = restoredDocument.importNode(xml, true).toElement();
            restoredDocument.appendChild(restoredStanza);
            const auto encryptedCopy = directChildNS(restoredStanza, QStringLiteral("encrypted"), ns);
            if (!encryptedCopy.isNull())
                restoredStanza.removeChild(encryptedCopy);
        } else {
            QByteArray envelopeBytes;
            if (!d->decryptPayload(keyMaterial, payload, &envelopeBytes, &cryptoError)) {
                job->fail(EncryptionJob::Error::AuthenticationFailed, cryptoError);
                return job;
            }
            const auto envelopeDocument = Parser::parseDocument(envelopeBytes);
            if (envelopeDocument.documentElement().isNull()) {
                job->fail(EncryptionJob::Error::ProtocolError,
                          QStringLiteral("Decrypted OMEMO payload is not valid XML"));
                return job;
            }

            StanzaContentEncryption::Profile profile;
            profile.affixes = StanzaContentEncryption::RandomPadding | StanzaContentEncryption::From;
            // OMEMO §5.5.1 requires <to/> for MUC, even when the MUC
            // service rewrites the stanza's outer 'to' to our full JID.
            if (isMuc || routed || !xml.attribute(QStringLiteral("to")).isEmpty())
                profile.affixes |= StanzaContentEncryption::To;
            profile.minimumEnvelopeSize = d->minimumEnvelopeSize;

            // The MUC server rewrites the sender to room/nick. For SCE
            // verification we must compare the authenticated real sender
            // and the original room address. Keep the actual outer stanza
            // for delivery after verifying BOTH affixes.
            QDomDocument checkedDocument;
            QDomElement  checkedOuter = xml;
            if (isMuc || routed) {
                checkedOuter = checkedDocument.importNode(xml, true).toElement();
                checkedDocument.appendChild(checkedOuter);
                checkedOuter.setAttribute(QStringLiteral("from"), sender.bare());
                checkedOuter.setAttribute(QStringLiteral("to"), outerSender.bare());
            }
            QString sceError;
            auto restored = StanzaContentEncryption::restore(checkedOuter, envelopeDocument.documentElement(), profile,
                                                             &sceError);
            if (!restored) {
                job->fail(EncryptionJob::Error::AuthenticationFailed, sceError);
                return job;
            }
            restoredDocument = std::move(*restored);
            restoredStanza   = restoredDocument.documentElement();
            if (isMuc || routed) {
                restoredStanza.setAttribute(QStringLiteral("from"), outerSender.full());
                if (xml.hasAttribute(QStringLiteral("to")))
                    restoredStanza.setAttribute(QStringLiteral("to"), xml.attribute(QStringLiteral("to")));
                else
                    restoredStanza.removeAttribute(QStringLiteral("to"));
            }
        }

        auto       device          = d->data.devices.value(sender.bare()).value(senderDevice);
        auto       state           = device.protocols.value(protocol);
        const bool wasVerified = state.labelVerified;
        const bool firstForRatchet = !ratchetKey.isEmpty() && state.lastReceivedRatchetKey != ratchetKey;
        bool       deviceChanged   = false;
        if (firstForRatchet) {
            state.lastReceivedRatchetKey = ratchetKey;
            device.protocols.insert(protocol, state);
            deviceChanged = true;
        }
        // Incoming messages already give us the sender's authenticated identity key.  Use it to verify a label
        // learned from the OMEMO 2 device list before the UI asks the user to trust this device.
        const auto wireIdentity = d->wireIdentityFromStored(state.keyId, OmemoProtocol::Omemo2);
        if (protocol == OmemoProtocol::Omemo2 && !state.labelVerified && !state.label.isEmpty()
            && !state.labelSignature.isEmpty() && !wireIdentity.isEmpty()) {
            state.labelVerified = d->verifyDeviceLabel(wireIdentity, state.label, state.labelSignature);
            device.protocols.insert(protocol, state);
            deviceChanged = true;
        }
        if (deviceChanged) {
            const bool labelChanged = state.labelVerified != wasVerified;
            if (!d->setDevice(sender.bare(), senderDevice, device, labelChanged)) {
                job->fail(EncryptionJob::Error::StorageError, QStringLiteral("Could not persist OMEMO device state"));
                return job;
            }
        }
        if (!wireIdentity.isEmpty() && d->trustLevel(sender.bare(), wireIdentity) == EncryptionTrustLevel::Undecided
            && d->newIdentityTrust != EncryptionTrustLevel::Undecided) {
            if (!d->trustStorage->setTrustLevel(OmemoEncryption::methodId(), sender.bare(), wireIdentity,
                                                d->newIdentityTrust)) {
                job->fail(EncryptionJob::Error::StorageError, QStringLiteral("Could not persist OMEMO trust state"));
                return job;
            }
            emit method_->trustChanged(sender.bare(), wireIdentity, d->newIdentityTrust);
        }
        metadata.fullContentAuthenticated = protocol == OmemoProtocol::Omemo2 && !protocolOnly;
        metadata.senderKey    = wireIdentity;
        metadata.protocolOnly = protocolOnly;
        metadata.details.insert(QStringLiteral("trustLevel"),
                                static_cast<int>(d->trustLevel(sender.bare(), wireIdentity)));
        metadata.details.insert(QStringLiteral("empty"), protocolOnly);
        metadata.details.insert(QStringLiteral("ratchetCounter"), messageCounter);
        if (localName(xml) == QLatin1String("message") && !isMuc)
            metadata.ciphertextFingerprint = OmemoEncryption::ciphertextFingerprint(xml);
        job->complete(restoredStanza, metadata);

        if (protocol == OmemoProtocol::Omemo2) {
            const bool heartbeatRequired = firstForRatchet && messageCounter >= 53;
            if (!context.isArchiveReplay() && (keyExchange || heartbeatRequired)) {
                d->queueWork([method = method_, sender, senderDevice]() {
                    const auto d = method->d.get();
                    if (!d->pepConnected() || !d->data.ownDevice
                        || !d->data.ownDevice->registeredProtocols.testFlag(OmemoProtocol::Omemo2)
                        || !d->serverSupportsPublication(OmemoProtocol::Omemo2))
                        return;
                    // Keep the authenticated message source's resource when
                    // available. Bare-JID routing may deliver a single-device
                    // acknowledgement to unrelated resources (even ourselves
                    // for a sent Carbon from a sibling device). For MUC the
                    // verified real sender is bare; never use the occupant JID.
                    auto ack = method->sendEmptyMessage(sender, senderDevice);
                    if (!ack->success())
                        emit method->warning(
                            QStringLiteral("OMEMO key-exchange acknowledgement failed: %1").arg(ack->errorString()));
                    ack->deleteLater();
                });
            }
        }
        return job;
    }

private:
    OmemoEncryption *method_ = nullptr;
};

QString OmemoEncryption::methodId() { return QStringLiteral("omemo"); }
QString OmemoEncryption::namespaceUri() { return QString::fromLatin1(OmemoNs); }
QString OmemoEncryption::devicesNode() { return QString::fromLatin1(DevicesNode); }
QString OmemoEncryption::bundlesNode() { return QString::fromLatin1(BundlesNode); }
QString OmemoEncryption::legacyNamespaceUri() { return QString::fromLatin1(LegacyOmemoNs); }
QString OmemoEncryption::legacyDevicesNode() { return QString::fromLatin1(LegacyDevicesNode); }
QString OmemoEncryption::legacyBundleNode(uint32_t deviceId)
{
    return protocolBundleNode(OmemoProtocol::Legacy, deviceId);
}

QString OmemoEncryption::ciphertextFingerprint(const QDomElement &message)
{
    const auto encrypted = findOmemoElement(message);
    if (!encrypted)
        return {};
    QByteArray  serialized;
    QDataStream data(&serialized, QIODevice::WriteOnly);
    data.setVersion(QDataStream::Qt_5_0);
    if (!appendCiphertextElement(data, encrypted->element, 0))
        return {};
    // Canonical profile order, independent of server serialization. Preserve
    // historical fingerprints for messages containing just one profile.
    const auto legacy = directChildNS(message, QStringLiteral("encrypted"), QLatin1String(LegacyOmemoNs));
    if (encrypted->protocol == OmemoProtocol::Omemo2 && !legacy.isNull()
        && !appendCiphertextElement(data, legacy, 0))
        return {};
    return QString::fromLatin1(QCryptographicHash::hash(serialized, QCryptographicHash::Sha256).toHex());
}

QString OmemoEncryption::stanzaFingerprint(const QDomElement &stanza) const
{
    return ciphertextFingerprint(stanza);
}

OmemoEncryption::OmemoEncryption(Client *client, OmemoStorage *storage, EncryptionTrustStorage *trustStorage,
                                 QObject *parent) :
    OmemoEncryption(client, storage, trustStorage, OmemoProtocol::Omemo2 | OmemoProtocol::Legacy, parent)
{
}

OmemoEncryption::OmemoEncryption(Client *client, OmemoStorage *storage, EncryptionTrustStorage *trustStorage,
                                 OmemoProtocols profiles, QObject *parent) :
    EncryptionMethod(parent ? parent : client), d(std::make_unique<Private>(this, client, storage, trustStorage))
{
    d->supportedProtocols &= profiles;
    if (!client) {
        emit warning(QStringLiteral("OMEMO requires an XMPP Client"));
        return;
    }
    d->announcedFeatures = features();
    d->signedPreKeyMaintenance.setInterval(SignedPreKeyCheckInterval);
    connect(&d->signedPreKeyMaintenance, &QTimer::timeout, this, [this]() { d->maintainSignedPreKeys(); });
    client->encryptionManager()->registerMethod(this);
    connect(this, &OmemoEncryption::readyChanged, this, [this]() { d->updateProfileStates(); });
    connect(client, &Client::disconnected, this, [this]() {
        d->invalidatePep();
        d->updateProfileStates();
    });
    connect(client->serverInfoManager(), &ServerInfoManager::accountDiscoveryFinished, this,
            [this]() { d->updateProfileStates(); });
    connect(client->pubSubManager(), &PubSubManager::itemPublished, this,
            [this](const Jid &service, const QString &node, const PubSubItem &item) {
                std::optional<OmemoProtocol> protocol;
                if (node == devicesNode())
                    protocol = OmemoProtocol::Omemo2;
                else if (node == legacyDevicesNode())
                    protocol = OmemoProtocol::Legacy;
                if (!protocol || !d->pepConnected() || !service.isValid() || !service.resource().isEmpty())
                    return;

                d->acceptDeviceListEvent(service.bare(), *protocol, item.payload());
            });
    connect(client->pubSubManager(), &PubSubManager::eventReceived, this,
            [this](const Jid &service, const PubSubEvent &event) {
                if (!d->pepConnected() || !service.resource().isEmpty() || service.bare() != d->client->jid().bare())
                    return;
                const auto type = event.type();
                const auto node = event.node();
                if (type == PubSubEvent::Type::Configuration || type == PubSubEvent::Type::Delete)
                    d->configuredNodes.remove(node);
                if (!d->data.ownDevice)
                    return;
                const auto  id          = ownDeviceId();
                const auto &retractions = event.retractions();
                for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
                    if (node == protocolDevicesNode(protocol)
                        && (type == PubSubEvent::Type::Delete || type == PubSubEvent::Type::Purge)) {
                        d->acceptDeviceListEvent(service.bare(), protocol,
                                                 d->emptyDeviceList(protocol).documentElement());
                        continue;
                    }
                    auto &publication = d->publications[protocol];
                    if (node != protocolBundleNode(protocol, id) || !publication.bundlePublished)
                        continue;
                    const auto ownItem
                        = protocol == OmemoProtocol::Omemo2 ? QString::number(id) : QStringLiteral("current");
                    if (type == PubSubEvent::Type::Delete || type == PubSubEvent::Type::Purge
                        || std::any_of(retractions.cbegin(), retractions.cend(),
                                       [&ownItem](const auto &item) { return item.id() == ownItem; })) {
                        publication.bundlePublished = false;
                        d->refreshPublishedBundle(protocol);
                    }
                }
            });
}

OmemoEncryption::~OmemoEncryption() { d->invalidatePep(); }

QString                        OmemoEncryption::id() const { return methodId(); }
QString                        OmemoEncryption::name() const { return QStringLiteral("OMEMO"); }
EncryptionMethod::Capabilities OmemoEncryption::capabilities() const
{
    if (supportedProtocols().testFlag(OmemoProtocol::Omemo2))
        return XmppStanza | Groupchat | FullContent;
    return legacyGroupchatSupported() ? XmppStanza | Groupchat : Capabilities(XmppStanza);
}

EncryptionMethod::GroupchatRequirements OmemoEncryption::groupchatRequirements() const
{
    return MembersOnly | NonAnonymous | MemberJids;
}
EncryptedSession *OmemoEncryption::startSession(Capabilities caps, const EncryptionContext &context)
{
    if (!caps.testFlag(XmppStanza) || (caps & capabilities()) != caps)
        return nullptr;
    return new OmemoEncryptedSession(this, context);
}
Features OmemoEncryption::features() const
{
    Features result;
    if (d->profileState(OmemoProtocol::Omemo2) == ProfileState::Ready)
        result.addFeature(namespaceUri());
    if (d->supportedProtocols.testFlag(OmemoProtocol::Omemo2) && d->serverSupportsPublication(OmemoProtocol::Omemo2))
        result.addFeature(devicesNode() + QStringLiteral("+notify"));
    if (d->supportedProtocols.testFlag(OmemoProtocol::Legacy) && d->serverSupportsPublication(OmemoProtocol::Legacy))
        result.addFeature(legacyDevicesNode() + QStringLiteral("+notify"));
    return result;
}

bool OmemoEncryption::canDecrypt(const QDomElement &stanza) const
{
    const auto encrypted = findOmemoElement(stanza);
    return encrypted && (d->supportedProtocols.testFlag(encrypted->protocol)
        || (d->supportedProtocols.testFlag(OmemoProtocol::Legacy)
            && !directChildNS(stanza, QStringLiteral("encrypted"), QLatin1String(LegacyOmemoNs)).isNull()));
}

bool OmemoEncryption::isProtocolOnlyStanza(const QDomElement &stanza) const
{
    const auto encrypted = findOmemoElement(stanza);
    if (!encrypted)
        return false;
    // A key-only packet has no encrypted payload; an SCE payload can carry
    // user content without an outer body. Reject ambiguous envelopes.
    int encryptedCount = 0;
    for (auto child = stanza.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        const auto name = localName(child);
        if (name == QLatin1String("body") || name == QLatin1String("subject") || name == QLatin1String("html")
            || name == QLatin1String("reference") || name == QLatin1String("file-sharing"))
            return false;
        if (name == QLatin1String("encrypted"))
            ++encryptedCount;
    }
    if (encryptedCount != 1)
        return false;
    const auto headers = directChildrenNS(encrypted->element, QStringLiteral("header"),
                                          protocolNamespace(encrypted->protocol));
    if (headers.size() != 1 || headers.first().attribute(QStringLiteral("sid")).toUInt() == 0)
        return false;
    for (auto child = encrypted->element.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        if (child != headers.first())
            return false;
    }
    return true;
}

bool OmemoEncryption::fullContentAvailable(const Jid &peer) const
{
    return (protocolsFor(peer) & readyProtocols()).testFlag(OmemoProtocol::Omemo2);
}

EncryptionMethod::Availability OmemoEncryption::availability(const Jid &peer) const
{
    const auto unavailable = [this](OmemoProtocol protocol) {
        const auto state = profileState(protocol);
        return state == ProfileState::LocalUnavailable || state == ProfileState::ServerUnsupported;
    };
    if (unavailable(OmemoProtocol::Omemo2) && unavailable(OmemoProtocol::Legacy))
        return Availability::Unavailable;
    const auto ready      = readyProtocols();
    const auto advertised = d->advertisedProtocols(peer);
    if (advertised) {
        if (advertised & ready)
            return Availability::Available;
        if ((!advertised.testFlag(OmemoProtocol::Omemo2) || unavailable(OmemoProtocol::Omemo2))
            && (!advertised.testFlag(OmemoProtocol::Legacy) || unavailable(OmemoProtocol::Legacy)))
            return Availability::Unavailable;
        return Availability::Unknown;
    }

    // Missing caps information does not mean the recipient lacks OMEMO.
    // A cached active PEP device is sufficient to confirm availability.
    return (d->knownProtocolsFor(peer.bare()) & ready) ? Availability::Available : Availability::Unknown;
}

QString OmemoEncryption::checkMessageSend(const Jid &peer) const
{
    const auto ready = readyProtocols();
    if (!ready)
        return tr("No OMEMO profile is ready. Check the account's OMEMO setup.");
    // Use the peer's actual advertisement, not the intersection with local
    // support: a known remote-only profile must not be mistaken for unknown caps.
    const auto advertised = d->advertisedProtocols(peer);
    if (advertised && !(advertised & ready))
        return tr("No ready OMEMO profile is shared with the recipient.");
    return {};
}

OmemoProtocols OmemoEncryption::supportedProtocols() const { return d->supportedProtocols; }

OmemoEncryption::ProfileState OmemoEncryption::profileState(OmemoProtocol protocol) const
{
    return d->profileState(protocol);
}

OmemoProtocols OmemoEncryption::readyProtocols() const
{
    OmemoProtocols result;
    for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
        if (profileState(protocol) == ProfileState::Ready)
            result |= protocol;
    }
    return result;
}

OmemoProtocols OmemoEncryption::protocolsFor(const Jid &fullJid) const
{
    return supportedProtocols() & d->advertisedProtocols(fullJid);
}

std::optional<OmemoProtocol> OmemoEncryption::preferredProtocolFor(const Jid &fullJid) const
{
    return Private::preferredProtocol(protocolsFor(fullJid) & readyProtocols());
}

bool       OmemoEncryption::isReady() const { return d->ready; }
uint32_t   OmemoEncryption::ownDeviceId() const { return d->data.ownDevice ? d->data.ownDevice->id : 0; }
QByteArray OmemoEncryption::ownIdentityKey() const { return d->ownWireIdentity(OmemoProtocol::Omemo2); }
QByteArray OmemoEncryption::legacyFingerprint(const QByteArray &identityKey) const
{
    if (!d->signalContext || identityKey.size() != 32)
        return {};
    const auto stored = d->storedIdentityFromWire(identityKey, OmemoProtocol::Omemo2);
    // The legacy wire encoding has a DJB_TYPE prefix; fingerprints omit it.
    if (stored.size() != 33 || stored.at(0) != char(0x05))
        return {};
    return stored.mid(1);
}

QString    OmemoEncryption::ownDeviceLabel() const { return d->data.ownDevice ? d->data.ownDevice->label : QString(); }

QList<OmemoDeviceInfo> OmemoEncryption::devices(const Jid &owner) const
{
    QList<OmemoDeviceInfo> result;
    const auto             appendOwner = [this, &result](const QString                               &bare,
                                             const QHash<uint32_t, OmemoStorage::Device> &devices) {
        for (auto it = devices.cbegin(); it != devices.cend(); ++it) {
            for (auto state = it->protocols.cbegin(); state != it->protocols.cend(); ++state) {
                OmemoDeviceInfo info;
                info.owner     = Jid(bare);
                info.id        = it.key();
                info.protocol  = state.key();
                info.protocols = state.key();
                info.label = state.key() == OmemoProtocol::Omemo2 && state->labelVerified ? state->label : QString();
                info.active      = !state->removalFromDeviceListDate.isValid();
                info.hasSession  = !state->session.isEmpty();
                info.identityKey = d->wireIdentityFromStored(state->keyId, OmemoProtocol::Omemo2);
                info.trust       = d->trustLevel(bare, info.identityKey);
                result.append(info);
            }
        }
    };
    if (owner.isValid()) {
        const auto bare = owner.bare();
        appendOwner(bare, d->data.devices.value(bare));
    } else {
        for (auto it = d->data.devices.cbegin(); it != d->data.devices.cend(); ++it)
            appendOwner(it.key(), it.value());
    }
    return result;
}

EncryptionTrustLevels OmemoEncryption::acceptedSessionBuildingTrustLevels() const { return d->acceptedTrust; }
void OmemoEncryption::setAcceptedSessionBuildingTrustLevels(EncryptionTrustLevels levels) { d->acceptedTrust = levels; }
EncryptionTrustLevel OmemoEncryption::newIdentityTrustLevel() const { return d->newIdentityTrust; }
void OmemoEncryption::setNewIdentityTrustLevel(EncryptionTrustLevel level) { d->newIdentityTrust = level; }
EncryptionTrustLevel OmemoEncryption::trustLevel(const Jid &owner, const QByteArray &identityKey) const
{
    return d->trustLevel(owner.bare(), identityKey);
}
bool OmemoEncryption::setTrustLevel(const Jid &owner, const QByteArray &identityKey, EncryptionTrustLevel level)
{
    if (!d->trustStorage->setTrustLevel(methodId(), owner.bare(), identityKey, level))
        return false;
    emit trustChanged(owner.bare(), identityKey, level);
    return true;
}

int  OmemoEncryption::minimumEnvelopeSize() const { return d->minimumEnvelopeSize; }
void OmemoEncryption::setMinimumEnvelopeSize(int bytes) { d->minimumEnvelopeSize = std::max(0, bytes); }

EncryptionJob *OmemoEncryption::setUp(const QString &deviceLabel)
{
    auto *job = new EncryptionJob(this);
    if (!d->signalContext || d->supportedProtocols == OmemoProtocols()) {
        job->fail(JobError::Unsupported,
                  QStringLiteral("OMEMO is unavailable because its cryptographic backend did not initialize"));
        return job;
    }
    if (!d->pepConnected()) {
        job->fail(JobError::NetworkError, QStringLiteral("No active XMPP connection for OMEMO publication"));
        return job;
    }
    const auto start = [this, job, deviceLabel]() {
        if (job->isFinished())
            return;
        if (!d->serverSupportsPublication(OmemoProtocol::Omemo2)
            && (!d->supportedProtocols.testFlag(OmemoProtocol::Legacy)
                || !d->serverSupportsPublication(OmemoProtocol::Legacy))) {
            d->runProfileJobs(job, [this](OmemoProtocol protocol) { return d->setUpProfile(protocol); });
            return;
        }
        QString error;
        if (!d->ensureLocalKeyMaterial(deviceLabel, &error)) {
            job->fail(JobError::StorageError, error);
            return;
        }
        if (!d->signedPreKeyMaintenance.isActive())
            d->signedPreKeyMaintenance.start();
        d->runProfileJobs(job, [this](OmemoProtocol protocol) { return d->setUpProfile(protocol); });
    };

    auto *disco = d->client->serverInfoManager();
    if (disco->accountDiscovery() == ServerInfoManager::AccountDiscovery::InProgress) {
        d->discoveryWaiters.append(job);
        connect(disco, &ServerInfoManager::accountDiscoveryFinished, job, [this, job, start]() {
            d->discoveryWaiters.removeAll(job);
            start();
        });
    } else {
        start();
    }
    return job;
}

EncryptionJob *OmemoEncryption::refreshDevices(const Jid &owner, OmemoProtocol protocol, bool fetchBundles)
{
    auto job = new EncryptionJob(this);
    if (!d->supportedProtocols.testFlag(protocol)) {
        job->fail(EncryptionJob::Error::Unsupported,
                  QStringLiteral("The %1 OMEMO wire profile is unavailable locally").arg(protocolName(protocol)));
        return job;
    }
    const auto                    bare = owner.isValid() ? owner.bare() : d->client->jid().bare();
    const QPointer<EncryptionJob> guarded(job);
    d->fetchDeviceList(bare, protocol, [this, guarded, bare, protocol, fetchBundles](bool ok, const QString &error) {
        if (!guarded)
            return;
        if (!ok || !fetchBundles) {
            const auto result
                = ok ? JobError::None : (d->pepConnected() ? JobError::NetworkError : JobError::Cancelled);
            finishJob(guarded, result, error);
            return;
        }
        d->fetchBundleIdentities(d->activeDevicesFor(bare, protocol), protocol, 0,
                                 [guarded](JobError error, const QString &message) {
                                     if (guarded)
                                         finishJob(guarded, error, message);
                                 });
    });
    return job;
}

EncryptionJob *OmemoEncryption::refreshDevices(const Jid &owner, bool fetchBundles)
{
    return refreshDevices(owner, OmemoProtocol::Omemo2, fetchBundles);
}

EncryptionJob *OmemoEncryption::refreshBundle(const Jid &owner, uint32_t deviceId, OmemoProtocol protocol,
                                              bool buildSession)
{
    auto job = new EncryptionJob(this);
    if (!d->supportedProtocols.testFlag(protocol)) {
        job->fail(EncryptionJob::Error::Unsupported,
                  QStringLiteral("The %1 OMEMO wire profile is unavailable locally").arg(protocolName(protocol)));
        return job;
    }
    if (!owner.isValid() || deviceId == 0) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Invalid OMEMO bundle address"));
        return job;
    }
    const QPointer<EncryptionJob> guarded(job);
    d->fetchBundle(owner.bare(), deviceId, protocol, buildSession && !d->hasSession(owner.bare(), deviceId, protocol),
                   [guarded](bool ok, JobError error, const QString &message) {
                       if (guarded)
                           finishJob(guarded, ok ? JobError::None : error, message);
                   });
    return job;
}

EncryptionJob *OmemoEncryption::refreshBundle(const Jid &owner, uint32_t deviceId, bool buildSession)
{
    return refreshBundle(owner, deviceId, OmemoProtocol::Omemo2, buildSession);
}

EncryptionJob *OmemoEncryption::publishOwnBundle(OmemoProtocol protocol)
{
    if (const auto running = d->publications.value(protocol).bundle)
        return d->followJob(running);
    auto *worker = new EncryptionJob(this);
    if (!d->publicationAllowed(protocol, worker))
        return worker;
    auto *job                        = d->followJob(worker);
    d->publications[protocol].bundle = worker;
    d->updateProfileStates();

    const auto done = [this, worker, protocol](JobError error, const QString &message) {
        auto &publication = d->publications[protocol];
        publication.bundle.clear();
        publication.bundlePublished = error == JobError::None;
        if (publication.bundlePublished && d->data.ownDevice) {
            // ensureSignedPreKey does not rotate during a bundle publication.
            publication.publishedSignedPreKeyId = d->data.ownDevice->latestSignedPreKeyId;
            d->retireObsoleteSignedPreKeys();
        }
        publication.bundleFailed    = error != JobError::None && error != JobError::Cancelled;
        publication.unsupported |= error == JobError::Unsupported;
        d->updateProfileStates();
        worker->deleteLater();
        finishJob(worker, error, message);
    };
    d->prepareRegistration(protocol, [this, protocol, done](JobError error, const QString &message) {
        if (error != JobError::None) {
            done(error, message);
            return;
        }
        const auto id     = d->data.ownDevice->id;
        const auto node   = protocolBundleNode(protocol, id);
        const auto itemId = protocol == OmemoProtocol::Omemo2 ? QString::number(id) : QStringLiteral("current");
        d->publishPepItem(
            protocol, node, itemId, d->optionsFor(protocol, true),
            [this, protocol, id](QString *error) {
                const auto snapshot = d->ownDeviceLists.value(protocol);
                if (!d->data.ownDevice->registeredProtocols.testFlag(protocol)
                    && d->publications.value(protocol).checkedList != snapshot
                    && !Private::listedDevice(snapshot.documentElement(), id).isNull()) {
                    *error = QStringLiteral("The device id appeared in the OMEMO device list during registration");
                    return QDomDocument();
                }
                return d->makeBundleDocument(protocol, error);
            },
            done);
    });
    return job;
}

EncryptionJob *OmemoEncryption::publishOwnDevice(OmemoProtocol protocol) { return d->updateOwnDeviceList(protocol); }

EncryptionJob *OmemoEncryption::publishOwnBundle()
{
    auto *job = new EncryptionJob(this);
    d->runProfileJobs(job, [this](OmemoProtocol protocol) { return publishOwnBundle(protocol); });
    return job;
}

EncryptionJob *OmemoEncryption::publishOwnDevice()
{
    auto *job = new EncryptionJob(this);
    d->runProfileJobs(job, [this](OmemoProtocol protocol) { return publishOwnDevice(protocol); });
    return job;
}

EncryptionJob *OmemoEncryption::sanitizeOwnPep()
{
    auto *job = new EncryptionJob(this);
    if (profileState(OmemoProtocol::Omemo2) != ProfileState::Ready) {
        job->fail(JobError::NoSession, QStringLiteral("Set up OMEMO 2 before checking its published devices"));
        return job;
    }

    const QPointer<EncryptionJob> guarded(job);
    const auto                    self = d->client->jid().bare();
    d->ensureOwnDeviceList(OmemoProtocol::Omemo2, [this, guarded, self](bool listOk, const QString &listError) {
        if (!guarded)
            return;
        if (!listOk) {
            guarded->fail(JobError::NetworkError, listError);
            return;
        }

        auto       targets = d->activeDevicesFor(self, OmemoProtocol::Omemo2);
        const auto local   = qMakePair(self, ownDeviceId());
        if (!targets.contains(local))
            targets.append(local);
        auto step = std::make_shared<std::function<void(qsizetype)>>();
        *step     = [this, guarded, self, targets,
                 weakStep = std::weak_ptr<std::function<void(qsizetype)>>(step)](qsizetype index) {
            const auto step = weakStep.lock();
            if (!guarded || !step)
                return;
            if (index == targets.size()) {
                auto *publish = publishOwnDevice(OmemoProtocol::Omemo2);
                onJobFinished(publish, this, [guarded, publish]() {
                    publish->deleteLater();
                    if (guarded)
                        finishJob(guarded, publish->error(), publish->errorString());
                });
                return;
            }

            const auto id      = targets.at(index).second;
            const auto advance = [this, guarded, step, index](EncryptionJob *operation) {
                onJobFinished(operation, this, [guarded, operation, step, index]() {
                    operation->deleteLater();
                    if (!guarded)
                        return;
                    if (operation->success())
                        (*step)(index + 1);
                    else
                        guarded->fail(operation->error(), operation->errorString());
                });
            };
            d->requestBundle(
                self, id, OmemoProtocol::Omemo2,
                [this, guarded, self, id, index, step, advance](const std::optional<Private::Bundle> &bundle,
                                                                JobError error, const QString &message) {
                    if (!guarded)
                        return;
                    if (bundle) {
                        (*step)(index + 1);
                    } else if (id == ownDeviceId() && (error == JobError::None || error == JobError::ProtocolError)) {
                        advance(publishOwnBundle(OmemoProtocol::Omemo2));
                    } else if (error != JobError::None) {
                        guarded->fail(error, message);
                    } else {
                        // A missing OMEMO 2 item does not establish that the device is gone.
                        d->requestBundle(
                            self, id, OmemoProtocol::Legacy,
                            [this, guarded, id, index, step, advance](const std::optional<Private::Bundle> &legacy,
                                                                      JobError error, const QString &message) {
                                if (!guarded)
                                    return;
                                if (legacy)
                                    (*step)(index + 1);
                                else if (error != JobError::None)
                                    guarded->fail(error, message);
                                else
                                    advance(retireOwnDevice(id));
                            });
                    }
                });
        };
        (*step)(0);
    });
    return job;
}

EncryptionJob *OmemoEncryption::retireOwnDevice(uint32_t deviceId, OmemoProtocol protocol)
{
    auto *job = new EncryptionJob(this);
    if (!d->data.ownDevice || deviceId == 0) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Invalid OMEMO device id"));
        return job;
    }
    if (deviceId == d->data.ownDevice->id) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("The current OMEMO device cannot be retired"));
        return job;
    }

    job->deleteLater();
    return d->updateOwnDeviceList(protocol, deviceId);
}

EncryptionJob *OmemoEncryption::retireOwnDevice(uint32_t deviceId)
{
    auto *job = new EncryptionJob(this);
    if (!d->data.ownDevice || deviceId == 0) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Invalid OMEMO device id"));
        return job;
    }
    if (deviceId == d->data.ownDevice->id) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("The current OMEMO device cannot be retired"));
        return job;
    }

    const auto ownBare = d->client->jid().bare();
    const auto known   = d->data.devices.value(ownBare);
    const auto device  = known.constFind(deviceId);
    if (device == known.cend()) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("OMEMO device is not known for this account"));
        return job;
    }

    QList<OmemoProtocol> protocols;
    for (const auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
        if (Private::protocolActive(*device, protocol))
            protocols.append(protocol);
    }
    if (protocols.isEmpty()) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("OMEMO device is already retired"));
        return job;
    }

    auto publishNext = std::make_shared<std::function<void(qsizetype)>>();
    const std::weak_ptr<std::function<void(qsizetype)>> weakPublishNext = publishNext;
    *publishNext = [this, job, deviceId, protocols, weakPublishNext](qsizetype index) {
        const auto publishNext = weakPublishNext.lock();
        if (!publishNext) {
            job->fail(EncryptionJob::Error::Cancelled, QStringLiteral("OMEMO device retirement was cancelled"));
            return;
        }
        if (index == protocols.size()) {
            job->complete(QByteArray());
            return;
        }

        auto *child = retireOwnDevice(deviceId, protocols.at(index));
        onJobFinished(child, job, [job, child, index, publishNext]() {
            child->deleteLater();
            if (child->success())
                (*publishNext)(index + 1);
            else
                finishJob(job, child->error(), child->errorString());
        });
    };
    (*publishNext)(0);
    return job;
}

EncryptionJob *OmemoEncryption::prepareDecryptionRecovery(const EncryptionMetadata &metadata)
{
    auto                    job = new EncryptionJob(this);
    QPointer<EncryptionJob> guarded(job);
    d->resolveRecoveryTarget(
        metadata, false,
        [guarded](bool ok, EncryptionJob::Error error, const QString &message, const EncryptionMetadata &prepared) {
            if (!guarded)
                return;
            if (ok)
                guarded->complete(QByteArray(), prepared);
            else
                guarded->fail(error, message, prepared);
        });
    return job;
}

EncryptionJob *OmemoEncryption::recoverDecryption(const EncryptionMetadata &metadata)
{
    auto                    job = new EncryptionJob(this);
    QPointer<EncryptionJob> guarded(job);
    d->resolveRecoveryTarget(
        metadata, true,
        [this, guarded](bool ok, EncryptionJob::Error error, const QString &message,
                        const EncryptionMetadata &prepared) {
            if (!guarded)
                return;
            if (!ok) {
                guarded->fail(error, message, prepared);
                return;
            }

            const auto protocol = protocolFromName(prepared.details.value(QLatin1String(OmemoProtocolOption)));
            if (!protocol) {
                guarded->fail(EncryptionJob::Error::Unsupported,
                              QStringLiteral("OMEMO recovery context has no supported wire profile"), prepared);
                return;
            }
            auto exchange = sendProtocolMessage(prepared.sender, prepared.senderDeviceId, *protocol, true);
            if (exchange->success())
                guarded->complete(exchange->stanza(), exchange->metadata());
            else
                guarded->fail(exchange->error(), exchange->errorString(), prepared);
            exchange->deleteLater();
        });
    return job;
}

EncryptionJob *OmemoEncryption::sendProtocolMessage(const Jid &recipient, uint32_t deviceId, OmemoProtocol protocol,
                                                    bool requireKeyExchange)
{
    auto       job  = new EncryptionJob(this);
    const auto bare = recipient.bare();
    if (!d->data.ownDevice || !recipient.isValid() || bare.isEmpty() || deviceId == 0) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Invalid OMEMO protocol-message recipient"));
        return job;
    }
    if (!d->supportedProtocols.testFlag(protocol)) {
        job->fail(EncryptionJob::Error::Unsupported,
                  QStringLiteral("The requested OMEMO wire profile is unavailable locally"));
        return job;
    }
    if (!d->pepConnected() || !d->serverSupportsPublication(protocol)
        || !d->data.ownDevice->registeredProtocols.testFlag(protocol)) {
        job->fail(JobError::NoSession, QStringLiteral("The OMEMO wire profile is not registered for this connection"));
        return job;
    }
    if (!d->hasSession(bare, deviceId, protocol)) {
        job->fail(EncryptionJob::Error::NoSession, QStringLiteral("No existing OMEMO session for protocol message"));
        return job;
    }

    Private::EncryptedKey encryptedKey;
    QString               error;
    const QByteArray      keyMaterial = protocol == OmemoProtocol::Omemo2 ? QByteArray(32, '\0') : randomBytes(16);
    if (keyMaterial.isEmpty()) {
        job->fail(EncryptionJob::Error::CryptoError, QStringLiteral("Could not generate OMEMO protocol material"));
        return job;
    }
    const int code = d->encryptKey(bare, deviceId, protocol, keyMaterial, &encryptedKey, &error);
    if (code != SG_SUCCESS) {
        job->fail(signalErrorToJob(code), error);
        return job;
    }
    if (requireKeyExchange && !encryptedKey.keyExchange) {
        job->fail(EncryptionJob::Error::ProtocolError,
                  QStringLiteral("Rebuilt OMEMO session did not produce a pre-key message"));
        return job;
    }

    QDomDocument document;
    auto         message = document.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
    message.setAttribute(QStringLiteral("to"), recipient.resource().isEmpty() ? bare : recipient.full());
    if (d->client->jid().isValid())
        message.setAttribute(QStringLiteral("from"), d->client->jid().full());
    document.appendChild(message);

    const auto ns        = protocolNamespace(protocol);
    auto       encrypted = document.createElementNS(ns, QStringLiteral("encrypted"));
    auto       header    = document.createElementNS(ns, QStringLiteral("header"));
    header.setAttribute(QStringLiteral("sid"), QString::number(d->data.ownDevice->id));
    if (protocol == OmemoProtocol::Legacy) {
        const auto iv = randomBytes(12);
        if (iv.size() != 12) {
            job->fail(EncryptionJob::Error::CryptoError, QStringLiteral("Could not generate legacy OMEMO IV"));
            return job;
        }
        appendBase64(document, header, QStringLiteral("iv"), iv, ns);
        auto key = document.createElementNS(ns, QStringLiteral("key"));
        key.setAttribute(QStringLiteral("rid"), QString::number(deviceId));
        if (encryptedKey.keyExchange)
            key.setAttribute(QStringLiteral("prekey"), QStringLiteral("true"));
        key.appendChild(document.createTextNode(QString::fromLatin1(encryptedKey.data.toBase64())));
        header.appendChild(key);
    } else {
        auto keys = document.createElementNS(ns, QStringLiteral("keys"));
        keys.setAttribute(QStringLiteral("jid"), bare);
        auto key = document.createElementNS(ns, QStringLiteral("key"));
        key.setAttribute(QStringLiteral("rid"), QString::number(deviceId));
        if (encryptedKey.keyExchange)
            key.setAttribute(QStringLiteral("kex"), QStringLiteral("true"));
        key.appendChild(document.createTextNode(QString::fromLatin1(encryptedKey.data.toBase64())));
        keys.appendChild(key);
        header.appendChild(keys);
    }
    encrypted.appendChild(header);
    message.appendChild(encrypted);
    message.appendChild(document.createElementNS(QLatin1String(HintsNs), QStringLiteral("store")));
    // A key-exchange acknowledgement, heartbeat or recovery message targets
    // exactly one device. Carbon copies to sibling resources cannot decrypt
    // it. Keep store for offline delivery/MAM, but request no Carbon copies
    // (XEP-0280 and XEP-0334).
    message.appendChild(CarbonsManager::privateElement(document));
    message.appendChild(document.createElementNS(QLatin1String(HintsNs), QStringLiteral("no-copy")));
    auto eme = document.createElementNS(QLatin1String(EmeNs), QStringLiteral("encryption"));
    eme.setAttribute(QStringLiteral("namespace"), ns);
    eme.setAttribute(QStringLiteral("name"), QStringLiteral("OMEMO"));
    message.appendChild(eme);

    d->client->send(message);
    EncryptionMetadata metadata;
    metadata.methodId     = methodId();
    metadata.protocolOnly = true;
    metadata.details.insert(QStringLiteral("empty"), true);
    metadata.details.insert(QStringLiteral("keyExchange"), encryptedKey.keyExchange);
    metadata.details.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));
    job->complete(message, metadata);
    return job;
}

EncryptionJob *OmemoEncryption::sendEmptyMessage(const Jid &recipient, uint32_t deviceId)
{
    return sendProtocolMessage(recipient, deviceId, OmemoProtocol::Omemo2, false);
}

EncryptionJob *OmemoEncryption::encryptElement(const Jid &recipient, OmemoProtocol protocol, const QDomElement &content,
                                               const QList<uint32_t> &devices)
{
    auto job = new EncryptionJob(this);
    if (!recipient.isValid() || (protocol == OmemoProtocol::Omemo2 && content.isNull())) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Nothing to OMEMO-encrypt for this peer"));
        return job;
    }
    EncryptionContext context;
    context.recipients = { recipient };
    context.options.insert(QLatin1String(OmemoProtocolOption), protocolName(protocol));
    context.options.insert(QLatin1String(OmemoOwnDevicesOption), false);
    QVariantList deviceList;
    for (auto device : devices)
        deviceList.append(device);
    context.options.insert(QLatin1String(OmemoDevicesOption), deviceList);

    // The existing message path does the device lists, sessions and trust; the element travels in a
    // message that is never sent.
    QDomDocument wrapperDocument;
    auto         wrapper = wrapperDocument.createElement(QStringLiteral("message"));
    wrapper.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
    wrapper.setAttribute(QStringLiteral("to"), recipient.full());
    wrapperDocument.appendChild(wrapper);
    if (protocol == OmemoProtocol::Legacy) {
        if (!content.isNull()) {
            auto body = wrapperDocument.createElement(QStringLiteral("body"));
            body.appendChild(wrapperDocument.createTextNode(content.text()));
            wrapper.appendChild(body);
        }
    } else {
        wrapper.appendChild(wrapperDocument.importNode(content, true));
    }

    auto *session = startSession(XmppStanza, context);
    if (!session) {
        job->fail(EncryptionJob::Error::NoSession, QStringLiteral("Could not create OMEMO element session"));
        return job;
    }
    session->setParent(job);
    auto *inner  = session->encrypt(wrapper);
    auto  finish = [job, inner, protocol]() {
        const auto encrypted
            = inner->success() ? inner->stanza().firstChildElement(QStringLiteral("encrypted")) : QDomElement();
        if (!inner->success())
            job->fail(inner->error(), inner->errorString(), inner->metadata());
        else if (encrypted.isNull() || encrypted.namespaceURI() != protocolNamespace(protocol))
            job->fail(EncryptionJob::Error::CryptoError, QStringLiteral("OMEMO produced no encrypted element"));
        else
            job->complete(encrypted, inner->metadata());
    };
    if (inner->isFinished())
        finish();
    else
        connect(inner, &EncryptionJob::finished, job, finish);
    return job;
}

EncryptionJob *OmemoEncryption::decryptElement(const Jid &sender, const QDomElement &encrypted)
{
    auto job = new EncryptionJob(this);
    if (!sender.isValid() || encrypted.isNull() || encrypted.localName() != QLatin1String("encrypted")) {
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Not an OMEMO encrypted element"));
        return job;
    }
    QDomDocument wrapperDocument;
    auto         wrapper = wrapperDocument.createElement(QStringLiteral("message"));
    wrapper.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
    wrapper.setAttribute(QStringLiteral("from"), sender.full());
    wrapper.setAttribute(QStringLiteral("to"), d->client->jid().full());
    wrapper.appendChild(wrapperDocument.importNode(encrypted, true));
    wrapperDocument.appendChild(wrapper);

    auto *session = startSession(XmppStanza, {});
    if (!session) {
        job->fail(EncryptionJob::Error::NoSession, QStringLiteral("Could not create OMEMO element session"));
        return job;
    }
    session->setParent(job);
    auto *inner  = session->decrypt(wrapper);
    auto  finish = [job, inner]() {
        if (!inner->success()) {
            job->fail(inner->error(), inner->errorString(), inner->metadata());
            return;
        }
        const auto  restored = inner->stanza();
        const auto  protocol = protocolFromName(inner->metadata().details.value(QLatin1String(OmemoProtocolOption)));
        QDomElement content;
        if (protocol == OmemoProtocol::Legacy) {
            const auto body = restored.firstChildElement(QStringLiteral("body"));
            if (!body.isNull() && !inner->metadata().protocolOnly) {
                QDomDocument document;
                content = document.createElement(QStringLiteral("payload"));
                content.appendChild(document.createTextNode(body.text()));
                document.appendChild(content);
            }
        } else {
            for (auto child = restored.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
                if (!child.namespaceURI().isEmpty() && child.namespaceURI() != QLatin1String("jabber:client")) {
                    content = child;
                    break;
                }
            }
            if (content.isNull()) {
                job->fail(EncryptionJob::Error::ProtocolError, QStringLiteral("The OMEMO envelope has no content"));
                return;
            }
        }
        job->complete(content, inner->metadata());
    };
    if (inner->isFinished())
        finish();
    else
        connect(inner, &EncryptionJob::finished, job, finish);
    return job;
}

bool OmemoEncryption::resetAllLocally()
{
    if (!d->storage->resetAll())
        return false;
    d->data = d->storage->allData();
    d->invalidatePep();
    d->ambiguousPins.clear();
    d->updateReady();
    d->updateProfileStates();
    return true;
}

} // namespace XMPP
