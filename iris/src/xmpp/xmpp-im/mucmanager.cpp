// SPDX-License-Identifier: LGPL-2.1-or-later
#include "mucmanager.h"

#include "xmpp_client.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"

#include <QPointer>
#include <utility>

namespace XMPP {
namespace {
    constexpr int MaxEchoEntries = 64;

    bool isEncryptionMarker(const QDomElement &element)
    {
        return element.namespaceURI() == QLatin1String("urn:xmpp:eme:0")
            && element.localName() == QLatin1String("encryption");
    }

    bool isRoomStanzaId(const QDomElement &element, const Jid &room)
    {
        return element.namespaceURI() == QLatin1String("urn:xmpp:sid:0")
            && element.localName() == QLatin1String("stanza-id")
            && Jid(element.attribute(QStringLiteral("by"))).bare() == room.bare();
    }

    QString roomStanzaId(const QDomElement &stanza, const Jid &room)
    {
        for (auto child = stanza.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
            if (isRoomStanzaId(child, room))
                return child.attribute(QStringLiteral("id"));
        return {};
    }

    QDomDocument restoreEcho(const QDomDocument &sent, const QDomElement &envelope, const Jid &occupant,
                             bool historical)
    {
        QDomDocument restored;
        auto         root = restored.importNode(sent.documentElement(), true).toElement();
        restored.appendChild(root);
        root.setAttribute(QStringLiteral("from"), occupant.full());
        if (envelope.hasAttribute(QStringLiteral("to")))
            root.setAttribute(QStringLiteral("to"), envelope.attribute(QStringLiteral("to")));
        else
            root.removeAttribute(QStringLiteral("to"));

    // Replace any local XEP-0421 data with exactly what the room returned.
    // Preserve duplicates so Message can reject ambiguous identities.
    const auto occupantNs  = QStringLiteral("urn:xmpp:occupant-id:0");
    const auto occupantTag = QStringLiteral("occupant-id");
    const auto ids         = childElementsByTagNameNS(root, occupantNs, occupantTag);
    for (int i = ids.size() - 1; i >= 0; --i)
        root.removeChild(ids.at(i));

        const auto delayNs = QStringLiteral("urn:xmpp:delay");
        if (historical) {
            const auto delays = childElementsByTagNameNS(root, delayNs, QStringLiteral("delay"));
            for (int i = 0; i < delays.size(); ++i)
                root.removeChild(delays.at(i));
        }
        for (auto child = envelope.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
            const bool delay = historical && child.namespaceURI() == delayNs
                && child.localName() == QLatin1String("delay")
                && child.attribute(QStringLiteral("from")) == occupant.bare();
            const bool occupantId = child.namespaceURI() == occupantNs && child.localName() == occupantTag;
        if (isRoomStanzaId(child, occupant) || isEncryptionMarker(child) || delay || occupantId)
                root.appendChild(restored.importNode(child, true));
        }
        const auto emeNs = QStringLiteral("urn:xmpp:eme:0");
        if (childElementsByTagNameNS(root, emeNs, QStringLiteral("encryption")).isEmpty()) {
            auto marker = restored.createElementNS(emeNs, QStringLiteral("encryption"));
            marker.setAttribute(QStringLiteral("namespace"), QStringLiteral("urn:xmpp:omemo:2"));
            marker.setAttribute(QStringLiteral("name"), QStringLiteral("OMEMO"));
            root.appendChild(marker);
        }
        return restored;
    }
} // namespace

MucManager::MucManager(Client *client) : QObject(client), client_(client) { }

MucManager::Room *MucManager::findRoom(const Jid &room)
{
    for (auto &item : rooms_) {
        if (item.jid.compare(room, false))
            return &item;
    }
    return nullptr;
}

const MucManager::Room *MucManager::findRoom(const Jid &room) const
{
    for (const auto &item : rooms_) {
        if (item.jid.compare(room, false))
            return &item;
    }
    return nullptr;
}

QString MucManager::password(const QString &host, const QString &room) const
{
    const auto *item = findRoom(Jid(room + QLatin1Char('@') + host));
    return item ? item->password : QString();
}

QString MucManager::nick(const QString &host, const QString &room) const
{
    const auto *item = findRoom(Jid(room + QLatin1Char('@') + host));
    return item ? item->jid.resource() : QString();
}

void MucManager::sendPresence(const Jid &jid, const Status &status)
{
    auto *task = new JT_Presence(client_->rootTask());
    task->pres(jid, status);
    if (auto *room = findRoom(jid); room && room->jid.compare(jid))
        room->announcedCaps = status.isAvailable() ? client_->caps() : CapsSpec();
    task->go(true);
}

bool MucManager::join(const QString &host, const QString &room, const QString &nick, const QString &password,
                      int maxchars, int maxstanzas, int seconds, const QDateTime &since, const Status &status)
{
    const Jid occupant(room + QLatin1Char('@') + host + QLatin1Char('/') + nick);
    for (auto it = rooms_.begin(); it != rooms_.end();) {
        if (it->jid.compare(occupant, false)) {
            if (it->state != State::Closing)
                return false;
            clearLiveEchoes(it->jid);
            it = rooms_.erase(it);
        } else {
            ++it;
        }
    }

    Room item;
    item.jid      = occupant;
    item.state    = State::Connecting;
    item.password = password;
    item.status = status;
    rooms_.append(item);

    Status presenceStatus = status;
    presenceStatus.setMUC();
    presenceStatus.setMUCHistory(maxchars, maxstanzas, seconds, since);
    if (!password.isEmpty())
        presenceStatus.setMUCPassword(password);
    sendPresence(occupant, presenceStatus);
    return true;
}

void MucManager::changeNick(const QString &host, const QString &room, const QString &nick, const Status &status)
{
    const Jid newOccupant(room + QLatin1Char('@') + host + QLatin1Char('/') + nick);
    auto     *item = findRoom(newOccupant);
    if (!item)
        return;
    if (item->jid.resource() != newOccupant.resource()) {
        item->realJids.clear();
        clearLiveEchoes(item->jid);
    }
    item->jid = newOccupant;

    Status newStatus = status;
    newStatus.setIsAvailable(true);
    item->status = newStatus;
    sendPresence(newOccupant, newStatus);
}

void MucManager::setStatus(const QString &host, const QString &room, const Status &status)
{
    auto *item = findRoom(Jid(room + QLatin1Char('@') + host));
    if (!item)
        return;
    Status newStatus = status;
    newStatus.setIsAvailable(true);
    item->status = newStatus;
    sendPresence(item->jid, newStatus);
}

void MucManager::refreshCaps()
{
    const auto current = client_->caps();
    QList<Jid> pending;
    for (const auto &room : rooms_)
        if (room.state == State::Connected && room.announcedCaps != current)
            pending.append(room.jid);

    QPointer<MucManager> guard(this);
    for (const auto &jid : pending) {
        const auto *room = findRoom(jid);
        if (room && room->jid.compare(jid) && room->state == State::Connected
            && room->announcedCaps != client_->caps()) {
            // Do not resend join history/password or synthesize a user status change.
            const auto status = room->status;
            sendPresence(jid, status);
            if (!guard)
                return;
        }
    }
}

void MucManager::clearLiveEchoes(const Jid &room)
{
    const QString prefix = room.bare() + QLatin1Char('\n');
    for (auto it = pendingEchoes_.begin(); it != pendingEchoes_.end();) {
        if (it.key().startsWith(prefix)) {
            pendingOrder_.removeAll(it.key());
            it = pendingEchoes_.erase(it);
        } else {
            ++it;
        }
    }
    // Keep confirmed plaintext for join history during this XMPP session.
    // Live duplicate detection belongs to the room visit that confirmed it.
    for (auto it = completedEchoes_.begin(); it != completedEchoes_.end(); ++it)
        if (it.key().startsWith(prefix))
            it->currentVisit = false;
}

void MucManager::leave(const QString &host, const QString &room, const QString &reason)
{
    auto *item = findRoom(Jid(room + QLatin1Char('@') + host));
    if (!item)
        return;
    item->state = State::Closing;
    item->realJids.clear();
    clearLiveEchoes(item->jid);

    Status status;
    status.setIsAvailable(false);
    status.setStatus(reason);
    sendPresence(item->jid, status);
}

void MucManager::leaveAll(const QString &reason)
{
    pendingEchoes_.clear();
    pendingOrder_.clear();
    completedEchoes_.clear();
    completedOrder_.clear();
    if (!client_->hasStream() || !client_->isActive())
        return;
    for (auto &item : rooms_) {
        item.state = State::Closing;
        item.realJids.clear();

        Status status;
        status.setIsAvailable(false);
        status.setStatus(reason);
        sendPresence(item.jid, status);
    }
}

bool MucManager::handlePresence(const Jid &occupant, const Status &status)
{
    for (auto it = rooms_.begin(); it != rooms_.end(); ++it) {
        auto &room = *it;
        if (!room.jid.compare(occupant, false))
            continue;

        // An occupant nickname may belong to a different account on every
        // join. Its cryptographic identity exists only while presence says so.
        if (!occupant.resource().isEmpty()) {
            const Jid real = status.hasMUCItem() ? status.mucItem().jid() : Jid();
            if (room.state != State::Closing && status.isAvailable() && !status.hasError() && real.isValid()
                && !real.node().isEmpty())
                room.realJids.insert(occupant.resource(), Jid(real.bare()));
            else
                room.realJids.remove(occupant.resource());
        }

        const bool self = room.jid.resource() == occupant.resource() || occupant.resource().isEmpty();
        switch (room.state) {
        case State::Connecting:
            if (self && status.hasError()) {
                const Jid jid = room.jid;
                clearLiveEchoes(jid);
                rooms_.erase(it);
                emit error(jid, status.errorCode(), status.errorString());
            } else {
                // Preserve existing Iris semantics for joining MUC presence.
                QPointer<MucManager> guard(this);
                bool capsStale = false;
                if (!status.hasError()) {
                    room.state    = State::Connected;
                    const Jid jid = room.jid;
                    capsStale = room.announcedCaps != client_->caps();
                    emit joined(jid);
                    if (!guard)
                        return true;
                }
                emit presence(occupant, status);
                // A caps change may have occurred while the room was joining.
                if (guard && capsStale)
                    refreshCaps();
            }
            break;
        case State::Connected:
            emit presence(occupant, status);
            break;
        case State::Closing:
            if (self && !status.isAvailable()) {
                const Jid jid = room.jid;
                clearLiveEchoes(jid);
                rooms_.erase(it);
                emit left(jid);
            }
            break;
        }
        return true;
    }
    return false;
}

bool MucManager::acceptsMessage(const Jid &occupant) const
{
    const auto *room = findRoom(occupant);
    return room && room->state == State::Connected;
}

Jid MucManager::realJid(const Jid &occupant) const
{
    const auto *room = findRoom(occupant);
    if (!room || room->state != State::Connected || occupant.resource().isEmpty())
        return {};
    return room->realJids.value(occupant.resource());
}

QString MucManager::echoKey(const Jid &room, const QString &id) { return room.bare() + QLatin1Char('\n') + id; }

void MucManager::rememberEncryptedEcho(const QDomElement &original, const EncryptionMetadata &metadata)
{
    if (metadata.methodId.isEmpty() || metadata.ciphertextFingerprint.isEmpty()
        || original.attribute(QStringLiteral("type")) != QLatin1String("groupchat"))
        return;
    const Jid     room(original.attribute(QStringLiteral("to")));
    const QString id   = original.attribute(QStringLiteral("id"));
    const auto   *item = findRoom(room);
    if (!item || item->state != State::Connected || !room.isValid() || room.node().isEmpty()
        || !room.resource().isEmpty() || id.isEmpty())
        return;

    Echo echo;
    echo.plaintext.appendChild(echo.plaintext.importNode(original, true));
    echo.occupant = item->jid;
    echo.methodId = metadata.methodId;
    echo.fingerprint = metadata.ciphertextFingerprint;
    echo.archiveAllowed = childElementsByTagNameNS(original, QStringLiteral("urn:xmpp:hints"),
                                                  QStringLiteral("no-store")).isEmpty();
    const QString key = echoKey(room, id);
    pendingEchoes_.insert(key, echo);
    pendingOrder_.removeAll(key);
    pendingOrder_.append(key);
    completedEchoes_.remove(key);
    completedOrder_.removeAll(key);
    while (pendingOrder_.size() > MaxEchoEntries)
        pendingEchoes_.remove(pendingOrder_.takeFirst());
}

MucManager::EchoResult MucManager::resolveEncryptedEcho(const QDomElement &stanza, const QString &methodId)
{
    EchoResult result;
    if (stanza.attribute(QStringLiteral("type")) != QLatin1String("groupchat"))
        return result;

    const Jid   occupant(stanza.attribute(QStringLiteral("from")));
    const auto *room = findRoom(occupant);
    if (!room || room->state != State::Connected || occupant.resource().isEmpty()
        || room->jid.resource() != occupant.resource())
        return result;
    // XEP-0045 reflects our outgoing message using the current occupant JID
    // and client-generated message ID.

    const QString id = stanza.attribute(QStringLiteral("id"));
    if (id.isEmpty())
        return result;
    const QString key       = echoKey(occupant, id);
    auto          pending   = pendingEchoes_.find(key);
    const auto    completed = completedEchoes_.constFind(key);
    if (pending == pendingEchoes_.end() && completed == completedEchoes_.cend())
        return result;
    const auto *method = client_->encryptionManager()->method(methodId);
    const auto fingerprint = method ? method->stanzaFingerprint(stanza) : QString();
    if (fingerprint.isEmpty())
        return result;
    if (completed != completedEchoes_.cend() && completed->currentVisit
        && completed->methodId == methodId && completed->fingerprint == fingerprint) {
        result.disposition = EchoDisposition::Duplicate;
        return result;
    }
    if (pending == pendingEchoes_.end() || pending->methodId != methodId || pending->fingerprint != fingerprint)
        return result;

    result.plaintext         = restoreEcho(pending->plaintext, stanza, occupant, false);
    result.metadata.methodId = methodId;
    result.metadata.sender   = client_->jid().bare();
    result.metadata.ciphertextFingerprint = fingerprint;
    result.metadata.details.insert(QStringLiteral("localMucEcho"), true);
    result.disposition = EchoDisposition::Delivered;

    auto echo      = pending.value();
    echo.archiveId = roomStanzaId(stanza, occupant);
    if (!echo.archiveAllowed)
        echo.plaintext = QDomDocument();
    pendingOrder_.removeAll(key);
    pendingEchoes_.erase(pending);
    completedEchoes_.insert(key, echo);
    completedOrder_.removeAll(key);
    completedOrder_.append(key);
    while (completedOrder_.size() > MaxEchoEntries)
        completedEchoes_.remove(completedOrder_.takeFirst());
    return result;
}

QDomDocument MucManager::archivedEcho(const QDomElement &stanza, const QString &archiveId) const
{
    if (completedEchoes_.isEmpty() || stanza.attribute(QStringLiteral("type")) != QLatin1String("groupchat"))
        return {};
    const Jid occupant(stanza.attribute(QStringLiteral("from")));
    if (!occupant.isValid() || occupant.resource().isEmpty())
        return {};
    const auto sid = roomStanzaId(stanza, occupant);
    if (!archiveId.isEmpty() && !sid.isEmpty() && archiveId != sid)
        return {};
    const auto uid       = archiveId.isEmpty() ? sid : archiveId;
    const auto mucUserNs = QStringLiteral("http://jabber.org/protocol/muc#user");
    const auto users     = childElementsByTagNameNS(stanza, mucUserNs, QStringLiteral("x"));
    if (!users.isEmpty()) {
        const auto items = childElementsByTagNameNS(users.at(0).toElement(), mucUserNs, QStringLiteral("item"));
        if (users.size() != 1 || items.size() > 1)
            return {};
        const auto sender = items.isEmpty() ? QString() : items.at(0).toElement().attribute(QStringLiteral("jid"));
        if (!sender.isEmpty() && !Jid(sender).compare(client_->jid(), false))
            return {};
    }
    const auto *method = client_->encryptionManager()->methodForStanza(stanza);
    const auto fingerprint = method ? method->stanzaFingerprint(stanza) : QString();
    if (fingerprint.isEmpty())
        return {};
    for (const auto &echo : completedEchoes_) {
        if (!echo.archiveAllowed || echo.methodId != method->id() || !echo.occupant.compare(occupant)
            || echo.fingerprint != fingerprint || echo.plaintext.isNull()
            || (!uid.isEmpty() && !echo.archiveId.isEmpty() && uid != echo.archiveId))
            continue;
        auto restored = restoreEcho(echo.plaintext, stanza, occupant, true);
        if (sid.isEmpty() && !echo.archiveId.isEmpty()) {
            auto assigned = restored.createElementNS(QStringLiteral("urn:xmpp:sid:0"), QStringLiteral("stanza-id"));
            assigned.setAttribute(QStringLiteral("by"), occupant.bare());
            assigned.setAttribute(QStringLiteral("id"), echo.archiveId);
            restored.documentElement().appendChild(assigned);
        }
        return restored;
    }
    return {};
}

void MucManager::clear()
{
    rooms_.clear();
    pendingEchoes_.clear();
    pendingOrder_.clear();
    completedEchoes_.clear();
    completedOrder_.clear();
}

} // namespace XMPP
