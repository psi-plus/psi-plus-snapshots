/*
 * tlshandler.cpp - abstract wrapper for TLS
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

#include "qca.h"
#include "xmpp.h"

#include <QTimer>
#include <QUrl>

using namespace XMPP;

static bool matchesXmppService(const QCA::CertificateChain &chain, QString host)
{
    if (chain.isEmpty() || host.isEmpty() || host.contains(QChar(0)) || host.contains(QLatin1Char('*')))
        return false;
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'))) {
        host = host.mid(1, host.size() - 2);
        if (QHostAddress(host).protocol() != QAbstractSocket::IPv6Protocol)
            return false;
    }
    const auto cert = chain.primary();
    const QHostAddress address(host);
    if (!address.isNull()) {
        const auto ips = cert.subjectInfo().values(QCA::IPAddress);
        for (const auto &ip : ips)
            if (QHostAddress(ip) == address)
                return true;
        return false;
    }
    const auto domain = QString::fromLatin1(QUrl::toAce(host));
    if (domain.isEmpty())
        return false;
#if QCA_VERSION >= QCA_VERSION_CHECK(3, 5, 4)
    // XEP-0368 uses the same service identity for Direct TLS and STARTTLS.
    if (cert.matchesServiceIdentity(domain, QStringLiteral("_xmpp-client")))
        return true;
#else
    // Older QCA exposes DNS SANs, but its host matcher also accepts CommonName.
    const auto names = cert.subjectInfo().values(QCA::DNS);
    const auto dot = domain.indexOf(QLatin1Char('.'));
    for (const auto &name : names) {
        if (name.compare(domain, Qt::CaseInsensitive) == 0
            || (dot > 0 && name.startsWith(QStringLiteral("*."))
                && name.mid(1).compare(domain.mid(dot), Qt::CaseInsensitive) == 0))
            return true;
    }
#endif
    const Jid reference(host);
    const auto addresses = cert.subjectInfo().values(QCA::XMPP);
    for (const auto &value : addresses) {
        const Jid presented(value);
        if (reference.isValid() && presented.isValid() && reference.compare(presented))
            return true;
    }
    return false;
}

TLSHandler::TLSHandler(QObject *parent) : QObject(parent) { }

TLSHandler::~TLSHandler() { }

//----------------------------------------------------------------------------
// QCATLSHandler
//----------------------------------------------------------------------------
class QCATLSHandler::Private {
public:
    std::unique_ptr<QCA::TLS> ownedTls;
    QCA::TLS                 *tls = nullptr;
    int                       state, err;
    QString                   host;
    bool                      internalHostMatch;
};

QCATLSHandler::QCATLSHandler(QCA::TLS *parent) : TLSHandler(parent)
{
    d      = new Private;
    d->tls = parent;
    init();
}

QCATLSHandler::QCATLSHandler(std::unique_ptr<QCA::TLS> tls, QObject *parent) : TLSHandler(parent)
{
    d           = new Private;
    d->ownedTls = std::move(tls);
    d->tls      = d->ownedTls.get();
    init();
}

QCATLSHandler::~QCATLSHandler() { delete d; }

void QCATLSHandler::init()
{
    connect(d->tls, SIGNAL(handshaken()), SLOT(tls_handshaken()));
    connect(d->tls, SIGNAL(readyRead()), SLOT(tls_readyRead()));
    connect(d->tls, SIGNAL(readyReadOutgoing()), SLOT(tls_readyReadOutgoing()));
    connect(d->tls, SIGNAL(closed()), SLOT(tls_closed()));
    connect(d->tls, SIGNAL(error()), SLOT(tls_error()));
    d->state             = 0;
    d->err               = -1;
    d->internalHostMatch = false;
}

QCATLSHandler *QCATLSHandler::createOwned(QObject *parent)
{
    return new QCATLSHandler(std::make_unique<QCA::TLS>(), parent);
}

void QCATLSHandler::setXMPPCertCheck(bool enable) { d->internalHostMatch = enable; }
bool QCATLSHandler::XMPPCertCheck() { return d->internalHostMatch; }
bool QCATLSHandler::certMatchesHostname()
{
    return d->internalHostMatch && matchesXmppService(d->tls->peerCertificateChain(), d->host);
}

QCA::TLS::IdentityResult QCATLSHandler::peerIdentityResult() const
{
    const auto result = d->tls->peerIdentityResult();
    if (!d->internalHostMatch || (result != QCA::TLS::Valid && result != QCA::TLS::HostMismatch))
        return result;
    return matchesXmppService(d->tls->peerCertificateChain(), d->host) ? QCA::TLS::Valid : QCA::TLS::HostMismatch;
}

bool QCATLSHandler::peerIdentityValid() const { return peerIdentityResult() == QCA::TLS::Valid; }

QCA::TLS *QCATLSHandler::tls() const { return d->tls; }

int QCATLSHandler::tlsError() const { return d->err; }

void QCATLSHandler::reset()
{
    d->tls->reset();
    d->state = 0;
}

void QCATLSHandler::startClient(const QString &host)
{
    d->state = 0;
    d->err   = -1;
    // QCA also uses the verification name for SNI. Both Direct TLS and
    // STARTTLS receive the JID domain here, independently of the SRV target.
    if (d->internalHostMatch) {
        d->host = host;
#if QCA_VERSION >= QCA_VERSION_CHECK(3, 5, 4)
        // Optional on providers that lack ALPN support.
        d->tls->setApplicationProtocols({QByteArrayLiteral("xmpp-client")});
#endif
        // RFC 6066 excludes IP literals from the server_name extension.
        if (host.startsWith(QLatin1Char('[')) || !QHostAddress(host).isNull()) {
            d->tls->startClient(QString());
            return;
        }
    }
    d->tls->startClient(host);
}

void QCATLSHandler::write(const QByteArray &a) { d->tls->write(a); }

void QCATLSHandler::writeIncoming(const QByteArray &a) { d->tls->writeIncoming(a); }

void QCATLSHandler::continueAfterHandshake()
{
    if (d->state == 2) {
        d->tls->continueAfterStep();
        emit success();
        d->state = 3;
    }
}

void QCATLSHandler::tls_handshaken()
{
    d->state = 2;
    emit tlsHandshaken();
}

void QCATLSHandler::tls_readyRead() { emit readyRead(d->tls->read()); }

void QCATLSHandler::tls_readyReadOutgoing()
{
    int        plainBytes;
    QByteArray buf = d->tls->readOutgoing(&plainBytes);
    emit       readyReadOutgoing(buf, plainBytes);
}

void QCATLSHandler::tls_closed() { emit closed(); }

void QCATLSHandler::tls_error()
{
    d->err   = d->tls->errorCode();
    d->state = 0;
    emit fail();
}
