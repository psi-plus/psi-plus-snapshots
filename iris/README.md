# Iris XMPP Library

## What is it?

Iris is a comprehensive Qt/C++ library for working with the XMPP protocol. It provides XMPP streams, instant messaging, and many XMPP extensions (XEPs), primarily for client applications.

In addition to XMPP, Iris also offers access to many other protocols and concepts, including DNS, DNS-SD, connection and transport abstraction, HTTP, SOCKS, XML streaming, network interfaces, compression, encryption, authentication, flow control, proxies, and NAT traversal.

## License

The library is licensed under the Lesser GNU General Public License (see [COPYING](COPYING)). Optional OMEMO support links against GPLv3 libomemo-c; consider the licensing of that dependency when distributing an OMEMO-enabled build.

## What do I need to be able to use it?

Iris depends on Qt and [QCA3 (Qt Cryptographic Architecture 3)](https://psi-im.github.io/qca/), the provider-based C++ cryptography library for Qt. QCA3 supplies cryptographic operations, TLS/DTLS and SASL. Its DTLS and DTLS-SRTP support enables Iris to establish secure WebRTC-based peer-to-peer (P2P) connections using XMPP Jingle and ICE, including audio/video calls over SRTP and file transfers over SCTP/DTLS data channels. See the [QCA3 source and releases](https://github.com/psi-im/qca) for installation and provider details.

`dependencies.lock.json` records the QCA release tag, its full Git commit SHA,
and `qca.minimum_version` for runtime/SDK compatibility. The minimum remains
independent of the pinned build release.
CI and package workflows load the release tag through
`.github/actions/load-dependencies`; bundled CMake builds use the commit SHA.
To update QCA, change both fields together after the release packages are published.
Each supported packaging platform needs its corresponding QCA release asset.
The locked minimum is currently 3.0.10, which fixes DTLS input queue stalls.
System QCA 3 selection, CMake/pkg-config SDK metadata and deb runtime/development
dependencies all use this field rather than pinning the exact build version.

Changing the lock reconfigures CMake and clears stale downloaded QCA build state.
Explicit `IRIS_BUNDLED_QCA_GIT_TAG` and `IRIS_QCA_SOURCE_DIR` overrides remain
available; system QCA selection is unchanged. Existing build trees with a cached
Git ref keep that ref; use `cmake -U IRIS_BUNDLED_QCA_GIT_TAG ...` once to adopt
the lock default.

## Installation

### Ubuntu (PPA)

The [Psi+ libraries PPA](https://launchpad.net/~psi-plus/+archive/ubuntu/libs)
provides Qt 6 packages of Iris and its companion libraries QCA3 and JDNS.
On an Ubuntu series and architecture for which the PPA publishes packages:

```sh
sudo add-apt-repository ppa:psi-plus/libs
sudo apt update
sudo apt install libiris-qt6-dev
```

The development package pulls in the matching runtime library and declared
development dependencies. If you only need the runtime, install
`libiris-qt6-1` instead. Check the PPA for available Ubuntu series and
architectures; the local packaging CI profiles below are not a guarantee
of PPA availability.

### Other distributions and operating systems

Check your distribution's repositories for a compatible Iris development
package built against the same Qt major version as your application.
Do not add the Ubuntu PPA to Debian or unrelated distributions.

[GitHub Releases](https://github.com/psi-im/iris/releases) provides release
sources and platform-specific SDK archives/packages where available.
Select the matching OS, architecture, Qt major version and compiler ABI
(in particular MSVC vs MinGW on Windows). On Debian, use a DEB built for
your Debian release, or build a native package as described below. On
other Linux distributions, macOS, Windows or Android, if no matching SDK
is available, build from source. Do not mix Qt 5 and Qt 6 dependencies.

### Building from source

Requirements: a C++20 compiler, CMake 3.19 or newer, Qt (Core, Gui,
Network and Xml; Qt 6.4+ or Qt 5.10+), zlib development files, and QCA.
QCA3 is recommended for modern cryptography and DTLS functionality.
SCTP data channels additionally require usrsctp; the default OMEMO
build needs libomemo-c and protobuf-c (bundled by default).
Git and network access may be needed for fetching bundled dependencies.

Use a tagged release checkout or extract its source archive. With a matching
Qt 6 and QCA3 already installed, a typical native build is:

```sh
cmake -S . -B build -DUSE_QT6=ON -DIRIS_BUNDLED_QCA=OFF -DIRIS_SYSTEM_QCA=3 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
cmake --install build --config Release
```

Install into a writable prefix using `-DCMAKE_INSTALL_PREFIX=/path/to/prefix`
at configure time, or use your distribution's packaging mechanism for a
system-wide installation. If Qt or other dependencies are installed in
nonstandard locations, supply their prefixes via `CMAKE_PREFIX_PATH`.
Use a Qt 5 dependency stack and `-DUSE_QT6=OFF` for a Qt 5 build
(with no conflicting `QT_DEFAULT_MAJOR_VERSION` override).

On platforms without a suitable system QCA3 or usrsctp package, configure
with `-DIRIS_BUNDLED_QCA=ON -DIRIS_BUNDLED_USRSCTP=ON` instead of forcing
system QCA; bundled QCA needs its platform cryptographic build dependencies
(e.g. OpenSSL development files on Linux). The default choices vary by
platform. Android builds need the Qt Android toolchain and matching
Android ABI dependencies; use a separate build directory per ABI.

Optional features can be controlled with `IRIS_ENABLE_OMEMO`,
`IRIS_ENABLE_JINGLE_SCTP` and `IRIS_ENABLE_JDNS` (JDNS is required on
Android). To use a system libomemo-c instead of the bundled build, set
`IRIS_BUNDLED_OMEMO_C=OFF`. Use `IRIS_BUILD_TESTS=ON` to build the test
suite and run `ctest --test-dir build -C Release --output-on-failure`.

### Using the installed library

For a CMake application with an existing target named `myapp`:

```cmake
find_package(Iris CONFIG REQUIRED)
target_link_libraries(myapp PRIVATE Iris::Iris)
```

Set `CMAKE_PREFIX_PATH` to the installed SDK prefix if CMake cannot find
it. The default Qt-qualified pkg-config module is `iris-qt6` or
`iris-qt5`. Projects that embed Iris as a source subdirectory can use
`add_subdirectory(iris)` and link to `Iris::Iris`; the embedded build
uses a static library and does not install a standalone SDK.

## Local Debian / Ubuntu packages

From a checkout, run:

```sh
./admin/debbuild.sh
```

The script detects the native distribution from `/etc/os-release`, uses Qt 6
and installed QCA3, and writes the runtime and development packages to
`build-deb-<distribution>/debs/`. Ubuntu 24.04/26.04 and Debian 13 are the
CI packaging profiles; other Debian/Ubuntu versions work only when their
required dependencies are available. For another distribution, build in a
matching container. Use `--help` for options.

Install QCA3 development/runtime packages for your distribution first if
they are not available through APT. With `--install-deps`, the script can
install its dependencies from the configured APT repositories (using sudo).
By default, it neither installs dependencies nor installs the resulting
packages. The normal Iris CMake version mechanism is used, or pass
`--version 1.6.2` explicitly. Neither the version file nor Debian changelog
or control files in the source tree are modified. The Debian build uses the system QCA3 and QJDns3 libraries;
install their matching Qt 6 development packages (including
`libqjdns-qt6-dev`) before building. The resulting runtime package depends
on the matching shared libraries.

CI invokes this same script after installing its locked QCA and QJDns packages.

## JDNS 3 DNS support

JDNS 3 is enabled by default on desktop and Linux, and required on Android.
This enables remote DNS-over-TCP/HTTPS lookups through proxies and the
XEP-0174 link-local discovery API. The dependency is pinned to our
[psi-im/jdns](https://github.com/psi-im/jdns) release in
`dependencies.lock.json`.

By default (`IRIS_SYSTEM_JDNS=AUTO`), CMake uses an installed compatible
`QJDns::QJDns` (JDNS >= the locked minimum, built for the matching Qt major
version) or fetches and statically bundles the pinned source. Distributions
without QJDns 3 packages need no additional system dependency. Use
`-DIRIS_SYSTEM_JDNS=ON` to require a system package or
`-DIRIS_SYSTEM_JDNS=OFF` to always bundle it. Non-Android builds can
explicitly disable the functionality with `-DIRIS_ENABLE_JDNS=OFF`.
Build directories previously configured with Iris 1.6.0 may have
`IRIS_ENABLE_JDNS=OFF` cached; set `-DIRIS_ENABLE_JDNS=ON` or remove that cache
entry when upgrading to restore the new default.

## DTLS packet diagnostics

Per-datagram ICE/DTLS logging is disabled by default in all build types.
To enable it, configure and rebuild Iris with
`-DIRIS_DTLS_PACKET_DEBUG=ON` (defines `DTLS_PACKET_DEBUG`).
Handshake, connection-state and error diagnostics remain available without
this option. Rebuilding only an application linked against Iris does not
change the library's logging configuration.

## Retaining file-transfer sessions for successive ranges

File-transfer applications can opt into `setKeepTransportUntilReceipt()` before
connecting. Once the negotiated payload ends, the application remains Active
and retains its BUNDLE membership until the receipt or a failure completes it.
No further payload is read or written during this signaling tail. The default
lifecycle is unchanged.

Receivers can also enable `setReceiptDeferred()` and wait for `payloadVerified()`
before calling `acknowledgeReceived()`. Verification includes the negotiated
checksum. This permits adding and accepting the next finite range in the same
session before acknowledging the previous content; an IQ result for
`content-add` alone does not establish that successor. The existing receipt
timeout bounds deferred completion. `setReceivingPaused()` provides receive
backpressure while the application commits its current chunk and switches
priority. Scheduling and chunk-cache policy remain the embedding application's
responsibility.

ICE/SCTP channels prepared for added contents open their DCEP handshake after
content acceptance, and incoming channels are routed by their content label on
the shared association. Removing one content does not disconnect its siblings.

## Source archive versions

CMake obtains the version from `IRIS_VERSION`, a generated `.version` file,
Git tags, or the `.archive-version` metadata embedded by `git archive`, in
that order. GitHub source downloads use `git archive` and substitute the
nearest matching `v[0-9]*` tag through `.gitattributes` `export-subst`.
The tracked `.archive-version` remains an unexpanded template in Git checkouts;
it does not pin subsequent releases to an old version.

Archives need a reachable numeric release tag. A plain directory copy or an
archive made from an untagged repository can instead supply
`-DIRIS_VERSION=1.1.2` or a `.version` file containing `1.1.2`.

## XMPP protocol support

Iris implements XMPP client streams, TLS and SASL, resource binding, roster,
presence and message exchange. It also provides service discovery, stream
management, PubSub/PEP, MUC, message archives, message extensions (including
real-time text), bookmarks, HTTP upload, file sharing, OMEMO, and Jingle
session negotiation and transports, including ICE, DTLS-SRTP and WebRTC data
channels.

See the machine-readable [XEP implementation status (DOAP)](iris.doap) for
the supported extension list, limitations and optional build dependencies.
The detailed [XEP audit](docs/xep-audit.md) records the reference revisions,
source evidence and remaining implementation gaps.
It describes Iris itself, not the full feature set of Psi or another
application built on Iris. A protocol codec or API does not imply that
Iris implements all client policy, UI, media capture/playback, or
server-side requirements.

For implementation details, see [OMEMO](docs/omemo.md) and
[link-local messaging](docs/linklocal.md).

## What's up with the name 'Iris'?

Iris is the Greek goddess of messaging and the rainbow. She works part-time delivering XML.

### Optional port mapping

Use a recursive checkout (`git submodule update --init`) or the release asset
`iris-<version>.tar.xz` to include QNatPortMapper. The automatic GitHub
source snapshots omit submodules. The build embeds the mapper objects into
irisnet without downloading anything. A parent build may provide its own
`QNatPortMapper::QNatPortMapper` object target. Use
`-DIRIS_ENABLE_PORT_MAPPING=OFF` to omit it. Applications must explicitly
opt in at runtime. See [XEP-0371](docs/xep-audit.md) for the ICE API.

IrisNet exposes `XMPP::PortMapping::request()` for a listening QTcpServer or
bound QUdpSocket on a specific interface. TCP users such as S5B can call
`TcpPortServer::requestPortMapping()`. This does not advertise an address.
Check for null, observe `changed()` and inspect `state()` immediately since
another user of the socket may have already established the mapping.
Only publish `externalAddress()` while active and subject to application policy.

The socket owns one shared lease. Call `release()` to retire it for all users.
UDP close and socket destruction trigger cleanup. TCP close without destruction
is detected by polling once per second. Normal shutdown requests best-effort
removal. If the process dies, renewal stops and a compliant gateway expires the
mapping within 120 seconds of its last grant. No local process can enforce
expiry on a gateway that ignores the lease.
