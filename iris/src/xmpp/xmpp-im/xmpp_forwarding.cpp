/*
 * xmpp_forwarding.cpp - Stanza Forwarding (XEP-0297)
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

#include "xmpp_forwarding.h"
#include "xmpp_client.h"
#include "xmpp_message.h"
#include "xmpp_stream.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"

namespace XMPP {

static const QString xmlns_forward(QStringLiteral("urn:xmpp:forward:0"));
static const QString xmlns_delay(QStringLiteral("urn:xmpp:delay"));

//--------------------------------------------------
// class Forwarding
//--------------------------------------------------

Forwarding::Forwarding() : type_(ForwardedNone) { }

Forwarding::Forwarding(const Forwarding &other) : type_(other.type_), ts_(other.ts_), msg_(other.msg_) { }

Forwarding::~Forwarding() { }

Forwarding &Forwarding::operator=(const Forwarding &from)
{
    if (this != &from) {
        type_ = from.type_;
        ts_   = from.ts_;
        msg_  = from.msg_;
    }
    return *this;
}

Forwarding::Type Forwarding::type() const { return type_; }

void Forwarding::setType(Type type)
{
    if (type_ != type) {
        type_ = type;
        if (type == ForwardedNone) {
            ts_  = QDateTime();
            msg_ = Message();
        }
    }
}

bool Forwarding::isCarbons() const { return (type_ == ForwardedCarbonsSent || type_ == ForwardedCarbonsReceived); }

QDateTime Forwarding::timeStamp() const
{
    if (!ts_.isNull())
        return ts_;
    return msg_.timeStamp();
}

void Forwarding::setTimeStamp(const QDateTime &ts) { ts_ = ts; }

Message Forwarding::message() const { return msg_; }

void Forwarding::setMessage(const Message &msg) { msg_ = msg; }

bool Forwarding::fromXml(const QDomElement &e, Client *client)
{
    if (e.tagName() != QString::fromLatin1("forwarded") || e.namespaceURI() != xmlns_forward)
        return false;

    bool correct      = false;
    type_             = Forwarding::ForwardedNone;
    QDomElement child = e.firstChildElement();
    while (!child.isNull()) {
        if (child.tagName() == QString::fromLatin1("message")) {
            if (client->pushMessage()->processXmlSubscribers(child, client, true))
                break;
            Stanza  s = Stanza::fromXml(addCorrectNS(child));
            const auto *metadata = client->currentEncryptionMetadata(child);
            const bool allowSensitiveExtensions = !client->currentEncryptionMetadata()
                || (metadata && metadata->fullContentAuthenticated);
            Message msg;
            if (msg.fromStanza(s, client->manualTimeZoneOffset(), client->timeZoneOffset(), client->jingleManager(),
                               allowSensitiveExtensions)) {
                const auto eme
                    = childElementsByTagNameNS(child, QLatin1String("urn:xmpp:eme:0"), QLatin1String("encryption"));
                if (eme.count()) {
                    msg.setWasEncrypted(true);
                    msg.setEncryptionProtocol(eme.at(0).toElement().attribute(QLatin1String("namespace")));
                }
                if (client->pushMessage()->processMessageSubscribers(msg, true))
                    break;
                msg_    = msg;
                type_   = ForwardedMessage;
                correct = true;
            }
        } else if (child.tagName() == QString::fromLatin1("delay") && child.namespaceURI() == xmlns_delay) {
            ts_ = QDateTime::fromString(child.attribute(QString::fromLatin1("stamp")), Qt::ISODate);
        }
        child = child.nextSiblingElement();
    }
    return correct;
}

// A manual forward is a claim made by the outer sender. Never run the
// transport parser, encryption or stanza subscribers on the quoted content.
Forwarding Forwarding::quotedMessage(const QDomElement &wrapper)
{
    const auto client = QStringLiteral("jabber:client");
    QDomElement message;
    QDateTime   delay;
    for (auto e = wrapper.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        if (isElementNS(e, xmlns_delay, QStringLiteral("delay"))) {
            delay = QDateTime::fromString(e.attribute(QStringLiteral("stamp")), Qt::ISODateWithMs);
        } else if (message.isNull() && isElementNS(e, client, QStringLiteral("message"))) {
            message = e;
        } else {
            return {};
        }
    }
    if (message.isNull())
        return {};

    Message quote;
    for (auto e = message.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        if (!isElementNS(e, client, QStringLiteral("body")) || !e.firstChildElement().isNull())
            continue;
        QString lang = e.attributeNS(QStringLiteral("http://www.w3.org/XML/1998/namespace"), QStringLiteral("lang"));
        if (lang.isEmpty() || !(lang = XMLHelper::sanitizedLang(lang)).isEmpty())
            quote.setBody(e.text(), lang);
    }
    if (quote.body().isEmpty())
        return {};
    quote.setFrom(Jid(message.attribute(QStringLiteral("from"))));
    quote.setId(message.attribute(QStringLiteral("id")));
    quote.setOriginId({});

    Forwarding result;
    result.setType(ForwardedMessage);
    result.setTimeStamp(delay);
    result.setMessage(quote);
    return result;
}

QDomElement Forwarding::toXml(Stream *stream) const
{
    if (type_ == ForwardedNone || msg_.isNull())
        return QDomElement();

    QDomElement e = stream->doc().createElementNS(xmlns_forward, QStringLiteral("forwarded"));
    if (ts_.isValid()) {
        QDomElement delay = stream->doc().createElementNS(xmlns_delay, QStringLiteral("delay"));
        delay.setAttribute(QString::fromLatin1("stamp"), ts_.toUTC().toString(Qt::ISODateWithMs));
        e.appendChild(delay);
    }
    e.appendChild(msg_.toStanza(stream).element());
    return e;
}

//--------------------------------------------------
// class ForwardingManager
//--------------------------------------------------

class ForwardingManager::Private {
public:
    bool enabled = false;
};

ForwardingManager::ForwardingManager(JT_PushMessage *push_m) : QObject(push_m), d(new Private) { }

ForwardingManager::~ForwardingManager() = default;

void ForwardingManager::setEnabled(bool enabled) { d->enabled = enabled; }

bool ForwardingManager::isEnabled() const { return d->enabled; }

} // namespace XMPP
