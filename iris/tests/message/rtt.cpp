// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../../src/xmpp/xmpp-core/parser.h"
#include "fixture.h"
#include <QCoreApplication>
#include <QtCrypto>
#include <iris/xmpp_message.h>
using namespace XMPP;
using namespace MessageTest;
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    Endpoint         endpoint;
    const auto       parse = [&](const QString &content) {
        Parser parser;
        parser.appendData(
            (QStringLiteral("<stream:stream xmlns='jabber:client' xmlns:stream='http://etherx.jabber.org/streams'>")
             + QStringLiteral("<message from='bob@example.test/desktop' type='chat'>") + content
             + QStringLiteral("</message>"))
                .toUtf8());
        check(parser.readNext().type() == Parser::Event::DocumentOpen, "Missing stream open");
        const auto event = parser.readNext();
        check(!event.isNull() && event.type() == Parser::Event::Element, "Missing message stanza");
        Message message;
        check(message.fromStanza(endpoint.stream.createStanza(event.element())), "RTT Message parsing failed");
        return message;
    };
    const auto payload = QStringLiteral("<r:rtt xmlns:r='urn:xmpp:rtt:0' event='new' seq='7'><r:t> </r:t></r:rtt>");
    const auto message = parse(payload);
    check(message.body().isNull(), "RTT draft is not a body");
    check(message.requiresFullContentEncryption(), "RTT must require full-content encryption");
    check(message.rtt() && message.rtt()->actions.at(0).text == U" ",
          "Iris dropped RTT whitespace or retained source DOM");
    const auto serialized = message.toStanza(&endpoint.stream);
    check(serialized.element().elementsByTagNameNS(QStringLiteral("urn:xmpp:rtt:0"), QStringLiteral("rtt")).size() == 1,
          "RTT serialization depended on destroyed parser, event and source stanza");
    const auto duplicate = parse(payload + QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='99'><t>extra</t></rtt>")).rtt();
    check(duplicate && duplicate->sequence == 7 && duplicate->actions.at(0).text == U" ",
          "An extra RTT element replaced the first valid packet");
    const auto recovered = parse(QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='invalid'/>") + payload).rtt();
    check(recovered && recovered->sequence == 7, "Invalid RTT prevented parsing a subsequent valid packet");
    check(!parse(QStringLiteral("<rtt xmlns='foreign' seq='1'/>")).rtt(), "Wrong namespace accepted");
    const auto emptyBody = parse(QStringLiteral("<body/>")).body();
    check(emptyBody.isEmpty() && !emptyBody.isNull(), "Explicit empty body was lost");
    Message independent;
    {
        QDomDocument source;
        check(source.setContent(QStringLiteral("<message xmlns='jabber:client'><rtt xmlns='urn:xmpp:rtt:0' event='new' "
                                               "seq='12'><t>owned</t></rtt></message>"),
                                true),
              "Cannot construct ownership fixture");
        auto sourceStanza = Stanza::fromXml(source.documentElement());
        check(independent.fromStanza(sourceStanza), "Cannot parse scoped source stanza");
    }
    check(independent.rtt() && independent.rtt()->actions.at(0).text == U"owned",
          "RTT referenced a destroyed document or stanza");
    check(!independent.toStanza(&endpoint.stream).isNull(), "Cannot serialize after source document destruction");
    auto copy     = message;
    auto supplied = *message.rtt();
    copy.setRtt(supplied.event, supplied.sequence, supplied.actions, supplied.id);
    supplied.actions.at(0).text = U"mutated";
    auto edited                 = *message.rtt();
    edited.sequence             = 99;
    check(message.rtt()->sequence == 7 && message.rtt()->actions.at(0).text == U" ", "Caller mutated Message value");
    copy.clearRtt();
    check(!copy.rtt() && !message.rtt(), "RTT setter changed Iris explicit-sharing semantics");
    check(!message.requiresFullContentEncryption(), "Removed RTT still requires full-content encryption");
    Message generated;
    generated.setRtt(Rtt::Event::New, 42,
                     { { Rtt::Kind::Insert, U"A\U0001f600B", {}, 1 }, { Rtt::Kind::Wait, {}, {}, 200 } }, U"optional");
    check(generated.rtt() && generated.rtt()->sequence == 42 && generated.rtt()->id == U"optional", "Typed API failed");
    const auto edits = parse(QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='9'><t p='0'>a&amp;b</t>"
                                            "<future/><e/><w n='200'/></rtt>")).rtt();
    check(edits && edits->actions.size() == 3 && edits->actions[0].text == U"a&b"
              && edits->actions[1].count == 1 && edits->actions[2].count == 200,
          "RTT action defaults or extension handling regressed");
    check(!parse(QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='9'><w/></rtt>")).rtt(),
          "Wait without interval accepted");
    check(!parse(QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='9'><t><t>nested</t></t></rtt>")).rtt(),
          "Nested action accepted");
    check(!parse(QStringLiteral("<rtt xmlns='urn:xmpp:rtt:0' seq='9' event='future'/>")).rtt(),
          "Unknown event should be ignored");
    generated.setRtt(Rtt::Event::Edit, 43, { { Rtt::Kind::Erase, {}, -1, 1 } });
    check(!generated.rtt(), "Outgoing negative position accepted");
    generated.setRtt(Rtt::Event::New, Rtt::MaxSequence + 1, {});
    check(!generated.rtt(), "Invalid sequence accepted by typed API");
}
