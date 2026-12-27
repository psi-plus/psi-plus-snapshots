// SPDX-License-Identifier: LGPL-2.1-or-later
#include "icetcpmapping.h"
#include <QFile>
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QtEndian>
#include <limits>
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <iphlpapi.h>
#endif

namespace XMPP {
QHostAddress IceTcpMapping::gatewayFor(const QHostAddress &local)
{
    if (local.protocol() != QAbstractSocket::IPv4Protocol
        || !(local.isInSubnet(QHostAddress(0x0a000000), 8) || local.isInSubnet(QHostAddress(0xac100000), 12)
             || local.isInSubnet(QHostAddress(0xc0a80000), 16)))
        return {};

    QHostAddress gateway;
    int index = -1;
#if defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    QFile routes(QStringLiteral("/proc/net/route"));
    if (!routes.open(QIODevice::ReadOnly))
        return {};
    unsigned best = std::numeric_limits<unsigned>::max();
    while (true) {
        const auto line = routes.readLine();
        if (line.isEmpty())
            break;
        const auto fields = line.simplified().split(' ');
        if (fields.size() < 8 || fields[1] != "00000000" || fields[7] != "00000000"
            || (fields[3].toUInt(nullptr, 16) & 3) != 3 || fields[6].toUInt() >= best)
            continue;
        best = fields[6].toUInt();
        index = QNetworkInterface::interfaceIndexFromName(QString::fromLocal8Bit(fields[0]));
        gateway = QHostAddress(qFromBigEndian(fields[2].toUInt(nullptr, 16)));
    }
#elif defined(Q_OS_WIN)
    MIB_IPFORWARDROW route {};
    if (GetBestRoute(0, qToBigEndian(local.toIPv4Address()), &route) != NO_ERROR || route.dwForwardMask)
        return {};
    gateway = QHostAddress(qFromBigEndian(quint32(route.dwForwardNextHop)));
    index = int(route.dwForwardIfIndex);
#endif
    if (index <= 0 || !gateway.toIPv4Address() || gateway == local || gateway.isMulticast() || gateway.isLoopback())
        return {};
    const auto entries = QNetworkInterface::interfaceFromIndex(index).addressEntries();
    for (const auto &entry : entries)
        if (entry.ip() == local && entry.prefixLength() > 0 && gateway.isInSubnet(local, entry.prefixLength())
            && gateway != entry.broadcast())
            return gateway;
    return {};
}

IceTcpMapping::IceTcpMapping(QObject *parent) : QObject(parent), socket_(this), timer_(this)
{
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &IceTcpMapping::send);
    connect(&socket_, &QUdpSocket::readyRead, this, &IceTcpMapping::receive);
}

IceTcpMapping::~IceTcpMapping() { pending_ = false; stop(); }

bool IceTcpMapping::start(const TransportAddress &listener, const TransportAddress &gateway)
{
    if (!listener.port || !gateway.isValid() || !gateway.port)
        return false;
    socket_.setProxy(QNetworkProxy::NoProxy);
    if (!socket_.bind(listener.addr, 0))
        return false;
    gateway_ = gateway;
    internalPort_ = listener.port;
    pending_ = true;
    send();
    return true;
}

QByteArray IceTcpMapping::request(quint32 lifetime) const
{
    QByteArray data(12, 0);
    data[1] = 2; // TCP
    qToBigEndian(internalPort_, data.data() + 4);
    if (lifetime)
        qToBigEndian(external_.port, data.data() + 6);
    qToBigEndian(lifetime, data.data() + 8);
    return data;
}

void IceTcpMapping::send()
{
    if (attempts_ >= 3) {
        complete({});
        return;
    }
    requested_ = !external_.addr.isNull();
    socket_.writeDatagram(requested_ ? request(120) : QByteArray(2, 0), gateway_.addr, gateway_.port);
    timer_.start(250 << attempts_++);
}

void IceTcpMapping::receive()
{
    while (socket_.hasPendingDatagrams()) {
        QHostAddress sender;
        quint16 port;
        char data[17];
        auto size = socket_.readDatagram(data, sizeof(data), &sender, &port);
        if (sender != gateway_.addr || port != gateway_.port || size != (requested_ ? 16 : 12)
            || data[0] != 0 || quint8(data[1]) != (requested_ ? 130 : 128))
            continue;
        if (qFromBigEndian<quint16>(data + 2)) {
            complete({});
            return;
        }
        if (!requested_) {
            QHostAddress ip(qFromBigEndian<quint32>(data + 8));
            if (!ip.toIPv4Address() || ip.isMulticast() || ip.isLoopback() || ip == QHostAddress::Broadcast)
                continue;
            external_.addr = ip;
            attempts_ = 0;
            send();
            continue;
        }
        const auto lifetime = qFromBigEndian<quint32>(data + 12);
        const auto assigned = qFromBigEndian<quint16>(data + 10);
        if (qFromBigEndian<quint16>(data + 8) != internalPort_ || !assigned || !lifetime || lifetime > 120)
            continue;
        external_.port = assigned;
        attempts_ = 0;
        timer_.start(int(lifetime) * 500);
        complete(external_);
        return;
    }
}

void IceTcpMapping::complete(const TransportAddress &address)
{
    if (!address.isValid())
        return stop();
    if (pending_) {
        pending_ = false;
        emit finished(address);
    }
}

void IceTcpMapping::stop()
{
    timer_.stop();
    if (requested_) {
        socket_.writeDatagram(request(0), gateway_.addr, gateway_.port);
        requested_ = false;
    }
    socket_.close();
    if (pending_) {
        pending_ = false;
        QTimer::singleShot(0, this, [this] { emit finished({}); });
    }
}
}
