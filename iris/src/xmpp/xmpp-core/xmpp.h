/*
 * xmpp.h - XMPP "core" library API
 * Copyright (C) 2003  Justin Karneges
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

#ifndef XMPP_H
#define XMPP_H

#include <iris/iris_export.h>

#include <iris/irisnet/corelib/addressresolver.h>
#include <iris/xmpp-core/xmpp_clientstream.h>

#include <QDomDocument>
#include <QHostAddress>
#include <QObject>
#include <QPair>
#include <QString>
#include <QUrl>
#include <QtCrypto> // For QCA::SASL::Params

#include <memory>

#ifndef CS_XMPP
class ByteStream;
#endif

namespace QCA {
class TLS;
};

namespace XMPP {
// CS_IMPORT_BEGIN cutestuff/bytestream.h
#ifdef CS_XMPP
class ByteStream;
#endif
// CS_IMPORT_END

class Debug {
public:
    virtual ~Debug();

    virtual void msg(const QString &)             = 0;
    virtual void outgoingTag(const QString &)     = 0;
    virtual void incomingTag(const QString &)     = 0;
    virtual void outgoingXml(const QDomElement &) = 0;
    virtual void incomingXml(const QDomElement &) = 0;
};

void setDebug(Debug *);

class IRIS_EXPORT Connector : public QObject {
    Q_OBJECT
public:
    Connector(QObject *parent = nullptr);
    virtual ~Connector();

    virtual void        setOptHostPort(const QString &host, quint16 port) = 0;
    virtual void        connectToServer(const QString &server)            = 0;
    virtual ByteStream *stream() const                                    = 0;
    virtual void        done()                                            = 0;

    bool         useSSL() const;
    bool         havePeerAddress() const;
    QHostAddress peerAddress() const;
    quint16      peerPort() const;

    virtual QString host() const;
signals:
    void connected();
    void error();

protected:
    void setUseSSL(bool b);
    void setPeerAddressNone();
    void setPeerAddress(const QHostAddress &addr, quint16 port);
    void setRequireDirectTLS(bool require);

private:
    bool         ssl; // a flag to start ssl handshake immediately
    bool         haveaddr;
    QHostAddress addr;
    quint16      port;
};

class IRIS_EXPORT AdvancedConnector : public Connector {
    Q_OBJECT
public:
    enum Error { ErrConnectionRefused, ErrHostNotFound, ErrProxyConnect, ErrProxyNeg, ErrProxyAuth, ErrStream };
    AdvancedConnector(QObject *parent = nullptr);
    virtual ~AdvancedConnector();

    class Proxy {
    public:
        enum { None, HttpConnect, HttpPoll, Socks };
        Proxy() = default;
        ~Proxy() { }

        int     type() const;
        QString host() const;
        quint16 port() const;
        QUrl    url() const;
        QString user() const;
        QString pass() const;
        int     pollInterval() const;

        void setHttpConnect(const QString &host, quint16 port);
        void setHttpPoll(const QString &host, quint16 port, const QUrl &url);
        void setSocks(const QString &host, quint16 port);
        void setUserPass(const QString &user, const QString &pass);
        void setPollInterval(int secs);

        operator QNetworkProxy();

    private:
        int     t = None;
        QUrl    v_url;
        QString v_host;
        quint16 v_port = 0;
        QString v_user;
        QString v_pass;
        int     v_poll = 30;
    };

    void setProxy(const Proxy &proxy);
    /*!
       Look up the server with a DNS server reached through a SOCKS5 or HTTP CONNECT proxy.

       Behind such a proxy the connector tries the SRV targets of the domain through the proxy in turn, then the
       domain itself. By default only the SRV records are looked up, with the system resolver, and the proxy
       resolves the targets. With \a server, a DNS server reached through the proxy (see XMPP::RemoteNameProvider,
       e.g. "https://cloudflare-dns.com/dns-query" or "tcp://1.1.1.1"), looks up the SRV records and the addresses
       of their targets, so no DNS query leaves the local host and none is retried with the system resolver.
       Should it find nothing reachable, the proxy is given the domain. An empty URL restores the default. Ignored
       without such a proxy, with an explicit host (setOptHostPort()) or when Iris was built without JDNS (see
       XMPP::RemoteNameProvider::isSupported()).
    */
    void setRemoteDns(const QUrl &server);
    void setOptSSL(bool);
    void setOptTlsSrv(bool);

    void changePollInterval(int secs);

    void        setOptHostPort(const QString &host, quint16 port);
    void        connectToServer(const QString &server);
    ByteStream *stream() const;
    void        done();

    int errorCode() const;

    virtual QString host() const;

signals:
    void srvLookup(const QString &server);
    void srvResult(bool success);
    void httpSyncStarted();
    void httpSyncFinished();

private slots:
    void bs_connected();
    void bs_error(int);
    void http_syncStarted();
    void http_syncFinished();
    void t_timeout();

private:
    class Private;
    std::unique_ptr<Private> d;

    void cleanup();
    void releaseResolver();
    void resolveThroughProxy();
    void connectThroughProxy(const QString &host, quint16 port);
};

class IRIS_EXPORT TLSHandler : public QObject {
    Q_OBJECT
public:
    TLSHandler(QObject *parent = nullptr);
    virtual ~TLSHandler();

    virtual void reset()                            = 0;
    virtual void startClient(const QString &host)   = 0;
    virtual void write(const QByteArray &a)         = 0;
    virtual void writeIncoming(const QByteArray &a) = 0;

signals:
    void success();
    void fail();
    void closed();
    void readyRead(const QByteArray &a);
    void readyReadOutgoing(const QByteArray &a, int plainBytes);
};

#define IRIS_HAS_XMPP_TLS_IDENTITY 1
class IRIS_EXPORT QCATLSHandler : public TLSHandler {
    Q_OBJECT
public:
    QCATLSHandler(QCA::TLS *parent);
    ~QCATLSHandler();

    /**
     * Create a handler whose QCA::TLS object is allocated and owned inside Iris.
     * The application must keep QCA initialized for the lifetime of the handler.
     */
    static QCATLSHandler *createOwned(QObject *parent = nullptr);

    QCA::TLS *tls() const;
    int       tlsError() const;

    void setXMPPCertCheck(bool enable);
    bool XMPPCertCheck();
    bool certMatchesHostname();
    QCA::TLS::IdentityResult peerIdentityResult() const;
    bool peerIdentityValid() const;

    void reset();
    void startClient(const QString &host);
    void write(const QByteArray &a);
    void writeIncoming(const QByteArray &a);

signals:
    void tlsHandshaken();

public slots:
    void continueAfterHandshake();

private slots:
    void tls_handshaken();
    void tls_readyRead();
    void tls_readyReadOutgoing();
    void tls_closed();
    void tls_error();

private:
    QCATLSHandler(std::unique_ptr<QCA::TLS> tls, QObject *parent);
    void init();

    class Private;
    Private *d;
};
}; // namespace XMPP

#endif // XMPP_H
