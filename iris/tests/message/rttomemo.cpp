// SPDX-License-Identifier: LGPL-2.1-or-later
// Authenticated, bodyless RTT must live inside OMEMO 2 / SCE, not beside it.
#include "../omemo/fixture.h"
#include <iris/xmpp_message.h>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    Endpoint         alice(QStringLiteral("alice")), bob(QStringLiteral("bob"));
    if (!alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Omemo2)) {
        qInfo("SKIP: this build has no OMEMO 2 backend");
        return 77;
    }
    for (auto *endpoint : { &alice, &bob })
        check(wait(endpoint->omemo->setUp(), alice, bob)->success(), "OMEMO fixture setup failed");
    check(alice.omemo->readyProtocols().testFlag(OmemoProtocol::Omemo2)
              && bob.omemo->readyProtocols().testFlag(OmemoProtocol::Omemo2),
          "OMEMO 2 backend required for RTT test");

    const auto exercise = [&](Endpoint &sender, Endpoint &recipient) {
        QDomDocument document;
        const auto   ns   = QStringLiteral("urn:xmpp:rtt:0");
        auto         root = document.createElementNS(ns, QStringLiteral("rtt"));
        document.appendChild(root);
        root.setAttribute(QStringLiteral("event"), QStringLiteral("new"));
        root.setAttribute(QStringLiteral("seq"), QStringLiteral("7"));
        auto text = document.createElementNS(ns, QStringLiteral("t"));
        text.appendChild(document.createTextNode(QStringLiteral("private RTT \U0001f600")));
        root.appendChild(text);
        auto pause = document.createElementNS(ns, QStringLiteral("w"));
        pause.setAttribute(QStringLiteral("n"), QStringLiteral("200"));
        root.appendChild(pause);
        text = document.createElementNS(ns, QStringLiteral("t"));
        text.appendChild(document.createTextNode(QStringLiteral(" ")));
        root.appendChild(text);
        Message message(recipient.jid);
        message.setFrom(sender.jid);
        message.setType(Message::Type::Chat);
        message.setRtt(Rtt::Event::New, 7,
                       { { Rtt::Kind::Insert, U"private RTT \U0001f600", {}, 1 },
                         { Rtt::Kind::Wait, {}, {}, 200 },
                         { Rtt::Kind::Insert, U" ", {}, 1 } });
        message.setProcessingHints(Message::NoStore | Message::NoCopy);
        message.setCarbonsPrivate(true);
        const auto        plain = message.toStanza(&sender.stream).element();
        EncryptionContext context;
        context.recipients = { recipient.jid };
        context.options.insert(QStringLiteral("omemoProtocol"), QStringLiteral("omemo2"));
        auto *session = sender.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                        EncryptionMethod::XmppStanza, context);
        check(session, "RTT encryption session missing");
        // Low-level session users specify the required protection explicitly.
        auto protectedContext = context;
        protectedContext.requireFullContent = true;
        auto *job = wait(session->encrypt(plain, protectedContext), alice, bob);
        check(job->success(), "Cannot encrypt RTT with OMEMO 2");
        const auto wire = job->stanza();
        check(wire.elementsByTagNameNS(QStringLiteral("urn:xmpp:rtt:0"), QStringLiteral("rtt")).isEmpty(),
              "Plaintext RTT leaked outside encrypted envelope");
        check(wire.elementsByTagNameNS(QStringLiteral("urn:xmpp:omemo:2"), QStringLiteral("encrypted")).size() == 1,
              "OMEMO 2 envelope missing");
        check(wire.elementsByTagNameNS(QStringLiteral("urn:xmpp:hints"), QStringLiteral("no-store")).size() == 1,
              "No-store hint must remain visible to the server");
        check(wire.elementsByTagNameNS(QStringLiteral("urn:xmpp:carbons:2"), QStringLiteral("private")).size() == 1,
              "Carbons-private must remain server-visible");
        bool    received = false;
        QObject observer;
        QObject::connect(&recipient.client, &Client::messageReceived, &observer, [&](const Message &m) {
            const auto *metadata = recipient.client.currentEncryptionMetadata();
            check(metadata
                      && metadata->details.value(QStringLiteral("omemoProtocol")).toString() == QLatin1String("omemo2"),
                  "RTT lost authenticated OMEMO 2 delivery metadata");
            check(m.wasEncrypted() && m.body().isNull(), "Bodyless encrypted RTT misclassified");
            const auto rtt = m.rtt();
            check(metadata->fullContentAuthenticated, "Missing full-content authentication contract");
            check(rtt && rtt->sequence == 7, "RTT payload lost after SCE restore");
            check(rtt->actions.at(0).text == U"private RTT \U0001f600", "RTT Unicode changed");
            check(rtt->actions.at(2).text == U" ", "Whitespace-only action lost");
            check(rtt->actions.at(1).count == 200, "RTT playback interval lost");
            received = true;
        });
        // A server-side injected RTT element must be discarded by SCE restore.
        QDomDocument hostile;
        auto         tampered = hostile.importNode(wire, true).toElement();
        hostile.appendChild(tampered);
        auto injected = hostile.importNode(document.documentElement(), true).toElement();
        injected.setAttribute(QStringLiteral("seq"), QStringLiteral("999"));
        injected.firstChildElement().firstChild().setNodeValue(QStringLiteral("FORGED OUTER TEXT"));
        tampered.appendChild(injected);
        recipient.stream.inject(tampered);
        for (int i = 0; i < 30 && !received; ++i)
            pump(alice, bob);
        check(received, "Encrypted RTT did not reach normal Message delivery");

        context.options.insert(QStringLiteral("omemoProtocol"), QStringLiteral("legacy"));
        // Typed message sends must infer the required protection.
        auto *legacy = wait(sender.client.sendMessageEncrypted(message, OmemoEncryption::methodId(), context),
                            alice, bob);
        check(!legacy->success() && legacy->error() == EncryptionJob::Error::Unsupported,
              "Legacy OMEMO must fail closed rather than expose RTT");

        // The established-session overload must enforce the same typed policy.
        auto *legacySession = sender.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                              EncryptionMethod::XmppStanza, context);
        check(legacySession, "Legacy session missing");
        auto *typedLegacy = wait(sender.client.sendMessageEncrypted(message, legacySession), alice, bob);
        check(!typedLegacy->success() && typedLegacy->error() == EncryptionJob::Error::Unsupported,
              "Typed send through existing session omitted full-content policy");
        legacySession->close();

        // Raw stanza sends are protocol-independent: the caller supplies the requirement.
        auto rawContext = context;
        rawContext.requireFullContent = true;
        auto *rawLegacy = wait(sender.client.sendEncrypted(plain, session, rawContext), alice, bob);
        check(!rawLegacy->success() && rawLegacy->error() == EncryptionJob::Error::Unsupported,
              "Client raw XML send lost explicit full-content requirement");
        QObject::disconnect(&recipient.client, nullptr, &observer, nullptr);
        Message bodyOnly(recipient.jid);
        bodyOnly.setFrom(sender.jid);
        bodyOnly.setType(Message::Type::Chat);
        bodyOnly.setBody(QStringLiteral("authenticated legacy body"));
        const auto bodyStanza = bodyOnly.toStanza(&sender.stream);
        auto      *legacyBody = wait(session->encrypt(bodyStanza.element(), context), alice, bob);
        check(legacyBody->success(), "Ordinary legacy body encryption regressed");
        QDomDocument hostileLegacy;
        auto         legacyOuter = hostileLegacy.importNode(legacyBody->stanza(), true).toElement();
        hostileLegacy.appendChild(legacyOuter);
        legacyOuter.appendChild(hostileLegacy.importNode(injected, true));
        bool    legacyReceived = false;
        QObject legacyObserver;
        QObject::connect(&recipient.client, &Client::messageReceived, &legacyObserver, [&](const Message &m) {
            check(m.wasEncrypted() && m.body() == QLatin1String("authenticated legacy body"), "Legacy body changed");
            check(!m.rtt(), "Unauthenticated outer RTT survived legacy decryption");
            const auto *meta = recipient.client.currentEncryptionMetadata();
            check(meta && !meta->fullContentAuthenticated, "Legacy body incorrectly claims extension authentication");
            legacyReceived = true;
        });
        recipient.stream.inject(legacyOuter);
        for (int i = 0; i < 30 && !legacyReceived; ++i)
            pump(alice, bob);
        check(legacyReceived, "Legacy injected-RTT regression did not reach Message delivery");
        QObject::disconnect(&recipient.client, nullptr, &legacyObserver, nullptr);
        // The generic requirement must protect other extensions too, not just RTT.
        context.requireFullContent = true;
        auto *required             = wait(session->encrypt(bodyStanza.element(), context), alice, bob);
        check(!required->success() && required->error() == EncryptionJob::Error::Unsupported,
              "Explicit full-content requirement allowed legacy encryption");
        auto *requiredSession = sender.client.encryptionManager()->startSession(OmemoEncryption::methodId(),
                                                                                EncryptionMethod::XmppStanza, context);
        check(requiredSession, "Required full-content session missing");
        context.requireFullContent = false;
        auto *downgraded           = wait(requiredSession->encrypt(bodyStanza.element(), context), alice, bob);
        check(!downgraded->success() && downgraded->error() == EncryptionJob::Error::Unsupported,
              "Operation downgraded a session's full-content requirement");
        requiredSession->close();
        session->close();
    };
    exercise(alice, bob);
    exercise(bob, alice);
    pep.clear();
    qInfo("PASS: bidirectional OMEMO 2 / SCE bodyless RTT, Unicode, waits, whitespace, outer injection and legacy "
          "rejection");
}
