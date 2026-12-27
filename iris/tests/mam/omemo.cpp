// SPDX-License-Identifier: LGPL-2.1-or-later
// Real OMEMO ciphertext through the MAM task and archive replay session.
#include "../omemo/fixture.h"
#include <iris/xmpp_carbons.h>
#include <iris/xmpp_forwarding.h>
#include <iris/xmpp_mamtask.h>
#include <iris/xmpp_message.h>
#include <iris/xmpp_xmlcommon.h>

namespace {
void checkCiphertextFingerprint()
{
    QDomDocument message;
    check(XMLHelper::parseDocument(
              message,
              QStringLiteral(
                  "<message xmlns='jabber:client' id='server-id'><o:encrypted xmlns:o='urn:xmpp:omemo:2'>"
                  "<o:header sid='19'><o:keys jid='bob@example.test'><o:key rid='7' kex='true'>\n  YWJj\n</o:key>"
                  "</o:keys></o:header><o:payload>ZGVm</o:payload></o:encrypted></message>")),
          "Cannot parse the ciphertext fingerprint fixture");
    check(OmemoEncryption::ciphertextFingerprint(message.documentElement())
              == QLatin1String("1810a4b51554e67a948c63e29ab276a5d095150ca1e472ced5ea09485cfbfd6f"),
          "OMEMO ciphertext fingerprint changed across serialization or Qt versions");
}

QDomDocument encrypt(Endpoint &sender, Endpoint &recipient, const QString &profile, const QString &id,
                     const QString &body, const QString &storageHint = {})
{
    QDomDocument doc;
    auto         message = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
    doc.appendChild(message);
    message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
    message.setAttribute(QStringLiteral("from"), sender.jid.full());
    message.setAttribute(QStringLiteral("to"), recipient.jid.full());
    message.setAttribute(QStringLiteral("id"), id);
    auto text = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
    text.appendChild(doc.createTextNode(body));
    message.appendChild(text);
    if (!storageHint.isEmpty())
        message.appendChild(doc.createElementNS(QStringLiteral("urn:xmpp:hints"), storageHint));

    EncryptionContext context;
    context.recipients = { recipient.jid.bare() };
    context.options.insert(QStringLiteral("omemoProtocol"), profile);
    auto *session = sender.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                    EncryptionMethod::XmppStanza, context);
    check(session != nullptr, "Cannot create OMEMO sender session");
    auto *job = wait(session->encrypt(message), sender, recipient);
    check(job->success(), "Cannot encrypt archived private message");
    QDomDocument encrypted;
    encrypted.appendChild(encrypted.importNode(job->stanza(), true));
    check(encrypted.documentElement().firstChildElement(QStringLiteral("body")).isNull()
              || encrypted.documentElement().firstChildElement(QStringLiteral("body")).text() != body,
          "Archive contains plaintext");
    session->close();
    return encrypted;
}

void injectCarbon(Endpoint &recipient, const QDomDocument &encrypted, const QString &direction,
                  bool addFallback = true)
{
    QDomDocument envelope;
    auto message = envelope.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
    envelope.appendChild(message);
    message.setAttribute(QStringLiteral("from"), recipient.jid.bare());
    message.setAttribute(QStringLiteral("to"), recipient.jid.full());
    auto carbon = envelope.createElementNS(QStringLiteral("urn:xmpp:carbons:2"), direction);
    message.appendChild(carbon);
    auto forwarded = envelope.createElementNS(QStringLiteral("urn:xmpp:forward:0"), QStringLiteral("forwarded"));
    carbon.appendChild(forwarded);
    auto inner = envelope.importNode(encrypted.documentElement(), true).toElement();
    forwarded.appendChild(inner);
    if (addFallback && inner.firstChildElement(QStringLiteral("body")).isNull()) {
        auto fallback = envelope.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        fallback.appendChild(envelope.createTextNode(QStringLiteral("Encrypted message fallback")));
        inner.appendChild(fallback);
    }
    QDomDocument parsed;
    check(XMLHelper::parseDocument(parsed, envelope.toByteArray(-1)), "Cannot parse encrypted carbon");
    recipient.stream.inject(parsed.documentElement());
}

// Empty Legacy ciphertext is still an authenticated body, not key transport.
void exerciseLegacyEmptyBodies()
{
    Endpoint alice(QStringLiteral("alice")), bob(QStringLiteral("bob"));
    for (auto *endpoint : { &alice, &bob })
        check(wait(endpoint->omemo->setUp(), alice, bob)->success(), "Legacy OMEMO setup failed");

    const auto profile = QStringLiteral("legacy");
    const auto ns      = OmemoEncryption::legacyNamespaceUri();
    for (auto [sender, recipient] : { std::pair<Endpoint *, Endpoint *> { &alice, &bob }, { &bob, &alice } }) {
        int received = 0;
        QObject observer;
        QObject::connect(&recipient->client, &Client::messageReceived, &observer, [&](const Message &message) {
            check(message.wasEncrypted() && !message.body().isNull() && message.body().isEmpty(),
                  "Legacy empty body was not restored as explicit, authenticated content");
            const auto *metadata = recipient->client.currentEncryptionMetadata();
            check(metadata && !metadata->protocolOnly && !metadata->fullContentAuthenticated,
                  "Legacy empty body has incorrect authentication metadata");
            ++received;
        });
        for (bool whitespace : { false, true }) {
            auto wire = encrypt(*sender, *recipient, profile,
                                whitespace ? QStringLiteral("legacy-whitespace") : QStringLiteral("legacy-empty"),
                                QStringLiteral(""));
            const auto payloads = wire.elementsByTagNameNS(ns, QStringLiteral("payload"));
            check(payloads.size() == 1 && payloads.at(0).toElement().text().isEmpty(),
                  "Legacy empty body must retain its empty ciphertext element");
            if (whitespace)
                payloads.at(0).appendChild(wire.createTextNode(QStringLiteral(" \t\n")));
            recipient->stream.inject(wire.documentElement());
            pump(alice, bob);
            check(received == (whitespace ? 2 : 1), "Legacy empty body was not delivered");
        }

        // Remove the ciphertext from a nonempty body but retain its original
        // authentication tag. Empty payloads must still reach GCM verification.
        auto tampered = encrypt(*sender, *recipient, profile, QStringLiteral("legacy-tampered"),
                                QStringLiteral("authenticated text"));
        auto payload = tampered.elementsByTagNameNS(ns, QStringLiteral("payload")).at(0).toElement();
        check(!payload.isNull() && !payload.text().isEmpty(), "Missing nonempty Legacy ciphertext");
        while (!payload.firstChild().isNull())
            payload.removeChild(payload.firstChild());

        EncryptionContext context;
        context.recipients = { sender->jid.bare() };
        auto *session = recipient->client.encryptionManager()->startSession(
            OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, context);
        check(session != nullptr, "Cannot create Legacy receiver session");
        auto *job = wait(session->decrypt(tampered.documentElement(), context), alice, bob);
        check(!job->success() && job->error() == EncryptionJob::Error::AuthenticationFailed,
              "Legacy empty ciphertext bypassed GCM authentication");
        session->close();
    }
    pep.clear();
    pepItemOrder.clear();
    pepNodeOptions.clear();
}

void exercise(const QString &profile)
{
    Endpoint alice(QStringLiteral("alice"));
    Endpoint bob(QStringLiteral("bob"));
    for (auto endpoint : { &alice, &bob }) {
        auto *setup = wait(endpoint->omemo->setUp(), alice, bob);
        check(setup->success(), "OMEMO setup failed");
        const auto identity = endpoint->storage.allData().ownDevice;
        check(identity.has_value(), "OMEMO identity missing");
        const auto canonical = endpoint->omemo->ownIdentityKey();
        check(canonical.size() == 32 && identity->publicIdentityKey.size() == 33
                  && endpoint->omemo->legacyFingerprint(canonical) == identity->publicIdentityKey.mid(1),
              "Legacy fingerprint does not match stored Montgomery identity");
        check(endpoint->omemo->legacyFingerprint(QByteArray()).isEmpty()
                  && endpoint->omemo->legacyFingerprint(QByteArray(31, 'x')).isEmpty(),
              "Invalid identity accepted for legacy fingerprint");
    }
    // The sender encrypts while the recipient is offline. No live delivery
    // consumes the prekey message before the archive is fetched.
    const auto first  = encrypt(alice, bob, profile, QStringLiteral("first"), QStringLiteral("first archived text"));
    check(!first.documentElement().firstChildElement(QStringLiteral("store")).isNull(),
          "Ordinary OMEMO message lost default store hint");
    const auto second = encrypt(alice, bob, profile, QStringLiteral("second"), QStringLiteral("second archived text"));
    const auto live   = encrypt(alice, bob, profile, QStringLiteral("live"), QStringLiteral("live text"));
    auto delayed = encrypt(alice, bob, profile, QStringLiteral("offline"), QStringLiteral("offline text"));
    // An offline delivery carries a direct delay on the encrypted message,
    // unlike the timestamp on a MAM <forwarded/> wrapper.
    const auto stamp        = QStringLiteral("2026-12-22T22:20:08.250Z");
    auto       offlineDelay = delayed.createElementNS(QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
    offlineDelay.setAttribute(QStringLiteral("from"), QStringLiteral("example.test"));
    offlineDelay.setAttribute(QStringLiteral("stamp"), stamp);
    delayed.documentElement().appendChild(offlineDelay);
    // Run these after the messages used by the replay test: the extra
    // encryptions advance the sender ratchet but are not delivered.
    for (const auto &hint : { QStringLiteral("no-store"), QStringLiteral("no-permanent-store") }) {
        const auto transient = encrypt(alice, bob, profile, hint, QStringLiteral("ephemeral text"), hint);
        check(!transient.documentElement().firstChildElement(hint).isNull()
                  && transient.documentElement().firstChildElement(QStringLiteral("store")).isNull(),
              "OMEMO added store despite an explicit ephemeral hint");
    }
    const auto protocol = profile == QLatin1String("legacy") ? OmemoProtocol::Legacy : OmemoProtocol::Omemo2;
    const auto bundle = protocol == OmemoProtocol::Legacy ? OmemoEncryption::legacyBundleNode(bob.omemo->ownDeviceId())
                                                          : OmemoEncryption::bundlesNode();
    replyOverride     = [&bob, &bundle](const QDomElement &iq, const Jid &sender) {
        const auto publish
            = iq.firstChildElement(QStringLiteral("pubsub")).firstChildElement(QStringLiteral("publish"));
        return sender.bare() == bob.jid.bare() && publish.attribute(QStringLiteral("node")) == bundle
                ? error(iq, QStringLiteral("resource-constraint"))
                : QDomElement();
    };
    check(!wait(bob.omemo->publishOwnBundle(protocol), alice, bob)->success()
              && bob.omemo->profileState(protocol) == OmemoEncryption::ProfileState::PublicationError
              && bob.omemo->isReady(),
          "publication failure did not leave Bob's local identity usable");
    pump(alice, bob);
    bob.stream.written.clear();

    MAMTask mam(bob.client.rootTask());
    mam.get(alice.jid, QDateTime(), QDateTime(), false, 10, 0, true, true);
    mam.go();
    check(!bob.stream.written.isEmpty(), "Missing MAM query");
    const auto iq      = bob.stream.written.takeLast();
    const auto queryId = iq.firstChildElement(QStringLiteral("query")).attribute(QStringLiteral("queryid"));
    check(!queryId.isEmpty(), "MAM query has no queryid");

    const QList<QDomDocument> sent { first, second };
    for (int i = 0; i < sent.size(); ++i) {
        QDomDocument envelope;
        auto         message = envelope.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
        envelope.appendChild(message);
        message.setAttribute(QStringLiteral("from"), bob.jid.bare());
        auto result = envelope.createElementNS(QStringLiteral("urn:xmpp:mam:2"), QStringLiteral("result"));
        result.setAttribute(QStringLiteral("queryid"), queryId);
        result.setAttribute(QStringLiteral("id"), QString::number(i + 1));
        message.appendChild(result);
        auto forwarded = envelope.createElementNS(QStringLiteral("urn:xmpp:forward:0"), QStringLiteral("forwarded"));
        result.appendChild(forwarded);
        auto delay = envelope.createElementNS(QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
        delay.setAttribute(QStringLiteral("stamp"), QStringLiteral("2026-10-18T10:00:0%1Z").arg(i));
        forwarded.appendChild(delay);
        forwarded.appendChild(envelope.importNode(sent.at(i).documentElement(), true));
        QDomDocument parsed;
        check(XMLHelper::parseDocument(parsed, envelope.toByteArray(-1)), "Cannot parse MAM result");
        // MAM buffers the result in its own document.
        check(bob.client.rootTask()->take(parsed.documentElement()), "MAM did not accept archived OMEMO message");
    }
    QDomDocument fin;
    check(XMLHelper::parseDocument(
              fin,
              QStringLiteral(
                  "<iq from='%1' type='result' id='%2'><fin xmlns='urn:xmpp:mam:2' complete='true'>"
                  "<set xmlns='http://jabber.org/protocol/rsm'><first>1</first><last>2</last></set></fin></iq>")
                  .arg(bob.jid.bare(), iq.attribute(QStringLiteral("id")))),
          "Cannot parse MAM fin");
    check(bob.client.rootTask()->take(fin.documentElement()), "MAM did not accept fin");
    check(mam.success() && mam.archive().size() == 2, "MAM archive is incomplete");

    EncryptionContext base;
    base.recipients = { alice.jid.bare() };
    auto *session
        = bob.client.encryptionManager()->startSession(OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, base);
    check(session != nullptr, "Cannot create archive OMEMO session");
    EncryptionContext replay;
    replay.setArchiveReplay();
    int acknowledgements = 0;
    onStanza             = [&](const Endpoint &source, QDomElement &stanza) {
        if (source.jid == bob.jid && stanza.tagName() == QLatin1String("message")
            && !stanza.firstChildElement(QStringLiteral("encrypted")).isNull())
            ++acknowledgements;
    };
    const QStringList expected { QStringLiteral("first archived text"), QStringLiteral("second archived text") };
    for (int i = 0; i < mam.archive().size(); ++i) {
        const auto stanza = mam.archive()
                                .at(i)
                                .firstChildElement(QStringLiteral("forwarded"))
                                .firstChildElement(QStringLiteral("message"));
        auto *job = wait(session->decrypt(stanza, replay), alice, bob);
        check(job->success(), "Real archived OMEMO message did not decrypt");
        check(job->stanza().firstChildElement(QStringLiteral("body")).text() == expected.at(i),
              "Archived OMEMO plaintext mismatch");
        check(job->metadata().sender.bare() == alice.jid.bare(), "Archived sender identity mismatch");
    }
    pump(alice, bob);
    check(acknowledgements == 0, "Archive replay sent an OMEMO acknowledgement");
    session->close();
    onStanza = {};

    bool       received = false, offlineReceived = false;
    const auto delivery
        = QObject::connect(&bob.client, &Client::messageReceived, &bob.client, [&](const Message &message) {
              if (message.id() == QLatin1String("live"))
                  received = message.wasEncrypted() && !message.spooled() && message.body() == QLatin1String("live text");
              if (message.id() == QLatin1String("offline")) {
                  check(message.spooled() && message.timeStamp().toUTC().toString(Qt::ISODateWithMs) == stamp,
                        "Offline OMEMO delivery lost its XEP-0203 timestamp");
                  offlineReceived = message.wasEncrypted() && message.body() == QLatin1String("offline text");
              }
          });
    bob.stream.inject(live.documentElement());
    pump(alice, bob);
    check(received, "Live OMEMO message did not decrypt while publication was failing");
    bob.stream.inject(delayed.documentElement());
    pump(alice, bob);
    check(offlineReceived, "Offline OMEMO message did not reach normal delivery");
    QObject::disconnect(delivery);
    replyOverride = [](const QDomElement &iq, const Jid &) {
        return iq.firstChildElement(QStringLiteral("enable")).namespaceURI() == QLatin1String("urn:xmpp:carbons:2")
            ? reply(iq, QStringLiteral("result")) : QDomElement();
    };
    bob.client.carbonsManager()->setEnabled(true);
    pump(alice, bob);
    check(bob.client.carbonsManager()->isEnabled(), "Cannot enable Carbons");

    const auto carbonOnly = encrypt(alice, bob, profile, QStringLiteral("carbon-only"), QStringLiteral("carbon text"));


    int delivered = 0, failures = 0, backendWarnings = 0;
    const auto carbonDelivery = QObject::connect(&bob.client, &Client::messageReceived, &bob.client,
        [&](const Message &message) {
            ++delivered;
            check(message.displayMessage().body() == QLatin1String("carbon text"), "Unexpected carbon fallback");
        });
    const auto carbonFailure = QObject::connect(&bob.client, &Client::stanzaDecryptionFailed, &bob.client,
        [&](const QString &, const Jid &, EncryptionJob::Error, const QString &, const EncryptionMetadata &) {
            ++failures;
        });
    const auto warning = QObject::connect(bob.omemo, &OmemoEncryption::warning, &bob.client,
        [&](const QString &message) {
            if (message.startsWith(QLatin1String("libomemo-c:")))
                ++backendWarnings;
        });
    injectCarbon(bob, carbonOnly, QStringLiteral("received"));
    pump(alice, bob);
    check(delivered == 1, "First encrypted carbon was not delivered");
    // Replay a carbon, a live message and an already decrypted MAM result.
    injectCarbon(bob, carbonOnly, QStringLiteral("received"));
    injectCarbon(bob, live, QStringLiteral("received"));
    injectCarbon(bob, first, QStringLiteral("received"));
    // Reverse order: Carbon or MAM consumed the receive key before live delivery.
    bob.stream.inject(carbonOnly.documentElement());
    bob.stream.inject(first.documentElement());
    pump(alice, bob);
    check(delivered == 1 && failures == 0 && backendWarnings == 0,
          "OMEMO replay was not silently discarded");
    auto *replaySession = bob.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, base);
    check(replaySession != nullptr, "Cannot create replay session");
    auto *duplicate = wait(replaySession->decrypt(carbonOnly.documentElement(), replay), alice, bob);
    check(!duplicate->success() && duplicate->error() == EncryptionJob::Error::DuplicateMessage,
          "OMEMO duplicate did not return a backend-independent error");
    replaySession->close();
    QObject::disconnect(carbonDelivery);
    QObject::disconnect(carbonFailure);
    QObject::disconnect(warning);
    replyOverride = {};
    // A sending device has no recipient key in its own archived ciphertext.
    // The application must use its local history, not a second decryption.
    EncryptionContext own;
    own.recipients   = { bob.jid.bare() };
    auto *ownSession = alice.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                      EncryptionMethod::XmppStanza, own);
    check(ownSession != nullptr, "Cannot create own archive session");
    auto *ownJob = wait(ownSession->decrypt(first.documentElement(), replay), alice, bob);
    check(!ownJob->success() && ownJob->error() == EncryptionJob::Error::NoRecipients,
          "Sending device unexpectedly decrypted its own ciphertext");
    ownSession->close();
    pep.clear();
    pepItemOrder.clear();
    pepNodeOptions.clear();
    qInfo("Private MAM OMEMO %s replay passed", qPrintable(profile));
}
void exerciseSentCarbon(const QString &profile)
{
    Endpoint other(QStringLiteral("alice"), QStringLiteral("phone"));
    Endpoint sender(QStringLiteral("alice"), QStringLiteral("desktop"));
    Endpoint bob(QStringLiteral("bob"));
    // Publish the second device before the sender synchronizes its own list.
    for (auto *endpoint : { &other, &sender, &bob })
        check(wait(endpoint->omemo->setUp(), *endpoint, endpoint == &bob ? sender : bob)->success(),
              "Multi-device OMEMO setup failed");
    check(other.omemo->ownDeviceId() != sender.omemo->ownDeviceId(), "Test devices share an OMEMO ID");
    replyOverride = [](const QDomElement &iq, const Jid &) {
        return iq.firstChildElement(QStringLiteral("enable")).namespaceURI() == QLatin1String("urn:xmpp:carbons:2")
            ? reply(iq, QStringLiteral("result")) : QDomElement();
    };
    other.client.carbonsManager()->setEnabled(true);
    pump(other, sender);
    check(other.client.carbonsManager()->isEnabled(), "Cannot enable sent Carbons");

    const auto first = encrypt(sender, bob, profile, QStringLiteral("sent-first"), QStringLiteral("sent carbon text"));
    const auto second = encrypt(sender, bob, profile, QStringLiteral("archive-first"), QStringLiteral("archive text"));
    int delivered = 0;
    QList<EncryptionJob::Error> failures;
    QObject::connect(&other.client, &Client::messageReceived, &other.client, [&](const Message &message) {
        ++delivered;
        check(message.forwarded().type() == Forwarding::ForwardedCarbonsSent, "Lost sent Carbon direction");
        check(message.displayMessage().body() == QLatin1String("sent carbon text")
                  && message.displayMessage().wasEncrypted(),
              "Sent Carbon exposed fallback or lost encryption state");
    });
    QObject::connect(&other.client, &Client::stanzaDecryptionFailed, &other.client,
                     [&](const QString &, const Jid &peer, EncryptionJob::Error error, const QString &,
                         const EncryptionMetadata &) {
                         check(peer.bare() == bob.jid.bare(), "Wrong sent Carbon conversation peer");
                         failures.append(error);
                     });

    injectCarbon(other, first, QStringLiteral("sent"));
    pump(other, sender);
    check(delivered == 1 && failures.isEmpty(), "Sent Carbon failed on another own device");
    injectCarbon(other, first, QStringLiteral("sent"));
    pump(other, sender);

    EncryptionContext base;
    base.recipients = { bob.jid.bare() };
    auto *session = other.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, base);
    check(session != nullptr, "Cannot create sent archive replay session");
    EncryptionContext replay;
    replay.setArchiveReplay();
    auto *duplicate = wait(session->decrypt(first.documentElement(), replay), other, sender);
    check(!duplicate->success() && duplicate->error() == EncryptionJob::Error::DuplicateMessage,
          "Sent Carbon did not consume the archive receive key");
    auto *archived = wait(session->decrypt(second.documentElement(), replay), other, sender);
    check(archived->success() && archived->stanza().firstChildElement(QStringLiteral("body")).text()
              == QLatin1String("archive text"),
          "Cannot decrypt sent message from archive on another own device");
    session->close();
    injectCarbon(other, second, QStringLiteral("sent"));
    pump(other, sender);
    check(delivered == 1 && failures.isEmpty(), "Replayed sent Carbon was delivered or reported");

    // A real device-specific ACK addressed to another resource can be routed
    // back to its sender when the target disconnects. Do not surface its
    // missing recipient key as a message error, even if a server copies it.
    if (profile == QLatin1String("omemo2")) {
        auto *ack = wait(other.omemo->sendEmptyMessage(sender.jid, sender.omemo->ownDeviceId()), other, sender);
        check(ack->success(), "Cannot create device-specific ACK");
        QDomDocument control;
        control.appendChild(control.importNode(ack->stanza(), true));
        check(other.omemo->isProtocolOnlyStanza(control.documentElement()), "ACK contains user content");
        ack->deleteLater();
        const int handled = other.incomingHandled;
        other.stream.inject(control.documentElement());
        pump(other, sender);
        injectCarbon(other, control, QStringLiteral("sent"), false);
        pump(other, sender);
        check(other.incomingHandled >= handled + 2, "Misrouted ACK did not enter the decrypt handler");
        check(delivered == 1 && failures.isEmpty(), "Misrouted protocol-only ACK surfaced as a message or error");
    }

    // A genuine missing-recipient error must still be reported but the
    // unauthenticated fallback must not be dispatched as a message.
    QDomDocument missing;
    missing.appendChild(missing.importNode(second.documentElement(), true));
    auto header = missing.documentElement().firstChildElement(QStringLiteral("encrypted"))
                      .firstChildElement(QStringLiteral("header"));
    check(!header.isNull(), "Missing OMEMO header in fixture");
    for (auto node = header.firstChild(); !node.isNull();) {
        const auto next = node.nextSibling();
        if (node.toElement().tagName() == QLatin1String("key") || node.toElement().tagName() == QLatin1String("keys"))
            header.removeChild(node);
        node = next;
    }
    injectCarbon(other, missing, QStringLiteral("sent"));
    pump(other, sender);
    check(delivered == 1 && failures.size() == 1 && failures.first() == EncryptionJob::Error::NoRecipients,
          "Missing recipient error was hidden or its fallback dispatched");
    replyOverride = {};
    pep.clear();
    pepItemOrder.clear();
    pepNodeOptions.clear();
    qInfo("Multi-device sent Carbon OMEMO %s replay passed", qPrintable(profile));
}

void exerciseMixedSelfArchive()
{
    Endpoint sender(QStringLiteral("alice"), QStringLiteral("desktop"));
    Endpoint phone(QStringLiteral("alice"), QStringLiteral("phone"));
    Endpoint tablet(QStringLiteral("alice"), QStringLiteral("tablet"));
    for (auto *device : { &phone, &tablet, &sender })
        check(wait(device->omemo->setUp(), *device, device == &sender ? phone : sender)->success(),
              "Mixed self-chat setup failed");

    // Both readers understand both formats, but each is listed under only one.
    // The archive reader must locate its own key regardless of element order.
    check(wait(sender.omemo->retireOwnDevice(phone.omemo->ownDeviceId(), OmemoProtocol::Omemo2), sender, phone)
              ->success(), "Cannot restrict phone to Legacy");
    check(wait(sender.omemo->retireOwnDevice(tablet.omemo->ownDeviceId(), OmemoProtocol::Legacy), sender, tablet)
              ->success(), "Cannot restrict tablet to OMEMO 2");

    const auto bare = sender.jid.withResource({});
    EncryptionContext context;
    context.recipients = { bare };
    Message note(bare);
    note.setFrom(sender.jid);
    note.setId(QStringLiteral("mixed-self"));
    note.setType(Message::Type::Chat);
    note.setBody(QStringLiteral("Shared archive note"));
    auto *out = sender.omemo->startSession(EncryptionMethod::XmppStanza, context);
    check(out != nullptr, "No mixed self-chat session");
    auto *sent = wait(out->encrypt(note.toStanza(&sender.stream).element()), sender, phone);
    check(sent->success(), "Bare self-addressed note was not encrypted");
    QDomDocument wire;
    auto root = wire.importNode(sent->stanza(), true).toElement();
    wire.appendChild(root);
    out->close();
    const auto fingerprint = OmemoEncryption::ciphertextFingerprint(root);
    check(!fingerprint.isEmpty() && root.elementsByTagName(QStringLiteral("encrypted")).size() == 2,
          "Mixed message lacks an encrypted block");
    for (auto *reader : { &phone, &tablet }) {
        auto *session = reader->omemo->startSession(EncryptionMethod::XmppStanza, context);
        check(session != nullptr, "No mixed archive session");
        EncryptionContext replay;
        replay.setArchiveReplay();
        auto *job = wait(session->decrypt(root, replay), *reader, sender);
        check(job->success() && job->metadata().ciphertextFingerprint == fingerprint
                  && job->stanza().firstChildElement(QStringLiteral("body")).text() == note.body()
                  && job->stanza().firstChildElement(QStringLiteral("encrypted")).isNull(),
              "Mixed self-archive did not restore just the selected plaintext");
        auto *duplicate = wait(session->decrypt(root, replay), *reader, sender);
        check(!duplicate->success() && duplicate->error() == EncryptionJob::Error::DuplicateMessage,
              "A second profile was tried on replay");
        session->close();
        root.appendChild(root.firstChildElement(QStringLiteral("encrypted")));
        check(OmemoEncryption::ciphertextFingerprint(root) == fingerprint, "Block order changed archive identity");
    }
    pep.clear();
    pepItemOrder.clear();
    pepNodeOptions.clear();
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    checkCiphertextFingerprint();
    OmemoProtocols supported;
    {
        Endpoint probe(QStringLiteral("probe"));
        supported = probe.omemo->supportedProtocols();
    }
    if (supported.testFlag(OmemoProtocol::Omemo2)) {
        exercise(QStringLiteral("omemo2"));
        exerciseSentCarbon(QStringLiteral("omemo2"));
    }
    if (supported.testFlag(OmemoProtocol::Legacy)) {
        if (supported.testFlag(OmemoProtocol::Omemo2))
            exerciseMixedSelfArchive();
        exerciseLegacyEmptyBodies();
        exercise(QStringLiteral("legacy"));
        exerciseSentCarbon(QStringLiteral("legacy"));
    }
    return 0;
}
