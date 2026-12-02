# Iris XMPP Library

## What is it?

Iris is a comprehensive Qt/C++ library for working with the XMPP protocol. It complies with the XMPP RFCs and many XEPs. It should be useful for creating clients, servers, and other components.

In addition to XMPP, Iris also offers access to many other protocols and concepts, including DNS, DNS-SD, connection and transport abstraction, HTTP, SOCKS, XML streaming, network interfaces, compression, encryption, authentication, flow control, proxies, and NAT traversal.

## License

This library is licensed under the Lesser GNU General Public License. See the COPYING file for more information.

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
or control files in the source tree are modified. JDNS is bundled statically
from the locked revision so the generated packages do not need a separate
QJDns package.

CI invokes this same script after installing its locked QCA packages.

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

## What features are supported?

* Full support for draft-ietf-xmpp-core-21, including:
  * SRV DNS lookups
  * SSL/TLS security (both old way and ‘STARTTLS’ variations)
  * SASL authentication/encryption
  * Older jabber:iq:auth login
  * Resource binding
  * HTTP Connect, SOCKS5, and HTTP Polling proxy support
  * High-level objects for dealing with Stanzas and Streams

* Parts of xmpp-im:
  * Message exchange
  * Presence broadcast / reciept
  * Roster management
  * Subscriptions

* XEP extensions:
  * Version/Time requests
  * Service Discovery (disco, browse, and older ‘agents’ modes)
  * Account registration
  * Password changing
  * Agent/Transport registration
  * vCards
  * Basic Groupchat
  * OpenPGP capable
  * S5B Direct Connections
  * File Transfer

* And probably more things I forgot to mention…

## Install

First, build Iris:

Unix:

```sh
./configure
make
```

Windows:

```
copy conf_win.pri.example conf_win.pri
copy confapp_win.pri.example confapp_win.pri
qmake
make (or nmake)
```

There is no installation. Just include iris.pri in your qmake project. Iris requires Qt 4.2 or greater and QCA 2.0 or greater.

## How does it work?

(TODO)

## What is the development plan?

1. Finish basic server support for xmpp-core
2. Ensure xmpp-core fully matches the draft
3. Write API docs for xmpp-core
4. Write full xmpp-im API
5. Additional important specs: x:data, MUC, etc
6. ...

## What's up with the name 'Iris'?

Iris is the Greek goddess of messaging and the rainbow. She works part-time delivering XML.
