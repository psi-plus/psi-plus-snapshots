/*
 * xmpp_forwarding.h - Stanza Forwarding (XEP-0297)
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

#ifndef XMPP_FORWARDING_H
#define XMPP_FORWARDING_H

#include <QDateTime>
#include <QDomElement>
#include <QObject>
#include <memory>

#include <iris/xmpp-im/xmpp_message.h>

namespace XMPP {
class Client;
class Stream;
class Message;
class JT_PushMessage;

class Forwarding {
public:
    Forwarding();
    Forwarding(const Forwarding &);
    ~Forwarding();

    Forwarding &operator=(const Forwarding &);

    enum Type {
        ForwardedNone,
        ForwardedMessage,         // XEP-0297
        ForwardedCarbonsReceived, // XEP-0280
        ForwardedCarbonsSent,     // XEP-0280
    };
    Type type() const;
    void setType(Type type);
    bool isCarbons() const;

    QDateTime timeStamp() const;
    void      setTimeStamp(const QDateTime &ts);

    Message message() const;
    void    setMessage(const Message &msg);

    // Validate and copy only inert fields of a manual quote. A null result is not displayable.
    static Message projectMessage(const Message &source);

    // Receive-only metadata. No transferable sources, keys, hashes or thumbnails.
    struct Attachment {
        QString name, mediaType, description;
        std::optional<quint64> size, durationMs;
        std::optional<quint32> width, height;
        QByteArray amplitudes;
    };
    static constexpr int MaxAttachments = 16;
    static QList<Attachment> attachments(const Message &quote);
    static void setAttachments(Message &quote, const QList<Attachment> &files);

    // Inert XHTML-IM projection. One mask per UTF-16 code unit of the plain alternative.
    enum TextStyle { Strong = 1, Emphasis = 2, Code = 4 };
    static QByteArray textStyles(const Message &source);
    static bool       setTextStyles(Message &quote, const QByteArray &styles);

    // MAM/Carbons transport only. This dispatches the enclosed stanza to subscribers.
    bool        fromXml(const QDomElement &e, Client *client);
    QDomElement toXml(Stream *stream) const;

private:
    friend class Message;
    static Forwarding quotedMessage(const QDomElement &wrapper);

    Type      type_;
    QDateTime ts_;
    Message   msg_;
};

// Kept for binary compatibility. Direct quotes are decoded by Message::fromStanza.
class ForwardingManager : public QObject {
    Q_OBJECT

public:
    ForwardingManager(JT_PushMessage *push_m);
    ForwardingManager(const ForwardingManager &)            = delete;
    ForwardingManager &operator=(const ForwardingManager &) = delete;
    ~ForwardingManager();

    void setEnabled(bool enabled);
    bool isEnabled() const;

private:
    class Private;
    std::unique_ptr<Private> d;
};

}

#endif
