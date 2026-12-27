// SPDX-License-Identifier: LGPL-2.1-or-later
#include <iris/portmapping.h>
#include <iris/irisnet/noncore/tcpportreserver.h>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QUdpSocket>
#include <QtEndian>

using namespace XMPP;

template<class Predicate> static void waitFor(Predicate done)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > 3000)
            qFatal("Timed out waiting for a port mapping transition");
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 20);
    }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QHostAddress local(QHostAddress::LocalHost);
    QUdpSocket router, udp;
    QTcpServer server;
    if (!router.bind(local, 0) || !udp.bind(local, 0) || !server.listen(local))
        return 1;
    TransportAddress gateway(local, router.localPort());
    int requests = 0, removed = 0;
    QObject::connect(&router, &QUdpSocket::readyRead, [&] {
        while (router.hasPendingDatagrams()) {
            QHostAddress source;
            quint16 port;
            QByteArray data(60, 0);
            if (router.readDatagram(data.data(), 60, &source, &port) != 60)
                qFatal("Expected PCP MAP");
            const auto seconds = qFromBigEndian<quint32>(data.constData() + 4);
            if (!seconds) {
                ++removed;
                continue;
            }
            if (seconds != 120)
                qFatal("Unexpected lease lifetime");
            ++requests;
            data[1] = char(129);
            data.replace(8, 16, QByteArray(16, 0));
            data.replace(42, 18, QByteArray::fromHex("abcd00000000000000000000ffffcb00710a"));
            router.writeDatagram(data, source, port);
        }
    });
    TcpPortServer shared(&server);
    auto tcp = shared.requestPortMapping(gateway);
    auto datagram = PortMapping::request(&udp, gateway);
    if (!tcp || !datagram || tcp != PortMapping::request(&server, gateway))
        return 2;
    waitFor([&] { return tcp->state() == PortMapping::Active && datagram->state() == PortMapping::Active; });
    if (requests != 2 || tcp->externalAddress().port != 43981 || shared.requestPortMapping(gateway) != tcp)
        return 3;
    udp.close();
    waitFor([&] { return removed == 1; });
    server.close();
    waitFor([&] { return removed == 2; });
    {
        QTcpServer temporary;
        if (!temporary.listen(local))
            return 4;
        auto lease = PortMapping::request(&temporary, gateway);
        waitFor([&] { return lease && lease->state() == PortMapping::Active; });
    }
    waitFor([&] { return removed == 3; });
    return requests == 3 ? 0 : 5;
}
