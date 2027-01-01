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
#include "xmpp_htmlelement.h"
#include "xmpp_message.h"
#include "xmpp_stream.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"
#include <QRegularExpression>
#include <QSet>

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
            ts_ = XMLHelper::parseXmppDateTime(child.attribute(QString::fromLatin1("stamp")));
        }
        child = child.nextSiblingElement();
    }
    return correct;
}

namespace {
constexpr int MaxVariants = 32;
constexpr int MaxText = 65536;
const QString clientNS = QStringLiteral("jabber:client");
const QString stylingNS = QStringLiteral("urn:xmpp:styling:0");

QString inheritedLanguage(QDomElement element)
{
    const auto ns = QStringLiteral("http://www.w3.org/XML/1998/namespace");
    for (; !element.isNull(); element = element.parentNode().toElement()) {
        if (element.hasAttributeNS(ns, QStringLiteral("lang")))
            return element.attributeNS(ns, QStringLiteral("lang"));
        if (element.hasAttribute(QStringLiteral("xml:lang")))
            return element.attribute(QStringLiteral("xml:lang"));
    }
    return {};
}

const QString xhtmlNS = QStringLiteral("http://www.w3.org/1999/xhtml");
const QString htmlImNS = QStringLiteral("http://jabber.org/protocol/xhtml-im");
constexpr int MaxParts = 256;

// Reject the entire formatted alternative on any unknown element or attribute.
// Never copy XML into the preview, even when the visible text looks harmless.
bool collectStyles(const QDomElement &parent, const QString &plain, QByteArray &styles, int mask, int depth, int &budget)
{
    if (depth > 12 || parent.hasAttributes())
        return false;
    for (auto node = parent.firstChild(); !node.isNull(); node = node.nextSibling()) {
        if (--budget < 0)
            return false;
        const auto element = node.toElement();
        if (node.isText() || node.isCDATASection() || isElementNS(element, xhtmlNS, QStringLiteral("br"))) {
            if (!element.isNull() && (element.hasAttributes() || element.hasChildNodes()))
                return false;
            const auto text = element.isNull() ? node.nodeValue() : QStringLiteral("\n");
            if (text.size() > plain.size() - styles.size() || QStringView(plain).mid(styles.size(), text.size()) != text)
                return false;
            styles.append(QByteArray(text.size(), char(mask)));
            continue;
        }
        if (element.namespaceURI() != xhtmlNS)
            return false;
        const auto tag = element.localName();
        int style = 0;
        if (tag == QLatin1String("strong") || tag == QLatin1String("b"))
            style = Forwarding::Strong;
        else if (tag == QLatin1String("em") || tag == QLatin1String("i"))
            style = Forwarding::Emphasis;
        else if (tag == QLatin1String("code"))
            style = Forwarding::Code;
        else if (tag != QLatin1String("span") && tag != QLatin1String("p"))
            return false;
        if (!collectStyles(element, plain, styles, mask | style, depth + 1, budget))
            return false;
    }
    return true;
}

bool validLanguage(const QString &tag)
{
    static const QRegularExpression pattern(QStringLiteral("^[a-zA-Z]{1,8}(?:-[a-zA-Z0-9]{1,8})*\\z"));
    return tag.isEmpty() || (tag.size() <= 63 && pattern.match(tag).hasMatch());
}
} // namespace

QByteArray Forwarding::textStyles(const Message &source)
{
    if (source.isNull() || !source.containsHTML() || source.bodyMap().size() != 1
        || source.body().isEmpty() || source.body().size() > MaxText)
        return {};
    const auto body = source.html().body();
    QByteArray styles;
    int budget = MaxParts;
    if (!isElementNS(body, xhtmlNS, QStringLiteral("body"))
        || !collectStyles(body, source.body(), styles, 0, 0, budget) || styles.size() != source.body().size()
        || styles.count(char(0)) == styles.size())
        return {};
    return styles;
}

bool Forwarding::setTextStyles(Message &quote, const QByteArray &styles)
{
    const auto text = quote.body();
    if (styles.isEmpty() || text.size() != styles.size() || text.size() > MaxText || quote.bodyMap().size() != 1)
        return false;
    QDomDocument doc;
    auto body = doc.createElementNS(xhtmlNS, QStringLiteral("body"));
    int budget = MaxParts;
    for (int i = 0; i < text.size();) {
        const int mask = styles.at(i);
        if (--budget < 0 || (mask & ~(Strong | Emphasis | Code)) || text.at(i).isLowSurrogate())
            return false;
        if (text.at(i) == '\n') {
            body.appendChild(doc.createElementNS(xhtmlNS, QStringLiteral("br")));
            ++i;
            continue;
        }
        auto parent = body;
        for (auto style : { Strong, Emphasis, Code }) {
            if (mask & style) {
                if (--budget < 0)
                    return false;
                const auto tag = style == Strong ? QStringLiteral("strong")
                    : style == Emphasis ? QStringLiteral("em") : QStringLiteral("code");
                parent = parent.appendChild(doc.createElementNS(xhtmlNS, tag)).toElement();
            }
        }
        const auto start = i++;
        while (i < text.size() && styles.at(i) == mask && text.at(i) != '\n')
            ++i;
        parent.appendChild(doc.createTextNode(text.mid(start, i - start)));
    }
    quote.setHTML(HTMLElement(body));
    return true;
}

Message Forwarding::projectMessage(const Message &source)
{
    if (source.isNull() || !validLanguage(source.lang()) || source.id().size() > 1024
        || source.from().full().size() > 3071)
        return {};
    Message quote;
    int remaining = MaxText;
    bool visible = false;
    for (bool subject : { false, true }) {
        const auto fields = subject ? source.subjectMap() : source.bodyMap();
        if (fields.size() > MaxVariants)
            return {};
        QSet<QString> seen;
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            const auto tag = it.key().toLower();
            if (!validLanguage(it.key()) || seen.contains(tag) || it.value().size() > remaining)
                return {};
            seen.insert(tag);
            remaining -= it.value().size();
            visible |= !it.value().trimmed().isEmpty();
            if (subject)
                quote.setSubject(it.value(), it.key());
            else
                quote.setBody(it.value(), it.key());
        }
    }
    if (!visible)
        return {};
    quote.setLang(source.lang());
    quote.setFrom(source.from());
    quote.setId(source.id());
    quote.setOriginId({});
    quote.setStylingDisabled(source.stylingDisabled());
    if (source.containsHTML())
        setTextStyles(quote, textStyles(source));
    return quote;
}

// A manual forward is a claim made by the outer sender. Never run the
// transport parser, encryption or stanza subscribers on the quoted content.
Forwarding Forwarding::quotedMessage(const QDomElement &wrapper)
{
    QDomElement message;
    QDateTime delay;
    for (auto e = wrapper.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        if (isElementNS(e, xmlns_delay, QStringLiteral("delay"))) {
            const auto stamp = e.attribute(QStringLiteral("stamp"));
            if (delay.isValid() || !e.firstChildElement().isNull())
                return {};
            delay = XMLHelper::parseXmppDateTime(stamp);
            if (!delay.isValid())
                return {};
        } else if (message.isNull() && isElementNS(e, clientNS, QStringLiteral("message"))) {
            message = e;
        } else {
            return {};
        }
    }
    if (message.isNull())
        return {};

    Message source;
    source.setLang(inheritedLanguage(message));
    source.setFrom(Jid(message.attribute(QStringLiteral("from"))));
    source.setId(message.attribute(QStringLiteral("id")));
    int count = 0;
    QDomElement html;
    for (auto e = message.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        if (isElementNS(e, xmlns_forward, QStringLiteral("forwarded")))
            return {};
        if (isElementNS(e, htmlImNS, QStringLiteral("html"))) {
            if (!html.isNull())
                return {};
            html = e;
            continue;
        }
        if (isElementNS(e, stylingNS, QStringLiteral("unstyled"))) {
            source.setStylingDisabled(true);
            continue;
        }
        const bool subject = isElementNS(e, clientNS, QStringLiteral("subject"));
        if (!subject && !isElementNS(e, clientNS, QStringLiteral("body")))
            continue;
        if (!e.firstChildElement().isNull() || ++count > MaxVariants * 2)
            return {};
        const auto lang = inheritedLanguage(e);
        if ((subject ? source.subjectMap() : source.bodyMap()).contains(lang))
            return {};
        if (subject)
            source.setSubject(e.text(), lang);
        else
            source.setBody(e.text(), lang);
    }
    auto quote = projectMessage(source);
    if (quote.isNull())
        return {};
    const auto body = html.firstChildElement();
    if (isElementNS(body, xhtmlNS, QStringLiteral("body")) && body.nextSiblingElement().isNull()
        && !html.hasAttributes() && quote.bodyMap().size() == 1) {
        // Bound traversal before importing any untrusted subtree.
        QByteArray styles;
        int budget = MaxParts;
        if (collectStyles(body, quote.body(), styles, 0, 0, budget) && styles.count(char(0)) != styles.size())
            setTextStyles(quote, styles);
    }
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
    if (isCarbons()) {
        e.appendChild(msg_.toStanza(stream).element());
        return e;
    }
    const auto quote = projectMessage(msg_);
    if (quote.isNull())
        return {};
    auto inner = stream->doc().createElementNS(clientNS, QStringLiteral("message"));
    if (!quote.from().isEmpty())
        inner.setAttribute(QStringLiteral("from"), quote.from().full());
    if (!quote.id().isEmpty())
        inner.setAttribute(QStringLiteral("id"), quote.id());
    // Reset inherited language when the outer message has a different default.
    inner.setAttribute(QStringLiteral("xml:lang"), quote.lang());
    for (bool subject : { true, false }) {
        const auto fields = subject ? quote.subjectMap() : quote.bodyMap();
        for (auto it = fields.cbegin(); it != fields.cend(); ++it) {
            auto field = stream->doc().createElementNS(clientNS, subject ? QStringLiteral("subject") : QStringLiteral("body"));
            if (it.key() != quote.lang())
                field.setAttribute(QStringLiteral("xml:lang"), it.key());
            field.appendChild(stream->doc().createTextNode(it.value()));
            inner.appendChild(field);
        }
    }
    if (quote.containsHTML()) {
        auto html = stream->doc().createElementNS(htmlImNS, QStringLiteral("html"));
        html.appendChild(stream->doc().importNode(quote.html().body(), true));
        inner.appendChild(html);
    }
    if (quote.stylingDisabled())
        inner.appendChild(stream->doc().createElementNS(stylingNS, QStringLiteral("unstyled")));
    e.appendChild(inner);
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
