/* DNS Push subscriptions over a shared authenticated connection.
 * SPDX-License-Identifier: MIT
 */
#include "qjdnspush.h"
#include "qjdns_p.h"
#include "qjdns_wire_p.h"
#include "jdns_push.h"

#include <QPointer>
#include <QRandomGenerator>
#include <QSet>
#include <QTimer>
#include <algorithm>
#include <climits>
#include <memory>

namespace {
using Event = std::unique_ptr<jdns_push_event_t, decltype(&jdns_push_event_delete)>;
using Push = QJDnsPush;

const unsigned char *bytes(const QByteArray &v)
{
    return reinterpret_cast<const unsigned char *>(v.constData());
}

QByteArray canonical(const QByteArray &name)
{
    if(name.contains('\0'))
        return {};
    auto *value = jdns_push_name(bytes(name));
    if(!value)
        return {};
    QByteArray result(reinterpret_cast<const char *>(value->data), value->size);
    jdns_string_delete(value);
    for(int i = 0; i < result.size(); ++i) {
        if(result.at(i) >= 'A' && result.at(i) <= 'Z')
            result[i] = char(result.at(i) + 32);
    }
    return result;
}

QByteArray parentName(const QByteArray &name)
{
    for(int i = 0; i < name.size(); ++i) {
        if(name[i] == '\\')
            ++i;
        else if(name[i] == '.')
            return name.mid(i + 1);
    }
    return {};
}

struct Endpoint {
    QString host;
    quint16 port;
    QString identity;
    QStringList addresses;
    QString key() const { return identity.toLower() + QLatin1Char(':') + QString::number(port); }
};

// Cache identities exclude TTL. Fold ASCII case only in embedded domain
// names, never in arbitrary TXT, address or other opaque record bytes.
QByteArray recordKey(const Push::Change &c)
{
    QByteArray data = c.record.rdata;
    int start = 0, tail = 0;
    switch(c.record.type) {
    case 2: case 5: case 12: case 17: case 39: break;
    case 6: tail = 20; break;
    case 15: case 18: case 21: case 26: case 36: start = 2; break;
    case 33: start = 6; break;
    case 47: {
        int at = 0;
        while(at < data.size() && data.at(at))
            at += 1 + quint8(data.at(at));
        tail = int(data.size()) - qMin(at + 1, int(data.size()));
        break;
    }
    default: start = data.size(); break;
    }
    for(int i = start; i < data.size() - tail; ++i) {
        if(data.at(i) >= 'A' && data.at(i) <= 'Z')
            data[i] = char(data.at(i) + 32);
    }
    return QByteArray::number(c.recordClass) + '/' + QByteArray::number(c.record.type) + '/' + data;
}

struct Link;
struct Watch : QObject {
    QByteArray owner;
    quint16 type = 0, cls = 0, remote = 0;
    QSet<int> consumers;
    Link *link = nullptr;
    bool active = false;
    QHash<QByteArray, Push::Change> cache;
    QList<Endpoint> alternatives;
    QByteArray zone, search;
    int query = -1;
    int addressType = 0;
    Endpoint resolving;
    qint64 notAuth = 0;
    qint64 retry = -1, earliest = -1;
    void rememberRetry(qint64 until)
    {
        if(earliest < 0 || until < earliest)
            earliest = until;
    }
};

struct Link : QObject {
    explicit Link(QObject *parent) : QObject(parent), timer(this) { timer.setSingleShot(true); }
    ~Link() override { jdns_push_delete(session); }
    Endpoint endpoint;
    QJDnsTlsStreamDriver *driver = nullptr;
    jdns_push_t *session = nullptr;
    QSet<Watch *> watchers;
    QHash<int, Watch *> requests;
    QHash<QByteArray, QSet<Watch *>> owners;
    QHash<int, QByteArray> cancelledZones;
    void detach(Watch *w)
    {
        watchers.remove(w);
        requests.remove(w->remote);
        if(owners[w->owner].remove(w) && owners[w->owner].isEmpty())
            owners.remove(w->owner);
    }
    QTimer timer;
    QByteArray input;
    bool ready = false, retired = false;
};

struct Service {
    qint64 until = 0;
    int drops = 0;
    QHash<QByteArray, qint64> zones;
    qint64 blocked(QByteArray name) const
    {
        qint64 result = until;
        while(!name.isEmpty()) {
            result = qMax(result, zones.value(name));
            name = parentName(name);
        }
        return result;
    }
};
}

class QJDnsPush::Private : public QObject
{
public:
    Private(QJDnsPush *owner, const Endpoint &server, const QNetworkProxy &proxy, DriverFactory factory)
        : QObject(owner), q(owner), primary(server), policy(proxy), makeDriver(factory ? factory : qjdnsQtTlsDriver)
    {
        clock.start();
        retryTimer.setSingleShot(true);
        retryTimer.setTimerType(Qt::PreciseTimer);
        connect(&retryTimer, &QTimer::timeout, this, [this]() { retry(); });
    }

    ~Private() override
    {
        if(resolver) {
            resolver->disconnect(this);
            for(int id : lookups.keys())
                resolver->queryCancel(id);
        }
        for(Link *link : links)
            dispose(link, true);
    }

    QJDnsPush *q;
    Endpoint primary;
    QNetworkProxy policy;
    DriverFactory makeDriver;
    QPointer<QJDns> resolver;
    Authorize authorize;
    QElapsedTimer clock;
    QTimer retryTimer;
    QHash<int, Watch *> lookups;
    QHash<QString, Link *> links;
    QHash<QString, Service> services;
    QSet<Watch *> watches;
    QHash<int, Watch *> consumers;
    int sequence = 0;
    qint64 cacheBytes = 0;

    // No public signal can reenter the parser. Membership is checked again
    // at delivery, including between two callbacks in the same batch.
    void notify(Watch *w, std::function<void(QJDnsPush *, int)> fn)
    {
        const auto ids = w->consumers;
        QTimer::singleShot(0, w, [this, w, ids, fn]() {
            QPointer<Watch> guard(w);
            for(int id : ids) {
                if(!guard)
                    return;
                if(consumers.value(id) == w)
                    fn(q, id);
            }
        });
    }

    void report(Watch *w, int code, const QString &reason, quint32 delay)
    {
        notify(w, [code, reason, delay](Push *client, int id) { emit client->failed(id, code, reason, delay); });
    }

    static qint64 cost(const Change &c) { return 256 + c.record.owner.size() + 3LL * c.record.rdata.size(); }

    void clear(Watch *w)
    {
        for(const auto &c : w->cache)
            cacheBytes -= cost(c);
        w->cache.clear();
        if(w->active) {
            // The resolver owns SOA/SRV TTLs. Rediscover after an active subscription ends.
            w->zone.clear();
            w->alternatives.clear();
            notify(w, [](Push *client, int id) { emit client->reset(id); });
        }
        w->active = false;
        w->link = nullptr;
        w->remote = 0;
    }

    bool apply(Watch *w, const Change &c)
    {
        if(c.operation == Add || c.operation == Remove) {
            const auto key = recordKey(c);
            auto it = w->cache.find(key);
            if(it != w->cache.end()) {
                cacheBytes -= cost(it.value());
                w->cache.erase(it);
            }
            if(c.operation == Add) {
                if(cacheBytes + cost(c) > 16 * 1024 * 1024)
                    return false;
                cacheBytes += cost(c);
                w->cache.insert(key, c);
            }
        } else {
            for(auto it = w->cache.begin(); it != w->cache.end();) {
                if(c.operation == RemoveName || (it->recordClass == c.recordClass
                    && (c.operation == RemoveClass || it->record.type == c.record.type))) {
                    cacheBytes -= cost(it.value());
                    it = w->cache.erase(it);
                } else {
                    ++it;
                }
            }
        }
        return true;
    }

    void updates(Link *l, const jdns_push_event_t *e)
    {
        QHash<Watch *, Changes> batches;
        for(int i = 0; i < e->count; ++i) {
            const auto &c = e->changes[i];
            const Change item { Operation(c.operation), qjdnsImportRecord(c.record), quint16(c.record->qclass) };
            const auto interested = l->owners.value(canonical(item.record.owner));
            for(Watch *w : interested) {
                if(!w->active || !jdns_push_matches(l->session, w->remote, &c))
                    continue;
                if(!apply(w, item)) {
                    lost(l, -1, QStringLiteral("Push cache limit exceeded"), 60000, false);
                    return;
                }
                batches[w].append(item);
            }
        }
        for(auto it = batches.cbegin(); it != batches.cend(); ++it) {
            const auto batch = it.value();
            notify(it.key(), [batch](Push *client, int id) { emit client->updated(id, batch); });
        }
    }

    static void dispose(Link *l, bool graceful)
    {
        l->retired = true;
        l->timer.stop();
        l->deleteLater();
        auto *driver = l->driver;
        l->driver = nullptr;
        if(driver) {
            driver->disconnect(l);
            driver->setParent(nullptr);
            if(graceful)
                driver->shutdown();
            else {
                driver->deleteLater();
                driver->abort();
            }
        }
    }

    void lost(Link *l, int code, const QString &reason, quint32 delay, bool graceful)
    {
        if(l->retired)
            return;
        const auto key = l->endpoint.key();
        links.remove(key);
        if(code < 0 && !delay && !l->session && !l->endpoint.addresses.isEmpty()) {
            auto ep = l->endpoint;
            ep.host = ep.addresses.takeFirst();
            for(auto *w : l->watchers)
                attach(w, ep);
            dispose(l, false);
            return;
        }
        auto &service = services[key];
        if(code < 0 && !delay)
            delay = (l->session && !l->ready) || ++service.drops > 1 ? 3600000 : 1000;
        service.until = qMax(service.until, clock.elapsed() + delay);
        for(auto *w : l->watchers) {
            if(!w->zone.isEmpty())
                w->rememberRetry(service.blocked(w->owner));
            clear(w);
            report(w, code, reason, delay);
            next(w);
        }
        dispose(l, graceful);
    }

    void write(Link *l, const jdns_push_event_t *e)
    {
        QByteArray frame;
        frame.reserve(e->wire->size + 2);
        frame.append(char(e->wire->size >> 8));
        frame.append(char(e->wire->size & 255));
        frame.append(reinterpret_cast<const char *>(e->wire->data), e->wire->size);
        // Driver callbacks may be synchronous. Keep them off the DSO stack.
        QTimer::singleShot(0, l, [l, frame]() {
            if(!l->retired)
                l->driver->writePlain(frame);
        });
    }

    void sendSubscription(Link *l, Watch *w)
    {
        Event e(jdns_push_subscribe(l->session, clock.elapsed(), bytes(w->owner), w->type, w->cls),
                jdns_push_event_delete);
        if(!e) {
            l->detach(w);
            clear(w);
            report(w, -1, QStringLiteral("Subscription temporarily unavailable"), 30000);
            defer(w, clock.elapsed() + 30000);
            return;
        }
        w->remote = e->id;
        l->requests.insert(e->id, w);
        write(l, e.get());
    }

    void handle(Link *l, jdns_push_event_t *result)
    {
        Event e(result, jdns_push_event_delete);
        if(!e)
            return;
        switch(e->kind) {
        case JDNS_PUSH_SEND:
            write(l, e.get());
            break;
        case JDNS_PUSH_READY:
            l->ready = true;
            for(Watch *w : l->watchers.values())
                sendSubscription(l, w);
            break;
        case JDNS_PUSH_CANCELLED:
            l->cancelledZones.remove(e->id);
            break;
        case JDNS_PUSH_ACCEPTED:
            if(auto *w = l->requests.value(e->id)) {
                w->active = true;
                services[l->endpoint.key()].drops = 0;
                notify(w, [](Push *client, int id) { emit client->subscribed(id); });
            }
            break;
        case JDNS_PUSH_REJECTED: {
            auto &service = services[l->endpoint.key()];
            const qint64 until = clock.elapsed() + e->retry_ms;
            if(e->rcode != 9)
                service.until = qMax(service.until, until);
            const auto cancelled = l->cancelledZones.take(e->id);
            if(e->rcode == 9 && !cancelled.isEmpty())
                service.zones[cancelled] = qMax(service.zones.value(cancelled), until);
            if(auto *w = l->requests.take(e->id)) {
                if(e->rcode == 9) {
                    const auto zone = w->zone.isEmpty() ? w->owner : w->zone;
                    service.zones[zone] = qMax(service.zones.value(zone), until);
                    if(w->zone.isEmpty())
                        w->notAuth = until;
                }
                if(!w->zone.isEmpty())
                    w->rememberRetry(service.blocked(w->owner));
                l->detach(w);
                clear(w);
                report(w, e->rcode, QStringLiteral("Subscription rejected"), e->retry_ms);
                next(w);
            }
            break;
        }
        case JDNS_PUSH_UPDATE:
            updates(l, e.get());
            break;
        case JDNS_PUSH_CLOSE:
            lost(l, e->rcode, QStringLiteral("DSO session ended"), e->retry_ms, true);
            break;
        case JDNS_PUSH_ABORT:
            lost(l, e->rcode, QStringLiteral("Invalid DSO message or expired deadline"), e->retry_ms, false);
            break;
        }
    }

    void step(Link *l)
    {
        if(!l->session || l->retired)
            return;
        int wait;
        auto *e = jdns_push_step(l->session, clock.elapsed(), &wait);
        l->timer.stop();
        if(wait >= 0)
            l->timer.start(wait);
        handle(l, e);
    }

    void receive(Link *l, const QByteArray &data)
    {
        if(l->retired)
            return;
        if(!l->session) {
            lost(l, -1, QStringLiteral("TLS data before authentication"), 3600000, false);
            return;
        }
        // Retain only one partial frame, even for a large coalesced read.
        int pos = 0;
        while(pos < data.size() && !l->retired) {
            const int target = l->input.size() < 2 ? 2 : QJDnsWire::read16(l->input, 0) + 2;
            const int n = qMin(target - int(l->input.size()), int(data.size() - pos));
            l->input.append(data.constData() + pos, n);
            pos += n;
            if(l->input.size() < 2)
                break;
            const int length = QJDnsWire::read16(l->input, 0);
            if(length < 12) {
                lost(l, -1, QStringLiteral("Short DSO frame"), 3600000, false);
                return;
            }
            if(l->input.size() != length + 2)
                continue;
            auto *e = jdns_push_receive(l->session, clock.elapsed(), bytes(l->input) + 2, length);
            l->input.clear();
            QPointer<Link> guard(l);
            handle(l, e);
            if(!guard || guard->retired)
                return;
        }
        step(l);
    }

    void connectLink(Link *l)
    {
        if(l->retired)
            return;
        QPointer<Link> guard(l);
        const auto factory = makeDriver;
        auto *driver = factory(l);
        if(!guard || l->retired)
            return;
        if(!driver) {
            lost(l, -1, QStringLiteral("TLS driver unavailable"), 60000, false);
            return;
        }
        l->driver = driver;
        connect(driver, &QJDnsTlsDriver::authenticated, l, [this, l]() {
            if(!l->retired && !l->session) {
                l->session = jdns_push_new();
                step(l);
            }
        }, Qt::QueuedConnection);
        connect(driver, &QJDnsTlsDriver::plaintext, l, [this, l](const QByteArray &data) {
            receive(l, data);
        }, Qt::QueuedConnection);
        connect(driver, &QJDnsTlsDriver::failed, l, [this, l](const QString &message) {
            lost(l, -1, message, 0, false);
        }, Qt::QueuedConnection);
        connect(&l->timer, &QTimer::timeout, l, [this, l]() {
            if(l->session)
                step(l);
            else
                lost(l, -1, QStringLiteral("TLS authentication timed out"), 0, false);
        });
        l->timer.setTimerType(Qt::PreciseTimer);
        l->timer.start(30000);
        driver->start(l->endpoint.host, l->endpoint.port, l->endpoint.identity, policy);
    }

    void attach(Watch *w, const Endpoint &endpoint)
    {
        const QString key = endpoint.key();
        Link *l = links.value(key);
        if(!l) {
            l = new Link(this);
            l->endpoint = endpoint;
            links.insert(key, l);
            QTimer::singleShot(0, l, [this, l]() { connectLink(l); });
        }
        w->link = l;
        l->watchers.insert(w);
        l->owners[w->owner].insert(w);
        if(l->ready) {
            sendSubscription(l, w);
            step(l);
        }
    }

    void defer(Watch *w, qint64 until)
    {
        w->retry = until;
        const int ms = int(qBound(qint64(0), until - clock.elapsed(), qint64(INT_MAX)));
        if(!retryTimer.isActive() || retryTimer.remainingTime() > ms)
            retryTimer.start(ms);
    }

    void retry()
    {
        const auto now = clock.elapsed();
        for(auto i = services.begin(); i != services.end();) {
            auto &zones = i->zones;
            for(auto z = zones.begin(); z != zones.end();) {
                if(z.value() <= now)
                    z = zones.erase(z);
                else
                    ++z;
            }
            if(i->until <= now && (!i->drops || now - i->until >= 3600000)
               && zones.isEmpty() && !links.contains(i.key()) && i.key() != primary.key())
                i = services.erase(i);
            else
                ++i;
        }
        for(auto *w : watches.values()) {
            if(w->retry < 0)
                continue;
            if(w->retry > now) {
                defer(w, w->retry);
                continue;
            }
            w->retry = -1;
            const auto until = services[primary.key()].blocked(w->owner);
            if(until <= now) {
                w->alternatives.clear();
                w->zone.clear();
                attach(w, primary);
            } else {
                next(w);
            }
        }
    }

    void next(Watch *w)
    {
        QTimer::singleShot(0, w, [this, w]() {
            if(!resolver) {
                defer(w, services[primary.key()].blocked(w->owner));
                return;
            }
            if(w->zone.isEmpty()) {
                w->earliest = -1;
                w->search = w->owner;
                query(w, w->search, 6);
                return;
            }
            w->rememberRetry(services[primary.key()].blocked(w->owner));
            while(!w->alternatives.isEmpty()) {
                auto ep = w->alternatives.takeFirst();
                const auto until = services[ep.key()].blocked(w->owner);
                if(until <= clock.elapsed()) {
                    if(links.contains(ep.key()) || policy.type() == QNetworkProxy::Socks5Proxy
                       || !QHostAddress(ep.host).isNull()) {
                        attach(w, ep);
                    } else {
                        w->resolving = ep;
                        w->addressType = QJDns::A;
                        query(w, ep.identity.toLatin1() + '.', w->addressType);
                    }
                    return;
                }
                w->rememberRetry(until);
            }
            w->zone.clear();
            w->alternatives.clear();
            defer(w, w->earliest);
        });
    }

    void discoveryFailed(Watch *w)
    {
        const qint64 now = clock.elapsed();
        const qint64 wait = qBound(qint64(1000), services[primary.key()].blocked(w->owner) - now, qint64(60000));
        report(w, -1, QStringLiteral("No authorized DNS Push service"), quint32(wait));
        w->zone.clear();
        w->alternatives.clear();
        w->addressType = 0;
        defer(w, now + wait);
    }

    void query(Watch *w, const QByteArray &name, int type)
    {
        w->query = resolver && resolver->d->sess && resolver->d->mode == QJDns::Unicast
            && !resolver->d->shutting_down ? resolver->queryStart(name, type) : -1;
        if(w->query < 0)
            discoveryFailed(w);
        else
            lookups.insert(w->query, w);
    }

    void discovered(int id, const QJDns::Response &response)
    {
        auto *w = lookups.take(id);
        if(!w)
            return;
        w->query = -1;
        if(w->addressType) {
            const int type = w->addressType;
            w->addressType = 0;
            const auto name = w->resolving.identity.toLatin1() + '.';
            for(const auto &r : response.answerRecords) {
                if(r.type == type && r.haveKnown && canonical(r.owner) == name && !r.address.isNull()
                   && !r.address.isMulticast() && services[w->resolving.key()].blocked(w->owner) <= clock.elapsed()) {
                    if(!w->resolving.addresses.contains(r.address.toString()))
                        w->resolving.addresses.append(r.address.toString());
                }
            }
            if(type == QJDns::A) {
                w->addressType = QJDns::Aaaa;
                query(w, name, w->addressType);
            } else {
                if(!w->resolving.addresses.isEmpty()) {
                    w->resolving.host = w->resolving.addresses.takeFirst();
                    w->alternatives.prepend(w->resolving);
                }
                next(w);
            }
            return;
        }
        if(w->zone.isEmpty()) {
            // Only use an SOA at a label boundary enclosing this query.
            const auto records = response.answerRecords + response.authorityRecords;
            for(QByteArray name = w->search; !name.isEmpty(); name = parentName(name)) {
                for(const auto &r : records) {
                    if(r.type == 6 && canonical(r.owner) == name) {
                        w->zone = name;
                        if(w->notAuth > clock.elapsed()) {
                            auto &zones = services[primary.key()].zones;
                            zones[name] = qMax(zones.value(name), w->notAuth);
                        }
                        query(w, "_dns-push-tls._tcp." + name, QJDns::Srv);
                        return;
                    }
                }
            }
            w->search = parentName(w->search);
            if(parentName(w->search).isEmpty())
                discoveryFailed(w);
            else
                query(w, w->search, 6);
            return;
        }

        QList<QJDns::Record> targets;
        const auto expected = "_dns-push-tls._tcp." + w->zone;
        for(const auto &r : response.answerRecords) {
            if(r.type == QJDns::Srv && r.haveKnown && canonical(r.owner) == expected
               && r.name != "." && r.port > 0 && r.port != 53)
                targets.append(r);
        }
        // RFC 2782 weighted selection without replacement, by priority.
        std::stable_sort(targets.begin(), targets.end(), [](const QJDns::Record &a, const QJDns::Record &b) {
            return a.priority != b.priority ? a.priority < b.priority : a.weight < b.weight;
        });
        while(!targets.isEmpty()) {
            int total = 0;
            for(const auto &r : targets) {
                if(r.priority != targets.first().priority)
                    break;
                total += r.weight;
            }
            int selection = QRandomGenerator::global()->bounded(total + 1);
            int index = 0;
            while(selection > targets.at(index).weight)
                selection -= targets.at(index++).weight;
            const auto target = targets.takeAt(index);
            QByteArray name = canonical(target.name);
            name.chop(1);
            if(name.isEmpty() || name.contains('\\') || name.contains('\0'))
                continue;
            const auto host = QString::fromLatin1(name);
            const auto approve = authorize;
            QPointer<Watch> guard(w);
            const auto zone = w->zone;
            const bool allowed = approve(zone, host, quint16(target.port));
            if(!guard)
                return;
            if(allowed)
                w->alternatives.append(Endpoint { host, quint16(target.port), host, {} });
        }
        if(w->alternatives.isEmpty())
            discoveryFailed(w);
        else
            next(w);
    }
};

QJDnsPush::QJDnsPush(const QString &server, quint16 port, const QNetworkProxy &proxy, const QString &peerName,
                     DriverFactory factory, QObject *parent)
    : QObject(parent), d(new Private(this, {server, port, peerName.isEmpty() ? server : peerName, {} }, proxy, factory))
{
    qRegisterMetaType<Changes>("QJDnsPush::Changes");
}

QJDnsPush::~QJDnsPush()
{
    delete d;
}

bool QJDnsPush::enableDiscovery(QJDns *resolver, Authorize authorize)
{
    if(!resolver || resolver->thread() != thread() || !authorize || !d->watches.isEmpty()
       || !resolver->d->sess || resolver->d->mode != QJDns::Unicast || resolver->d->shutting_down)
        return false;
    if(d->resolver)
        d->resolver->disconnect(d);
    d->resolver = resolver;
    d->authorize = std::move(authorize);
    connect(resolver, &QJDns::resultsReady, d, [this](int id, const QJDns::Response &r) { d->discovered(id, r); });
    connect(resolver, &QJDns::error, d, [this](int id, QJDns::Error) { d->discovered(id, {}); });
    auto offline = [this]() {
        for(auto *w : d->lookups.values()) {
            w->query = -1;
            d->discoveryFailed(w);
        }
        d->lookups.clear();
    };
    connect(resolver, &QObject::destroyed, d, offline);
    connect(resolver, &QJDns::shutdownFinished, d, offline);
    return true;
}

int QJDnsPush::subscribe(const QByteArray &owner, quint16 type, quint16 recordClass)
{
    const auto name = canonical(owner);
    if(!type || !recordClass || name.isEmpty() || d->primary.host.isEmpty()
       || !d->primary.port || d->primary.port == 53 || d->sequence == INT_MAX)
        return -1;
    Watch *w = nullptr;
    for(auto *candidate : d->watches) {
        if(candidate->owner == name && candidate->type == type && candidate->cls == recordClass) {
            w = candidate;
            break;
        }
    }
    if(!w) {
        if(d->watches.size() >= 1024)
            return -1;
        w = new Watch;
        w->setParent(d);
        w->owner = name;
        w->cls = recordClass;
        w->type = type;
        d->watches.insert(w);
        d->defer(w, d->clock.elapsed());
    }
    const int id = ++d->sequence;
    w->consumers.insert(id);
    d->consumers.insert(id, w);
    if(w->active) {
        const Changes snapshot = w->cache.values();
        QTimer::singleShot(0, w, [this, id, snapshot]() {
            QPointer<QJDnsPush> guard(this);
            if(d->consumers.contains(id))
                emit subscribed(id);
            if(guard && d->consumers.contains(id) && !snapshot.isEmpty())
                emit updated(id, snapshot);
        });
    }
    return id;
}

void QJDnsPush::unsubscribe(int id)
{
    auto *w = d->consumers.take(id);
    if(!w)
        return;
    w->consumers.remove(id);
    if(!w->consumers.isEmpty())
        return;
    const int query = w->query;
    d->lookups.remove(query);
    auto *l = w->link;
    if(l) {
        l->detach(w);
        if(w->remote) {
            if(!w->active)
                l->cancelledZones.insert(w->remote, w->zone.isEmpty() ? w->owner : w->zone);
            d->handle(l, jdns_push_unsubscribe(l->session, d->clock.elapsed(), w->remote));
        }
    }
    d->watches.remove(w);
    d->clear(w);
    delete w;
    if(query >= 0 && d->resolver) {
        d->resolver->queryCancel(query);
        return;
    }
    if(l) {
        if(l->watchers.isEmpty() && !l->ready) {
            d->links.remove(l->endpoint.key());
            d->dispose(l, l->session != nullptr);
        } else {
            d->step(l);
        }
    }
}

bool QJDnsPush::reconfirm(int id, const Change &value)
{
    auto *w = d->consumers.value(id);
    if(!w || !w->active || value.operation != Add || canonical(value.record.owner) != w->owner)
        return false;
    auto it = w->cache.constFind(recordKey(value));
    if(it == w->cache.cend())
        return false;
    const auto &record = it->record;
    jdns_rr_t rr = {};
    rr.owner = const_cast<unsigned char *>(bytes(record.owner));
    rr.type = record.type;
    rr.qclass = it->recordClass;
    rr.rdata = const_cast<unsigned char *>(bytes(record.rdata));
    rr.rdlength = record.rdata.size();
    auto *l = w->link;
    auto *e = jdns_push_reconfirm(l->session, d->clock.elapsed(), &rr);
    if(!e)
        return false;
    d->handle(l, e);
    d->step(l);
    return true;
}
