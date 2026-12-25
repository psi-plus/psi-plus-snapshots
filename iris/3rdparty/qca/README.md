# QCA3 — Qt Cryptographic Architecture 3

**QCA3 (QCA 3.x)** is an open-source, general-purpose C++ cryptography library for Qt 5 and Qt 6. It is the independently maintained ABI-major-3 fork of [KDE QCA](https://invent.kde.org/libraries/qca), with an extensible provider architecture and native cryptographic backends. It is not an official KDE QCA 3 release.

[Project website](https://psi-im.github.io/qca/) · [Releases and SDKs](https://github.com/psi-im/qca/releases) · [Installation](INSTALL) · [Issues](https://github.com/psi-im/qca/issues)

## Why QCA3?

QCA3 retains QCA2's provider-based Qt/C++ API for cryptographic primitives, keys, certificates, secure memory, TLS, SASL and other security services. The following are extensions and improvements over the upstream QCA 2.x line:

- **Secure peer-to-peer transport.** Working DTLS in the OpenSSL and Windows Schannel providers, including datagram boundaries and MTU handling, plus DTLS-SRTP (RFC 5764) profile negotiation and key export. These extensions provide the cryptographic transport foundation for WebRTC-style audio/video calls and SCTP data channels, including P2P file transfer.
- **TLS service identity and protocol selection.** `Certificate::matchesServiceIdentity()` checks DNS, IP and optional service names in subjectAltName separately from chain validation. OpenSSL and WinCrypto expose RFC 4985 SRV names. On supported OpenSSL and Schannel builds, stream clients can call `TLS::setApplicationProtocols()` before connecting and read `negotiatedApplicationProtocol()` after the handshake. Check the setter's return value if ALPN is required. Providers without ALPN support return false. Rebuild TLS provider plugins with the updated `TLSContext` header.
- **Modern authentication.** TLS channel binding (including TLS 1.3 exporter binding where supported) and SCRAM-SHA-1/256/384/512 with their channel-binding (+PLUS) variants through Cyrus SASL.
- **Native Windows cryptography without OpenSSL.** The legacy CryptoAPI-based WinCrypto provider has been rewritten around CNG, Crypt32 and Schannel. It now supports a much wider range of operations, including AES-GCM, RSA, DSA, certificate validation, stream TLS and DTLS. Native-only builds can use Cyrus SASL without linking OpenSSL.
- **Expanded cryptographic API.** SHA-3 and BLAKE2b hashing, Ed25519 key generation, signing, verification and PEM/DER key I/O in the OpenSSL provider. Qt 6 also gains a QByteArrayView hash-input overload.
- **Android system trust.** Use Android's system certificate store through the platform TrustManagerFactory rather than relying on a certificate bundle copied from the build host.
- **Independent ABI and deployment.** Distinct library, header, tool and provider paths and incompatible-plugin rejection before loading allow QCA3 to coexist with QCA2. Ready-to-use SDK archives and selected Linux DEB packages simplify deployment.
- **Reliability and security maintenance.** Fixes for key-store initialization deadlocks, TLS/DTLS state handling, protected-memory allocation and provider resource lifetime. Continued OpenSSL compatibility work, including OpenSSL 4.x, cross-platform CI and interoperability regression tests.

QCA3 also provides provider-independent Argon2id password-based key derivation, including a portable fallback; native finite-field DH in the Windows provider; and Linux ASan/LSan/UBSan and TSan test coverage. See the [changelog](CHANGELOG.md) for release-specific changes.

DTLS-SRTP exports keying material; SRTP/SRTCP packet protection, ICE and SCTP are outside QCA's scope. The available operations depend on the provider, platform and version. Applications should query QCA capabilities at runtime and handle unsupported operations explicitly. See the [Windows provider audit](docs/wincrypto-audit.md) and [native DH limitations](plugins/qca-wincrypto/DH.md).

## TLS provider capabilities

Query `TLS::supportsFeature(TLSFeature::…)` on the actual stream or datagram object.
Check configuration results before connecting. Changes to the provider ABI require
rebuilding all provider plugins together with QCA. The plugin interface ID
is now `com.affinix.qca.Plugin/3.0` so older binaries are rejected before loading.

| Operation | OpenSSL provider | Windows Schannel |
| --- | --- | --- |
| Server ALPN | Stream TLS with native ALPN selection | Unavailable |
| Client and server OCSP stapling | Stream TLS with the native OCSP verification API | Unavailable |
| Explicit protocol range | TLS 1.2–1.3 where available, DTLS 1.2 | TLS 1.2–1.3 subject to system policy, DTLS 1.2 |
| Stream group selection | Native groups, including hybrid groups when available | System policy |
| Negotiated group and peer handshake signature | Reported separately when supported by the SDK | Unavailable |
| Explicit client session tickets | Stream TLS on builds with session duplication and resumability checks | OS-managed caching only |
| Keying material exporter | TLS and DTLS | Native keying material attributes where available |

Set `setServerApplicationProtocols()` before starting a server. Server order
wins. Optional negotiation allows missing or disjoint client offers. Required
negotiation rejects both. Check `negotiatedApplicationProtocol()` after success.

OCSP stapling is off by default. Use `setOcspResponse()` on the server with
a current DER response for its leaf. On the client, `setOcspPolicy(IfPresent)`
permits a missing staple and `Required` rejects it. Both policies force a full
handshake and reject invalid, stale, unknown or revoked responses. The OpenSSL
provider uses the configured trust store, allows five minutes of clock skew
and limits responses without nextUpdate to seven days. No responder is queried.
Check `ocspStatus()` for diagnostics and authenticate the peer as usual.

An empty group policy preserves backend defaults. The group list identifies
implemented names, subject to protocol and security policy. Older backends
expose a probed subset. A hybrid key exchange says nothing about the certificate
signature. Missing handshake metadata is returned as an empty string.

Set the protocol range before querying session resumption support. LibreSSL
4.4.1 supports explicit reuse only with a TLS 1.2-only policy. Its TLS 1.3
client always starts a fresh session. Leave the default range unchanged to
keep TLS 1.3 available.

For stream resumption, listen for `sessionTicketReceived()` even after the
handshake. Keep only the latest opaque `session()` per authenticated service
and account. Pass it to `setSession()` before reconnecting. The OpenSSL
provider checks the service name, ALPN offer, configured groups and certificate
chain against the current trust store. Client-certificate connections use a
full handshake. Check `sessionResumed()` and authenticate the peer on every
connection. No early data or persistent ticket storage is enabled.

Use `exportKeyingMaterial()` after authenticating the peer with a distinct
application label beginning with `EXPORTER-` and an output size of 1–4096 bytes.
Use `channelBinding()` and `srtpKeyingMaterial()` for those specific protocols.
A null context omits the TLS 1.2 context. Schannel cannot represent a distinct
explicitly empty TLS 1.2 context and returns an empty result for that request.

## Subject alternative names

`subjectAltNameDer()` preserves the complete GeneralNames sequence, including
directoryName, registeredID, x400Address and ediPartyName. `subjectOtherNames()`
returns ordered OID and inner DER pairs, including duplicates. Both the OpenSSL
and Windows certificate readers expose these values. OpenSSL also supports
PKCS#10 requests and creation via `CertificateOptions::setOtherNames()`.
Use `subjectInfo()` for the XMPP, SRVName and SmtpUTF8Mailbox text projections.

Review all requested fields before signing. The existing OpenSSL `signRequest()`
retains its previous XMPP and SRVName behavior and omits opaque names and
SmtpUTF8Mailbox. Use `signRequestWithOtherNames()` to replace all requested
otherNames with an explicitly approved list. This leaves other SAN types,
constraints and policies subject to the existing issuance rules.

## Platforms — one Qt crypto API, from desktop to mobile

QCA3 brings a common C++ cryptographic API to a broad range of operating systems, with native cryptographic backends where available. Build from source or use the published packages and SDKs.

| Platform | Architecture / Qt | Availability |
| --- | --- | --- |
| Linux | x86-64, Qt 5 / Qt 6 | Source builds and CI, including `qca-ossl` with LibreSSL 4.4 on Qt 6; selected Debian and Ubuntu packages |
| Windows | x86-64, Qt 5 / Qt 6 | SDKs and CI; native CNG, Crypt32 and Schannel providers, including OpenSSL-free configurations |
| macOS | Intel and Apple Silicon, Qt 6 | Linux osxcross CI for both architectures, manual native tests |
| Android | ARM64, x86 and x86-64, Qt 6 | SDKs; Android emulator testing and native platform cryptography |
| FreeBSD 14.5 | x86-64, Qt 6 | Source builds and CTest in CI with OpenSSL |
| OpenBSD 8.0 | x86-64, Qt 6 | Source builds and CTest in CI with base-system LibreSSL and packaged OpenSSL 3.5 |
| Haiku R1 Beta 6 | x86-64, Qt 6 | Source builds and CTest in CI with OpenSSL |

[Release downloads](https://github.com/psi-im/qca/releases) · [Build and test CI](https://github.com/psi-im/qca/actions/workflows/ci.yml) · [LibreSSL on Linux](https://github.com/psi-im/qca/actions/workflows/libressl.yml) · [BSD and Haiku portability CI](https://github.com/psi-im/qca/actions/workflows/portability.yml)

The matrix describes tested or targeted configurations, not exclusive architecture or operating-system requirements. BSD and Haiku are currently source-build targets, not published SDKs. Provider availability and supported cryptographic operations vary by platform.

With LibreSSL 4.4, `qca-ossl` supports client SNI and servers with a certificate
configured before starting the handshake. Server-side certificate selection
through `TLS::hostNameReceived()` requires a backend with a pausable ClientHello
callback. TLS 1.3 cipher constraints require the backend's cipher-suite setter.
Certificate validation follows LibreSSL's validity encoding rules, including
the use of UTCTime for dates before 2050. Native DSA private key storage is
managed and wiped by LibreSSL and is outside QCA's protected allocator.
Use one SSL implementation per process when shared libraries expose
unversioned symbols. The provider refuses to load if its libcrypto version
query resolves to a different ABI family.

On Linux, [qca-ossl can also be built with BoringSSL](plugins/qca-ossl/README)
as an opt-in loadable module with private static linkage.
[BoringSSL on Linux CI](https://github.com/psi-im/qca/actions/workflows/boringssl.yml)

## QCA 3 vs QCA 2

QCA3 deliberately uses a distinct ABI major and separate library, headers, tools, CMake packages, pkg-config files and plugin installation paths. QCA 2 and QCA 3 can be installed side by side. Rebuild applications and providers against the intended ABI; do not mix QCA2 and QCA3 provider binaries. Qt's major version is independent of QCA's major version.

With Qt 6 and the default suffix:

| Interface | Name |
| --- | --- |
| Library | `qca3-qt6` |
| CMake package | `Qca3-qt6` |
| CMake target | `Qca3::Qca` |
| pkg-config | `qca3-qt6` |
| Tool | `qcatool3-qt6` |

## Use QCA3 in a Qt application

```cmake
find_package(Qca3-qt6 CONFIG REQUIRED)
target_link_libraries(my_target PRIVATE Qca3::Qca)
```

```cpp
#include <QtCrypto>

QCA::Initializer init;
// Keep the initializer alive for the lifetime of QCA objects.
```

Install the matching provider(s) for the algorithms and protocols used by your application. For Qt 5 builds with the default suffix, select `Qca3-qt5`.

## Install or build

### Ubuntu (PPA)

Packages are available from the [Psi+ libraries PPA](https://launchpad.net/~psi-plus/+archive/ubuntu/libs) for supported Ubuntu releases and architectures. Check the PPA page for availability on your Ubuntu release. The PPA provides Qt 6 builds; for Qt 5 or other operating systems, use the appropriate distribution packages (if available) or build from source.

```sh
sudo add-apt-repository ppa:psi-plus/libs
sudo apt update
sudo apt install libqca3-qt6-dev libqca3-qt6-plugins
```

The development package installs the QCA3 runtime library as a dependency. The
plugins package provides the OpenSSL and Cyrus SASL providers. For runtime-only
installations, use `libqca3-qt6-3` and `libqca3-qt6-plugins`. To install the
`qcatool3-qt6` command-line utility, add `qca3-qt6-utils`.

### Other platforms and source builds

Download source archives and platform SDKs from [GitHub Releases](https://github.com/psi-im/qca/releases). Release assets include selected Linux DEB packages and Windows, macOS and Android SDK archives. Build from a release tag for reproducible production builds.

Starting with 3.5.3, the Windows Qt 5 SDK archive is named `qca3-qt5-windows-msvc142-x64.zip` and is built with the locked native MSVC v142 / Qt 5.15.19 SDK. It is not ABI-compatible with the earlier MinGW archive. Use a matching MSVC Qt 5 toolchain; the Windows 7 API baseline is compile-tested, not a runtime certification.

For macOS CI and SDK packaging, the locked shared OpenSSL bundles are published separately under the `deps-openssl-<version>-<revision>` prerelease tag (one archive and SHA-256 checksum per target architecture). They contain headers, `libcrypto.3.dylib`, `libssl.3.dylib`, the CLI and license, audited to the locked macOS deployment target. The legacy provider is built in. The QCA SDK includes both runtime libraries in `lib/`; its OpenSSL and Cyrus SASL plugins share them. Applications using QtNetwork can copy the same two dylibs into `Contents/Frameworks` to enable Qt's OpenSSL backend without Homebrew. Each architecture is published independently; Linux CI cross-builds both architectures with osxcross. The Native macOS runtime tests workflow runs the CLI, providers, arithmetic tests and relocated SDK consumers on Intel and Apple Silicon by manual dispatch. Cyrus SASL itself remains statically linked. Qt 6.12.1 binaries require macOS 14.4 or later. Previous static OpenSSL bundles remain available under their original revision.

For example, with Qt 6, CMake, a C++ compiler and OpenSSL development files installed:

```sh
git clone https://github.com/psi-im/qca.git
cd qca
cmake -S . -B build -DBUILD_WITH_QT6=ON -DBUILD_PLUGINS=ossl
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build
```

See [INSTALL](INSTALL) for provider selection, installation paths, Qt 5 and Android options. The optional Botan provider prefers Botan 3; Botan 2 is deprecated and retained only as a transition fallback.

## License and history

QCA is licensed under the GNU Lesser General Public License; see [COPYING](COPYING). Individual components retain their own license notices. QCA was originally developed by Justin Karneges. This fork welcomes contributions and reproducible bug reports. See the [historical README](README) for earlier changes and credits.
