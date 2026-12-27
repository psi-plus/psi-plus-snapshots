// SPDX-License-Identifier: LGPL-2.1-or-later
#include "portmapping.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>
#ifdef IRIS_PORT_MAPPING
#include <natportmapper.h>
#endif

namespace XMPP {
class PortMapping::Private {
public:
    State state = Pending;
    TransportAddress local, external, gateway;
    QTimer *watch = nullptr;
#ifdef IRIS_PORT_MAPPING
    NatPortMapping *lease = nullptr;
#endif
};

PortMapping *PortMapping::request(QTcpServer *server, const TransportAddress &gateway)
{
    if (!server || !server->isListening())
        return nullptr;
    return acquire(server, { server->serverAddress(), server->serverPort() }, gateway);
}

PortMapping *PortMapping::request(QUdpSocket *socket, const TransportAddress &gateway)
{
    if (!socket || socket->state() != QAbstractSocket::BoundState)
        return nullptr;
    return acquire(socket, { socket->localAddress(), socket->localPort() }, gateway);
}

PortMapping *PortMapping::acquire(QObject *socket, const TransportAddress &local, TransportAddress gateway)
{
#ifdef IRIS_PORT_MAPPING
    if (!local.port || local.addr.isNull() || local.addr == QHostAddress::Any
        || local.addr == QHostAddress::AnyIPv4 || local.addr == QHostAddress::AnyIPv6)
        return nullptr;
    const bool automatic = !gateway.isValid();
    if (automatic) {
        gateway = { NatPortMapper::gatewayFor(local.addr), 5351 };
        if (!gateway.isValid())
            return nullptr;
    }
    const auto existing = socket->findChildren<PortMapping *>(QString(), Qt::FindDirectChildrenOnly);
    for (auto mapping : existing) {
        if (mapping->state() == Pending || mapping->state() == Active) {
            if (mapping->d->local == local)
                return mapping->d->gateway == gateway ? mapping : nullptr;
            mapping->release();
        }
    }
    return new PortMapping(socket, local, gateway, automatic);
#else
    Q_UNUSED(socket)
    Q_UNUSED(local)
    Q_UNUSED(gateway)
    return nullptr;
#endif
}

PortMapping::PortMapping(QObject *socket, const TransportAddress &local, const TransportAddress &gateway, bool automatic)
    : QObject(socket), d(new Private)
{
    d->local = local;
    d->gateway = gateway;
    Q_UNUSED(automatic)
#ifdef IRIS_PORT_MAPPING
    auto mapper = new NatPortMapper(this);
    if (!automatic)
        mapper->setGateway(gateway.addr, gateway.port);
    auto server = qobject_cast<QTcpServer *>(socket);
    const auto type = server ? QAbstractSocket::TcpSocket : QAbstractSocket::UdpSocket;
    d->lease = mapper->map(type, 0, local.port, local.addr, QStringLiteral("Iris"));
    connect(d->lease, &NatPortMapping::mapped, this, [this] {
        d->state = Active;
        d->external = { d->lease->externalAddress(), d->lease->externalPort() };
        emit changed();
    });
    connect(d->lease, &NatPortMapping::error, this, [this] {
        d->state = Failed;
        d->external = {};
        deleteLater();
        emit changed();
    });
    if (server) {
        // QTcpServer has no closed signal. Also cover close without destruction.
        d->watch = new QTimer(this);
        connect(d->watch, &QTimer::timeout, this, [this, server] {
            if (!server->isListening() || server->serverPort() != d->local.port
                || server->serverAddress() != d->local.addr)
                release();
        });
        d->watch->start(1000);
    } else {
        connect(static_cast<QUdpSocket *>(socket), &QUdpSocket::stateChanged, this,
                [this](QAbstractSocket::SocketState state) {
                    if (state == QAbstractSocket::UnconnectedState)
                        release();
                });
    }
    if (auto app = QCoreApplication::instance())
        connect(app, &QCoreApplication::aboutToQuit, this, &PortMapping::release);
#endif
}

PortMapping::~PortMapping() { delete d; }
PortMapping::State PortMapping::state() const { return d->state; }
TransportAddress PortMapping::externalAddress() const { return d->external; }
QHostAddress PortMapping::gatewayAddress() const { return d->gateway.addr; }

void PortMapping::release()
{
    if (d->state == Released || d->state == Failed)
        return;
    d->state = Released;
    d->external = {};
    if (d->watch)
        d->watch->stop();
#ifdef IRIS_PORT_MAPPING
    d->lease->unmap();
#endif
    deleteLater();
    emit changed();
}
}
