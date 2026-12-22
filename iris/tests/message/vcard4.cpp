/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include "fixture.h"
#include <iris/xmpp_tasks.h>
#include <iris/xmpp_vcard4.h>
#include <iris/xmpp_xmlcommon.h>
#include <QtCrypto>

#include <QCoreApplication>
#include <QDomDocument>

using MessageTest::check;

static void checkLegacyEdits()
{
    using XMPP::JT_VCard;
    using Card = XMPP::VCard;
    QList<QDomElement> sent;
    MessageTest::Endpoint endpoint;
    auto *root = endpoint.client.rootTask();
    QObject::connect(&endpoint.client, &XMPP::Client::stanzaElementOutgoing, [&](QDomElement &iq) {
        if (iq.firstChildElement().tagName() == QStringLiteral("vCard"))
            sent.append(iq.cloneNode(true).toElement());
    });
    const auto reply = [&](const QString &id, const QString &body, const QString &type = QStringLiteral("result")) {
        QDomDocument doc;
        check(XMLHelper::parseDocument(doc, QStringLiteral("<iq xmlns='jabber:client' id='%1' type='%2'>%3</iq>")
                                                .arg(id, type, body), true), "Invalid IQ fixture");
        return endpoint.client.doc()->importNode(doc.documentElement(), true).toElement();
    };
    const auto original = QStringLiteral("<vCard xmlns='vcard-temp'><FN>Alice</FN><PHOTO><BINVAL>b2xk</BINVAL></PHOTO>"
                                         "<EMAIL><USERID>a@example.test</USERID></EMAIL><EMAIL><USERID>b@example.test</USERID></EMAIL>"
                                         "<PHOTO xmlns='urn:example:other' keep='true'/></vCard>");
    const auto replace = [](const QDomElement &card) { return Card::withPhoto(card, QByteArray("new")); };

    JT_VCard edit(root);
    edit.edit(replace);
    edit.go();
    check(sent.size() == 1 && sent.last().attribute("type") == "get", "Missing initial GET");
    const auto result = reply(edit.id(), original);
    check(edit.take(result) && sent.size() == 2 && !edit.success(), "Edit did not wait for SET");
    const auto write = sent.last();
    const auto writeId = write.attribute("id");
    check(write.attribute("type") == "set" && !writeId.isEmpty() && writeId != edit.id(), "Wrong SET id");
    check(!edit.take(result), "Replayed GET acknowledged SET");
    check(edit.take(reply(writeId, {})) && edit.success(), "SET failed");
    check(edit.vcard().photo() == "new" && edit.vcard().fullName() == "Alice", "Wrong parsed card after SET");
    check(edit.vcardXml().elementsByTagNameNS("urn:example:other", "PHOTO").at(0).toElement().attribute("keep") == "true",
          "Lost extension during photo update");
    check(write.firstChildElement().elementsByTagNameNS("vcard-temp", "EMAIL").size() == 2,
          "Lost a repeated field during photo update");
    check(Card::fromXml(result.firstChildElement()).photo() == "old", "Modified original or read foreign PHOTO");
    auto fields = Card::makeEmpty();
    fields.setFullName("Bob");
    const auto profile = Card::withProfile(edit.vcardXml(), fields.toXml(edit.doc()));
    check(Card::fromXml(profile).photo() == "new" && Card::fromXml(profile).fullName() == "Bob",
          "Profile edit failed to preserve PHOTO");
    const auto removed = Card::withPhoto(edit.vcardXml(), {});
    check(Card::photoOf(removed).isNull() && !removed.elementsByTagNameNS("urn:example:other", "PHOTO").at(0).isNull(),
          "Removing PHOTO lost a foreign extension");
    const auto external = reply({}, "<vCard xmlns='vcard-temp'><PHOTO><EXTVAL>https://example.test/p.png</EXTVAL>"
                                    "</PHOTO></vCard>").firstChildElement();
    check(Card::fromXml(Card::withProfile(external, fields.toXml(edit.doc()))).photoURI() == "https://example.test/p.png",
          "Profile edit lost an external PHOTO");

    JT_VCard clear(root);
    clear.edit([](const QDomElement &card) { return Card::withPhoto(card, {}); });
    clear.go();
    const auto beforeClear = sent.size();
    check(clear.take(reply(clear.id(), "<vCard xmlns='vcard-temp'/>")) && clear.success() && sent.size() == beforeClear,
          "Clearing an absent photo should not write a card");

    JT_VCard create(root);
    create.edit(replace);
    create.go();
    const auto missing = QStringLiteral("<error type='cancel'><item-not-found xmlns='urn:ietf:params:xml:ns:xmpp-stanzas'/></error>");
    check(create.take(reply(create.id(), missing, "error")) && sent.last().attribute("type") == "set",
          "First publication failed");
    check(create.take(reply(sent.last().attribute("id"), missing, "error")) && !create.success(),
          "SET error was mistaken for a missing card");

    const auto rejected = [&](const QString &body, const QString &type, bool current = true) {
        JT_VCard failed(root);
        failed.edit(replace, [current] { return current; });
        bool finished = false;
        QObject::connect(&failed, &XMPP::Task::finished, [&] { finished = true; });
        failed.go();
        const auto before = sent.size();
        check(failed.take(reply(failed.id(), body, type)) && finished && !failed.success() && sent.size() == before,
              "Stale or failed GET triggered a write");
    };
    rejected(original, "result", false);
    rejected("<error type='auth'><forbidden xmlns='urn:ietf:params:xml:ns:xmpp-stanzas'/></error>", "error");
    rejected("<vCard/>", "result");
    rejected("<vCard xmlns='vcard-temp'/><vCard xmlns='vcard-temp'/>", "result");
    rejected({}, "result");

    JT_VCard get(root);
    get.get({});
    get.go();
    check(get.take(reply(get.id(), "<VCARD><FN>Legacy</FN></VCARD>")) && get.success()
              && get.vcard().fullName() == "Legacy" && !get.vcardXml().isNull(), "Legacy GET regressed");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    checkLegacyEdits();

    auto legacy = XMPP::VCard::makeEmpty();
    legacy.setPhoto(QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8A"
                                           "AQUBAScY42YAAAAASUVORK5CYII="));
    XMPP::VCard4::VCard converted;
    converted.fromVCardTemp(legacy);
    check(!converted.photo().isEmpty() && converted.photo().first().data.mediaType == "image/png"
              && QByteArray(converted.photo()) == legacy.photo(), "Legacy PNG lost its media type or data");

    XMPP::VCard4::VCard card;
    card.setFullName(QStringLiteral("Example"));
    card.setLanguages(QStringLiteral("en-US"));

    QDomDocument document;
    const auto   element  = card.toXmlElement(document);
    const auto   language = element.firstChildElement(QStringLiteral("lang"));
    check(!language.isNull(), "Language entry was not serialized");
    check(language.firstChildElement(QStringLiteral("language-tag")).text() == QStringLiteral("en-US"),
          "RFC 6351 language-tag was not serialized");
    check(language.firstChildElement(QStringLiteral("text")).isNull(),
          "Language was incorrectly serialized with a text element");

    const auto fn = element.firstChildElement(QStringLiteral("fn"));
    check(fn.firstChildElement(QStringLiteral("text")).text() == QStringLiteral("Example"),
          "Regular text fields changed during language-tag fix");

    const XMPP::VCard4::VCard restored(element);
    check(restored.languages().size() == 1 && restored.languages().first().data == QStringLiteral("en-US"),
          "Language did not survive vCard4 serialization round trip");
    check(restored.fullName().size() == 1 && restored.fullName().first().data == QStringLiteral("Example"),
          "Full name did not survive vCard4 serialization round trip");
    return 0;
}
