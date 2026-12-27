# QNatPortMapper

QNatPortMapper brings automatic TCP and UDP port forwarding to Qt applications.
It asks a compatible router for a temporary forwarding rule, reports the
external address and port, and keeps the rule alive until you release it.

Imagine a user clicks **Host game**. Their game server starts on
`192.168.1.20:27015`. The router assigns `203.0.113.7:42000` and forwards
incoming UDP packets to the server. The game displays the assigned address
for guests to join. When the user ends the game, the application asks the
router to remove the rule. No manual forwarding rule is needed.

The same API works for a desktop application sharing a project, a headless
server accepting TCP connections, or a control panel managing several
services on the same machine. You supply a local IP address, a port number
and a transport protocol. The service can use Qt sockets, native sockets or
another networking library.

## Features

- One asynchronous API for PCP, NAT-PMP and UPnP IGD.
- Automatic gateway selection on supported systems, with explicit gateway
  and protocol overrides.
- Multiple independent mappings per mapper, each with its own signals,
  assigned endpoint and lifetime.
- Automatic renewal, notification when the external address or port changes,
  and best-effort removal on cancellation or destruction.
- C++17 and Qt Core and Network (Qt 5.12+ or Qt 6). No GUI, worker threads
  or external port mapping libraries required.

## Add to a Qt project

Include the sources in your project and link the CMake object target
directly into the executable or library that will use it.

```cmake
add_subdirectory(3rdparty/QNatPortMapper)
target_link_libraries(myapp PRIVATE QNatPortMapper::QNatPortMapper)
```

If both Qt versions are installed, set `QT_DEFAULT_MAJOR_VERSION` to
`5` or `6` before adding the subdirectory.

## Quick start

Start the service first and obtain permission to expose it. Use the actual
LAN address of the machine running the service. A wildcard like `0.0.0.0`
does not identify which interface to use. Keep the Qt event loop running
and the mapper alive for as long as you need the mapping.

### TCP service on a known port

This example requests external port 8443 for a service already listening
on local TCP port 443. Replace the address and ports with your own.
The application can call this function even if it has no access to the
service's socket object.

```cpp
#include <natportmapper.h>
#include <QDebug>

NatPortMapping *exposeService(NatPortMapper &mapper)
{
    const QHostAddress local(QStringLiteral("192.168.1.20"));
    auto lease = mapper.map(QAbstractSocket::TcpSocket, 8443, 443, local,
                            QStringLiteral("Project server"));
    QObject::connect(lease, &NatPortMapping::mapped, lease, [lease] {
        qInfo() << "Connect to" << lease->externalAddress()
                << lease->externalPort() << "via" << lease->method();
    });
    QObject::connect(lease, &NatPortMapping::error, lease, [] {
        qWarning() << "Mapping unavailable or lost";
    });
    return lease;
}
```

The arguments to `map()` are the transport, preferred **external** port,
actual **local** port, local address and a description. The router may
assign a different port. Always read the result from the lease.

### UDP game server on a dynamically allocated port

When the operating system chooses the local port, read it from the bound
socket. Pass zero as the preferred external port to accept any available
port. UPnP tries the local port first in that case.

```cpp
#include <natportmapper.h>
#include <QDebug>
#include <QUdpSocket>

NatPortMapping *hostGame(QUdpSocket &socket, const QHostAddress &local)
{
    if (!socket.bind(local, 0)) {
        qWarning() << socket.errorString();
        return nullptr;
    }
    auto mapper = new NatPortMapper(&socket);
    auto lease = mapper->map(QAbstractSocket::UdpSocket, 0, socket.localPort(),
                             local, QStringLiteral("Game server"));
    QObject::connect(lease, &NatPortMapping::mapped, lease, [lease] {
        qInfo() << "Join game at" << lease->externalAddress() << lease->externalPort();
    });
    QObject::connect(lease, &NatPortMapping::error, lease, [] {
        qWarning() << "Router mapping failed. LAN play is still available.";
    });
    QObject::connect(&socket, &QUdpSocket::stateChanged, lease,
                     [lease](QAbstractSocket::SocketState state) {
        if (state == QAbstractSocket::UnconnectedState)
            lease->unmap();
    });
    return lease;
}
```

Here the socket owns the mapper. Closing the socket cancels the mapping
even if the socket object stays alive. For services using both TCP and UDP,
request a separate mapping for each transport, even on the same port number.

## Lifetime and cleanup

`map()` returns a QObject owned by the mapper. The request starts on the
next event loop turn, so connect signals immediately.

| Signal | Application action |
| --- | --- |
| `mapped()` | Read `externalAddress()` and `externalPort()`. Refresh the displayed address if it changes during renewal. |
| `error()` | Stop using the previous external address. The request or renewal failed. Call `map()` again for a new attempt. |
| `unmapped()` | Local cancellation is complete. Router deletion is best effort. |

- **While active**, the library requests 120 seconds and schedules renewal
  roughly halfway through the granted lifetime. It rejects permanent leases
  and grants longer than 120 seconds and attempts to revoke them.
- **When finished**, call `lease->unmap()`. This also cancels a pending
  request. In particular, call it when closing a TCP listener without
  destroying its mapper. The library receives an address and port, so it
  cannot detect a call to `QTcpServer::close()` by itself.
- **On destruction**, deleting the lease or its mapper requests cleanup by
  default. Keep the event loop running long enough for UPnP deletion.
  With a long-lived mapper, use `deleteLater()` on discarded leases to
  reclaim their objects.
- **After a crash**, renewals stop. A router honoring the granted lifetime
  expires the rule within 120 seconds of the last successful grant.
- **After a network change**, recreate mappings for the new interface.
  Automatically selected gateways are checked at renewal. There is no
  background monitor for router announcements.

## Router support

| Protocol | Address family | What the library does |
| --- | --- | --- |
| PCP ([RFC 6887](https://www.rfc-editor.org/rfc/rfc6887)) | IPv4, IPv6 | Uses MAP to request a TCP or UDP mapping and learn the assigned endpoint. |
| NAT-PMP ([RFC 6886](https://www.rfc-editor.org/rfc/rfc6886)) | IPv4 | Queries the external address and requests a port for the selected transport. |
| UPnP IGD | IPv4 | Discovers the gateway via SSDP, requests a mapping over SOAP and reads it back to check ownership and lifetime. |

In automatic mode the library tries PCP first. On IPv4 it can fall back to
NAT-PMP and then UPnP IGD. Retries are bounded. An explicit denial stops
the attempt. If the NAT-PMP allocation reply is lost, the library avoids
creating a second rule through UPnP.

On desktop Linux and Windows, `NatPortMapper::gatewayFor(local)` looks up
the default router for the interface that owns a private IPv4 address.
It returns a null address if no suitable gateway is found. For other
platforms or IPv6 PCP, set a trusted on-link gateway explicitly.
Use only a trusted router address from local configuration.

To specify a router or force a single protocol, configure the mapper
before calling `map()`. Changes apply only to subsequent requests.

```cpp
NatPortMapper mapper;
mapper.setGateway(QHostAddress(QStringLiteral("192.168.1.1")));
mapper.setMethod(NatPortMapping::Pcp);
```

## Limits and troubleshooting

- A successful mapping describes the selected router. A second NAT,
  carrier-grade NAT or a firewall may still block incoming traffic.
  Test reachability from another network.
  The library does not change host firewall rules or relay data.
- For discovery failures, check that the local address belongs to the
  intended interface and that the router allows a supported protocol.
  Use `setMethod()` to try `Pcp`, `NatPmp` or `Upnp` individually.
- UPnP accepts only numeric HTTP endpoints on the selected gateway.
  Redirects, proxies, chunked responses and permanent-only rules are
  unsupported. The response needs a Content-Length or connection close.

## Build and test

With CMake 3.16+ and Qt development packages installed, run the following
from the repository root.

```sh
cmake -S . -B build -DQT_DEFAULT_MAJOR_VERSION=6
cmake --build build
(cd build && ctest --output-on-failure)
```

Tests use simulated gateways on loopback. They exercise protocol fallback,
port conflicts, renewal, cancellation, excessive lifetimes and abrupt client
termination without opening ports on your router. The qmake demo in
`upnp-test.pro` uses the same library sources.

## License

[LGPL-2.1-or-later](COPYING)
