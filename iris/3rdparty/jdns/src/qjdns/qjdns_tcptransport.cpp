/*
 * qjdns_tcptransport.cpp - RFC 7766 DNS-over-TCP transport
 * Copyright (C) 2026 Psi contributors
 * Licensed under the MIT license (see COPYING).
 */
#include "qjdns_tlstransport.h"
#include "qjdns_tcpstream_p.h"
#include "qjdns_externaltransport.h"
#include "qjdns_wire_p.h"

#include <QAbstractSocket>
#include <QHash>
#include <QPointer>
#include <QUrl>
#include <QTimer>
#include <memory>
#ifndef QT_NO_SSL
#include <QSslSocket>
#endif

namespace {
QByteArray frame(const QByteArray &query)
{
    QByteArray data;
    data.reserve(query.size() + 2);
    data.append(char(query.size() >> 8));
    data.append(char(query.size() & 0xff));
    data += query;
    return data;
}

// Pass the signal directly to connect. A constexpr member pointer can
// refer to an import thunk on Windows that Qt's meta-object cannot match.
template<typename Handler>
void connectSocketError(QAbstractSocket *socket, QObject *context, Handler handler)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    QObject::connect(socket, &QAbstractSocket::errorOccurred, context, handler);
#else
    QObject::connect(socket, static_cast<void (QAbstractSocket::*)(QAbstractSocket::SocketError)>(&QAbstractSocket::error),
                     context, handler);
#endif
}

#ifndef QT_NO_SSL
class QtTlsDriver final : public QJDnsTlsStreamDriver
{
public:
    using QJDnsTlsStreamDriver::QJDnsTlsStreamDriver;

    void start(const QString &server, quint16 port, const QString &peerName, const QNetworkProxy &proxy) override
    {
        socket.setProxy(proxy);
        socket.setPeerVerifyMode(QSslSocket::VerifyPeer);
        socket.setProtocol(QSsl::TlsV1_2OrLater);
        socket.setReadBufferSize(QJDnsWire::MaxStreamMessageSize + 2);
        connect(&socket, &QSslSocket::encrypted, this, [this, peerName]() {
            // Some backends also accept Common Name. Require the SAN type
            // corresponding to the reference identity even on those backends.
            const auto names = socket.peerCertificate().subjectAlternativeNames();
            const QHostAddress ip(peerName);
            bool match = false;
            if(ip.isNull()) {
                match = matchesDnsName(peerName, names.values(QSsl::DnsEntry));
            } else {
                const auto addresses = names.values(QSsl::IpAddressEntry);
                for(const auto &address : addresses)
                    match |= QHostAddress(address) == ip;
            }
            if(!match) {
                emit failed(QStringLiteral("DNS-over-TLS certificate identity mismatch"));
                return;
            }
            emit authenticated();
        });
        connect(&socket, &QSslSocket::readyRead, this, [this]() { emit plaintext(socket.readAll()); });
        connectSocketError(&socket, this, [this]() { emit failed(socket.errorString()); });
        connect(&socket, &QSslSocket::disconnected, this, [this]() {
            emit failed(QStringLiteral("DNS-over-TLS connection closed prematurely"));
        });
        socket.connectToHostEncrypted(server, port, peerName);
    }

    void writePlain(const QByteArray &data) override
    {
        if(!socket.isEncrypted() || socket.write(data) != data.size())
            emit failed(QStringLiteral("Could not queue DNS-over-TLS request"));
    }

    void shutdown() override
    {
        socket.disconnect(this);
        connect(&socket, &QSslSocket::disconnected, this, &QObject::deleteLater);
        QTimer::singleShot(5000, this, &QObject::deleteLater);
        socket.disconnectFromHost();
    }

    void abort() override
    {
        socket.disconnect(this);
        socket.abort();
    }

private:
    QSslSocket socket;
};
#endif

}

QJDnsTlsStreamDriver *qjdnsQtTlsDriver(QObject *parent)
{
#ifndef QT_NO_SSL
    if(QSslSocket::supportsSsl())
        return new QtTlsDriver(parent);
#else
    Q_UNUSED(parent);
#endif
    return nullptr;
}

bool QJDnsTlsDriver::matchesDnsName(const QString &peerName, const QStringList &names)
{
    if(!QHostAddress(peerName).isNull())
        return false;
    QString host = QString::fromLatin1(QUrl::toAce(peerName));
    if(host.endsWith(QLatin1Char('.')))
        host.chop(1);
    if(host.isEmpty() || host.contains(QLatin1Char('*')))
        return false;
    const int dot = host.indexOf(QLatin1Char('.'));
    for(const QString &name : names) {
        if(host.compare(name, Qt::CaseInsensitive) == 0)
            return true;
        if(dot > 0 && name.startsWith(QLatin1String("*.")) && name.indexOf(QLatin1Char('.'), 2) > 2
           && host.mid(dot).compare(name.mid(1), Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

class QJDnsTcpTransport::Private
{
public:
    QJDnsExternalTransport *core = nullptr;
    QString server;
    quint16 port = 0;
    QNetworkProxy proxy;
    QString peerName;
    std::shared_ptr<QJDnsTlsTransport::DriverFactory> driverFactory;
    QHash<int, QJDnsTcpStream *> requests;
};

QJDnsTcpTransport::QJDnsTcpTransport(const QString &server, quint16 port,
                                     const QNetworkProxy &proxy, QObject *parent)
    : QJDnsQueryTransport(parent), d(new Private)
{
    d->server = server;
    d->port = port;
    d->proxy = proxy;
    d->core = new QJDnsExternalTransport(this);
    connect(d->core, &QJDnsExternalTransport::queryRequested, this,
            [this](int id, const QByteArray &packet) { submitDns(id, packet); });
    connect(d->core, &QJDnsExternalTransport::requestCancelled, this,
            [this](int id) { cancelDns(id); });
    connect(d->core, &QJDnsQueryTransport::responseReady, this, &QJDnsQueryTransport::responseReady);
    connect(d->core, &QJDnsQueryTransport::failed, this, &QJDnsQueryTransport::failed);
    connect(d->core, &QJDnsQueryTransport::debugLine, this, &QJDnsQueryTransport::debugLine);
}

QJDnsTlsTransport::QJDnsTlsTransport(const QString &server, quint16 port, const QNetworkProxy &proxy,
                                     const QString &peerName, DriverFactory factory, QObject *parent)
    : QJDnsTcpTransport(server, port, proxy, parent)
{
    d->peerName = peerName.isEmpty() ? server : peerName;
    d->driverFactory = std::make_shared<DriverFactory>(factory ? std::move(factory) : qjdnsQtTlsDriver);
}

QJDnsTcpTransport::~QJDnsTcpTransport()
{
    // Base destructor can emit requestCancelled(); disconnect our callbacks
    // before the derived state is destroyed.
    d->core->disconnect(this);
    const auto ids = d->requests.keys();
    for(int id : ids)
        cancelDns(id);
    delete d;
}

void QJDnsTcpTransport::setTimeout(int milliseconds)
{
    d->core->setTimeout(milliseconds);
}

void QJDnsTcpTransport::startRequest(int id, const QByteArray &packet)
{
    d->core->startRequest(id, packet);
}

void QJDnsTcpTransport::cancelRequest(int id)
{
    d->core->cancelRequest(id);
}

void QJDnsTcpTransport::cancelDns(int id)
{
    if(auto *stream = d->requests.take(id))
        stream->cancel();
}

void QJDnsTcpTransport::finishDns(int id, const QByteArray &response, const QString &error)
{
    auto *stream = d->requests.value(id);
    if(!stream)
        return;
    // A custom abort() may cancel this request or destroy the transport.
    QPointer<QJDnsTcpTransport> guard(this);
    stream->cancel();
    if(!guard || d->requests.value(id) != stream)
        return;
    d->requests.remove(id);
    if(!error.isEmpty())
        d->core->failRequest(id, error);
    else
        d->core->completeRequest(id, response);
}

void QJDnsTcpTransport::submitDns(int id, const QByteArray &packet)
{
    if(d->server.isEmpty() || !d->port || (d->driverFactory ? d->port == 53 : d->port == 853)) {
        d->core->failRequest(id, QStringLiteral("Invalid DNS stream endpoint"));
        return;
    }
    if(packet.size() < 12 || packet.size() > QJDnsWire::MaxMessageSize) {
        d->core->failRequest(id, QStringLiteral("Invalid DNS request size"));
        return;
    }

    auto *stream = new QJDnsTcpStream(this);
    d->requests.insert(id, stream);
    connect(stream, &QJDnsTcpStream::finished, this,
            [this, id](const QByteArray &response, const QString &error) {
        finishDns(id, response, error);
    });
    if(d->driverFactory) {
        // The application factory can spin an event loop or cancel the
        // request. Keep its state alive and recheck ownership on return.
        const auto factory = d->driverFactory;
        QPointer<QJDnsTcpStream> guard(stream);
        auto *driver = (*factory)(stream);
        if(!guard || d->requests.value(id) != stream)
            return;
        stream->startTls(driver, d->server, d->port, d->peerName,
                         d->proxy, packet, QJDnsWire::MaxStreamMessageSize);
    } else {
        stream->start(d->server, d->port, packet, QJDnsWire::MaxStreamMessageSize, {}, d->proxy);
    }
}

void QJDnsTcpStream::cancel()
{
    if(cancelled)
        return;
    cancelled = true;
    disconnect(parent());
    deleteLater();
    if(tls) {
        tls->disconnect(this);
        tls->abort();
    } else if(socket) {
        socket->disconnect(this);
        socket->abort();
    }
}

void QJDnsTcpStream::startTls(QJDnsTlsDriver *driver, const QString &server, quint16 port,
                              const QString &peerName, const QNetworkProxy &proxy,
                              const QByteArray &query, int responseLimit)
{
    if(!driver) {
        emit finished({}, QStringLiteral("DNS-over-TLS driver unavailable"));
        return;
    }
    tls = driver;
    connect(tls, &QJDnsTlsDriver::authenticated, this, [this, query]() {
        if(cancelled || authenticated)
            return;
        authenticated = true;
        tls->writePlain(frame(query));
    });
    connect(tls, &QJDnsTlsDriver::plaintext, this, [this, responseLimit](const QByteArray &data) {
        if(!authenticated) {
            emit finished({}, QStringLiteral("Unauthenticated DNS-over-TLS data"));
            return;
        }
        receive(data, responseLimit);
    });
    connect(tls, &QJDnsTlsDriver::failed, this, [this](const QString &error) {
        emit finished({}, error.isEmpty() ? QStringLiteral("DNS-over-TLS failure") : error);
    });
    tls->start(server, port, peerName, proxy);
}

void QJDnsTcpStream::start(const QString &server, quint16 port, const QByteArray &query,
                           int responseLimit, const QHostAddress &bindAddress, const QNetworkProxy &proxy)
{
    socket = new QTcpSocket(this);
    socket->setProxy(proxy);
    // Keep the UDP interface choice even when opening a separate TCP socket.
    if(!bindAddress.isNull() && bindAddress != QHostAddress::Any && bindAddress != QHostAddress::AnyIPv4
       && bindAddress != QHostAddress::AnyIPv6 && !socket->bind(bindAddress, 0))
    {
        emit finished({}, QStringLiteral("Cannot bind DNS-over-TCP socket: %1").arg(socket->errorString()));
        return;
    }
    socket->setReadBufferSize(responseLimit + 2);
    connect(socket, &QTcpSocket::connected, this, [this, query]() {
        const auto framed = frame(query);
        if(socket->write(framed) != framed.size())
            emit finished({}, QStringLiteral("Could not queue complete DNS-over-TCP request"));
    });
    connect(socket, &QTcpSocket::readyRead, this, [this, responseLimit]() {
        receive(socket->readAll(), responseLimit);
    });
    connectSocketError(socket, this, [this]() {
        emit finished({}, QStringLiteral("DNS-over-TCP socket: %1").arg(socket->errorString()));
    });
    connect(socket, &QTcpSocket::disconnected, this, [this]() {
        emit finished({}, QStringLiteral("DNS-over-TCP connection closed before receiving a complete response"));
    });
    socket->connectToHost(server, port);
}

void QJDnsTcpStream::receive(const QByteArray &data, int responseLimit)
{
    if(data.size() > responseLimit + 2 - received.size()) {
        emit finished({}, QStringLiteral("DNS stream response exceeds size limit"));
        return;
    }
    received += data;
    if(expected == -1 && received.size() >= 2) {
        expected = QJDnsWire::read16(received, 0);
        if(expected < 12 || expected > responseLimit) {
            emit finished({}, QStringLiteral("Invalid DNS stream frame length"));
            return;
        }
    }
    if(expected != -1 && received.size() >= expected + 2)
        emit finished(received.mid(2, expected), {});
}
