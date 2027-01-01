/*
 * types.cpp - IM data types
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

#include "im.h"
#include "jingle.h"
#include "xmpp/xmpp-core/protocol.h"
#include "xmpp_bitsofbinary.h"
#include "xmpp_captcha.h"
#include "xmpp_carbons.h"
#include "xmpp_features.h"
#include "xmpp_forwarding.h"
#include <QRegularExpression>
#include "xmpp_ibb.h"
#include "xmpp_reference.h"
#include "xmpp_rtt_xml_p.h"
#include "xmpp_xmlcommon.h"

#include <QList>
#include <QMap>

#include <optional>

#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
#include <QTimeZone>
#endif

#define NS_XML "http://www.w3.org/XML/1998/namespace"

namespace XMPP {
QString HASH_NS = QStringLiteral("urn:xmpp:hashes:2");
//----------------------------------------------------------------------------
// Url
//----------------------------------------------------------------------------
class Url::Private {
public:
    QString url;
    QString desc;
};

//! \brief Construct Url object with a given URL and Description.
//!
//! This function will construct a Url object.
//! \param QString - url (default: empty string)
//! \param QString - description of url (default: empty string)
//! \sa setUrl() setDesc()
Url::Url(const QString &url, const QString &desc)
{
    d       = new Private;
    d->url  = url;
    d->desc = desc;
}

//! \brief Construct Url object.
//!
//! Overloaded constructor which will constructs a exact copy of the Url object that was passed to the constructor.
//! \param Url - Url Object
Url::Url(const Url &from)
{
    d     = new Private;
    *this = from;
}

//! \brief operator overloader needed for d pointer (Internel).
Url &Url::operator=(const Url &from)
{
    *d = *from.d;
    return *this;
}

//! \brief destroy Url object.
Url::~Url() { delete d; }

//! \brief Get url information.
//!
//! Returns url information.
QString Url::url() const { return d->url; }

//! \brief Get Description information.
//!
//! Returns desction of the URL.
QString Url::desc() const { return d->desc; }

//! \brief Set Url information.
//!
//! Set url information.
//! \param url - url string (eg: http://psi.affinix.com/)
void Url::setUrl(const QString &url) { d->url = url; }

//! \brief Set Description information.
//!
//! Set description of the url.
//! \param desc - description of url
void Url::setDesc(const QString &desc) { d->desc = desc; }

//----------------------------------------------------------------------------
// Address
//----------------------------------------------------------------------------

//! \brief Construct Address object with a given Type and Jid.
//!
//! This function will construct a Address object.
//! \param Type - type (default: Unknown)
//! \param Jid - specify address (default: empty string)
//! \sa setType() setJid()
Address::Address(Type type, const Jid &jid) : v_jid(jid), v_delivered(false), v_type(type) { }

Address::Address(const QDomElement &e) : v_delivered(false) { fromXml(e); }

void Address::fromXml(const QDomElement &t)
{
    setJid(t.attribute("jid"));
    setUri(t.attribute("uri"));
    setNode(t.attribute("node"));
    setDesc(t.attribute("desc"));
    setDelivered(t.attribute("delivered") == "true");
    QString type = t.attribute("type");
    if (type == "to")
        setType(To);
    else if (type == "cc")
        setType(Cc);
    else if (type == "bcc")
        setType(Bcc);
    else if (type == "replyto")
        setType(ReplyTo);
    else if (type == "replyroom")
        setType(ReplyRoom);
    else if (type == "noreply")
        setType(NoReply);
    else if (type == "ofrom")
        setType(OriginalFrom);
    else if (type == "oto")
        setType(OriginalTo);
}

QDomElement Address::toXml(Stanza &s) const
{
    QDomElement e = s.createElement("http://jabber.org/protocol/address", "address");
    if (!jid().isEmpty())
        e.setAttribute("jid", jid().full());
    if (!uri().isEmpty())
        e.setAttribute("uri", uri());
    if (!node().isEmpty())
        e.setAttribute("node", node());
    if (!desc().isEmpty())
        e.setAttribute("desc", desc());
    if (delivered())
        e.setAttribute("delivered", "true");
    switch (type()) {
    case To:
        e.setAttribute("type", "to");
        break;
    case Cc:
        e.setAttribute("type", "cc");
        break;
    case Bcc:
        e.setAttribute("type", "bcc");
        break;
    case ReplyTo:
        e.setAttribute("type", "replyto");
        break;
    case ReplyRoom:
        e.setAttribute("type", "replyroom");
        break;
    case NoReply:
        e.setAttribute("type", "noreply");
        break;
    case OriginalFrom:
        e.setAttribute("type", "ofrom");
        break;
    case OriginalTo:
        e.setAttribute("type", "oto");
        break;
    case Unknown:
        // Add nothing
        break;
    }
    return e;
}

//! \brief Get Jid information.
//!
//! Returns jid information.
const Jid &Address::jid() const { return v_jid; }

//! \brief Get Uri information.
//!
//! Returns desction of the Address.
const QString &Address::uri() const { return v_uri; }

//! \brief Get Node information.
//!
//! Returns node of the Address.
const QString &Address::node() const { return v_node; }

//! \brief Get Description information.
//!
//! Returns desction of the Address.
const QString &Address::desc() const { return v_desc; }

//! \brief Get Delivered information.
//!
//! Returns delivered of the Address.
bool Address::delivered() const { return v_delivered; }

//! \brief Get Type information.
//!
//! Returns type of the Address.
Address::Type Address::type() const { return v_type; }

//! \brief Set Address information.
//!
//! Set jid information.
//! \param jid - jid
void Address::setJid(const Jid &jid) { v_jid = jid; }

//! \brief Set Address information.
//!
//! Set uri information.
//! \param uri - url string (eg: http://psi.affinix.com/)
void Address::setUri(const QString &uri) { v_uri = uri; }

//! \brief Set Node information.
//!
//! Set node information.
//! \param node - node string
void Address::setNode(const QString &node) { v_node = node; }

//! \brief Set Description information.
//!
//! Set description of the url.
//! \param desc - description of url
void Address::setDesc(const QString &desc) { v_desc = desc; }

//! \brief Set delivered information.
//!
//! Set delivered information.
//! \param delivered - delivered flag
void Address::setDelivered(bool delivered) { v_delivered = delivered; }

//! \brief Set Type information.
//!
//! Set type information.
//! \param type - type
void Address::setType(Type type) { v_type = type; }

//----------------------------------------------------------------------------
// RosterExchangeItem
//----------------------------------------------------------------------------

RosterExchangeItem::RosterExchangeItem(const Jid &jid, const QString &name, const QStringList &groups, Action action) :
    jid_(jid), name_(name), groups_(groups), action_(action)
{
}

RosterExchangeItem::RosterExchangeItem(const QDomElement &el) : action_(Add) { fromXml(el); }

const Jid &RosterExchangeItem::jid() const { return jid_; }

RosterExchangeItem::Action RosterExchangeItem::action() const { return action_; }

const QString &RosterExchangeItem::name() const { return name_; }

const QStringList &RosterExchangeItem::groups() const { return groups_; }

bool RosterExchangeItem::isNull() const { return jid_.isEmpty(); }

void RosterExchangeItem::setJid(const Jid &jid) { jid_ = jid; }

void RosterExchangeItem::setAction(Action action) { action_ = action; }

void RosterExchangeItem::setName(const QString &name) { name_ = name; }

void RosterExchangeItem::setGroups(const QStringList &groups) { groups_ = groups; }

QDomElement RosterExchangeItem::toXml(Stanza &s) const
{
    QDomElement e = s.createElement("http://jabber.org/protocol/rosterx", "item");
    e.setAttribute("jid", jid().full());
    if (!name().isEmpty())
        e.setAttribute("name", name());
    switch (action()) {
    case Add:
        e.setAttribute("action", "add");
        break;
    case Delete:
        e.setAttribute("action", "delete");
        break;
    case Modify:
        e.setAttribute("action", "modify");
        break;
    }
    for (const QString &group : groups_) {
        e.appendChild(s.createTextElement("http://jabber.org/protocol/rosterx", "group", group));
    }
    return e;
}

void RosterExchangeItem::fromXml(const QDomElement &e)
{
    setJid(e.attribute("jid"));
    setName(e.attribute("name"));
    if (e.attribute("action") == "delete") {
        setAction(Delete);
    } else if (e.attribute("action") == "modify") {
        setAction(Modify);
    } else {
        setAction(Add);
    }
    QDomNodeList nl = e.childNodes();
    for (int n = 0; n < nl.count(); ++n) {
        QDomElement g = nl.item(n).toElement();
        if (!g.isNull() && g.tagName() == "group") {
            groups_ += g.text();
        }
    }
}

//----------------------------------------------------------------------------
// MUCItem
//----------------------------------------------------------------------------
MUCItem::MUCItem(Role r, Affiliation a) : affiliation_(a), role_(r) { }

MUCItem::MUCItem(const QDomElement &el) : affiliation_(UnknownAffiliation), role_(UnknownRole) { fromXml(el); }

void MUCItem::setNick(const QString &n) { nick_ = n; }

void MUCItem::setJid(const Jid &j) { jid_ = j; }

void MUCItem::setAffiliation(Affiliation a) { affiliation_ = a; }

void MUCItem::setRole(Role r) { role_ = r; }

void MUCItem::setActor(const Actor &a) { actor_ = a; }

void MUCItem::setReason(const QString &r) { reason_ = r; }

const QString &MUCItem::nick() const { return nick_; }

const Jid &MUCItem::jid() const { return jid_; }

MUCItem::Affiliation MUCItem::affiliation() const { return affiliation_; }

MUCItem::Role MUCItem::role() const { return role_; }

const MUCItem::Actor &MUCItem::actor() const { return actor_; }

const QString &MUCItem::reason() const { return reason_; }

void MUCItem::fromXml(const QDomElement &e)
{
    if (e.tagName() != QLatin1String("item"))
        return;

    jid_  = Jid(e.attribute("jid"));
    nick_ = e.attribute(QLatin1String("nick"));

    // Affiliation
    if (e.attribute(QLatin1String("affiliation")) == QLatin1String("owner")) {
        affiliation_ = Owner;
    } else if (e.attribute(QLatin1String("affiliation")) == QLatin1String("admin")) {
        affiliation_ = Admin;
    } else if (e.attribute(QLatin1String("affiliation")) == QLatin1String("member")) {
        affiliation_ = Member;
    } else if (e.attribute(QLatin1String("affiliation")) == QLatin1String("outcast")) {
        affiliation_ = Outcast;
    } else if (e.attribute(QLatin1String("affiliation")) == QLatin1String("none")) {
        affiliation_ = NoAffiliation;
    }

    // Role
    if (e.attribute(QLatin1String("role")) == QLatin1String("moderator")) {
        role_ = Moderator;
    } else if (e.attribute(QLatin1String("role")) == QLatin1String("participant")) {
        role_ = Participant;
    } else if (e.attribute(QLatin1String("role")) == QLatin1String("visitor")) {
        role_ = Visitor;
    } else if (e.attribute(QLatin1String("role")) == QLatin1String("none")) {
        role_ = NoRole;
    }

    for (QDomElement i = e.firstChildElement(); !i.isNull(); i = i.nextSiblingElement()) {
        if (i.tagName() == QLatin1String("actor")) {
            actor_.jid  = Jid(i.attribute(QLatin1String("jid")));
            actor_.nick = i.attribute(QLatin1String("nick"));
        } else if (i.tagName() == QLatin1String("reason"))
            reason_ = i.text();
    }
}

QDomElement MUCItem::toXml(QDomDocument &d)
{
    QDomElement e = d.createElement("item");

    if (!nick_.isEmpty())
        e.setAttribute("nick", nick_);

    if (!jid_.isEmpty())
        e.setAttribute("jid", jid_.full());

    if (!reason_.isEmpty())
        e.appendChild(textTag(&d, "reason", reason_));

    switch (affiliation_) {
    case NoAffiliation:
        e.setAttribute("affiliation", "none");
        break;
    case Owner:
        e.setAttribute("affiliation", "owner");
        break;
    case Admin:
        e.setAttribute("affiliation", "admin");
        break;
    case Member:
        e.setAttribute("affiliation", "member");
        break;
    case Outcast:
        e.setAttribute("affiliation", "outcast");
        break;
    default:
        break;
    }
    switch (role_) {
    case NoRole:
        e.setAttribute("role", "none");
        break;
    case Moderator:
        e.setAttribute("role", "moderator");
        break;
    case Participant:
        e.setAttribute("role", "participant");
        break;
    case Visitor:
        e.setAttribute("role", "visitor");
        break;
    default:
        break;
    }

    return e;
}

bool MUCItem::Actor::operator==(const Actor &o) const
{
    return ((!jid.isValid() && !o.jid.isValid()) || jid.compare(o.jid, true)) && (nick == o.nick);
}

bool MUCItem::operator==(const MUCItem &o) const
{
    return !nick_.compare(o.nick_) && ((!jid_.isValid() && !o.jid_.isValid()) || jid_.compare(o.jid_, true))
        && (actor_ == o.actor_) && affiliation_ == o.affiliation_ && role_ == o.role_ && !reason_.compare(o.reason_);
}

//----------------------------------------------------------------------------
// MUCInvite
//----------------------------------------------------------------------------

MUCInvite::MUCInvite() : cont_(false) { }

MUCInvite::MUCInvite(const Jid &to, const QString &reason) : to_(to), reason_(reason), cont_(false) { }

MUCInvite::MUCInvite(const QDomElement &e) : cont_(false) { fromXml(e); }

const Jid &MUCInvite::from() const { return from_; }

void MUCInvite::setFrom(const Jid &j) { from_ = j; }

const Jid &MUCInvite::to() const { return to_; }

void MUCInvite::setTo(const Jid &j) { to_ = j; }

const QString &MUCInvite::reason() const { return reason_; }

void MUCInvite::setReason(const QString &r) { reason_ = r; }

bool MUCInvite::cont() const { return cont_; }

void MUCInvite::setCont(bool b) { cont_ = b; }

void MUCInvite::fromXml(const QDomElement &e)
{
    if (e.tagName() != "invite")
        return;

    from_ = e.attribute("from");
    to_   = e.attribute("to");
    for (QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if (i.isNull())
            continue;

        if (i.tagName() == "continue")
            cont_ = true;
        else if (i.tagName() == "reason")
            reason_ = i.text();
    }
}

QDomElement MUCInvite::toXml(QDomDocument &d) const
{
    QDomElement invite = d.createElement("invite");
    if (!to_.isEmpty()) {
        invite.setAttribute("to", to_.full());
    }
    if (!from_.isEmpty()) {
        invite.setAttribute("from", from_.full());
    }
    if (!reason_.isEmpty()) {
        invite.appendChild(textTag(&d, "reason", reason_));
    }
    if (cont_) {
        invite.appendChild(d.createElement("continue"));
    }
    return invite;
}

bool MUCInvite::isNull() const { return to_.isEmpty() && from_.isEmpty(); }

//----------------------------------------------------------------------------
// MUCDecline
//----------------------------------------------------------------------------

MUCDecline::MUCDecline() { }

MUCDecline::MUCDecline(const QDomElement &e) { fromXml(e); }

const Jid &MUCDecline::from() const { return from_; }

void MUCDecline::setFrom(const Jid &j) { from_ = j; }

const Jid &MUCDecline::to() const { return to_; }

void MUCDecline::setTo(const Jid &j) { to_ = j; }

const QString &MUCDecline::reason() const { return reason_; }

void MUCDecline::setReason(const QString &r) { reason_ = r; }

void MUCDecline::fromXml(const QDomElement &e)
{
    if (e.tagName() != "decline")
        return;

    from_ = e.attribute("from");
    to_   = e.attribute("to");
    for (QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if (i.isNull())
            continue;

        if (i.tagName() == "reason")
            reason_ = i.text();
    }
}

QDomElement MUCDecline::toXml(QDomDocument &d) const
{
    QDomElement decline = d.createElement("decline");
    if (!to_.isEmpty()) {
        decline.setAttribute("to", to_.full());
    }
    if (!from_.isEmpty()) {
        decline.setAttribute("from", from_.full());
    }
    if (!reason_.isEmpty()) {
        decline.appendChild(textTag(&d, "reason", reason_));
    }
    return decline;
}

bool MUCDecline::isNull() const { return to_.isEmpty() && from_.isEmpty(); }

//----------------------------------------------------------------------------
// MUCDestroy
//----------------------------------------------------------------------------

MUCDestroy::MUCDestroy() { }

MUCDestroy::MUCDestroy(const QDomElement &e) { fromXml(e); }

const Jid &MUCDestroy::jid() const { return jid_; }

void MUCDestroy::setJid(const Jid &j) { jid_ = j; }

const QString &MUCDestroy::reason() const { return reason_; }

void MUCDestroy::setReason(const QString &r) { reason_ = r; }

void MUCDestroy::fromXml(const QDomElement &e)
{
    if (e.tagName() != "destroy")
        return;

    jid_ = e.attribute("jid");
    for (QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if (i.isNull())
            continue;

        if (i.tagName() == "reason")
            reason_ = i.text();
    }
}

QDomElement MUCDestroy::toXml(QDomDocument &d) const
{
    QDomElement destroy = d.createElement("destroy");
    if (!jid_.isEmpty()) {
        destroy.setAttribute("jid", jid_.full());
    }
    if (!reason_.isEmpty()) {
        destroy.appendChild(textTag(&d, "reason", reason_));
    }
    return destroy;
}

//----------------------------------------------------------------------------
// HTMLElement
//----------------------------------------------------------------------------
HTMLElement::HTMLElement() { }

HTMLElement::HTMLElement(const QDomElement &body) { setBody(body); }

void HTMLElement::setBody(const QDomElement &body) { body_ = doc_.importNode(body, true).toElement(); }

const QDomElement &HTMLElement::body() const { return body_; }

/**
 * Returns the string reperesentation of the HTML element.
 * By default, this is of the form <body ...>...</body>, but the
 * root tag can be modified using a parameter.
 *
 * \param rootTagName the tagname of the root element to use.
 */
QString HTMLElement::toString(const QString &rootTagName) const
{
    if (body_.isNull())
        return {};

    // create a copy of the body_ node,
    // get rid of the xmlns attribute and
    // change the root node name
    QDomElement e = body_.cloneNode().toElement();
    e.setTagName(rootTagName);

    // instead of using:
    //    QDomDocument msg;
    //    msg.appendChild(e);
    //    return msg.toString();
    // call Stream::xmlToString, to remove unwanted namespace attributes
    return (Stream::xmlToString(e));
}

QString HTMLElement::text() const { return body_.text(); }

void HTMLElement::filterOutUnwanted(bool strict)
{
    Q_UNUSED(strict) // TODO filter out not xhtml-im elements
    filterOutUnwantedRecursive(body_, strict);
}

void HTMLElement::filterOutUnwantedRecursive(QDomElement &el, bool strict)
{
    Q_UNUSED(strict) // TODO filter out not xhtml-im elements

    static QSet<QString> unwanted = QSet<QString>() << "script"
                                                    << "iframe";
    QDomNode child = el.firstChild();
    while (!child.isNull()) {
        QDomNode sibling = child.nextSibling();
        if (child.isElement()) {
            QDomElement childEl = child.toElement();
            if (unwanted.contains(childEl.tagName())) {
                child.parentNode().removeChild(child);
            } else {
                QDomNamedNodeMap domAttrs = childEl.attributes();
                int              acnt     = domAttrs.count();
                QStringList      attrs; // attributes for removing
                for (int i = 0; i < acnt; i++) {
                    QString name = domAttrs.item(i).toAttr().name();
                    if (name.startsWith("on")) {
                        attrs.append(name);
                    }
                }
                for (const QString &name : attrs) {
                    domAttrs.removeNamedItem(name);
                }
                filterOutUnwantedRecursive(childEl, strict);
            }
        }
        child = sibling;
    }
}

//----------------------------------------------------------------------------
// Message
//----------------------------------------------------------------------------
class Message::Private : public QSharedData {
public:
    Jid           to, from;
    QString       id, lang;
    Message::Type type = Message::Type::Normal;

    bool          threadSend  = false;
    bool          pureSubject = false; // set during parsing is subject exists body doesn't
    StringMap     subject, body;
    std::optional<Rtt::Packet> rtt;
    QString       thread;
    Stanza::Error error;

    // extensions
    QDateTime                  timeStamp; // local time
    bool                       timeStampSend = false;
    UrlList                    urlList;
    AddressList                addressList;
    RosterExchangeItems        rosterExchangeItems;
    QString                    messageReceiptId;
    bool                       markable = false;
    QString                    displayedMarkerId;
    QString                    nick;
    QString                    eventId;
    QString                    xsigned, xencrypted, invite;
    QList<PubSubEvent>         pubSubEvents;
    QList<MsgEvent>            eventList;
    ChatState                  chatState      = StateNone;
    MessageReceipt             messageReceipt = ReceiptNone;
    HttpAuthRequest            httpAuthRequest;
    XData                      xdata;
    IBBData                    ibbData;
    QMap<QString, HTMLElement> htmlElements;
    QList<BoBData>             bobDataList;

    QList<int>       mucStatuses;
    QList<MUCInvite> mucInvites;
    MUCDecline       mucDecline;
    QString          mucPassword;
    QString          occupantId; // XEP-0421, untrusted until room disco
    bool             hasMUCUser = false;

    bool                       spooled = false, wasEncrypted = false;
    Message::DecryptionFailure decryptionFailure = Message::DecryptionFailure::None;

    // XEP-0280 Message Carbons
    bool                                     carbonsPrivate = false;
    Message::ProcessingHints                 processingHints;
    bool                                     stylingDisabled = false;
    QString                                  replaceId;
    QString                                  originId;                // XEP-0359
    QString                                  encryptionProtocol;      // XEP-0380
    QList<Message::StanzaId>                 stanzaIds;               // XEP-0359
    Message::Reply                           reply;                   // XEP-0461
    QList<Message::Fallback>                 fallbacks;               // XEP-0428
    QList<Reference>                         references;              // XEP-0385 and XEP-0372
    QList<StatelessFileSharing::FileSharing> fileSharings;            // XEP-0447
    QList<StatelessFileSharing::Sources>     attachedFileSources;     // XEP-0447 / XEP-0367
    QString                                  attachToId;              // XEP-0367
    QList<Jingle::JinglePub>                 jinglePublications;      // XEP-0358
    Jingle::MessageInitiation                jingleMessageInitiation; // XEP-0353
    QList<Forwarding::Attachment>            quotedFiles;
    Forwarding                               forwarding;              // XEP-0297
    Message::MamResult                       mamResult;               // XEP-0313
    Message::Reactions                       reactions;               // XEP-0444
    QString                                  retraction;              // XEP-0424
    Message::ModeratedRetraction             moderatedRetraction;     // XEP-0425
};

#define MessageD() (d ? d : (d = new Private))
//! \brief Constructs Message with given Jid information.
//!
//! This function will construct a Message container.
//! \param to - specify receiver (default: empty string)
Message::Message() { }

Message::Message(const Jid &to) : d(new Private) { d->to = to; }

//! \brief Constructs a copy of Message object
//!
//! Overloaded constructor which will constructs a exact copy of the Message
//! object that was passed to the constructor.
//! \param from - Message object you want to copy
Message::Message(const Message &from) : d(from.d) { }

//! \brief Required for internel use.
Message &Message::operator=(const Message &from)
{
    d = from.d;
    return *this;
}

//! \brief Destroy Message object.
Message::~Message() { }

//! \brief Check if it's exactly the same instance.
bool Message::operator==(const Message &from) const { return d == from.d; }

bool Message::isPureSubject() const { return d && d->pureSubject; }

//! \brief Return receiver's Jid information.
Jid Message::to() const { return d ? d->to : Jid(); }

//! \brief Return sender's Jid information.
Jid Message::from() const { return d ? d->from : Jid(); }

QString Message::id() const { return d ? d->id : QString(); }

//! \brief Return type information
Message::Type Message::type() const { return d ? d->type : Type::Normal; }

QString Message::typeStr() const
{
    if (d) {
        switch (d->type) {
        case Type::Chat:
            return QStringLiteral("chat");
        case Type::Error:
            return QStringLiteral("error");
        case Type::Groupchat:
            return QStringLiteral("groupchat");
        case Type::Headline:
            return QStringLiteral("headline");
        case Type::Normal:
        default:
            break;
        }
    }
    return {};
}

QString Message::lang() const { return d ? d->lang : QString(); }

//! \brief Return subject information.
QString Message::subject(const QString &lang) const { return d ? d->subject.value(lang) : QString(); }

//! \brief Return subject information.
QString Message::subject(const QLocale &lang) const { return d ? d->subject.value(lang.bcp47Name()) : QString(); }

StringMap Message::subjectMap() const { return d ? d->subject : StringMap(); }
StringMap Message::bodyMap() const { return d ? d->body : StringMap(); }

//! \brief Return body information.
//!
//! This function will return a plain text body
//! for speficified BCP4 language if it it exists.
//!
//! \param lang - Language identified by BCP47 standard
//! \note Returns first body if not found by language.
QString Message::body(const QString &lang) const
{
    if (!d || d->body.empty())
        return QString();

    auto it = d->body.constFind(lang);
    if (it != d->body.constEnd())
        return *it;

    return d->body.begin().value();
}

//! \brief Return body information.
//!
//! This is a convenience function for getting body by locale
//!
//! \param lang - requested body's locale
//! \note Returns first body if not found by locale.
QString Message::body(const QLocale &lang) const { return body(lang.bcp47Name()); }

bool Message::requiresFullContentEncryption() const
{
    return d && (d->rtt.has_value() || d->forwarding.type() == Forwarding::ForwardedMessage);
}

std::optional<Rtt::Packet> Message::rtt() const { return d ? d->rtt : std::nullopt; }

void Message::setRtt(Rtt::Event event, std::uint32_t sequence, const std::vector<Rtt::Action> &actions,
                     const std::u32string &id)
{
    Rtt::Packet packet { event, sequence, actions, id };
    if (Rtt::validOutgoingPacket(packet))
        MessageD()->rtt = std::move(packet);
    else
        MessageD()->rtt.reset();
}

void Message::clearRtt() { MessageD()->rtt.reset(); }

//! \brief Return xhtml body.
//!
//! This function will return the richtext version of the body, if
//! available.
//! \param lang - body language
//! \note The return string is in xhtml
HTMLElement Message::html(const QString &lang) const
{
    if (containsHTML()) {
        if (d->htmlElements.contains(lang))
            return d->htmlElements[lang];
        else
            return d->htmlElements.begin().value();
    } else
        return HTMLElement();
}

//! \brief Tells if message has xhtml-im items.
//!
//! Returns true if there is at least one xhtml-im body
//! in the message.
bool Message::containsHTML() const { return d && !(d->htmlElements.isEmpty()); }

QString Message::thread() const { return d ? d->thread : QString(); }

Stanza::Error Message::error() const { return d ? d->error : Stanza::Error(); }

//! \brief Set receivers information
//!
//! \param to - Receivers Jabber id
void Message::setTo(const Jid &j)
{
    MessageD()->to = j;
    // d->flag = false;
}

void Message::setFrom(const Jid &j)
{
    MessageD()->from = j;
    // d->flag = false;
}

void Message::setId(const QString &s)
{
    MessageD()->id       = s;
    MessageD()->originId = s;
}

//! \brief Set Type of message
//!
//! \param type - type of message your going to send
void Message::setType(Type type)
{
    MessageD()->type = type;
    // d->flag = false;
}

void Message::setLang(const QString &s) { MessageD()->lang = s; }

//! \brief Set subject
//!
//! \param subject - Subject information
void Message::setSubject(const QString &s, const QString &lang)
{
    MessageD()->subject[lang] = s;
    d->pureSubject            = !d->subject.isEmpty() && d->thread.isEmpty() && d->body.isEmpty();
    // d->flag = false;
}

//! \brief Set body
//!
//! \param body - body information
//! \param rich - set richtext if true and set plaintext if false.
//! \note Richtext support will be implemented in the future... Sorry.
void Message::setBody(const QString &s, const QString &lang)
{
    MessageD()->body[lang] = s;
    d->pureSubject         = !d->subject.isEmpty() && d->thread.isEmpty() && d->body.isEmpty();
    // d->flag = false;
}

//! \brief Set xhtml body
//!
//! \param s - body node
//! \param lang - body language
//! \note The body should be in xhtml.
void Message::setHTML(const HTMLElement &e, const QString &lang) { MessageD()->htmlElements[lang] = e; }

void Message::setThread(const QString &s, bool send)
{
    MessageD()->threadSend = send;
    d->thread              = s;
    d->pureSubject         = !d->subject.isEmpty() && d->thread.isEmpty() && d->body.isEmpty();
}

void Message::setError(const Stanza::Error &err) { MessageD()->error = err; }

const QList<PubSubEvent> &Message::pubSubEvents() const
{
    static const QList<PubSubEvent> empty;
    return d ? d->pubSubEvents : empty;
}

QString Message::pubsubNode() const
{
    if (!d)
        return {};
    QString     node;
    const auto &events = d->pubSubEvents;
    for (const auto &event : events) {
        if (event.type() == PubSubEvent::Type::Items)
            node = event.node();
    }
    return node;
}

QList<PubSubItem> Message::pubsubItems() const
{
    QList<PubSubItem> items;
    if (!d)
        return items;
    const auto &events = d->pubSubEvents;
    for (const auto &event : events) {
        if (event.type() != PubSubEvent::Type::Items)
            continue;
        // Preserve the legacy accessor's behavior: payload-less item
        // notifications were not exposed by the old parser.
        for (const auto &item : event.items()) {
            if (!item.payload().isNull())
                items += item;
        }
    }
    return items;
}

QList<PubSubRetraction> Message::pubsubRetractions() const
{
    QList<PubSubRetraction> retractions;
    if (!d)
        return retractions;
    const auto &events = d->pubSubEvents;
    for (const auto &event : events) {
        if (event.type() == PubSubEvent::Type::Items)
            retractions += event.retractions();
    }
    return retractions;
}

QDateTime Message::timeStamp() const { return d ? d->timeStamp : QDateTime(); }

void Message::setTimeStamp(const QDateTime &ts, bool send)
{
    MessageD()->timeStampSend = send;
    d->timeStamp              = ts;
}

//! \brief Return list of urls attached to message.
UrlList Message::urlList() const { return d ? d->urlList : UrlList(); }

//! \brief Add Url to the url list.
//!
//! \param url - url to append
void Message::urlAdd(const Url &u) { MessageD()->urlList += u; }

//! \brief clear out the url list.
void Message::urlsClear()
{
    if (d) {
        d->urlList.clear();
    }
}

//! \brief Set urls to send
//!
//! \param urlList - list of urls to send
void Message::setUrlList(const UrlList &list) { MessageD()->urlList = list; }

//! \brief Return list of addresses attached to message.
AddressList Message::addresses() const { return d ? d->addressList : AddressList(); }

//! \brief Add Address to the address list.
//!
//! \param address - address to append
void Message::addAddress(const Address &a) { MessageD()->addressList += a; }

//! \brief clear out the address list.
void Message::clearAddresses()
{
    if (d) {
        d->addressList.clear();
    }
}

AddressList Message::findAddresses(Address::Type t) const
{
    if (!d) {
        return AddressList();
    }
    AddressList matches;
    for (const Address &a : std::as_const(d->addressList)) {
        if (a.type() == t)
            matches.append(a);
    }
    return matches;
}

//! \brief Set addresses to send
//!
//! \param list - list of addresses to send
void Message::setAddresses(const AddressList &list) { MessageD()->addressList = list; }

RosterExchangeItems Message::rosterExchangeItems() const { return d ? d->rosterExchangeItems : RosterExchangeItems(); }

void Message::setRosterExchangeItems(const RosterExchangeItems &items) { MessageD()->rosterExchangeItems = items; }

QString Message::eventId() const { return d ? d->eventId : QString(); }

void Message::setEventId(const QString &id) { MessageD()->eventId = id; }

bool Message::containsEvents() const { return d && !d->eventList.isEmpty(); }

bool Message::containsEvent(MsgEvent e) const { return d && d->eventList.contains(e); }

void Message::addEvent(MsgEvent e)
{
    if (!MessageD()->eventList.contains(e)) {
        if (e == CancelEvent || containsEvent(CancelEvent))
            d->eventList.clear(); // Reset list
        d->eventList += e;
    }
}

ChatState Message::chatState() const { return d ? d->chatState : StateNone; }

void Message::setChatState(ChatState state) { MessageD()->chatState = state; }

MessageReceipt Message::messageReceipt() const { return d ? d->messageReceipt : ReceiptNone; }

void Message::setMessageReceipt(MessageReceipt messageReceipt) { MessageD()->messageReceipt = messageReceipt; }

QString Message::messageReceiptId() const { return d ? d->messageReceiptId : QString(); }

void Message::setMessageReceiptId(const QString &s) { MessageD()->messageReceiptId = s; }

bool Message::isMarkable() const { return d && d->markable; }

void Message::setMarkable(bool markable) { MessageD()->markable = markable; }

QString Message::displayedMarkerId() const { return d ? d->displayedMarkerId : QString(); }

void Message::setDisplayedMarkerId(const QString &id) { MessageD()->displayedMarkerId = id; }

QString Message::xsigned() const { return d ? d->xsigned : QString(); }

void Message::setXSigned(const QString &s) { MessageD()->xsigned = s; }

QString Message::xencrypted() const { return d ? d->xencrypted : QString(); }

void Message::setXEncrypted(const QString &s) { MessageD()->xencrypted = s; }

QList<int> Message::getMUCStatuses() const { return d ? d->mucStatuses : QList<int>(); }

void Message::addMUCStatus(int i) { MessageD()->mucStatuses += i; }

void Message::addMUCInvite(const MUCInvite &i) { MessageD()->mucInvites += i; }

QList<MUCInvite> Message::mucInvites() const { return d ? d->mucInvites : QList<MUCInvite>(); }

void Message::setMUCDecline(const MUCDecline &de) { MessageD()->mucDecline = de; }

MUCDecline Message::mucDecline() const { return d ? d->mucDecline : MUCDecline(); }

QString Message::mucPassword() const { return d ? d->mucPassword : QString(); }

void Message::setMUCPassword(const QString &p) { MessageD()->mucPassword = p; }

QString Message::occupantId() const { return d ? d->occupantId : QString(); }

void Message::setOccupantId(const QString &id)
{
    // XEP-0421: at most 128 Unicode characters. Empty clears the identifier.
    MessageD()->occupantId = id.toUcs4().size() <= 128 ? id : QString();
}

bool Message::hasMUCUser() const { return d && d->hasMUCUser; }

Message::StanzaId Message::stanzaId(const Jid &by) const
{
    if (d) {
        for (const auto &id : d->stanzaIds) {
            if (id.by.compare(by))
                return id;
        }
    }
    return {};
}

QList<Message::StanzaId> Message::stanzaIds() const { return d ? d->stanzaIds : QList<StanzaId>(); }

void Message::setStanzaIds(const QList<StanzaId> &ids)
{
    MessageD()->stanzaIds.clear();
    for (const auto &id : ids)
        addStanzaId(id);
}

void Message::addStanzaId(const Message::StanzaId &id)
{
    // XEP-0359 requires a non-empty ID and one direct-child stanza-id per
    // assigning entity. Keep the first occurrence when parsing invalid input.
    if (!id.isValid())
        return;
    auto &ids = MessageD()->stanzaIds;
    for (const auto &existing : std::as_const(ids)) {
        if (existing.by.compare(id.by))
            return;
    }
    ids.append(id);
}

Message::Reply Message::reply() const { return d ? d->reply : Reply(); }

void Message::setReply(const Reply &reply) { MessageD()->reply = reply.isValid() ? reply : Reply(); }

bool Message::FallbackRange::toUtf16(const QString &text, int &from, int &to) const
{
    if (isWhole()) {
        from = 0;
        to   = text.size();
        return true;
    }
    if (start < 0 || end < start)
        return false;
    // XEP-0426 counts code points; QString indexes UTF-16 code units.
    int codePoint = 0;
    from = to = -1;
    for (int i = 0; i <= text.size();) {
        if (codePoint == start)
            from = i;
        if (codePoint == end) {
            to = i;
            break;
        }
        if (i == text.size())
            break;
        i += (text.at(i).isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) ? 2 : 1;
        ++codePoint;
    }
    return from >= 0 && to >= from;
}

QList<Message::Fallback> Message::fallbacks() const { return d ? d->fallbacks : QList<Fallback>(); }

void Message::setFallbacks(const QList<Fallback> &fallbacks) { MessageD()->fallbacks = fallbacks; }

QList<Message::FallbackRange> Message::bodyFallbacks(const QString &forNamespace) const
{
    QList<FallbackRange> ranges;
    if (d)
        for (const auto &fallback : std::as_const(d->fallbacks))
            if (fallback.for_ == forNamespace)
                ranges += fallback.body;
    return ranges;
}

QList<QPair<int, int>> Message::bodyFallbackRangesUtf16(const QString &forNamespace) const
{
    QList<QPair<int, int>> result;
    const auto             text = body();
    for (const auto &range : bodyFallbacks(forNamespace)) {
        int from, to;
        if (range.toUtf16(text, from, to))
            result.append({ from, to });
    }
    return result;
}

QString Message::originId() const { return d ? d->originId : QString(); }

void Message::setOriginId(const QString &id) { MessageD()->originId = id; }

QString Message::encryptionProtocol() const { return d ? d->encryptionProtocol : QString(); }

void Message::setEncryptionProtocol(const QString &protocol) { MessageD()->encryptionProtocol = protocol; }

QList<Reference> Message::references() const { return d ? d->references : QList<Reference>(); }

void Message::addReference(const Reference &r) { MessageD()->references.append(r); }

void Message::setReferences(const QList<Reference> &r) { MessageD()->references = r; }

QList<StatelessFileSharing::FileSharing> Message::fileSharings() const
{
    return d ? d->fileSharings : QList<StatelessFileSharing::FileSharing>();
}
void Message::addFileSharing(const StatelessFileSharing::FileSharing &sharing)
{
    if (sharing.isValid())
        MessageD()->fileSharings.append(sharing);
}
void Message::setFileSharings(const QList<StatelessFileSharing::FileSharing> &sharings)
{
    MessageD()->fileSharings = sharings;
}
QList<StatelessFileSharing::Sources> Message::attachedFileSources() const
{
    return d ? d->attachedFileSources : QList<StatelessFileSharing::Sources>();
}
void Message::addAttachedFileSources(const StatelessFileSharing::Sources &sources)
{
    if (sources.isValid())
        MessageD()->attachedFileSources.append(sources);
}
void Message::setAttachedFileSources(const QList<StatelessFileSharing::Sources> &sources)
{
    MessageD()->attachedFileSources = sources;
}
QString                  Message::attachToId() const { return d ? d->attachToId : QString(); }
void                     Message::setAttachToId(const QString &id) { MessageD()->attachToId = id; }
QList<Jingle::JinglePub> Message::jinglePublications() const
{
    return d ? d->jinglePublications : QList<Jingle::JinglePub>();
}
void Message::addJinglePublication(const Jingle::JinglePub &publication)
{
    if (publication.isValid())
        MessageD()->jinglePublications.append(publication);
}
void Message::setJinglePublications(const QList<Jingle::JinglePub> &publications)
{
    MessageD()->jinglePublications = publications;
}

void Message::setReactions(const XMPP::Message::Reactions &reactions) { MessageD()->reactions = reactions; }

XMPP::Message::Reactions Message::reactions() const { return d ? d->reactions : Reactions {}; }

void Message::setRetraction(const QString &retractedMessageId) { MessageD()->retraction = retractedMessageId; }

QString Message::retraction() const { return d ? d->retraction : QString {}; }

Message::ModeratedRetraction Message::moderatedRetraction() const
{
    return d ? d->moderatedRetraction : ModeratedRetraction {};
}

Message::MamResult Message::mamResult() const { return d ? d->mamResult : MamResult {}; }

QString Message::invite() const { return d ? d->invite : QString(); }

void Message::setInvite(const QString &s) { MessageD()->invite = s; }

QString Message::nick() const { return d ? d->nick : QString(); }

void Message::setNick(const QString &n) { MessageD()->nick = n; }

void Message::setHttpAuthRequest(const HttpAuthRequest &req) { MessageD()->httpAuthRequest = req; }

HttpAuthRequest Message::httpAuthRequest() const { return d ? d->httpAuthRequest : HttpAuthRequest(); }

void Message::setForm(const XData &form) { MessageD()->xdata = form; }

XData Message::getForm() const { return d ? d->xdata : XData(); }

void Message::addBoBData(const BoBData &bob) { MessageD()->bobDataList.append(bob); }

QList<BoBData> Message::bobDataList() const { return d ? d->bobDataList : QList<BoBData>(); }

IBBData Message::ibbData() const { return d ? d->ibbData : IBBData(); }

//! \brief Returns Jid of the remote contact
//!
//! Returns Jid of the remote contact for the original message
//! which may be wrapped using carbons. It is useful when a client
//! needs to know in which window it should display the message.
//! So it is not always just from().
Jid Message::displayJid() const
{
    if (!d)
        return Jid();

    switch (d->forwarding.type()) {
    case Forwarding::ForwardedCarbonsSent:
        return d->forwarding.message().to();
    case Forwarding::ForwardedCarbonsReceived:
        return d->forwarding.message().from();
    default:
        break;
    }
    return from();
}

//! \brief Returns either the message inside the carbons or itself.
Message Message::displayMessage() const
{
    if (d && d->forwarding.isCarbons())
        return d->forwarding.message();

    return *this;
}

void Message::setCarbonsPrivate(bool enable) { MessageD()->carbonsPrivate = enable; }

bool Message::carbonsPrivate() const { return (d && d->carbonsPrivate); }

QList<Forwarding::Attachment> Forwarding::attachments(const Message &quote)
{
    return quote.d ? quote.d->quotedFiles : QList<Attachment>();
}

void Forwarding::setAttachments(Message &quote, const QList<Attachment> &files)
{
    if (files.isEmpty() && !quote.d)
        return;
    if (!quote.d)
        quote.d = new Message::Private;
    auto &out = quote.d->quotedFiles;
    out.clear();
    if (files.size() > MaxAttachments)
        return;
    const auto label = [](const QString &value, int limit) {
        if (value.size() > limit || value.contains(QLatin1String("://"))
            || value.contains(QLatin1String("?jingle;"), Qt::CaseInsensitive))
            return QString();
        auto text = value.simplified();
        for (const auto c : std::as_const(text))
            if (c.category() == QChar::Other_Control || c.direction() == QChar::DirRLO || c.direction() == QChar::DirLRO)
                return QString();
        return text;
    };
    for (auto file : files) {
        file.name = label(file.name, 256);
        if (file.name.contains('/') || file.name.contains('\\'))
            file.name.clear();
        file.description = label(file.description, 512);
        file.mediaType = label(file.mediaType, 128);
        static const QRegularExpression mime(QStringLiteral("^[A-Za-z0-9.+_-]+/[A-Za-z0-9.+_-]+$"));
        if (!mime.match(file.mediaType).hasMatch())
            file.mediaType.clear();
        if (file.amplitudes.size() > 1024)
            file.amplitudes.clear();
        out.append(file);
    }
}

void Message::setForwarded(const Forwarding &frw) { MessageD()->forwarding = frw; }

const Forwarding &Message::forwarded() const { return d->forwarding; }

bool Message::spooled() const { return d && d->spooled; }

void Message::setSpooled(bool b) { MessageD()->spooled = b; }

bool Message::wasEncrypted() const { return d && d->wasEncrypted; }

void Message::setWasEncrypted(bool b) { MessageD()->wasEncrypted = b; }

Message::DecryptionFailure Message::decryptionFailure() const
{
    return d ? d->decryptionFailure : DecryptionFailure::None;
}

void Message::setDecryptionFailure(DecryptionFailure failure) { MessageD()->decryptionFailure = failure; }

QString Message::replaceId() const { return d ? d->replaceId : QString(); }

void Message::setReplaceId(const QString &id) { MessageD()->replaceId = id; }

void Message::setProcessingHints(const ProcessingHints &hints) { MessageD()->processingHints = hints; }

Message::ProcessingHints Message::processingHints() const { return d ? d->processingHints : ProcessingHints(); }

bool Message::stylingDisabled() const { return d && d->stylingDisabled; }
void Message::setStylingDisabled(bool disabled) { MessageD()->stylingDisabled = disabled; }

Jingle::MessageInitiation Message::jingleMessageInitiation() const
{
    return d ? d->jingleMessageInitiation : Jingle::MessageInitiation();
}

void Message::setJingleMessageInitiation(const Jingle::MessageInitiation &initiation)
{
    MessageD()->jingleMessageInitiation = initiation.isValid() ? initiation : Jingle::MessageInitiation();
}

Stanza Message::toStanza(Stream *stream) const { return toStanza(stream, nullptr); }

Stanza Message::toStanza(Stream *stream, Jingle::Manager *jingleManager) const
{
    if (!d) {
        return Stanza();
    }

    Stanza s = stream->createStanza(Stanza::Message, d->to, typeStr());
    if (!d->from.isEmpty())
        s.setFrom(d->from);
    if (!d->id.isEmpty())
        s.setId(d->id);
    if (!d->lang.isEmpty())
        s.setLang(d->lang);

    StringMap::ConstIterator it;
    for (it = d->subject.constBegin(); it != d->subject.constEnd(); ++it) {
        const QString &str = (*it);
        if (!str.isNull()) {
            QDomElement e = s.createTextElement(s.baseNS(), "subject", str);
            if (!it.key().isEmpty())
                e.setAttributeNS(NS_XML, "xml:lang", it.key());
            s.appendChild(e);
        }
    }
    bool bodyWritten = false;
    for (it = d->body.constBegin(); it != d->body.constEnd(); ++it) {
        const QString &str = (*it);
        if (!str.isEmpty()) {
            bodyWritten = true;
            QDomElement e = s.createTextElement(s.baseNS(), "body", str);
            if (!it.key().isEmpty())
                e.setAttributeNS(NS_XML, "xml:lang", it.key());
            s.appendChild(e);
        }
    }

    if (!bodyWritten && d->forwarding.type() == Forwarding::ForwardedMessage)
        s.appendChild(s.createElement(s.baseNS(), QStringLiteral("body")));

    if (d->rtt)
        s.appendChild(Rtt::toXml(s.doc(), *d->rtt));

    if (d->stylingDisabled)
        s.appendChild(s.createElement(QStringLiteral("urn:xmpp:styling:0"), QStringLiteral("unstyled")));

    if (containsHTML()) {
        QDomElement html = s.createElement("http://jabber.org/protocol/xhtml-im", "html");
        s.appendChild(html);
        for (const HTMLElement &el : std::as_const(d->htmlElements)) {
            html.appendChild(s.doc().importNode(el.body(), true).toElement());
        }
    }

    if (d->type == Type::Error)
        s.setError(d->error);

    // thread
    if (d->threadSend && !d->thread.isEmpty()) {
        QDomElement e = s.createTextElement(s.baseNS(), "thread", d->thread);
        s.appendChild(e);
    }

    // timestamp
    if (d->timeStampSend && !d->timeStamp.isNull()) {
        QDomElement e = s.createElement("urn:xmpp:delay", "delay");
        e.setAttribute("stamp", d->timeStamp.toUTC().toString(Qt::ISODateWithMs));
        s.appendChild(e);

        e = s.createElement("jabber:x:delay", "x");
        e.setAttribute("stamp", TS2stamp(d->timeStamp.toUTC()));
        s.appendChild(e);
    }

    // urls
    for (const Url &uit : std::as_const(d->urlList)) {
        QDomElement x = s.createElement("jabber:x:oob", "x");
        x.appendChild(s.createTextElement("jabber:x:oob", "url", uit.url()));
        if (!uit.desc().isEmpty())
            x.appendChild(s.createTextElement("jabber:x:oob", "desc", uit.desc()));
        s.appendChild(x);
    }

    // events
    if (!d->eventList.isEmpty()) {
        QDomElement x = s.createElement("jabber:x:event", "x");

        if (d->body.isEmpty()) {
            if (d->eventId.isEmpty())
                x.appendChild(s.createElement("jabber:x:event", "id"));
            else
                x.appendChild(s.createTextElement("jabber:x:event", "id", d->eventId));
        }

        for (const MsgEvent &ev : std::as_const(d->eventList)) {
            switch (ev) {
            case OfflineEvent:
                x.appendChild(s.createElement("jabber:x:event", "offline"));
                break;
            case DeliveredEvent:
                x.appendChild(s.createElement("jabber:x:event", "delivered"));
                break;
            case DisplayedEvent:
                x.appendChild(s.createElement("jabber:x:event", "displayed"));
                break;
            case ComposingEvent:
                x.appendChild(s.createElement("jabber:x:event", "composing"));
                break;
            case CancelEvent:
                // Add nothing
                break;
            }
        }
        s.appendChild(x);
    }

    // chat state
    QString chatStateNS = "http://jabber.org/protocol/chatstates";
    if (d->chatState != StateNone) {
        switch (d->chatState) {
        case StateActive:
            s.appendChild(s.createElement(chatStateNS, "active"));
            break;
        case StateComposing:
            s.appendChild(s.createElement(chatStateNS, "composing"));
            break;
        case StatePaused:
            s.appendChild(s.createElement(chatStateNS, "paused"));
            break;
        case StateInactive:
            s.appendChild(s.createElement(chatStateNS, "inactive"));
            break;
        case StateGone:
            s.appendChild(s.createElement(chatStateNS, "gone"));
            break;
        default:
            break;
        }
    }

    // message receipt
    QString messageReceiptNS = "urn:xmpp:receipts";
    if (d->messageReceipt != ReceiptNone) {
        switch (d->messageReceipt) {
        case ReceiptRequest:
            s.appendChild(s.createElement(messageReceiptNS, "request"));
            break;
        case ReceiptReceived: {
            QDomElement elem = s.createElement(messageReceiptNS, "received");
            if (!d->messageReceiptId.isEmpty()) {
                elem.setAttribute("id", d->messageReceiptId);
            }
            s.appendChild(elem);
        } break;
        default:
            break;
        }
    }

    // XEP-0333: displayed markers are independent of XEP-0184 receipts.
    const QString displayedMarkerNS = QStringLiteral("urn:xmpp:chat-markers:0");
    if (d->markable && !d->id.isEmpty())
        s.appendChild(s.createElement(displayedMarkerNS, "markable"));
    if (!d->displayedMarkerId.isEmpty()) {
        QDomElement marker = s.createElement(displayedMarkerNS, "displayed");
        marker.setAttribute("id", d->displayedMarkerId);
        s.appendChild(marker);
    }

    // xsigned
    if (!d->xsigned.isEmpty())
        s.appendChild(s.createTextElement("jabber:x:signed", "x", d->xsigned));

    // OpenPGP encrypted message
    if (!d->xencrypted.isEmpty()) {
        // See: XEP-0027: Current Jabber OpenPGP Usage
        s.appendChild(s.createTextElement("jabber:x:encrypted", "x", d->xencrypted));
        // See: XEP-0280: Message Carbons
        QDomElement nc = s.createElement("urn:xmpp:hints", "no-copy");
        QDomElement pr = s.createElement("urn:xmpp:carbons:2", "private");
        s.appendChild(nc);
        s.appendChild(pr);
        // See: XEP-0380: Explicit Message Encryption
        QDomElement en = s.createElement("urn:xmpp:eme:0", "encryption");
        en.setAttribute("namespace", "jabber:x:encrypted");
        s.appendChild(en);
    }

    // addresses
    if (!d->addressList.isEmpty()) {
        QDomElement as = s.createElement("http://jabber.org/protocol/address", "addresses");
        for (const Address &a : std::as_const(d->addressList)) {
            as.appendChild(a.toXml(s));
        }
        s.appendChild(as);
    }

    // roster item exchange
    if (!d->rosterExchangeItems.isEmpty()) {
        QDomElement rx = s.createElement("http://jabber.org/protocol/rosterx", "x");
        for (const RosterExchangeItem &r : std::as_const(d->rosterExchangeItems)) {
            rx.appendChild(r.toXml(s));
        }
        s.appendChild(rx);
    }

    // invite
    if (!d->invite.isEmpty()) {
        QDomElement e = s.createElement("jabber:x:conference", "x");
        e.setAttribute("jid", d->invite);
        s.appendChild(e);
    }

    // nick
    if (!d->nick.isEmpty()) {
        s.appendChild(s.createTextElement("http://jabber.org/protocol/nick", "nick", d->nick));
    }

    // muc
    if (!d->mucInvites.isEmpty()) {
        QDomElement e = s.createElement("http://jabber.org/protocol/muc#user", "x");
        for (const MUCInvite &i : std::as_const(d->mucInvites)) {
            e.appendChild(i.toXml(s.doc()));
        }
        if (!d->mucPassword.isEmpty()) {
            e.appendChild(s.createTextElement("http://jabber.org/protocol/muc#user", "password", d->mucPassword));
        }
        s.appendChild(e);
    } else if (!d->mucDecline.isNull()) {
        QDomElement e = s.createElement("http://jabber.org/protocol/muc#user", "x");
        e.appendChild(d->mucDecline.toXml(s.doc()));
        s.appendChild(e);
    }

    // http auth
    if (!d->httpAuthRequest.isEmpty()) {
        s.appendChild(d->httpAuthRequest.toXml(s.doc()));
    }

    // data form
    if (!d->xdata.fields().empty() || (d->xdata.type() == XData::Data_Cancel)) {
        bool        submit = (d->xdata.type() == XData::Data_Submit) || (d->xdata.type() == XData::Data_Cancel);
        QDomElement dr     = s.element();
        if (d->xdata.registrarType() == "urn:xmpp:captcha") {
            dr = dr.appendChild(s.createElement("urn:xmpp:captcha", "captcha")).toElement();
        }
        dr.appendChild(d->xdata.toXml(&s.doc(), submit));
    }

    // bits of binary
    for (const BoBData &bd : std::as_const(d->bobDataList)) {
        s.appendChild(bd.toXml(&s.doc()));
    }

    // Avoiding Carbons
    if (d->carbonsPrivate) {
        s.appendChild(CarbonsManager::privateElement(stream->doc()));
    }

    if (!d->replaceId.isEmpty()) {
        QDomElement e = s.createElement("urn:xmpp:message-correct:0", "replace");
        e.setAttribute("id", d->replaceId);
        s.appendChild(e);
    }

    // Message processing hints. XEP-0334
    if (d->processingHints) {
        QString ns = QStringLiteral(u"urn:xmpp:hints");
        if (d->processingHints & NoPermanentStore) {
            s.appendChild(s.createElement(ns, QStringLiteral("no-permanent-store")));
        }
        if (d->processingHints & NoStore) {
            s.appendChild(s.createElement(ns, QStringLiteral("no-store")));
        }
        if (d->processingHints & NoCopy) {
            s.appendChild(s.createElement(ns, QStringLiteral("no-copy")));
        }
        if (d->processingHints & Store) {
            s.appendChild(s.createElement(ns, QStringLiteral("store")));
        }
    }

    // XEP-0353 Jingle Message Initiation. Application-specific proposal
    // payloads are serialized only by their registered ApplicationManager.
    if (d->jingleMessageInitiation.isValid()) {
        Jingle::MessageInitiation::DescriptionSerializer serializer;
        if (jingleManager) {
            serializer
                = [jingleManager](const QString &applicationNamespace, const std::any &data, QDomDocument *document) {
                      return jingleManager->serializeMessageInitiationDescription(applicationNamespace, data, document);
                  };
        }
        auto element = d->jingleMessageInitiation.toXml(&s.doc(), serializer);
        if (element.isNull())
            return {};
        s.appendChild(element);
    }

    // XEP-0421: preserve a received MUC occupant ID. Authentication of the
    // assigning room depends on disco and belongs to the consuming client.
    if (!d->occupantId.isEmpty()) {
        auto e = s.createElement(QStringLiteral("urn:xmpp:occupant-id:0"), QStringLiteral("occupant-id"));
        e.setAttribute(QStringLiteral("id"), d->occupantId);
        s.appendChild(e);
    }

    // XEP-0359: Unique and Stable Stanza IDs
    if (!d->originId.isEmpty()) {
        auto e = s.createElement(QStringLiteral("urn:xmpp:sid:0"), QStringLiteral("origin-id"));
        e.setAttribute(QStringLiteral("id"), d->originId);
        s.appendChild(e);
    }
    for (const auto &id : std::as_const(d->stanzaIds)) {
        auto e = s.createElement(QStringLiteral("urn:xmpp:sid:0"), QStringLiteral("stanza-id"));
        e.setAttribute(QStringLiteral("id"), id.id);
        e.setAttribute(QStringLiteral("by"), id.by.full());
        s.appendChild(e);
    }
    if (d->reply.isValid()) {
        auto e = s.createElement(QStringLiteral("urn:xmpp:reply:0"), QStringLiteral("reply"));
        e.setAttribute(QStringLiteral("id"), d->reply.id);
        if (d->reply.to.isValid())
            e.setAttribute(QStringLiteral("to"), d->reply.to.full());
        s.appendChild(e);
    }
    for (const auto &fallback : std::as_const(d->fallbacks)) {
        const QString ns = QStringLiteral("urn:xmpp:fallback:0");
        auto          e  = s.createElement(ns, QStringLiteral("fallback"));
        if (!fallback.for_.isEmpty())
            e.setAttribute(QStringLiteral("for"), fallback.for_);
        const auto appendRanges = [&s, &e, &ns](const QString &name, const QList<FallbackRange> &ranges) {
            for (const auto &range : ranges) {
                auto r = s.createElement(ns, name);
                if (!range.isWhole()) {
                    r.setAttribute(QStringLiteral("start"), range.start);
                    r.setAttribute(QStringLiteral("end"), range.end);
                }
                e.appendChild(r);
            }
        };
        appendRanges(QStringLiteral("body"), fallback.body);
        appendRanges(QStringLiteral("subject"), fallback.subject);
        s.appendChild(e);
    }

    // XEP-0297: Stanza Forwarding
    if (d->forwarding.type() != Forwarding::ForwardedNone)
        s.appendChild(d->forwarding.toXml(stream));

    // XEP-0372 and XEP-0385
    for (auto const &r : std::as_const(d->references)) {
        s.appendChild(r.toXml(&s.doc()));
    }

    // XEP-0447 Stateless File Sharing
    for (const auto &sharing : std::as_const(d->fileSharings)) {
        auto element = sharing.toXml(&s.doc());
        if (!element.isNull())
            s.appendChild(element);
    }

    // XEP-0367 Message Attaching + XEP-0447 attached sources
    if (!d->attachToId.isEmpty()) {
        auto attach = s.createElement(StatelessFileSharing::MESSAGE_ATTACHING_NS, QStringLiteral("attach-to"));
        attach.setAttribute(QStringLiteral("id"), d->attachToId);
        s.appendChild(attach);
    }
    for (const auto &sources : std::as_const(d->attachedFileSources)) {
        auto element = sources.toXml(&s.doc());
        if (!element.isNull())
            s.appendChild(element);
    }

    // XEP-0358 direct publication
    for (const auto &publication : std::as_const(d->jinglePublications)) {
        auto element = publication.toXml(&s.doc());
        if (!element.isNull())
            s.appendChild(element);
    }

    // XEP-0444
    auto reactionsNS = QStringLiteral("urn:xmpp:reactions:0");
    if (!d->reactions.targetId.isEmpty()) {
        auto e = s.createElement(reactionsNS, QStringLiteral("reactions"));
        e.setAttribute(QLatin1String("id"), d->reactions.targetId);
        for (const QString &reaction : std::as_const(d->reactions.reactions)) {
            e.appendChild(s.createTextElement(reactionsNS, QStringLiteral("reaction"), reaction));
        }
        s.appendChild(e);
        s.appendChild(s.createElement(QStringLiteral("urn:xmpp:hints"), QStringLiteral("store")));
    }

    // XEP-0424
    if (!d->retraction.isEmpty()) {
        auto e = s.createElement("urn:xmpp:message-retract:1", QStringLiteral("retract"));
        e.setAttribute(QLatin1String("id"), d->retraction);
        s.appendChild(e);
        s.appendChild(s.createElement(QStringLiteral("urn:xmpp:hints"), QStringLiteral("store")));
    }

    return s;
}

/**
  \brief Create Message from Stanza \a s, using given \a timeZoneOffset (old style)
  */
bool Message::fromStanza(const Stanza &s, int timeZoneOffset) { return fromStanza(s, true, timeZoneOffset, nullptr); }

/**
  \brief Create Message from Stanza \a s
  */
bool Message::fromStanza(const Stanza &s) { return fromStanza(s, false, 0, nullptr); }

/**
  \brief Create Message from Stanza \a s

  If \a useTimeZoneOffset is true, \a timeZoneOffset is used when converting between UTC and local time (old style).
  Else, \a timeZoneOffset is ignored and Qt is used to do the conversion (new style).

  This function exists to make transition between old and new style easier.
  */
bool Message::fromStanza(const Stanza &s, bool useTimeZoneOffset, int timeZoneOffset)
{
    return fromStanza(s, useTimeZoneOffset, timeZoneOffset, nullptr);
}

bool Message::fromStanza(const Stanza &s, bool useTimeZoneOffset, int timeZoneOffset, Jingle::Manager *jingleManager,
                         bool allowSensitiveExtensions)
{
    if (s.isNull() || s.kind() != Stanza::Message)
        return false;

    d = new Private;
    setTo(s.to());
    setFrom(s.from());
    // A received stanza id is not an XEP-0359 origin-id. An explicit
    // <origin-id/> element parsed below is the only source for originId.
    // Keep setId() generating origin IDs for locally composed messages.
    d->id = s.id();
    setLang(s.lang());

    auto typeStr = s.type();
    if (typeStr == "chat") {
        setType(Type::Chat);
    } else if (typeStr == "error") {
        setType(Type::Error);
    } else if (typeStr == "groupchat") {
        setType(Type::Groupchat);
    } else if (typeStr == "headline") {
        setType(Type::Headline);
    } else {
        setType(Type::Normal); // everything unknown is normal by rfc6121
    }

    d->subject.clear();
    d->body.clear();
    d->rtt.reset();
    d->htmlElements.clear();
    d->thread = QString();

    QDomElement root = s.element();

    XDomNodeList nl = root.childNodes();
    int          n;
    bool         hasBodyOrThread    = false;
    bool         hasSubject         = false;
    int          jmiElementCount    = 0;
    int          occupantIdElements = 0;
    int          directForwards     = 0;
    QDomElement  directForward;
    QList<QDomElement> pendingFallbacks;
    for (QDomElement e = root.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        if (e.namespaceURI() == s.baseNS()) {
            if (e.tagName() == QLatin1String("subject")) {
                hasSubject   = true;
                QString lang = e.attributeNS(NS_XML, "lang", "");
                if (lang.isEmpty() || !(lang = XMLHelper::sanitizedLang(lang)).isEmpty()) {
                    d->subject[lang] = e.text();
                }
            } else if (e.tagName() == QLatin1String("body")) {
                hasBodyOrThread = true;
                QString lang    = e.attributeNS(NS_XML, "lang", "");
                if (lang.isEmpty() || !(lang = XMLHelper::sanitizedLang(lang)).isEmpty()) {
                    d->body[lang] = e.text();
                }
            } else if (e.tagName() == QLatin1String("thread")) {
                hasBodyOrThread = true;
                d->thread       = e.text();
            }
        } else if (isElementNS(e, QStringLiteral("urn:xmpp:forward:0"), QStringLiteral("forwarded"))) {
            directForward = e;
            ++directForwards;
        } else if (isElementNS(e, QStringLiteral("urn:xmpp:rtt:0"), QStringLiteral("rtt"))) {
            if (allowSensitiveExtensions && !d->rtt)
                d->rtt = Rtt::fromXml(e);
        } else if (e.tagName() == QLatin1String("event")
                   && e.namespaceURI() == QLatin1String("http://jabber.org/protocol/pubsub#event")) {
            constexpr auto pubSubEventNs = "http://jabber.org/protocol/pubsub#event";
            for (auto eventElement = e.firstChildElement(); !eventElement.isNull();
                 eventElement      = eventElement.nextSiblingElement()) {
                const QString localName = eventElement.localName().isEmpty()
                    ? eventElement.tagName().section(QLatin1Char(':'), -1)
                    : eventElement.localName();
                if (!eventElement.namespaceURI().isEmpty()
                    && eventElement.namespaceURI() != QLatin1String(pubSubEventNs))
                    continue;

                PubSubEvent::Type eventType = PubSubEvent::Type::Unknown;
                if (localName == QLatin1String("items"))
                    eventType = PubSubEvent::Type::Items;
                else if (localName == QLatin1String("collection"))
                    eventType = PubSubEvent::Type::Collection;
                else if (localName == QLatin1String("configuration"))
                    eventType = PubSubEvent::Type::Configuration;
                else if (localName == QLatin1String("delete"))
                    eventType = PubSubEvent::Type::Delete;
                else if (localName == QLatin1String("purge"))
                    eventType = PubSubEvent::Type::Purge;
                else if (localName == QLatin1String("subscription"))
                    eventType = PubSubEvent::Type::Subscription;

                QList<PubSubItem>       items;
                QList<PubSubRetraction> retractions;
                if (eventType == PubSubEvent::Type::Items) {
                    for (auto itemElement = eventElement.firstChildElement(); !itemElement.isNull();
                         itemElement      = itemElement.nextSiblingElement()) {
                        const QString itemName = itemElement.localName().isEmpty()
                            ? itemElement.tagName().section(QLatin1Char(':'), -1)
                            : itemElement.localName();
                        if (itemName == QLatin1String("item")) {
                            items += PubSubItem(itemElement.attribute(QStringLiteral("id")),
                                                itemElement.firstChildElement());
                        } else if (itemName == QLatin1String("retract")) {
                            retractions += PubSubRetraction(itemElement.attribute(QStringLiteral("id")));
                        }
                    }
                }

                d->pubSubEvents += PubSubEvent(eventType, eventElement.attribute(QStringLiteral("node")), items,
                                               retractions, eventElement);
            }
        } else if (e.namespaceURI() == Jingle::MessageInitiation::ns()) {
            ++jmiElementCount;
            if (jmiElementCount == 1) {
                Jingle::MessageInitiation::DescriptionParser parser;
                if (jingleManager) {
                    parser = [jingleManager](const QDomElement &description) {
                        return jingleManager->parseMessageInitiationDescription(description);
                    };
                }
                d->jingleMessageInitiation = Jingle::MessageInitiation::fromXml(e, parser);
            } else {
                // XEP-0353 defines one JMI action per message stanza. Multiple
                // actions have no specified ordering or combined semantics, so
                // fail closed rather than inventing one.
                d->jingleMessageInitiation = {};
            }
        } else if ((e.localName().isEmpty() ? e.tagName() : e.localName()) == QLatin1String("unstyled")
                   && e.namespaceURI() == QLatin1String("urn:xmpp:styling:0")) {
            d->stylingDisabled = true;
        } else if (e.tagName() == QLatin1String("no-permanent-store")
                   && e.namespaceURI() == QLatin1String("urn:xmpp:hints")) {
            d->processingHints |= NoPermanentStore;
        } else if (e.tagName() == QLatin1String("no-store") && e.namespaceURI() == QLatin1String("urn:xmpp:hints")) {
            d->processingHints |= NoStore;
        } else if (e.tagName() == QLatin1String("no-copy") && e.namespaceURI() == QLatin1String("urn:xmpp:hints")) {
            d->processingHints |= NoCopy;
        } else if (e.tagName() == QLatin1String("store") && e.namespaceURI() == QLatin1String("urn:xmpp:hints")) {
            d->processingHints |= Store;
        } else if (e.localName() == QLatin1String("occupant-id")
                   && e.namespaceURI() == QLatin1String("urn:xmpp:occupant-id:0")) {
            ++occupantIdElements;
            if (occupantIdElements == 1)
                setOccupantId(e.attribute(QStringLiteral("id")));
        } else if (e.namespaceURI() == QLatin1String("urn:xmpp:mam:2")
                   && (e.localName().isEmpty() ? e.tagName() : e.localName()) == QLatin1String("result")) {
            if (!d->mamResult.isValid()) {
                d->mamResult.xml     = e;
                d->mamResult.queryId = e.attribute(QLatin1String("queryid"));
                d->mamResult.id      = e.attribute(QLatin1String("id"));
            }
        } else if (e.tagName() == QLatin1String("origin-id") && e.namespaceURI() == QLatin1String("urn:xmpp:sid:0")) {
            d->originId = e.attribute(QStringLiteral("id"));
        } else if (e.tagName() == QLatin1String("stanza-id") && e.namespaceURI() == QLatin1String("urn:xmpp:sid:0")) {
            addStanzaId({ Jid(e.attribute(QStringLiteral("by"))), e.attribute(QStringLiteral("id")) });
        } else if (e.tagName() == QLatin1String("reply") && e.namespaceURI() == QLatin1String("urn:xmpp:reply:0")) {
            setReply({ Jid(e.attribute(QStringLiteral("to"))), e.attribute(QStringLiteral("id")) });
        } else if (e.tagName() == QLatin1String("fallback")
                   && e.namespaceURI() == QLatin1String("urn:xmpp:fallback:0")) {
            pendingFallbacks.append(e);
        }

        else {
            // printf("extension element: [%s]\n", e.tagName().latin1());
        }
    }

    // Fallbacks may precede the body they describe.
    for (const auto &e : std::as_const(pendingFallbacks)) {
        Fallback fallback;
        fallback.for_ = e.attribute(QStringLiteral("for"));
        // A range needs both indices or neither; drop malformed ranges.
        const auto parseRanges = [&](const QString &name, QList<FallbackRange> &ranges) {
            const auto &fields = name == QLatin1String("body") ? d->body : d->subject;
            const auto language = fields.isEmpty() || fields.firstKey().isEmpty()
                ? XMLHelper::sanitizedLang(d->lang) : fields.firstKey();
            for (auto r = e.firstChildElement(name); !r.isNull(); r = r.nextSiblingElement(name)) {
                if (r.namespaceURI() != QLatin1String("urn:xmpp:fallback:0"))
                    continue;
                // Some clients explicitly scope ranges to a translation. Never
                // apply another body's offsets to the selected default text.
                const auto tag = r.attributeNS(NS_XML, "lang", e.attributeNS(NS_XML, "lang"));
                if (!tag.isEmpty() && (language.isEmpty() || XMLHelper::sanitizedLang(tag) != language))
                    continue;
                const bool hasStart = r.hasAttribute(QStringLiteral("start"));
                const bool hasEnd   = r.hasAttribute(QStringLiteral("end"));
                if (!hasStart && !hasEnd) {
                    ranges.append(FallbackRange());
                    continue;
                }
                bool          startOk = false, endOk = false;
                FallbackRange range { r.attribute(QStringLiteral("start")).toInt(&startOk),
                                      r.attribute(QStringLiteral("end")).toInt(&endOk) };
                if (hasStart && hasEnd && startOk && endOk && range.start >= 0 && range.end >= range.start)
                    ranges.append(range);
            }
        };
        const bool hasChildren = !e.firstChildElement().isNull();
        parseRanges(QStringLiteral("body"), fallback.body);
        parseRanges(QStringLiteral("subject"), fallback.subject);
        if (!hasChildren) {
            // No body/subject children: every body and subject is fallback.
            fallback.body.append(FallbackRange());
            fallback.subject.append(FallbackRange());
        }
        if (!fallback.body.isEmpty() || !fallback.subject.isEmpty())
            d->fallbacks.append(fallback);
    }

    if (allowSensitiveExtensions && directForwards == 1) {
        d->forwarding = Forwarding::quotedMessage(directForward);
        hasBodyOrThread |= d->forwarding.type() == Forwarding::ForwardedMessage;
    }

    // Multiple occupant IDs in one stanza are ambiguous: never select one.
    if (occupantIdElements != 1)
        d->occupantId.clear();

    d->pureSubject = hasSubject && !hasBodyOrThread; // this is somewhat important for muc

    if (s.type() == "error")
        d->error = s.error();

    // Bits of Binary XEP-0231
    nl = childElementsByTagNameNS(root, "urn:xmpp:bob", "data");
    for (n = 0; n < nl.count(); ++n) {
        addBoBData(BoBData(nl.item(n).toElement()));
    }

    // xhtml-im
    nl = childElementsByTagNameNS(root, "http://jabber.org/protocol/xhtml-im", "html");
    if (nl.count()) {
        nl = nl.item(0).childNodes();
        for (n = 0; n < nl.count(); ++n) {
            QDomElement e = nl.item(n).toElement();
            if (e.tagName() == "body" && e.namespaceURI() == "http://www.w3.org/1999/xhtml") {
                QString lang = e.attributeNS(NS_XML, "lang", "");
                if (lang.isEmpty() || !(lang = XMLHelper::sanitizedLang(lang)).isEmpty()) {
                    d->htmlElements[lang] = e;
                    d->htmlElements[lang].filterOutUnwanted(false); // just clear iframes and javascript event handlers
                }
            }
        }
    }

    // timestamp
    QDomElement t = childElementsByTagNameNS(root, "urn:xmpp:delay", "delay").item(0).toElement();
    QDateTime   stamp;
    const bool  modernDelay = !t.isNull();
    if (modernDelay) {
        stamp = XMLHelper::parseXmppDateTime(t.attribute("stamp"));
    } else {
        t = childElementsByTagNameNS(root, "jabber:x:delay", "x").item(0).toElement();
        if (!t.isNull()) {
            stamp = stamp2TS(t.attribute("stamp"));
        }
    }
    if (stamp.isValid()) {
        if (useTimeZoneOffset) {
            // The manual offset is applied to UTC, not to a supplied
            // non-UTC wall clock time.
            d->timeStamp = (modernDelay ? stamp.toUTC() : stamp).addSecs(timeZoneOffset * 3600);
        } else {
            // Legacy XEP-0091 stamps lack a timezone and are defined as UTC.
            // Modern XEP-0203 stamps already contain a UTC offset or 'Z'.
            if (!modernDelay) {
#if QT_VERSION < QT_VERSION_CHECK(6, 9, 0)
                stamp.setTimeSpec(Qt::UTC);
#else
                stamp.setTimeZone(QTimeZone::UTC);
#endif
            }
            d->timeStamp = stamp.toLocalTime();
        }
        d->timeStampSend = true;
        d->spooled       = true;
    } else {
        d->timeStamp     = QDateTime::currentDateTime();
        d->timeStampSend = false;
        d->spooled       = false;
    }

    // urls
    d->urlList.clear();
    nl = childElementsByTagNameNS(root, "jabber:x:oob", "x");
    for (n = 0; n < nl.count(); ++n) {
        QDomElement t = nl.item(n).toElement();
        Url         u;
        u.setUrl(t.elementsByTagName("url").item(0).toElement().text());
        u.setDesc(t.elementsByTagName("desc").item(0).toElement().text());
        d->urlList += u;
    }

    // events
    d->eventList.clear();
    nl = childElementsByTagNameNS(root, "jabber:x:event", "x");
    if (nl.count()) {
        nl = nl.item(0).childNodes();
        for (n = 0; n < nl.count(); ++n) {
            QString evtag = nl.item(n).toElement().tagName();
            if (evtag == "id") {
                d->eventId = nl.item(n).toElement().text();
            } else if (evtag == "displayed")
                d->eventList += DisplayedEvent;
            else if (evtag == "composing")
                d->eventList += ComposingEvent;
            else if (evtag == "delivered")
                d->eventList += DeliveredEvent;
        }
        if (d->eventList.isEmpty())
            d->eventList += CancelEvent;
    }

    // Chat states
    QString chatStateNS = "http://jabber.org/protocol/chatstates";
    t                   = childElementsByTagNameNS(root, chatStateNS, "active").item(0).toElement();
    if (!t.isNull())
        d->chatState = StateActive;
    t = childElementsByTagNameNS(root, chatStateNS, "composing").item(0).toElement();
    if (!t.isNull())
        d->chatState = StateComposing;
    t = childElementsByTagNameNS(root, chatStateNS, "paused").item(0).toElement();
    if (!t.isNull())
        d->chatState = StatePaused;
    t = childElementsByTagNameNS(root, chatStateNS, "inactive").item(0).toElement();
    if (!t.isNull())
        d->chatState = StateInactive;
    t = childElementsByTagNameNS(root, chatStateNS, "gone").item(0).toElement();
    if (!t.isNull())
        d->chatState = StateGone;

    // message receipts
    QString messageReceiptNS = "urn:xmpp:receipts";
    t                        = childElementsByTagNameNS(root, messageReceiptNS, "request").item(0).toElement();
    if (!t.isNull()) {
        d->messageReceipt = ReceiptRequest;
        d->messageReceiptId.clear();
    }
    t = childElementsByTagNameNS(root, messageReceiptNS, "received").item(0).toElement();
    if (!t.isNull()) {
        d->messageReceipt   = ReceiptReceived;
        d->messageReceiptId = t.attribute("id");
        if (d->messageReceiptId.isEmpty())
            d->messageReceiptId = id();
    }

    // XEP-0333: ignore malformed markers without a referenced stanza id.
    const QString displayedMarkerNS = QStringLiteral("urn:xmpp:chat-markers:0");
    d->markable                     = !childElementsByTagNameNS(root, displayedMarkerNS, "markable").isEmpty();
    t                    = childElementsByTagNameNS(root, displayedMarkerNS, "displayed").item(0).toElement();
    d->displayedMarkerId = t.attribute("id");

    // xsigned
    t = childElementsByTagNameNS(root, "jabber:x:signed", "x").item(0).toElement();
    if (!t.isNull())
        d->xsigned = t.text();
    else
        d->xsigned = QString();

    // xencrypted
    t = childElementsByTagNameNS(root, "jabber:x:encrypted", "x").item(0).toElement();
    if (!t.isNull())
        d->xencrypted = t.text();
    else
        d->xencrypted = QString();

    // addresses
    d->addressList.clear();
    nl = childElementsByTagNameNS(root, "http://jabber.org/protocol/address", "addresses");
    if (nl.count()) {
        QDomElement t = nl.item(0).toElement();
        nl            = t.elementsByTagName("address");
        for (n = 0; n < nl.count(); ++n) {
            d->addressList += Address(nl.item(n).toElement());
        }
    }

    // roster item exchange
    d->rosterExchangeItems.clear();
    nl = childElementsByTagNameNS(root, "http://jabber.org/protocol/rosterx", "x");
    if (nl.count()) {
        QDomElement t = nl.item(0).toElement();
        nl            = t.elementsByTagName("item");
        for (n = 0; n < nl.count(); ++n) {
            RosterExchangeItem it = RosterExchangeItem(nl.item(n).toElement());
            if (!it.isNull())
                d->rosterExchangeItems += it;
        }
    }

    // invite
    t = childElementsByTagNameNS(root, "jabber:x:conference", "x").item(0).toElement();
    if (!t.isNull())
        d->invite = t.attribute("jid");
    else
        d->invite = QString();

    // nick
    t = childElementsByTagNameNS(root, "http://jabber.org/protocol/nick", "nick").item(0).toElement();
    if (!t.isNull())
        d->nick = t.text();
    else
        d->nick = QString();

    t = childElementsByTagNameNS(root, "http://jabber.org/protocol/muc#user", "x").item(0).toElement();
    if (!t.isNull()) {
        d->hasMUCUser = true;
        for (QDomNode muc_n = t.firstChild(); !muc_n.isNull(); muc_n = muc_n.nextSibling()) {
            QDomElement muc_e = muc_n.toElement();
            if (muc_e.isNull())
                continue;
            if (muc_e.tagName() == "status") {
                addMUCStatus(muc_e.attribute("code").toInt());
            } else if (muc_e.tagName() == "invite") {
                MUCInvite inv(muc_e);
                if (!inv.isNull())
                    addMUCInvite(inv);
            } else if (muc_e.tagName() == "decline") {
                setMUCDecline(MUCDecline(muc_e));
            } else if (muc_e.tagName() == "password") {
                setMUCPassword(muc_e.text());
            }
        }
    }

    // http auth
    t = childElementsByTagNameNS(root, "http://jabber.org/protocol/http-auth", "confirm").item(0).toElement();
    if (!t.isNull()) {
        d->httpAuthRequest = HttpAuthRequest(t);
    } else {
        d->httpAuthRequest = HttpAuthRequest();
    }

    QDomElement captcha   = childElementsByTagNameNS(root, "urn:xmpp:captcha", "captcha").item(0).toElement();
    QDomElement xdataRoot = root;
    if (!captcha.isNull()) {
        xdataRoot = captcha;
    }

    // data form
    t = childElementsByTagNameNS(xdataRoot, "jabber:x:data", "x").item(0).toElement();
    if (!t.isNull()) {
        d->xdata.fromXml(t);
    }

    t = childElementsByTagNameNS(root, IBBManager::ns(), "data").item(0).toElement();
    if (!t.isNull()) {
        d->ibbData.fromXml(t);
    }
    t = childElementsByTagNameNS(root, "urn:xmpp:message-correct:0", "replace").item(0).toElement();
    if (!t.isNull()) {
        d->replaceId = t.attribute("id");
    }

    // XEP-0385 SIMS and XEP-0372 Reference
    auto references = childElementsByTagNameNS(root, REFERENCE_NS, QString::fromLatin1("reference"));
    for (int i = 0; i < references.size(); i++) {
        Reference r;
        if (r.fromXml(references.at(i).toElement())) {
            d->references.append(r);
        }
    }

    // XEP-0447 Stateless File Sharing
    auto fileSharings = childElementsByTagNameNS(root, StatelessFileSharing::NS, QStringLiteral("file-sharing"));
    for (int i = 0; i < fileSharings.size(); ++i) {
        StatelessFileSharing::FileSharing sharing(fileSharings.at(i).toElement());
        if (sharing.isValid())
            d->fileSharings.append(sharing);
    }

    // XEP-0367 Message Attaching and XEP-0447 source attachments
    auto attach
        = childElementsByTagNameNS(root, StatelessFileSharing::MESSAGE_ATTACHING_NS, QStringLiteral("attach-to"))
              .item(0)
              .toElement();
    if (!attach.isNull())
        d->attachToId = attach.attribute(QStringLiteral("id"));
    auto attachedSources = childElementsByTagNameNS(root, StatelessFileSharing::NS, QStringLiteral("sources"));
    for (int i = 0; i < attachedSources.size(); ++i) {
        StatelessFileSharing::Sources sources(attachedSources.at(i).toElement());
        if (sources.isValid())
            d->attachedFileSources.append(sources);
    }

    // XEP-0358 direct publication. If an old sender omitted the required from
    // attribute, use the stanza sender as the session owner.
    auto publications = childElementsByTagNameNS(root, Jingle::JINGLEPUB_NS, QStringLiteral("jinglepub"));
    for (int i = 0; i < publications.size(); ++i) {
        auto element = publications.at(i).toElement();
        if (!element.hasAttribute(QStringLiteral("from")) && d->from.isValid())
            element.setAttribute(QStringLiteral("from"), d->from.full());
        Jingle::JinglePub publication(element);
        if (publication.isValid())
            d->jinglePublications.append(publication);
    }

    // XEP-0444 message reactions
    auto reactions
        = childElementsByTagNameNS(root, "urn:xmpp:reactions:0", QStringLiteral("reactions")).item(0).toElement();
    if (!reactions.isNull()) {
        d->reactions.targetId = reactions.attribute(QLatin1String("id"));
        if (!d->reactions.targetId.isEmpty()) {
            auto reactionTag = QStringLiteral("reaction");
            auto reaction    = reactions.firstChildElement(reactionTag);
            while (!reaction.isNull()) {
                d->reactions.reactions.insert(reaction.text().trimmed());
                reaction = reaction.nextSiblingElement(reactionTag);
            }
            d->reactions.reactions.squeeze();
        }
    }

    // XEP-0424 message retraction remains independent of XEP-0425 metadata.
    static const QString retractNs  = QStringLiteral("urn:xmpp:message-retract:1");
    static const QString moderateNs = QStringLiteral("urn:xmpp:message-moderate:1");
    const auto action = childElementsByTagNameNS(root, retractNs, QStringLiteral("retract")).item(0).toElement();
    d->retraction     = action.attribute(QStringLiteral("id"));

    // XEP-0425: an action must be from the bare MUC service; a MAM
    // tombstone can retain the original author's MUC occupant resource.
    // The consumer additionally verifies the room's disco feature and the
    // provenance of the MAM result. A tombstone is NOT a retract action.
    const auto tombstone = childElementsByTagNameNS(root, retractNs, QStringLiteral("retracted")).item(0).toElement();
    const auto actionModerated
        = childElementsByTagNameNS(action, moderateNs, QStringLiteral("moderated")).item(0).toElement();
    // A forged 'moderated' retraction from a MUC occupant must not fall
    // through into the ordinary XEP-0424 retraction consumer.
    if (d->type == Type::Groupchat && !actionModerated.isNull() && !d->from.isBare())
        d->retraction.clear();
    const bool isTombstone = !tombstone.isNull()
        && XMLHelper::parseXmppDateTime(tombstone.attribute(QStringLiteral("stamp"))).isValid();
    const bool isAction = !action.isNull() && !d->retraction.isEmpty() && d->from.isBare();
    if (d->type == Type::Groupchat && (isTombstone || isAction)) {
        const auto envelope  = isTombstone ? tombstone : action;
        const auto moderated = isTombstone
            ? childElementsByTagNameNS(envelope, moderateNs, QStringLiteral("moderated")).item(0).toElement()
            : actionModerated;
        if (!moderated.isNull()) {
            const auto byText = moderated.attribute(QStringLiteral("by"));
            const Jid  by(byText);
            if (byText.isEmpty() || by.isValid()) {
                d->moderatedRetraction.kind
                    = isTombstone ? ModeratedRetraction::Kind::Tombstone : ModeratedRetraction::Kind::Action;
                d->moderatedRetraction.by = by;
                const auto occupant = childElementsByTagNameNS(moderated, QStringLiteral("urn:xmpp:occupant-id:0"),
                                                               QStringLiteral("occupant-id"))
                                          .item(0)
                                          .toElement();
                const auto occupantId = occupant.attribute(QStringLiteral("id"));
                if (!occupantId.isEmpty() && occupantId.toUcs4().size() <= 128)
                    d->moderatedRetraction.moderatorOccupantId = occupantId;
                const auto reason
                    = childElementsByTagNameNS(envelope, retractNs, QStringLiteral("reason")).item(0).toElement();
                d->moderatedRetraction.reason = reason.text();
                if (isTombstone)
                    d->moderatedRetraction.stamp = tombstone.attribute(QStringLiteral("stamp"));
            }
        }
    }
    return true;
}

/*!
    Error object used to deny a request.
*/
Stanza::Error HttpAuthRequest::denyError(Stanza::Error::ErrorType::Auth, Stanza::Error::ErrorCond::NotAuthorized);

/*!
    Constructs request of resource URL \a u, made by method \a m, with transaction id \a i.
*/
HttpAuthRequest::HttpAuthRequest(const QString &m, const QString &u, const QString &i) :
    method_(m), url_(u), id_(i), hasId_(true)
{
}

/*!
        Constructs request of resource URL \a u, made by method \a m, without transaction id.
*/
HttpAuthRequest::HttpAuthRequest(const QString &m, const QString &u) : method_(m), url_(u), hasId_(false) { }

/*!
    Constructs request object by reading XML <confirm/> element \a e.
*/
HttpAuthRequest::HttpAuthRequest(const QDomElement &e) { fromXml(e); }

/*!
    Returns true is object is empty (not valid).
*/
bool HttpAuthRequest::isEmpty() const { return method_.isEmpty() && url_.isEmpty(); }

/*!
    Sets request method.
*/
void HttpAuthRequest::setMethod(const QString &m) { method_ = m; }

/*!
    Sets requested URL.
*/
void HttpAuthRequest::setUrl(const QString &u) { url_ = u; }

/*!
    Sets transaction identifier.
*/
void HttpAuthRequest::setId(const QString &i)
{
    id_    = i;
    hasId_ = true;
}

/*!
    Returns request method.
*/
QString HttpAuthRequest::method() const { return method_; }

/*!
    Returns requested URL.
*/
QString HttpAuthRequest::url() const { return url_; }

/*!
    Returns transaction identifier.
    Empty QString may mean both empty id or no id. Use hasId() to tell the difference.
*/
QString HttpAuthRequest::id() const { return id_; }

/*!
    Returns true if the request contains transaction id.
*/
bool HttpAuthRequest::hasId() const { return hasId_; }

/*!
    Returns XML element representing the request.
    If object is empty, this function returns empty element.
*/
QDomElement HttpAuthRequest::toXml(QDomDocument &doc) const
{
    QDomElement e;
    if (isEmpty())
        return e;

    e = doc.createElementNS("http://jabber.org/protocol/http-auth", "confirm");

    if (hasId_)
        e.setAttribute("id", id_);
    e.setAttribute("method", method_);
    e.setAttribute("url", url_);

    return e;
}

/*!
    Reads request data from XML element \a e.
*/
bool HttpAuthRequest::fromXml(const QDomElement &e)
{
    if (e.tagName() != "confirm")
        return false;

    hasId_ = e.hasAttribute("id");
    if (hasId_)
        id_ = e.attribute("id");

    method_ = e.attribute("method");
    url_    = e.attribute("url");

    return true;
}

//---------------------------------------------------------------------------
// Subscription
//---------------------------------------------------------------------------
Subscription::Subscription(SubType type) { value = type; }

int Subscription::type() const { return value; }

QString Subscription::toString() const
{
    switch (value) {
    case Remove:
        return "remove";
    case Both:
        return "both";
    case From:
        return "from";
    case To:
        return "to";
    case None:
    default:
        return "none";
    }
}

bool Subscription::fromString(const QString &s)
{
    if (s == QLatin1String("remove"))
        value = Remove;
    else if (s == QLatin1String("both"))
        value = Both;
    else if (s == QLatin1String("from"))
        value = From;
    else if (s == QLatin1String("to"))
        value = To;
    else if (s.isEmpty() || s == QLatin1String("none"))
        value = None;
    else
        return false;

    return true;
}

//---------------------------------------------------------------------------
// Status
//---------------------------------------------------------------------------
/**
 * Default constructor.
 */
CapsSpec::CapsSpec() { }

/**
 * \brief Basic constructor.
 * @param node the node
 * @param ven the version
 * @param ext the list of extensions (separated by spaces)
 */
CapsSpec::CapsSpec(const QString &node, XMPP::CapsSpec::AlgoOpt hashAlgo, const QString &ver) :
    node_(node), ver_(ver), hashAlgo_(hashAlgo)
{
}

CapsSpec::CapsSpec(const DiscoItem &disco, QCryptographicHash::Algorithm hashAlgo) :
    node_(disco.node().section('#', 0, 0)), ver_(disco.capsHash(hashAlgo)), hashAlgo_(hashAlgo)
{
}

/**
 * @brief Checks for validity
 * @return true on valid
 */
bool CapsSpec::isValid() const { return !node_.isEmpty() && !ver_.isEmpty() && hashAlgo_; }

/**
 * \brief Returns the node of the capabilities specification.
 */
const QString &CapsSpec::node() const { return node_; }

/**
 * \brief Returns the version of the capabilities specification.
 */
const QString &CapsSpec::version() const { return ver_; }

XMPP::CapsSpec::AlgoOpt CapsSpec::hashAlgorithm() const { return hashAlgo_; }

QDomElement CapsSpec::toXml(QDomDocument *doc) const
{
    QDomElement c = doc->createElementNS(NS_CAPS, "c");
    if (hashAlgo_) {
        QString algo = cryptoMap().key(*hashAlgo_);
        c.setAttribute("hash", algo);
    } else {
        c.setAttribute("hash", "");
    }
    c.setAttribute("node", node_);
    c.setAttribute("ver", ver_);
    return c;
}

CapsSpec CapsSpec::fromXml(const QDomElement &e)
{
    QString    node     = e.attribute("node");
    QString    ver      = e.attribute("ver");
    QString    hashAlgo = e.attribute("hash").toLower();
    QString    ext      = e.attribute("ext"); // deprecated. let it be here till 2018
    CryptoMap &cm       = cryptoMap();
    CapsSpec   cs;
    if (!node.isEmpty() && !ver.isEmpty()) {
        std::optional<QCryptographicHash::Algorithm> algo;
        CryptoMap::ConstIterator                     it;
        if (!hashAlgo.isEmpty() && (it = cm.constFind(hashAlgo)) != cm.constEnd()) {
            algo = it.value();
        }
        cs = CapsSpec(node, algo, ver);
        if (!ext.isEmpty()) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            cs.ext_ = ext.split(" ", Qt::SkipEmptyParts);
#else
            cs.ext_ = ext.split(" ", QString::SkipEmptyParts);
#endif
        }
    }
    return cs;
}

CapsSpec::CryptoMap &CapsSpec::cryptoMap()
{
    static CryptoMap cm;
    if (cm.isEmpty()) {
        cm.insert("md5", QCryptographicHash::Md5);
        cm.insert("sha-1", QCryptographicHash::Sha1);
        cm.insert("sha-224", QCryptographicHash::Sha224);
        cm.insert("sha-256", QCryptographicHash::Sha256);
        cm.insert("sha-384", QCryptographicHash::Sha384);
        cm.insert("sha-512", QCryptographicHash::Sha512);
    }
    return cm;
}

/**
 * \brief Flattens the caps specification into the set of 'simple'
 * specifications.
 * A 'simple' specification is a specification with exactly one extension,
 * or with the version number as the extension.
 *
 * Example: A caps specification with node=https://psi-im.org, version=0.10,
 * and ext='achat vchat' would be expanded into the following list of specs:
 *    node=https://psi-im.org, ver=0.10, ext=0.10
 *    node=https://psi-im.org, ver=0.10, ext=achat
 *    node=https://psi-im.org, ver=0.10, ext=vchat
 */
QString CapsSpec::flatten() const
{
    if (isValid())
        return node_ + QLatin1String("#") + ver_;
    return QString();
}

void CapsSpec::resetVersion() { ver_.clear(); }

bool CapsSpec::operator==(const CapsSpec &s) const
{
    return (node() == s.node() && version() == s.version() && hashAlgorithm() == s.hashAlgorithm());
}

bool CapsSpec::operator!=(const CapsSpec &s) const { return !((*this) == s); }

bool CapsSpec::operator<(const CapsSpec &s) const
{
    return (node() != s.node()
                ? node() < s.node()
                : (version() != s.version() ? version() < s.version() : hashAlgorithm() < s.hashAlgorithm()));
}

class StatusPrivate : public QSharedData {
public:
    StatusPrivate() = default;

    int       priority = 0;
    QString   show, status, key;
    QDateTime timeStamp;
    bool      isAvailable = false;
    bool      isInvisible = false;

    std::optional<QByteArray> photoHash;

    QString xsigned;
    // gabber song extension
    QString        songTitle;
    CapsSpec       caps;
    QList<BoBData> bobDataList;

    // MUC
    QString    occupantId; // XEP-0421, untrusted until room disco
    bool       isMUC         = false;
    bool       hasMUCItem    = false;
    bool       hasMUCDestroy = false;
    MUCItem    mucItem;
    MUCDestroy mucDestroy;
    QList<int> mucStatuses;
    QString    mucPassword;
    int        mucHistoryMaxChars   = -1;
    int        mucHistoryMaxStanzas = -1;
    int        mucHistorySeconds    = -1;
    QDateTime  mucHistorySince;

    int     ecode = -1;
    QString estr;
};

Status::Status(const QString &show, const QString &status, int priority, bool available) : d(new StatusPrivate)
{
    d->isAvailable = available;
    d->show        = show;
    d->status      = status;
    d->priority    = priority;
    d->timeStamp   = QDateTime::currentDateTime();
    d->isInvisible = false;
}

Status::Status(Type type, const QString &status, int priority) : d(new StatusPrivate)
{
    d->status    = status;
    d->priority  = priority;
    d->timeStamp = QDateTime::currentDateTime();
    setType(type);
}

Status::Status(const Status &other) : d(other.d) { }

Status &Status::operator=(const Status &other)
{
    d = other.d;
    return *this;
}

Status::~Status() { }

bool Status::hasError() const { return (d->ecode != -1); }

void Status::setError(int code, const QString &str)
{
    d->ecode = code;
    d->estr  = str;
}

void Status::setIsAvailable(bool available) { d->isAvailable = available; }

void Status::setIsInvisible(bool invisible) { d->isInvisible = invisible; }

void Status::setPriority(int x) { d->priority = x; }

void Status::setType(Status::Type _type)
{
    bool    available = true;
    bool    invisible = false;
    QString show;
    switch (_type) {
    case Away:
        show = "away";
        break;
    case FFC:
        show = "chat";
        break;
    case XA:
        show = "xa";
        break;
    case DND:
        show = "dnd";
        break;
    case Offline:
        available = false;
        break;
    case Invisible:
        invisible = true;
        break;
    default:
        break;
    }
    setShow(show);
    setIsAvailable(available);
    setIsInvisible(invisible);
}

Status::Type Status::txt2type(const QString &stat)
{
    if (stat == "offline")
        return XMPP::Status::Offline;
    else if (stat == "online")
        return XMPP::Status::Online;
    else if (stat == "away")
        return XMPP::Status::Away;
    else if (stat == "xa")
        return XMPP::Status::XA;
    else if (stat == "dnd")
        return XMPP::Status::DND;
    else if (stat == "invisible")
        return XMPP::Status::Invisible;
    else if (stat == "chat")
        return XMPP::Status::FFC;
    else
        return XMPP::Status::Away;
}

void Status::setType(const QString &stat) { setType(txt2type(stat)); }

void Status::setShow(const QString &_show) { d->show = _show; }

void Status::setStatus(const QString &_status) { d->status = _status; }

void Status::setTimeStamp(const QDateTime &_timestamp) { d->timeStamp = _timestamp; }

void Status::setKeyID(const QString &key) { d->key = key; }

void Status::setXSigned(const QString &s) { d->xsigned = s; }

void Status::setSongTitle(const QString &_songtitle) { d->songTitle = _songtitle; }

void Status::setCaps(const CapsSpec &caps) { d->caps = caps; }

void Status::setMUC() { d->isMUC = true; }

void Status::setOccupantId(const QString &id) { d->occupantId = id.toUcs4().size() <= 128 ? id : QString(); }

void Status::setMUCItem(const MUCItem &i)
{
    d->hasMUCItem = true;
    d->mucItem    = i;
}

void Status::setMUCDestroy(const MUCDestroy &i)
{
    d->hasMUCDestroy = true;
    d->mucDestroy    = i;
}

void Status::setMUCHistory(int maxchars, int maxstanzas, int seconds, const QDateTime &since)
{
    d->mucHistoryMaxChars   = maxchars;
    d->mucHistoryMaxStanzas = maxstanzas;
    d->mucHistorySeconds    = seconds;
    d->mucHistorySince      = since;
}

const std::optional<QByteArray> &Status::photoHash() const { return d->photoHash; }

void Status::setPhotoHash(const QByteArray &h) { d->photoHash = h; }

void Status::addBoBData(const BoBData &bob) { d->bobDataList.append(bob); }

QList<BoBData> Status::bobDataList() const { return d->bobDataList; }

bool Status::isAvailable() const { return d->isAvailable; }

bool Status::isAway() const { return (d->show == "away" || d->show == "xa" || d->show == "dnd"); }

bool Status::isInvisible() const { return d->isInvisible; }

int Status::priority() const { return d->priority; }

Status::Type Status::type() const
{
    Status::Type type = Status::Online;
    if (!isAvailable()) {
        type = Status::Offline;
    } else if (isInvisible()) {
        type = Status::Invisible;
    } else {
        QString s = show();
        if (s == "away")
            type = Status::Away;
        else if (s == "xa")
            type = Status::XA;
        else if (s == "dnd")
            type = Status::DND;
        else if (s == "chat")
            type = Status::FFC;
    }
    return type;
}

QString Status::typeString() const
{
    QString stat;
    switch (type()) {
    case XMPP::Status::Offline:
        stat = "offline";
        break;
    case XMPP::Status::Online:
        stat = "online";
        break;
    case XMPP::Status::Away:
        stat = "away";
        break;
    case XMPP::Status::XA:
        stat = "xa";
        break;
    case XMPP::Status::DND:
        stat = "dnd";
        break;
    case XMPP::Status::Invisible:
        stat = "invisible";
        break;
    case XMPP::Status::FFC:
        stat = "chat";
        break;
    default:
        stat = "away";
    }
    return stat;
}

const QString &Status::show() const { return d->show; }
const QString &Status::status() const { return d->status; }

QDateTime Status::timeStamp() const { return d->timeStamp; }

const QString &Status::keyID() const { return d->key; }

const QString &Status::xsigned() const { return d->xsigned; }

const QString &Status::songTitle() const { return d->songTitle; }

const CapsSpec &Status::caps() const { return d->caps; }

bool Status::isMUC() const { return d->isMUC || !d->mucPassword.isEmpty() || hasMUCHistory(); }

QString Status::occupantId() const { return d->occupantId; }

bool Status::hasMUCItem() const { return d->hasMUCItem; }

const MUCItem &Status::mucItem() const { return d->mucItem; }

bool Status::hasMUCDestroy() const { return d->hasMUCDestroy; }

const MUCDestroy &Status::mucDestroy() const { return d->mucDestroy; }

const QList<int> &Status::getMUCStatuses() const { return d->mucStatuses; }

void Status::addMUCStatus(int i) { d->mucStatuses += i; }

const QString &Status::mucPassword() const { return d->mucPassword; }

bool Status::hasMUCHistory() const
{
    return d->mucHistoryMaxChars >= 0 || d->mucHistoryMaxStanzas >= 0 || d->mucHistorySeconds >= 0
        || !d->mucHistorySince.isNull();
}

int Status::mucHistoryMaxChars() const { return d->mucHistoryMaxChars; }

int Status::mucHistoryMaxStanzas() const { return d->mucHistoryMaxStanzas; }

int Status::mucHistorySeconds() const { return d->mucHistorySeconds; }

const QDateTime &Status::mucHistorySince() const { return d->mucHistorySince; }

void Status::setMUCPassword(const QString &i) { d->mucPassword = i; }

int Status::errorCode() const { return d->ecode; }

const QString &Status::errorString() const { return d->estr; }

//---------------------------------------------------------------------------
// Resource
//---------------------------------------------------------------------------
Resource::Resource(const QString &name, const Status &stat) : v_name(name), v_status(stat) { }

const QString &Resource::name() const { return v_name; }

int Resource::priority() const { return v_status.priority(); }

const Status &Resource::status() const { return v_status; }

void Resource::setName(const QString &_name) { v_name = _name; }

void Resource::setStatus(const Status &_status) { v_status = _status; }

//---------------------------------------------------------------------------
// ResourceList
//---------------------------------------------------------------------------
ResourceList::ResourceList() : QList<Resource>() { }

ResourceList::~ResourceList() { }

ResourceList::Iterator ResourceList::find(const QString &_find)
{
    for (ResourceList::Iterator it = begin(); it != end(); ++it) {
        if ((*it).name() == _find)
            return it;
    }

    return end();
}

ResourceList::Iterator ResourceList::priority()
{
    ResourceList::Iterator highest = end();

    for (ResourceList::Iterator it = begin(); it != end(); ++it) {
        if (highest == end() || (*it).priority() > (*highest).priority())
            highest = it;
    }

    return highest;
}

ResourceList::ConstIterator ResourceList::find(const QString &_find) const
{
    for (ResourceList::ConstIterator it = begin(); it != end(); ++it) {
        if ((*it).name() == _find)
            return it;
    }

    return end();
}

ResourceList::ConstIterator ResourceList::priority() const
{
    ResourceList::ConstIterator highest = end();

    for (ResourceList::ConstIterator it = begin(); it != end(); ++it) {
        if (highest == end() || (*it).priority() > (*highest).priority())
            highest = it;
    }

    return highest;
}

//---------------------------------------------------------------------------
// RosterItem
//---------------------------------------------------------------------------
RosterItem::RosterItem(const Jid &_jid) : v_jid(_jid), v_push(false) { }

RosterItem::RosterItem(const RosterItem &item) :
    v_jid(item.v_jid), v_name(item.v_name), v_groups(item.v_groups), v_subscription(item.v_subscription),
    v_ask(item.v_ask), v_push(item.v_push)
{
}

RosterItem::~RosterItem() { }

const Jid &RosterItem::jid() const { return v_jid; }

const QString &RosterItem::name() const { return v_name; }

const QStringList &RosterItem::groups() const { return v_groups; }

const Subscription &RosterItem::subscription() const { return v_subscription; }

const QString &RosterItem::ask() const { return v_ask; }

bool RosterItem::isPush() const { return v_push; }

bool RosterItem::inGroup(const QString &g) const
{
    for (const auto &vgroup : v_groups) {
        if (vgroup == g)
            return true;
    }
    return false;
}

void RosterItem::setJid(const Jid &_jid) { v_jid = _jid; }

void RosterItem::setName(const QString &_name) { v_name = _name; }

void RosterItem::setGroups(const QStringList &_groups) { v_groups = _groups; }

void RosterItem::setSubscription(const Subscription &type) { v_subscription = type; }

void RosterItem::setAsk(const QString &_ask) { v_ask = _ask; }

void RosterItem::setIsPush(bool b) { v_push = b; }

bool RosterItem::addGroup(const QString &g)
{
    if (inGroup(g))
        return false;

    v_groups += g;
    return true;
}

bool RosterItem::removeGroup(const QString &g)
{
    for (QStringList::Iterator it = v_groups.begin(); it != v_groups.end(); ++it) {
        if (*it == g) {
            v_groups.erase(it);
            return true;
        }
    }

    return false;
}

QDomElement RosterItem::toXml(QDomDocument *doc) const
{
    QDomElement item = doc->createElement("item");
    item.setAttribute("jid", v_jid.full());
    item.setAttribute("name", v_name);
    item.setAttribute("subscription", v_subscription.toString());
    if (!v_ask.isEmpty())
        item.setAttribute("ask", v_ask);
    for (const auto &vgroup : v_groups)
        item.appendChild(textTag(doc, "group", vgroup));

    return item;
}

bool RosterItem::fromXml(const QDomElement &item)
{
    if (item.tagName() != "item")
        return false;

    Jid j(item.attribute("jid"));
    if (!j.isValid())
        return false;

    QString na = item.attribute("name");

    Subscription s;
    if (!s.fromString(item.attribute("subscription")))
        return false;

    QStringList g;
    for (QDomNode n = item.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if (i.isNull())
            continue;
        if (i.tagName() == "group")
            g += tagContent(i);
    }
    QString a = item.attribute("ask");

    v_jid          = j;
    v_name         = na;
    v_subscription = s;
    v_groups       = g;
    v_ask          = a;

    return true;
}

//---------------------------------------------------------------------------
// Roster
//---------------------------------------------------------------------------
class Roster::Private {
public:
    QString groupsDelimiter;
};

Roster::Roster() : QList<RosterItem>(), d(new Roster::Private) { }

Roster::~Roster() { delete d; }

Roster::Roster(const Roster &other) : QList<RosterItem>(other), d(new Roster::Private)
{
    d->groupsDelimiter = other.d->groupsDelimiter;
}

Roster &Roster::operator=(const Roster &other)
{
    QList<RosterItem>::operator=(other);
    d->groupsDelimiter = other.d->groupsDelimiter;
    return *this;
}

Roster::Iterator Roster::find(const Jid &j)
{
    for (Roster::Iterator it = begin(); it != end(); ++it) {
        if ((*it).jid().compare(j))
            return it;
    }

    return end();
}

Roster::ConstIterator Roster::find(const Jid &j) const
{
    for (Roster::ConstIterator it = begin(); it != end(); ++it) {
        if ((*it).jid().compare(j))
            return it;
    }

    return end();
}

void Roster::setGroupsDelimiter(const QString &groupsDelimiter) { d->groupsDelimiter = groupsDelimiter; }

QString Roster::groupsDelimiter() const { return d->groupsDelimiter; }

//---------------------------------------------------------------------------
// FormField
//---------------------------------------------------------------------------
FormField::FormField(const QString &type, const QString &value)
{
    v_type = misc;
    if (!type.isEmpty()) {
        int x = tagNameToType(type);
        if (x != -1)
            v_type = x;
    }
    v_value = value;
}

FormField::~FormField() { }

int FormField::type() const { return v_type; }

QString FormField::realName() const { return typeToTagName(v_type); }

QString FormField::fieldName() const
{
    switch (v_type) {
    case username:
        return QObject::tr("Username");
    case nick:
        return QObject::tr("Nickname");
    case password:
        return QObject::tr("Password");
    case name:
        return QObject::tr("Name");
    case first:
        return QObject::tr("First Name");
    case last:
        return QObject::tr("Last Name");
    case email:
        return QObject::tr("E-mail");
    case address:
        return QObject::tr("Address");
    case city:
        return QObject::tr("City");
    case state:
        return QObject::tr("State");
    case zip:
        return QObject::tr("Zipcode");
    case phone:
        return QObject::tr("Phone");
    case url:
        return QObject::tr("URL");
    case date:
        return QObject::tr("Date");
    case misc:
        return QObject::tr("Misc");
    default:
        return "";
    };
}

bool FormField::isSecret() const { return (type() == password); }

const QString &FormField::value() const { return v_value; }

void FormField::setType(int x) { v_type = x; }

bool FormField::setType(const QString &in)
{
    int x = tagNameToType(in);
    if (x == -1)
        return false;

    v_type = x;
    return true;
}

void FormField::setValue(const QString &in) { v_value = in; }

int FormField::tagNameToType(const QString &in) const
{
    if (!in.compare("username"))
        return username;
    if (!in.compare("nick"))
        return nick;
    if (!in.compare("password"))
        return password;
    if (!in.compare("name"))
        return name;
    if (!in.compare("first"))
        return first;
    if (!in.compare("last"))
        return last;
    if (!in.compare("email"))
        return email;
    if (!in.compare("address"))
        return address;
    if (!in.compare("city"))
        return city;
    if (!in.compare("state"))
        return state;
    if (!in.compare("zip"))
        return zip;
    if (!in.compare("phone"))
        return phone;
    if (!in.compare("url"))
        return url;
    if (!in.compare("date"))
        return date;
    if (!in.compare("misc"))
        return misc;

    return -1;
}

QString FormField::typeToTagName(int type) const
{
    switch (type) {
    case username:
        return "username";
    case nick:
        return "nick";
    case password:
        return "password";
    case name:
        return "name";
    case first:
        return "first";
    case last:
        return "last";
    case email:
        return "email";
    case address:
        return "address";
    case city:
        return "city";
    case state:
        return "state";
    case zip:
        return "zipcode";
    case phone:
        return "phone";
    case url:
        return "url";
    case date:
        return "date";
    case misc:
        return "misc";
    default:
        return "";
    };
}

//---------------------------------------------------------------------------
// Form
//---------------------------------------------------------------------------
Form::Form(const Jid &j) : QList<FormField>() { setJid(j); }

Form::~Form() { }

Jid Form::jid() const { return v_jid; }

QString Form::instructions() const { return v_instructions; }

QString Form::key() const { return v_key; }

void Form::setJid(const Jid &j) { v_jid = j; }

void Form::setInstructions(const QString &s) { v_instructions = s; }

void Form::setKey(const QString &s) { v_key = s; }

//---------------------------------------------------------------------------
// SearchResult
//---------------------------------------------------------------------------
SearchResult::SearchResult(const Jid &jid) { setJid(jid); }

SearchResult::~SearchResult() { }

const Jid &SearchResult::jid() const { return v_jid; }

const QString &SearchResult::nick() const { return v_nick; }

const QString &SearchResult::first() const { return v_first; }

const QString &SearchResult::last() const { return v_last; }

const QString &SearchResult::email() const { return v_email; }

void SearchResult::setJid(const Jid &jid) { v_jid = jid; }

void SearchResult::setNick(const QString &nick) { v_nick = nick; }

void SearchResult::setFirst(const QString &first) { v_first = first; }

void SearchResult::setLast(const QString &last) { v_last = last; }

void SearchResult::setEmail(const QString &email) { v_email = email; }

//----------------------------------------------------------------------------
// PubSubEvent
//----------------------------------------------------------------------------
PubSubEvent::PubSubEvent() = default;

PubSubEvent::PubSubEvent(Type type, const QString &node, const QList<PubSubItem> &items,
                         const QList<PubSubRetraction> &retractions, const QDomElement &element) :
    type_(type), node_(node), items_(items), retractions_(retractions), element_(element)
{
}

PubSubEvent::Type PubSubEvent::type() const { return type_; }

const QString &PubSubEvent::node() const { return node_; }

const QList<PubSubItem> &PubSubEvent::items() const { return items_; }

const QList<PubSubRetraction> &PubSubEvent::retractions() const { return retractions_; }

const QDomElement &PubSubEvent::element() const { return element_; }

PubSubItem::PubSubItem() { }

PubSubItem::PubSubItem(const QString &id, const QDomElement &payload) : id_(id), payload_(payload) { }

const QString &PubSubItem::id() const { return id_; }

const QDomElement &PubSubItem::payload() const { return payload_; }

PubSubRetraction::PubSubRetraction() { }

PubSubRetraction::PubSubRetraction(const QString &id) : id_(id) { }

const QString &PubSubRetraction::id() const { return id_; }

// =========================================
//            CaptchaChallenge
// =========================================
class CaptchaChallengePrivate : public QSharedData {
public:
    CaptchaChallengePrivate() : state(CaptchaChallenge::New) { }

    CaptchaChallenge::State state;
    Jid                     arbiter;
    Jid                     offendedJid;
    XData                   form;
    QDateTime               dt;
    QString                 explanation;
    UrlList                 urls;
};

CaptchaChallenge::CaptchaChallenge() : d(new CaptchaChallengePrivate) { }

CaptchaChallenge::CaptchaChallenge(const CaptchaChallenge &other) : d(other.d) { }

CaptchaChallenge::CaptchaChallenge(const Message &m) : d(new CaptchaChallengePrivate)
{
    if (m.spooled()) {
        if (m.timeStamp().secsTo(QDateTime::currentDateTime()) < Timeout) {
            return;
        }
        d->dt = m.timeStamp();
    } else {
        d->dt = QDateTime::currentDateTime();
    }

    if (m.getForm().registrarType() != QLatin1String("urn:xmpp:captcha") || m.getForm().type() != XData::Data_Form
        || m.id().isEmpty())
        return;

    auto fieldOpt = m.getForm().findField("challenge");
    if (!fieldOpt || fieldOpt->value().value(0) != m.id())
        return;

    if (fieldOpt = m.getForm().findField("from"); !fieldOpt || fieldOpt->value().value(0).isEmpty())
        return;

    d->form        = m.getForm();
    d->explanation = m.body();
    d->urls        = m.urlList();
    d->arbiter     = m.from();
    d->offendedJid = Jid(fieldOpt->value().value(0));
}

CaptchaChallenge::~CaptchaChallenge() { }

CaptchaChallenge &CaptchaChallenge::operator=(const CaptchaChallenge &from)
{
    d = from.d;
    return *this;
}

const XData &CaptchaChallenge::form() const { return d->form; }

QString CaptchaChallenge::explanation() const { return d->explanation; }

const UrlList &CaptchaChallenge::urls() const { return d->urls; }

CaptchaChallenge::State CaptchaChallenge::state() const { return d->state; }

CaptchaChallenge::Result CaptchaChallenge::validateResponse(const XData &xd)
{
    Q_UNUSED(xd)
    d->state = Fail;
    return Unavailable; // TODO implement response validation
}

bool CaptchaChallenge::isValid() const
{
    return d->dt.isValid() && d->dt.secsTo(QDateTime::currentDateTime()) < Timeout && d->form.fields().count() > 0;
}

const Jid &CaptchaChallenge::offendedJid() const { return d->offendedJid; }

const Jid &CaptchaChallenge::arbiter() const { return d->arbiter; }

Thumbnail::Thumbnail(const QDomElement &el)
{
    QString ns(QLatin1String(XMPP_THUMBS_NS));
    if (el.namespaceURI() == ns) {
        uri      = QUrl(el.attribute("uri"), QUrl::StrictMode);
        mimeType = el.attribute("media-type");
        if (mimeType.isEmpty())
            mimeType = el.attribute("mime-type"); // legacy Iris serialization
        width  = el.attribute("width").toUInt();
        height = el.attribute("height").toUInt();
    }
}

QDomElement Thumbnail::toXml(QDomDocument *doc) const
{
    auto el = doc->createElementNS(XMPP_THUMBS_NS, QStringLiteral("thumbnail"));
    el.setAttribute("uri", uri.toString(QUrl::FullyEncoded));
    el.setAttribute("media-type", mimeType);
    if (width && height) {
        el.setAttribute("width", width);
        el.setAttribute("height", height);
    }
    return el;
}
} // namespace XMPP
