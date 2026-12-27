// SPDX-License-Identifier: LGPL-2.1-or-later
#include "natportmapper.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QProcess>
#include <QTimer>
#include <QUdpSocket>
#include <QtEndian>
#include <functional>

static const QHostAddress local(QHostAddress::LocalHost);
static void check(bool value, const char *message)
{
    if (!value)
        qFatal("%s", message);
}
static void wait(const std::function<bool()> &done, const char *message)
{
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < 8500) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    check(done(), message);
}

static void datagrams(bool pcp, bool tcp, bool overlong = false)
{
    qInfo("pcp=%d tcp=%d", pcp, tcp);
    QUdpSocket router;
    check(router.bind(local, 0), "bind");
    int requests = 0, released = 0, ready = 0;
    QByteArray nonce;
    QObject::connect(&router, &QUdpSocket::readyRead, [&] {
        while (router.hasPendingDatagrams()) {
            QHostAddress host;
            quint16 port;
            QByteArray data(int(router.pendingDatagramSize()), 0);
            router.readDatagram(data.data(), data.size(), &host, &port);
            if (data.size() == 60 && !pcp) {
                router.writeDatagram(QByteArray::fromHex("0080000100000000"), host, port);
                continue;
            }
            if (data == QByteArray(2, 0)) {
                router.writeDatagram(QByteArray::fromHex("0080000000000001cb00710a"), host, port);
                continue;
            }
            const int offset = pcp ? 40 : 4;
            check(data.size() == (pcp ? 60 : 12), "packet size");
            check(qFromBigEndian<quint16>(data.data() + offset) == 4660, "internal port");
            if (pcp) {
                check(data.at(36) == (tcp ? 6 : 17), "PCP protocol");
                check(data.mid(8, 16) == QByteArray::fromHex("00000000000000000000ffff7f000001"), "client address");
                if (!requests)
                    nonce = data.mid(24, 12);
                check(data.mid(24, 12) == nonce, "nonce changed");
            } else
                check(data.at(1) == (tcp ? 2 : 1), "NAT-PMP protocol");
            if (!qFromBigEndian<quint32>(data.data() + (pcp ? 4 : 8))) {
                ++released;
                return;
            }
            if (requests++)
                check(qFromBigEndian<quint16>(data.data() + offset + 2) == 43981, "renew assigned port");
            QByteArray reply;
            if (pcp) {
                reply = data;
                reply[1] = char(129);
                qToBigEndian(quint32(2), reply.data() + 4);
                reply.replace(8, 16, QByteArray(16, 0));
                reply.replace(42, 18, QByteArray::fromHex("abcd00000000000000000000ffffcb00710a"));
            } else {
                reply = QByteArray::fromHex("00820000000000011234abcd00000002");
                reply[1] = char(128 + data[1]);
            }
            if (overlong)
                qToBigEndian(quint32(121), reply.data() + (pcp ? 4 : 12));
            auto wrong = reply;
            wrong[pcp ? 24 : 8] = char(wrong.at(pcp ? 24 : 8) ^ 1);
            wrong[pcp ? 42 : 10] = 1;
            router.writeDatagram(wrong, host, port);
            router.writeDatagram(reply, host, port);
        }
    });
    NatPortMapper mapper;
    mapper.setGateway(local, router.localPort());
    auto m = mapper.map(tcp ? QAbstractSocket::TcpSocket : QAbstractSocket::UdpSocket, 0, 4660, local, "test");
    QObject::connect(m, &NatPortMapping::mapped, [&] {
        ++ready;
        check(m->method() == (pcp ? NatPortMapping::Pcp : NatPortMapping::NatPmp), "method");
        check(m->externalPort() == 43981 && m->externalAddress() == QHostAddress("203.0.113.10"), "endpoint");
    });
    if (overlong) {
        bool failed = false;
        QObject::connect(m, &NatPortMapping::error, [&] { failed = true; });
        wait([&] { return failed && released == 1; }, "reject and revoke overlong lease");
        check(!ready, "overlong lease not published");
        return;
    }
    wait([&] { return requests == 2 && ready == 1; }, "renewal");
    delete m;
    wait([&] { return released == 1; }, "release");
}

static void upnp(bool permanentOnly, bool silentPermanent = false)
{
    QUdpSocket ssdp, silent;
    check(silent.bind(local, 0), "bind silent gateway");
    QTcpServer server;
    check(ssdp.bind(local, 1900) && server.listen(local), "loopback IGD");
    int adds = 0, deletes = 0;
    QObject::connect(&ssdp, &QUdpSocket::readyRead, [&] {
        QHostAddress ip;
        quint16 port;
        char data[1024];
        ssdp.readDatagram(data, sizeof(data), &ip, &port);
        for (auto host : { "192.0.2.99", "127.0.0.1" })
            ssdp.writeDatagram(QByteArray("HTTP/1.1 200 OK\r\nLOCATION: http://") + host + ":"
                + QByteArray::number(server.serverPort()) + "/root/device.xml\r\n\r\n", ip, port);
    });
    QObject::connect(&server, &QTcpServer::newConnection, [&] {
        auto s = server.nextPendingConnection();
        QObject::connect(s, &QTcpSocket::readyRead, s, [&, s] {
            const auto req = s->peek(s->bytesAvailable());
            if (!req.contains("\r\n\r\n") || (req.startsWith("POST") && !req.endsWith("</s:Envelope>")))
                return;
            s->readAll();
            QByteArray payload;
            if (req.startsWith("GET /root/device.xml"))
                payload = "<root><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                    "<controlURL>control</controlURL></service></root>";
            else {
                check(req.startsWith("POST /root/control "), "relative control URL");
                if (req.contains("#GetExternalIPAddress"))
                    payload = "<NewExternalIPAddress>203.0.113.11</NewExternalIPAddress>";
                else if (req.contains("#GetSpecificPortMappingEntry")) {
                    payload = QByteArray("<entry><NewInternalClient>127.0.0.1</NewInternalClient>"
                        "<NewInternalPort>12345</NewInternalPort><NewLeaseDuration>")
                        + (silentPermanent ? "0" : "120") + "</NewLeaseDuration></entry>";
                } else if (req.contains("#AddPortMapping")) {
                    ++adds;
                    check(req.contains("<NewLeaseDuration>120<") && req.contains("a&amp;b"), "lease / escaping");
                    if (permanentOnly)
                        payload = "<errorCode>725</errorCode>";
                    else if (adds == 1)
                        payload = "<errorCode>718</errorCode>";
                    else
                        payload = "<AddPortMappingResponse/>";
                } else {
                    check(req.contains("#DeletePortMapping"), "unknown action");
                    ++deletes;
                    payload = "<DeletePortMappingResponse/>";
                }
            }
            s->write(QByteArray("HTTP/1.0 ") + (payload.contains("errorCode") ? "500 Error" : "200 OK")
                     + "\r\nContent-Length: " + QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
            s->disconnectFromHost();
        });
    });
    NatPortMapper mapper;
    mapper.setGateway(local, silent.localPort());
    if (permanentOnly || silentPermanent)
        mapper.setMethod(NatPortMapping::Upnp);
    auto m = mapper.map(QAbstractSocket::TcpSocket, 0, 12345, local, "a&b");
    bool failed = false;
    QObject::connect(m, &NatPortMapping::error, [&] { failed = true; });
    wait([&] { return failed || m->isMapped(); }, "IGD response");
    check(failed == (permanentOnly || silentPermanent) && adds == (permanentOnly ? 1 : 2), "IGD lease policy");
    if (silentPermanent)
        wait([&] { return deletes == 1; }, "persistent IGD rule was not revoked");
    if (!failed) {
        check(m->method() == NatPortMapping::Upnp && silent.hasPendingDatagrams(), "automatic IGD fallback");
        check(m->externalPort() >= 49152, "port conflict");
        m->unmap();
        wait([&] { return deletes == 1; }, "IGD deletion");
    }
}

static void cancel()
{
    QUdpSocket router;
    check(router.bind(local, 0), "bind cancellation gateway");
    NatPortMapper mapper;
    mapper.setGateway(local, router.localPort());
    auto lease = mapper.map(QAbstractSocket::UdpSocket, 0, 1234, local, "cancel");
    int notifications = 0;
    QObject::connect(lease, &NatPortMapping::unmapped, [&] { ++notifications; });
    lease->unmap();
    lease->unmap();
    QCoreApplication::processEvents();
    check(notifications == 1 && !router.hasPendingDatagrams(), "cancelled mapping sent traffic");
}

// Real process death: no destructors, explicit deletion or renewal. The
// simulated gateway expires the two-second lease granted to the child.
static void crash()
{
    QUdpSocket router;
    check(router.bind(local, 0), "bind crash gateway");
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), { "--client", QString::number(router.localPort()) });
    wait([&] { return router.hasPendingDatagrams(); }, "child PCP request");
    QHostAddress ip;
    quint16 port;
    QByteArray data(60, 0);
    check(router.readDatagram(data.data(), data.size(), &ip, &port) == 60, "PCP request");
    check(qFromBigEndian<quint32>(data.data() + 4) == 120, "bounded PCP request");
    data[1] = char(129);
    data.replace(8, 16, QByteArray(16, 0));
    data.replace(42, 18, QByteArray::fromHex("abcd00000000000000000000ffffcb00710a"));
    qToBigEndian(quint32(2), data.data() + 4);
    router.writeDatagram(data, ip, port);
    check(child.waitForReadyRead(3000) && child.readAllStandardOutput().contains("mapped"), "child mapping");
    child.kill();
    check(child.waitForFinished(2000), "kill mapping client");
    check(!router.waitForReadyRead(2200), "renewal after process death");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    if (argc == 3 && app.arguments().at(1) == "--client") {
        NatPortMapper mapper;
        mapper.setGateway(local, app.arguments().last().toUShort());
        auto lease = mapper.map(QAbstractSocket::TcpSocket, 0, 12345, local, "child");
        QObject::connect(lease, &NatPortMapping::mapped, [] { puts("mapped"); fflush(stdout); });
        QTimer::singleShot(5000, &app, &QCoreApplication::quit);
        return app.exec();
    }
    crash();
    check(NatPortMapper::gatewayFor(local).isNull(), "loopback must never select a router");
    for (bool tcp : { false, true }) {
        datagrams(true, tcp);
        datagrams(false, tcp);
        datagrams(true, tcp, true);
        datagrams(false, tcp, true);
    }
    cancel();
    upnp(false);
    upnp(true);
    upnp(false, true);
    qInfo("Mapper tests passed");
}
