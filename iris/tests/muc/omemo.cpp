// SPDX-License-Identifier: LGPL-2.1-or-later
// XEP-0384 encrypted MUC identity/SCE and own-message echo regressions.
#include "../omemo/fixture.h"
#include <iris/xmpp_message.h>

namespace {
// A resolved conversation must not round-trip into Psi's contact lookup for
// every subsequent stanza. Psi selects and reuses its contact-owned session;
// Iris does not cache contact sessions or look them up by JID.
void exerciseHostOwnedIncomingSessions(Endpoint &alice, Endpoint &bob)
{
    QStringList received;
    int         failures = 0;
    QObject     observation;
    QObject::connect(&bob.client, &Client::messageReceived, &observation, [&](const Message &m) {
        if (m.type() == Message::Type::Chat)
            received.append(m.body());
    });
    QObject::connect(&bob.client, &Client::stanzaDecryptionFailed, &observation,
                     [&](const QString &, const Jid &, EncryptionJob::Error, const QString &,
                         const EncryptionMetadata &) { ++failures; });

    const auto encrypted = [&](const QString &body) {
        QDomDocument doc;
        auto         message = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
        doc.appendChild(message);
        message.setAttribute(QStringLiteral("from"), alice.jid.full());
        message.setAttribute(QStringLiteral("to"), bob.jid.full());
        message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
        auto bodyElement = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        bodyElement.appendChild(doc.createTextNode(body));
        message.appendChild(bodyElement);
        EncryptionContext context;
        context.recipients = { bob.jid.bare() };
        context.options.insert(QStringLiteral("omemoProtocol"), QStringLiteral("omemo2"));
        auto *session = alice.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                       EncryptionMethod::XmppStanza, context);
        check(session != nullptr, "Cannot create direct OMEMO sender session");
        auto *job = session->encrypt(message);
        session->close();
        wait(job, alice, bob);
        check(job->success(), "Cannot encrypt direct OMEMO routing test stanza");
        QDomDocument wire;
        wire.appendChild(wire.importNode(job->stanza(), true));
        return wire;
    };

    const auto deliver = [&](const QString &body, int expected) {
        auto wire = encrypted(body);
        bob.stream.inject(wire.documentElement());
        for (int i = 0; i < 30 && received.size() < expected; ++i)
            pump(alice, bob);
        check(received.size() == expected && received.last() == body && failures == 0,
              "Explicit incoming decryption or normal message delivery failed");
    };

    const int initialHandled  = bob.incomingHandled;
    const int initialSessions = bob.incomingSessionsCreated;
    deliver(QStringLiteral("first protected message"), 1);
    check(bob.incomingHandled == initialHandled + 1 && bob.incomingSessionsCreated == initialSessions + 1,
          "First stanza did not create a host-owned session");
    deliver(QStringLiteral("second protected message"), 2);
    check(bob.incomingHandled == initialHandled + 2 && bob.incomingSessionsCreated == initialSessions + 1,
          "The host did not reuse its session for a second stanza");

    for (auto session : std::as_const(bob.conversationSessions))
        if (session)
            session->close();
    bob.conversationSessions.clear();
    deliver(QStringLiteral("third protected message"), 3);
    check(bob.incomingHandled == initialHandled + 3 && bob.incomingSessionsCreated == initialSessions + 2,
          "The host reused a retired session");
    qInfo("OMEMO host-owned incoming session routing passed");
}

void exercisePrivateRoute(Endpoint &alice, Endpoint &bob)
{
    const Jid source(QStringLiteral("room@conference.example.test/Alice"));
    const Jid target(QStringLiteral("room@conference.example.test/Bob"));
    EncryptionContext send, receive;
    check(!alice.omemo->prepareRoutedMessage(target, {}, send).isValid(), "Accepted anonymous route");
    check(!alice.omemo->prepareRoutedMessage(target, source, send).isValid(), "Accepted room as real peer");
    check(alice.omemo->prepareRoutedMessage(target, bob.jid, send) == bob.jid, "Wrong trust peer");
    check(bob.omemo->prepareRoutedMessage(source, alice.jid, receive) == alice.jid, "Wrong sender route");
    send.options.insert(QStringLiteral("omemoProtocol"), QStringLiteral("omemo2"));
    Message plain(target);
    plain.setType(Message::Type::Chat);
    plain.setFrom(alice.jid);
    plain.setBody(QStringLiteral("private"));
    auto *tx = alice.client.encryptionManager()->startSession(OmemoEncryption::methodId(), EncryptionMethod::XmppStanza);
    auto *rx = bob.client.encryptionManager()->startSession(OmemoEncryption::methodId(), EncryptionMethod::XmppStanza);
    check(tx && rx, "Cannot create private sessions");
    auto *job = wait(tx->encrypt(plain.toStanza(&alice.stream).element(), send), alice, bob);
    check(job->success() && job->stanza().attribute(QStringLiteral("to")) == target.full(), "Private route changed");
    auto wire = job->stanza().cloneNode(true).toElement();
    wire.setAttribute(QStringLiteral("from"), source.full());
    wire.removeAttribute(QStringLiteral("to"));
    auto replay = receive;
    replay.setArchiveReplay();
    check(!wait(rx->decrypt(wire, replay), alice, bob)->success(), "Used today's occupant for an archive");
    auto other = wire.cloneNode(true).toElement();
    other.setAttribute(QStringLiteral("from"), target.full());
    check(!wait(rx->decrypt(other, receive), alice, bob)->success(), "Reused route for another occupant");
    auto *opened = wait(rx->decrypt(wire, receive), alice, bob);
    check(opened->success() && opened->metadata().sender.compare(alice.jid, false)
              && !opened->metadata().ciphertextFingerprint.isEmpty()
              && opened->stanza().attribute(QStringLiteral("from")) == source.full()
              && !opened->stanza().hasAttribute(QStringLiteral("to"))
              && opened->stanza().firstChildElement(QStringLiteral("body")).text() == QStringLiteral("private"),
          "Private OMEMO did not separate identity and address");
    tx->close();
    rx->close();
}

void exerciseMuc(Endpoint &alice, Endpoint &bob)
{
    const Jid room(QStringLiteral("garden@conference.example.test"));
    const Jid occupant(room.full() + QStringLiteral("/Alice"));

    const auto encryptMessage = [&]() {
        QDomDocument doc;
        auto         stanza = doc.createElement(QStringLiteral("message"));
        stanza.setAttribute(QStringLiteral("type"), QStringLiteral("groupchat"));
        stanza.setAttribute(QStringLiteral("from"), alice.jid.full());
        stanza.setAttribute(QStringLiteral("to"), room.bare());
        doc.appendChild(stanza);
        auto body = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        body.appendChild(doc.createTextNode(QStringLiteral("Private MUC message")));
        stanza.appendChild(body);
        auto replace = doc.createElementNS(QStringLiteral("urn:xmpp:message-correct:0"), QStringLiteral("replace"));
        replace.setAttribute(QStringLiteral("id"), QStringLiteral("original"));
        stanza.appendChild(replace);

        EncryptionContext send;
        send.recipients = { bob.jid.bare() };
        auto *session   = alice.client.encryptionManager()->startSession(
            OmemoEncryption::methodId(), EncryptionMethod::XmppStanza | EncryptionMethod::Groupchat, send);
        check(session != nullptr, "Cannot create OMEMO sender session");
        auto *job = session->encrypt(stanza);
        session->close();
        wait(job, alice, bob);
        check(job->success(), "MUC OMEMO 2 encryption failed");
        check(job->metadata().details.value(QStringLiteral("omemoProtocol")).toString() == QStringLiteral("omemo2"),
              "Groupchat encryption did not select OMEMO 2 automatically");

        QDomDocument incomingDoc;
        auto         incoming = incomingDoc.importNode(job->stanza(), true).toElement();
        incomingDoc.appendChild(incoming);
        incoming.setAttribute(QStringLiteral("from"), occupant.full());
        incoming.setAttribute(QStringLiteral("to"), bob.jid.full());
        check(incoming.firstChildElement(QStringLiteral("replace")).isNull(), "Correction leaked outside SCE");
        auto id = incomingDoc.createElementNS(QStringLiteral("urn:xmpp:occupant-id:0"), QStringLiteral("occupant-id"));
        id.setAttribute(QStringLiteral("id"), QStringLiteral("room-alice"));
        incoming.appendChild(id);
        return incomingDoc;
    };

    QDomDocument incomingDoc = encryptMessage();
    auto         incoming    = incomingDoc.documentElement();
    const auto   decrypt     = [&](const QDomElement &stanza, const EncryptionContext &context) {
        auto *session = bob.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                           EncryptionMethod::XmppStanza, context);
        check(session != nullptr, "Cannot create OMEMO receiver session");
        auto *job = session->decrypt(stanza);
        session->close();
        return wait(job, alice, bob);
    };
    auto *unknown = decrypt(incoming, {});
    check(!unknown->success() && unknown->error() == EncryptionJob::Error::AuthenticationFailed,
          "MUC ciphertext without a real sender mapping was accepted");

    EncryptionContext receive;
    receive.options.insert(QStringLiteral("mucRealSender"), alice.jid.bare());
    auto *opened = decrypt(incoming, receive);
    check(opened->success(), "MUC message with authenticated real sender failed");
    Message corrected;
    check(corrected.fromStanza(bob.stream.createStanza(opened->stanza()))
              && corrected.occupantId() == QStringLiteral("room-alice")
              && corrected.replaceId() == QStringLiteral("original"),
          "Decrypted MUC correction lost the room identity or target");
    check(opened->metadata().sender.bare() == alice.jid.bare()
              && opened->stanza().attribute(QStringLiteral("from")) == occupant.full()
              && opened->stanza().attribute(QStringLiteral("to")) == bob.jid.full()
              && opened->stanza().firstChildElement(QStringLiteral("body")).text()
                  == QStringLiteral("Private MUC message"),
          "MUC identity, original addresses or decrypted body were not preserved");

    int deviceChanges = 0;
    const auto connection = QObject::connect(alice.omemo, &OmemoEncryption::deviceChanged,
                                             [&] { ++deviceChanges; });
    auto wrongRoomDoc = encryptMessage();
    QObject::disconnect(connection);
    check(deviceChanges == 0, "Advancing an established sending session invalidated device UI state");
    auto wrongRoom    = wrongRoomDoc.documentElement();
    wrongRoom.setAttribute(QStringLiteral("from"), QStringLiteral("other@conference.example.test/Alice"));
    auto *roomAttack = decrypt(wrongRoom, receive);
    check(!roomAttack->success() && roomAttack->error() == EncryptionJob::Error::AuthenticationFailed,
          "MUC SCE <to/> did not bind ciphertext to the original room");

    // The room can return history from a sender who is no longer present.
    // Use the historical muc#user identity, not the current nick mapping.
    check(bob.client.groupChatJoin(room.domain(), room.node(), QStringLiteral("Bob")), "Could not join test MUC");
    QDomDocument presenceDoc;
    auto         presence = presenceDoc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("presence"));
    presenceDoc.appendChild(presence);
    presence.setAttribute(QStringLiteral("from"), room.bare() + QStringLiteral("/Bob"));
    auto presenceUser
        = presenceDoc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("x"));
    auto selfItem
        = presenceDoc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("item"));
    selfItem.setAttribute(QStringLiteral("jid"), bob.jid.full());
    selfItem.setAttribute(QStringLiteral("affiliation"), QStringLiteral("member"));
    selfItem.setAttribute(QStringLiteral("role"), QStringLiteral("participant"));
    presenceUser.appendChild(selfItem);
    auto selfStatus
        = presenceDoc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("status"));
    selfStatus.setAttribute(QStringLiteral("code"), QStringLiteral("110"));
    presenceUser.appendChild(selfStatus);
    presence.appendChild(presenceUser);
    bob.stream.inject(presence);

    auto delayedDoc = encryptMessage();
    auto delayed    = delayedDoc.documentElement();
    auto historyUser
        = delayedDoc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("x"));
    auto historyItem
        = delayedDoc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("item"));
    historyItem.setAttribute(QStringLiteral("jid"), alice.jid.bare());
    historyUser.appendChild(historyItem);
    delayed.appendChild(historyUser);
    auto delay = delayedDoc.createElementNS(QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
    delay.setAttribute(QStringLiteral("from"), room.bare());
    delay.setAttribute(QStringLiteral("stamp"), QStringLiteral("2026-01-01T00:00:00Z"));
    delayed.appendChild(delay);

    QObject observation;
    bool    receivedHistory = false;
    QObject::connect(&bob.client, &Client::messageReceived, &observation, [&](const Message &message) {
        const auto *metadata = bob.client.currentEncryptionMetadata();
        if (message.type() == Message::Type::Groupchat && message.from() == occupant) {
            receivedHistory = message.wasEncrypted() && message.body() == QStringLiteral("Private MUC message")
                && metadata && metadata->details.value(QStringLiteral("archiveReplay")).toBool();
        }
    });
    bob.stream.inject(delayed);
    for (int i = 0; i < 30 && !receivedHistory; ++i)
        pump(alice, bob);
    check(receivedHistory, "Room-delayed OMEMO history did not use the historical sender/replay context");

    // A historical message not encrypted for this device must retain its
    // sender, time and ID, but must not expose an unauthenticated fallback body.
    auto missingKeyDoc = encryptMessage();
    auto missingKey    = missingKeyDoc.documentElement();
    missingKey.setAttribute(QStringLiteral("id"), QStringLiteral("unavailable-history"));
    missingKey.appendChild(missingKeyDoc.importNode(historyUser, true));
    missingKey.appendChild(missingKeyDoc.importNode(delay, true));
    auto header = missingKey.firstChildElement(QStringLiteral("encrypted")).firstChildElement(QStringLiteral("header"));
    for (auto keys = header.firstChildElement(QStringLiteral("keys")); !keys.isNull();
         keys      = header.firstChildElement(QStringLiteral("keys")))
        header.removeChild(keys);
    auto fallback = missingKeyDoc.createElement(QStringLiteral("body"));
    fallback.appendChild(missingKeyDoc.createTextNode(QStringLiteral("untrusted fallback")));
    missingKey.appendChild(fallback);
    bool receivedFailure = false;
    QObject::connect(&bob.client, &Client::messageReceived, &observation, [&](const Message &message) {
        if (message.id() == QStringLiteral("unavailable-history"))
            receivedFailure = message.from() == occupant && message.spooled() && message.wasEncrypted()
                && message.body().isEmpty()
                && message.decryptionFailure() == Message::DecryptionFailure::NotForThisDevice;
    });
    bob.stream.inject(missingKey);
    for (int i = 0; i < 30 && !receivedFailure; ++i)
        pump(alice, bob);
    check(receivedFailure, "Failed MUC history was not delivered with a safe local failure status");

    // Real servers can omit the historical muc#user element from join
    // history. The host must still get a chance to restore cached plaintext.
    // This fixture has no history cache, so actual decryption must fail.
    auto noIdentityDoc = encryptMessage();
    auto noIdentity    = noIdentityDoc.documentElement();
    noIdentity.setAttribute(QStringLiteral("id"), QStringLiteral("history-without-real-jid"));
    noIdentity.appendChild(noIdentityDoc.importNode(delay, true));
    bool missingIdentityFailed = false;
    QObject::connect(&bob.client, &Client::messageReceived, &observation, [&](const Message &message) {
        if (message.id() == QStringLiteral("history-without-real-jid"))
            missingIdentityFailed = message.spooled() && message.body().isEmpty()
                && message.decryptionFailure() == Message::DecryptionFailure::Failed;
    });
    const int handledBeforeReplay = bob.incomingHandled;
    bob.stream.inject(noIdentity);
    for (int i = 0; i < 30 && !missingIdentityFailed; ++i)
        pump(alice, bob);
    check(bob.incomingHandled == handledBeforeReplay + 1, "Missing historical JID prevented the host's history lookup");
    check(missingIdentityFailed, "Historical decryption without a real sender must fail closed");

    qInfo("OMEMO 2 authenticated MUC sender, room binding and join history passed");
}

void exerciseMucSelfEcho(Endpoint &alice, Endpoint &bob)
{
    const Jid     room(QStringLiteral("garden@conference.example.test"));
    const QString nick(QStringLiteral("Alice"));
    const QString selfOccupant = room.full() + QLatin1Char('/') + nick;

    check(alice.client.groupChatJoin(room.domain(), room.node(), nick), "Could not join test MUC");

    QDomDocument doc;
    auto         presence = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("presence"));
    presence.setAttribute(QStringLiteral("from"), selfOccupant);
    doc.appendChild(presence);
    auto x    = doc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("x"));
    auto item = doc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("item"));
    item.setAttribute(QStringLiteral("jid"), alice.jid.full());
    item.setAttribute(QStringLiteral("affiliation"), QStringLiteral("member"));
    item.setAttribute(QStringLiteral("role"), QStringLiteral("participant"));
    x.appendChild(item);
    presence.appendChild(x);
    alice.stream.inject(presence);

    int ownMessages        = 0;
    int decryptionFailures = 0;
    QObject::connect(&alice.client, &Client::stanzaDecryptionFailed, &alice.client,
                     [&](const QString &, const Jid &, EncryptionJob::Error, const QString &,
                         const EncryptionMetadata &) { ++decryptionFailures; });
    QString receivedBody;
    QString receivedArchiveId;
    QString receivedOccupantId;
    bool    wasEncrypted = false;
    bool    spooled      = false;
    QObject::connect(&alice.client, &Client::messageReceived, &alice.client, [&](const Message &m) {
        if (m.type() == Message::Type::Groupchat) {
            ++ownMessages;
            receivedBody      = m.body();
            receivedArchiveId = m.stanzaId(room).id;
            receivedOccupantId = m.occupantId();
            wasEncrypted      = m.wasEncrypted();
            spooled           = m.spooled();
        }
    });

    QDomDocument captured;
    onStanza = [&](const Endpoint &source, QDomElement &stanza) {
        if (source.jid == alice.jid && stanza.attribute(QStringLiteral("type")) == QLatin1String("groupchat")) {
            captured.appendChild(captured.importNode(stanza, true));
        }
    };

    Message outgoing(room);
    outgoing.setType(Message::Type::Groupchat);
    outgoing.setId(QStringLiteral("muc-echo-test-1"));
    outgoing.setBody(QStringLiteral("A protected groupchat message"));
    EncryptionContext context;
    context.recipients = { bob.jid.bare() };
    context.options.insert(QStringLiteral("omemoProtocol"), QStringLiteral("omemo2"));
    auto *job = wait(alice.client.sendMessageEncrypted(outgoing, OmemoEncryption::methodId(), context), alice, bob);
    check(job->success(), "Could not send a MUC encrypted stanza");
    // A completed encryption job need not have driven the fixture's outgoing
    // stream queue. The onStanza hook runs when pump() drains that queue.
    pump(alice, bob);
    check(!captured.documentElement().isNull(), "The encrypted groupchat stanza was not emitted");
    check(ownMessages == 0, "Local send completed before the room confirmed delivery");

    QDomDocument echoed;
    auto         stanza = echoed.importNode(captured.documentElement(), true).toElement();
    echoed.appendChild(stanza);
    stanza.setAttribute(QStringLiteral("from"), selfOccupant);
    stanza.setAttribute(QStringLiteral("to"), alice.jid.full());
    auto archiveId = echoed.createElementNS(QStringLiteral("urn:xmpp:sid:0"), QStringLiteral("stanza-id"));
    archiveId.setAttribute(QStringLiteral("by"), room.bare());
    archiveId.setAttribute(QStringLiteral("id"), QStringLiteral("room-archive-id"));
    stanza.appendChild(archiveId);
    auto id = echoed.createElementNS(QStringLiteral("urn:xmpp:occupant-id:0"), QStringLiteral("occupant-id"));
    id.setAttribute(QStringLiteral("id"), QStringLiteral("room-self"));
    stanza.appendChild(id);

    QDomDocument history;
    auto         replay = history.importNode(stanza, true).toElement();
    history.appendChild(replay);
    auto delay = history.createElementNS(QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
    delay.setAttribute(QStringLiteral("from"), room.bare());
    delay.setAttribute(QStringLiteral("stamp"), QStringLiteral("2026-10-18T10:00:01Z"));
    replay.appendChild(delay);
    replay.appendChild(history.importNode(x, true));

    // A different occupant with the same ID must not consume the echo.
    QDomDocument foreign;
    auto         other = foreign.importNode(stanza, true).toElement();
    foreign.appendChild(other);
    other.setAttribute(QStringLiteral("from"), room.bare() + QStringLiteral("/Other"));
    alice.stream.inject(other);
    check(ownMessages == 0 && decryptionFailures == 1, "Another occupant consumed our pending echo");

    // An unknown ID from our own occupant is not a pending echo either.
    QDomDocument unknown;
    auto         unknownId = unknown.importNode(stanza, true).toElement();
    unknown.appendChild(unknownId);
    unknownId.setAttribute(QStringLiteral("id"), QStringLiteral("unknown-id"));
    alice.stream.inject(unknownId);
    pump(alice, bob);
    check(ownMessages == 0, "Unknown message ID consumed our pending echo");
    // A matching stanza ID is insufficient if the ciphertext has changed.
    QDomDocument tampered;
    auto changed = tampered.importNode(stanza, true).toElement();
    tampered.appendChild(changed);
    auto payload = changed.firstChildElement(QStringLiteral("encrypted")).firstChildElement(QStringLiteral("payload"));
    check(!payload.isNull(), "Missing encrypted payload");
    payload.appendChild(tampered.createTextNode(QStringLiteral("changed")));
    alice.stream.inject(changed);
    pump(alice, bob);
    check(ownMessages == 0, "Changed ciphertext consumed our pending echo");
    const int failuresBeforeEcho = decryptionFailures;

    alice.stream.inject(stanza);
    check(receivedOccupantId == QStringLiteral("room-self"), "MUC echo lost the room occupant ID");
    receivedOccupantId.clear();
    check(ownMessages == 1 && receivedBody == QStringLiteral("A protected groupchat message") && wasEncrypted
              && receivedArchiveId == QStringLiteral("room-archive-id") && decryptionFailures == failuresBeforeEcho,
          "The outgoing OMEMO MUC echo was not delivered with the room's archive ID");

    alice.stream.inject(stanza);
    check(ownMessages == 1 && decryptionFailures == failuresBeforeEcho,
          "A duplicate OMEMO MUC self echo was shown or reported as a decryption error");

    // A room rejoin can deliver our own ciphertext as join history even
    // when the application has no persistent room history.
    alice.client.groupChatLeave(room.domain(), room.node());
    presence.setAttribute(QStringLiteral("type"), QStringLiteral("unavailable"));
    alice.stream.inject(presence);
    check(alice.client.groupChatJoin(room.domain(), room.node(), nick), "Could not rejoin test MUC");
    presence.removeAttribute(QStringLiteral("type"));
    alice.stream.inject(presence);
    const auto encryption = replay.firstChildElement(QStringLiteral("encryption"));
    replay.removeChild(encryption); // Join history can omit the EME marker.
    alice.stream.inject(replay);
    check(receivedOccupantId == QStringLiteral("room-self"), "MUC history lost the room occupant ID");
    check(ownMessages == 2 && receivedBody == outgoing.body() && wasEncrypted && spooled
              && decryptionFailures == failuresBeforeEcho,
          "Join history did not restore the confirmed OMEMO MUC self echo");
    replay.removeChild(replay.firstChildElement(QStringLiteral("stanza-id")));
    replay.removeAttribute(QStringLiteral("to"));
    const auto archived = alice.client.archivedGroupchatEcho(replay, QStringLiteral("room-archive-id"));
    check(archived.documentElement().firstChildElement(QStringLiteral("body")).text() == outgoing.body(),
          "MAM did not restore the confirmed OMEMO MUC self echo without a forwarded stanza ID");
    check(alice.client.archivedGroupchatEcho(replay, QStringLiteral("different-room-id")).isNull(),
          "An unrelated archive result reused a confirmed OMEMO MUC self echo");
    changed.removeChild(changed.firstChildElement(QStringLiteral("stanza-id")));
    check(alice.client.archivedGroupchatEcho(changed, QStringLiteral("room-archive-id")).isNull(),
          "Changed ciphertext reused a confirmed OMEMO MUC self echo");
    onStanza = {};
    qInfo("OMEMO 2 MUC self echo reconciliation passed");
}
// A first send to multiple unknown recipients must discover all identities
// before the application asks for trust, rather than failing one at a time.
void exerciseRoomProfile(Endpoint &alice, Endpoint &bob, const QString &profile, const QString &ns)
{
    const Jid room(QStringLiteral("profiles@conference.example.test"));
    Message message(room);
    message.setType(Message::Type::Groupchat);
    message.setBody(QStringLiteral("private room text"));
    EncryptionContext send;
    send.recipients = { bob.jid.bare() };
    send.options.insert(QStringLiteral("omemoProtocol"), profile);
    auto *session = alice.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza | EncryptionMethod::Groupchat, send);
    check(session != nullptr, "Missing OMEMO room session");
    auto *job = wait(session->encrypt(message.toStanza(&alice.client.stream()).element()), alice, bob);
    if (ns.isEmpty()) {
        check(!job->success() && job->error() == EncryptionJob::Error::Unsupported, "Unknown profile fell back");
        session->close();
        return;
    }
    check(job->success(), "Explicit room profile encryption failed");
    if (profile == QStringLiteral("legacy")) {
        check(alice.omemo->property("legacyGroupchatSupported").toBool(), "Missing Legacy groupchat support");
        EncryptionContext full;
        full.requireFullContent = true;
        auto *refused = wait(session->encrypt(message.toStanza(&alice.client.stream()).element(), full), alice, bob);
        check(!refused->success() && refused->error() == EncryptionJob::Error::Unsupported,
              "Legacy room send discarded a full-content requirement");
        auto edit = message.toStanza(&alice.client.stream());
        auto replace = edit.element().ownerDocument().createElementNS(QStringLiteral("urn:xmpp:message-correct:0"),
                                                                       QStringLiteral("replace"));
        replace.setAttribute(QStringLiteral("id"), QStringLiteral("original"));
        auto element = edit.element();
        element.appendChild(replace);
        refused = wait(session->encrypt(element), alice, bob);
        check(!refused->success() && refused->error() == EncryptionJob::Error::Unsupported,
              "Legacy room send accepted an unprotected correction");
    }
    QDomDocument wire;
    auto outer = wire.importNode(job->stanza(), true).toElement();
    wire.appendChild(outer);
    check(outer.firstChildElement(QStringLiteral("encrypted")).namespaceURI() == ns
              && !wire.toString().contains(message.body()), "Unexpected MUC wire format");
    session->close();
    outer.setAttribute(QStringLiteral("from"), room.bare() + QStringLiteral("/Alice"));
    outer.setAttribute(QStringLiteral("to"), bob.jid.full());
    EncryptionContext receive;
    receive.options.insert(QStringLiteral("mucRealSender"), alice.jid.bare());
    auto *receiver = bob.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, receive);
    check(receiver != nullptr, "Missing OMEMO room receiver");
    auto *opened = wait(receiver->decrypt(outer), alice, bob);
    check(opened->success() && opened->stanza().firstChildElement(QStringLiteral("body")).text() == message.body(),
          "Explicit room profile did not round-trip");
    receiver->close();
}

void exerciseGroupchatTrustDiscovery()
{
    Endpoint sender(QStringLiteral("trust-sender"));
    Endpoint first(QStringLiteral("trust-first"));
    Endpoint second(QStringLiteral("trust-second"));
    for (auto *endpoint : { &sender, &first, &second }) {
        auto *job = wait(endpoint->omemo->setUp(), *endpoint, sender);
        check(job->success(), "OMEMO setup for trust discovery failed");
    }
    sender.omemo->setNewIdentityTrustLevel(EncryptionTrustLevel::Undecided);
    sender.omemo->setAcceptedSessionBuildingTrustLevels(EncryptionTrustLevel::ManuallyTrusted);
    const Jid room(QStringLiteral("trust@conference.example.test"));
    Message   message(room);
    message.setType(Message::Type::Groupchat);
    message.setBody(QStringLiteral("Trust discovery"));
    EncryptionContext context;
    context.recipients = { first.jid.bare(), second.jid.bare() };
    auto *session      = sender.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza | EncryptionMethod::Groupchat, context);
    check(session != nullptr, "Cannot create groupchat trust test session");
    auto *job = wait(session->encrypt(message.toStanza(&sender.client.stream()).element()), sender, first);
    check(!job->success() && job->error() == EncryptionJob::Error::UntrustedIdentity,
          "Unknown recipients must prevent encryption");
    for (const auto *recipient : { &first, &second }) {
        bool discovered = false;
        for (const auto &device : sender.omemo->devices(recipient->jid)) {
            if (device.protocol != OmemoProtocol::Omemo2 || device.identityKey.isEmpty())
                continue;
            discovered = true;
            check(device.trust == EncryptionTrustLevel::Undecided, "Discovery silently trusted a device");
            check(sender.omemo->setTrustLevel(device.owner, device.identityKey, EncryptionTrustLevel::ManuallyTrusted),
                  "Could not approve discovered identity");
        }
        check(discovered, "First encryption attempt did not discover every recipient identity");
    }
    job = wait(session->encrypt(message.toStanza(&sender.client.stream()).element()), sender, first);
    check(job->success(), "Groupchat encryption failed after approving all discovered identities");
    session->close();
}

// All members are still discovered. A missing list for a member absent
// from the room must not prevent delivery to members with working keys.
void exerciseAbsentMemberWithoutDevices()
{
    Endpoint sender(QStringLiteral("absent-sender"));
    Endpoint receiver(QStringLiteral("absent-receiver"));
    for (auto *endpoint : { &sender, &receiver }) {
        auto *job = wait(endpoint->omemo->setUp(), sender, receiver);
        check(job->success(), "OMEMO setup for absent member test failed");
    }
    const Jid absent(QStringLiteral("no-devices@example.test"));
    Message   message(Jid(QStringLiteral("absent@conference.example.test")));
    message.setType(Message::Type::Groupchat);
    message.setBody(QStringLiteral("Members can still communicate"));
    EncryptionContext context;
    context.recipients = { receiver.jid.bare(), absent };
    auto *session      = sender.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza | EncryptionMethod::Groupchat, {});
    check(session != nullptr, "Cannot create absent member test session");
    const auto encrypt = [&](const EncryptionContext &operation) {
        return wait(session->encrypt(message.toStanza(&sender.client.stream()).element(), operation), sender, receiver);
    };
    auto *job = encrypt(context);
    check(!job->success() && job->error() == EncryptionJob::Error::NoRecipients,
          "Missing devices without absent-member policy must fail");

    // The receiver is also absent but has devices and must remain covered.
    context.options.insert(QStringLiteral("offlineRecipients"), QStringList { absent.bare(), receiver.jid.bare() });
    job = encrypt(context);
    check(job->success(), "Absent member without devices prevented room encryption");
    check(job->metadata().details.value(QStringLiteral("uncoveredRecipients")).toStringList()
              == QStringList { absent.bare() },
          "Partial coverage did not report exactly the absent member");
    const auto header
        = job->stanza().firstChildElement(QStringLiteral("encrypted")).firstChildElement(QStringLiteral("header"));
    bool receiverCovered = false;
    for (auto keys = header.firstChildElement(QStringLiteral("keys")); !keys.isNull();
         keys      = keys.nextSiblingElement(QStringLiteral("keys"))) {
        check(keys.attribute(QStringLiteral("jid")) != absent.bare(), "Unexpected key for absent member");
        if (keys.attribute(QStringLiteral("jid")) == receiver.jid.bare())
            receiverCovered = !keys.firstChildElement(QStringLiteral("key")).isNull();
    }
    check(receiverCovered, "An absent member with devices lost coverage");

    context.recipients = { absent };
    job                = encrypt(context);
    check(!job->success() && job->error() == EncryptionJob::Error::NoRecipients,
          "A room with no reachable remote recipients must not send");

    context.recipients = { receiver.jid.bare(), absent };
    for (const auto &device : sender.omemo->devices(receiver.jid)) {
        if (device.protocol == OmemoProtocol::Omemo2 && !device.identityKey.isEmpty())
            check(sender.omemo->setTrustLevel(device.owner, device.identityKey, EncryptionTrustLevel::Distrusted),
                  "Could not distrust test recipient");
    }
    job = encrypt(context);
    check(!job->success() && job->error() == EncryptionJob::Error::NoRecipients,
          "Absent-member policy must not bypass explicit distrust");
    session->close();
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;

    Endpoint alice(QStringLiteral("alice"));
    Endpoint bob(QStringLiteral("bob"));
    for (auto endpoint : { &alice, &bob }) {
        auto setUp = wait(endpoint->omemo->setUp(), alice, bob);
        check(setUp->success() && endpoint->omemo->isReady(), "OMEMO setup failed");
    }
    const bool modern = alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Omemo2);
    check(alice.omemo->capabilities().testFlag(EncryptionMethod::Groupchat), "Missing OMEMO groupchat capability");
    exerciseRoomProfile(alice, bob, QStringLiteral("invalid"), {});
    if (alice.omemo->readyProtocols().testFlag(OmemoProtocol::Legacy))
        exerciseRoomProfile(alice, bob, QStringLiteral("legacy"), QStringLiteral("eu.siacs.conversations.axolotl"));
    if (modern) {
        check(alice.omemo->groupchatRequirements()
                  == (EncryptionMethod::MembersOnly | EncryptionMethod::NonAnonymous | EncryptionMethod::MemberJids),
              "Incorrect OMEMO groupchat requirements");
        exerciseRoomProfile(alice, bob, QStringLiteral("omemo2"), QStringLiteral("urn:xmpp:omemo:2"));
        exerciseHostOwnedIncomingSessions(alice, bob);
        exercisePrivateRoute(alice, bob);
        exerciseMuc(alice, bob);
        exerciseMucSelfEcho(alice, bob);
        exerciseGroupchatTrustDiscovery();
        exerciseAbsentMemberWithoutDevices();
    } else {
        qInfo("OMEMO MUC tests skipped: OMEMO 2 unavailable");
    }
    pep.clear();
    return 0;
}
