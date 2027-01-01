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

    const auto filesQuote = [&](const QString &payload) {
        return parse(outside.arg(wrapper.arg("<message xmlns='jabber:client'>" + payload + "</message>")));
    };
    const auto gallery = filesQuote(QStringLiteral(
        "<body>https://files.example/a</body>"
        "<x xmlns='jabber:x:oob'><url>https://files.example/a</url><desc>Caption</desc></x>"
        "<reference xmlns='urn:xmpp:reference:0' type='data'><media-sharing xmlns='urn:xmpp:sims:1'>"
        "<file xmlns='urn:xmpp:jingle:apps:file-transfer:5'><name>a.png</name>"
        "<hash xmlns='urn:xmpp:hashes:2' algo='sha-256'>XE3H4XMnuwh2xl+tqQ1JGT5Q8a5lsc4KA9GBmMtYD8U=</hash>"
        "</file><sources><reference xmlns='urn:xmpp:reference:0' type='data' uri='https://files.example/a'/>"
        "</sources></media-sharing></reference>"
        "<file-sharing xmlns='urn:xmpp:sfs:0' disposition='attachment'><file xmlns='urn:xmpp:file:metadata:0'>"
        "<hash xmlns='urn:xmpp:hashes:2' algo='sha-256'>XE3H4XMnuwh2xl+tqQ1JGT5Q8a5lsc4KA9GBmMtYD8U=</hash>"
        "<width>640</width><height>480</height></file></file-sharing>"
        "<file-sharing xmlns='urn:xmpp:sfs:0'><file xmlns='urn:xmpp:file:metadata:0'>"
        "<name>voice.ogg</name><media-type>audio/ogg</media-type><length>2300</length>"
        "<amplitudes xmlns='urn:audio:amplitudes'>AQID</amplitudes></file></file-sharing>"));
    const auto passive = gallery.forwarded().message();
    const auto files = Forwarding::attachments(passive);
    check(files.size() == 2 && files.first().name == "a.png" && files.first().description == "Caption"
              && files.first().width == 640 && files.first().height == 480, "Mixed gallery lost order or metadata");
    check(files.last().mediaType == "audio/ogg" && files.last().durationMs == 2300
              && files.last().amplitudes == QByteArray::fromHex("010203"), "Voice metadata lost");
    check(passive.body().isEmpty() && passive.references().isEmpty() && passive.fileSharings().isEmpty() && passive.urlList().isEmpty()
              && gallery.body() == "comment" && gallery.forwarded().toXml(&endpoint.stream).isNull(),
          "Passive gallery exposed a transferable source");
    const auto badFile = filesQuote(QStringLiteral(
        "<body>caption</body><file-sharing xmlns='urn:xmpp:sfs:0'><file xmlns='urn:xmpp:file:metadata:0'>"
        "<name>/home/private</name><desc>aesgcm://private</desc><amplitudes xmlns='urn:audio:amplitudes'>%1"
        "</amplitudes></file></file-sharing>").arg(QString(1600, 'A'))).forwarded().message();
    const auto limited = Forwarding::attachments(badFile);
    check(limited.size() == 1 && limited.first().name.isEmpty() && limited.first().description.isEmpty()
              && limited.first().amplitudes.isEmpty() && badFile.body() == "caption", "Unsafe file labels retained");
    const auto oversized = filesQuote("<body>keep</body><x xmlns='jabber:x:oob'><url>https://example.org/"
                                      + QString(70000, 'a') + "</url></x>").forwarded().message();
    check(oversized.body() == "keep" && Forwarding::attachments(oversized).isEmpty(), "Unbounded quote metadata");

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
