/*
 * xmpp_carbons.cpp - Message Carbons (XEP-0280)
 * Copyright (C) 2019  Aleksey Andreev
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
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 *
 */

#include <QDomElement>
#include <QPointer>

#include "xmpp_carbons.h"
#include "xmpp_client.h"
#include "xmpp_forwarding.h"
#include "xmpp_message.h"
#include "xmpp_task.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"

namespace XMPP {

static const QString xmlns_carbons(QStringLiteral("urn:xmpp:carbons:2"));

static const QString xmlns_forward(QStringLiteral("urn:xmpp:forward:0"));

static bool isOwnCarbon(const QDomElement &root, const Client *client)
{
    if (!client || root.tagName() != QLatin1String("message"))
        return false;

    const Jid from(root.attribute(QStringLiteral("from")));
    const Jid to(root.attribute(QStringLiteral("to")));
    const Jid own = client->jid();
    if (!from.isValid() || !to.isValid() || !own.isValid() || !from.resource().isEmpty())
        return false;

    return from.bare() == own.bare() && to.bare() == own.bare();
}

class CarbonsSubscriber : public JT_PushMessage::Subscriber {
public:
    bool xmlEvent(const QDomElement &root, QDomElement &e, Client *client, int userData, bool nested) override;
    bool messageEvent(Message &msg, int userData, bool nested) override;

private:
    Forwarding frw;
};

class JT_MessageCarbons : public Task {
    Q_OBJECT

public:
    JT_MessageCarbons(Task *parent);

    void enable();
    void disable();

    void onGo() override;
    bool take(const QDomElement &e) override;

private:
    QDomElement iq;
};

//----------------------------------------------------------------------------
// JT_MessageCarbons
//----------------------------------------------------------------------------
JT_MessageCarbons::JT_MessageCarbons(Task *parent) : Task(parent) { }

void JT_MessageCarbons::enable()
{
    iq                 = createIQ(doc(), QString::fromLatin1("set"), QString(), id());
    QDomElement enable = doc()->createElement(QString::fromLatin1("enable"));
    enable.setAttribute(QString::fromLatin1("xmlns"), xmlns_carbons);
    iq.appendChild(enable);
}

void JT_MessageCarbons::disable()
{
    iq                  = createIQ(doc(), QString::fromLatin1("set"), QString(), id());
    QDomElement disable = doc()->createElement(QString::fromLatin1("disable"));
    disable.setAttribute(QString::fromLatin1("xmlns"), xmlns_carbons);
    iq.appendChild(disable);
}

void JT_MessageCarbons::onGo()
{
    if (!iq.isNull())
        send(iq);
}

bool JT_MessageCarbons::take(const QDomElement &e)
{
    if (iqVerify(e, Jid(), id())) {
        if (e.attribute(QString::fromLatin1("type")) != QString::fromLatin1("result"))
            setError(e);
        else
            setSuccess();
        return true;
    }
    return false;
}

//--------------------------------------------------
// class CarbonsSubscriber
//--------------------------------------------------

bool CarbonsSubscriber::xmlEvent(const QDomElement &root, QDomElement &e, Client *client, int userData, bool nested)
{
    bool drop = false;
    frw.setType(Forwarding::ForwardedNone);
    if (!nested) {
        if (isOwnCarbon(root, client)) {
            QDomElement child = e.firstChildElement();
            while (!child.isNull()) {
                if (frw.fromXml(child, client)) {
                    frw.setType(static_cast<Forwarding::Type>(userData));
                    break;
                }
                child = child.nextSiblingElement();
            }
        } else {
            drop = true;
        }
        e = QDomElement();
    }
    return drop;
}

bool CarbonsSubscriber::messageEvent(Message &msg, int userData, bool nested)
{
    Q_UNUSED(userData)
    if (!nested && frw.type() != Forwarding::ForwardedNone) {
        msg.setForwarded(frw);
        frw.setType(Forwarding::ForwardedNone);
    }
    return false;
}

//--------------------------------------------------
// class CarbonsManager
//--------------------------------------------------

class CarbonsManager::Private {
public:
    void subscribe()
    {
        push_m->subscribeXml(sbs.get(), QString::fromLatin1("received"), xmlns_carbons,
                             Forwarding::ForwardedCarbonsReceived);
        push_m->subscribeXml(sbs.get(), QString::fromLatin1("sent"), xmlns_carbons, Forwarding::ForwardedCarbonsSent);
        push_m->subscribeMessage(sbs.get(), 0);
        subscribed = true;
    }

    void unsubscribe()
    {
        push_m->unsubscribeXml(sbs.get(), QString::fromLatin1("received"), xmlns_carbons);
        push_m->unsubscribeXml(sbs.get(), QString::fromLatin1("sent"), xmlns_carbons);
        push_m->unsubscribeMessage(sbs.get());
        subscribed = false;
    }

    QPointer<JT_PushMessage>           push_m;
    std::unique_ptr<CarbonsSubscriber> sbs;
    QPointer<JT_MessageCarbons>        pending;
    bool                               requested  = false;
    bool                               enabled    = false;
    bool                               subscribed = false;
};

CarbonsManager::CarbonsManager(JT_PushMessage *push_m) : QObject(push_m), d(new Private)
{
    d->push_m = push_m;
    d->sbs.reset(new CarbonsSubscriber());
    connect(push_m->client(), &Client::disconnected, this, [this]() {
        if (d->pending) {
            d->pending->safeDelete();
            d->pending.clear();
        }
        if (d->subscribed)
            d->unsubscribe();
        d->requested = d->enabled = false;
    });
}

CarbonsManager::~CarbonsManager()
{
    if (d->pending)
        d->pending->safeDelete();
    if (d->push_m && d->subscribed)
        d->unsubscribe();
}

QDomElement CarbonsManager::forwardedMessage(const QDomElement &stanza) const
{
    if (!d->push_m || !isOwnCarbon(stanza, d->push_m->client()))
        return {};

    for (auto carbon = stanza.firstChildElement(); !carbon.isNull(); carbon = carbon.nextSiblingElement()) {
        const auto name = carbon.tagName();
        if (carbon.namespaceURI() != xmlns_carbons
            || (name != QLatin1String("received") && name != QLatin1String("sent"))) {
            continue;
        }

        for (auto forwarded = carbon.firstChildElement(); !forwarded.isNull();
             forwarded      = forwarded.nextSiblingElement()) {
            if (forwarded.tagName() != QLatin1String("forwarded") || forwarded.namespaceURI() != xmlns_forward) {
                continue;
            }
            for (auto message = forwarded.firstChildElement(); !message.isNull();
                 message      = message.nextSiblingElement()) {
                if (message.tagName() == QLatin1String("message"))
                    return message;
            }
        }
    }
    return {};
}

QDomElement CarbonsManager::privateElement(QDomDocument &doc)
{
    return doc.createElementNS(xmlns_carbons, QString::fromLatin1("private"));
}

void CarbonsManager::setEnabled(bool enable)
{
    d->requested = enable;
    auto *client = d->push_m->client();
    if (d->pending || d->enabled == enable || !client->hasStream() || !client->isActive())
        return;

    auto *task = new JT_MessageCarbons(client->rootTask());
    d->pending = task;
    if (enable) {
        // The server can send carbons before its IQ result reaches us.
        d->subscribe();
        task->enable();
    } else {
        task->disable();
    }
    connect(task, &Task::finished, this, [this, task, enable]() {
        if (d->pending != task)
            return;
        d->pending.clear();
        if (task->success())
            d->enabled = enable;
        if (!d->enabled)
            d->unsubscribe();
        if (d->requested != enable)
            setEnabled(d->requested);
        emit finished();
    });
    task->go(true);
}

bool CarbonsManager::isEnabled() const { return d->enabled; }

} // namespace XMPP

#include "xmpp_carbons.moc"
