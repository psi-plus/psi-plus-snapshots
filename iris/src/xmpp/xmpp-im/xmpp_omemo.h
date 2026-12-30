/*
 * xmpp_omemo.h - XEP-0384 OMEMO encryption method
 * Copyright (C) 2026 Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License
 * as published by the Free Software Foundation; either version 2.1
 * of the License, or (at your option) any later version.
 */

#ifndef XMPP_OMEMO_H
#define XMPP_OMEMO_H

#include <iris/iris_export.h>

#include <iris/xmpp-im/xmpp_encryption.h>
#include <iris/xmpp-im/xmpp_omemostorage.h>

#include <QList>

#include <functional>
#include <memory>
#include <optional>

namespace XMPP {

class Client;

struct OmemoDeviceInfo {
    Jid                  owner;
    uint32_t             id       = 0;
    OmemoProtocol        protocol = OmemoProtocol::Omemo2;
    QString              label;
    QByteArray           identityKey;
    EncryptionTrustLevel trust = EncryptionTrustLevel::Undecided;
    // Kept as a convenience flag for callers which already consume protocol
    // sets. devices() returns one record per wire profile, so this currently
    // contains exactly protocol.
    OmemoProtocols protocols;
    bool           active     = false;
    bool           hasSession = false;
};

/**
 * XEP-0384 OMEMO implementation for Iris.
 *
 * The method owns one Signal/Double-Ratchet engine and exposes multiple wire
 * profiles. OMEMO 2 (urn:xmpp:omemo:2) is the preferred profile; the legacy
 * eu.siacs.conversations.axolotl profile is retained for interoperability with
 * older Psi and other XEP-0384 0.3.x clients. Protocol selection for a concrete
 * online resource uses Iris' existing XEP-0030/entity-caps cache and therefore
 * operates on a full JID.
 *
 * OMEMO is an optional EncryptionMethod because its Double Ratchet backend,
 * libomemo-c, is GPLv3. Iris' generic encryption, SCE and PubSub APIs do not
 * depend on it. All cryptographic primitives requested by libomemo-c and all
 * OMEMO payload cryptography are provided exclusively through QCA.
 */
class IRIS_EXPORT OmemoEncryption final : public EncryptionMethod {
    Q_OBJECT
    Q_PROPERTY(bool legacyGroupchatSupported READ legacyGroupchatSupported CONSTANT)
public:
    explicit OmemoEncryption(Client *client, OmemoStorage *storage = nullptr,
                             EncryptionTrustStorage *trustStorage = nullptr, QObject *parent = nullptr);
    /** Restrict publication and message processing to the requested locally available profiles. */
    OmemoEncryption(Client *client, OmemoStorage *storage, EncryptionTrustStorage *trustStorage,
                    OmemoProtocols profiles, QObject *parent);
    ~OmemoEncryption() override;

    static QString methodId();

    static QString namespaceUri();
    static QString devicesNode();
    static QString bundlesNode();

    static QString legacyNamespaceUri();
    static QString legacyDevicesNode();
    static QString legacyBundleNode(uint32_t deviceId);

    /** Identifies the ciphertext independently of its stanza envelope. */
    static QString ciphertextFingerprint(const QDomElement &message);
    QString stanzaFingerprint(const QDomElement &stanza) const override;
    QString liveMessageKey(const QDomElement &stanza) const override;
    Jid prepareRoutedMessage(const Jid &address, const Jid &identity, EncryptionContext &operation) const override;

    QString               id() const override;
    QString               name() const override;
    Capabilities          capabilities() const override;
    GroupchatRequirements groupchatRequirements() const override;
    EncryptedSession     *startSession(Capabilities caps, const EncryptionContext &context) override;
    Features              features() const override;
    bool                  canDecrypt(const QDomElement &stanza) const override;
    bool                  isProtocolOnlyStanza(const QDomElement &stanza) const override;
    Availability          availability(const Jid &peer) const override;
    bool                  fullContentAvailable(const Jid &peer) const override;
    QString               checkMessageSend(const Jid &peer) const override;
    EncryptionJob        *prepareDecryptionRecovery(const EncryptionMetadata &metadata) override;
    EncryptionJob        *recoverDecryption(const EncryptionMetadata &metadata) override;

    /** Wire profiles usable with the currently available QCA provider. */
    OmemoProtocols supportedProtocols() const;
    /** Exposed at runtime so hosts can also run against older OMEMO 2-only room implementations. */
    bool legacyGroupchatSupported() const { return supportedProtocols().testFlag(OmemoProtocol::Legacy); }
    enum class ProfileState {
        ServerUnknown,
        LocalUnavailable,
        ServerUnsupported,
        NeedsSetup,
        Initializing,
        Ready,
        PublicationError
    };
    Q_ENUM(ProfileState)
    ProfileState   profileState(OmemoProtocol protocol) const;
    OmemoProtocols readyProtocols() const;
    /** Protocols advertised by a concrete online resource's cached disco info and usable locally. */
    OmemoProtocols protocolsFor(const Jid &fullJid) const;
    /** Preferred ready profile for sending to an online resource. */
    std::optional<OmemoProtocol> preferredProtocolFor(const Jid &fullJid) const;

    /** Local key material is available, independently of PEP publication. */
    bool       isReady() const;
    uint32_t   ownDeviceId() const;
    QByteArray ownIdentityKey() const;
    /** Convert a canonical OMEMO identity to the raw 32-byte legacy fingerprint.
     *  For display only; never use this representation as a trust-storage key. */
    QByteArray legacyFingerprint(const QByteArray &identityKey) const;
    QString    ownDeviceLabel() const;

    QList<OmemoDeviceInfo> devices(const Jid &owner = {}) const;

    EncryptionTrustLevels acceptedSessionBuildingTrustLevels() const;
    void                  setAcceptedSessionBuildingTrustLevels(EncryptionTrustLevels levels);
    EncryptionTrustLevel  newIdentityTrustLevel() const;
    void                  setNewIdentityTrustLevel(EncryptionTrustLevel level);
    EncryptionTrustLevel  trustLevel(const Jid &owner, const QByteArray &identityKey) const;
    bool                  setTrustLevel(const Jid &owner, const QByteArray &identityKey, EncryptionTrustLevel level);

    int  minimumEnvelopeSize() const;
    void setMinimumEnvelopeSize(int bytes);

    /**
     * Generate local identity/prekeys if needed and publish each supported profile
     * independently. The aggregate job fails if any profile fails, after all
     * operations finish. Metadata details include successfulProfiles (QStringList)
     * and profileErrors (QVariantMap), keyed by wire-profile name.
     */
    EncryptionJob *setUp(const QString &deviceLabel = {});

    /** Refresh a PEP device list and optionally learn the bundle identities without creating sessions. */
    EncryptionJob *refreshDevices(const Jid &owner, OmemoProtocol protocol, bool fetchBundles = false);
    /** OMEMO 2 compatibility overload. */
    EncryptionJob *refreshDevices(const Jid &owner, bool fetchBundles = false);

    /** Fetch one bundle and optionally build/update its protocol-specific session. */
    EncryptionJob *refreshBundle(const Jid &owner, uint32_t deviceId, OmemoProtocol protocol,
                                 bool buildSession = false);
    /** OMEMO 2 compatibility overload. */
    EncryptionJob *refreshBundle(const Jid &owner, uint32_t deviceId, bool buildSession = false);

    EncryptionJob *publishOwnBundle(OmemoProtocol protocol);
    EncryptionJob *publishOwnDevice(OmemoProtocol protocol);
    /** Publish all supported profiles independently, with aggregate metadata as in setUp(). */
    EncryptionJob *publishOwnBundle();
    EncryptionJob *publishOwnDevice();

    /**
     * Check the account's OMEMO 2 PEP device list and bundles.  A broken
     * bundle of the current device is republished. A device whose bundles
     * are confirmed missing in both profiles is removed from the device lists.
     */
    EncryptionJob *sanitizeOwnPep();

    /**
     * Remove one wire-profile record for a non-current device from this
     * account's published OMEMO device list. Its bundle is intentionally left
     * on the server: without a device-list entry it is no longer selected as
     * an encryption recipient.
     */
    EncryptionJob *retireOwnDevice(uint32_t deviceId, OmemoProtocol protocol);

    /**
     * Compatibility helper: retire every active wire-profile record which
     * happens to use this numeric id.
     */
    EncryptionJob *retireOwnDevice(uint32_t deviceId);

    /**
     * Send an empty OMEMO 2 protocol message to one existing Double Ratchet
     * session. Empty messages are an OMEMO 2 protocol-management primitive and
     * are not generated for the legacy profile.
     */
    EncryptionJob *sendEmptyMessage(const Jid &recipient, uint32_t deviceId);

    /**
     * Encrypt one element for a peer outside of a message, e.g. a DTLS fingerprint or a JET
     * transport key in a Jingle session (see docs/jingle-e2e.md).
     *
     * Only devices of @a recipient are targets, and only @a devices of them when not empty; the
     * account's own devices are not. The job's stanza() is the profile's <encrypted/> element.
     *
     * Legacy profile: the text of @a content is the payload, as the fingerprint of Conversations'
     * DTLS verification. A null @a content makes a key transport message; its 16-byte key and
     * 12-byte IV are returned in metadata().details as "transportKey" and "transportIv".
     * OMEMO 2: @a content is carried in an SCE envelope bound to both bare JIDs; it must not be null.
     */
    EncryptionJob *encryptElement(const Jid &recipient, OmemoProtocol protocol, const QDomElement &content,
                                  const QList<uint32_t> &devices = {});

    /**
     * Decrypt an <encrypted/> element of either profile from @a sender, as made by encryptElement()
     * or a compatible client. The job's stanza() is the content: for the legacy profile a
     * <payload/> element with the payload text, or a null element for a key transport message
     * (key and IV in details as above); for OMEMO 2 the element from the envelope. metadata()
     * gives the sender device, its identity key and details "trustLevel" (EncryptionTrustLevel).
     */
    EncryptionJob *decryptElement(const Jid &sender, const QDomElement &encrypted);

    /** Clear all local OMEMO state. Server-side PEP data is intentionally untouched. */
    bool resetAllLocally();

signals:
    void readyChanged(bool ready);
    void profileStateChanged(XMPP::OmemoProtocol protocol);
    void deviceChanged(const XMPP::Jid &owner, uint32_t deviceId);
    void deviceRemoved(const XMPP::Jid &owner, uint32_t deviceId);
    void trustChanged(const XMPP::Jid &owner, const QByteArray &identityKey, XMPP::EncryptionTrustLevel level);
    void warning(const QString &message);

private:
    EncryptionJob *sendProtocolMessage(const Jid &recipient, uint32_t deviceId, OmemoProtocol protocol,
                                       bool requireKeyExchange);

    friend class OmemoEncryptedSession;
    class Private;
    std::unique_ptr<Private> d;
};

} // namespace XMPP

Q_DECLARE_METATYPE(XMPP::OmemoDeviceInfo)
Q_DECLARE_METATYPE(XMPP::OmemoProtocol)
Q_DECLARE_METATYPE(XMPP::OmemoProtocols)

#endif // XMPP_OMEMO_H
