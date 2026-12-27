// SPDX-License-Identifier: LGPL-2.1-or-later
#include "natportmapper.h"
#include <QFile>
#include <QNetworkInterface>
#include <QtEndian>
#include <limits>
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <iphlpapi.h>
#endif


QHostAddress NatPortMapper::gatewayFor(const QHostAddress &local)
{
    if (local.protocol() != QAbstractSocket::IPv4Protocol
        || !(local.isInSubnet(QHostAddress(0x0a000000), 8) || local.isInSubnet(QHostAddress(0xac100000), 12)
             || local.isInSubnet(QHostAddress(0xc0a80000), 16)))
        return {};

    QHostAddress gateway;
    int index = -1;
    const auto interfaces = QNetworkInterface::allInterfaces();
    for (const auto &iface : interfaces) {
        const auto entries = iface.addressEntries();
        for (const auto &entry : entries)
            if (entry.ip() == local)
                index = iface.index();
    }
    if (index <= 0)
        return {};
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
        if (index != QNetworkInterface::interfaceIndexFromName(QString::fromLocal8Bit(fields[0])))
            continue;
        best = fields[6].toUInt();
        gateway = QHostAddress(qFromBigEndian(fields[2].toUInt(nullptr, 16)));
    }
#elif defined(Q_OS_WIN)
    MIB_IPFORWARDROW route {};
    if (GetBestRoute(0, qToBigEndian(local.toIPv4Address()), &route) != NO_ERROR || route.dwForwardMask)
        return {};
    gateway = QHostAddress(qFromBigEndian(quint32(route.dwForwardNextHop)));
    if (index != int(route.dwForwardIfIndex))
        return {};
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
