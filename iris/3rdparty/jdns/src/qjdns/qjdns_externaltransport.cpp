/*
 * qjdns_externaltransport.cpp - asynchronous network-agnostic DNS transport
 * SPDX-License-Identifier: MIT
 */
#include "qjdns_externaltransport.h"
#include "qjdns_wire_p.h"

#include <QHash>
#include <QThread>
#include <QPointer>
#include <QTimer>

struct QJDnsExternalTransport::Private
{
    struct Request {
        QByteArray query;
        QTimer *timer = nullptr;
        bool dispatched = false;
    };
    QHash<int, Request *> pending;
    int timeoutMs = 12000;
};

QJDnsExternalTransport::QJDnsExternalTransport(QObject *parent)
    : QJDnsQueryTransport(parent), d(new Private)
{
}

QJDnsExternalTransport::~QJDnsExternalTransport()
{
    const auto ids = d->pending.keys();
    for(int id : ids)
        forget(id, true);
    delete d;
}

void QJDnsExternalTransport::setTimeout(int milliseconds)
{
    if(milliseconds > 0)
        d->timeoutMs = milliseconds;
}

void QJDnsExternalTransport::forget(int id, bool notifyCancel)
{
    Private::Request *r = d->pending.take(id);
    if(!r)
        return;
    r->timer->stop();
    r->timer->deleteLater();
    const bool dispatched = r->dispatched;
    delete r;
    if(notifyCancel && dispatched)
        emit requestCancelled(id);
}

void QJDnsExternalTransport::startRequest(int id, const QByteArray &dnsPacket)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if(d->pending.contains(id))
        return;
    auto *r = new Private::Request;
    r->query = dnsPacket;
    r->timer = new QTimer(this);
    r->timer->setSingleShot(true);
    d->pending.insert(id, r);

    // A cancelled ID may be reused before a deferred dispatch runs. The
    // timer is unique to this operation and also owns the queued callback.
    auto *timer = r->timer;
    connect(timer, &QTimer::timeout, this, [this, id, timer]() {
        auto *request = d->pending.value(id);
        if(!request || request->timer != timer)
            return;
        QPointer<QJDnsExternalTransport> guard(this);
        forget(id, true);
        if(guard)
            emit failed(id, QStringLiteral("External DNS request timed out"), Timeout);
    });
    const bool valid = dnsPacket.size() >= 12 && dnsPacket.size() <= QJDnsWire::MaxMessageSize;
    if(valid)
        timer->start(d->timeoutMs);
    // C resolver callbacks may occur inside jdns_step(): never reenter it.
    QTimer::singleShot(0, timer, [this, id, timer, valid]() {
        auto *request = d->pending.value(id);
        if(request && request->timer == timer)
        {
            if(!valid) {
                failRequest(id, QStringLiteral("Invalid DNS query length"), NetworkError);
                return;
            }
            request->dispatched = true;
            // A receiver may synchronously complete/cancel the request and
            // delete its storage before later receivers inspect the packet.
            const QByteArray packet = request->query;
            emit queryRequested(id, packet);
        }
    });
}

void QJDnsExternalTransport::cancelRequest(int id)
{
    Q_ASSERT(thread() == QThread::currentThread());
    forget(id, true);
}

void QJDnsExternalTransport::completeRequest(int id, const QByteArray &dnsResponse)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if(!d->pending.contains(id))
        return;
    forget(id, false);
    emit responseReady(id, dnsResponse);
}

void QJDnsExternalTransport::failRequest(int id, const QString &reason, Failure kind)
{
    Q_ASSERT(thread() == QThread::currentThread());
    if(!d->pending.contains(id))
        return;
    forget(id, false);
    emit failed(id, reason, kind);
}
