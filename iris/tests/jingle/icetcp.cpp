// SPDX-License-Identifier: LGPL-2.1-or-later
#include <iris/ice176.h>
#include "icetcpmapping.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QtCrypto>
#include <functional>

using namespace XMPP;

static void check(bool result, const char *description)
{
    if (!result)
        qFatal("%s", description);
}

static bool waitFor(const std::function<bool()> &done, int timeout = 7000)
{
    QElapsedTimer time;
    time.start();
    while (!done() && time.elapsed() < timeout) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return done();
}

static void mapping()
{
    const QHostAddress local(QHostAddress::LocalHost);
    check(IceTcpMapping::gatewayFor(local).isNull(), "Loopback must not request router mappings");
    QUdpSocket router;
    check(router.bind(local, 0), "Cannot bind test gateway");
    int requests = 0, releases = 0;
    QObject::connect(&router, &QUdpSocket::readyRead, [&] {
        while (router.hasPendingDatagrams()) {
            QHostAddress ip;
            quint16 port;
            QByteArray packet(32, 0);
            packet.resize(int(router.readDatagram(packet.data(), packet.size(), &ip, &port)));
            QByteArray reply;
            if (packet == QByteArray(2, 0))
                reply = QByteArray::fromHex("0080000000000001cb00710a");
            else {
                check(packet.size() == 12 && packet.left(6) == QByteArray::fromHex("000200001234"),
                      "Wrong NAT-PMP operation or private port");
                if (packet.mid(6) == QByteArray(6, 0)) {
                    ++releases;
                    continue;
                }
                check(packet.mid(6) == QByteArray::fromHex(requests ? "abcd00000078" : "000000000078"),
                      "Unexpected lease or renewal");
                ++requests;
                // An unrelated mapping response must not complete gathering.
                router.writeDatagram(QByteArray::fromHex("00820000000000011235ffff00000002"), ip, port);
                reply = QByteArray::fromHex("00820000000000011234abcd00000002");
            }
            router.writeDatagram(reply, ip, port);
        }
    });
    int completed = 0;
    IceTcpMapping lease;
    QObject::connect(&lease, &IceTcpMapping::finished, [&](const TransportAddress &external) {
        check(external == TransportAddress(QHostAddress("203.0.113.10"), 0xabcd), "Wrong mapped address");
        ++completed;
    });
    check(lease.start({ local, 0x1234 }, { local, router.localPort() }), "Cannot start mapping");
    check(waitFor([&] { return requests == 2 && completed == 1; }), "Lease acquisition or renewal failed");
    lease.stop();
    check(waitFor([&] { return releases == 1; }), "Lease not released");
}

enum class Udp { Omit, Reachable, Silent };

static void exchange(bool activeInitiator, int count, bool both = false, Udp udp = Udp::Omit)
{
    const bool mixed = udp != Udp::Omit;
    QUdpSocket sink;
    if (udp == Udp::Silent)
        check(sink.bind(QHostAddress(QHostAddress::LocalHost), 0), "Cannot bind silent UDP endpoint");
    Ice176 first, second;
    QList<Ice176::Candidate> a, b;
    int ready = 0, stopped = 0, disconnected = 0;
    QObject::connect(&second, &Ice176::error, [&](Ice176::Error error) {
        if (error == Ice176::ErrorDisconnected)
            ++disconnected;
    });
    for (auto ice : { &first, &second }) {
        ice->setComponentCount(count);
        ice->setLocalAddresses({ Ice176::LocalAddress { QHostAddress::LocalHost } });
        ice->setLocalFeatures(Ice176::Tcp | Ice176::Trickle);
        QObject::connect(ice, &Ice176::componentReady, [&](int) { ++ready; });
        QObject::connect(ice, &Ice176::stopped, [&] { ++stopped; });
        QObject::connect(ice, &Ice176::localCandidatesReady, [&, ice](const QList<Ice176::Candidate> &list) {
            for (const auto &candidate : list) {
                if (candidate.protocol != "tcp") {
                    if (mixed && candidate.protocol == "udp")
                        (ice == &first ? a : b).append(candidate);
                    continue;
                }
                check(candidate.tcpType == "active" ? candidate.port == 9
                                                    : candidate.tcpType == "passive" && candidate.port > 0,
                      "Invalid TCP candidate");
                if (both || (candidate.tcpType == "active") == ((ice == &first) == activeInitiator))
                    (ice == &first ? a : b).append(candidate);
            }
        });
    }
    first.start(Ice176::Initiator);
    second.start(Ice176::Responder);
    check(waitFor([&] { return a.size() == (mixed ? 3 : both ? 2 : 1) * count && b.size() == a.size(); }), "Missing direct TCP candidates");
    first.setRemoteCredentials(second.localUfrag(), second.localPassword());
    second.setRemoteCredentials(first.localUfrag(), first.localPassword());
    // Preserve the higher UDP priority but direct those checks to an endpoint
    // that never responds. TCP must be usable before the UDP checks time out.
    if (udp == Udp::Silent) {
        for (auto list : { &a, &b })
            for (auto &candidate : *list)
                if (candidate.protocol == "udp")
                    candidate.port = sink.localPort();
    }
    QElapsedTimer elapsed;
    elapsed.start();
    first.addRemoteCandidates(b);
    second.addRemoteCandidates(a);
    for (auto ice : { &first, &second }) {
        ice->setRemoteGatheringComplete();
        ice->startChecks();
    }
    check(waitFor([&] { return ready == 2 * count; }), "TCP nomination failed");
    if (udp == Udp::Reachable) {
        const auto port = first.selectedCandidates().first().port;
        bool selectedUdp = false;
        for (const auto &candidate : a)
            if (candidate.protocol == "udp" && candidate.port == port)
                selectedUdp = true;
        check(selectedUdp, "Direct UDP should win over TCP");
    }
    for (int i = 0; i < count; ++i) {
        first.writeDatagram(i, QByteArray(mixed ? 500 : 65535, char('a' + i)));
        first.writeDatagram(i, "next");
        second.writeDatagram(i, QByteArray::number(i));
    }
    for (int i = 0; i < count; ++i) {
        check(waitFor([&] { return first.hasPendingDatagrams(i) && second.hasPendingDatagrams(i); }),
              "No bidirectional TCP data");
        check(first.readDatagram(i) == QByteArray::number(i), "Wrong TCP component");
        check(second.readDatagram(i) == QByteArray(mixed ? 500 : 65535, char('a' + i)), "Invalid maximum frame");
        check(waitFor([&] { return second.hasPendingDatagrams(i); }) && second.readDatagram(i) == "next",
              "Lost following frame");
    }
    if (udp == Udp::Silent) {
        check(sink.hasPendingDatagrams(), "No UDP check was attempted");
        qInfo("Bidirectional TCP data with silent UDP after %lld ms", static_cast<long long>(elapsed.elapsed()));
    }
    first.stop();
    if (udp == Udp::Reachable)
        second.stop();
    else
        check(waitFor([&] { return disconnected == 1; }), "Lost TCP connection did not fail ICE");
    check(waitFor([&] { return stopped == 2; }), "ICE stop timed out");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    mapping();
    exchange(true, 2);
    exchange(false, 1);
    exchange(true, 2, true);
    exchange(true, 1, true, Udp::Reachable);
    exchange(true, 1, true, Udp::Silent);
    qInfo("ICE TCP tests passed");
}
