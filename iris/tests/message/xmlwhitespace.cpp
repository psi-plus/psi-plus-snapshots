// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../../src/xmpp/xmpp-core/parser.h"
#include "fixture.h"

#include <QCoreApplication>
#include <QXmlStreamReader>

using namespace MessageTest;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    using XMPP::Parser;

    auto doc = Parser::parseDocument(
        "<?xml version='1.0'?><envelope xmlns='urn:xmpp:sce:1'><content>"
        "<body xmlns='jabber:client'> </body>"
        "<r:rtt xmlns:r='urn:xmpp:rtt:0' xmlns:q='urn:example:q'>"
        "<r:t> </r:t><r:t>\t\n</r:t><r:t xml:space='preserve' q:kind='value'>&#13;&amp;</r:t>"
        "</r:rtt></content></envelope>");
    check(!doc.documentElement().isNull(), "Cannot parse SCE XML");
    const auto body = doc.elementsByTagNameNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
    check(body.size() == 1 && body.at(0).toElement().text() == QLatin1String(" "),
          "Whitespace-only ordinary encrypted message body lost");
    const auto actions = doc.elementsByTagNameNS(QStringLiteral("urn:xmpp:rtt:0"), QStringLiteral("t"));
    check(actions.size() == 3 && actions.at(0).toElement().text() == QLatin1String(" "), "Single space lost");
    check(actions.at(1).toElement().text() == QLatin1String("\t\n"), "Whitespace-only action lost");
    check(actions.at(2).toElement().text() == QLatin1String("\r&"), "Character reference changed");
    check(actions.at(2).toElement().attributeNS(QStringLiteral("urn:example:q"), QStringLiteral("kind"))
              == QLatin1String("value"), "Prefixed attribute changed");
    check(actions.at(0).toElement().prefix() == QLatin1String("r"), "Document parser lost element prefix");

    QXmlStreamReader roundtrip(doc.toByteArray(-1));
    while (!roundtrip.atEnd())
        roundtrip.readNext();
    check(!roundtrip.hasError(), "Document parser produced invalid serialized XML");

    // Existing incremental stream parsing must be unaffected.
    Parser parser;
    parser.appendData("<stream:stream xmlns='jabber:client' xmlns:stream='http://etherx.jabber.org/streams'>"
                      "<message><body> </body><rtt xmlns='urn:xmpp:rtt:0'><t> </t></rtt><empty xmlns=''/></message>");
    check(parser.readNext().type() == Parser::Event::DocumentOpen, "Missing stream root");
    const auto stanza = parser.readNext();
    check(stanza.type() == Parser::Event::Element, "Missing streamed stanza");
    const auto streamedText
        = stanza.element().elementsByTagNameNS(QStringLiteral("urn:xmpp:rtt:0"), QStringLiteral("t"));
    check(streamedText.size() == 1 && streamedText.at(0).toElement().text() == QLatin1String(" ")
              && stanza.element().firstChildElement(QStringLiteral("body")).text() == QLatin1String(" ")
              && stanza.element().firstChildElement(QStringLiteral("empty")).namespaceURI().isEmpty(),
          "Incremental parser changed whitespace or unqualified elements");

    for (const auto &invalid : { QByteArray(), QByteArray("<a>"), QByteArray("<a/><b/>"),
                                QByteArray("<a/>trailing"), QByteArray("<a/><"), QByteArray("outside<a/>"),
                                QByteArray("<!DOCTYPE a [<!ENTITY x 'expanded'>]><a>&x;</a>"),
                                QByteArray("<?restricted test?><a/>"), QByteArray("<a>&undefined;</a>") }) {
        check(Parser::parseDocument(invalid).documentElement().isNull(),
              "Malformed or restricted XML accepted, or partial document retained");
    }
    check(!Parser::parseDocument("<a/> \n").documentElement().isNull(), "Trailing XML whitespace rejected");
    qInfo("PASS: shared parser preserves whitespace in complete and incremental XML documents");
}
