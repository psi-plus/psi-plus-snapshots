/*
 * jignle-ice.cpp - Jingle ICE transport
 * Copyright (C) 2020  Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#ifdef JINGLE_SCTP
#include "jingle-sctp.h" //Do not move to avoid warnings with MinGW
#include "jingle-webrtc-datachannel_p.h"
#endif

#include "jingle-dtls-omemo.h"
#include "jingle-ice-connection_p.h"
#include "jingle-ice-dtls_p.h"
#include "jingle-ice-group_p.h"
#include "jingle-ice-pad_p.h"
#include "jingle-ice-udp.h"
#include "jingle-ice.h"

#include "dtls.h"
#include "ice176.h"
#include "jingle-session.h"
#include "netnames.h"
#include "stundisco.h"
#include "stunserviceaddress_p.h"
#include "udpportreserver.h"
#include "xmpp/jid/jid.h"
#include "xmpp_client.h"
#include "xmpp_encryption.h"
#include "xmpp_externalservicediscovery.h"
#include "xmpp_serverinfomanager.h"
#include "xmpp_task.h"

#include <memory>

#include <QElapsedTimer>
#include <QNetworkInterface>
#include <QTimer>
#include <QUuid>

template <class T> constexpr std::add_const_t<T> &as_const(T &t) noexcept { return t; }

namespace XMPP { namespace Jingle { namespace ICE {
    const QString NS(QStringLiteral("urn:xmpp:jingle:transports:ice:0"));
    const QString NS_DTLS(QStringLiteral("urn:xmpp:jingle:apps:dtls:0"));

    // An IPv6 zone ID names an interface of the sending host; it means nothing to the peer (RFC 6874).
    static QString wireAddress(QHostAddress address)
    {
        address.setScopeId(QString());
        return address.toString();
    }

    static QHostAddress fromWireAddress(const QString &text)
    {
        QHostAddress address(text);
        address.setScopeId(QString());
        return address;
    }

    static XMPP::Ice176::Candidate elementToCandidate(const QDomElement &e)
    {
        if (e.tagName() != "candidate")
            return XMPP::Ice176::Candidate();

        XMPP::Ice176::Candidate c;
        c.component  = e.attribute("component").toInt();
        c.foundation = e.attribute("foundation");
        c.generation = e.attribute("generation").toInt();
        c.id         = e.attribute("id");
        c.ip         = fromWireAddress(e.attribute("ip"));
        c.network    = e.attribute("network").toInt();
        c.port       = e.attribute("port").toInt();
        c.priority   = e.attribute("priority").toInt();
        c.protocol   = e.attribute("protocol");
        c.rel_addr   = fromWireAddress(e.attribute("rel-addr"));
        c.rel_port   = e.attribute("rel-port").toInt();
        // TODO: remove this?
        // c.rem_addr = QHostAddress(e.attribute("rem-addr"));
        // c.rem_port = e.attribute("rem-port").toInt();
        c.type = e.attribute("type");

        if (c.protocol == QLatin1String("tcp"))
            c.tcpType = e.attribute("tcptype");

        return c;
    }

    static QDomElement candidateToElement(QDomDocument *doc, const XMPP::Ice176::Candidate &c)
    {
        QDomElement e = doc->createElement("candidate");
        e.setAttribute("component", QString::number(c.component));
        e.setAttribute("foundation", c.foundation);
        e.setAttribute("generation", QString::number(c.generation));
        if (!c.id.isEmpty())
            e.setAttribute("id", c.id);
        e.setAttribute("ip", wireAddress(c.ip));
        // e.setAttribute("ip", "192.168.0.99");
        if (c.network != -1)
            e.setAttribute("network", QString::number(c.network));
        else // weird?
            e.setAttribute("network", QString::number(0));
        e.setAttribute("port", QString::number(c.port));
        e.setAttribute("priority", QString::number(c.priority));
        e.setAttribute("protocol", c.protocol);
        if (c.protocol == QLatin1String("tcp"))
            e.setAttribute("tcptype", c.tcpType);
        if (!c.rel_addr.isNull())
            e.setAttribute("rel-addr", wireAddress(c.rel_addr));
        if (c.rel_port != -1)
            e.setAttribute("rel-port", QString::number(c.rel_port));
        // TODO: remove this?
        // if(!c.rem_addr.isNull())
        //    e.setAttribute("rem-addr", c.rem_addr.toString());
        // if(c.rem_port != -1)
        //    e.setAttribute("rem-port", QString::number(c.rem_port));
        e.setAttribute("type", c.type);
        return e;
    }

    QDomElement remoteCandidateToElement(QDomDocument *doc, const Ice176::SelectedCandidate &c)
    {
        auto e = doc->createElement("remote-candidate");
        e.setAttribute(QLatin1String("component"), c.componentId);
        e.setAttribute(QLatin1String("ip"), wireAddress(c.ip));
        e.setAttribute(QLatin1String("port"), c.port);
        return e;
    }

    Ice176::SelectedCandidate elementToRemoteCandidate(const QDomElement &el, bool *ok)
    {
        Ice176::SelectedCandidate c;
        quint16                   tmp;
        tmp = el.attribute(QLatin1String("component")).toUInt(ok);
        *ok = *ok && tmp < 256;
        if (!*ok)
            return c;
        c.componentId = tmp;
        c.ip          = fromWireAddress(el.attribute(QLatin1String("ip")));
        c.port        = el.attribute(QLatin1String("port")).toUShort(ok);
        *ok           = *ok && !c.ip.isNull();
        return c;
    }

    struct Element {
        QString             pwd;
        QString             ufrag;
        std::optional<bool> ice2;
        Dtls::FingerPrint   fingerprint;
        QDomElement         protectedFingerprint;
#ifdef JINGLE_SCTP
        SCTP::MapElement            sctpMap;
        QList<SCTP::ChannelElement> sctpChannels;
#endif
        QList<Ice176::Candidate>         candidates;
        QList<Ice176::SelectedCandidate> remoteCandidates;
        bool                             gatheringComplete = false;

        void cleanupICE()
        {
            candidates.clear();
            remoteCandidates.clear();
            gatheringComplete = false;
        }

        QDomElement toXml(QDomDocument *doc) const
        {
            QDomElement tel = doc->createElementNS(NS, "transport");
            if (!pwd.isEmpty())
                tel.setAttribute(QLatin1String("pwd"), pwd);
            if (!ufrag.isEmpty())
                tel.setAttribute(QLatin1String("ufrag"), ufrag);
            tel.setAttribute(QLatin1String("ice2"), QLatin1String("true"));
            if (fingerprint.isValid())
                tel.appendChild(fingerprint.toXml(doc));
#ifdef JINGLE_SCTP
            if (sctpMap.isValid())
                tel.appendChild(sctpMap.toXml(doc));
            for (auto const &c : sctpChannels)
                tel.appendChild(c.toXml(doc));
#endif
            for (auto const &c : candidates)
                tel.appendChild(candidateToElement(doc, c));
            for (auto const &c : remoteCandidates) {
                tel.appendChild(remoteCandidateToElement(doc, c));
            }
            if (gatheringComplete)
                tel.appendChild(doc->createElement(QLatin1String("gathering-complete")));

            return tel;
        }

        void parse(const QDomElement &el)
        {
            ufrag = el.attribute(QLatin1String("ufrag"));
            pwd   = el.attribute(QLatin1String("pwd"));
            if (el.hasAttribute(QLatin1String("ice2"))) {
                const auto value = el.attribute(QLatin1String("ice2"));
                if (value == QLatin1String("true") || value == QLatin1String("1"))
                    ice2 = true;
                else if (value == QLatin1String("false") || value == QLatin1String("0"))
                    ice2 = false;
                else
                    throw std::runtime_error("invalid ice2 value");
            }
            auto e            = el.firstChildElement(QLatin1String("gathering-complete"));
            gatheringComplete = !e.isNull();

            e = el.firstChildElement(QLatin1String("fingerprint"));
            if (!e.isNull()) {
                if (e.namespaceURI() == QLatin1String("http://gultsch.de/xmpp/drafts/omemo/dlts-srtp-verification"))
                    protectedFingerprint = e;
                else if (!fingerprint.parse(e))
                    throw std::runtime_error("invalid fingerprint");
                if (!e.nextSiblingElement(QLatin1String("fingerprint")).isNull())
                    throw std::runtime_error("duplicate DTLS fingerprint");
            }

            if (fingerprint.isValid() && !Dtls::isSupported())
                qWarning("Remote requested DTLS but it's not supported by used crypto libraries.");
#ifdef JINGLE_SCTP
            e = el.firstChildElement(QLatin1String("sctpmap"));
            if (!e.isNull() && !sctpMap.parse(e))
                throw std::runtime_error("invalid sctpmap");

            QString chTag(QStringLiteral("channel"));
            for (e = el.firstChildElement(chTag); !e.isNull(); e = e.nextSiblingElement(chTag)) {
                SCTP::ChannelElement channel;
                if (!channel.parse(e))
                    throw std::runtime_error("invalid sctp channel");
                ;
                sctpChannels.append(channel);
            }
#endif
            QString candTag(QStringLiteral("candidate"));
            for (e = el.firstChildElement(candTag); !e.isNull(); e = e.nextSiblingElement(candTag)) {
                auto c = elementToCandidate(e);
                if (c.protocol == QLatin1String("tcp") && c.tcpType != QLatin1String("active")
                    && c.tcpType != QLatin1String("passive"))
                    continue;
                if (!c.component || c.type.isEmpty())
                    throw std::runtime_error("invalid candidate");
                ;
                candidates.append(c);
            }
            if (!candidates.isEmpty()) {
                if (ufrag.isEmpty() || pwd.isEmpty())
                    throw std::runtime_error("user fragment or password can't be empty");
            }

            QString rcTag(QStringLiteral("remote-candidate"));
            for (e = el.firstChildElement(rcTag); !e.isNull(); e = e.nextSiblingElement(rcTag)) {
                bool                      ok;
                Ice176::SelectedCandidate rc = elementToRemoteCandidate(e, &ok);
                if (!ok)
                    throw std::runtime_error("invalid remote candidate");
                ;
                remoteCandidates.append(rc);
            }
        }
    };

    class IceConnection::Runtime {
    public:
        explicit Runtime(IceConnection &connection) : connection(connection) { }

        IceConnection &connection;
        struct Participant {
            QPointer<Transport>                                   transport;
            std::function<void(const QList<Ice176::Candidate> &)> onLocalCandidates;
            std::function<void()>                                 onGatheringComplete;
            std::function<void(Ice176::Error)>                    onError;
            std::function<void()>                                 onRawReady;
            std::function<void()>                                 onFingerprintNeeded;
#ifdef JINGLE_SCTP
            std::function<bool(Connection::Ptr)> onIncomingChannel;
#endif
        };

        QPointer<Pad> pad;
        Origin        creator = Origin::None;

        bool    initializationStarted     = false;
        bool    remoteFingerprintAccepted = false;
        bool    dtlsAcceptanceStarted     = false;
        bool    remoteFingerprintApplied  = false;
        bool    gatheringComplete         = false;
        bool    checksStarted             = false;
        quint64 peerBindingActivity       = 0;

        QList<Participant> participants;
#ifdef JINGLE_SCTP
        QList<Connection::Ptr> pendingDataChannels;
#endif
        QList<Ice176::Candidate> localCandidateHistory;

        // Association-owned discovery/startup state. No asynchronous callback
        // below is allowed to depend on one Transport::Private surviving.
        int               basePort        = -1;
        bool              allowIpExposure = true;
        bool         tcpPortMapping  = false;
        bool         udpPortMapping  = false;
        QHostAddress      selfAddr;
        TurnClient::Proxy stunProxy;

        QHostAddress extAddr;
        QHostAddress stunBindAddr;
        QHostAddress stunRelayUdpAddr;
        QHostAddress stunRelayTcpAddr;
        int          stunBindPort     = 0;
        int          stunRelayUdpPort = 0;
        int          stunRelayTcpPort = 0;
        QString      stunRelayUdpUser;
        QString      stunRelayUdpPass;
        QString      stunRelayTcpUser;
        QString      stunRelayTcpPass;

        QString                          remoteUfrag;
        QString                          remotePassword;
        std::optional<bool>              remoteIce2;
        std::optional<Dtls::FingerPrint> remoteFingerprint;
        // Proof belongs to this physical association, not to a content or SID.
        std::optional<Hash> authenticatedRemoteHash;
        std::optional<Hash> authenticatedLocalHash;

        bool fingerprintAuthenticated() const
        {
            if (!authenticatedRemoteHash || !authenticatedLocalHash || connection.components.isEmpty())
                return false;
            const auto *dtls = connection.components[0].dtls;
            return dtls && dtls->isConnected() && dtls->remoteFingerprint().hash == *authenticatedRemoteHash
                && dtls->localFingerprint().hash == *authenticatedLocalHash;
        }
        QList<Ice176::Candidate>         remoteCandidates;
        qsizetype                        remoteCandidatesApplied = 0;
        QList<Ice176::SelectedCandidate> remoteSelectedCandidates;
        bool                             remoteGatheringComplete = false;

        void pruneParticipants()
        {
            participants.erase(std::remove_if(participants.begin(), participants.end(),
                                              [](const Participant &p) { return p.transport.isNull(); }),
                               participants.end());
        }

        bool hasParticipant(Transport *transport)
        {
            pruneParticipants();
            return std::any_of(participants.cbegin(), participants.cend(),
                               [transport](const Participant &p) { return p.transport == transport; });
        }

        bool compatibleRemoteIce(const Element &e) const
        {
            if (e.ice2 && remoteIce2 && *e.ice2 != *remoteIce2)
                return false;
            if ((!e.ufrag.isEmpty() || !e.pwd.isEmpty()) && (!remoteUfrag.isEmpty() || !remotePassword.isEmpty())
                && (remoteUfrag != e.ufrag || remotePassword != e.pwd))
                return false;
            if (!e.fingerprint.isValid() || !remoteFingerprint || *remoteFingerprint == e.fingerprint)
                return true;
            // The original offer can contain actpass while a later BUNDLE
            // member carries the role selected by that offer/answer exchange.
            // Consult the existing DTLS object; never infer a new role from the
            // added content or change the established association's fingerprint.
            if (remoteFingerprint->setup != Dtls::ActPass || remoteFingerprint->hash != e.fingerprint.hash
                || connection.components.isEmpty() || !connection.components[0].dtls)
                return false;
            const auto &negotiated = connection.components[0].dtls->remoteFingerprint();
            return (negotiated.setup == Dtls::Active || negotiated.setup == Dtls::Passive)
                && negotiated == e.fingerprint;
        }

        bool mergeRemoteIce(const Element &e)
        {
            // Check every association-level field before changing any of them.
            // A conflicting follower must not partially modify an established
            // BUNDLE's ICE version, credentials or DTLS role/fingerprint.
            if (!compatibleRemoteIce(e))
                return false;
            // Only an explicit ice2 attribute updates the peer-version state.
            // Runtime state is also seeded from an empty per-content Element
            // before the first remote transport arrives, so absence here cannot
            // be interpreted as an explicit RFC 5245 declaration.
            if (e.ice2) {
                if (remoteIce2 && *remoteIce2 != *e.ice2)
                    return false;
                remoteIce2 = *e.ice2;
            }
            if (!e.ufrag.isEmpty() || !e.pwd.isEmpty()) {
                if ((!remoteUfrag.isEmpty() || !remotePassword.isEmpty())
                    && (remoteUfrag != e.ufrag || remotePassword != e.pwd))
                    return false;
                remoteUfrag    = e.ufrag;
                remotePassword = e.pwd;
            }
            if (e.fingerprint.isValid() && !remoteFingerprint) {
                remoteFingerprint = e.fingerprint;
            }
            if (!e.candidates.isEmpty()) {
                for (const auto &candidate : e.candidates) {
                    const auto duplicate = std::find_if(remoteCandidates.cbegin(), remoteCandidates.cend(),
                                                        [&candidate](const Ice176::Candidate &known) {
                                                            return !candidate.id.isEmpty() && candidate.id == known.id;
                                                        });
                    if (duplicate == remoteCandidates.cend())
                        remoteCandidates.append(candidate);
                }
            }
            if (e.gatheringComplete)
                remoteGatheringComplete = true;
            if (!e.remoteCandidates.isEmpty())
                remoteSelectedCandidates = e.remoteCandidates;
            return true;
        }

        void applyRemoteCandidates()
        {
            if (!connection.ice)
                return;

            // Trickle ICE can announce credentials before any candidates. Keep
            // them for authenticated peer-reflexive checks during PAC (RFC 8863),
            // and preserve them when a candidate-only update arrives later.
            if (!remoteUfrag.isEmpty() && !remotePassword.isEmpty())
                connection.ice->setRemoteCredentials(remoteUfrag, remotePassword);
            if (remoteCandidatesApplied == remoteCandidates.size())
                return;

            // BUNDLE members can repeat the association's candidate history.
            // RFC 8838 section 9 requires signaling to deliver each candidate
            // to ICE exactly once, including candidates buffered before start.
            const auto pending      = remoteCandidates.mid(remoteCandidatesApplied);
            remoteCandidatesApplied = remoteCandidates.size();
            connection.ice->addRemoteCandidates(pending);
        }
    };

    class PreparedIceUpdate final : public XMPP::Jingle::Transport::PreparedUpdate {
    public:
        explicit PreparedIceUpdate(Element value) : element(std::move(value)) { }
        Element element;
    };

    class Resolver : public QObject {
        Q_OBJECT
        using QObject::QObject;

        int                   counter;
        std::function<void()> callback;

        void onOneFinished()
        {
            if (!--counter) {
                auto done = std::move(callback);
                deleteLater();
                done();
            }
        }

    public:
        using ResolveList = std::list<std::pair<QString, std::reference_wrapper<QHostAddress>>>;

        static void resolve(QObject *parent, ResolveList list, std::function<void()> &&callback)
        {
            if (list.empty()) {
                callback();
                return;
            }
            auto resolver      = new Resolver(parent); // deleted when all lookups finish
            resolver->counter  = int(list.size());
            resolver->callback = std::move(callback);
            for (auto &item : list) {
                // FIXME hosts may dup in the list. needs optimization
                auto *dns = new NameResolver(resolver);
                connect(dns, &NameResolver::resultsReady, resolver,
                        [host = item.first, result = item.second, resolver](const QList<XMPP::NameRecord> &records) {
                            QHostAddress address;
                            for (const auto &record : records) {
                                if (isUsableStunServiceAddress(record.address())) {
                                    address = record.address();
                                    break;
                                }
                            }
                            if (address.isNull())
                                qWarning("jingle-ice: no usable DNS address for STUN/TURN host %s", qPrintable(host));
                            result.get() = address;
                            resolver->onOneFinished();
                        });
                connect(dns, &NameResolver::error, resolver, [host = item.first, resolver](XMPP::NameResolver::Error) {
                    qWarning("jingle-ice: failed to resolve STUN/TURN host %s", qPrintable(host));
                    resolver->onOneFinished();
                });
                dns->start(item.first.toLatin1());
            }
        }
    };

    class IceStopper : public QObject {
        Q_OBJECT

    public:
        QTimer                 t;
        XMPP::UdpPortReserver *portReserver;
        QList<XMPP::Ice176 *>  left;

        IceStopper(QObject *parent = nullptr) : QObject(parent), t(this), portReserver(nullptr)
        {
            connect(&t, SIGNAL(timeout()), SLOT(t_timeout()));
            t.setSingleShot(true);
        }

        ~IceStopper()
        {
            qDeleteAll(left);
            delete portReserver;
            printf("IceStopper done\n");
        }

        void start(XMPP::UdpPortReserver *_portReserver, const QList<Ice176 *> iceList)
        {
            if (_portReserver) {
                portReserver = _portReserver;
                portReserver->setParent(this);
            }
            left = iceList;

            for (Ice176 *ice : std::as_const(left)) {
                ice->setParent(this);

                // TODO: error() also?
                connect(ice, &Ice176::stopped, this, &IceStopper::ice_stopped);
                connect(ice, &Ice176::error, this, &IceStopper::ice_error);
                ice->stop();
            }

            t.start(3000);
        }

    private slots:
        void ice_stopped()
        {
            XMPP::Ice176 *ice = static_cast<XMPP::Ice176 *>(sender());
            ice->disconnect(this);
            ice->setParent(nullptr);
            ice->deleteLater();
            left.removeAll(ice);
            if (left.isEmpty())
                deleteLater();
        }

        void ice_error(XMPP::Ice176::Error e)
        {
            Q_UNUSED(e)

            ice_stopped();
        }

        void t_timeout() { deleteLater(); }
    };

#ifdef JINGLE_SCTP
    static void startSctpOnConnectedDtls(Component &component)
    {
        if (!component.sctp || !component.dtls || !component.dtls->isConnected())
            return;
        // Stream parity follows the existing DTLS role, including when SCTP
        // joins an association whose RTP contents already completed DTLS.
        component.sctp->setIdSelector(component.dtls->localFingerprint().setup == Dtls::Active ? SCTP::IdSelector::Even
                                                                                               : SCTP::IdSelector::Odd);
        component.sctp->onTransportConnected();
    }

    static void dispatchIncomingDataChannels(IceConnection *network)
    {
        if (!network || !network->runtime)
            return;
        QPointer<IceConnection> guard(network);
        const auto              pending = std::exchange(network->runtime->pendingDataChannels, {});
        for (const auto &channel : pending) {
            if (!guard || !network->runtime)
                return;
            auto                                 dc = qSharedPointerDynamicCast<SCTP::WebRTCDataChannel>(channel);
            QPointer<Transport>                  target;
            std::function<bool(Connection::Ptr)> accept;
            bool                                 ambiguous = false;
            if (dc && network->runtime->pad && network->runtime->pad->session()) {
                const auto contents     = network->runtime->pad->session()->contentList();
                const auto participants = network->runtime->participants;
                for (const auto &participant : participants) {
                    if (!participant.transport || !participant.transport->isRemote())
                        continue;
                    for (auto *app : contents) {
                        if (app->contentName() != dc->label || app->state() >= State::Finishing
                            || app->transport().data() != participant.transport)
                            continue;
                        if (target && target != participant.transport)
                            ambiguous = true;
                        target = participant.transport;
                        accept = participant.onIncomingChannel;
                    }
                }
            }
            if (target && !ambiguous && target->state() < State::Connecting) {
                // DCEP may overtake the content-accept IQ result. Keep the
                // connection association-owned until membership commits and
                // Transport::start authorizes application payload processing.
                network->runtime->pendingDataChannels.append(channel);
                continue;
            }
            if ((!target || ambiguous || target->state() >= State::Finishing || !accept || !accept(channel)) && channel)
                channel->close();
        }
    }
#endif

    class Manager::Private {
    public:
        XMPP::Jingle::Manager *jingleManager = nullptr;

        int          basePort = -1;
        QString      extHost;
        QHostAddress selfAddr;
        bool         allowIpExposure = true;
        bool         tcpPortMapping  = false;
        bool         udpPortMapping  = false;

        QString stunBindHost;
        int     stunBindPort = 0;
        QString stunRelayUdpHost;
        int     stunRelayUdpPort = 0;
        QString stunRelayUdpUser;
        QString stunRelayUdpPass;
        QString stunRelayTcpHost;
        int     stunRelayTcpPort = 0;
        QString stunRelayTcpUser;
        QString stunRelayTcpPass;

        XMPP::TurnClient::Proxy stunProxy;

        // FIMME it's reuiqred to split transports by direction otherwise we gonna hit conflicts.
        // jid,transport-sid -> transport mapping
        //        QSet<QPair<Jid, QString>>   sids;
        //        QHash<QString, Transport *> key2transport;
        //        Jid                         proxy;
    };

    class RawConnection : public XMPP::Jingle::Connection {
        Q_OBJECT
    public:
        using Ptr = QSharedPointer<RawConnection>;

        enum DisconnectReason { None, DtlsClosed };

        QList<QNetworkDatagram> datagrams;
        DisconnectReason        disconnectReason = None;
        quint8                  componentIndex   = 0;

        RawConnection(quint8 componentIndex) : componentIndex(componentIndex) { };

        int component() const override { return componentIndex; }

        TransportFeatures features() const override
        {
            return TransportFeature::Fast | TransportFeature::MessageOriented | TransportFeature::HighProbableConnect
                | TransportFeature::Unreliable;
        }

        bool hasPendingDatagrams() const override { return datagrams.size() > 0; }

        QNetworkDatagram readDatagram(qint64 maxSize = -1) override
        {
            Q_UNUSED(maxSize) // TODO or not?
            return datagrams.size() ? datagrams.takeFirst() : QNetworkDatagram();
        }

        qint64 bytesAvailable() const override { return 0; }

        qint64 bytesToWrite() const override { return 0; /*client->bytesToWrite();*/ }

        void close() override { XMPP::Jingle::Connection::close(); }

        qint64 readDataInternal(char *, qint64) override
        {
            qWarning("jingle-ice: called unsupported RawConnection::readDataInternal");
            return -1;
        }

        // RawConnection is an implementation-local endpoint. Packet ingress is
        // association-owned, so the shared ICE runtime must be able to deliver
        // datagrams without routing them through one logical Transport owner.
        void enqueueIncomingUDP(const QByteArray &data)
        {
            datagrams.append(QNetworkDatagram { data });
            emit readyRead();
        }

    private:
        friend class Transport;

        void onConnected()
        {
            qDebug("jingle-ice: channel connected!");
            emit connected();
        }

        void onError(QAbstractSocket::SocketError error) { qDebug("jingle-ice: channel failed: %d", error); }

        void onDisconnected(DisconnectReason reason)
        {
            if (!isOpen())
                return;
            disconnectReason = reason;
            setOpenMode(QIODevice::ReadOnly);
            emit disconnected();
        }
    };

    IceConnection::IceConnection() : secureRtpAssociationId(QUuid::createUuid().toRfc4122()) { }

    static QByteArray associationDebugId(const IceConnection *network)
    {
        return network ? network->secureRtpAssociationId.toHex().left(12) : QByteArrayLiteral("none");
    }

    static void startAssociationDtlsIfReady(IceConnection *network)
    {
        const auto id = associationDebugId(network);
        qInfo("jingle-ice[%s] DTLS gate runtime=%d started=%d fingerprint-acked=%d ice=%d can-send=%d components=%d",
              id.constData(), int(network && network->runtime),
              int(network && network->runtime && network->runtime->dtlsAcceptanceStarted),
              int(network && network->runtime && network->runtime->remoteFingerprintAccepted),
              int(network && network->ice), int(network && network->ice && network->ice->canSendMedia()),
              network ? int(network->components.size()) : 0);
        if (!network || !network->runtime || network->runtime->dtlsAcceptanceStarted
            || !network->runtime->remoteFingerprintAccepted || !network->ice || !network->ice->canSendMedia())
            return;
        network->runtime->dtlsAcceptanceStarted = true;
        for (const auto &component : std::as_const(network->components)) {
            if (component.dtls) {
                qInfo("jingle-ice[%s] start DTLS component=%d dtls=%p", id.constData(), component.componentIndex,
                      component.dtls);
                component.dtls->onRemoteAcceptedFingerprint();
            } else {
                qInfo("jingle-ice[%s] no DTLS object for component=%d", id.constData(), component.componentIndex);
            }
        }
    }

    static void startAssociationIce(IceConnection *network)
    {
        if (!network || !network->runtime || network->ice)
            return;
        auto runtime = network->runtime.get();
        auto pad     = runtime->pad.data();
        if (!pad || !pad->session() || !pad->session()->manager() || !pad->session()->manager()->client())
            return;

        if (!runtime->stunBindAddr.isNull() && runtime->stunBindPort > 0)
            qDebug("STUN service: %s;%d", qPrintable(runtime->stunBindAddr.toString()), runtime->stunBindPort);
        if (!runtime->stunRelayUdpAddr.isNull() && runtime->stunRelayUdpPort > 0
            && !runtime->stunRelayUdpUser.isEmpty())
            qDebug("TURN w/ UDP service: %s;%d", qPrintable(runtime->stunRelayUdpAddr.toString()),
                   runtime->stunRelayUdpPort);
        if (!runtime->stunRelayTcpAddr.isNull() && runtime->stunRelayTcpPort > 0
            && !runtime->stunRelayTcpUser.isEmpty())
            qDebug("TURN w/ TCP service: %s;%d", qPrintable(runtime->stunRelayTcpAddr.toString()),
                   runtime->stunRelayTcpPort);

        auto                        listenAddrs = runtime->selfAddr.isNull() ? Ice176::availableNetworkAddresses()
                                                                             : QList<QHostAddress> { runtime->selfAddr };
        QList<Ice176::LocalAddress> localAddrs;
        QStringList                 strList;
        for (const QHostAddress &host : std::as_const(listenAddrs)) {
            Ice176::LocalAddress address;
            address.addr = host;
            localAddrs.append(address);
            strList.append(host.toString());
        }

        if (runtime->allowIpExposure && runtime->basePort != -1) {
            network->portReserver = new UdpPortReserver(network);
            network->portReserver->setAddresses(listenAddrs);
            network->portReserver->setPorts(runtime->basePort, 4);
        }

        if (!strList.isEmpty()) {
            printf("Host addresses:\n");
            for (const QString &host : std::as_const(strList))
                printf("  %s\n", qPrintable(host));
        }

        auto *ice                = new Ice176(network);
        network->ice             = ice;
        const auto iceGeneration = ++network->generation.iceGeneration;
        ice->setAllowIpExposure(runtime->allowIpExposure);

        auto currentIce = [network, ice, iceGeneration]() {
            return network->ice == ice && network->generation.iceGeneration == iceGeneration;
        };

        QObject::connect(ice, &Ice176::started, network, [network, ice, currentIce]() {
            if (!currentIce())
                return;
            for (const auto &component : std::as_const(network->components)) {
                if (component.lowOverhead)
                    ice->flagComponentAsLowOverhead(component.componentIndex);
            }
        });
        QObject::connect(ice, &Ice176::error, network, [network, ice, currentIce](Ice176::Error error) {
            if (!currentIce() || !network->runtime)
                return;
            const auto id      = associationDebugId(network);
            const auto runtime = network->runtime.get();
            qWarning("jingle-ice[%s] ICE failed error=%d checks-started=%d local-candidates=%d remote-candidates=%d "
                     "local-gathering-complete=%d remote-gathering-complete=%d selected-local-components=%d "
                     "authenticated-peer-bindings=%llu",
                     id.constData(), int(error), int(runtime->checksStarted),
                     int(runtime->localCandidateHistory.size()), int(runtime->remoteCandidates.size()),
                     int(ice->isLocalGatheringComplete()), int(runtime->remoteGatheringComplete),
                     int(ice->selectedCandidates().size()),
                     static_cast<unsigned long long>(runtime->peerBindingActivity));
            network->runtime->pruneParticipants();
            const auto participants = network->runtime->participants;
            for (const auto &participant : participants)
                if (participant.onError)
                    participant.onError(error);
        });
        QObject::connect(ice, &Ice176::iceFinished, network, [network, ice, currentIce]() {
            if (!currentIce())
                return;
            const auto id       = associationDebugId(network);
            const auto selected = ice->selectedCandidates();
            qInfo("jingle-ice[%s] ICE nomination finished selected-local-components=%d", id.constData(),
                  int(selected.size()));
            // Ice176::selectedCandidates() currently reports the LOCAL half of
            // each selected pair. Label it explicitly rather than implying
            // that these are the remote endpoints.
            for (const auto &candidate : selected)
                qInfo("jingle-ice[%s] selected LOCAL component=%d address=%s port=%d", id.constData(),
                      candidate.componentId, qPrintable(candidate.ip.toString()), candidate.port);
        });
        QObject::connect(ice, &Ice176::localCandidatesReady, network,
                         [network, currentIce](const QList<Ice176::Candidate> &candidates) {
                             if (!currentIce() || !network->runtime)
                                 return;
                             network->runtime->localCandidateHistory += candidates;
                             network->runtime->pruneParticipants();
                             const auto participants = network->runtime->participants;
                             for (const auto &participant : participants)
                                 if (participant.onLocalCandidates)
                                     participant.onLocalCandidates(candidates);
                         });
        QObject::connect(ice, &Ice176::localGatheringComplete, network, [network, currentIce]() {
            if (!currentIce() || !network->runtime)
                return;
            network->runtime->gatheringComplete = true;
            network->runtime->pruneParticipants();
            const auto participants = network->runtime->participants;
            for (const auto &participant : participants)
                if (participant.onGatheringComplete)
                    participant.onGatheringComplete();
        });
        QObject::connect(
            ice, &Ice176::readyToSendMedia, network,
            [network, currentIce]() {
                if (!currentIce() || !network->runtime)
                    return;
                const auto id = associationDebugId(network);
                qInfo("jingle-ice[%s] ICE ready-to-send fingerprint-acked=%d dtls-started=%d", id.constData(),
                      int(network->runtime->remoteFingerprintAccepted), int(network->runtime->dtlsAcceptanceStarted));
                if (!network->components.isEmpty() && network->components[0].dtls) {
                    startAssociationDtlsIfReady(network);
                    return;
                }
                network->runtime->pruneParticipants();
                const auto participants = network->runtime->participants;
                for (const auto &participant : participants)
                    if (participant.onRawReady)
                        participant.onRawReady();
            },
            Qt::QueuedConnection);
        QObject::connect(ice, &Ice176::peerActivity, network, [network, currentIce]() {
            if (!currentIce() || !network->runtime)
                return;
            // Authenticated peer STUN Binding request/response, not TURN server
            // allocation or STUN discovery. Count it to distinguish unreachable
            // peers from post-connect ICE/DTLS failures.
            ++network->runtime->peerBindingActivity;
            if (network->runtime->pad)
                network->runtime->pad->noteIncomingActivity();
        });
        QObject::connect(ice, &Ice176::readyRead, network, [network, ice, currentIce](int componentIndex) {
            if (!currentIce() || componentIndex < 0 || componentIndex >= network->components.size())
                return;
            auto  buffer    = ice->readDatagram(componentIndex);
            auto &component = network->components[componentIndex];
            if (component.secureRtp) {
                component.secureRtp->receiveMuxed(std::move(buffer));
            } else if (component.dtls) {
                component.dtls->writeIncomingDatagram(buffer);
            } else if (component.rawConnection) {
                if (network->runtime->pad)
                    network->runtime->pad->noteIncomingActivity();
                component.rawConnection->enqueueIncomingUDP(buffer);
            }
        });

        ice->setProxy(runtime->stunProxy);
        if (network->portReserver)
            ice->setPortReserver(network->portReserver);
        ice->setLocalAddresses(localAddrs);

        if (!runtime->extAddr.isNull()) {
            QList<Ice176::ExternalAddress> external;
            for (const Ice176::LocalAddress &local : std::as_const(localAddrs)) {
                Ice176::ExternalAddress address;
                address.base = local;
                address.addr = runtime->extAddr;
                external.append(address);
            }
            ice->setExternalAddresses(external);
        }

        if (!runtime->stunBindAddr.isNull() && runtime->stunBindPort > 0)
            ice->setStunBindService(runtime->stunBindAddr, runtime->stunBindPort);
        if (!runtime->stunRelayUdpAddr.isNull() && !runtime->stunRelayUdpUser.isEmpty())
            ice->setStunRelayUdpService(runtime->stunRelayUdpAddr, runtime->stunRelayUdpPort, runtime->stunRelayUdpUser,
                                        runtime->stunRelayUdpPass.toUtf8());
        if (!runtime->stunRelayTcpAddr.isNull() && !runtime->stunRelayTcpUser.isEmpty())
            ice->setStunRelayTcpService(runtime->stunRelayTcpAddr, runtime->stunRelayTcpPort, runtime->stunRelayTcpUser,
                                        runtime->stunRelayTcpPass.toUtf8());
        ice->setStunDiscoverer(pad->session()->manager()->client()->stunDiscoManager()->createMonitor());

        ice->setComponentCount(network->components.count());
        // XEP-0371 carries the RFC 8445 ice2 option, so it can enable
        // pre-selection data on valid pairs. XEP-0176 is RFC 5245 based and
        // has no ice2 signaling; keep it nomination-first.
        Ice176::Features localFeatures = Ice176::Trickle;
        if (pad->ns() == NS)
            localFeatures |= Ice176::NotNominatedData;
        if (pad->ns() == NS && runtime->allowIpExposure) {
            localFeatures |= Ice176::Tcp;
            if (runtime->tcpPortMapping)
                localFeatures |= Ice176::TcpPortMapping;
        }
        if (runtime->allowIpExposure && runtime->udpPortMapping)
            localFeatures |= Ice176::UdpPortMapping;
        ice->setLocalFeatures(localFeatures);
        runtime->applyRemoteCandidates();
        if (runtime->remoteGatheringComplete)
            ice->setRemoteGatheringComplete();
        if (!runtime->remoteSelectedCandidates.isEmpty())
            ice->setRemoteSelectedCandidadates(runtime->remoteSelectedCandidates);

        const auto mode = runtime->creator == pad->session()->role() ? Ice176::Initiator : Ice176::Responder;
        ice->start(mode);
    }

    IceConnection::~IceConnection()
    {
        runtime.reset();
        // Resource destruction must not re-enter packet routing while another
        // component is already being torn down.
        if (ice)
            ice->disconnect(this);
        for (const auto &c : components) {
            if (c.secureRtp) {
                // Backend SRTP state belongs to the Jingle media session, not
                // to this ICE QObject. Retire the security association while its
                // Pad listeners are still connected so exported key material is
                // invalidated before we suppress callbacks during destruction.
                c.secureRtp->close();
                c.secureRtp->disconnect();
            }
            if (c.dtls)
                c.dtls->disconnect(this);
#ifdef JINGLE_SCTP
            if (c.sctp)
                c.sctp->disconnect(this);
#endif
        }
        // Tear down packet consumers before handing ICE to asynchronous shutdown.
        for (auto &c : components) {
            delete c.secureRtp;
#ifdef JINGLE_SCTP
            delete c.sctp;
#endif
            delete c.dtls;
        }
        if (ice) {
            auto stopper = new IceStopper;
            stopper->start(portReserver, QList<Ice176 *>() << ice);
        }
    }

    class Transport::Private {
    public:
        enum PendingActions {
            NewCandidate       = 1,
            RemoteCandidate    = 2,
            GatheringComplete  = 4,
            NewFingerprint     = 8,
            NewSctpAssociation = 16
        };

        Transport                     *q                         = nullptr;
        bool                           offerSent                 = false;
        bool                           aborted                   = false;
        bool                           initialOfferReady         = false;
        bool                           remoteAcceptedFingerprint = false;
        quint16                        pendingActions            = 0;
        int                            proxiesInDiscoCount       = 0;
        QList<XMPP::Ice176::Candidate> pendingLocalCandidates; // cid to candidate mapping
        std::unique_ptr<Element>       remoteState;
        struct QueuedRemoteUpdate {
            Element                 element;
            QPointer<IceConnection> network;
            quint64                 iceGeneration = 0;
            bool                    hadNetwork    = false;
        };
        QList<QueuedRemoteUpdate> remoteUpdates;
        bool                      remoteUpdateBusy = false;
        bool                      deferredPrepare  = false;
        bool                      deferredStart    = false;
        std::optional<Hash>       verifiedRemoteHash;
        bool                      inheritedFingerprint         = false;
        bool                      receivedProtectedFingerprint = false;
        bool                      sentProtectedFingerprint     = false;
        bool                      directVerificationRequested  = false;
        bool                      outgoingFingerprintBusy      = false;
        quint64                   outgoingFingerprintRevision  = 0;
        QDomDocument              fingerprintDocument;
        QDomElement               protectedOutgoingFingerprint;

        // QString            sid;
        // Transport::Mode    mode = Transport::Tcp;
        // QTimer             probingTimer;
        // QTimer             negotiationFinishTimer;
        // QElapsedTimer      lastConnectionStart;
        // size_t             blockSize    = 8192;
        TcpPortDiscoverer *disco = nullptr;
        Resolver           resolver;

        Dtls::Setup localDtlsRole  = Dtls::ActPass;
        Dtls::Setup remoteDtlsRole = Dtls::ActPass;
#ifdef JINGLE_SCTP
        QList<QPair<int, Connection::Ptr>> deferredDataChannels;
#endif

        QHostAddress extAddr;
        QHostAddress stunBindAddr, stunRelayUdpAddr, stunRelayTcpAddr;
        int          stunBindPort;
        int          stunRelayUdpPort;
        int          stunRelayTcpPort;
        QString      stunRelayUdpUser;
        QString      stunRelayUdpPass;
        QString      stunRelayTcpUser;
        QString      stunRelayTcpPass;
        // QString

        // udp stuff
        bool         udpInitialized;
        quint16      udpPort;
        QHostAddress udpAddress;

        ConnectionMembership          membership;
        QSharedPointer<IceConnection> standaloneNetwork;
        QPointer<IceConnection>       network;
        bool                          groupManagedNetwork     = false;
        bool                          networkOwnershipRetired = false;
        QStringList                   rtpProfiles;

        ~Private() { releaseNetwork(); }

        void releaseNetwork()
        {
            if (network) {
                if (network->runtime) {
                    auto &participants = network->runtime->participants;
                    participants.erase(std::remove_if(participants.begin(), participants.end(),
                                                      [this](const IceConnection::Runtime::Participant &participant) {
                                                          return participant.transport.isNull()
                                                              || participant.transport == q;
                                                      }),
                                       participants.end());
#ifdef JINGLE_SCTP
                    dispatchIncomingDataChannels(network);
#endif
                }
                // No callback capturing this Transport::Private may survive the
                // logical content releasing its association membership.
                if (network->ice)
                    network->ice->disconnect(q);
                for (const auto &component : network->components) {
                    if (component.dtls)
                        component.dtls->disconnect(q);
#ifdef JINGLE_SCTP
                    if (component.sctp)
                        component.sctp->disconnect(q);
#endif
                }
            }
            network.clear();
            groupManagedNetwork = false;
            membership.reset();
            standaloneNetwork.reset();
        }

        inline Jid remoteJid() const { return q->_pad->session()->peer(); }

        bool ensureNetwork()
        {
            if (networkOwnershipRetired)
                return false;
            if (network)
                return true;
            auto pad = static_cast<Pad *>(q->pad());
            if (!pad)
                return false;

            bool contentBound  = false;
            bool groupRequired = false;
            network            = pad->d->groupedConnectionFor(q, &contentBound, &groupRequired);
            if (groupRequired) {
                if (!network)
                    return false;
                groupManagedNetwork = true;
            } else {
                membership = pad->d->membershipFor(q, &contentBound);
                if (contentBound) {
                    if (!membership)
                        return false;
                    network = membership.connection();
                } else {
                    standaloneNetwork = QSharedPointer<IceConnection>::create();
                    network           = standaloneNetwork.data();
                }
            }
            if (!network)
                return false;
            if (!network->runtime)
                network->runtime = std::make_unique<IceConnection::Runtime>(*network);
            if (!network->runtime->pad)
                network->runtime->pad = pad;
            if (network->runtime->creator == Origin::None)
                network->runtime->creator = q->creator();

            // A responder may receive and validate all per-content ICE/DTLS
            // signaling before it decides whether to accept an offered BUNDLE.
            // In that case handleRemoteUpdate() intentionally keeps the parsed
            // state on the logical Transport and allocates no physical network.
            // Once the local grouping decision creates the shared association,
            // seed its association-owned runtime immediately so prepare() can
            // configure DTLS from the already received fingerprint.
            if (remoteState && !network->runtime->mergeRemoteIce(*remoteState)) {
                qWarning("jingle-ice[%s] transport=%p association attach rejected: conflicting ICE/DTLS parameters "
                         "remote-setup=%d original-setup=%d negotiated-setup=%d",
                         associationDebugId(network).constData(), q, int(remoteState->fingerprint.setup),
                         network->runtime->remoteFingerprint ? int(network->runtime->remoteFingerprint->setup) : -1,
                         !network->components.isEmpty() && network->components[0].dtls
                             ? int(network->components[0].dtls->remoteFingerprint().setup)
                             : -1);
                return false;
            }

            if (verifiedRemoteHash && network->runtime->remoteFingerprint
                && network->runtime->remoteFingerprint->hash == *verifiedRemoteHash)
                network->runtime->authenticatedRemoteHash = verifiedRemoteHash;

            if (!network->runtime->hasParticipant(q)) {
                QPointer<Transport>                 guard(q);
                IceConnection::Runtime::Participant participant;
                participant.transport         = guard;
                participant.onLocalCandidates = [guard](const QList<Ice176::Candidate> &candidates) {
                    if (!guard)
                        return;
                    auto d = guard->d.get();
                    d->pendingActions |= NewCandidate;
                    d->pendingLocalCandidates += candidates;
                    emit guard->updated();
                };
                participant.onGatheringComplete = [guard]() {
                    if (!guard)
                        return;
                    auto d = guard->d.get();
                    if (guard->pad()->ns() == NS)
                        d->pendingActions |= GatheringComplete;
                    if (d->pendingActions)
                        emit guard->updated();
                };
                participant.onError = [guard](Ice176::Error error) {
                    if (guard)
                        guard->onFinish(Reason::Condition::ConnectivityError,
                                        QStringLiteral("ICE failed: %1").arg(error));
                };
                participant.onRawReady = [guard]() {
                    if (guard)
                        guard->d->notifyRawConnected();
                };
                participant.onFingerprintNeeded = [guard]() {
                    if (!guard)
                        return;
                    auto d = guard->d.get();
                    d->pendingActions |= NewFingerprint;
                    ++d->outgoingFingerprintRevision;
                    d->protectedOutgoingFingerprint.clear();
                    guard->prepareOutgoingFingerprint();
                };
#ifdef JINGLE_SCTP
                participant.onIncomingChannel = [guard](Connection::Ptr channel) {
                    return guard && guard->notifyIncomingConnection(std::move(channel));
                };
#endif
                network->runtime->participants.append(std::move(participant));
                // The active BUNDLE already advertised this ICE generation through
                // its existing member(s). A late content-accept only needs the
                // current ICE/DTLS parameters and end-of-candidates, not a replay
                // of all host, srflx and relay candidates after gathering closed.
                // Standalone and initial/unnegotiated transports still receive
                // the snapshot so their first offer remains self-contained.
                const bool establishedBundleFollower = groupManagedNetwork && pad->ns() == NS
                    && pad->session()->state() == State::Active && network->runtime->gatheringComplete
                    && network->runtime->participants.size() > 1;
                if (!establishedBundleFollower && !network->runtime->localCandidateHistory.isEmpty())
                    network->runtime->participants.last().onLocalCandidates(network->runtime->localCandidateHistory);
                if (network->runtime->gatheringComplete)
                    network->runtime->participants.last().onGatheringComplete();
            }
            if (network->components.isEmpty()) {
                network->components.append(Component {});
                network->components.last().componentIndex = 0;
            }
            // Attaching a deferred content can merge candidates into an
            // association whose ICE engine is already running.
            network->runtime->applyRemoteCandidates();
            return true;
        }

        Component &addComponent()
        {
            network->components.append(Component {});
            auto &c          = network->components.last();
            c.componentIndex = network->components.size() - 1;
            return c;
        }

        bool ensureSecureRtp(int componentIndex, Dtls *dtls)
        {
            auto &component = network->components[componentIndex];
            if (rtpProfiles.isEmpty() || component.secureRtp)
                return true;
            if (!dtls || dtls->isStarted() || !dtls->setSRTPProfiles(rtpProfiles))
                return false;

            auto association    = new RTP::SecureRtpAssociation(dtls, network->secureRtpAssociationId, network);
            component.secureRtp = association;
            QObject::connect(association, &RTP::SecureRtpAssociation::ready, network,
                             [net = network](quint64 epoch) { net->generation.dtlsEpoch = epoch; });
            QObject::connect(association, &RTP::SecureRtpAssociation::invalidated, network,
                             [net = network, association](quint64) {
                                 if (association)
                                     net->generation.dtlsEpoch = association->epoch();
                             });
            return true;
        }

        bool setupDtls(int componentIndex)
        {
            Q_ASSERT(componentIndex < network->components.length());
            const auto id = associationDebugId(network);
            qInfo("jingle-ice[%s] setup DTLS component=%d transport=%p grouped=%d local=%d remote=%d", id.constData(),
                  componentIndex, q, int(groupManagedNetwork), int(q->isLocal()), int(q->isRemote()));
            auto &component = network->components[componentIndex];
            if (component.dtls) {
                if (!ensureSecureRtp(componentIndex, component.dtls))
                    return false;
                if (componentIndex == 0) {
                    pendingActions |= NewFingerprint;
                    ++outgoingFingerprintRevision;
                }
                return true;
            }
            component.dtls = new Dtls(network, q->pad()->session()->me().full(), q->pad()->session()->peer().full());

            auto dtls = component.dtls;
            // Fingerprint/role negotiation can complete as soon as signaling
            // arrives, but the DTLS engine must not emit handshake records until
            // ICE has a nominated pair. In particular a remote setup=active
            // answer makes us passive/server and setRemoteFingerprint() would
            // otherwise start the server while ICE writes still have no route.
            dtls->setNegotiationDeferred(true);
            if (!ensureSecureRtp(componentIndex, dtls))
                return false;
            if (q->isLocal()) {
                dtls->initOutgoing();
            } else {
                const auto fingerprint
                    = network->runtime ? network->runtime->remoteFingerprint : std::optional<Dtls::FingerPrint> {};
                if (!fingerprint)
                    return false;
                dtls->setRemoteFingerprint(*fingerprint);
                if (network->runtime)
                    network->runtime->remoteFingerprintApplied = true;
                dtls->acceptIncoming();
            }

            if (componentIndex == 0) { // for other components it's the same but we don't need multiple fingerprints
                QObject::connect(
                    dtls, &Dtls::needRestart, network,
                    [net = network]() {
                        if (!net->runtime)
                            return;
                        net->runtime->authenticatedLocalHash.reset();
                        net->runtime->authenticatedRemoteHash.reset();
                        net->runtime->remoteFingerprintAccepted = false;
                        net->runtime->dtlsAcceptanceStarted     = false;
                        net->runtime->pruneParticipants();
                        const auto participants = net->runtime->participants;
                        for (const auto &participant : participants)
                            if (participant.onFingerprintNeeded)
                                participant.onFingerprintNeeded();
                    },
                    Qt::QueuedConnection);
                pendingActions |= NewFingerprint;
                ++outgoingFingerprintRevision;
            }
            dtls->connect(dtls, &Dtls::readyRead, network, [net = network, componentIndex]() {
                if (net->runtime->pad)
                    net->runtime->pad->noteIncomingActivity(); // Authenticated DTLS, including SCTP acknowledgements.
                auto &component = net->components[componentIndex];
#ifdef JINGLE_SCTP
                if (component.sctp) {
                    forwardPendingDtlsDatagrams(component.dtls, component.sctp);
                    return;
                }
#endif
                component.dtls->readDatagram();
            });
            dtls->connect(dtls, &Dtls::readyReadOutgoing, network, [net = network, componentIndex]() {
                if (!net->ice || componentIndex < 0 || componentIndex >= net->components.size())
                    return;
                auto *componentDtls = net->components[componentIndex].dtls;
                if (!componentDtls)
                    return;
#ifdef DTLS_PACKET_DEBUG
                const auto id = associationDebugId(net);
#endif
                for (auto packet = componentDtls->readOutgoingDatagram(); !packet.isEmpty();
                     packet      = componentDtls->readOutgoingDatagram()) {
#ifdef DTLS_PACKET_DEBUG
                    qInfo("jingle-ice[%s] DTLS outgoing component=%d dtls=%p bytes=%d ice-can-send=%d", id.constData(),
                          componentIndex, componentDtls, int(packet.size()), int(net->ice->canSendMedia()));
#endif
                    net->ice->writeDatagram(componentIndex, packet);
                }
            });
            dtls->connect(dtls, &Dtls::connected, network, [net = network, componentIndex, dtls]() {
                const auto id = associationDebugId(net);
                qInfo("jingle-ice[%s] DTLS connected component=%d dtls=%p", id.constData(), componentIndex, dtls);
                auto &c = net->components[componentIndex];
#ifdef JINGLE_SCTP
                startSctpOnConnectedDtls(c);
#endif
                if (c.rawConnection)
                    c.rawConnection->onConnected();
            });
            dtls->connect(dtls, &Dtls::errorOccurred, network,
                          [net = network, componentIndex](QAbstractSocket::SocketError error) {
                              const auto id = associationDebugId(net);
                              qWarning("jingle-ice[%s] DTLS failed component=%d error=%d", id.constData(),
                                       componentIndex, int(error));
                              auto &c = net->components[componentIndex];
#ifdef JINGLE_SCTP
                              if (c.sctp)
                                  c.sctp->onTransportError(error);
#endif
                              if (c.rawConnection)
                                  c.rawConnection->onError(error);
                          });
            dtls->connect(dtls, &Dtls::closed, network, [net = network, componentIndex]() {
                const auto id = associationDebugId(net);
                qInfo("jingle-ice[%s] DTLS closed component=%d", id.constData(), componentIndex);
                auto &c = net->components[componentIndex];
                if (c.rawConnection)
                    c.rawConnection->onDisconnected(RawConnection::DtlsClosed);
#ifdef JINGLE_SCTP
                if (c.sctp)
                    c.sctp->onTransportClosed();
#endif
            });
            return true;
        }

        void findStunAndTurn()
        {
            if (!network || !network->runtime || network->runtime->initializationStarted)
                return;
            auto runtime                   = network->runtime.get();
            runtime->initializationStarted = true;

            auto manager              = dynamic_cast<Manager *>(q->pad()->manager())->d.get();
            runtime->basePort         = manager->basePort;
            runtime->allowIpExposure  = manager->allowIpExposure;
            runtime->tcpPortMapping   = manager->tcpPortMapping;
            runtime->udpPortMapping   = manager->udpPortMapping;
            runtime->selfAddr         = manager->selfAddr;
            runtime->stunProxy        = manager->stunProxy;
            runtime->stunBindPort     = manager->stunBindPort;
            runtime->stunRelayUdpPort = manager->stunRelayUdpPort;
            runtime->stunRelayTcpPort = manager->stunRelayTcpPort;
            runtime->stunRelayUdpUser = manager->stunRelayUdpUser;
            runtime->stunRelayUdpPass = manager->stunRelayUdpPass;
            runtime->stunRelayTcpUser = manager->stunRelayTcpUser;
            runtime->stunRelayTcpPass = manager->stunRelayTcpPass;
            if (!runtime->mergeRemoteIce(*remoteState)) {
                q->onFinish(Reason::FailedTransport, QStringLiteral("Conflicting BUNDLE transport parameters"));
                return;
            }

            auto start = [guard = QPointer<IceConnection>(network)]() {
                if (guard)
                    startAssociationIce(guard.data());
            };

            // Prefer usable XEP-0215 services; use the configured endpoint for each missing or broken service.
            // Copy configured values before asynchronous discovery: the transport can outlive its manager settings.
            auto finishWithManualFallback
                = [guard = QPointer<IceConnection>(network), start, externalHost = manager->extHost,
                   manualStunHost = manager->stunBindHost, manualStunPort = manager->stunBindPort,
                   manualTurnUdpHost = manager->stunRelayUdpHost, manualTurnUdpPort = manager->stunRelayUdpPort,
                   manualTurnUdpUser = manager->stunRelayUdpUser, manualTurnUdpPass = manager->stunRelayUdpPass,
                   manualTurnTcpHost = manager->stunRelayTcpHost, manualTurnTcpPort = manager->stunRelayTcpPort,
                   manualTurnTcpUser = manager->stunRelayTcpUser, manualTurnTcpPass = manager->stunRelayTcpPass]() {
                      if (!guard || !guard->runtime)
                          return;
                      auto runtime = guard->runtime.get();
                      auto usable  = [](const QHostAddress &address, int port) {
                          return port > 0 && isUsableStunServiceAddress(address);
                      };
                      auto dropInvalid = [](QHostAddress &address) {
                          if (!address.isNull() && !isUsableStunServiceAddress(address)) {
                              qWarning("jingle-ice: ignoring unusable STUN/TURN address %s",
                                       qPrintable(address.toString()));
                              address = QHostAddress();
                          }
                      };
                      dropInvalid(runtime->stunBindAddr);
                      dropInvalid(runtime->stunRelayUdpAddr);
                      dropInvalid(runtime->stunRelayTcpAddr);
                      const bool discoveredUsable = usable(runtime->stunBindAddr, runtime->stunBindPort)
                          || (usable(runtime->stunRelayUdpAddr, runtime->stunRelayUdpPort)
                              && !runtime->stunRelayUdpUser.isEmpty())
                          || (usable(runtime->stunRelayTcpAddr, runtime->stunRelayTcpPort)
                              && !runtime->stunRelayTcpUser.isEmpty());

                      Resolver::ResolveList resolve;
                      auto                  setManualHost = [&resolve](const QString &host, QHostAddress &address) {
                          if (address.setAddress(host)) {
                              if (!isUsableStunServiceAddress(address)) {
                                  qWarning("jingle-ice: ignoring configured unusable STUN/TURN address %s",
                                                            qPrintable(host));
                                  address = QHostAddress();
                              }
                          } else if (!host.isEmpty()) {
                              resolve.emplace_back(host, std::ref(address));
                          }
                      };
                      if (!usable(runtime->stunBindAddr, runtime->stunBindPort) && !manualStunHost.isEmpty()
                          && manualStunPort > 0) {
                          runtime->stunBindAddr = QHostAddress();
                          runtime->stunBindPort = manualStunPort;
                          setManualHost(manualStunHost, runtime->stunBindAddr);
                      }
                      if ((!usable(runtime->stunRelayUdpAddr, runtime->stunRelayUdpPort)
                           || runtime->stunRelayUdpUser.isEmpty())
                          && !manualTurnUdpHost.isEmpty() && manualTurnUdpPort > 0 && !manualTurnUdpUser.isEmpty()) {
                          runtime->stunRelayUdpAddr = QHostAddress();
                          runtime->stunRelayUdpPort = manualTurnUdpPort;
                          runtime->stunRelayUdpUser = manualTurnUdpUser;
                          runtime->stunRelayUdpPass = manualTurnUdpPass;
                          setManualHost(manualTurnUdpHost, runtime->stunRelayUdpAddr);
                      }
                      if ((!usable(runtime->stunRelayTcpAddr, runtime->stunRelayTcpPort)
                           || runtime->stunRelayTcpUser.isEmpty())
                          && !manualTurnTcpHost.isEmpty() && manualTurnTcpPort > 0 && !manualTurnTcpUser.isEmpty()) {
                          runtime->stunRelayTcpAddr = QHostAddress();
                          runtime->stunRelayTcpPort = manualTurnTcpPort;
                          runtime->stunRelayTcpUser = manualTurnTcpUser;
                          runtime->stunRelayTcpPass = manualTurnTcpPass;
                          setManualHost(manualTurnTcpHost, runtime->stunRelayTcpAddr);
                      }
                      // Preserve the legacy external-address override when discovery provides no usable service.
                      if (!discoveredUsable && !externalHost.isEmpty())
                          setManualHost(externalHost, runtime->extAddr);

                      if (resolve.empty())
                          start();
                      else
                          Resolver::resolve(guard.data(), std::move(resolve), std::move(start));
                  };

            auto extDisco = q->pad()->session()->manager()->client()->externalServiceDiscovery();
            using namespace std::chrono_literals;
            if (extDisco->isSupported()) {
                extDisco->services(
                    network,
                    [guard = QPointer<IceConnection>(network),
                     finishWithManualFallback](const ExternalServiceList &services) {
                        if (!guard || !guard->runtime)
                            return;
                        auto                 runtime = guard->runtime.get();
                        ExternalService::Ptr stun;
                        ExternalService::Ptr turnUdp;
                        ExternalService::Ptr turnTcp;
                        for (const auto &service : services) {
                            if (service->type == QLatin1String("stun")
                                && (service->transport.isEmpty() || service->transport == QLatin1String("udp")))
                                stun = service;
                            else if (service->type == QLatin1String("turn")) {
                                if (service->transport == QLatin1String("tcp"))
                                    turnTcp = service;
                                else
                                    turnUdp = service;
                            }
                        }
                        Resolver::ResolveList resolve;
                        if (stun) {
                            runtime->stunBindAddr.setAddress(stun->host);
                            runtime->stunBindPort = stun->port;
                            if (runtime->stunBindAddr.isNull())
                                resolve.emplace_back(stun->host, std::ref(runtime->stunBindAddr));
                        }
                        if (turnTcp) {
                            runtime->stunRelayTcpAddr.setAddress(turnTcp->host);
                            runtime->stunRelayTcpPort = turnTcp->port;
                            runtime->stunRelayTcpUser = turnTcp->username;
                            runtime->stunRelayTcpPass = turnTcp->password;
                            if (runtime->stunRelayTcpAddr.isNull())
                                resolve.emplace_back(turnTcp->host, std::ref(runtime->stunRelayTcpAddr));
                        }
                        if (turnUdp) {
                            runtime->stunRelayUdpAddr.setAddress(turnUdp->host);
                            runtime->stunRelayUdpPort = turnUdp->port;
                            runtime->stunRelayUdpUser = turnUdp->username;
                            runtime->stunRelayUdpPass = turnUdp->password;
                            if (runtime->stunRelayUdpAddr.isNull())
                                resolve.emplace_back(turnUdp->host, std::ref(runtime->stunRelayUdpAddr));
                        }
                        if (resolve.empty())
                            finishWithManualFallback();
                        else
                            Resolver::resolve(guard.data(), std::move(resolve), std::move(finishWithManualFallback));
                    },
                    5min, { "stun", "turn" });
                return;
            }
            finishWithManualFallback();
        }

        void setupRemoteICE(const Element &e)
        {
            Q_ASSERT(network->ice != nullptr);
            network->runtime->applyRemoteCandidates();
            if (e.gatheringComplete) {
                network->ice->setRemoteGatheringComplete();
            }
            if (e.remoteCandidates.size()) {
                network->ice->setRemoteSelectedCandidadates(e.remoteCandidates);
            }
        }

        void handleRemoteUpdate(const Element &e)
        {
            if (q->state() == State::Finished)
                return;

            // Signaling state belongs to this per-content cursor and can arrive
            // before the responder has chosen its BUNDLE answer. Preserve it
            // without forcing association allocation.
            if (!e.candidates.isEmpty() || !e.ufrag.isEmpty()) {
                remoteState->ufrag = e.ufrag;
                remoteState->pwd   = e.pwd;
            }
            if (e.ice2) {
                if (remoteState->ice2 && *remoteState->ice2 != *e.ice2) {
                    q->onFinish(Reason::FailedTransport, QStringLiteral("Remote ICE version changed"));
                    return;
                }
                remoteState->ice2 = *e.ice2;
            }
            if (e.gatheringComplete)
                remoteState->gatheringComplete = true;
            remoteState->candidates += e.candidates;
            if (!e.remoteCandidates.isEmpty())
                remoteState->remoteCandidates = e.remoteCandidates;
            if (e.fingerprint.isValid())
                remoteState->fingerprint = e.fingerprint;
#ifdef JINGLE_SCTP
            if (e.sctpMap.isValid()) {
                remoteState->sctpMap = e.sctpMap;
                remoteState->sctpChannels += e.sctpChannels;
            }
#endif

            auto pad = static_cast<Pad *>(q->pad());
            if (pad && pad->d->shouldDeferGroupedNetwork(q)) {
                if (q->state() == State::Created && q->isRemote())
                    q->setState(State::Pending);
                return;
            }

            if (!ensureNetwork()) {
                q->onFinish(Reason::FailedTransport, QStringLiteral("Unable to allocate ICE association"));
                return;
            }
            if (network->runtime && !network->runtime->mergeRemoteIce(e)) {
                q->onFinish(Reason::FailedTransport, QStringLiteral("Conflicting BUNDLE transport parameters"));
                return;
            }

            if (verifiedRemoteHash && e.fingerprint.isValid() && e.fingerprint.hash == *verifiedRemoteHash)
                network->runtime->authenticatedRemoteHash = verifiedRemoteHash;
            if (network->ice)
                setupRemoteICE(e);

            if (e.fingerprint.isValid() && q->isLocal() && network->runtime && network->runtime->remoteFingerprint
                && !network->runtime->remoteFingerprintApplied) {
                // DTLS negotiation state belongs to the physical BUNDLE association,
                // not to each logical content. Followers carry the same fingerprint
                // for signaling consistency, but must not apply it a second time to
                // the shared Dtls object (which can renegotiate the setup role and
                // spuriously fail an otherwise healthy association).
                for (auto &component : network->components) {
                    if (component.dtls)
                        component.dtls->setRemoteFingerprint(*network->runtime->remoteFingerprint);
                }
                network->runtime->remoteFingerprintApplied = true;
            }
            if (q->state() == State::Created && q->isRemote()) {
                // initial incoming transport
                q->setState(State::Pending);
            }
            if (q->state() == State::Pending && q->isLocal()) {
                // initial acceptance by remote of the local transport
                q->setState(State::Accepted);
            }
        }

        bool isDataChannelSuppported() const { return Dtls::isSupported(); }

        void notifyRawConnected()
        {
            auto const &acceptors = q->acceptors();
            for (auto const &acceptor : acceptors) {
                if (!(acceptor.features & TransportFeature::DataOriented))
                    ensureRawConnection(acceptor.componentIndex); // TODO signals
            }
            for (auto &c : network->components) {
                if (c.rawConnection)
                    c.rawConnection->onConnected();
            }
        }

        /**
         * @brief ensureComponentExist adds an ICE component if missed and it's allowed atm for a channel
         *        with given featuers.
         * @param componentIndex  - desired component index (-1 for auto)
         * @return actually allocated component index (e.g. when -1 passed).
         *         returns -1 if something went wrong.
         */
        int ensureComponentExist(int componentIndex, bool lowOverhead = false)
        {
            if (!rtpProfiles.isEmpty()) {
                if (componentIndex > 0)
                    return -1;
                componentIndex = 0;
            }
            if (componentIndex == -1) {
                for (auto &c : network->components)
                    if (!c.initialized) {
                        componentIndex = c.componentIndex;
                        break;
                    }
                if (componentIndex < 0)
                    componentIndex = network->components.count();
            }

            if (componentIndex >= network->components.size()) {
                if (network->ice) {
                    qWarning("Adding channel after negotiation start is not yet supported");
                    return -1;
                }
                for (int i = network->components.size(); i < componentIndex + 1; i++) {
                    addComponent();
                }
            }
            auto &c       = network->components[componentIndex];
            c.initialized = true;
            if (lowOverhead)
                c.lowOverhead = true;
            return componentIndex;
        }

        void ensureRawConnection(int componentIndex)
        {
            auto index = quint8(componentIndex);
            if (network->components[index].rawConnection)
                return;
            network->components[index].rawConnection = RawConnection::Ptr::create(index);
            if (q->isRemote() && !q->notifyIncomingConnection(network->components[index].rawConnection))
                network->components[index].rawConnection.reset();
            // Do we need anything else to do here? connect signals for example?
        }
#ifdef JINGLE_SCTP
        void initSctpAssociation(int componentIndex)
        {
            auto &c = network->components[componentIndex];
            Q_ASSERT(c.sctp == nullptr);
            c.sctp = new SCTP::Association(network);
            pendingActions |= NewSctpAssociation;
            if (q->wasAccepted() && q->state() != State::ApprovedToSend) // like we already sent our decision
                emit q->updated();
            QObject::connect(c.sctp, &SCTP::Association::readyReadOutgoing, network, [net = network, componentIndex]() {
                auto &c   = net->components[componentIndex];
                auto  buf = c.sctp->readOutgoing();
                c.dtls->writeDatagram(buf);
            });
            QObject::connect(c.sctp, &SCTP::Association::newIncomingChannel, network,
                             [net = network, componentIndex]() {
                                 qDebug("new incoming sctp channel");
                                 auto assoc   = net->components[componentIndex].sctp;
                                 auto channel = assoc->nextChannel();
                                 if (!net->runtime) {
                                     channel->close();
                                     return;
                                 }
                                 net->runtime->pendingDataChannels.append(channel);
                                 dispatchIncomingDataChannels(net);
                             });
            // A content-add may be the first data channel on a running RTP
            // association. Its DTLS connected signal has already been emitted.
            // Channel activation and incoming payload still wait for Jingle acceptance.
            startSctpOnConnectedDtls(c);
        }

        Connection::Ptr addDataChannel(TransportFeatures channelFeatures, const QString &label, int &componentIndex)
        {
            if (componentIndex == -1)
                componentIndex = 0;

            if (!Dtls::isSupported()) {
                qWarning("An attempt to add a data channel while DTLS is not supported by current configuration");
                return {};
            }
            componentIndex = ensureComponentExist(componentIndex, channelFeatures & TransportFeature::LowOverhead);
            if (componentIndex < 0)
                return {}; // failed to add component for the features

            auto &c = network->components[componentIndex];
            if (!c.sctp) {
                // basically we can't accept remote transport with own stcp if it wasn't offered.
                // but we can add new associations later with transport-info (undocumented in xep)
                if (q->isRemote() && !q->wasAccepted() && !(remoteState && remoteState->sctpMap.isValid())) {
                    qWarning("remote hasn't negotiated sctp association");
                    return {};
                }
                initSctpAssociation(componentIndex);
            }
            Q_UNUSED(channelFeatures); // TODO
            auto channel = c.sctp->newDeferredChannel(label);
            if (channel)
                deferredDataChannels.append({ componentIndex, channel });
            return channel;
        }
#endif
    };

    Transport::Transport(TransportManagerPad *pad, Origin creator) :
        XMPP::Jingle::Transport(pad, creator), d(new Private)
    {
        d->q = this;
        // The association is selected lazily after Application::setTransport()
        // has made the owning Jingle content observable to the session-local Pad.
        d->remoteState.reset(new Element {});
        connect(this, &XMPP::Jingle::Transport::stateChanged, this, [this]() {
            if (!d->groupManagedNetwork && _state >= State::Finishing) {
                if (auto binding = rtpAssociation())
                    binding->close();
            }
        });
        connect(this, &XMPP::Jingle::Transport::failed, this, [this]() {
            if (!d->groupManagedNetwork) {
                if (auto binding = rtpAssociation())
                    binding->close();
            }
        });
        connect(_pad->manager(), &TransportManager::abortAllRequested, this, [this]() {
            d->aborted = true;
            onFinish(Reason::Cancel);
        });
    }

    Transport::~Transport()
    {
        setParent(nullptr);
        if (auto binding = rtpAssociation()) {
            binding->disconnect(this);
            if (!d->groupManagedNetwork)
                binding->close();
        }
    }

    void Transport::releaseNetworkOwnership()
    {
        // This Transport has been superseded for its logical content. It may
        // remain alive in selector/signaling bookkeeping, but asynchronous work
        // owned by the previous incarnation must never reacquire an association.
        d->networkOwnershipRetired = true;
        if (auto binding = rtpAssociation()) {
            binding->disconnect(this);
            if (!d->groupManagedNetwork)
                binding->close();
        }
        d->releaseNetwork();
    }

    bool Transport::iceCanSendMedia() const { return d->network && d->network->ice && d->network->ice->canSendMedia(); }

    void Transport::stop()
    {
        XMPP::Jingle::Transport::stop();
        if (!d->groupManagedNetwork) {
            if (auto binding = rtpAssociation())
                binding->close();
        }
    }

    bool Transport::enableRtpMux(const QStringList &profiles)
    {
        if (profiles.isEmpty() || !d->ensureNetwork())
            return false;
        if ((_state != State::Created && !(isRemote() && _state == State::Pending))
            || d->network->components.size() != 1 || d->network->components[0].rawConnection)
            return false;
        if (!d->groupManagedNetwork && (d->network->ice || d->network->components[0].dtls))
            return false;
        if (d->groupManagedNetwork && d->network->components[0].dtls && d->network->components[0].dtls->isStarted()
            && !d->network->components[0].secureRtp)
            return false;

        const auto supported = Dtls::supportedSRTPProfiles();
        for (const auto &profile : profiles)
            if (!supported.contains(profile))
                return false;

        d->rtpProfiles                        = profiles;
        d->network->components[0].lowOverhead = true;
        return true;
    }

    RTP::SecureRtpAssociation *Transport::rtpAssociation() const
    {
        return !d->network || d->network->components.isEmpty() ? nullptr : d->network->components[0].secureRtp;
    }

    bool Transport::sendProtectedRtpPacket(QByteArray packet, RTP::PacketKind kind, quint64 epoch)
    {
        auto association = rtpAssociation();
        if (!association || !d->network || !d->network->ice || _state < State::Connecting || _state >= State::Finishing
            || !association->validateProtectedMuxed(packet, kind, epoch))
            return false;
        d->network->ice->writeDatagram(0, packet);
        return true;
    }

    bool Transport::supportsAuthenticatedEncryption() const
    {
#if defined(IRIS_ENABLE_OMEMO) && defined(JINGLE_SCTP)
        auto *session      = pad()->session();
        auto *verification = session->manager()->dtlsVerification();
        if (!verification || !Dtls::isSupported()
            || !session->allowsEncryptionMethod(OmemoDtlsVerification::methodId()))
            return false;
        const auto *existing = d->groupManagedNetwork && d->network
            ? d->network.data()
            : static_cast<Pad *>(pad())->d->existingExtensionAssociation(this);
        if (existing && existing->runtime && !existing->components.isEmpty() && existing->components[0].dtls
            && existing->components[0].dtls->isConnected())
            return existing->runtime->fingerprintAuthenticated();
        if (isRemote()) {
            if (d->receivedProtectedFingerprint)
                return true;
            if (!session->checkPeerCaps(OmemoDtlsVerification::directFeature()))
                return false;
            return existing && existing->runtime && existing->runtime->fingerprintAuthenticated();
        }
        return session->checkPeerCaps(Dtls::FingerPrint::ns())
            && (verification->peerDevice(session->peer(), session->sid()).has_value()
                || session->checkPeerCaps(OmemoDtlsVerification::directFeature()));
#else
        return false;
#endif
    }

    bool Transport::requireAuthenticatedEncryption()
    {
        if (!supportsAuthenticatedEncryption() || !setEncryptionPolicy(EncryptionPolicy::Required))
            return false;
        d->directVerificationRequested = true;
        return true;
    }

    bool Transport::hasAuthenticatedEncryption() const
    {
        return d->network && d->network->runtime && d->network->runtime->fingerprintAuthenticated();
    }

    bool Transport::requiresVerifiedFingerprint() const
    {
        return encryptionPolicy() == EncryptionPolicy::Required || d->receivedProtectedFingerprint
            || d->sentProtectedFingerprint;
    }

    void Transport::processNextRemoteUpdate()
    {
        if (d->remoteUpdateBusy || d->networkOwnershipRetired || _state >= State::Finishing)
            return;
        if (d->remoteUpdates.isEmpty()) {
            if (d->deferredPrepare) {
                d->deferredPrepare = false;
                prepare();
                if (_state >= State::Finishing)
                    return;
            }
            if (d->deferredStart) {
                d->deferredStart = false;
                start();
            }
            return;
        }

        auto                queued        = d->remoteUpdates.takeFirst();
        auto                update        = std::move(queued.element);
        const auto          network       = queued.network;
        const auto          iceGeneration = queued.iceGeneration;
        const bool          hadNetwork    = queued.hadNetwork;
        QPointer<Transport> guard(this);
        auto                proceed = [guard, network, iceGeneration, hadNetwork](Element update) {
            if (!guard || guard->d->networkOwnershipRetired || guard->_state >= State::Finishing)
                return;
            guard->d->remoteUpdateBusy = false;
            const bool current         = !hadNetwork
                || (network && guard->d->network == network && network->generation.iceGeneration == iceGeneration);
            if (current)
                guard->d->handleRemoteUpdate(update);
            if (guard && guard->_state < State::Finishing)
                QTimer::singleShot(0, guard, [guard]() {
                    if (guard)
                        guard->processNextRemoteUpdate();
                });
        };
        if (hadNetwork && (!network || d->network != network || network->generation.iceGeneration != iceGeneration)) {
            proceed(std::move(update));
            return;
        }
        if (update.protectedFingerprint.isNull()) {
            if (update.fingerprint.isValid()) {
                // A plain fingerprint is never sufficient to authenticate a
                // new association. A BUNDLE follower may repeat the already
                // authenticated fingerprint of its exact existing association.
                d->verifiedRemoteHash.reset();
                d->inheritedFingerprint = false;
#ifdef IRIS_ENABLE_OMEMO
                if (pad()->session()->checkPeerCaps(OmemoDtlsVerification::directFeature())) {
                    const auto *existing = d->groupManagedNetwork && d->network
                        ? d->network.data()
                        : static_cast<Pad *>(pad())->d->existingExtensionAssociation(this);
                    if (existing && existing->runtime && existing->runtime->fingerprintAuthenticated()
                        && existing->runtime->compatibleRemoteIce(update)
                        && update.fingerprint.hash == *existing->runtime->authenticatedRemoteHash) {
                        d->inheritedFingerprint = true;
                    }
                }
#endif
                // Initial parsing can precede application policy selection.
                // prepare()/start() enforce the explicitly configured policy.
                if (requiresVerifiedFingerprint() && !d->inheritedFingerprint) {
                    onSecurityFailure(QStringLiteral("Unverified DTLS fingerprint in protected session"));
                    return;
                }
            }
            proceed(std::move(update));
            return;
        }

        // Do not upgrade a running shared association as a side effect of
        // authenticating a newly offered content. This is independent of
        // whether that content is accepted or later rejected.
        const auto *existing = d->groupManagedNetwork && d->network
            ? d->network.data()
            : static_cast<Pad *>(pad())->d->existingExtensionAssociation(this);
        if (existing && existing->runtime && !existing->components.isEmpty() && existing->components[0].dtls
            && existing->components[0].dtls->isConnected() && !existing->runtime->fingerprintAuthenticated()) {
            onSecurityFailure(QStringLiteral("Cannot authenticate an already established BUNDLE association"));
            return;
        }

        d->remoteUpdateBusy = true;
        auto *verification  = pad()->session()->manager()->dtlsVerification();
        if (!verification) {
            onSecurityFailure(QStringLiteral("OMEMO DTLS verification provider is unavailable"));
            return;
        }
        // If the method is unloaded before the job completes, fail closed.
        connect(verification, &QObject::destroyed, this, [guard]() {
            if (guard && guard->d->remoteUpdateBusy && guard->_state < State::Finishing)
                guard->onSecurityFailure(QStringLiteral("OMEMO DTLS verifier was unloaded"));
        });
#ifdef IRIS_ENABLE_OMEMO
        const auto                      encryptedFingerprint = update.protectedFingerprint;
        QPointer<OmemoDtlsVerification> provider(verification);
        verification->decryptFingerprint(
            pad()->session(), encryptedFingerprint,
            [guard, provider, network, iceGeneration, hadNetwork, update = std::move(update),
             proceed](const QDomElement &plain, const Session::PeerAuthentication &authentication,
                      const QString &error) mutable {
                if (!guard || guard->d->networkOwnershipRetired || guard->_state >= State::Finishing)
                    return;
                if (hadNetwork
                    && (!network || guard->d->network != network
                        || network->generation.iceGeneration != iceGeneration)) {
                    proceed(std::move(update));
                    return;
                }
                if (!error.isEmpty() || plain.isNull() || !update.fingerprint.parse(plain)) {
                    guard->onSecurityFailure(error.isEmpty() ? QStringLiteral("Invalid authenticated DTLS fingerprint")
                                                             : error);
                    return;
                }
                if (!provider) {
                    guard->onSecurityFailure(QStringLiteral("OMEMO DTLS verifier was unloaded"));
                    return;
                }
                auto      *session  = guard->pad()->session();
                const auto existing = session->peerAuthentication();
                if (existing.isValid()
                    && (existing.method != authentication.method || existing.deviceId != authentication.deviceId
                        || existing.identityKey != authentication.identityKey)) {
                    guard->onSecurityFailure(QStringLiteral("DTLS sender identity changed"));
                    return;
                }
                session->setPeerAuthentication(authentication);
                provider->setPeerDevice(session->peer(), session->sid(), authentication.deviceId);
                guard->d->verifiedRemoteHash   = update.fingerprint.hash;
                guard->d->inheritedFingerprint = false;
                update.protectedFingerprint.clear();
                proceed(std::move(update));
            });
#else
        onSecurityFailure(QStringLiteral("OMEMO support is not compiled into this client"));
#endif
    }

    void Transport::prepareOutgoingFingerprint()
    {
#ifndef IRIS_ENABLE_OMEMO
        if (requiresVerifiedFingerprint())
            onSecurityFailure(QStringLiteral("OMEMO support is not compiled into this client"));
        else
            emit updated();
#else
        if (_state >= State::Finishing || d->outgoingFingerprintBusy || !(d->pendingActions & Private::NewFingerprint))
            return;
        auto      *session  = pad()->session();
        const bool required = requiresVerifiedFingerprint();
        const bool preferred
            = required || d->verifiedRemoteHash.has_value() || encryptionPolicy() == EncryptionPolicy::Preferred;
        d->protectedOutgoingFingerprint.clear();
        if (d->groupManagedNetwork && d->network && d->network->runtime && !d->network->components.isEmpty()
            && d->network->components[0].dtls && d->network->components[0].dtls->isConnected()) {
            // A new member cannot upgrade or renegotiate an established
            // association. Its application must use independent protection
            // or negotiate a separate association if this one is insufficient.
            if (required
                && (!hasAuthenticatedEncryption() || !session->checkPeerCaps(OmemoDtlsVerification::directFeature()))) {
                onSecurityFailure(QStringLiteral("Existing BUNDLE association cannot meet the requested protection"));
                return;
            }
            emit updated();
            return;
        }
        if (!preferred) {
            emit updated();
            return;
        }

        auto      *verification = session->manager()->dtlsVerification();
        const auto device
            = verification ? verification->peerDevice(session->peer(), session->sid()) : std::optional<quint32> {};
        const bool direct
            = d->directVerificationRequested && session->checkPeerCaps(OmemoDtlsVerification::directFeature());
        if (!verification || !session->allowsEncryptionMethod(OmemoDtlsVerification::methodId())
            || (!device && !direct)) {
            if (required) {
                const auto message = QStringLiteral("No OMEMO device available for DTLS verification");
                if (isLocal() && session->state() == State::ApprovedToSend && !d->directVerificationRequested
                    && !d->receivedProtectedFingerprint)
                    onFinish(Reason::SecurityError, message, FailureDisposition::TryNextTransport);
                else
                    onSecurityFailure(message);
            } else
                emit updated();
            return;
        }
        if (required && session->role() == Origin::Responder) {
            const auto auth  = session->peerAuthentication();
            const auto trust = EncryptionTrustLevel(auth.trustLevel);
            if (!auth.isValid()
                || (trust != EncryptionTrustLevel::AutomaticallyTrusted
                    && trust != EncryptionTrustLevel::ManuallyTrusted
                    && trust != EncryptionTrustLevel::Authenticated)) {
                onSecurityFailure(QStringLiteral("Peer DTLS fingerprint is not trusted"));
                return;
            }
        }
        if (!d->network || d->network->components.isEmpty() || !d->network->components[0].dtls) {
            if (required)
                onSecurityFailure(QStringLiteral("DTLS fingerprint is not available"));
            else
                emit updated();
            return;
        }

        QDomDocument document;
        const auto   plain = d->network->components[0].dtls->localFingerprint().toXml(&document);
        if (plain.isNull()) {
            onSecurityFailure(QStringLiteral("Cannot serialize the DTLS fingerprint"));
            return;
        }
        d->outgoingFingerprintBusy   = true;
        const auto          revision = d->outgoingFingerprintRevision;
        QPointer<Transport> guard(this);
        connect(verification, &QObject::destroyed, this, [guard]() {
            if (guard && guard->d->outgoingFingerprintBusy && guard->_state < State::Finishing)
                guard->onSecurityFailure(QStringLiteral("OMEMO DTLS verifier was unloaded"));
        });
        verification->encryptFingerprint(
            session, plain,
            [guard, revision](const QDomElement &protectedFingerprint, const QString &error) {
                if (!guard || guard->_state >= State::Finishing)
                    return;
                guard->d->outgoingFingerprintBusy = false;
                if (revision != guard->d->outgoingFingerprintRevision) {
                    guard->prepareOutgoingFingerprint();
                    return;
                }
                if (!error.isEmpty() || protectedFingerprint.isNull()) {
                    guard->onSecurityFailure(error.isEmpty() ? QStringLiteral("Cannot encrypt DTLS fingerprint")
                                                             : error);
                    return;
                } else {
                    guard->d->protectedOutgoingFingerprint
                        = guard->d->fingerprintDocument.importNode(protectedFingerprint, true).toElement();
                    guard->d->sentProtectedFingerprint = true;
                }
                emit guard->updated();
                if (guard->d->deferredStart) {
                    guard->d->deferredStart = false;
                    guard->start();
                }
            },
            direct);
#endif
    }

    void Transport::prepare()
    {
        qDebug("Prepare local offer");
        if (d->remoteUpdateBusy || !d->remoteUpdates.isEmpty()) {
            d->deferredPrepare = true;
            return;
        }
        if (requiresVerifiedFingerprint() && isRemote() && !d->verifiedRemoteHash && !d->inheritedFingerprint) {
            onSecurityFailure(QStringLiteral("A verified DTLS fingerprint is required"));
            return;
        }
        if (!d->ensureNetwork()) {
            onFinish(Reason::FailedTransport, QStringLiteral("Unable to allocate ICE association"));
            return;
        }
        if (!d->rtpProfiles.isEmpty() && isRemote() && !d->remoteState->fingerprint.isValid()) {
            onSecurityFailure(QStringLiteral("RTP requires a DTLS fingerprint"));
            return;
        }
        QPointer<Transport> guard(this);
        setState(State::ApprovedToSend);
        if (!guard || _state != State::ApprovedToSend)
            return;
        auto const &a = acceptors();
        for (auto const &acceptor : a) {
            if (!d->rtpProfiles.isEmpty() && !(acceptor.features & TransportFeature::DataOriented)) {
                onFinish(Reason::FailedTransport, QStringLiteral("Raw channels are not allowed on protected RTP"));
                return;
            }
            int ci = acceptor.componentIndex < 0 ? 0 : acceptor.componentIndex;
            if (d->ensureComponentExist(ci, acceptor.features & TransportFeature::LowOverhead) < 0) {
                onFinish(Reason::FailedTransport, QStringLiteral("Incompatible ICE component"));
                return;
            }
            if (acceptor.features & TransportFeature::DataOriented)
                d->network->components[ci].needDatachannel = true;
        }

        if (Dtls::isSupported()
            && ((!d->rtpProfiles.isEmpty()) || (isLocal() && _pad->session()->checkPeerCaps(Dtls::FingerPrint::ns()))
                || (isRemote() && d->remoteState->fingerprint.isValid()))) {
            qDebug("initialize DTLS");

            for (auto &c : d->network->components) {
                if (!d->setupDtls(c.componentIndex)) {
                    onSecurityFailure(QStringLiteral("DTLS-SRTP profile configuration failed"));
                    return;
                }
#ifdef JINGLE_SCTP
                if (isRemote() && c.needDatachannel && !c.sctp) {
                    d->initSctpAssociation(c.componentIndex);
                }
#endif
            }
        }

        d->findStunAndTurn();
        if (d->pendingActions & Private::NewFingerprint)
            prepareOutgoingFingerprint();
        else
            emit updated();
    }

    // we got content acceptance from any side and now can connect
    void Transport::start()
    {
        const auto id = associationDebugId(d->network);
        qInfo("jingle-ice[%s] transport start transport=%p state=%d grouped=%d checks-started=%d", id.constData(), this,
              int(_state), int(d->groupManagedNetwork),
              int(d->network && d->network->runtime && d->network->runtime->checksStarted));
        if (_state >= State::Finishing)
            return;
        if (d->remoteUpdateBusy || !d->remoteUpdates.isEmpty() || d->outgoingFingerprintBusy) {
            d->deferredStart = true;
            return;
        }
        if (requiresVerifiedFingerprint()) {
            const auto  auth     = pad()->session()->peerAuthentication();
            const auto  trust    = EncryptionTrustLevel(auth.trustLevel);
            const auto *runtime  = d->network ? d->network->runtime.get() : nullptr;
            const bool  verified = runtime && runtime->remoteFingerprint
                && ((d->verifiedRemoteHash && runtime->remoteFingerprint->hash == *d->verifiedRemoteHash)
                    || (d->inheritedFingerprint && d->groupManagedNetwork && runtime->fingerprintAuthenticated()
                        && d->remoteState->fingerprint.hash == *runtime->authenticatedRemoteHash));
            if (!verified || !auth.isValid()
                || (trust != EncryptionTrustLevel::AutomaticallyTrusted
                    && trust != EncryptionTrustLevel::ManuallyTrusted
                    && trust != EncryptionTrustLevel::Authenticated)) {
                onSecurityFailure(QStringLiteral("DTLS peer fingerprint was not verified and trusted"));
                return;
            }
        }
        if (!d->network || !d->network->ice) {
            onFinish(Reason::FailedTransport, QStringLiteral("ICE transport has not been prepared"));
            return;
        }
        if (d->groupManagedNetwork) {
            auto groupPad    = static_cast<Pad *>(pad());
            auto independent = groupPad->d->takeUnacceptedSingletonMembership(this);
            if (independent) {
                d->membership          = std::move(independent);
                d->groupManagedNetwork = false;
            } else if (!groupPad->d->groupedConnectionAccepted(this)) {
                onFinish(Reason::FailedTransport,
                         QStringLiteral("Negotiated BUNDLE membership changed before ICE start"));
                return;
            }
        }
        QPointer<Transport> guard(this);
        setState(State::Connecting);
#ifdef JINGLE_SCTP
        if (guard)
            dispatchIncomingDataChannels(d->network);
        if (guard && d->network && !d->network->components.isEmpty()) {
            const auto channels = std::exchange(d->deferredDataChannels, {});
            for (const auto &channel : channels) {
                if (!guard || !d->network)
                    return;
                if (channel.first < 0 || channel.first >= d->network->components.size())
                    continue;
                if (auto *assoc = d->network->components[channel.first].sctp)
                    assoc->activateChannel(channel.second);
            }
        }
#endif
        if (guard && _state == State::Connecting) {
            if (!d->network->runtime || !d->network->runtime->checksStarted) {
                if (d->network->runtime)
                    d->network->runtime->checksStarted = true;
                d->network->ice->startChecks();
            }
        }
    }

    Transport::PrepareUpdateResult Transport::prepareUpdate(const QDomElement &transportEl)
    {
        try {
            QDomDocument normalizedDoc;
            QDomElement  normalized = transportEl;
            if (_pad->ns() == NS_ICE_UDP) {
                QString error;
                normalized = iceUdpToInternal(normalizedDoc, transportEl, NS, &error);
                if (normalized.isNull()) {
                    qWarning("ICE-UDP transport update failed: %s", qPrintable(error));
                    return { PrepareUpdateStatus::Invalid, {}, {} };
                }
            }

            Element element;
            element.parse(normalized);
            if (d->network && d->network->runtime && !d->network->runtime->compatibleRemoteIce(element))
                return { PrepareUpdateStatus::Invalid, {}, {} };
            return { PrepareUpdateStatus::Ready, std::make_unique<PreparedIceUpdate>(std::move(element)), {} };
        } catch (const std::runtime_error &e) {
            qWarning("Transport update failed: %s", e.what());
            return { PrepareUpdateStatus::Invalid, {}, {} };
        }
    }

    bool Transport::commitPreparedUpdate(PreparedUpdatePtr update)
    {
        auto prepared = dynamic_cast<PreparedIceUpdate *>(update.get());
        if (!prepared || d->networkOwnershipRetired)
            return false;

        // Apply updates in order, after asynchronous fingerprint verification.
        // The XML is already structurally validated; cryptography is content-owned.
        const auto network       = QPointer<IceConnection>(d->network);
        const auto iceGeneration = network ? network->generation.iceGeneration : 0;
        if (!prepared->element.protectedFingerprint.isNull())
            d->receivedProtectedFingerprint = true;
        d->remoteUpdates.append({ std::move(prepared->element), network, iceGeneration, bool(network) });
        if (d->remoteUpdates.size() == 1 && !d->remoteUpdateBusy) {
            QTimer::singleShot(0, this, [this]() {
                if (!d->networkOwnershipRetired)
                    processNextRemoteUpdate();
            });
        }
        return true;
    }

    bool Transport::update(const QDomElement &transportEl)
    {
        auto prepared = prepareUpdate(transportEl);
        return prepared && commitPreparedUpdate(std::move(prepared.update));
    }

    bool Transport::hasUpdates() const
    {
        return isValid() && d->network && d->pendingActions && !d->outgoingFingerprintBusy && d->network->ice
            && _state >= State::ApprovedToSend && !(isRemote() && _state == State::Pending)
            && (d->network->ice->isLocalGatheringComplete() || d->pendingLocalCandidates.size());
    }

    OutgoingTransportInfoUpdate Transport::takeOutgoingUpdate([[maybe_unused]] bool ensureTransportElement = false)
    {
        if (!hasUpdates()) {
            return {};
        }

        qDebug("jingle-ice: taking outgoing update");
        Element e;
        e.ufrag = d->network->ice->localUfrag();
        e.pwd   = d->network->ice->localPassword();

        bool hasFingerprint = d->pendingActions & Private::NewFingerprint;
        if (hasFingerprint && d->network->components[0].dtls) {
            e.fingerprint = d->network->components[0].dtls->localFingerprint();
        }
        e.candidates        = d->pendingLocalCandidates;
        e.gatheringComplete = d->pendingActions & Private::GatheringComplete;
        if (d->pendingActions & Private::RemoteCandidate)
            e.remoteCandidates = d->network->ice->selectedCandidates();
#ifdef JINGLE_SCTP
        // XEP-0343: announce the local association in the offer or answer.
        // Candidate-only updates and RTP-only transports have no mapping.
        if (d->pendingActions & Private::NewSctpAssociation)
            e.sctpMap = SCTP::Association::localMap();
#endif

        auto        doc          = _pad->session()->manager()->client()->doc();
        QDomElement transportXml = e.toXml(doc);
        if (_pad->ns() == NS_ICE_UDP) {
            QString error;
            transportXml = internalToIceUdp(*doc, transportXml, &error);
            if (transportXml.isNull()) {
                qWarning("Failed to serialize ICE-UDP transport update: %s", qPrintable(error));
                return {};
            }
        }

        const bool protectedFingerprint = hasFingerprint && !d->protectedOutgoingFingerprint.isNull();
        const auto fingerprintHash      = e.fingerprint.hash;
        const QPointer<IceConnection> association(d->network);
        if (protectedFingerprint) {
            const auto fingerprint = transportXml.firstChildElement(QStringLiteral("fingerprint"));
            if (!fingerprint.isNull())
                transportXml.replaceChild(doc->importNode(d->protectedOutgoingFingerprint, true), fingerprint);
        }

        d->pendingLocalCandidates.clear();
        d->pendingActions = 0;
        d->protectedOutgoingFingerprint.clear();

        return OutgoingTransportInfoUpdate {
            transportXml,
            [this, trptr = QPointer<Transport>(d->q), hasFingerprint, protectedFingerprint, fingerprintHash,
             association](Task *task) {
                if (!trptr || !task || !task->success())
                    return;
                // if we send our fingerprint as a response to remotely initiated dtls
                // then on response we are sure remote server started dtls server and
                // we can connect now.
                if (hasFingerprint && association && d->network == association && d->network->runtime) {
                    if (protectedFingerprint && !association->components.isEmpty() && association->components[0].dtls
                        && association->components[0].dtls->localFingerprint().hash == fingerprintHash)
                        association->runtime->authenticatedLocalHash = fingerprintHash;
                    const auto id = associationDebugId(d->network);
                    qInfo("jingle-ice[%s] fingerprint IQ acknowledged transport=%p ice-can-send=%d", id.constData(),
                          this, int(d->network->ice && d->network->ice->canSendMedia()));
                    d->remoteAcceptedFingerprint                   = true;
                    d->network->runtime->remoteFingerprintAccepted = true;
                    startAssociationDtlsIfReady(d->network);
                }
            }
        };
    }

    bool Transport::isValid() const { return d != nullptr; }

    TransportFeatures Transport::features() const { return _pad->manager()->features(); }

    int Transport::maxSupportedChannelsPerComponent(TransportFeatures features) const
    {
        return features & TransportFeature::DataOriented ? 65536 : 1;
    };

    void Transport::setComponentsCount(int count)
    {
        if (!d->ensureNetwork())
            return;
        if (!d->rtpProfiles.isEmpty() && count != 1)
            return; // This mode has explicitly negotiated RTCP multiplexing.
        if (_state >= State::ApprovedToSend) {
            qWarning("adding component after ICE started is not supported");
            return;
        }
        for (int i = d->network->components.size(); i < count; i++) {
            d->addComponent();
        }
    }

    // adding ice channels/components (for rtp, rtcp, datachannel etc)
    Connection::Ptr Transport::addChannel(TransportFeatures features, const QString &id, int componentIndex)
    {
        if (!d->ensureNetwork())
            return {};
#ifdef JINGLE_SCTP
        if (features & TransportFeature::DataOriented)
            return d->addDataChannel(features, id, componentIndex);
#endif
        if (!d->rtpProfiles.isEmpty())
            return {}; // Protected RTP uses sendProtectedRtpPacket(), never a raw channel.
        componentIndex = d->ensureComponentExist(componentIndex, features & TransportFeature::LowOverhead);
        if (componentIndex < 0)
            return {}; // failed to add component for the features
        d->ensureRawConnection(componentIndex);
        auto &channel = d->network->components[componentIndex].rawConnection;
        channel->setId(id);
        return channel;
    }

    QList<XMPP::Jingle::Connection::Ptr> Transport::channels() const
    {
        QList<XMPP::Jingle::Connection::Ptr> ret;
        if (!d->network)
            return ret;
        for (auto &c : d->network->components) {
            if (c.rawConnection)
                ret.append(c.rawConnection.staticCast<XMPP::Jingle::Connection>());
#ifdef JINGLE_SCTP
            if (c.sctp)
                ret += c.sctp->channels();
#endif
        }
        return ret;
    }

    //----------------------------------------------------------------
    // Manager
    //----------------------------------------------------------------
    Manager::Manager(QObject *parent) : ProfiledTransportManager(parent), d(new Private) { }

    Manager::~Manager()
    {
        if (d->jingleManager) {
            d->jingleManager->unregisterTransport(NS_ICE_UDP);
            d->jingleManager->unregisterTransport(NS);
        }
    }

    QList<TransportProfile> Manager::profiles(TransportFeatures requested, const QString &ns) const
    {
        if (!Dtls::isSupported())
            return {};

        // ICE provides connectivity. DTLS-SRTP and DataChannel can share the
        // same ICE pad and BUNDLE association but have different requirements.
        const auto common = TransportFeature::HighProbableConnect | TransportFeature::MessageOriented;
        QList<TransportProfile> result;
        const TransportProfile srtp { ns, common | TransportFeature::Unreliable | TransportFeature::LiveOriented,
                                      { NS_DTLS } };
        if (srtp.matches(requested) && !Dtls::supportedSRTPProfiles().isEmpty())
            result.append(srtp);
#ifdef JINGLE_SCTP
        const auto data = common | TransportFeature::Reliable | TransportFeature::Ordered | TransportFeature::DataOriented;
        const TransportProfile dataChannel { ns, data, { NS_DTLS, SCTP::ns() } };
        if (dataChannel.matches(requested))
            result.append(dataChannel);
#endif
        return result;
    }

    void Manager::setJingleManager(XMPP::Jingle::Manager *jm) { d->jingleManager = jm; }

    QPointer<XMPP::Jingle::Transport> Manager::newTransport(TransportManagerPad *pad, Origin creator)
    {
        return new Transport(pad, creator);
    }

    TransportManagerPad *Manager::pad(Session *session) { return new Pad(this, session); }

    QStringList Manager::ns() const { return { NS, NS_ICE_UDP }; }
    QStringList Manager::discoFeatures() const
    {
        QStringList features { NS, NS_ICE_UDP };
        if (Dtls::isSupported()) {
            features += NS_DTLS;
#ifdef JINGLE_SCTP
            features += SCTP::ns();
#endif
        }
        return features;
    }

    void Manager::setBasePort(int port) { d->basePort = port; }

    void Manager::setExternalAddress(const QString &host) { d->extHost = host; }

    void Manager::setSelfAddress(const QHostAddress &addr) { d->selfAddr = addr; }

    void Manager::setPortMappingEnabled(bool enabled)
    {
        d->tcpPortMapping = enabled;
        d->udpPortMapping = enabled;
    }

    void Manager::setTcpPortMappingEnabled(bool enabled) { d->tcpPortMapping = enabled; }

    void Manager::setAllowIpExposure(bool allow) { d->allowIpExposure = allow; }

    void Manager::setStunBindService(const QString &host, int port)
    {
        d->stunBindHost = host;
        d->stunBindPort = port;
    }

    void Manager::setStunRelayUdpService(const QString &host, int port, const QString &user, const QString &pass)
    {
        d->stunRelayUdpHost = host;
        d->stunRelayUdpPort = port;
        d->stunRelayUdpUser = user;
        d->stunRelayUdpPass = pass;
    }

    void Manager::setStunRelayTcpService(const QString &host, int port, const XMPP::AdvancedConnector::Proxy &proxy,
                                         const QString &user, const QString &pass)
    {
        d->stunRelayTcpHost = host;
        d->stunRelayTcpPort = port;
        d->stunRelayTcpUser = user;
        d->stunRelayTcpPass = pass;

        XMPP::TurnClient::Proxy tproxy;

        if (proxy.type() == XMPP::AdvancedConnector::Proxy::HttpConnect) {
            tproxy.setHttpConnect(proxy.host(), proxy.port());
            tproxy.setUserPass(proxy.user(), proxy.pass());
        } else if (proxy.type() == XMPP::AdvancedConnector::Proxy::Socks) {
            tproxy.setSocks(proxy.host(), proxy.port());
            tproxy.setUserPass(proxy.user(), proxy.pass());
        }

        d->stunProxy = tproxy;
    }

    //----------------------------------------------------------------
    // Pad
    //----------------------------------------------------------------
    Pad::Private::Private(Pad *q, Manager *manager, Session *session) : q(q), _manager(manager), _session(session)
    {
        // TcpPortReserver is an optional client facility. ICE currently keeps
        // the legacy TCP discovery scope only as an integration hook, so a
        // headless/embedded Client without a reserver must still be usable.
        if (auto reserver = _session->manager()->client()->tcpPortReserver())
            _discoScope = reserver->scope(QString::fromLatin1("ice"));
    }

    Pad::Pad(Manager *manager, Session *session) :
        TransportManagerPad(session), d(std::make_unique<Private>(this, manager, session))
    {
    }

    Pad::~Pad()
    {
        setParent(nullptr);
        destroyOwnedObjects();
    }

    QString Pad::ns() const
    {
        const auto requested = requestedNamespace();
        return requested.isEmpty() ? NS : requested;
    }

    static std::optional<ContentKey> contentForTransport(Session *session, const Transport *transport)
    {
        if (!session || !transport)
            return std::nullopt;
        std::optional<ContentKey> content;
        for (auto it = session->contentList().cbegin(); it != session->contentList().cend(); ++it) {
            if (it.value() && it.value()->transport().data() == transport) {
                if (content)
                    return std::nullopt;
                content = it.key();
            }
        }
        return content;
    }

    static bool sameGroupMembers(const ContentGroup &left, const ContentGroup &right)
    {
        if (left.semantics != QLatin1String("BUNDLE") || right.semantics != QLatin1String("BUNDLE")
            || left.contents.size() != right.contents.size())
            return false;
        QSet<QString> names;
        for (const auto &name : left.contents)
            names.insert(name);
        return names.size() == left.contents.size()
            && std::all_of(right.contents.cbegin(), right.contents.cend(),
                           [&names](const QString &name) { return names.contains(name); });
    }

    IceConnection *Pad::Private::existingExtensionAssociation(const Transport *transport) const
    {
        if (!transport || !_session || _session->state() != State::Active || !stagedGroups || replacementGroups)
            return nullptr;
        const auto content = contentForTransport(_session, transport);
        if (!content || stagedContents.contains(*content))
            return nullptr;
        const auto pending = q->pendingGroupMembersFor(*content);
        if (pending.isEmpty())
            return nullptr;
        IceConnection *association = nullptr;
        for (const auto &name : pending) {
            if (name == content->first)
                continue;
            std::optional<ContentKey> member;
            for (auto it = _session->contentList().cbegin(); it != _session->contentList().cend(); ++it) {
                if (it.key().first != name || it.value()->state() >= State::Finishing)
                    continue;
                if (member)
                    return nullptr;
                member = it.key();
            }
            if (!member || !stagedContents.contains(*member))
                return nullptr;
            const auto app = _session->content(member->first, member->second);
            if (!app || contentOwners.value(*member).data() != app->transport().data())
                return nullptr;
            auto *candidate = stagedGroups->connectionFor(*member);
            if (!candidate || (association && association != candidate))
                return nullptr;
            association = candidate;
        }
        return association;
    }

    IceConnection *Pad::Private::groupedConnectionFor(Transport *transport, bool *contentBound, bool *groupRequired)
    {
        if (contentBound)
            *contentBound = false;
        if (groupRequired)
            *groupRequired = false;
        if (!transport || transport->pad() != q || !_session)
            return nullptr;

        const auto content = contentForTransport(_session, transport);
        if (!content)
            return nullptr;
        if (contentBound)
            *contentBound = true;

        if (!groupStageAttempted) {
            groupStageAttempted           = true;
            const bool provisionalOffer   = _session->role() == Origin::Initiator;
            stagedOfferGroups             = provisionalOffer ? _session->groupings() : _session->remoteGroupings();
            const auto stagedAnswerGroups = provisionalOffer ? stagedOfferGroups : _session->groupings();

            bool hasSharedOffer = false;
            for (const auto &group : std::as_const(stagedOfferGroups))
                hasSharedOffer |= group.semantics == QLatin1String("BUNDLE") && !group.contents.isEmpty();

            if (hasSharedOffer) {
                QList<GroupNegotiation::Member> members;
                for (auto it = _session->contentList().cbegin(); it != _session->contentList().cend(); ++it) {
                    auto app = it.value();
                    auto tr  = app ? app->transport() : QPointer<XMPP::Jingle::Transport>();
                    if (!app || !tr || !tr->pad())
                        continue;
                    members.append(GroupNegotiation::Member {
                        it.key(), tr->pad()->ns(), app->allowsSharedTransport() && tr->supportsSharedTransport(),
                        std::nullopt });
                }

                GroupNegotiation::Error error = GroupNegotiation::Error::None;
                auto plan = GroupNegotiation::initialPlan(members, stagedOfferGroups, stagedAnswerGroups, &error);
                if (!plan) {
                    groupStageFailed = true;
                } else {
                    auto staged = ConnectionGroupTransaction::stageBundled(*plan, registry, q->ns());
                    if (!staged) {
                        groupStageFailed = true;
                    } else {
                        stagedGroups = std::move(*staged);
                        for (const auto &association : plan->associations()) {
                            if (!association.bundled || association.members.isEmpty()
                                || association.transportNamespace != q->ns())
                                continue;
                            for (const auto &key : association.members) {
                                stagedContents.insert(key);
                                auto app = _session->content(key.first, key.second);
                                if (app) {
                                    watchGroupedContent(app, key);
                                }
                            }
                        }
                    }
                }
            }
        }

        // An Active content-add may provisionally extend an already-negotiated
        // BUNDLE. The new Transport prepares against the old IceConnection, but
        // ConnectionAssociationState membership is not published until the
        // content-accept answer commits the extension.
        if (stagedGroups && !stagedContents.contains(*content)) {
            const auto pendingMembers = q->pendingGroupMembersFor(*content);
            if (!pendingMembers.isEmpty()) {
                if (groupRequired)
                    *groupRequired = true; // failure must never allocate an independent fallback
                if (replacementGroups)
                    return nullptr;
                if (!extensionGroups) {
                    std::optional<ContentKey> anchor;
                    quint64                   associationId = 0;
                    bool                      valid         = true;
                    for (const auto &name : pendingMembers) {
                        if (name == content->first)
                            continue;
                        std::optional<ContentKey> key;
                        for (auto it = _session->contentList().cbegin(); it != _session->contentList().cend(); ++it) {
                            if (it.key().first != name || it.value()->state() >= State::Finishing)
                                continue;
                            if (key) {
                                valid = false;
                                break;
                            }
                            key = it.key();
                        }
                        if (!valid || !key || !stagedContents.contains(*key)) {
                            valid = false;
                            break;
                        }
                        const auto member = _session->content(key->first, key->second);
                        if (!member || contentOwners.value(*key).data() != member->transport().data()) {
                            valid = false; // an established member is changing its transport incarnation
                            break;
                        }
                        const auto memberAssociation = stagedGroups->associationIdFor(*key);
                        if (!memberAssociation || (associationId && memberAssociation != associationId)) {
                            valid = false;
                            break;
                        }
                        associationId = memberAssociation;
                        if (!anchor)
                            anchor = *key;
                    }

                    if (!valid || !anchor)
                        return nullptr;
                    auto extension = ConnectionGroupTransaction::stageMembershipExtension(
                        *stagedGroups, registry, *anchor, QList<ContentKey> { *content });
                    if (!extension || extension->associationIdFor(*content) != associationId)
                        return nullptr;
                    extensionGroups    = std::move(*extension);
                    extensionContent   = *content;
                    extensionTransport = transport;
                    QObject::connect(transport, &QObject::destroyed, q, [this, content = *content, transport]() {
                        if (!extensionContent || *extensionContent != content
                            || (extensionTransport && extensionTransport != transport))
                            return;
                        if (extensionGroups)
                            extensionGroups->rollbackExtension();
                        extensionGroups.reset();
                        extensionContent.reset();
                        extensionTransport.clear();
                        registry.prune();
                    });
                }

                if (!extensionContent || *extensionContent != *content || extensionTransport != transport
                    || !extensionGroups)
                    return nullptr;
                if (groupRequired)
                    *groupRequired = true;
                return extensionGroups->connectionFor(*content);
            }
        }

        const bool offeredAsShared
            = std::any_of(stagedOfferGroups.cbegin(), stagedOfferGroups.cend(), [content](const ContentGroup &group) {
                  return group.semantics == QLatin1String("BUNDLE") && !group.contents.isEmpty()
                      && group.contents.contains(content->first);
              });
        // Initiator-side staging is provisional until the peer answer arrives.
        // A responder already knows its local answer before accept()/prepare(),
        // so any refused member must stay on an independent association.
        const bool requiresShared
            = stagedContents.contains(*content) || (_session->role() == Origin::Initiator && offeredAsShared);
        if (groupRequired)
            *groupRequired = requiresShared;
        if (!requiresShared || groupStageFailed || !stagedGroups)
            return nullptr;

        const bool replacingEstablished
            = establishedContents.contains(*content) && contentOwners.value(*content) != transport;

        if (replacingEstablished) {
            const auto                  negotiatedGroups = _session->negotiatedGroupings();
            std::optional<ContentGroup> negotiatedBundle;
            for (const auto &group : negotiatedGroups) {
                if (group.semantics == QLatin1String("BUNDLE") && !group.contents.isEmpty()
                    && group.contents.contains(content->first)) {
                    if (negotiatedBundle)
                        return nullptr;
                    negotiatedBundle = group;
                }
            }
            if (!negotiatedBundle)
                return nullptr;

            if (!replacementGroups) {
                const auto oldAssociationId = stagedGroups->associationIdFor(*content);
                if (!oldAssociationId)
                    return nullptr;

                QList<GroupNegotiation::Member> members;
                QSet<ContentKey>                replacementKeys;
                for (const auto &name : negotiatedBundle->contents) {
                    std::optional<ContentKey> key;
                    Application              *app = nullptr;
                    for (auto it = _session->contentList().cbegin(); it != _session->contentList().cend(); ++it) {
                        if (it.key().first != name)
                            continue;
                        if (key)
                            return nullptr;
                        key = it.key();
                        app = it.value();
                    }
                    if (!key || !app || !stagedContents.contains(*key)
                        || stagedGroups->associationIdFor(*key) != oldAssociationId)
                        return nullptr;
                    auto current = app->transport();
                    if (!current || current->pad() != q || contentOwners.value(*key) == current.data())
                        return nullptr; // never split one live BUNDLE generation
                    members.append(GroupNegotiation::Member {
                        *key, current->pad()->ns(), app->allowsSharedTransport() && current->supportsSharedTransport(),
                        std::nullopt });
                    replacementKeys.insert(*key);
                }

                GroupNegotiation::Error error = GroupNegotiation::Error::None;
                auto plan = GroupNegotiation::initialPlan(members, QList<ContentGroup> { *negotiatedBundle },
                                                          QList<ContentGroup> { *negotiatedBundle }, &error);
                if (!plan)
                    return nullptr;
                auto replacement
                    = ConnectionGroupTransaction::stageBundledReplacement(*plan, registry, *stagedGroups, q->ns());
                if (!replacement)
                    return nullptr;

                replacementGroups   = std::move(*replacement);
                replacementContents = replacementKeys;
                for (const auto &key : std::as_const(replacementContents)) {
                    auto app = _session->content(key.first, key.second);
                    auto tr  = app ? qobject_cast<Transport *>(app->transport().data()) : nullptr;
                    if (!tr) {
                        replacementGroups.reset();
                        replacementContents.clear();
                        return nullptr;
                    }
                    replacementTransports.insert(key, tr);
                    QObject::connect(tr, &QObject::destroyed, q, [this, key, raw = tr]() {
                        if (replacementTransports.value(key) != raw)
                            return;
                        replacementGroups.reset();
                        replacementContents.clear();
                        replacementBound.clear();
                        replacementTransports.clear();
                        registry.prune();
                    });
                }
            }

            if (!replacementContents.contains(*content) || replacementTransports.value(*content) != transport)
                return nullptr;

            auto replacementConnection = replacementGroups->connectionFor(*content);
            if (!replacementConnection)
                return nullptr;
            replacementBound.insert(*content);

            if (replacementBound == replacementContents) {
                if (!replacementGroups->activateReplacement(registry)) {
                    replacementGroups.reset();
                    replacementContents.clear();
                    replacementBound.clear();
                    replacementTransports.clear();
                    return nullptr;
                }
                if (!replacementGroups->finalizeReplacement(registry)) {
                    replacementGroups->rollbackReplacement(registry);
                    replacementGroups.reset();
                    replacementContents.clear();
                    replacementBound.clear();
                    replacementTransports.clear();
                    return nullptr;
                }

                auto previousGroups = std::move(stagedGroups);
                replacementGroups->retainUnreplacedFrom(std::move(*previousGroups), replacementContents);
                stagedGroups = std::move(replacementGroups);
                replacementGroups.reset();

                for (const auto &key : std::as_const(replacementContents)) {
                    auto next     = replacementTransports.value(key);
                    auto previous = contentOwners.value(key);
                    if (previous && previous != next)
                        previous->releaseNetworkOwnership();
                    contentOwners.insert(key, next);
                    establishedContents.insert(key);
                    if (next) {
                        QObject::connect(next, &QObject::destroyed, q, [this, key, raw = next.data()]() {
                            if (contentOwners.value(key) == raw)
                                contentOwners.remove(key);
                            registry.prune();
                        });
                    }
                }

                replacementContents.clear();
                replacementBound.clear();
                replacementTransports.clear();
                previousGroups.reset();
                registry.prune();
            }
            return replacementConnection;
        }

        auto connection = stagedGroups->connectionFor(*content);
        if (!connection)
            return nullptr;

        auto previous = contentOwners.value(*content);
        if (previous && previous != transport)
            previous->releaseNetworkOwnership();
        contentOwners.insert(*content, transport);
        establishedContents.insert(*content);
        QObject::connect(transport, &QObject::destroyed, q, [this, content = *content, transport]() {
            if (contentOwners.value(content) == transport)
                contentOwners.remove(content);
            registry.prune();
        });
        return connection;
    }

    ConnectionMembership Pad::Private::takeUnacceptedSingletonMembership(Transport *transport)
    {
        if (!transport || !_session || _session->role() != Origin::Initiator || _session->state() != State::Active
            || !stagedGroups)
            return {};
        const auto content = contentForTransport(_session, transport);
        if (!content || !stagedContents.contains(*content))
            return {};
        for (const auto &group : _session->negotiatedGroupings()) {
            if (group.semantics == QLatin1String("BUNDLE") && group.contents.contains(content->first))
                return {};
        }
        // Only an initial one-member proposal can be refused without changing
        // the physical transport. Never unbundle an already accepted group.
        const bool singleton
            = std::any_of(stagedOfferGroups.cbegin(), stagedOfferGroups.cend(), [&content](const ContentGroup &group) {
                  return group.semantics == QLatin1String("BUNDLE") && group.contents == QStringList { content->first };
              });
        if (!singleton || contentOwners.value(*content) != transport)
            return {};
        auto membership = stagedGroups->takeMembership(*content);
        if (membership) {
            stagedContents.remove(*content);
            establishedContents.remove(*content);
        }
        return membership;
    }

    bool Pad::Private::groupedConnectionAccepted(Transport *transport) const
    {
        if (!transport || !_session || !stagedGroups)
            return true;
        const auto content = contentForTransport(_session, transport);
        if (content && !q->pendingGroupMembersFor(*content).isEmpty())
            return false;
        if (!content || !stagedContents.contains(*content))
            return true;

        // Once the Session is Active, only committed negotiated topology is
        // authoritative. This covers both initial members and later accepted
        // content-add extensions without reinterpreting pending local/remote
        // grouping proposals.
        if (_session->state() == State::Active) {
            for (const auto &group : _session->negotiatedGroupings()) {
                if (group.semantics == QLatin1String("BUNDLE") && !group.contents.isEmpty()
                    && group.contents.contains(content->first))
                    return true;
            }
            return false;
        }

        if (_session->role() == Origin::Responder)
            return true; // staged directly from the responder's actual local answer

        const auto &answer = _session->remoteGroupings();
        for (const auto &offered : stagedOfferGroups) {
            if (offered.semantics != QLatin1String("BUNDLE") || !offered.contents.contains(content->first)
                || offered.contents.isEmpty())
                continue;
            return std::any_of(answer.cbegin(), answer.cend(), [&offered](const ContentGroup &accepted) {
                return sameGroupMembers(offered, accepted);
            });
        }
        return false;
    }

    void Pad::Private::watchGroupedContent(Application *app, const ContentKey &content)
    {
        auto release = [this, content]() {
            if (replacementContents.contains(content)) {
                for (const auto &transport : std::as_const(replacementTransports)) {
                    if (transport)
                        transport->releaseNetworkOwnership();
                }
                replacementGroups.reset();
                replacementContents.clear();
                replacementBound.clear();
                replacementTransports.clear();
            }
            // A retained Transport is not an extra content membership. Detach
            // its runtime callbacks before releasing the application's strong share.
            if (auto owner = contentOwners.take(content))
                owner->releaseNetworkOwnership();
            if (stagedGroups) {
                auto pin = stagedGroups->pinConnection(content);
                stagedGroups->release(content);
                if (pin)
                    QTimer::singleShot(0, q, [pin = std::move(pin)]() { });
            }
            stagedContents.remove(content);
            establishedContents.remove(content);
            registry.prune();
        };
        QObject::connect(app, &Application::destroying, q, release);
        QObject::connect(app, &Application::stateChanged, q, [release](State state) {
            // Finishing still needs the physical association for transport
            // drain/retransmission while Jingle receipt signaling completes.
            if (state >= State::Finished)
                release();
        });
    }

    bool Pad::Private::commitGroupExtension(const ContentKey &content)
    {
        // Session calls this only for a negotiated pending extension. Missing
        // staging is therefore a transaction failure, not an idempotent success:
        // otherwise negotiatedGroups could publish membership that never joined
        // the physical association.
        if (!extensionContent || *extensionContent != content)
            return false;
        if (!extensionGroups || !stagedGroups || !extensionTransport || replacementGroups)
            return false;
        const auto app = _session->content(content.first, content.second);
        if (!app || app->transport().data() != extensionTransport.data()
            || extensionTransport->state() >= State::Finishing)
            return false;

        if (!extensionGroups->activateExtension(registry))
            return false;
        if (!extensionGroups->finalizeExtension(*stagedGroups, registry)) {
            extensionGroups->rollbackExtension();
            return false;
        }

        auto transport = extensionTransport;
        stagedContents.insert(content);
        contentOwners.insert(content, transport);
        establishedContents.insert(content);
        if (auto app = _session->content(content.first, content.second))
            watchGroupedContent(app, content);

        extensionGroups.reset();
        extensionContent.reset();
        extensionTransport.clear();
        registry.prune();
        return true;
    }

    void Pad::Private::rollbackGroupExtension(const ContentKey &content)
    {
        if (!extensionContent || *extensionContent != content)
            return;
        if (extensionTransport)
            extensionTransport->releaseNetworkOwnership();
        if (extensionGroups)
            extensionGroups->rollbackExtension();
        extensionGroups.reset();
        extensionContent.reset();
        extensionTransport.clear();
        registry.prune();
    }

    bool Pad::Private::shouldDeferGroupedNetwork(Transport *transport) const
    {
        if (!transport || !_session || _session->role() != Origin::Responder || localAcceptanceKnown)
            return false;
        const auto content = contentForTransport(_session, transport);
        if (!content)
            return false;
        return std::any_of(_session->remoteGroupings().cbegin(), _session->remoteGroupings().cend(),
                           [content](const ContentGroup &group) {
                               return group.semantics == QLatin1String("BUNDLE") && group.contents.size() > 1
                                   && group.contents.contains(content->first);
                           });
    }

    ConnectionMembership Pad::Private::membershipFor(Transport *transport, bool *contentBound)
    {
        if (contentBound)
            *contentBound = false;
        if (!transport || transport->pad() != q || !_session)
            return {};

        std::optional<ContentKey> content;
        for (auto it = _session->contentList().cbegin(); it != _session->contentList().cend(); ++it) {
            if (it.value() && it.value()->transport().data() == transport) {
                if (content)
                    return {}; // one Transport cannot own two logical contents
                content = it.key();
            }
        }
        if (!content)
            return {}; // compatibility path for direct low-level Transport users
        if (contentBound)
            *contentBound = true;
        if (stagedContents.contains(*content))
            return {};

        // A transport-replace is an ownership transition for this logical
        // content. The replaced Transport may survive in a selector backup, but
        // it must no longer retain the active association.
        auto previous = contentOwners.value(*content);
        if (previous && previous != transport)
            previous->releaseNetworkOwnership();
        contentOwners.remove(*content);
        registry.prune();

        auto membership = registry.create(*content);
        if (!membership)
            return {};

        contentOwners.insert(*content, transport);
        QObject::connect(transport, &QObject::destroyed, q, [this, content = *content, transport]() {
            if (contentOwners.value(content) == transport)
                contentOwners.remove(content);
            registry.prune();
        });
        return membership;
    }

    Session *Pad::session() const { return d->_session; }

    TransportManager *Pad::manager() const { return d->_manager; }

    TcpPortScope *Pad::discoScope() const { return d->_discoScope; }

    void Pad::onLocalAccepted() { d->localAcceptanceKnown = true; }

    bool Pad::commitGroupExtension(const ContentKey &content) { return d->commitGroupExtension(content); }

    void Pad::rollbackGroupExtension(const ContentKey &content) { d->rollbackGroupExtension(content); }

} // namespace Ice
} // namespace Jingle
} // namespace XMPP

#include "jingle-ice.moc"
