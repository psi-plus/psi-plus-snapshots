/*
 * jignle-s5b.cpp - Jingle SOCKS5 transport
 * Copyright (C) 2019  Sergey Ilinykh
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

#include "jingle-s5b.h"

#include "ice176.h"
#include "jingle-session.h"
#include "jingle.h"
#include "s5b.h"
#include "s5bwirehost.h"
#include "socks.h"
#include "xmpp/jid/jid.h"
#include "xmpp_client.h"
#include "xmpp_serverinfomanager.h"

#include <QElapsedTimer>
#include <QNetworkInterface>
#include <QTimer>
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
#include <QRandomGenerator>
#endif
#include <QPointer>

namespace XMPP { namespace Jingle { namespace S5B {
    const QString NS(QStringLiteral("urn:xmpp:jingle:transports:s5b:1"));
    constexpr int S5B_CONNECT_TIMEOUT_MS = 8000; // TCP + SOCKS5 handshake per candidate

    static QString makeKey(const QString &sid, const Jid &j1, const Jid &j2)
    {
        auto data = QString::fromLatin1(
            QCryptographicHash::hash((sid + j1.full() + j2.full()).toUtf8(), QCryptographicHash::Sha1).toHex());
        qDebug() << "Generated key from:" << sid << j1.full() << j2.full() << " = " << data;
        return data;
    }

    class Connection : public XMPP::Jingle::Connection {
        Q_OBJECT

        QList<QNetworkDatagram> datagrams;
        SocksClient            *client         = nullptr;
        Transport::Mode         mode           = Transport::Tcp;
        bool                    closing        = false;
        bool                    closeWasLocal  = false;
        bool                    closeSignalled = false;

    public:
        ~Connection() override
        {
            if (client) {
                client->disconnect(this);
                delete client;
                client = nullptr;
            }
        }

        void setSocksClient(SocksClient *client, Transport::Mode mode)
        {
            if (!client || !client->isOpen()) {
                qCritical("Failed to set closed SockClient connection %p", client);
                return;
            }

            this->client = client;
            this->mode   = mode;

            connect(client, &SocksClient::readyRead, this, &Connection::readyRead);
            connect(client, &SocksClient::bytesWritten, this, &Connection::bytesWritten);
            connect(client, &SocksClient::aboutToClose, this, &Connection::aboutToClose);
            connect(client, &SocksClient::connectionClosed, this, [this]() { handleSocksClosed(false); });
            connect(client, &SocksClient::delayedCloseFinished, this, [this]() { handleSocksClosed(true); });
            connect(client, &SocksClient::error, this, [this](int error) {
                setError(error);
                handleSocksClosed(false);
            });
            setOpenMode(client->openMode());
            emit connected();
        }

        TransportFeatures features() const override
        {
            return TransportFeature::Fast | TransportFeature::DataOriented | TransportFeature::StreamOriented
                | TransportFeature::Ordered | TransportFeature::Reliable;
        }

        bool hasPendingDatagrams() const override { return datagrams.size() > 0; }

        QNetworkDatagram readDatagram(qint64 maxSize = -1) override
        {
            Q_UNUSED(maxSize) // TODO or not?
            auto datagram = datagrams.size() ? datagrams.takeFirst() : QNetworkDatagram();
            if (closing && !bytesAvailable() && datagrams.isEmpty())
                finishSocksClose();
            return datagram;
        }

        qint64 bytesAvailable() const override
        {
            if (client)
                return client->bytesAvailable();
            else
                return 0;
        }

        qint64 bytesToWrite() const override { return client ? client->bytesToWrite() : 0; }

        void close() override
        {
            if (closeSignalled)
                return;
            if (!client) {
                closeWasLocal  = true;
                closeSignalled = true;
                XMPP::Jingle::Connection::close();
                emit delayedCloseFinished();
                return;
            }
            if (closing)
                return;

            closing             = true;
            closeWasLocal       = true;
            auto *closingClient = client;
            closingClient->close();
            if (client != closingClient)
                return; // close completed synchronously
            setOpenMode(closingClient->openMode());
            if (!closingClient->isOpen() && !bytesAvailable() && datagrams.isEmpty())
                finishSocksClose();
        }

    protected:
        qint64 writeData(const char *data, qint64 maxSize) override
        {
            if (mode == Transport::Tcp && client)
                return client->write(data, maxSize);
            return -1;
        }

        qint64 readDataInternal(char *data, qint64 maxSize) override
        {
            if (!client)
                return -1;
            const auto ret = client->read(data, maxSize);
            if (closing && !bytesAvailable() && datagrams.isEmpty())
                finishSocksClose();
            return ret;
        }

    private:
        void handleSocksClosed(bool local)
        {
            if (!client || closeSignalled)
                return;
            closing       = true;
            closeWasLocal = closeWasLocal || local;
            setOpenMode((client->bytesAvailable() || !datagrams.isEmpty()) ? QIODevice::ReadOnly : QIODevice::NotOpen);
            if (!bytesAvailable() && datagrams.isEmpty())
                finishSocksClose();
        }

        void finishSocksClose()
        {
            if (closeSignalled)
                return;
            closeSignalled = true;
            auto *finished = client;
            client         = nullptr;
            if (finished) {
                finished->disconnect(this);
                finished->deleteLater();
            }
            XMPP::Jingle::Connection::close();
            if (closeWasLocal)
                emit delayedCloseFinished();
            else
                emit connectionClosed();
        }

        friend class Transport;
        void enqueueIncomingUDP(const QByteArray &data)
        {
            datagrams.append(QNetworkDatagram { data });
            emit readyRead();
        }
    };

    class V6LinkLocalSocksConnector : public QObject {
        Q_OBJECT

        QMap<QString, SocksClient *> clients;
        SocksClient                 *client = nullptr;

    public:
        using QObject::QObject;

        void connectToHost(const QHostAddress &proxyHost, int proxyPort, const QString &host, bool udpMode)
        {
            auto const interfaces = QNetworkInterface::allInterfaces();
            for (const QNetworkInterface &ni : interfaces) {
                if (!(ni.flags() & (QNetworkInterface::IsUp | QNetworkInterface::IsRunning))) {
                    continue;
                }
                if (ni.flags() & QNetworkInterface::IsLoopBack) {
                    continue;
                }
                QList<QNetworkAddressEntry> entries = ni.addressEntries();
                for (const QNetworkAddressEntry &na : std::as_const(entries)) {
                    QHostAddress ha = na.ip();
                    if (ha.protocol() == QAbstractSocket::IPv6Protocol &&
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
                        ha.isLinkLocal()
#else
                        XMPP::Ice176::isIPv6LinkLocalAddress(ha)
#endif
                            ) // && proxyHost.isInSubnet(ha, na.prefixLength())
                    {
                        auto client = new SocksClient(this);
                        clients.insert(ni.name(), client);
                        break;
                    }
                }
            }

            if (!clients.size()) {
                emit ready();
                return;
            }

            QHostAddress ph(proxyHost);
            for (auto it = clients.begin(); it != clients.end(); ++it) {
                QString      name   = it.key();
                SocksClient *client = it.value();
                // A link-local address may require probing many interfaces. Each
                // attempt must be bounded independently of the OS TCP timeout.
                auto timeout = new QTimer(client);
                timeout->setSingleShot(true);
                timeout->setInterval(S5B_CONNECT_TIMEOUT_MS);
                connect(client, &SocksClient::connected, this, [this, name, client, timeout]() {
                    timeout->stop();
                    this->client = client;
                    clients.remove(name);
                    qDeleteAll(clients);
                    emit ready();
                });
                connect(
                    client, &SocksClient::error, this,
                    [this, name, client, timeout](int error) {
                        Q_UNUSED(error)
                        timeout->stop();
                        clients.remove(name);
                        client->deleteLater();
                        if (clients.isEmpty()) {
                            emit ready();
                        }
                    },
                    Qt::QueuedConnection);
                connect(timeout, &QTimer::timeout, this, [this, name, client]() {
                    if (clients.value(name) != client)
                        return;
                    qDebug() << "S5B IPv6 link-local connect timeout on interface" << name;
                    clients.remove(name);
                    client->disconnect(this);
                    client->deleteLater();
                    if (clients.isEmpty())
                        emit ready();
                });
                timeout->start();
                ph.setScopeId(name);
                client->connectToHost(ph.toString(), proxyPort, host, 0, udpMode);
            }
        }

        SocksClient *takeClient()
        {
            auto c = client;
            if (c) {
                c->setParent(nullptr);
                client = nullptr;
            }
            return c;
        }

    signals:
        void ready();
    };

    class Candidate::Private : public QObject, public QSharedData {
        Q_OBJECT
    public:
        ~Private()
        {
            if (server && transport) {
                server->unregisterKey(transport->directAddr());
            }
            delete socksClient;
        }

        QPointer<Transport> transport;
        QString             cid;
        QString             host;
        Jid                 jid;
        quint16             port     = 0;
        quint32             priority = 0;
        Candidate::Type     type     = Candidate::Direct;
        Candidate::State    state    = Candidate::New;

        QSharedPointer<S5BServer> server;
        SocksClient              *socksClient = nullptr;

        QString toString() const
        {
            QString extra;
            if (type == Tunnel || type == Assisted || type == Direct) {
                extra = QString("host=%1:%2").arg(host, QString::number(port));
            } else if (type == Proxy) {
                extra = QString("proxy=%1 host=%2:%3").arg(jid.full(), host, QString::number(port));
            }
            return QString("Cadidate(type=%1 cid=%2 state=%3 %4)")
                .arg(typeText(type), cid, Candidate::stateText(state), extra);
        }

        void connectToHost(const QString &key, State successState, QObject *callbackContext,
                           std::function<void(bool)> callback, bool isUdp)
        {
            QHostAddress ha(host);
            if (!ha.isNull() && ha.protocol() == QAbstractSocket::IPv6Protocol && ha.scopeId().isEmpty() &&
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
                ha.isLinkLocal()
#else
                XMPP::Ice176::isIPv6LinkLocalAddress(ha)
#endif
            ) {
                qDebug() << "connect to " << toString() << "with key=" << key << "using V6LinkLocalSocksConnector";
                // we have link local address without scope. We have to enumerate all possible scopes.
                auto v6llConnector = new V6LinkLocalSocksConnector(this);
                connect(v6llConnector, &V6LinkLocalSocksConnector::ready, callbackContext,
                        [this, v6llConnector, callback, successState]() {
                            socksClient = v6llConnector->takeClient();
                            delete v6llConnector;
                            if (state == Candidate::Discarded) {
                                return;
                            }

                            if (socksClient) {
                                state = successState;
                                qDebug() << "connected: " << toString() << "socks client (ipv6)" << socksClient;
                                callback(true);
                                return;
                            }
                            state = Candidate::Discarded;
                            qDebug() << "failed to connect: " << toString() << "no socks client (ipv6)";
                            callback(false);
                        });
                v6llConnector->connectToHost(ha, port, key, isUdp);
            } else {
                auto client = socksClient = new SocksClient;
                qDebug() << "connect to " << toString() << "with key=" << key << " and socks client" << socksClient;
                auto timeout = new QTimer(client);
                timeout->setSingleShot(true);
                timeout->setInterval(S5B_CONNECT_TIMEOUT_MS);
                connect(timeout, &QTimer::timeout, callbackContext, [this, client, callback]() {
                    if (socksClient != client || state == Candidate::Discarded)
                        return;
                    qDebug() << "S5B connect timed out after" << S5B_CONNECT_TIMEOUT_MS << "ms:" << toString();
                    state       = Candidate::Discarded;
                    socksClient = nullptr;
                    client->disconnect();
                    client->deleteLater();
                    callback(false);
                });
                connect(client, &SocksClient::connected, callbackContext, [this, timeout, callback, successState]() {
                    timeout->stop();
                    if (state == Candidate::Discarded) {
                        return;
                    }
                    state = successState;
                    qDebug() << "connected: " << toString() << "socks client" << socksClient;
                    callback(true);
                });
                connect(client, &SocksClient::error, callbackContext, [this, timeout, callback](int error) {
                    timeout->stop();
                    if (state == Candidate::Discarded) {
                        return;
                    }
                    state = Candidate::Discarded;
                    qDebug() << "failed to connect: " << toString() << "socks client" << socksClient << "error"
                             << error;
                    callback(false);
                });
                timeout->start();
                client->connectToHost(host, port, key, 0, isUdp);
            }
        }

        void setupIncomingSocksClient()
        {
            connect(socksClient, &SocksClient::error, this, [this](int error) {
                Q_UNUSED(error)
                state = Candidate::Discarded;
            });
        }
    };

    Candidate::Candidate() { }

    Candidate::Candidate(Transport *transport, const QDomElement &el)
    {
        bool    ok;
        QString host(el.attribute(QStringLiteral("host")));
        Jid     jid(el.attribute(QStringLiteral("jid")));
        auto    portStr = el.attribute(QStringLiteral("port"));
        quint16 port    = 0;
        if (!portStr.isEmpty()) {
            port = portStr.toUShort(&ok);
            if (!ok) {
                return; // make the whole candidate invalid
            }
        }
        auto priorityStr = el.attribute(QStringLiteral("priority"));
        if (priorityStr.isEmpty()) {
            return;
        }
        quint32 priority = priorityStr.toUInt(&ok);
        if (!ok) {
            return; // make the whole candidate invalid
        }
        QString cid = el.attribute(QStringLiteral("cid"));
        if (cid.isEmpty()) {
            return;
        }

        QString ct = el.attribute(QStringLiteral("type"));
        if (ct.isEmpty()) {
            ct = QStringLiteral("direct");
        }
        static QMap<QString, Type> types { { QStringLiteral("assisted"), Assisted },
                                           { QStringLiteral("direct"), Direct },
                                           { QStringLiteral("proxy"), Proxy },
                                           { QStringLiteral("tunnel"), Tunnel } };
        auto                       candidateType = types.value(ct);
        if (ct.isEmpty() || candidateType == None) {
            return;
        }

        if ((candidateType == Proxy && !jid.isValid()) || (candidateType != Proxy && (host.isEmpty() || !port))) {
            return;
        }

        auto d       = new Private;
        d->transport = transport;
        d->cid       = cid;
        d->host      = host;
        d->jid       = jid;
        d->port      = port;
        d->priority  = priority;
        d->type      = candidateType;
        d->state     = New;
        this->d      = d;
    }

    Candidate::Candidate(const Candidate &other) : d(other.d) { }

    Candidate::Candidate(Transport *transport, const Jid &proxy, const QString &cid, quint16 localPreference) :
        d(new Private)
    {
        d->transport = transport;
        d->cid       = cid;
        d->jid       = proxy;
        d->priority  = (ProxyPreference << 16) + localPreference;
        d->type      = Proxy;
        d->state     = Probing; // it's probing because it's a local side proxy and host and port are unknown
    }

    Candidate::Candidate(Transport *transport, const TcpPortServer::Ptr &server, const QString &cid,
                         quint16 localPreference) : d(new Private)
    {
        Type type = None;
        switch (server->portType()) {
        case TcpPortServer::Direct:
            type = Candidate::Direct;
            break;
        case TcpPortServer::NatAssited:
            type = Candidate::Assisted;
            break;
        case TcpPortServer::Tunneled:
            type = Candidate::Tunnel;
            break;
        case TcpPortServer::NoType:
            break;
        }

        if (type == None) {
            d.reset();
            return;
        }

        d->transport = transport;
        d->server    = server.staticCast<S5BServer>();
        d->cid       = cid;
        d->host      = server->publishHost();
        d->port      = server->publishPort();
        d->type      = type;
        static const quint32 priorities[]
            = { 0, ProxyPreference, TunnelPreference, AssistedPreference, DirectPreference };
        if (type >= Type(0) && type <= Direct) {
            d->priority = (priorities[type] << 16) + localPreference;
        } else {
            d->priority = 0;
        }

        d->state = New;
    }

    Candidate::~Candidate() { }

    Candidate::Type Candidate::type() const { return d->type; }

    const char *Candidate::typeText(Candidate::Type t)
    {
        switch (t) {
        case None:
            return "Unibitialized";
        case Proxy:
            return "Proxy";
        case Tunnel:
            return "Tunnel";
        case Assisted:
            return "Assisted";
        case Direct:
            return "Direct";
        }
        return "Unknown";
    }

    QString Candidate::cid() const { return d->cid; }

    Jid Candidate::jid() const { return d->jid; }

    QString Candidate::host() const { return d->host; }

    void Candidate::setHost(const QString &host) { d->host = host; }

    quint16 Candidate::port() const { return d->port; }

    void Candidate::setPort(quint16 port) { d->port = port; }

    quint16 Candidate::localPort() const { return quint16(d->server ? d->server->serverPort() : 0); }

    QHostAddress Candidate::localAddress() const { return d->server ? d->server->serverAddress() : QHostAddress(); }

    Candidate::State Candidate::state() const { return d->state; }

    void Candidate::setState(Candidate::State s)
    {
        // don't close sockets here since pending events may change state machine or remote side and closed socket
        // may break it
        d->state = s;
    }

    const char *Candidate::stateText(Candidate::State s)
    {
        switch (s) {
        case New:
            return "New";
        case Probing:
            return "Probing";
        case Pending:
            return "Pending";
        case Unacked:
            return "Unacked";
        case Accepted:
            return "Accepted";
        case Activating:
            return "Activating";
        case Active:
            return "Active";
        case Discarded:
            return "Discarded";
        }
        return nullptr;
    }

    quint32 Candidate::priority() const { return d->priority; }

    QDomElement Candidate::toXml(QDomDocument *doc) const
    {
        auto e = doc->createElement(QStringLiteral("candidate"));
        e.setAttribute(QStringLiteral("cid"), d->cid);
        if (d->type == Proxy) {
            e.setAttribute(QStringLiteral("jid"), d->jid.full());
        }
        if (!d->host.isEmpty() && d->port) {
            e.setAttribute(QStringLiteral("host"), s5bWireHost(d->host));
            e.setAttribute(QStringLiteral("port"), d->port);
        }
        e.setAttribute(QStringLiteral("priority"), d->priority);

        static const char *types[] = { "proxy", "tunnel", "assisted" }; // same order as in enum
        if (d->type && d->type < Direct) {
            e.setAttribute(QStringLiteral("type"), QLatin1String(types[d->type - 1]));
        }
        return e;
    }

    QString Candidate::toString() const
    {
        if (d) {
            return d->toString();
        } else
            return QString("Candidate(null)");
    }

    // connect to the host and sets successState on success or discards the cadidate.
    // If the candidate was discarded before the connection is finished, then the passed callback won't be called.
    void Candidate::connectToHost(const QString &key, State successState, QObject *callbackContext,
                                  std::function<void(bool)> callback, bool isUdp)
    {
        d->connectToHost(key, successState, callbackContext, callback, isUdp);
    }

    bool Candidate::incomingConnection(SocksClient *sc)
    {
        qDebug() << "incoming connection on" << d->cid << "candidate with socks client" << sc;
        if (d->socksClient) {
            return false;
        }
        d->socksClient = sc;
        d->setupIncomingSocksClient();
        return true;
    }

    SocksClient *Candidate::takeSocksClient()
    {
        qDebug() << "taking socks client" << d->socksClient << "from " << d->cid << "candidate";
        if (!d->socksClient) {
            return nullptr;
        }
        auto c         = d->socksClient;
        d->socksClient = nullptr;
        d->disconnect(c);
        return c;
    }

    void Candidate::deleteSocksClient()
    {
        if (d->socksClient) {
            qDebug("deleting socks client %p", d->socksClient);
            d->socksClient->disconnect();
            delete d->socksClient;
            d->socksClient = nullptr;
        }
    }

    TcpPortServer::Ptr Candidate::server() const { return d->server.staticCast<TcpPortServer>(); }

    bool Candidate::isConnected() const { return d->socksClient != nullptr; }

    bool Candidate::operator==(const Candidate &other) const { return d.data() == other.d.data(); }

    class PreparedS5bUpdate final : public XMPP::Jingle::Transport::PreparedUpdate {
    public:
        enum class Kind { Candidates, CandidateUsed, CandidateError, Activated, ProxyError, HandledNoop, Empty };

        Kind             kind = Kind::Empty;
        QList<Candidate> candidates;
        QString          cid;
        Candidate::State expectedCandidateState = Candidate::New;
        Candidate        expectedProxy;

        bool    hasBlockSize = false;
        size_t  blockSize    = 0;
        bool    setSid       = false;
        QString sid;
        bool    setDstaddr = false;
        QString dstaddr;
        bool    newIncoming = false;
    };

    // ------------------------------------------------------------------
    // Transport::Private
    // ------------------------------------------------------------------
    class Transport::Private {
    public:
        enum PendingActions { NewCandidate = 1, CandidateUsed = 2, CandidateError = 4, Activated = 8, ProxyError = 16 };

        QPointer<Manager>            manager;
        Transport                   *q                            = nullptr;
        bool                         p2pAllowed                   = true;
        bool                         offerSent                    = false;
        bool                         waitingAck                   = true;
        bool                         aborted                      = false;
        bool                         remoteReportedCandidateError = false;
        bool                         localReportedCandidateError  = false;
        bool                         proxyDiscoveryInProgress     = false; // if we have valid proxy requests
        quint16                      pendingActions               = 0;
        int                          proxiesInDiscoCount          = 0;
        QStringList                  localCandidatesTrack;
        std::map<QString, Candidate> localCandidates; // cid to candidate mapping
        std::map<QString, Candidate> remoteCandidates;
        Candidate localUsedCandidate;  // we received "candidate-used" for this candidate from localCandidates list
        Candidate remoteUsedCandidate; // we sent "candidate-used" for this candidate from remoteCandidates list
        QString   dstaddr;  // an address for xmpp proxy as it comes from remote. each side calculates it like sha1(sid
                            // + local jid + remote jid)
        QString directAddr; // like dstaddr but for direct connection. Basically it's sha1(sid + initiator jid +
                            // responder jid)
        QString            sid;
        Transport::Mode    mode = Transport::Tcp;
        QTimer             probingTimer;
        QTimer             negotiationFinishTimer;
        QElapsedTimer      lastConnectionStart;
        size_t             blockSize = 8192;
        TcpPortDiscoverer *disco     = nullptr;

        QSharedPointer<Connection> connection;

        // udp stuff
        bool         udpInitialized;
        quint16      udpPort;
        QHostAddress udpAddress;

        Private() : connection(QSharedPointer<Connection>::create()) { }

        inline Jid remoteJid() const { return q->_pad->session()->peer(); }

        QString generateCid() const
        {
            QString cid;
            do {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
                cid = QString("%1").arg(QRandomGenerator::global()->generate() & 0xffff, 4, 16, QChar('0'));
#else
                cid = QString("%1").arg(qrand() & 0xffff, 4, 16, QChar('0'));
#endif
            } while (localCandidates.count(cid) || remoteCandidates.count(cid));
            return cid;
        }

        bool isDup(const Candidate &c) const
        {
            for (auto const &[_, rc] : remoteCandidates) {
                if (c.host() == rc.host() && c.port() == rc.port()) {
                    return true;
                }
            }
            return false;
        }

        // queries proxy's host/port and sends the candidate to remote
        void queryS5BProxy(const Jid &j, const QString &cid)
        {
            qDebug() << "S5B proxy disco#info for" << j.full();
            proxiesInDiscoCount++;
            auto query = new JT_S5B(q->_pad->session()->manager()->client()->rootTask());
            connect(query, &JT_S5B::finished, q, [this, query, cid, j]() {
                if (!proxyDiscoveryInProgress) {
                    return;
                }
                bool candidateUpdated = false;
                auto it               = localCandidates.find(cid);
                if (it != localCandidates.end() && it->second.state() == Candidate::Probing) {
                    auto &c  = it->second;
                    auto  sh = query->proxyInfo();
                    qDebug() << "S5B proxy streamhost result" << j.full() << "success" << query->success() << "host"
                             << sh.host() << "port" << sh.port();
                    if (query->success() && !sh.host().isEmpty() && sh.port()) {
                        // it can be discarded by this moment (e.g. got success on a higher priority
                        // candidate). so we have to check.
                        c.setHost(sh.host());
                        c.setPort(quint16(sh.port()));
                        c.setState(Candidate::New);
                        candidateUpdated = true;
                        pendingActions |= Private::NewCandidate;
                    } else {
                        c.setState(Candidate::Discarded);
                    }
                }
                proxiesInDiscoCount--;
                if (!proxiesInDiscoCount) {
                    proxyDiscoveryInProgress = false;
                }
                if (candidateUpdated) {
                    emit q->updated();
                } else if (!proxiesInDiscoCount) {
                    // it's possible it was our last hope and probaby we have to send candidate-error now.
                    checkAndFinishNegotiation();
                }
            });
            query->requestProxyInfo(j);
            query->go(true);
        }

        void discoS5BProxy()
        {
            auto m                   = static_cast<Manager *>(q->_pad->manager());
            Jid  proxy               = m->userProxy();
            proxyDiscoveryInProgress = true;
            qDebug() << "S5B proxy discovery started on account server"
                     << q->_pad->session()->manager()->client()->jid().domain()
                     << "(parallel to local TCP port discovery), configured proxy:" << proxy.full();
            if (proxy.isValid()) {
                Candidate c(q, proxy, generateCid());
                if (!isDup(c)) {
                    qDebug("new local candidate: %s", qPrintable(c.toString()));
                    localCandidates.emplace(c.cid(), c);
                    queryS5BProxy(c.jid(), c.cid());
                }
            }

            QList<QSet<QString>> featureOptions = { { "http://jabber.org/protocol/bytestreams" } };
            auto                 query = q->_pad->session()->manager()->client()->serverInfoManager()->queryServiceInfo(
                QStringLiteral("proxy"), QStringLiteral("bytestreams"), featureOptions,
                QRegularExpression("proxy.*|socks.*|stream.*|s5b.*"), ServiceInfoQuery::CheckAllOnNoMatch);
            q->connect(query, &ServiceInfoQuery::finished, q, [this](const QList<DiscoItem> &items) {
                qDebug() << "S5B proxy service discovery finished; matching services:" << items.size();
                if (!proxyDiscoveryInProgress) { // check if new results are ever/still expected
                    // seems like we have successful connection via higher priority channel. so nobody cares
                    // about proxy
                    return;
                }
                auto m         = static_cast<Manager *>(q->_pad->manager());
                Jid  userProxy = m->userProxy();

                bool userProxyFound = !userProxy.isValid();
                for (const auto &i : items) {
                    quint16 localPref = 0;
                    if (!userProxyFound && i.jid() == userProxy) {
                        localPref      = 1;
                        userProxyFound = true;
                        continue;
                    }
                    Candidate c(q, i.jid(), generateCid(), localPref);
                    localCandidates.emplace(c.cid(), c);
                    qDebug("new local candidate: %s", qPrintable(c.toString()));
                    queryS5BProxy(i.jid(), c.cid());
                }
                if (!userProxyFound) {
                    Candidate c(q, userProxy, generateCid(), 1);
                    localCandidates.emplace(c.cid(), c);
                    qDebug("new local candidate: %s", qPrintable(c.toString()));
                    queryS5BProxy(userProxy, c.cid());
                } else if (items.count() == 0) {
                    // seems like we don't have any proxy
                    proxyDiscoveryInProgress = false;
                    checkAndFinishNegotiation();
                }
            });
        }

        void tryConnectToRemoteCandidate()
        {
            if (q->_state < State::Accepted || q->_state >= State::Finishing) {
                return; // will come back later
            }
            quint64          maxProbingPrio = 0;
            quint64          maxNewPrio     = 0;
            Candidate        maxProbing;
            QList<Candidate> maxNew; // keeps highest (same) priority New candidates

            /*
             We have to find highest-priority already connecting candidate and highest-priority new candidate.
             If already-connecting is not found then start connecting to new if it's found.
             If both already-connecting and new are found then
                if new candidate has higher priority or the same priority then start connecting
                else ensure the new candidate starts connecting in 200ms after previous connection attempt
                     (if it's in future then reschedule this call for future)
             In all the other cases just return and wait for events.
            */

            qDebug("tryConnectToRemoteCandidate()");
            for (auto &[cid, c] : remoteCandidates) {
                if (c.state() == Candidate::New) {
                    if (c.priority() > maxNewPrio) {
                        maxNew = QList<Candidate>();
                        maxNew.append(c);
                        maxNewPrio = c.priority();
                    } else if (c.priority() == maxNewPrio) {
                        maxNew.append(c);
                    }
                }
                if (c.state() == Candidate::Probing && c.priority() > maxProbingPrio) {
                    maxProbing     = c;
                    maxProbingPrio = c.priority();
                }
            }
            if (maxNew.isEmpty()) {
                qDebug("  tryConnectToRemoteCandidate() no maxNew candidates");
                return; // nowhere to connect
            }

            // check if we have to hang on for a little if a higher priority candidate is Probing
            if (maxProbing) {
                if (maxNewPrio < maxProbing.priority()) {
                    if (probingTimer.isActive()) {
                        qDebug("  tryConnectToRemoteCandidate() timer is already active. let's wait");
                        return; // we will come back here soon
                    }
                    qint64 msToFuture = 200 - lastConnectionStart.elapsed();
                    if (msToFuture > 0) { // seems like we have to rescheduler for future
                        probingTimer.start(int(msToFuture));
                        qDebug("  tryConnectToRemoteCandidate() too early. timer started. let's wait");
                        return;
                    }
                }
            }
            probingTimer.start(200); // for the next candidate if any

            // now we have to connect to maxNew candidates
            for (auto &mnc : maxNew) {
                lastConnectionStart.start();
                QString key = mnc.type() == Candidate::Proxy ? dstaddr : directAddr;
                mnc.setState(Candidate::Probing);
                mnc.connectToHost(
                    key, Candidate::Pending, q,
                    [this, mnc](bool success) {
                        // candidate's status had to be changed by connectToHost, so we don't set it again
                        if (success) {
                            // let's reject candidates which are meaningless to try
                            bool hasUnckeckedNew = false;
                            for (auto &[cid, c] : remoteCandidates) {
                                if (c.state() == Candidate::New) {
                                    if (c.priority() <= mnc.priority()) {
                                        c.setState(Candidate::Discarded);
                                    } else {
                                        hasUnckeckedNew = true;
                                    }
                                }
                            }
                            if (!hasUnckeckedNew) {
                                pendingActions &= ~Private::NewCandidate; // just if we had it for example after
                                                                          // proxy discovery
                            }
                            setLocalProbingMinimalPreference(mnc.priority() >> 16);
                            updateMinimalPriorityOnConnected();
                        }
                        checkAndFinishNegotiation();
                    },
                    mode == Transport::Udp);
            }
        }

        /**
         * @brief limitTcpDiscoByMinimalPreference take upper part of candidate preference (type preference)
         *        and drops lower priority pending local servers disco
         * @param preference
         */
        void setLocalProbingMinimalPreference(quint32 preference)
        {
            if (proxyDiscoveryInProgress && preference > Candidate::ProxyPreference) {
                proxyDiscoveryInProgress = false; // doesn't make sense anymore
            }

            // and now local ports discoverer..
            if (!disco) {
                return;
            }
            TcpPortServer::PortTypes types = TcpPortServer::NoType;
            if (p2pAllowed) {
                types |= TcpPortServer::Direct;
                if (preference >= Candidate::AssistedPreference) {
                    types |= TcpPortServer::NatAssited;
                }
                if (preference >= Candidate::TunnelPreference) {
                    types |= TcpPortServer::Tunneled;
                }
            }
            disco->setTypeMask(types);
            if (disco->isDepleted()) {
                delete disco;
                disco = nullptr;
            }
        }

        bool hasUnaknowledgedLocalCandidates() const
        {
            // now ensure all local were sent to remote and no hope left
            if (proxyDiscoveryInProgress) {
                qDebug("S5B negotiation waiting for proxy discovery (%d proxy info requests)", proxiesInDiscoCount);
                return true;
            }
            if (disco && !disco->isDepleted()) {
                qDebug("S5B negotiation waiting for local TCP port discovery");
                return true;
            }

            // now local candidates
            for (const auto &[_, c] : localCandidates) {
                auto s = c.state();
                if (s == Candidate::Probing || s == Candidate::New || s == Candidate::Unacked) {
                    qDebug("still has: a local candidte cid=%s in %s state", qPrintable(c.cid()),
                           qPrintable(c.stateText(s)));
                    return true;
                }
            }

            return false;
        }

        Candidate preferredUsedCandidate() const
        {
            if (localUsedCandidate) {
                if (remoteUsedCandidate) {
                    if (localUsedCandidate.priority() == remoteUsedCandidate.priority()) {
                        if (q->_pad->session()->role() == Origin::Initiator) {
                            qDebug("Both sides have condidate-used with same priority. Our(inititator) selection is "
                                   "preferred");
                            return remoteUsedCandidate;
                        }
                        qDebug("Both sides have condidate-used with same priority. Remote(initiator) selection is "
                               "preferred");
                        return localUsedCandidate;
                    }
                    return localUsedCandidate.priority() > remoteUsedCandidate.priority() ? localUsedCandidate
                                                                                          : remoteUsedCandidate;
                }
                return localUsedCandidate;
            }
            return remoteUsedCandidate;
        }

        void retireProxyNegotiation()
        {
            q->_state = State::Finishing;
            probingTimer.stop();
            negotiationFinishTimer.stop();
            pendingActions           = 0;
            proxyDiscoveryInProgress = false;
            for (auto &[_, candidate] : localCandidates)
                candidate.setState(Candidate::Discarded);
            for (auto &[_, candidate] : remoteCandidates)
                candidate.setState(Candidate::Discarded);
            if (localUsedCandidate)
                localUsedCandidate.setState(Candidate::Discarded);
            if (remoteUsedCandidate)
                remoteUsedCandidate.setState(Candidate::Discarded);
            delete disco;
            disco = nullptr;
        }

        // We come here when both sides reported either candidate-used or candidate-error
        void onBothSidesFinished()
        {
            // so remote seems to be finished too.
            // tell application about it and it has to change its state immediatelly
            auto c          = preferredUsedCandidate();
            bool bothErrors = localReportedCandidateError && remoteReportedCandidateError;
            if (!bothErrors && c) {
                if (c.state() != Candidate::Active) {
                    if (c.type() == Candidate::Proxy) { // local proxy
                        // If it's proxy, first it has to be activated
                        if (c == localUsedCandidate) {
                            if (c.state() == Candidate::Activating) {
                                qDebug("The proxy cid=%s is still activating", qPrintable(c.cid()));
                                return;
                            }
                            // it's our side who offered proxy. so we have to connect to it and activate
                            auto key = makeKey(sid, q->_pad->session()->manager()->client()->jid(),
                                               q->_pad->session()->peer());

                            qDebug("Connect to proxy offered by local side (cid=%s) and activate it",
                                   qPrintable(c.cid()));
                            c.setState(Candidate::Activating);
                            c.connectToHost(
                                key, Candidate::Activating, q,
                                [this, c](bool success) {
                                    if (!success) {
                                        pendingActions |= Private::ProxyError;
                                        emit q->updated();
                                        return;
                                    }

                                    auto query = new JT_S5B(q->_pad->session()->manager()->client()->rootTask());
                                    connect(query, &JT_S5B::finished, q, [this, c, query]() {
                                        if (c.state() != Candidate::Activating) {
                                            qDebug("Proxy candidate cid=%s was changed state while we were "
                                                   "trying "
                                                   "to activate(activate) it. Ignore the result",
                                                   qPrintable(c.cid()));
                                            return;
                                        }
                                        if (!query->success()) {
                                            pendingActions |= Private::ProxyError;
                                            emit q->updated();
                                            return;
                                        }
                                        pendingActions |= Private::Activated;
                                        localUsedCandidate.setState(Candidate::Active);
                                        emit q->updated();
                                        handleConnected(localUsedCandidate);
                                    });
                                    query->requestActivation(localUsedCandidate.jid(), sid, q->_pad->session()->peer());
                                    query->go(true);
                                },
                                mode == Transport::Udp);
                        } // else so it's remote proxy. let's just wait for <activated> from remote
                    } else {
                        c.setState(Candidate::Active);
                    }
                }
                if (c.state() == Candidate::Active) {
                    handleConnected(c);
                } else
                    qDebug("checkAndFinishNegotiation not finished: preferred is not Active");
            } else { // both sides reported candidate error
                q->onFinish(Reason::Condition::ConnectivityError, QLatin1String("both sides reported candidate error"));
            }
        }

        void sendCandidateUsedOrError()
        {
            qDebug("checkAndFinishNegotiation not finished: trying to send condidate-used/error if any");
            // if we are here then neither candidate-used nor candidate-error was sent to remote,
            // but we can send it now.
            // first let's check if we can send candidate-used
            bool    allRemoteDiscarded          = true;
            bool    hasConnectedRemoteCandidate = false;
            QString states;
            for (const auto &[_, c] : remoteCandidates) {
                auto s = c.state();
                states += QString("\n%1").arg(c.toString());
                if (s != Candidate::Discarded) {
                    allRemoteDiscarded = false;
                }
                if (s == Candidate::Pending) { // connected but not yet sent
                    hasConnectedRemoteCandidate = true;
                }
            }
            qDebug().noquote() << "Candidates dump:" << states;

            // if we have connection to remote candidate it's time to send it
            if (hasConnectedRemoteCandidate) {
                pendingActions |= Private::CandidateUsed;
                qDebug("sendCandidateUsedOrError: sending used");
                emit q->updated();
                return;
            }

            if (allRemoteDiscarded) {
                pendingActions |= Private::CandidateError;
                qDebug("sendCandidateUsedOrError: sending error");
                emit q->updated();
                return;
            }

            qDebug("checkAndFinishNegotiation not finished: there are more remote candidates to try");
            // apparently we haven't connected anywhere but there are more remote candidates to try
        }

        void checkAndFinishNegotiation()
        {
            // Why we can't send candidate-used/error right when this happens:
            // so the situation: we discarded all remote candidates (failed to connect)
            // but we have some local candidates which are still in Probing state (upnp for example)
            // if we send candidate-error while we have unsent candidates this may trigger transport failure.
            // So for candidate-error two conditions have to be met 1) all remote failed 2) all local were sent no
            // more local candidates are expected to be discovered

            if (q->_state != State::Connecting) { // if not started or already finished
                qDebug("checkAndFinishNegotiation not finished: q->_state != State::Connecting");
                return;
            }

            // sort out already handled states or states which will bring us here a little later
            if (waitingAck || pendingActions || hasUnaknowledgedLocalCandidates()) {
                // waitingAck some query waits for ack and in the callback this func will be called again
                // pendingActions means we reported to app we have data to send but the app didn't take this data
                // yet, but as soon as it's taken it will switch to waitingAck. And with unacknowledged local
                // candidates we can't send used/error as well as report connected()/failure() until tried them all
                qDebug("checkAndFinishNegotiation not finished: waitingAck=%d || pendingActions=%x || "
                       "hasUnaknowledgedLocalCandidates()=%d",
                       int(waitingAck), int(pendingActions), int(hasUnaknowledgedLocalCandidates()));
                return;
            }

            bool localFinished  = localReportedCandidateError || remoteUsedCandidate;
            bool remoteFinished = remoteReportedCandidateError || localUsedCandidate;

            if (!localFinished || !remoteFinished) {
                qDebug("checkAndFinishNegotiation: local=%s remote=%s", localFinished ? "finished" : "in-progress",
                       remoteFinished ? "finished" : "in-progress");
                if (!localFinished)
                    sendCandidateUsedOrError();
                return;
            }

            onBothSidesFinished();
        }

        // take used-candidate with highest priority and discard all with lower. also update used candidates
        // themselves
        void updateMinimalPriorityOnConnected()
        {
            quint32 prio = 0;
            if (localUsedCandidate && localUsedCandidate.state() != Candidate::Discarded) {
                prio = localUsedCandidate.priority();
            }
            // find highest priority within connected remote candidates
            for (const auto &[_, c] : remoteCandidates) {
                if (c.state() != Candidate::Discarded && c.state() >= Candidate::Pending && c.priority() > prio) {
                    prio = c.priority();
                }
            }

            for (auto &[_, c] : localCandidates) {
                if (c.priority() < prio && c.state() != Candidate::Discarded) {
                    c.setState(Candidate::Discarded);
                }
            }
            for (auto &[_, c] : remoteCandidates) {
                if (c.priority() < prio && c.state() != Candidate::Discarded) {
                    c.setState(Candidate::Discarded);
                }
            }
            prio >>= 16;
            setLocalProbingMinimalPreference(prio);
            // if we discarded "used" candidates then reset them to invalid
            if (localUsedCandidate && localUsedCandidate.state() == Candidate::Discarded) {
                localUsedCandidate = Candidate();
            }
            if (remoteUsedCandidate && remoteUsedCandidate.state() == Candidate::Discarded) {
                remoteUsedCandidate = Candidate();
            }
            if (localUsedCandidate && remoteUsedCandidate) {
                if (q->_pad->session()->role() == Origin::Initiator) {
                    // i'm initiator. see 2.4.4
                    localUsedCandidate.setState(Candidate::Discarded);
                    localUsedCandidate           = Candidate();
                    remoteReportedCandidateError = true; // as a sign of completeness even if not true
                } else {
                    remoteUsedCandidate.setState(Candidate::Discarded);
                    remoteUsedCandidate         = Candidate();
                    localReportedCandidateError = true; // as a sign of completeness even if not true
                }
            }

            // now check and reset NewCandidate pending action
            bool haveNewCandidates = false;
            for (auto &[_, c] : remoteCandidates) {
                if (c.state() == Candidate::New) {
                    haveNewCandidates = true;
                    break;
                }
            }
            if (!haveNewCandidates) {
                pendingActions &= ~NewCandidate;
            }

            negotiationFinishTimer.start();
        }

        void onLocalServerDiscovered()
        {
            bool        hasNewCandidates = false;
            const auto &servers          = disco->takeServers();
            for (const auto &serv : servers) {
                auto s5bserv = serv.staticCast<S5BServer>();
                s5bserv->registerKey(directAddr);
                Candidate c(q, serv, generateCid());
                if (c.isValid() && !isDup(c) && c.priority()) {
                    QObject::connect(s5bserv.data(), &S5BServer::incomingConnection, q,
                                     [this, c](SocksClient *sc, const QString &key) mutable {
                                         if (!connection->client && key == directAddr
                                             && (c.state() == Candidate::Pending || c.state() == Candidate::Unacked)) {
                                             c.incomingConnection(sc);
                                             c.server().data()->disconnect(q); // drop this connection.
                                             if (mode == Transport::Udp)
                                                 sc->grantUDPAssociate("", 0);
                                             else
                                                 sc->grantConnect();
                                             return;
                                         }
                                         qDebug("Reject incoming socks5 connection with key %s (%s)", qPrintable(key),
                                                connection->client ? "already has connection" : "key mismatch");
                                         sc->requestDeny();
                                         sc->deleteLater();
                                     });
                    QObject::connect(
                        s5bserv.data(), &S5BServer::incomingUdp, q,
                        [this, c](bool isInit, const QHostAddress &addr, int sourcePort, const QString &key,
                                  const QByteArray &data) {
                            if (mode != Transport::Mode::Udp || !connection->client) {
                                return false;
                            }

                            if (isInit) {
                                // TODO probably we could create a Connection here and put all the params inside
                                if (udpInitialized)
                                    return false; // only init once

                                // lock on to this sender
                                udpAddress     = addr;
                                udpPort        = quint16(sourcePort);
                                udpInitialized = true;

                                // reply that initialization was successful
                                q->_pad->session()->manager()->client()->s5bManager()->jtPush()->sendUDPSuccess(
                                    q->_pad->session()->peer(), key); // TODO fix ->->->
                                return true;
                            }

                            // not initialized yet?  something went wrong
                            if (!udpInitialized)
                                return false;

                            // must come from same source as when initialized
                            if (addr != udpAddress || sourcePort != udpPort)
                                return false;

                            connection->enqueueIncomingUDP(data); // man_udpReady
                            return true;
                        });
                    localCandidates.emplace(c.cid(), c);
                    qDebug("new local candidate: %s", qPrintable(c.toString()));
                    pendingActions |= NewCandidate;
                    hasNewCandidates = true;
                }
            }
            if (hasNewCandidates) {
                emit q->updated();
            }
        }

        void handleConnected(Candidate &connCand)
        {
            connection->setSocksClient(connCand.takeSocksClient(), mode);
            probingTimer.stop();
            negotiationFinishTimer.stop();
            proxyDiscoveryInProgress = false;
            for (auto &[_, rc] : remoteCandidates) {
                if (rc != connCand && rc.state() == Candidate::Probing) {
                    rc.deleteSocksClient();
                }
            }
            QTimer::singleShot(0, q, [this]() {
                for (const auto &[cid, candidate] : localCandidates) {
                    if (candidate.state() == Candidate::Discarded)
                        localCandidatesTrack.append(cid);
                }
                localCandidates.clear();
                remoteCandidates.clear();
                q->setState(State::Active);
            });
        }

        void handleNegotiationTimeout()
        {
            // probingTimer.stop();
            proxyDiscoveryInProgress = false;
            for (auto &[_, rc] : remoteCandidates) {
                if (rc.state() <= Candidate::Probing) {
                    rc.setState(Candidate::Discarded);
                }
            }
            for (auto &[_, rc] : localCandidates) {
                if (rc.state() <= Candidate::Probing) {
                    rc.setState(Candidate::Discarded);
                }
            }
            checkAndFinishNegotiation();
        }
    };

    Transport::Transport(TransportManagerPad *pad, Origin creator) :
        XMPP::Jingle::Transport(pad, creator), d(new Private)
    {
        d->q       = this;
        d->manager = static_cast<Manager *>(pad->manager());
        d->probingTimer.setSingleShot(true);
        d->negotiationFinishTimer.setSingleShot(true);
        d->negotiationFinishTimer.setInterval(5000); // TODO select the value smart way
        connect(&d->probingTimer, &QTimer::timeout, this, [this]() { d->tryConnectToRemoteCandidate(); });
        connect(&d->negotiationFinishTimer, &QTimer::timeout, this, [this]() { d->handleNegotiationTimeout(); });
        connect(_pad->manager(), &TransportManager::abortAllRequested, this, [this]() {
            d->aborted = true;
            d->retireProxyNegotiation();
            QPointer<Transport> guard(this);
            d->connection->close();
            if (guard)
                onFinish(Reason::Condition::Cancel);
        });
    }

    Transport::~Transport()
    {
        setParent(nullptr);
        if (d) {
            // TODO unregister sid too
            // The transport may be destroyed after it was already stopped.
            if (d->manager)
                d->manager->removeKeyMapping(d->directAddr);
            for (auto &[_, c] : d->remoteCandidates) {
                c.deleteSocksClient();
            }
            for (auto &[_, c] : d->remoteCandidates) {
                auto srv = c.server();
                if (srv) {
                    srv.staticCast<S5BServer>()->unregisterKey(d->directAddr);
                }
            }
        }
    }

    void Transport::prepare()
    {
        qDebug("Prepare local offer");
        setState(State::ApprovedToSend);
        auto pad = static_cast<Pad *>(_pad);
        auto m   = static_cast<Manager *>(pad->manager());
        if (_creator == pad->session()->role()) { // I'm creator
            d->sid = pad->generateSid();
        }
        pad->registerSid(d->sid);
        d->directAddr = makeKey(d->sid, pad->session()->initiator(), pad->session()->responder());
        m->addKeyMapping(d->directAddr, this);

        auto scope = pad->discoScope();
        if (!scope) {
            onFinish(Reason::GeneralError, QLatin1String("S5B TCP port scope is not registered"));
            return;
        }
        d->disco = scope->disco(); // FIXME store and handle signal. delete when not needed
        if (!d->disco) {
            onFinish(Reason::GeneralError, QLatin1String("S5B TCP port discovery is unavailable"));
            return;
        }

        connect(d->disco, &TcpPortDiscoverer::portAvailable, this, [this]() { d->onLocalServerDiscovered(); });
        d->setLocalProbingMinimalPreference(0); // allow all on start

        d->discoS5BProxy();

        if (isRemote() && !notifyIncomingConnection(d->connection)) {
            // our the only connection wasn't accepted
            onFinish(Reason::IncompatibleParameters,
                     QLatin1String("Application didn't accept the only incoming connection"));
            return;
        }
        emit updated();
    }

    // we got content acceptance from any side and now can connect
    void Transport::start()
    {
        qDebug("Starting connecting");
        setState(State::Connecting);
        d->tryConnectToRemoteCandidate();
        // if there is no higher priority candidates than ours but they are already connected then
        d->checkAndFinishNegotiation();
    }

    Transport::PrepareUpdateResult Transport::prepareUpdate(const QDomElement &transportEl)
    {
        const auto invalid = []() -> PrepareUpdateResult {
            return { PrepareUpdateStatus::Invalid,
                     {},
                     XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                         XMPP::Stanza::Error::ErrorCond::BadRequest) };
        };
        if (_state >= State::Finishing)
            return invalid();

        // XEP-0260 defines a choice: candidates OR one notification. Validate
        // the complete choice before parsing or applying any of its members.
        QList<QDomElement> candidates;
        QDomElement        command;
        for (auto child = transportEl.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
            if (child.namespaceURI() != NS)
                continue; // Unknown extension namespaces must not become S5B commands.
            if (child.tagName() == QLatin1String("candidate")) {
                if (!command.isNull())
                    return invalid();
                candidates.append(child);
            } else if (child.tagName() == QLatin1String("candidate-used")
                       || child.tagName() == QLatin1String("candidate-error")
                       || child.tagName() == QLatin1String("activated")
                       || child.tagName() == QLatin1String("proxy-error")) {
                if (!command.isNull() || !candidates.isEmpty() || !child.firstChildElement().isNull()
                    || !child.text().trimmed().isEmpty())
                    return invalid();
                command = child;
            } else {
                return invalid();
            }
        }

        auto prepared         = std::make_unique<PreparedS5bUpdate>();
        prepared->newIncoming = _state == State::Created && isRemote();

        const auto bs = transportEl.attribute(QString::fromLatin1("block-size"));
        if (!bs.isEmpty()) {
            const size_t parsed = bs.toULongLong();
            if (parsed && parsed <= d->blockSize) {
                prepared->hasBlockSize = true;
                prepared->blockSize    = parsed;
            }
        }

        if (prepared->newIncoming && d->sid.isEmpty()) {
            prepared->setSid = true;
            prepared->sid    = transportEl.attribute(QStringLiteral("sid"));
        }

        const auto dstaddr = transportEl.attribute(QStringLiteral("dstaddr"));
        if (!dstaddr.isEmpty()) {
            prepared->setDstaddr = true;
            prepared->dstaddr    = dstaddr;
        }

        if (!candidates.isEmpty()) {
            prepared->kind = PreparedS5bUpdate::Kind::Candidates;
            for (const auto &candidateEl : std::as_const(candidates)) {
                Candidate candidate(this, candidateEl);
                if (!candidate) {
                    return { PrepareUpdateStatus::Invalid,
                             {},
                             XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                 XMPP::Stanza::Error::ErrorCond::BadRequest) };
                }
                prepared->candidates.append(std::move(candidate));
            }
            return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
        }

        if (command.tagName() == QLatin1String("candidate-used")) {
            const QString cid = command.attribute(QStringLiteral("cid"));
            const auto    it  = d->localCandidates.find(cid);
            prepared->cid     = cid;
            if (it == d->localCandidates.end()) {
                if (d->localCandidatesTrack.contains(cid)) {
                    prepared->kind = PreparedS5bUpdate::Kind::HandledNoop;
                    return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
                }
                return { PrepareUpdateStatus::Invalid,
                         {},
                         XMPP::Stanza::Error(
                             XMPP::Stanza::Error::ErrorType::Cancel, XMPP::Stanza::Error::ErrorCond::ItemNotFound,
                             QStringLiteral("failed to find incoming candidate-used candidate %1").arg(cid)) };
            }

            prepared->expectedCandidateState = it->second.state();
            if (it->second.state() == Candidate::Pending && it->second.type() != Candidate::Proxy
                && !it->second.isConnected()) {
                return { PrepareUpdateStatus::Invalid,
                         {},
                         XMPP::Stanza::Error(
                             XMPP::Stanza::Error::ErrorType::Cancel, XMPP::Stanza::Error::ErrorCond::NotAcceptable,
                             QStringLiteral(
                                 "incoming candidate-used refers a candidate w/o active socks connection: %1")
                                 .arg(QString(it->second))) };
            }
            prepared->kind = PreparedS5bUpdate::Kind::CandidateUsed;
            return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
        }

        if (command.tagName() == QLatin1String("candidate-error")) {
            prepared->kind = PreparedS5bUpdate::Kind::CandidateError;
            return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
        }

        if (command.tagName() == QLatin1String("activated")) {
            prepared->cid = command.attribute(QStringLiteral("cid"));
            if (prepared->cid.isEmpty()) {
                return { PrepareUpdateStatus::Invalid,
                         {},
                         XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                             XMPP::Stanza::Error::ErrorCond::ItemNotFound,
                                             QStringLiteral("failed to find incoming activated candidate")) };
            }
            const auto candidate = d->remoteUsedCandidate;
            prepared->kind       = candidate.cid() == prepared->cid && candidate.type() == Candidate::Proxy
                    && candidate.state() == Candidate::Accepted
                      ? PreparedS5bUpdate::Kind::Activated
                      : PreparedS5bUpdate::Kind::HandledNoop;
            return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
        }

        if (command.tagName() == QLatin1String("proxy-error")) {
            // There is no cid on the wire. Either party can report failure of
            // the nominated proxy, irrespective of which party offered it.
            auto candidate = d->preferredUsedCandidate();
            if (!candidate || candidate.type() != Candidate::Proxy || _state >= State::Active
                || (candidate.state() != Candidate::Accepted && candidate.state() != Candidate::Activating)) {
                return { PrepareUpdateStatus::Invalid,
                         {},
                         XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                             XMPP::Stanza::Error::ErrorCond::UnexpectedRequest,
                                             QStringLiteral("proxy-error without a pending nominated proxy")) };
            }
            prepared->kind                   = PreparedS5bUpdate::Kind::ProxyError;
            prepared->expectedProxy          = candidate;
            prepared->expectedCandidateState = candidate.state();
            return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
        }

        prepared->kind = PreparedS5bUpdate::Kind::Empty;
        return { PrepareUpdateStatus::Ready, std::move(prepared), {} };
    }

    bool Transport::commitPreparedUpdate(PreparedUpdatePtr update)
    {
        auto prepared = dynamic_cast<PreparedS5bUpdate *>(update.get());
        if (!prepared || _state >= State::Finishing)
            return false;

        // Revalidate all state-dependent references before touching even the
        // transport attributes. This keeps stale prepared values side-effect free.
        if (prepared->newIncoming && !(_state == State::Created && isRemote()))
            return false;

        if (prepared->kind == PreparedS5bUpdate::Kind::CandidateUsed) {
            const auto it = d->localCandidates.find(prepared->cid);
            if (it == d->localCandidates.end() || it->second.state() != prepared->expectedCandidateState)
                return false;
            if (it->second.state() == Candidate::Pending && it->second.type() != Candidate::Proxy
                && !it->second.isConnected())
                return false;
        } else if (prepared->kind == PreparedS5bUpdate::Kind::Activated) {
            const auto candidate = d->remoteUsedCandidate;
            if (!(candidate.cid() == prepared->cid && candidate.type() == Candidate::Proxy
                  && candidate.state() == Candidate::Accepted))
                return false;
        } else if (prepared->kind == PreparedS5bUpdate::Kind::ProxyError) {
            const auto candidate = d->preferredUsedCandidate();
            if (_state >= State::Active || !candidate || candidate != prepared->expectedProxy
                || candidate.state() != prepared->expectedCandidateState)
                return false;
        }

        if (prepared->hasBlockSize && prepared->blockSize <= d->blockSize)
            d->blockSize = prepared->blockSize;
        if (prepared->setSid)
            d->sid = prepared->sid;
        if (prepared->setDstaddr)
            d->dstaddr = prepared->dstaddr;

        QPointer<Session> session(_pad->session());
        bool              handled = prepared->kind != PreparedS5bUpdate::Kind::Empty;

        switch (prepared->kind) {
        case PreparedS5bUpdate::Kind::Candidates: {
            bool reallyAdded = false;
            for (const auto &candidate : std::as_const(prepared->candidates)) {
                if (!d->p2pAllowed && candidate.type() != Candidate::Proxy) {
                    qDebug("new remote candidate discarded with forbidden p2p: %s", qPrintable(candidate));
                    continue;
                }
                qDebug("new remote candidate: %s", qPrintable(candidate.toString()));
                d->remoteCandidates.emplace(candidate.cid(), candidate);
                reallyAdded = true;
            }
            if (reallyAdded) {
                d->pendingActions &= ~Private::CandidateError;
                d->localReportedCandidateError = false;
                QTimer::singleShot(0, this, [this]() { d->tryConnectToRemoteCandidate(); });
            }
            break;
        }
        case PreparedS5bUpdate::Kind::CandidateUsed: {
            auto it = d->localCandidates.find(prepared->cid);
            if (it->second.state() == Candidate::Pending) {
                it->second.setState(Candidate::Accepted);
                d->localUsedCandidate = it->second;
                d->updateMinimalPriorityOnConnected();
                QTimer::singleShot(0, this, [this]() { d->checkAndFinishNegotiation(); });
            } else {
                d->localUsedCandidate           = Candidate();
                d->remoteReportedCandidateError = true;
            }
            break;
        }
        case PreparedS5bUpdate::Kind::CandidateError:
            d->remoteReportedCandidateError = true;
            for (auto &[_, candidate] : d->localCandidates) {
                if (candidate.state() == Candidate::Pending)
                    candidate.setState(Candidate::Discarded);
            }
            qDebug("recv candidate-error: all local pending candidates were discarded");
            QTimer::singleShot(0, this, [this]() { d->checkAndFinishNegotiation(); });
            break;
        case PreparedS5bUpdate::Kind::Activated: {
            auto candidate = d->remoteUsedCandidate;
            candidate.setState(Candidate::Active);
            d->handleConnected(candidate);
            break;
        }
        case PreparedS5bUpdate::Kind::ProxyError:
            // Retire negotiation before deferred notification so queued probes,
            // duplicate notifications and old IQ callbacks cannot revive it.
            d->retireProxyNegotiation();
            QTimer::singleShot(0, this, [this]() {
                if (_state == State::Finishing)
                    onFinish(Reason::Condition::ConnectivityError, QLatin1String("got proxy error from the peer"));
            });
            return true;
        case PreparedS5bUpdate::Kind::HandledNoop:
            break;
        case PreparedS5bUpdate::Kind::Empty:
            handled = false;
            QTimer::singleShot(0, this, [this]() { d->checkAndFinishNegotiation(); });
            break;
        }

        if (!session)
            return true;

        if (handled && prepared->newIncoming) {
            d->connection->setRemote(true);
            setState(State::Pending);
            if (!session)
                return true;
        }
        if (handled && _state == State::Pending && _creator == _pad->session()->role())
            setState(State::Accepted);

        return true;
    }

    bool Transport::update(const QDomElement &transportEl)
    {
        auto prepared = prepareUpdate(transportEl);
        if (!prepared) {
            if (prepared.error)
                _lastError = *prepared.error;
            return false;
        }
        return commitPreparedUpdate(std::move(prepared.update));
    }

    bool Transport::hasUpdates() const { return isValid() && d->pendingActions; }

    OutgoingTransportInfoUpdate Transport::takeOutgoingUpdate(bool ensureTransportElement = false)
    {
        qDebug("taking outgoing update");
        OutgoingTransportInfoUpdate upd;
        if (!isValid()) {
            return upd;
        }

        // check where we make initial offer
        bool noPending = (d->localCandidates.empty() && !d->proxyDiscoveryInProgress
                          && !(d->disco && d->disco->inProgressPortTypes()));
        bool initial   = _state == State::ApprovedToSend && !d->offerSent
            && ((!d->pendingActions && noPending) || d->pendingActions & Private::NewCandidate);

        auto makeUpdate = [this, initial](QDomElement tel, bool expectedSuccess = false,
                                          std::function<void(Task *)> cb = std::function<void(Task *)>()) {
            d->waitingAck = true;
            if (initial) {
                _state = State::Unacked;
            }
            return OutgoingTransportInfoUpdate {
                tel,
                [this, cb, expectedSuccess, trptr = QPointer<Transport>(d->q), initial](Task *task) {
                    if (!trptr || _state >= State::Finishing)
                        return;
                    d->waitingAck = false;
                    if (expectedSuccess && !task->success()) {
                        d->localCandidates.clear();
                        d->remoteCandidates.clear();
                        onFinish(Reason::Condition::FailedTransport, QLatin1String("iq error"));
                    } else if (cb) {
                        if (initial) {
                            _state = isLocal() ? State::Pending : State::Accepted;
                        }
                        cb(task);
                    }
                }
            };
        };

        auto doc = _pad->session()->manager()->client()->doc();

        QDomElement tel = doc->createElementNS(NS, "transport");
        tel.setAttribute(QStringLiteral("sid"), d->sid);

        if (initial) {
            if (_creator == _pad->session()->role() && d->mode != Tcp) {
                tel.setAttribute(QStringLiteral("mode"), "udp");
            }
            tel.setAttribute(QString::fromLatin1("block-size"), qulonglong(d->blockSize));
            d->offerSent = true;
        }

        if (d->pendingActions & Private::NewCandidate) {
            d->pendingActions &= ~Private::NewCandidate;
            bool             useProxy = false;
            QList<Candidate> candidatesToSend;
            for (auto &[_, c] : d->localCandidates) {
                if (c.state() != Candidate::New) {
                    continue;
                }
                if (c.type() == Candidate::Proxy) {
                    useProxy = true;
                }
                qDebug("sending local candidate: cid=%s", qPrintable(c.cid()));
                tel.appendChild(c.toXml(doc));
                candidatesToSend.append(c);
                c.setState(Candidate::Unacked);
            }
            if (useProxy) {
                QString dstaddr = makeKey(d->sid, _pad->session()->manager()->client()->jid(), _pad->session()->peer());
                tel.setAttribute(QStringLiteral("dstaddr"), dstaddr);
            }
            if (!candidatesToSend.isEmpty()) {
                upd = makeUpdate(tel, false, [this, candidatesToSend](Task *jt) mutable {
                    if (jt->success()) {
                        for (auto &c : candidatesToSend) {
                            if (c.state() == Candidate::Unacked) {
                                c.setState(Candidate::Pending);
                                qDebug("ack: remote side accepted local candidate: cid=%s", qPrintable(c.cid()));
                            }
                        }
                    } else {
                        for (auto &c : candidatesToSend) {
                            if (c.state() == Candidate::Unacked) {
                                c.setState(Candidate::Discarded);
                                qDebug("ack: remote side discarded local candidate: cid=%s", qPrintable(c.cid()));
                            }
                        }
                        d->updateMinimalPriorityOnConnected();
                    }
                    d->checkAndFinishNegotiation();
                });
            } else {
                qWarning("Got NewCandidate pending action but no candidate to send");
            }
        } else if (d->pendingActions & Private::CandidateUsed) {
            d->pendingActions &= ~Private::CandidateUsed;
            // we should have the only remote candidate in Pending state.
            // all other has to be discarded by priority check
            for (auto &it : d->remoteCandidates) {
                auto &c = it.second;
                if (c.state() != Candidate::Pending) {
                    continue;
                }
                qDebug("sending candidate-used: cid=%s", qPrintable(c.cid()));
                auto el = tel.appendChild(doc->createElement(QStringLiteral("candidate-used"))).toElement();
                el.setAttribute(QStringLiteral("cid"), c.cid());
                c.setState(Candidate::Unacked);

                upd = makeUpdate(tel, true, [this, c](Task *) mutable {
                    if (c.state() == Candidate::Unacked) {
                        c.setState(Candidate::Accepted);
                        qDebug("ack: sending candidate-used: cid=%s", qPrintable(c.cid()));
                        d->remoteUsedCandidate = c;
                    }
                    d->checkAndFinishNegotiation();
                });
                break;
            }
            if (std::get<0>(upd).isNull()) {
                qWarning("Got CandidateUsed pending action but no pending candidates");
            }
        } else if (d->pendingActions & Private::CandidateError) {
            d->pendingActions &= ~Private::CandidateError;
            qDebug("sending candidate-error");
            // we are here because all remote are already in Discardd state
            tel.appendChild(doc->createElement(QStringLiteral("candidate-error")));
            upd = makeUpdate(tel, true, [this](Task *) mutable {
                d->localReportedCandidateError = true;
                d->checkAndFinishNegotiation();
            });
        } else if (d->pendingActions & Private::Activated) {
            d->pendingActions &= ~Private::Activated;
            if (d->localUsedCandidate) {
                auto cand = d->localUsedCandidate;
                qDebug("sending activated: cid=%s", qPrintable(cand.cid()));
                auto el = tel.appendChild(doc->createElement(QStringLiteral("activated"))).toElement();
                el.setAttribute(QStringLiteral("cid"), cand.cid());
                upd = makeUpdate(tel, true);
            }
        } else if (d->pendingActions & Private::ProxyError) {
            // we send proxy error only for local proxy
            d->pendingActions &= ~Private::ProxyError;
            if (d->localUsedCandidate) {
                auto cand = d->localUsedCandidate;
                tel.appendChild(doc->createElement(QStringLiteral("proxy-error")));
                qDebug("sending proxy error: cid=%s", qPrintable(cand.cid()));
                const auto expectedState = cand.state();
                upd                      = makeUpdate(tel, true, [this, cand, expectedState](Task *) mutable {
                    qDebug("ack: sending proxy error: cid=%s", qPrintable(cand.cid()));
                    if (cand.state() != expectedState || d->localUsedCandidate != cand) {
                        return; // seems like state was changed while we were waiting for an ack
                    }
                    d->retireProxyNegotiation();
                    onFinish(Reason::Condition::ConnectivityError, QLatin1String("failed to activate proxy"));
                });
            } else {
                qWarning("Got ProxyError pending action but no local used candidate is not set");
            }
        } else {
            qDebug("sending empty transport-info");
            upd = makeUpdate(tel, false, [this, initial](Task *jt) mutable {
                if (!jt->success()) {
                    if (initial)
                        onFinish(Reason::FailedTransport, QLatin1String("got it error for initial"));
                    else
                        qWarning("Ignored failed IQ response");
                }
            });
        }

        auto &atel = std::get<0>(upd);
        if (atel.isNull() && ensureTransportElement) {
            atel = tel;
        }

        return upd; // TODO
    }

    bool Transport::isValid() const { return d != nullptr; }

    TransportFeatures Transport::features() const { return _pad->manager()->features(); }

    QString Transport::sid() const { return d->sid; }

    QString Transport::directAddr() const { return d->directAddr; }

    int Transport::maxSupportedChannelsPerComponent(TransportFeatures) const { return 1; }

    XMPP::Jingle::Connection::Ptr Transport::addChannel(TransportFeatures features, const QString &id, int)
    {
        // TODO consider features and create connections here.
        Q_UNUSED(features); // no way create something depending on features
        d->connection->setId(id);
        return d->connection;
    }

    QList<XMPP::Jingle::Connection::Ptr> Transport::channels() const
    {
        // return {}; // good to test transport failure
        return { { d->connection } };
    }

    //----------------------------------------------------------------
    // Manager
    //----------------------------------------------------------------

    class Manager::Private {
    public:
        XMPP::Jingle::Manager *jingleManager = nullptr;

        // FIMME it's reuiqred to split transports by direction otherwise we gonna hit conflicts.
        // jid,transport-sid -> transport mapping
        QSet<QPair<Jid, QString>>   sids;
        QHash<QString, Transport *> key2transport;
        Jid                         proxy;
    };

    Manager::Manager(QObject *parent) : TransportManager(parent), d(new Private) { }

    Manager::~Manager()
    {
        if (d->jingleManager)
            d->jingleManager->unregisterTransport(NS);
    }

    TransportFeatures Manager::features() const
    {
        return TransportFeature::Reliable | TransportFeature::Fast | TransportFeature::DataOriented
            | TransportFeature::Ordered;
    }

    void Manager::setJingleManager(XMPP::Jingle::Manager *jm)
    {
        d->jingleManager = jm;
        if (!jm)
            return;
        // ensure S5BManager is initialized
        QTimer::singleShot(0, this, [this]() {
            if (!d->jingleManager) // unregistered that early?
                return;
            auto jt = d->jingleManager->client()->s5bManager()->jtPush();
            connect(jt, &JT_PushS5B::incomingUDPSuccess, this, [this](const Jid &from, const QString &dstaddr) {
                Q_UNUSED(from)
                auto t = d->key2transport.value(dstaddr);
                if (t) {
                    // TODO return t->incomingUDPSuccess(from);
                }
            });
        });
    }

    QPointer<XMPP::Jingle::Transport> Manager::newTransport(TransportManagerPad *pad, Origin creator)
    {
        return new Transport(pad, creator);
    }

    TransportManagerPad *Manager::pad(Session *session) { return new Pad(this, session); }

    QStringList Manager::discoFeatures() const { return { NS }; }

    void Manager::addKeyMapping(const QString &key, Transport *transport) { d->key2transport.insert(key, transport); }

    void Manager::removeKeyMapping(const QString &key) { d->key2transport.remove(key); }

    QString Manager::generateSid(const Jid &remote)
    {
        auto servers = d->jingleManager->client()->tcpPortReserver()->scope(QString::fromLatin1("s5b"))->allServers();
        QString             sid;
        QPair<Jid, QString> key;
        QString             key1;
        QString             key2;
        auto                servChecker = [&](const TcpPortServer::Ptr &s) {
            return s.staticCast<S5BServer>()->hasKey(key1) || s.staticCast<S5BServer>()->hasKey(key2);
        };

        do {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
            sid = QString("s5b_%1").arg(QRandomGenerator::global()->bounded(0x10000), 4, 16, QChar('0'));
#else
            sid = QString("s5b_%1").arg(qrand() & 0xffff, 4, 16, QChar('0'));
#endif
            key  = qMakePair(remote, sid);
            key1 = makeKey(sid, remote, d->jingleManager->client()->jid());
            key2 = makeKey(sid, d->jingleManager->client()->jid(), remote);
        } while (d->sids.contains(key) || std::any_of(servers.begin(), servers.end(), servChecker));
        return sid;
    }

    void Manager::registerSid(const Jid &remote, const QString &sid) { d->sids.insert(qMakePair(remote, sid)); }

    Jid Manager::userProxy() const { return d->proxy; }

    void Manager::setUserProxy(const Jid &jid) { d->proxy = jid; }

    //----------------------------------------------------------------
    // Pad
    //----------------------------------------------------------------
    Pad::Pad(Manager *manager, Session *session) : TransportManagerPad(session), _manager(manager), _session(session)
    {
        auto reserver = _session->manager()->client()->tcpPortReserver();
        _discoScope   = reserver->scope(QString::fromLatin1("s5b"));
    }

    Pad::~Pad()
    {
        setParent(nullptr);
        destroyOwnedObjects();
    }

    QString Pad::ns() const { return NS; }

    Session *Pad::session() const { return _session; }

    TransportManager *Pad::manager() const { return _manager; }

    QString Pad::generateSid() const { return _manager->generateSid(_session->peer()); }

    void Pad::registerSid(const QString &sid) { return _manager->registerSid(_session->peer(), sid); }
} // namespace S5B
} // namespace Jingle
} // namespace XMPP

#include "jingle-s5b.moc"
