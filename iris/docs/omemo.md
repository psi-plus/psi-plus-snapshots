# Encryption and OMEMO in Iris

## Architecture

Iris has one encryption registry, `XMPP::EncryptionManager`. Encryption protocols are
runtime `EncryptionMethod` objects and advertise one or more capabilities:

- `XmppStanza` — XMPP stanza encryption. OMEMO implements this capability.
- `DataMessage` — an independent byte message processed at once.
- `DataStream` — incremental encryption/decryption with explicit finalization
  and stream authentication.

`EncryptionManager` is the authoritative registry of encryption methods and a session
factory. It selects methods by the **entire** requested set of capabilities, reports
method-specific peer availability, and closes sessions when their methods are
unregistered. It does not execute cryptographic operations or own stream state.

`EncryptionMethod` implements one protocol (such as OMEMO) and advertises its
capabilities and availability. Its `startSession()` creates an `EncryptedSession` for
a specific use. A session can support multiple capabilities simultaneously, e.g.
protecting Jingle signaling and the stream tied to it.

`EncryptedSession` owns the requested operation capabilities, active jobs, session
closing, and stream state. Its public `encrypt()`, `decrypt()`, `encryptChunk()`,
and `decryptChunk()` methods validate and track operations, delegating cryptography
to protected virtual `doEncrypt*` and `doDecrypt*` implementations. Chunk calls
are sequential; a final successful decryption is required for authentication, and
intermediate decrypted bytes must not be exposed as verified content.

Network-dependent methods may return an unfinished `EncryptionJob` while they
fetch key material. This keeps XMPP `Task` as the network primitive and avoids
making cryptographic session objects own network state. Psi may adapt plugin-provided
methods into this Iris registry and expose UI controls; encryption protocol policy
and processing belong in Iris.

### Lifetime and peer identity

`Client` does not maintain a parallel JID/resource table. An application installs
`Client::setIncomingEncryptedStanzaHandler()`: Iris passes an encrypted stanza,
method ID, operation context and purpose to the application, which chooses or
creates its own `EncryptedSession` and returns the decryption job. The
application may reuse sessions attached to existing contacts and MUC occupants,
or create operation-local sessions for unknown senders and archive replay.
Unresolved requests fail closed; Iris never creates provisional contacts.

The application creates/reuses stanza sessions using
`EncryptionManager::startSession()` and closes them on the corresponding
contact/resource/operation lifecycle. `EncryptionManager` remains the method
registry and session factory, and closes all sessions for an unregistered
method; it is not a conversation or resource directory.

Jingle and other protocols with a known operation owner **pass their bound
`EncryptedSession` explicitly**, rather than looking it up by JID. Method-only
outgoing calls use an operation-local session and close it when no longer needed.
Incoming Jingle IQs reach `JTPush` through the existing `Task` dispatcher and
are routed by (peer, sid). JET security is attached to the selected file-transfer
content during `Session::parseContentAddList()` and decrypted during
`FileTransfer::Application::prepare()`, not by a separate signaling pre-filter.
DTLS fingerprint verification is performed by the selected ICE transport
after parsing the content and before using the peer fingerprint, via the
Jingle manager's optional `OmemoDtlsVerification` service. No DTLS filter
rescans the complete Jingle XML, and there is no global (peer, sid) cache
of pending DTLS authentication or JET keys.

A long-lived session's `context()` identifies its peer and defaults, but
`encrypt(stanza, operationContext)` and `decrypt(stanza, operationContext)`
merge a separate immutable context for **each** stanza. This is essential for
overlapping asynchronous work: replies (`replyTo`), MUC sender identity, and
forwarded carbons cannot mutate a shared session-wide context or leak into
subsequent messages. Method and plugin implementations receive the merged
context for that operation.

OMEMO's actual Double Ratchet sessions remain in the libsignal storage by
bare JID **and device ID** (separate for legacy and OMEMO 2). They survive
the lifetime of any application-owned stanza `EncryptedSession`, which must
neither replace nor reset those underlying ratchets.

OMEMO does **not** claim `DataMessage` or `DataStream`: using the Double Ratchet to
bulk-encrypt a file or media stream is the wrong layer. A file-encryption method (for
example an XEP-0454 implementation) can later implement `DataMessage`/`DataStream`,
while OMEMO transports/authenticates its key material in an encrypted stanza.

## XEP-0420

`StanzaContentEncryption` is independent of OMEMO. It splits a stanza into a
server-visible shell and an encrypted SCE envelope and, after decryption, restores
only the allowed application content. Server-processed elements received inside the
encrypted envelope are discarded. The random-padding fixed minimum is an
implementation profile setting; the XEP only fixes the extra random range.

## PubSub / PEP

`PubSubManager` provides reusable Iris tasks for item retrieval, publication,
retraction, node creation and node configuration. It also observes PEP event
messages without consuming them. OMEMO uses it for the device-list and bundle nodes;
application protocols such as AnyKeep synchronization can use exactly the same
manager.

Psi starts publication after the existing `ServerInfoManager` account
discovery completes. A successful response describes the PEP service at the
account's bare JID. A failed discovery leaves the capabilities unknown. An
account that advertises PEP but offers neither evidence of multi-item storage
nor a way to configure it is unsuitable for OMEMO 2 bundle publication.
Either profile can use the standard publishing and node configuration paths
advertised by the service. [XEP-0163](https://xmpp.org/extensions/xep-0163.html)
[XEP-0060](https://xmpp.org/extensions/xep-0060.html)

The OMEMO 2 bundle node needs a separate item per device and open access.
Iris uses `pubsub#max_items=max` as a publication precondition, or verifies
and applies the required node configuration before publishing through the
owner path. A PubSub precondition error can trigger configuration repair.
Other failures, such as a generic resource constraint, end the attempt.
Legacy uses a bundle node per device. Iris requests open access for legacy
lists and bundles when the service advertises a configuration path.
On older PEP services the legacy profile can use regular PEP publication
under the service's existing access policy. The usual PEP default grants
access to presence subscribers. [XEP-0384](https://xmpp.org/extensions/xep-0384.html)
[Legacy XEP-0384](https://xmpp.org/extensions/attic/xep-0384-0.3.0.html)

Each device list is one logical item. Iris requests the latest item and
accepts alternate item IDs. Its publications use `current`. Concurrent
requests for a bare JID and profile share an IQ. A valid PEP notification
satisfies pending readers and supersedes the outstanding IQ. A confirmed
missing node or item is an empty snapshot. Other retrieval errors leave
the stored list intact and prohibit writes based on that error.

List updates start from the latest available snapshot. A local entry with a
matching label and, for OMEMO 2, a valid signature needs no item publication.
When an update is necessary, Iris copies the other devices' published
metadata, including labels whose signatures have yet to be verified.
Before an asynchronous write or retry Iris builds its payload from the
current snapshot. A SET result only updates the cache if a newer PEP
notification has yet to arrive. Full disconnect invalidates the network
state and cancels active Tasks. Successful stream resumption preserves the
logical session. [XEP-0198](https://xmpp.org/extensions/xep-0198.html)

## OMEMO implementation

`OmemoEncryption` is one OMEMO engine with two wire profiles:

- `OmemoProtocol::Omemo2` — `urn:xmpp:omemo:2`, SCE and the current OMEMO payload format.
- `OmemoProtocol::Legacy` — `eu.siacs.conversations.axolotl`, for interoperability with
  Psi's historical OMEMO plugin and other XEP-0384 0.3.x clients.

Both profiles share local identity keys, signed prekeys, one-time prekeys, trust policy and
high-level orchestration. They deliberately keep independent remote Double-Ratchet session
blobs because the Signal protocol generations on the wire are different. `libomemo-c` 0.5.1
is the X3DH/Double-Ratchet backend for both profiles.

Signed prekeys rotate every 14 days, checked at setup and hourly while connected.
The persisted replacement is selected before publication without changing the
identity key, device ID or established sessions. Retired private keys remain
usable for delayed key exchanges for at least 14 days after the replacement
bundle has been acknowledged for every profile that might have advertised
the old key. Failed publication neither starts the grace period nor removes
old key material. Storage implementations must preserve the
`SignedPreKeyPair::retiredAt` timestamp; when unavailable, Iris conservatively
retains the key until it can confirm publication again.

OMEMO 2 is the baseline profile. Legacy support is enabled at runtime only when the active QCA
provider supplies AES-128-GCM. `supportedProtocols()` reports local
cryptographic support, and `isReady()` reports the presence of local key
material. `profileState()` and `readyProtocols()` report network readiness.
Each ready profile has published a usable bundle and synchronized its
announcement for this session. `setUp()` reports partial results through
`successfulProfiles` and `profileErrors` in the aggregate job metadata.

Incoming and archived decryption use the local engine and ratchets.
Outgoing protocol selection also considers the ready profile set. Entity
caps advertise the OMEMO 2 namespace when that profile is ready, and
announce device-list notification interests for locally supported profiles
while publication remains possible. Iris invalidates the caps hash when
those features change and Psi refreshes available presence.
[XEP-0115](https://xmpp.org/extensions/xep-0115.html)

All cryptographic primitives requested through libomemo-c's crypto-provider API and
all OMEMO payload cryptography go through QCA:

- cryptographically secure random bytes;
- SHA-512;
- HMAC-SHA-256;
- RFC 5869 HKDF-SHA-256 (built from QCA HMAC);
- AES-CBC with PKCS#7 padding;
- AES-CTR without padding;
- AES-128-GCM for the legacy OMEMO payload profile.

Iris itself does not call OpenSSL for OMEMO. The selected QCA provider may of course
be the QCA OpenSSL provider. Curve/XEdDSA/Double-Ratchet operations are internal to
libomemo-c; its symmetric/hash callbacks are backed by QCA.

`libomemo-c` is GPLv3, therefore OMEMO is an optional Iris build component. Generic
encryption, SCE, trust-storage and PubSub APIs remain available without it.

## Building

Enable OMEMO with:

```sh
cmake -S . -B build -DUSE_QT6=ON -DIRIS_ENABLE_OMEMO=ON
cmake --build build
```

By default Iris builds `protobuf-c` and `libomemo-c` as static external projects.
Use `-DIRIS_BUNDLED_OMEMO_C=OFF` to use a system `libomemo-c >= 0.5.1` found via
pkg-config. Local source trees can be supplied with `IRIS_OMEMO_C_SOURCE_DIR` and
`IRIS_PROTOBUF_C_SOURCE_DIR`.

The bundled dependency build forwards the active CMake toolchain/sysroot, Apple
architectures, Android ABI/API/NDK and Qt host paths. The bundled QCA build does the
same and always uses the `psi-im/qca` fork. On Android Iris selects the matching
per-ABI Qt/KDAB `android_openssl` bundle without consulting host pkg-config and
exports `iris_deploy_android_openssl(target...)` so an application can package the
matching runtime libraries. On iOS the old Homebrew OpenSSL fallback is disabled; a
cross-compiled OpenSSL root/provider must be supplied by the toolchain.

The build plumbing is therefore cross-compile-aware for Linux, Haiku, Windows,
macOS, Android and iOS, but Android/iOS still need real device/CI validation before
we call those platforms tested.

## Storage and trust

`OmemoStorage` is synchronous because libomemo-c's storage callbacks are synchronous.
A production implementation should use an in-memory authoritative state and persist
mutations atomically. `MemoryOmemoStorage` is only for tests/ephemeral clients.

Identity trust is intentionally separate in `EncryptionTrustStorage`. The Double
Ratchet layer rejects a changed identity key for an already known device, while the
application decides whether a newly learned fingerprint is automatically trusted,
manual, authenticated or distrusted.

The local device ID and identity are shared. Before announcing a new ID,
each profile checks its own current list. Storage records the profiles
that may have attempted an announcement and those whose registration
completed. A collision can change an unused ID. Once any profile could
have published the ID, a later collision blocks the affected profile and
preserves the shared identity and sessions. On restart an unfinished
profile checks its list again. An existing entry is accepted when the
account's stored bundle proves ownership, or when an absent OMEMO 2 bundle
can be restored using a locally signed label. An identity loaded from an
older store also follows this ownership check. Psi persists the flags
atomically with the identity in the existing SQLite key-value table.

For an AnyKeep-style explicit recovery flow, set new identities to undecided before
fetching/building sessions:

```cpp
omemo.setNewIdentityTrustLevel(XMPP::EncryptionTrustLevel::Undecided);
```

Use `refreshDevices(..., true)` or `refreshBundle()` to learn fingerprints
and verify labels. Approval via `setTrustLevel()` allows the sending path
to build a session when needed. An explicit recovery operation can rebuild
the affected session and send a new key exchange.

## Basic use

```cpp
XMPP::MemoryOmemoStorage storage;              // replace with persistent storage
XMPP::MemoryEncryptionTrustStorage trust;      // replace with persistent trust DB
XMPP::OmemoEncryption omemo(client, &storage, &trust, client);

omemo.setNewIdentityTrustLevel(XMPP::EncryptionTrustLevel::Undecided);
auto setup = omemo.setUp(QStringLiteral("AnyKeep desktop"));
```

For OMEMO 2, arbitrary stanzas supported by SCE can be encrypted. When a concrete online
resource is known, pass its **full JID** in the encryption context. Iris uses its existing
XEP-0030/entity-caps cache to negotiate a ready profile for that resource and prefers OMEMO 2
when both profiles are usable:

```cpp
XMPP::EncryptionContext context;
context.recipients = { peerFullJid };  // e.g. user@example.org/Psi+
auto job = client->sendEncrypted(stanza, XMPP::OmemoEncryption::methodId(), context);
```

Legacy OMEMO is message-only. A full JID advertising
`eu.siacs.conversations.axolotl.devicelist+notify` selects the legacy profile; a resource
advertising `urn:xmpp:omemo:2` or `urn:xmpp:omemo:2:devices+notify` selects OMEMO 2. The
selection is also recorded in `EncryptionMetadata::details["omemoProtocol"]`, so deferred
replies retain the same wire profile.

If no full resource is available, Iris considers the peer's known PEP
devices and prefers a ready OMEMO 2 profile when discovery has no answer.
An explicitly selected profile, through `EncryptionContext::options["omemoProtocol"]`
or deferred reply metadata, requires that profile to be ready. A missing
usable profile fails the encryption job.

Incoming encrypted stanzas are decrypted before normal Iris task dispatch.
`Task::encryptionMetadata()` is valid while the decrypted stanza is being dispatched.
Copy it if a reply is deferred. For an encrypted IQ request this permits a response
to be routed back to the original sender device:

```cpp
auto metadata = *encryptionMetadata();
// ...later...
client->replyEncrypted(reply, metadata);
```

Successful message encryption and direct message decryption provide
the generic `EncryptionMetadata::ciphertextFingerprint` field.
`EncryptionMethod::stanzaFingerprint()` (also available as the OMEMO-specific
static helper `OmemoEncryption::ciphertextFingerprint()`) computes
the same value from an archived encrypted element even if the outer stanza ID
or addresses differ. The application can use the value to find its existing
plaintext within the same conversation before attempting archive decryption.

MUC encryption defaults to OMEMO 2 with SCE. Set the per-send
`EncryptionContext::options["omemoProtocol"]` to `"legacy"` or `"omemo2"` to
select one format. Check the `legacyGroupchatSupported` property when running
against older Iris installations. An unknown or unready profile fails the send.
Legacy rooms support a message body only. Corrections and operations requiring
full-content encryption fail, and unrelated extensions are stripped.

`EncryptionContext::recipients` must
contain the real bare JIDs whose devices are intended recipients. The
stanza's `to` may remain the room JID.

The MUC manager keeps its most recent confirmed self echoes in memory for the
XMPP session, including across a room leave and rejoin. A historical copy must
match the room, original occupant, ciphertext fingerprint and any known room
archive ID. The same lookup serves join history and application MAM replay.
Messages carrying `no-store` are released after live reflection.

## Protocol lifecycle handled by Iris

Iris publishes bundles for usable profiles at login. That SET also
restores a missing bundle and avoids a mandatory bundle GET at every login.
PreKey consumption and replenishment refresh each usable bundle
independently. An own PEP removal notification can also trigger a repair.
Psi exposes explicit publication and PEP diagnostics in the security
settings.

Iris handles empty OMEMO session-management messages and live
key-exchange acknowledgements, including the XEP-0384 heartbeat at
counter 53 or greater on the first message for a ratchet key.

## Experimental PQ-OMEMO (Monocles)

Configure with `-DIRIS_ENABLE_PQOMEMO=ON` and point `CMAKE_PREFIX_PATH` at
the matching [PQOmemo SDK](https://github.com/psi-im/pqomemo). The SDK is
AGPL-3.0-only. This option defaults to off. OpenSSL 3 with KMAC-256 and
AES-256-GCM is required. Rust is only used when building the SDK from source.
Linux CI installs the released shared library and development package. It verifies
the tag commit and each package SHA-256 against `dependencies.lock.json`.
The Debian and Ubuntu builds enable PQ-OMEMO with libpqomemo-dev. The
shared Iris library carries the runtime dependency on libpqomemo0.

The implementation targets the [Monocles proto-XEP 0.0.16](https://codeberg.org/monocles/monocles_chat/src/branch/master/docs/proto-xep-omemo-pqxdh.md).
It is an independent, explicitly selected `EncryptionMethod` with method ID
`urn:monocles:omemo-pq:1`. Classical OMEMO and Legacy keep their existing
device IDs, identities, PEP nodes and session selection. PQ never retries
a message on either classical profile.

1. Create one `XMPP::PqOmemoEncryption` per account, with an
   `EncryptionTrustStorage` and a synchronous atomic snapshot writer.
   Keep the trust store alive for the lifetime of the method. Protect the
   snapshot as secret, authenticated local data. Serialize operations on the
   client thread. Never pass network data to `setup`. Pass an empty byte
   array only when intentionally creating a new device. A failed write must
   leave the old snapshot intact. No ciphertext or plaintext is released
   until the write succeeds.
2. Register it with `client->encryptionManager()->registerMethod(method)`.
   Call `publish(client)` at login and regularly for rotation, and again when
   a receive job reports `details["bundleChanged"]`. Inspect the returned
   jobs for PEP failures. Refresh the local and peer lists at login and on
   device-list changes using `refresh(client, owner)`.
3. Verify the 64-byte hybrid fingerprints out of band. Discovery returns
   candidate fingerprints in `details["fingerprints"]` by decimal device ID.
   Treat them as untrusted until verified. Record `Authenticated` or
   `ManuallyTrusted` under this method ID and bare JID and refresh again.
   Failed refresh blocks sending to stale device sets.
4. Request `XmppStanza | FullContent` sessions through the manager. For MAM
   replay pass the trusted server timestamp as a QDateTime under
   `options["archiveTimestamp"]` and set the archive replay flag.

The first integration supports direct messages and other devices on the
same account. It does not implement MUC, automatic healing/heartbeat sends,
or an end-user trust UI. Tests cover protocol vectors, in-memory PEP and a live
Prosody exchange with two accounts, three devices and sent and received
Carbons. Interoperability with an
external Monocles client still needs validation before production use.
