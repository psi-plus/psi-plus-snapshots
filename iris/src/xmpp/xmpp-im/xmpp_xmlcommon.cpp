/*
 * xmlcommon.cpp - helper functions for dealing with XML
 * Copyright (C) 2001-2002  Justin Karneges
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

#include "xmpp_xmlcommon.h"

#include "xmpp_stanza.h"

#include <QColor>
#include <QDateTime>
#include <QLocale>
#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>

//----------------------------------------------------------------------------
// XDomNodeList
//----------------------------------------------------------------------------
XDomNodeList::XDomNodeList() { }

XDomNodeList::XDomNodeList(const XDomNodeList &from) : list(from.list) { }

XDomNodeList::XDomNodeList(const QDomNodeList &from)
{
    for (int n = 0; n < from.count(); ++n)
        list += from.item(n);
}

XDomNodeList::~XDomNodeList() { }

XDomNodeList &XDomNodeList::operator=(const XDomNodeList &from)
{
    list = from.list;
    return *this;
}

bool XDomNodeList::isEmpty() const { return list.isEmpty(); }

QDomNode XDomNodeList::item(int index) const { return list.value(index); }

uint XDomNodeList::length() const { return (uint)list.count(); }

bool XDomNodeList::operator==(const XDomNodeList &a) const { return (list == a.list); }

void XDomNodeList::append(const QDomNode &i) { list += i; }

// YYYYMMDDThh:mm:ss
QDateTime stamp2TS(const QString &ts)
{
    if (ts.length() != 17)
        return QDateTime();

    int year  = QStringView { ts }.mid(0, 4).toInt();
    int month = QStringView { ts }.mid(4, 2).toInt();
    int day   = QStringView { ts }.mid(6, 2).toInt();

    int hour = QStringView { ts }.mid(9, 2).toInt();
    int min  = QStringView { ts }.mid(12, 2).toInt();
    int sec  = QStringView { ts }.mid(15, 2).toInt();

    QDate xd;
    xd.setDate(year, month, day);
    if (!xd.isValid())
        return QDateTime();

    QTime xt;
    xt.setHMS(hour, min, sec);
    if (!xt.isValid())
        return QDateTime();

    return QDateTime(xd, xt);
}

bool stamp2TS(const QString &ts, QDateTime *d)
{
    QDateTime dateTime = stamp2TS(ts);
    if (dateTime.isNull())
        return false;

    *d = dateTime;

    return true;
}

QString TS2stamp(const QDateTime &d)
{
    QString str = QString::asprintf("%04d%02d%02dT%02d:%02d:%02d", d.date().year(), d.date().month(), d.date().day(),
                                    d.time().hour(), d.time().minute(), d.time().second());

    return str;
}

QDomElement textTag(QDomDocument *doc, const QString &name, const QString &content)
{
    QDomElement tag  = doc->createElement(name);
    QDomText    text = doc->createTextNode(content);
    tag.appendChild(text);

    return tag;
}

QDomElement textTagNS(QDomDocument *doc, const QString &ns, const QString &name, const QString &content)
{
    QDomElement tag  = doc->createElementNS(ns, name);
    QDomText    text = doc->createTextNode(content);
    tag.appendChild(text);

    return tag;
}

QString tagContent(const QDomElement &e)
{
    // look for some tag content
    for (QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomText i = n.toText();
        if (i.isNull())
            continue;
        return i.data();
    }

    return "";
}

bool isElementNS(const QDomElement &e, const QString &nsURI, const QString &localName)
{
    return !e.isNull() && e.namespaceURI() == nsURI && e.localName() == localName;
}

/**
 * \brief obtain direct child elements of a certain kind.  unlike
 *        elementsByTagNameNS, this function does not descend beyond the first
 *        level of children.
 * \param e parent element
 * \param nsURI namespace of the elements to find
 * \param localName local name of the elements to find
 * \return the node list of found elements (empty list if none are found)
 */
XDomNodeList childElementsByTagNameNS(const QDomElement &e, const QString &nsURI, const QString &localName)
{
    XDomNodeList out;
    for (QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (!n.isElement())
            continue;
        QDomElement i = n.toElement();
        if (isElementNS(i, nsURI, localName))
            out.append(i);
    }
    return out;
}

QDomElement firstChildElementByLocalName(const QDomElement &parent, const QString &localName)
{
    for (auto child = parent.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        const auto name
            = child.localName().isEmpty() ? child.tagName().section(QLatin1Char(':'), -1) : child.localName();
        if (name == localName)
            return child;
    }
    return {};
}

/**
 * \brief create a new IQ stanza
 * \param doc
 * \param type
 * \param to destination jid
 * \param id stanza id
 * \return the created stanza
 */
QDomElement createIQ(QDomDocument *doc, const QString &type, const QString &to, const QString &id)
{
    QDomElement iq = doc->createElement("iq");
    if (!type.isEmpty())
        iq.setAttribute("type", type);
    if (!to.isEmpty())
        iq.setAttribute("to", to);
    if (!id.isEmpty())
        iq.setAttribute("id", id);

    return iq;
}

/** \brief returns direct child element named "query"
 * \return the element (or a null QDomElemnt if not found)
 */
QDomElement queryTag(const QDomElement &e) { return e.firstChildElement("query"); }

QString queryNS(const QDomElement &e) { return e.firstChildElement("query").namespaceURI(); }

/**
    \brief Extracts the error code and description from the stanza element.

    This function finds the error element in the given stanza element \a e.

    You need to provide the base namespace of the stream to which this stanza belongs to
    (probably by using stream.baseNS() function).

    The error description is either error text extracted from XML
    or - if no text is found - the error name and description (separated by '\n') taken from RFC-3920
    or - if the error is not defined in the RFC - the empty string.

    Note: This function uses the Stanza::Error class,
    so it may guess missing values as defined in XEP-0086.

    \param e      the element representing stanza
    \param baseNS the base namespace of the stream
    \param code   if not NULL, will be filled with numeric error code
    \param str    if not NULL, will be filled with human readable error description
*/

void getErrorFromElement(const QDomElement &e, const QString &baseNS, int *code, QString *str)
{
    QDomElement tag = e.firstChildElement("error");
    if (tag.isNull())
        return;

    XMPP::Stanza::Error err;
    err.fromXml(tag, baseNS);

    if (code)
        *code = err.code();
    if (str)
        *str = err.toString();
}

QDomElement addCorrectNS(const QDomElement &e)
{
    int x;

    // grab child nodes
    /*QDomDocumentFragment frag = e.ownerDocument().createDocumentFragment();
    QDomNodeList nl = e.childNodes();
    for(x = 0; x < nl.count(); ++x)
        frag.appendChild(nl.item(x).cloneNode());*/

    // find from this to parent closest node with xmlns/namespaceURI
    QDomNode       n     = e;
    static QString xmlns = QStringLiteral("xmlns");
    while (!n.isNull() && !n.toElement().hasAttribute(xmlns) && n.toElement().namespaceURI().isEmpty())
        n = n.parentNode();
    QString ns;
    if (n.isNull() || !n.toElement().hasAttribute(xmlns)) { // if not found or it's namespaceURI
        if (n.toElement().namespaceURI().isEmpty()) { // if nothing found, then use default jabber:client namespace
            ns = "jabber:client";
        } else {
            ns = n.toElement().namespaceURI();
        }
    } else { // if found node with xmlns
        ns = n.toElement().attribute(xmlns);
    }
    // at this point `ns` is either detected namespace of `e` or jabber:client
    // make a new node
    QDomElement i = e.ownerDocument().createElementNS(ns, e.tagName());

    // copy attributes
    QDomNamedNodeMap al = e.attributes();
    for (x = 0; x < al.count(); ++x) {
        QDomAttr a = al.item(x).toAttr();
        if (a.name() != xmlns)
            i.setAttributeNodeNS(a.cloneNode().toAttr());
    }

    // copy children
    QDomNodeList nl = e.childNodes();
    for (x = 0; x < nl.count(); ++x) {
        QDomNode n = nl.item(x);
        if (n.isElement())
            i.appendChild(addCorrectNS(n.toElement()));
        else
            i.appendChild(n.cloneNode());
    }

    // i.appendChild(frag);
    return i;
}

//----------------------------------------------------------------------------
// XMLHelper
//----------------------------------------------------------------------------
namespace XMLHelper {

QDateTime parseXmppDateTime(const QString &stamp)
{
    // Qt also accepts dates, local times, omitted seconds and 24:00:00.
    // Require the full XMPP profile but leave calendar validation to Qt.
    constexpr int secondsEnd = 19; // yyyy-MM-ddTHH:mm:ss
    const auto zone = stamp.size() - (stamp.endsWith(QLatin1Char('Z')) ? 1 : 6);
    if (zone < secondsEnd)
        return {};
    auto suffix = stamp.mid(zone);
    if (suffix == QLatin1String("+00:00") || suffix == QLatin1String("-00:00"))
        suffix = QStringLiteral("Z");

    // Truncate excess precision consistently across Qt versions, without rounding into the next second.
    int millis = 0;
    if (zone > secondsEnd) {
        if (stamp[secondsEnd] != '.' || zone == secondsEnd + 1)
            return {};
        int scale = 100;
        for (auto i = secondsEnd + 1; i < zone; ++i) {
            if (stamp[i] < '0' || stamp[i] > '9')
                return {};
            millis += (stamp[i].unicode() - '0') * scale;
            scale /= 10;
        }
    }
    // Reject Qt's permissive spellings and normalizations, including malformed offsets.
    const auto seconds = stamp.left(secondsEnd) + suffix;
    const auto result  = QDateTime::fromString(seconds, Qt::ISODate);
    if (!result.isValid() || result.toString(Qt::ISODate) != seconds)
        return {};
    return result.addMSecs(millis);
}

QDomElement emptyTag(QDomDocument *doc, const QString &name)
{
    QDomElement tag = doc->createElement(name);

    return tag;
}

QDomElement emptyTagNS(QDomDocument *doc, const QString &ns, const QString &name)
{
    return doc->createElementNS(ns, name);
}

bool hasSubTag(const QDomElement &e, const QString &name) { return !e.firstChildElement(name).isNull(); }

QString subTagText(const QDomElement &e, const QString &name)
{
    QDomElement i = e.firstChildElement(name);
    if (!i.isNull())
        return i.text();
    return QString();
}

QDomElement textTag(QDomDocument &doc, const QString &name, const QString &content)
{
    QDomElement tag  = doc.createElement(name);
    QDomText    text = doc.createTextNode(content);
    tag.appendChild(text);

    return tag;
}

QDomElement textTag(QDomDocument &doc, const QString &name, qint64 content)
{
    QDomElement tag  = doc.createElement(name);
    QDomText    text = doc.createTextNode(QString::number(content));
    tag.appendChild(text);

    return tag;
}

QDomElement textTag(QDomDocument &doc, const QString &name, bool content)
{
    QDomElement tag  = doc.createElement(name);
    QDomText    text = doc.createTextNode(content ? "true" : "false");
    tag.appendChild(text);

    return tag;
}

QDomElement textTag(QDomDocument &doc, const QString &name, QSize &s)
{
    QString str = QString::asprintf("%d,%d", s.width(), s.height());

    QDomElement tag  = doc.createElement(name);
    QDomText    text = doc.createTextNode(str);
    tag.appendChild(text);

    return tag;
}

QDomElement textTag(QDomDocument &doc, const QString &name, QRect &r)
{
    QString str = QString::asprintf("%d,%d,%d,%d", r.x(), r.y(), r.width(), r.height());

    QDomElement tag  = doc.createElement(name);
    QDomText    text = doc.createTextNode(str);
    tag.appendChild(text);

    return tag;
}

QDomElement stringListToXml(QDomDocument &doc, const QString &name, const QStringList &l)
{
    QDomElement tag = doc.createElement(name);
    for (const auto &it : l)
        tag.appendChild(textTag(doc, "item", it));

    return tag;
}

/*QString tagContent(const QDomElement &e)
{
    // look for some tag content
    for(QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomText i = n.toText();
        if(i.isNull())
            continue;
        return i.data();
    }

    return "";
}*/

/*QDomElement findSubTag(const QDomElement &e, const QString &name, bool *found)
{
    if(found)
        *found = FALSE;

    for(QDomNode n = e.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if(i.isNull())
            continue;
        if(i.tagName() == name) {
            if(found)
                *found = TRUE;
            return i;
        }
    }

    QDomElement tmp;
    return tmp;
}*/

void readEntry(const QDomElement &e, const QString &name, QString *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    *v = tagContent(tag);
}

void readNumEntry(const QDomElement &e, const QString &name, int *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    *v = tagContent(tag).toInt();
}

void readBoolEntry(const QDomElement &e, const QString &name, bool *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    *v = tagContent(tag) == "true";
}

void readSizeEntry(const QDomElement &e, const QString &name, QSize *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    QStringList list = tagContent(tag).split(',');
    if (list.count() != 2)
        return;
    QSize s;
    s.setWidth(list[0].toInt());
    s.setHeight(list[1].toInt());
    *v = s;
}

void readRectEntry(const QDomElement &e, const QString &name, QRect *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    QStringList list = tagContent(tag).split(',');
    if (list.count() != 4)
        return;
    QRect r;
    r.setX(list[0].toInt());
    r.setY(list[1].toInt());
    r.setWidth(list[2].toInt());
    r.setHeight(list[3].toInt());
    *v = r;
}

void readColorEntry(const QDomElement &e, const QString &name, QColor *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QColor c;
    c.setNamedColor(tagContent(tag));
#else
    auto c = QColor::fromString(tagContent(tag));
#endif
    if (c.isValid())
        *v = c;
}

void xmlToStringList(const QDomElement &e, const QString &name, QStringList *v)
{
    QDomElement tag = e.firstChildElement(name);
    if (tag.isNull())
        return;
    QStringList list;
    for (QDomNode n = tag.firstChild(); !n.isNull(); n = n.nextSibling()) {
        QDomElement i = n.toElement();
        if (i.isNull())
            continue;
        if (i.tagName() == "item")
            list += tagContent(i);
    }
    *v = list;
}

void setBoolAttribute(QDomElement e, const QString &name, bool b) { e.setAttribute(name, b ? "true" : "false"); }

void readBoolAttribute(QDomElement e, const QString &name, bool *v)
{
    if (e.hasAttribute(name)) {
        QString s = e.attribute(name);
        *v        = s == "true";
    }
}

QString sanitizedLang(const QString &lang)
{
    if (!lang.isEmpty()) {
        QLocale l(lang);
        if (l != QLocale::c())
            return l.bcp47Name();
    }
    return QString();
}

void setTagText(QDomElement &e, const QString &text) { e.appendChild(e.ownerDocument().createTextNode(text)); }

QDomElement textTagNS(QDomDocument *doc, const QString &ns, const QString &name, const QString &content)
{
    return ::textTagNS(doc, ns, name, content);
}

QDomElement textTagNS(QDomDocument *doc, const QString &ns, const QString &name, const QByteArray &content)
{
    return ::textTagNS(doc, ns, name, QString::fromLatin1(content.toBase64()));
}

} // namespace XMLHelper
