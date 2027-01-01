// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fixture.h"
#include <iris/xmpp_carbons.h>
#include <iris/xmpp_forwarding.h>
#include <iris/xmpp_task.h>
#include <iris/xmpp_xmlcommon.h>
#include <QCoreApplication>
#include <QtCrypto>

using namespace XMPP;
using namespace MessageTest;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    Endpoint         endpoint;
    auto parse = [&](const QString &xml) {
        QDomDocument doc;
        check(XMLHelper::parseDocument(doc, xml, true), "Invalid fixture");
        Message parsed;
        const auto root = doc.documentElement();
        const auto stanza = root.tagName() == "stream" ? root.firstChildElement() : root;
        check(parsed.fromStanza(endpoint.stream.createStanza(stanza)), "Invalid envelope");
        return parsed;
    };

    Message original;
    original.setFrom(Jid("carol@example.test/mobile"));
    original.setId("original");
    original.setBody("quoted text");
    original.setTo(Jid("private@example.test"));
    original.setThread("private-thread", true);
    original.setMessageReceipt(ReceiptRequest);
    original.setStylingDisabled(true);
    original.setSubject("Thema", "de");
    original.setBody("anderer Text", "de");
    Forwarding quote;
    quote.setType(Forwarding::ForwardedMessage);
    quote.setTimeStamp(QDateTime::fromString("2026-01-01T12:00:00.123Z", Qt::ISODateWithMs));
    quote.setMessage(original);
    Message sent(Jid("alice@example.test"));
    sent.setFrom(Jid("bob@example.test"));
    sent.setType(Message::Type::Chat);
    sent.setForwarded(quote);
    const auto wire = sent.toStanza(&endpoint.stream);
    // The stream supplies jabber:client only to the outer stanza.
    const auto received = parse("<stream xmlns='jabber:client'>" + wire.toString() + "</stream>");
    check(received.forwarded().type() == Forwarding::ForwardedMessage, "Lost direct forward in XML round trip");
    check(received.forwarded().message().body() == original.body() && received.body().isEmpty(),
          "Quote and outer body were conflated");
    const auto restored = received.forwarded().message();
    check(restored.subjectMap() == original.subjectMap() && restored.bodyMap() == original.bodyMap()
              && restored.stylingDisabled(), "Lost language variants or styling hint");
    check(!wire.toString().contains("private") && !wire.toString().contains("urn:xmpp:receipts"),
          "Serialized active or private fields of the source");
    check(received.forwarded().timeStamp() == quote.timeStamp(), "Lost forwarded timestamp");
    check(received.displayJid() == sent.from(), "Quote replaced the real sender");
    check(!wire.element().firstChildElement("body").isNull(), "Missing empty outer body");
    check(sent.requiresFullContentEncryption(), "A body-only provider could expose a forwarded message");

    const auto wrapper = QStringLiteral("<forwarded xmlns='urn:xmpp:forward:0'>%1</forwarded>");
    const auto inner = QStringLiteral("<message xmlns='jabber:client' from='carol@example.test' id='quoted'>"
                                      "<body>quoted</body><request xmlns='urn:xmpp:receipts'/>"
                                      "<retract xmlns='urn:xmpp:message-retract:1' id='victim'/>"
                                      "<encrypted xmlns='urn:xmpp:omemo:2'/>"
                                      "<encryption xmlns='urn:xmpp:eme:0' namespace='fake'/></message>");
    const auto outside = QStringLiteral("<message xmlns='jabber:client' from='bob@example.test' id='outer'>"
                                        "<body>comment</body>%1</message>");
    const auto annotated = parse(outside.arg(wrapper.arg(inner)));
    const auto projected = annotated.forwarded().message();
    check(!projected.isNull() && projected.from().bare() == "carol@example.test" && projected.body() == "quoted",
          "Quoted content missing");
    check(annotated.displayMessage().body() == "comment" && annotated.id() == "outer", "Comment or ID lost");
    check(projected.messageReceipt() == ReceiptNone && projected.retraction().isEmpty() && !projected.wasEncrypted()
              && projected.originId().isEmpty() && annotated.messageReceipt() == ReceiptNone,
          "An untrusted inner extension became actionable");

    const auto rich = [&](const QString &markup) {
        return parse(outside.arg(wrapper.arg(
            "<message xmlns='jabber:client'><body>one\ntwo</body>"
            "<html xmlns='http://jabber.org/protocol/xhtml-im'><body xmlns='http://www.w3.org/1999/xhtml'>"
            + markup + "</body></html></message>")));
    };
    const auto safe = rich("<strong>one</strong><br/><em><code>two</code></em>");
    const auto styles = Forwarding::textStyles(safe.forwarded().message());
    check(styles == QByteArray::fromHex("01010100060606"), "Inert styles lost");
    const auto again = parse("<stream xmlns='jabber:client'>" + safe.toStanza(&endpoint.stream).toString() + "</stream>");
    check(Forwarding::textStyles(again.forwarded().message()) == styles, "Styles lost on write");
    for (const auto *markup : { "<script>one</script>", "<strong onclick='x'>one</strong>",
                                "<strong style='color:red'>one</strong>", "<strong>lie</strong>",
                                "<img src='https://example.org/'/>one", "<a href='file:///private'>one</a>" }) {
        const auto hostile = rich(QString::fromLatin1(markup) + "<br/><em>two</em>");
        check(!hostile.forwarded().message().containsHTML() && hostile.forwarded().message().body() == "one\ntwo",
              "Unsafe or misleading XHTML survived");
    }
    const auto variants = QStringLiteral("<message xmlns='jabber:client' xml:lang='fr-CA'>"
                                         "<body>bonjour</body><body xml:lang='en'>hello</body>"
                                         "<subject>salut</subject></message>");
    const auto translated = parse(outside.arg(wrapper.arg(variants))).forwarded().message();
    check(translated.bodyMap().value("fr-CA") == "bonjour" && translated.subjectMap().value("fr-CA") == "salut"
              && translated.bodyMap().value("en") == "hello", "Lost inherited language");
    const auto subjectOnly = parse(outside.arg(wrapper.arg("<message xmlns='jabber:client'><subject>topic</subject></message>")));
    check(subjectOnly.forwarded().message().subject() == "topic", "Subject-only quote lost");
    const auto delay = QStringLiteral("<delay xmlns='urn:xmpp:delay' stamp='2026-01-01T00:00:00Z'/>");
    const auto offset = parse(outside.arg(wrapper.arg(
        "<delay xmlns='urn:xmpp:delay' stamp='2026-01-01T02:30:00+02:30'/>" + inner)));
    check(offset.forwarded().timeStamp().toUTC().toString(Qt::ISODate) == "2026-01-01T00:00:00Z",
          "Explicit offset lost in a manual quote");
    for (const auto &bad : { wrapper.arg(delay + delay + inner),
                             wrapper.arg("<delay xmlns='urn:xmpp:delay' stamp='2026-01-01T00:00Z'/>" + inner),
                             wrapper.arg("<delay xmlns='urn:xmpp:delay' stamp='bad'/>" + inner),
                             wrapper.arg("<delay xmlns='wrong'/>" + inner),
                             wrapper.arg("<x>" + inner + "</x>"),
                             wrapper.arg("<message xmlns='jabber:client'><body>visible</body>" + wrapper.arg(inner) + "</message>"),
                             wrapper.arg("<message xmlns='jabber:client'><body xml:lang='bad tag'>x</body></message>"),
                             wrapper.arg("<message xmlns='jabber:client'><body>" + QString(65537, 'a') + "</body></message>"),
                             wrapper.arg(inner + inner), wrapper.arg(inner) + wrapper.arg(inner),
                             wrapper.arg("<iq xmlns='jabber:client'/>"), wrapper.arg("<presence xmlns='jabber:client'/>"),
                             wrapper.arg("<message><body>wrong namespace</body></message>"),
                             wrapper.arg("<message xmlns='jabber:client'><body><x>nested</x></body></message>"),
                             wrapper.arg("<message xmlns='jabber:client'>" + wrapper.arg(inner) + "</message>") }) {
        const auto msg = parse(outside.arg(bad));
        check(msg.body() == "comment" && msg.forwarded().type() == Forwarding::ForwardedNone,
              "Malformed or ambiguous forward affected the outer message");
    }

    // MAM and Carbons use the protocol wrapper. Its message can itself contain a manual quote.
    QDomDocument doc;
    check(XMLHelper::parseDocument(doc, wrapper.arg(outside.arg(wrapper.arg(inner))), true), "Bad archive fixture");
    Forwarding archived;
    check(archived.fromXml(doc.documentElement(), &endpoint.client), "Archive envelope rejected");
    check(!archived.message().wasEncrypted(), "Quoted EME was applied to the archive envelope");
    // Exercise the actual subscriber chain in both directions. A manual
    // quote must never become a second delivery or determine the peer JID.
    QList<Message> delivered;
    auto &client = endpoint.client;
    QObject::connect(&client, &Client::messageReceived, &app, [&](const Message &m) { delivered.append(m); });
    client.carbonsManager()->setEnabled(true);
    for (bool sentCopy : { false, true }) {
        const auto direction = sentCopy ? QStringLiteral("sent") : QStringLiteral("received");
        const auto peer = QStringLiteral("bob@example.test");
        const auto me = QStringLiteral("alice@example.test/mobile");
        const auto content = QStringLiteral("<message xmlns='jabber:client' from='%1' to='%2'>"
                                            "<body>comment</body>%3</message>")
                                 .arg(sentCopy ? me : peer, sentCopy ? peer : me, wrapper.arg(variants));
        const auto carbon = QStringLiteral("<message xmlns='jabber:client' from='alice@example.test' "
                                           "to='alice@example.test/desktop'><%1 xmlns='urn:xmpp:carbons:2'>"
                                           "%2</%1></message>").arg(direction, wrapper.arg(content));
        check(XMLHelper::parseDocument(doc, carbon, true), "Invalid carbon fixture");
        check(client.rootTask()->take(doc.documentElement()) && delivered.size() == 1, "Carbon dispatch failed");
        const auto copy = delivered.takeFirst();
        check(copy.forwarded().isCarbons() && copy.displayJid().bare() == peer
                  && copy.displayMessage().body() == "comment"
                  && copy.displayMessage().forwarded().message().bodyMap() == translated.bodyMap(),
              "Transport wrapper and manual quote interfered");
    }
    check(XMLHelper::parseDocument(doc, outside.arg(QString()), true), "Invalid follow-up fixture");
    check(client.rootTask()->take(doc.documentElement()) && delivered.size() == 1
              && delivered.first().forwarded().type() == Forwarding::ForwardedNone,
          "Forward state leaked into the next delivery");
    return 0;
}
