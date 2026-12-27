// SPDX-License-Identifier: LGPL-2.1-or-later

#include "stunmessage.h"
#include "stuntypes.h"
#include "transportaddress.h"
#include <iris/ice176.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUdpSocket>
#include <QtCrypto>
#include <functional>
#include <utility>

using namespace XMPP;

static void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

static bool until(const std::function<bool()> &done)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return done();
}

// A loopback TURN control endpoint. Hold authenticated Allocate replies so the
// test can verify gathering does not finish while a relay is still pending.
class TurnServer {
    struct Pending {
        StunMessage      request;
        TransportAddress client;
    };
    QUdpSocket       socket_;
    QTcpServer       listener_;
    QTcpSocket      *stream_ = nullptr;
    QByteArray       input_;
    QList<Pending>   pending_;
    const QByteArray key_ = QCryptographicHash::hash("test-user:ice-test:test-password", QCryptographicHash::Md5);
    void             reply(const StunMessage &request, const TransportAddress &client, bool reject, bool authenticated)
    {
        StunMessage response;
        response.setClass(reject ? StunMessage::ErrorResponse : StunMessage::SuccessResponse);
        response.setMethod(request.method());
        response.setId(request.id());
        QList<StunMessage::Attribute> attributes;
        if (reject) {
            attributes.append(
                { StunTypes::ERROR_CODE, StunTypes::createErrorCode(authenticated ? 486 : 401, "test response") });
            if (!authenticated) {
                attributes.append({ StunTypes::REALM, "ice-test" });
                attributes.append({ StunTypes::NONCE, "test-nonce" });
            }
        } else {
            if (request.method() != StunTypes::Refresh)
                attributes.append({ StunTypes::XOR_MAPPED_ADDRESS,
                                    StunTypes::createXorMappedAddress(mapped(), response.magic(), response.id()) });
            if (request.method() == StunTypes::Allocate)
                attributes.append({ StunTypes::XOR_RELAYED_ADDRESS,
                                    StunTypes::createXorRelayedAddress(relay(), response.magic(), response.id()) });
            if (request.method() != StunTypes::Binding)
                attributes.append({ StunTypes::LIFETIME,
                                    StunTypes::createLifetime(request.method() == StunTypes::Refresh ? 0 : 600) });
        }
        response.setAttributes(attributes);
        const auto packet
            = response.toBinary(StunMessage::Fingerprint | (authenticated ? StunMessage::MessageIntegrity : 0), key_);
        if (stream_) {
            if (disconnectOnRefresh && request.method() == StunTypes::Refresh) {
                stream_->disconnectFromHost();
                return;
            }
            // A TCP read can split even the initial STUN header.
            stream_->write(packet.left(3));
            QTimer::singleShot(5, stream_, [this, packet] { stream_->write(packet.mid(3)); });
            return;
        }
        check(socket_.writeDatagram(packet, client.addr, quint16(client.port)) == packet.size(),
              "TURN fixture send failed");
    }
    void receive()
    {
        while (socket_.hasPendingDatagrams()) {
            QByteArray   packet(int(socket_.pendingDatagramSize()), '\0');
            QHostAddress address;
            quint16      port = 0;
            socket_.readDatagram(packet.data(), packet.size(), &address, &port);
            process(packet, { address, port });
        }
    }
    void receiveStream()
    {
        input_ += stream_->readAll();
        while (!input_.isEmpty()) {
            const auto packet = StunMessage::readStun(reinterpret_cast<const quint8 *>(input_.constData()), input_.size());
            if (packet.isNull())
                break;
            input_.remove(0, packet.size());
            process(packet, { stream_->peerAddress(), stream_->peerPort() });
        }
    }
    void process(const QByteArray &packet, const TransportAddress &client)
    {
        auto request = StunMessage::fromBinary(packet);
        check(!request.isNull() && request.mclass() == StunMessage::Request, "Unexpected TURN fixture packet");
        if (request.method() == StunTypes::Binding) {
            ++bindings;
            reply(request, client, false, false);
        } else if (!request.hasAttribute(StunTypes::USERNAME)) {
            check(request.method() == StunTypes::Allocate, "Unexpected unauthenticated TURN method");
            reply(request, client, true, false);
        } else {
            request = StunMessage::fromBinary(packet, nullptr,
                                              StunMessage::MessageIntegrity | StunMessage::Fingerprint, key_);
            check(!request.isNull(), "TURN request integrity check failed");
            if (request.method() == StunTypes::Allocate) {
                quint8 protocol = 0;
                check(StunTypes::parseRequestedTransport(request.attribute(StunTypes::REQUESTED_TRANSPORT), &protocol)
                          && protocol == 17, "Expected a UDP relay allocation");
                ++allocations;
                pending_.append({ request, client });
            } else {
                check(request.method() == StunTypes::Refresh, "Unexpected authenticated TURN method");
                reply(request, client, false, true);
            }
        }
    }

public:
    bool disconnectOnRefresh = false;
    int  bindings = 0, allocations = 0;
    explicit TurnServer(bool tcp)
    {
        if (tcp) {
            check(listener_.listen(QHostAddress::LocalHost), "Cannot listen for TURN TCP");
            QObject::connect(&listener_, &QTcpServer::newConnection, &listener_, [this] {
                stream_ = listener_.nextPendingConnection();
                QObject::connect(stream_, &QTcpSocket::readyRead, stream_, [this] { receiveStream(); });
            });
            return;
        }
        check(socket_.bind(QHostAddress(QHostAddress::LocalHost), 0), "Cannot bind TURN fixture");
        QObject::connect(&socket_, &QUdpSocket::readyRead, &socket_, [this] { receive(); });
    }
    TransportAddress address() const
    {
        return { QHostAddress::LocalHost, listener_.isListening() ? listener_.serverPort() : socket_.localPort() };
    }
    static TransportAddress mapped() { return { QHostAddress("198.51.100.17"), 54321 }; }
    static TransportAddress relay() { return { QHostAddress("192.0.2.55"), 55000 }; }
    void disconnectClient() { stream_->disconnectFromHost(); }
    void complete(bool reject)
    {
        const auto requests = std::exchange(pending_, {});
        for (const auto &pending : requests)
            reply(pending.request, pending.client, reject, true);
    }
};

static void gather(bool expose, bool trickle, bool reject, bool tcp = false)
{
    qInfo("Gathering: expose=%d trickle=%d reject=%d tcp=%d", expose, trickle, reject, tcp);
    TurnServer server(tcp);
    server.disconnectOnRefresh = tcp && !trickle;
    Ice176 ice;
    ice.setLocalAddresses({ Ice176::LocalAddress { QHostAddress::LocalHost } });
    ice.setComponentCount(1);
    ice.setAllowIpExposure(expose);
    ice.setUseStunRelayUdp(!tcp);
    bool failed = false;
    QObject::connect(&ice, &Ice176::error, [&](Ice176::Error) { failed = true; });
    Ice176::Features features = trickle ? Ice176::Features(Ice176::Trickle) : Ice176::Features();
    if (tcp || !expose)
        features |= Ice176::Tcp | Ice176::TcpPortMapping | Ice176::UdpPortMapping;
    ice.setLocalFeatures(features);
    TurnServer udp(false);
    const auto udpAddress = tcp ? udp.address() : server.address();
    ice.setStunBindService(udpAddress.addr, udpAddress.port);
    ice.setStunRelayUdpService(udpAddress.addr, udpAddress.port, "test-user", QCA::SecureArray("test-password"));
    if (tcp)
        ice.setStunRelayTcpService(server.address().addr, server.address().port, "test-user",
                                   QCA::SecureArray("test-password"));
    QList<Ice176::Candidate> candidates;
    QObject::connect(&ice, &Ice176::localCandidatesReady, [&](const QList<Ice176::Candidate> &batch) {
        candidates += batch;
        check(!ice.isLocalGatheringComplete() || expose || reject || !candidates.isEmpty(),
              "Gathering completion preceded relay candidate delivery");
    });
    bool stopped = false;
    QObject::connect(&ice, &Ice176::stopped, [&] { stopped = true; });
    ice.start(Ice176::Initiator);
    // Check before deferred transport startup reparents the bound sockets.
    check(ice.findChildren<QUdpSocket *>().isEmpty() == tcp, "Unexpected UDP socket allocation");
    check(until([&] { return server.allocations || ice.isLocalGatheringComplete(); }),
          "No TURN allocation was requested");
    check(server.allocations == 1, "ICE completed gathering without starting TURN");
    check(!ice.isLocalGatheringComplete(), "ICE completed gathering before its pending TURN response");
    server.complete(reject);
    check(until([&] { return ice.isLocalGatheringComplete(); }), "ICE did not finish TURN gathering");
    check(failed == (tcp && reject), "Unexpected TCP-only failure status");
    check(!udp.allocations && !udp.bindings, "TCP-only ICE contacted a UDP service");
    int relays = 0, hosts = 0, reflexive = 0;
    for (const auto &candidate : candidates) {
        if (candidate.type == "relay") {
            ++relays;
            check(candidate.protocol == "udp", "TCP server transport leaked into ICE protocol");
            check(candidate.ip == TurnServer::relay().addr && candidate.port == TurnServer::relay().port,
                  "Wrong relay address");
            if (expose)
                check(candidate.rel_addr == TurnServer::mapped().addr
                          && candidate.rel_port == TurnServer::mapped().port,
                      "Normal gathering lost its related address or port");
            else
                check(candidate.rel_addr.isNull() && candidate.rel_port == -1,
                      "Relay-only candidate exposed the client's address");
        } else if (candidate.type == "host")
            ++hosts;
        else if (candidate.type == "srflx")
            ++reflexive;
        else
            check(false, "Unexpected ICE candidate type");
    }
    check(relays == (reject ? 0 : 1), "Missing or duplicate TURN candidate");
    if (expose)
        check(hosts == 1 && reflexive >= 1 && server.bindings == 1, "Normal ICE gathering regressed");
    else
        check(hosts == 0 && reflexive == 0 && server.bindings == 0,
              "Relay-only ICE exposed a direct candidate or sent STUN binding");
    if (tcp && trickle && !reject) {
        server.disconnectClient();
        check(until([&] { return failed; }), "Lost TCP allocation was not reported");
    } else {
        ice.stop();
    }
    check(until([&] { return stopped; }), "ICE did not release its TURN allocation");
}

static void silentUdpService()
{
    TurnServer tcp(true);
    QUdpSocket silent;
    check(silent.bind(QHostAddress(QHostAddress::LocalHost), 0), "Cannot bind silent UDP endpoint");
    Ice176 ice;
    ice.setComponentCount(1);
    ice.setAllowIpExposure(false);
    ice.setLocalFeatures(Ice176::Trickle);
    ice.setLocalAddresses({ Ice176::LocalAddress { QHostAddress::LocalHost } });
    ice.setStunRelayUdpService(QHostAddress::LocalHost, silent.localPort(), "test-user", QCA::SecureArray("test-password"));
    ice.setStunRelayTcpService(tcp.address().addr, tcp.address().port, "test-user", QCA::SecureArray("test-password"));
    bool relay = false, stopped = false;
    QObject::connect(&ice, &Ice176::stopped, [&] { stopped = true; });
    QObject::connect(&ice, &Ice176::localCandidatesReady, [&](const QList<Ice176::Candidate> &batch) {
        for (const auto &c : batch) {
            check(c.type == "relay" && c.ip == TurnServer::relay().addr, "Unexpected direct candidate");
            relay = true;
        }
    });
    ice.start(Ice176::Initiator);
    check(until([&] { return silent.hasPendingDatagrams() && tcp.allocations; }), "TURN attempts did not overlap");
    tcp.complete(false);
    check(until([&] { return relay; }), "TCP relay blocked by silent UDP service");
    check(!ice.isLocalGatheringComplete(), "UDP allocation should still be pending");
    ice.stop();
    check(until([&] { return stopped; }), "Stopping with pending UDP allocation timed out");
}

static void missingTcpService()
{
    TurnServer udp(false);
    Ice176 ice;
    ice.setAllowIpExposure(false);
    ice.setUseStunRelayUdp(false);
    ice.setComponentCount(1);
    ice.setLocalAddresses({ Ice176::LocalAddress { QHostAddress::LocalHost } });
    ice.setStunRelayUdpService(udp.address().addr, udp.address().port, "test-user", QCA::SecureArray("test-password"));
    bool failed = false, stopped = false;
    QObject::connect(&ice, &Ice176::localCandidatesReady, [](const auto &) { qFatal("Unexpected fallback"); });
    QObject::connect(&ice, &Ice176::error, [&](Ice176::Error) { failed = true; });
    QObject::connect(&ice, &Ice176::stopped, [&] { stopped = true; });
    ice.start(Ice176::Initiator);
    check(until([&] { return stopped && failed; }), "Missing TCP service did not fail closed");
    check(!udp.allocations && !udp.bindings, "Missing TCP service triggered UDP fallback");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    missingTcpService();
    silentUdpService();
    gather(true, true, false);
    gather(false, true, false);
    gather(false, false, false);
    gather(false, true, true);
    gather(false, true, false, true);
    gather(false, false, false, true);
    gather(false, false, true, true);
    qInfo("ICE relay-only gathering and address privacy passed");
    return 0;
}
