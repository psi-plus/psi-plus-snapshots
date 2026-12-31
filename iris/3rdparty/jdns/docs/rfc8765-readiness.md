# DNS Push client

The client implements [DNS Push Notifications](https://www.rfc-editor.org/rfc/rfc8765)
on [DNS Stateful Operations](https://www.rfc-editor.org/rfc/rfc8490).
It subscribes to individual RRsets over a persistent, authenticated TLS
connection. It does not implement a DNS Push server or the old DNS-LLQ
protocol. Ordinary queries and link-local mDNS have independent state.

## Qt usage

Keep one QJDnsPush per configured recursive resolver and trust policy.
Supply its address, port and expected certificate identity. All methods
and callbacks run on the owning thread. For example, to watch a service
list through a configured resolver, replace the example endpoint below.

```cpp
#include <qjdnspush.h>

auto *push = new QJDnsPush("192.0.2.1", 853, QNetworkProxy(QNetworkProxy::NoProxy),
                            "resolver.example", {}, parent);
QObject::connect(push, &QJDnsPush::updated, parent,
                 [](int id, const QJDnsPush::Changes &batch) {
    for (const auto &change : batch)
        qDebug() << id << change.operation << change.record.owner
                 << change.record.type << change.record.name;
});
QObject::connect(push, &QJDnsPush::reset, parent,
                 [](int id) { qDebug() << "Discard live records for" << id; });
QObject::connect(push, &QJDnsPush::failed, parent,
                 [](int id, int code, const QString &reason, quint32 delay) {
    qWarning() << id << code << reason << delay;
});
const int id = push->subscribe("_ipp._tcp.office.example.", QJDns::Ptr);
// Later, when the browser closes, call push->unsubscribe(id).
```

Each consumer gets its own positive ID. Equivalent subscriptions share one
server request. A later consumer receives the current view after
`subscribed`. Cancellation suppresses pending notifications to that consumer.
The last consumer sends UNSUBSCRIBE. Destroying the client ends all sessions.
No subscription is created just to warm a cache.

Process each `updated` batch in order. Use the owner, class, type and
expanded RDATA to identify an individual record. Refresh the TTL on a
repeated addition. A CNAME can match a subscription for another type.
To challenge a stale addition pass the received Change to `reconfirm`.
Updates from the server remain authoritative.

| Operation | Scope |
| --- | --- |
| Add | One record. TTL includes zero. |
| Remove | One matching record, including its RDATA. |
| RemoveSet | Every record with that owner, class and type. |
| RemoveClass | All types for the owner and class. |
| RemoveName | All types and classes for the owner. |

The live view never ages an active record. Cancellation or `reset` discards
the view. Applications keeping a separate offline cache must resume aging
at that point and discard zero-TTL entries immediately. A later acceptance
starts a new view. Retry delays apply per service, with NOTAUTH scoped to
the known zone. Alternatives can be tried while a service is unavailable.
The implementation limits each client to 1024 distinct subscriptions and
uses a 16 MiB accounting budget for its live record cache. Exceeding that
budget invalidates the affected session instead of dropping changes.

## Discovery and authentication

The default route is the configured recursive resolver. A numeric address
avoids a bootstrap hostname lookup. Direct discovery can disclose queried
names to more servers, so enable it explicitly before subscribing. Supply
an initialized trusted QJDns unicast resolver and a callback authorizing
the zone, target and port. For example, an application managing one zone
can pin its expected services.

```cpp
push->enableDiscovery(trustedResolver,
    [](const QByteArray &zone, const QString &host, quint16 port) {
        return zone == "office.example." && host == "push.office.example" && port == 853;
    });
```

The client walks SOA ancestors, accepts an enclosing authority SOA when
available and selects `_dns-push-tls._tcp` targets by SRV priority and
weight. The resolver owns the discovery cache and its TTLs. Direct
address queries use that resolver. The client tries the returned A and
AAAA addresses in turn if TLS cannot be established. Explicit SOCKS5 routes pass the
hostname to the proxy. TLS always verifies the target identity.
There is no automatic plaintext, mDNS or polling fallback.

Qt Network is the default TLS implementation. An application can inject
a QJDnsTlsStreamDriver, for example [QCA](../examples/qca_tls_driver.h).
Authenticate before emitting `authenticated`. The driver must accept
multiple writes and deliver arbitrary plaintext fragments. On graceful
shutdown it takes responsibility for draining TLS and closing TCP.
The built-in driver uses PKIX. JDNS does not perform DNSSEC validation
or DANE itself. Applications using DANE must supply validated discovery,
authorization and a driver enforcing the applicable TLSA policy and SNI.

## C integration

Use `jdns_push.h` with a new session per authenticated stream. Supply
monotonic elapsed milliseconds and call `jdns_push_step` immediately, after
each operation and when its returned deadline expires. A negative wait
means no timer is needed. A zero wait asks for another step now.

* Send each SEND event in order with a two-byte network-order length prefix.
  Feed complete messages without that prefix to `jdns_push_receive`.
* Wait for READY before calling `jdns_push_subscribe`. Save the SEND event's
  ID. Keep logical consumer IDs separate. ACCEPTED activates that ID.
* Apply UPDATE changes in sequence. Use `jdns_push_matches` to route each
  change to all relevant active IDs. A PUSH message has no subscription ID.
* Honour REJECTED and CLOSE delays across connections. A rejection can also
  refer to a previously cancelled request. CANCELLED retires its ID when
  the late response is successful. Close gracefully on CLOSE and
  forcibly on ABORT. Recreate the session and subscriptions after reconnect.
* Free every event with `jdns_push_event_delete` and the session with
  `jdns_push_delete`. Events own their records independently of the session.

## Verification

The C tests in `tests/push.c` use a simulated clock and byte vectors.
`tests/push.cpp` exercises Qt lifecycle, discovery and routing with a
scripted peer. The TLS loopback in `tests/transports.cpp` runs against
Qt Network and the standalone QCA consumer. These tests require no
public DNS servers.
