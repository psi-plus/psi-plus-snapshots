#include <QCoreApplication>
#include <QtCrypto>
#include <iris/dtls.h>
#include <iris/jingle-ft.h>
#include <iris/jingle-ice.h>
#include <iris/jingle-nstransportslist.h>
#include <iris/jingle-session.h>
#include <iris/xmpp-im/jingle-ibb.h>
#include <iris/xmpp-im/jingle-s5b.h>
#include <iris/xmpp-im/jingle-sxe.h>
#include <iris/xmpp_caps.h>
#include <iris/xmpp_client.h>

using namespace XMPP;
using namespace XMPP::Jingle;

static void check(bool value, const char *message)
{
    if (!value)
        qFatal("%s", message);
}

static void setPeerFeatures(Client &client, const Jid &peer, const QStringList &features)
{
    DiscoItem disco;
    disco.setJid(peer);
    disco.setNode(QStringLiteral("urn:iris:test:jingle-transport-selection"));
    disco.setFeatures(Features(features));

    const CapsSpec caps(disco);
    CapsRegistry::instance()->registerCaps(caps, disco);
    client.capsManager()->updateCaps(peer, caps);
}

static QString selectTransport(Session &session, const QList<TransportProfile> &transports)
{
    // NSTransportsList prefers the last namespace in the list.
    ProfileTransportSelector selector(&session, transports);
    const auto               transport = selector.getNextTransport();
    return transport ? transport->pad()->ns() : QString();
}

static QString selectIceProfile(Session &session)
{
    NSTransportsList selector(&session, { ICE::NS_ICE_UDP, ICE::NS });
    const auto       transport = selector.getNextTransport();
    return transport ? transport->pad()->ns() : QString();
}

static QString chooseFileTransport(Client &client, const Jid &peer, const QStringList &features)
{
    setPeerFeatures(client, peer, features);
    Session session(client.jingleManager(), peer);
    auto   *file = session.newContent(Jingle::FileTransfer::NS, Origin::Initiator);
    check(file, "file application was not created");
    const bool selected = file->selectNextTransport();
    check(selected == bool(file->transport()), "file transport selection left inconsistent state");
    return selected ? file->transport()->pad()->ns() : QString();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;

    TcpPortReserver reserver;
    Client          client;
    client.setTcpPortReserver(&reserver);

    const Jid peer(QStringLiteral("peer@example.org/device"));
    Session   session(client.jingleManager(), peer);

    setPeerFeatures(client, peer, { ICE::NS, ICE::NS_ICE_UDP });
    check(selectIceProfile(session) == ICE::NS, "ice:0 was not preferred when both profiles were available");

    setPeerFeatures(client, peer, { ICE::NS_ICE_UDP });
    check(selectIceProfile(session) == ICE::NS_ICE_UDP, "ice-udp:1-only peer was rejected");

    setPeerFeatures(client, peer, { ICE::NS });
    check(selectIceProfile(session) == ICE::NS, "ice:0-only peer was rejected");

    setPeerFeatures(client, peer, {});
    check(selectIceProfile(session).isEmpty(), "transport selected without a matching peer capability");

    const auto dtls = QStringLiteral("urn:xmpp:jingle:apps:dtls:0");
    const auto sctp = QStringLiteral("urn:xmpp:jingle:transports:dtls-sctp:1");
    const auto data = TransportFeature::Reliable | TransportFeature::Ordered | TransportFeature::DataOriented;
    const auto live = TransportFeature::Unreliable | TransportFeature::MessageOriented | TransportFeature::LiveOriented;

    auto      *manager = client.jingleManager();
    const auto local   = manager->discoFeatures();
    const auto files   = manager->availableTransportProfiles(data);
    const auto media   = manager->availableTransportProfiles(live);
    const auto wires   = manager->availableTransports(data);
    const bool srtp    = local.contains(dtls) && !Dtls::supportedSRTPProfiles().isEmpty();
    check(manager->availableTransportProfiles(data | live).isEmpty(),
          "capabilities from different ICE connections were combined into a single profile");

    check(selectTransport(session, files).isEmpty() && selectTransport(session, media).isEmpty(),
          "automatic selection accepted an unknown peer profile");
    setPeerFeatures(client, peer, { dtls, sctp });
    check(selectTransport(session, files).isEmpty(), "DataChannel selected without an ICE transport");
    for (const auto &ns : { ICE::NS, ICE::NS_ICE_UDP }) {
        const bool dataChannel = local.contains(ns) && local.contains(dtls) && local.contains(sctp);
        check(wires.contains(ns) == dataChannel, "local transport list disagrees with DataChannel support");

        setPeerFeatures(client, peer, { ns, dtls });
        check(selectTransport(session, files).isEmpty(), "ICE for calls was selected for data without SCTP");
        check(selectTransport(session, media) == (srtp ? ns : QString()),
              "DTLS-SRTP selection should depend on local support, independent of SCTP");
        setPeerFeatures(client, peer, { ns, sctp });
        check(selectTransport(session, files).isEmpty(), "DataChannel selected without DTLS");
        check(selectTransport(session, media).isEmpty(), "SRTP selected without DTLS");

        check(chooseFileTransport(client, peer, { ns, dtls }).isEmpty(), "file transfer fell back to raw ICE");
        const auto chosen = chooseFileTransport(client, peer, { ns, dtls, sctp, S5B::NS, IBB::NS });
        check(chosen == (dataChannel ? ns : S5B::NS), "file transfer ignored local DataChannel availability");
    }
    check(chooseFileTransport(client, peer, { ICE::NS, ICE::NS_ICE_UDP, dtls, S5B::NS, IBB::NS }) == S5B::NS,
          "ICE for calls displaced an available SOCKS5 file transport");

    // A remembered transport is only a preference. The peer may have lost SCTP support.
    setPeerFeatures(client, peer, { ICE::NS_ICE_UDP, dtls, IBB::NS });
    Session retry(manager, peer);
    auto   *file = retry.newContent(Jingle::FileTransfer::NS, Origin::Initiator);
    auto    ice  = retry.newOutgoingTransport(ICE::NS_ICE_UDP);
    check(file && ice && !file->setTransport(ice), "explicit ICE preference bypassed DataChannel dependencies");
    ice->releaseIfUnused();
    check(file->selectNextTransport() && file->transport()->pad()->ns() == IBB::NS,
          "rejected ICE preference prevented fallback to in-band file transfer");

    setPeerFeatures(client, peer, { Jingle::NS });
    Session direct(manager, peer);
    auto   *standalone = direct.newContent(Jingle::FileTransfer::NS, Origin::Initiator);
    check(selectTransport(direct, files).isEmpty(), "automatic selection ignored incomplete peer capabilities");
    check(standalone && standalone->setTransport(direct.newOutgoingTransport(IBB::NS)),
          "incomplete disco blocked an explicit in-band transport");

    setPeerFeatures(client, peer, { SXE::NS_TRANSPORT, SXE::NS_CONNECTIONS, ICE::NS, dtls });
    Session whiteboard(manager, peer);
    auto   *board = whiteboard.newContent(SXE::NS_SVG_WHITEBOARD, Origin::Both);
    check(board && board->selectNextTransport() && board->transport()->pad()->ns() == SXE::NS_TRANSPORT,
          "whiteboard failed to fall back to SXE messages without SCTP");

    qInfo("Jingle transport selection regressions passed");
}
