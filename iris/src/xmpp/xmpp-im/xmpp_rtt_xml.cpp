// SPDX-License-Identifier: LGPL-2.1-or-later
#include "xmpp_rtt_xml_p.h"
#include "xmpp_xmlcommon.h"

#include <limits>

namespace XMPP::Rtt {

std::u32string codePoints(const QString &text)
{
    const auto points = text.toUcs4();
    return std::u32string(points.begin(), points.end());
}
QString qString(const std::u32string &text)
{
    // Avoid the changed uint/char32_t overload of fromUcs4 across Qt 5 / Qt 6.
    QString result;
    for (const auto point : text) {
        if (point <= 0xffff)
            result.append(QChar(static_cast<ushort>(point)));
        else {
            result.append(QChar(QChar::highSurrogate(static_cast<uint>(point))));
            result.append(QChar(QChar::lowSurrogate(static_cast<uint>(point))));
        }
    }
    return result;
}

namespace {
    const auto ns = QStringLiteral("urn:xmpp:rtt:0");

    QString eventName(Event event)
    {
        switch (event) {
        case Event::New: return QStringLiteral("new");
        case Event::Reset: return QStringLiteral("reset");
        case Event::Edit: return QStringLiteral("edit");
        case Event::Init: return QStringLiteral("init");
        case Event::Cancel: return QStringLiteral("cancel");
        default: return {};
        }
    }

    Event parseEvent(const QString &name)
    {
        if (name.isEmpty() || name == QLatin1String("edit"))
            return Event::Edit;
        if (name == QLatin1String("new"))
            return Event::New;
        if (name == QLatin1String("reset"))
            return Event::Reset;
        if (name == QLatin1String("init"))
            return Event::Init;
        if (name == QLatin1String("cancel"))
            return Event::Cancel;
        return Event::Unknown;
    }

    bool control(Event event) { return event == Event::Init || event == Event::Cancel; }

    // Incoming out-of-range positions and counts are clipped by Receiver.
    // Saturate a syntactically valid decimal even if it exceeds int64_t.
    bool readInteger(const QString &value, std::int64_t &result)
    {
        const int start = value.startsWith(QLatin1Char('-')) || value.startsWith(QLatin1Char('+')) ? 1 : 0;
        if (start >= value.size())
            return false;
        for (int i = start; i < value.size(); ++i)
            if (value.at(i) < QLatin1Char('0') || value.at(i) > QLatin1Char('9'))
                return false;
        bool ok = false;
        result = value.toLongLong(&ok);
        if (!ok)
            result = start && value.at(0) == QLatin1Char('-')
                ? std::numeric_limits<std::int64_t>::min() : std::numeric_limits<std::int64_t>::max();
        return true;
    }

    bool validPacket(const Packet &packet, bool outgoing)
    {
        if (eventName(packet.event).isEmpty() || (!control(packet.event) && packet.sequence > MaxSequence)
            || !validText(packet.id) || packet.actions.size() > MaxActions
            || (control(packet.event) && !packet.actions.empty()))
            return false;
        std::size_t inserted = 0;
        for (const auto &action : packet.actions) {
            if (outgoing && ((action.position && *action.position < 0) || action.count < 0))
                return false;
            switch (action.kind) {
            case Kind::Insert:
                if (!validText(action.text) || action.text.size() > MaxText * 2 - inserted)
                    return false;
                inserted += action.text.size();
                break;
            case Kind::Erase:
            case Kind::Wait:
                if (!action.text.empty())
                    return false;
                break;
            default:
                return false;
            }
        }
        return true;
    }
} // namespace

bool validOutgoingPacket(const Packet &packet) { return validPacket(packet, true); }

QDomElement toXml(QDomDocument &doc, const Packet &packet)
{
    auto root = doc.createElementNS(ns, QStringLiteral("rtt"));
    if (!control(packet.event))
        root.setAttribute(QStringLiteral("seq"), QString::number(packet.sequence));
    if (packet.event != Event::Edit)
        root.setAttribute(QStringLiteral("event"), eventName(packet.event));
    if (!packet.id.empty())
        root.setAttribute(QStringLiteral("id"), qString(packet.id));

    for (const auto &action : packet.actions) {
        QDomElement element;
        switch (action.kind) {
        case Kind::Insert:
            element = textTagNS(&doc, ns, QStringLiteral("t"), qString(action.text));
            break;
        case Kind::Erase:
            element = doc.createElementNS(ns, QStringLiteral("e"));
            if (action.count != 1)
                element.setAttribute(QStringLiteral("n"), QString::number(action.count));
            break;
        case Kind::Wait:
            element = doc.createElementNS(ns, QStringLiteral("w"));
            element.setAttribute(QStringLiteral("n"), QString::number(action.count));
            break;
        }
        if (action.kind != Kind::Wait && action.position)
            element.setAttribute(QStringLiteral("p"), QString::number(*action.position));
        root.appendChild(element);
    }
    return root;
}

std::optional<Packet> fromXml(const QDomElement &root)
{
    if (!isElementNS(root, ns, QStringLiteral("rtt")))
        return {};
    Packet packet;
    packet.event = parseEvent(root.attribute(QStringLiteral("event")));
    if (packet.event == Event::Unknown)
        return {};
    const auto id = root.attribute(QStringLiteral("id"));
    if (id.size() > int(MaxText * 2))
        return {};
    packet.id = codePoints(id);

    if (!control(packet.event)) {
        std::int64_t seq;
        if (!readInteger(root.attribute(QStringLiteral("seq")), seq) || seq < 0 || seq > MaxSequence)
            return {};
        packet.sequence = static_cast<std::uint32_t>(seq);
    } else if (!root.firstChildElement().isNull()) {
        return {};
    }

    std::size_t inserted = 0;
    for (auto e = root.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
        Action action;
        if (isElementNS(e, ns, QStringLiteral("t"))) {
            action.kind = Kind::Insert;
            if (!e.firstChildElement().isNull())
                return {};
            const auto text = e.text();
            if (text.size() > int(MaxText * 2))
                return {};
            action.text = codePoints(text);
            if (action.text.size() > MaxText * 2 - inserted)
                return {};
            inserted += action.text.size();
        } else if (isElementNS(e, ns, QStringLiteral("e"))) {
            action.kind = Kind::Erase;
        } else if (isElementNS(e, ns, QStringLiteral("w"))) {
            action.kind = Kind::Wait;
        } else {
            continue; // Unknown actions are extensibility points in XEP-0301.
        }
        if (packet.actions.size() >= MaxActions)
            return {};
        if (action.kind != Kind::Wait && e.hasAttribute(QStringLiteral("p"))) {
            std::int64_t position;
            if (!readInteger(e.attribute(QStringLiteral("p")), position))
                return {};
            action.position = position;
        }
        if (action.kind != Kind::Insert && (action.kind == Kind::Wait || e.hasAttribute(QStringLiteral("n")))) {
            if (!readInteger(e.attribute(QStringLiteral("n")), action.count))
                return {};
        }
        if (action.kind != Kind::Insert && (!e.firstChildElement().isNull() || !e.text().trimmed().isEmpty()))
            return {};
        packet.actions.push_back(std::move(action));
    }
    return validPacket(packet, false) ? std::optional<Packet>(std::move(packet)) : std::nullopt;
}

} // namespace XMPP::Rtt
