// SPDX-License-Identifier: LGPL-2.1-or-later
#include "natportmapper.h"
#include "igd_p.h"
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QTimer>
#include <QUdpSocket>
#include <QtEndian>

namespace {
constexpr quint32 Lease = IgdClient::LeaseSeconds;
constexpr int PcpMap = 1;

QByteArray wireAddress(const QHostAddress &ip)
{
    if (ip.isNull())
        return QByteArray(16, 0);
    const auto bytes = ip.toIPv6Address();
    return QByteArray(reinterpret_cast<const char *>(bytes.c), 16);
}

QHostAddress readAddress(const char *data)
{
    QHostAddress ip(reinterpret_cast<const quint8 *>(data));
    bool ok = false;
    const auto v4 = ip.toIPv4Address(&ok);
    return ok ? QHostAddress(v4) : ip;
}

bool valid(const QHostAddress &ip)
{
    return !ip.isNull() && !ip.isMulticast() && ip != QHostAddress::AnyIPv4
        && ip != QHostAddress::AnyIPv6 && ip != QHostAddress::Broadcast;
}
}

class NatPortMapping::Private : public QObject {
public:
    NatPortMapping *q;
    QAbstractSocket::SocketType transport;
    QHostAddress local, gateway, external, publicIp;
    quint16 internal, suggested, port = 0, serverPort;
    QString label;
    Method method;
    bool automatic, autoGateway, release = true, closed = false, established = false;
    bool awaiting = false, asked = false, queryingAddress = true;
    int attempts = 0;
    QByteArray nonce;
    QUdpSocket udp;
    QTimer timer, expiry;
    IgdClient *igd = nullptr;

    explicit Private(NatPortMapping *owner) : QObject(owner), q(owner), udp(this), timer(this), expiry(this)
    {
        timer.setSingleShot(true);
        expiry.setSingleShot(true);
        connect(&udp, &QUdpSocket::readyRead, this, &Private::receive);
        connect(&timer, &QTimer::timeout, this, [this] {
            if (!awaiting) {
                if (autoGateway && NatPortMapper::gatewayFor(local) != gateway)
                    return fail();
                attempts = 0;
                queryingAddress = true; // A WAN address can change during a lease.
                awaiting = true;
                if (igd) {
                    timer.start(5000);
                    return igd->renew();
                }
            }
            if (igd)
                return fail(true);
            if (attempts >= (method == Pcp ? 2 : 3))
                return fallback();
            send();
        });
        connect(&expiry, &QTimer::timeout, this, [this] { fail(); });
    }

    void start()
    {
        if (closed)
            return;
        if (autoGateway)
            gateway = NatPortMapper::gatewayFor(local);
        if (!valid(local) || !valid(gateway) || !serverPort || !internal || local.protocol() != gateway.protocol()
            || (transport != QAbstractSocket::TcpSocket && transport != QAbstractSocket::UdpSocket)
            || (method != Pcp && local.protocol() != QAbstractSocket::IPv4Protocol))
            return fail();
        if (method == Upnp)
            return discover();
        udp.setProxy(QNetworkProxy::NoProxy);
        if (!udp.bind(local, 0))
            return fail();
        // RFC 6887 section 11.2. One nonce for creation, renewal and deletion.
        for (int i = 0; i < 3; ++i) {
            const auto value = QRandomGenerator::system()->generate();
            nonce.append(reinterpret_cast<const char *>(&value), 4);
        }
        awaiting = true;
        send();
    }

    QByteArray packet(quint32 lifetime) const
    {
        const auto preferred = port ? port : suggested;
        if (method == Pcp) {
            QByteArray data(60, 0);
            data[0] = 2;
            data[1] = PcpMap;
            qToBigEndian(lifetime, data.data() + 4);
            data.replace(8, 16, wireAddress(local));
            data.replace(24, 12, nonce);
            data[36] = transport == QAbstractSocket::TcpSocket ? 6 : 17;
            qToBigEndian(internal, data.data() + 40);
            qToBigEndian(preferred, data.data() + 42);
            data.replace(44, 16, wireAddress(external));
            return data;
        }
        if (queryingAddress && lifetime)
            return QByteArray(2, 0);
        QByteArray data(12, 0);
        data[1] = transport == QAbstractSocket::TcpSocket ? 2 : 1;
        qToBigEndian(internal, data.data() + 4);
        if (lifetime)
            qToBigEndian(preferred, data.data() + 6);
        qToBigEndian(lifetime, data.data() + 8);
        return data;
    }

    void send()
    {
        const auto data = packet(Lease);
        asked = data.size() > 2;
        udp.writeDatagram(data, gateway, serverPort);
        timer.start((method == Pcp ? 1000 : 250) << attempts++);
    }

    void fallback()
    {
        if (!automatic || established || local.protocol() != QAbstractSocket::IPv4Protocol)
            return fail();
        if (method == Pcp) {
            method = NatPmp;
            attempts = 0;
            return send();
        }
        // A lost allocation reply is ambiguous. Don't create another
        // overlapping lease with a different protocol.
        if (asked)
            return fail();
        discover();
    }

    void discover()
    {
        udp.close();
        method = Upnp;
        awaiting = true;
        timer.start(5000);
        igd = new IgdClient(this);
        igd->discover(local, gateway, internal, suggested ? suggested : internal,
                      transport == QAbstractSocket::TcpSocket, label, [this](QHostAddress ip, quint16 assigned, quint32 duration) {
            if (!closed)
                accept(ip, assigned, duration);
        });
    }

    void receive()
    {
        while (udp.hasPendingDatagrams()) {
            char data[1101];
            QHostAddress sender;
            quint16 sourcePort;
            const auto n = udp.readDatagram(data, sizeof(data), &sender, &sourcePort);
            if (n < 0)
                return;
            if (!awaiting || sender != gateway || sourcePort != serverPort || n < 8)
                continue;
            if (method == Pcp) {
                // Older NAT-PMP gateways signal unsupported version with v0.
                if (n == 8 && data[0] == 0 && (quint8(data[1]) == 128 || quint8(data[1]) == 129) && qFromBigEndian<quint16>(data + 2) == 1)
                    return fallback();
                if (n < 24 || n > 1100 || n % 4 || data[0] != 2 || quint8(data[1]) != (128 | PcpMap))
                    continue;
                if (data[3] == 1 || data[3] == 4)
                    return fallback();
                if (data[3] != 0)
                    return fail();
                if (n < 60 || QByteArray(data + 24, 12) != nonce
                    || data[36] != (transport == QAbstractSocket::TcpSocket ? 6 : 17)
                    || qFromBigEndian<quint16>(data + 40) != internal)
                    continue;
                return accept(readAddress(data + 44), qFromBigEndian<quint16>(data + 42),
                              qFromBigEndian<quint32>(data + 4));
            }
            if (data[0] || quint8(data[1]) != (128 | quint8(packet(Lease).at(1))))
                continue;
            if (qFromBigEndian<quint16>(data + 2))
                return fail();
            if (queryingAddress && n == 12) {
                publicIp = QHostAddress(qFromBigEndian<quint32>(data + 8));
                if (!valid(publicIp) || publicIp.isLoopback())
                    return fail();
                queryingAddress = false;
                attempts = 0;
                send();
            } else if (asked && n == 16 && qFromBigEndian<quint16>(data + 8) == internal) {
                return accept(publicIp, qFromBigEndian<quint16>(data + 10), qFromBigEndian<quint32>(data + 12));
            }
        }
    }

    void accept(const QHostAddress &ip, quint16 assigned, quint32 lifetime)
    {
        if (!valid(ip) || ip.isLoopback() || !assigned || !lifetime)
            return fail(true);
        // A gateway can grant a longer lease than requested. Never renew
        // such a mapping. Try to revoke it immediately, even on initial setup.
        if (lifetime > Lease) {
            external = ip;
            port = assigned;
            return fail(true);
        }
        const bool changed = !established || ip != external || assigned != port;
        established = true;
        awaiting = false;
        external = ip;
        port = assigned;
        const int ms = int(lifetime) * 1000;
        expiry.start(ms);
        timer.start(ms / 2 + QRandomGenerator::global()->bounded(ms / 8));
        if (changed)
            emit q->mapped();
    }

    void stop(bool remove)
    {
        closed = true;
        timer.stop();
        expiry.stop();
        if (igd) {
            if (remove)
                igd->remove();
            // A SOAP reply can synchronously trigger cancellation.
            const auto sockets = igd->findChildren<QAbstractSocket *>();
            for (auto socket : sockets) {
                socket->disconnect();
                socket->abort();
            }
            igd->deleteLater();
            igd = nullptr;
        } else if (remove && (asked || established) && udp.state() == QAbstractSocket::BoundState) {
            udp.writeDatagram(packet(0), gateway, serverPort);
        }
        established = false;
        udp.close();
    }

    void fail(bool revoke = false)
    {
        if (closed)
            return;
        stop(revoke);
        emit q->error();
    }
};

NatPortMapping::NatPortMapping(QObject *parent) : QObject(parent), d(new Private(this)) {}
NatPortMapping::~NatPortMapping() { if (!d->closed) d->stop(d->release); }
QAbstractSocket::SocketType NatPortMapping::protocol() const { return d->transport; }
quint16 NatPortMapping::internalPort() const { return d->internal; }
QHostAddress NatPortMapping::internalAddress() const { return d->local; }
quint16 NatPortMapping::externalPort() const { return d->port; }
QHostAddress NatPortMapping::externalAddress() const { return d->external; }
QString NatPortMapping::description() const { return d->label; }
NatPortMapping::Method NatPortMapping::method() const { return d->method; }
bool NatPortMapping::isMapped() const { return d->established; }
void NatPortMapping::setAutoUnmap(bool enabled) { d->release = enabled; }
void NatPortMapping::unmap()
{
    if (!d->closed) {
        d->stop(true);
        emit unmapped();
    }
}

NatPortMapper::NatPortMapper(QObject *parent) : QObject(parent)
{
    QTimer::singleShot(0, this, &NatPortMapper::initialized);
}

void NatPortMapper::setGateway(const QHostAddress &address, quint16 port)
{
    gateway = address;
    gatewayPort = port;
}

NatPortMapping *NatPortMapper::map(QAbstractSocket::SocketType protocol, quint16 externalPort, quint16 internalPort,
                                   const QHostAddress &local, const QString &description)
{
    auto mapping = new NatPortMapping(this);
    auto d = mapping->d;
    d->transport = protocol;
    d->internal = internalPort;
    d->suggested = externalPort;
    d->label = description;
    d->local = local;
    d->autoGateway = gateway.isNull();
    d->gateway = gateway;
    d->serverPort = gatewayPort;
    d->automatic = preferred == NatPortMapping::Automatic;
    d->method = d->automatic ? NatPortMapping::Pcp : preferred;
    QTimer::singleShot(0, d, &NatPortMapping::Private::start);
    return mapping;
}
