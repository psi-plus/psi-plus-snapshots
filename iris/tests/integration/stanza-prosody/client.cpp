// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../prosody-common/xmppendpoint.h"

#include <iris/jingle-ft.h>
#include <iris/jingle-session.h>
#include <iris/xmpp_discoitem.h>
#include <iris/xmpp_message.h>
#include <iris/xmpp_tasks.h>
#include <iris/xmpp_caps.h>

#include <QtCrypto>
#include <QCoreApplication>
#include <QDomDocument>
#include <QEventLoop>
#include <QPointer>
#include <QTimer>
#include <QXmlStreamReader>

using namespace XMPP;
using IrisTest::XmppEndpoint;

bool smReconnect(Client *receiver, const Jid &jid, const QString &password);

namespace {

constexpr auto XmlNs = "http://www.w3.org/XML/1998/namespace";
constexpr auto DiscoNs = "http://jabber.org/protocol/disco#info";

// Wait on the real event loop with a finite deadline. No sleeps or synthetic
// stanza injection; each case can use the same authenticated endpoints.
bool waitFor(const std::function<bool()> &done, int timeoutMs = 5000)
{
    if (done())
        return true;
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(10);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
        if (done())
            loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    poll.start();
    loop.exec();
    return done();
}

bool check(bool condition, const char *reason)
{
    if (!condition)
        qCritical().noquote() << reason;
    return condition;
}

// Compare the parsed wire infoset independently of the typed Message/Disco
// codecs. Equivalent prefix choices and inherited default namespaces are fine.
QDomDocument parseWire(const QString &xml)
{
    // xmlIncoming is an XML stream fragment, not a standalone document.
    // Stream::xmlToString intentionally omits the inherited jabber:client
    // namespace. Restore only the stream context; explicit namespaces in
    // the fragment (including xmlns="") must still be respected.
    const auto framed = QStringLiteral("<stream xmlns='jabber:client' "
                                       "xmlns:stream='http://etherx.jabber.org/streams'>")
        + xml + QStringLiteral("</stream>");
    QDomDocument doc;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (!doc.setContent(framed, QDomDocument::ParseOption::UseNamespaceProcessing))
#else
    if (!doc.setContent(framed, true))
#endif
        return {};
    return doc;
}

bool messageNamespaces(Client *sender, Client *receiver)
{
    QObject scope;
    const auto id = QStringLiteral("iris-protocol-message-1");
    Message received;
    bool seen = false;
    bool wireNamespaces = false;
    QObject::connect(receiver, &Client::xmlIncoming, &scope, [&](const QString &xml) {
        const auto doc = parseWire(xml);
        const auto root = doc.documentElement().firstChildElement();
        if (root.localName() != QLatin1String("message") || root.attribute(QStringLiteral("id")) != id)
            return;
        auto has = [&](const char *ns, const char *name) {
            return root.elementsByTagNameNS(QLatin1String(ns), QLatin1String(name)).size() == 1;
        };
        const auto bodies = root.elementsByTagNameNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        bool localized = false;
        for (int i = 0; i < bodies.size(); ++i) {
            const auto body = bodies.at(i).toElement();
            if (body.attributeNS(QLatin1String(XmlNs), QStringLiteral("lang")) == QLatin1String("fr")
                && body.text() == QLatin1String("Bonjour"))
                localized = true;
        }
        const bool origin = has("urn:xmpp:sid:0", "origin-id");
        const bool active = has("http://jabber.org/protocol/chatstates", "active");
        const bool receipt = has("urn:xmpp:receipts", "request");
        const bool hint = has("urn:xmpp:hints", "no-copy");
        const bool valid = root.namespaceURI() == QLatin1String("jabber:client")
            && localized && origin && active && receipt && hint;
        wireNamespaces = wireNamespaces || valid;
        if (!valid) {
            qWarning() << "Message namespace diagnostics: root" << root.namespaceURI()
                       << "localized" << localized << "origin" << origin << "active" << active
                       << "receipt" << receipt << "hint" << hint;
            qWarning().noquote() << xml;
        }
    });
    QObject::connect(receiver, &Client::messageReceived, &scope, [&](const Message &message) {
        if (message.id() == id && message.from() == sender->jid()) {
            received = message;
            seen = true;
        }
    });

    Message message(receiver->jid());
    message.setType(Message::Type::Chat);
    message.setId(id);
    message.setBody(QStringLiteral("Namespace round trip"));
    message.setBody(QStringLiteral("Bonjour"), QStringLiteral("fr"));
    message.setOriginId(QStringLiteral("iris-protocol-origin-1"));
    message.setChatState(StateActive);
    message.setMessageReceipt(ReceiptRequest);
    message.setProcessingHints(Message::NoCopy);
    sender->sendMessage(message);

    return check(waitFor([&]() { return seen; }), "Message not delivered")
        && check(wireNamespaces, "Message extension namespace or xml:lang changed on wire")
        && check(received.body() == QStringLiteral("Namespace round trip"), "Default message body changed")
        && check(received.body(QStringLiteral("fr")) == QStringLiteral("Bonjour"), "Localized body changed")
        && check(received.originId() == message.originId(), "Origin ID changed")
        && check(received.chatState() == StateActive, "Chat state missing")
        && check(received.messageReceipt() == ReceiptRequest, "Receipt request missing")
        && check(received.processingHints().testFlag(Message::NoCopy), "Processing hint missing");
}

// Use the streaming XML reader as an independent check of the attribute
// spelling/namespace, without QDom's local-name lookup rules.
struct IdentityLanguage {
    QString standard;
    QString legacy;
    bool found = false;
};

IdentityLanguage readIdentityLanguage(const QString &xml)
{
    QXmlStreamReader reader(QStringLiteral("<stream xmlns='jabber:client'>") + xml
                            + QStringLiteral("</stream>"));
    while (!reader.atEnd()) {
        if (reader.readNext() != QXmlStreamReader::StartElement
            || reader.name() != QLatin1String("identity") || reader.namespaceUri() != QLatin1String(DiscoNs))
            continue;
        IdentityLanguage result;
        result.found = true;
        result.standard = reader.attributes().value(QLatin1String(XmlNs), QStringLiteral("lang")).toString();
        result.legacy = reader.attributes().value(QStringLiteral("lang")).toString();
        return result;
    }
    return {};
}

bool discoLanguageRead()
{
    bool ok = true;
    for (const auto &attribute : { QStringLiteral("xml:lang='fr'"), QStringLiteral("lang='fr'") }) {
        const auto xml = QStringLiteral("<query xmlns='http://jabber.org/protocol/disco#info'>"
                                        "<identity category='client' type='pc' name='Iris' ")
            + attribute + QStringLiteral("/></query>");
        const auto doc = parseWire(xml);
        const auto item = DiscoItem::fromDiscoInfoResult(doc.documentElement().firstChildElement());
        const auto independent = readIdentityLanguage(xml);
        const auto expected = DiscoItem::Identity(QStringLiteral("client"), QStringLiteral("pc"),
                                                   QStringLiteral("fr"), QStringLiteral("Iris"));
        const bool parsed = item.identities().size() == 1 && item.identities().first() == expected;
        const bool standard = attribute.startsWith(QLatin1String("xml:"));
        const bool control = independent.found
            && (standard ? independent.standard == expected.lang && independent.legacy.isEmpty()
                         : independent.legacy == expected.lang && independent.standard.isEmpty());
        qInfo().noquote() << "DISCO_LANGUAGE_CONTROL" << attribute << "independent=" << control
                          << "iris=" << parsed;
        ok = check(control, "Independent XML reader failed known input") && ok;
        ok = check(parsed, "Iris did not preserve the incoming identity language") && ok;
    }
    return ok;
}

bool discoCaps(Client *requester, Client *responder)
{
    QObject scope;
    const bool readControl = discoLanguageRead();
    const auto identity = DiscoItem::Identity(QStringLiteral("client"), QStringLiteral("pc"),
                                              QStringLiteral("fr"), QStringLiteral("Iris protocol test"));
    responder->setIdentity(identity);
    const auto caps = responder->caps();
    if (!check(caps.isValid() && caps.hashAlgorithm().has_value(), "Responder caps not available"))
        return false;

    const auto node = caps.flatten();
    bool wireIdentity = false;
    IdentityLanguage outgoingLanguage;
    IdentityLanguage incomingLanguage;
    auto observeLanguage = [&](const QString &xml, IdentityLanguage &language, const char *direction) {
        const auto doc = parseWire(xml);
        const auto iq = doc.documentElement().firstChildElement();
        const auto query = iq.firstChildElement(QStringLiteral("query"));
        if (iq.localName() != QLatin1String("iq") || iq.attribute(QStringLiteral("type")) != QLatin1String("result")
            || query.namespaceURI() != QLatin1String(DiscoNs) || query.attribute(QStringLiteral("node")) != node)
            return;
        const auto result = readIdentityLanguage(xml);
        if (result.found) {
            language = result;
            qInfo().noquote() << "DISCO_LANGUAGE_WIRE" << direction << "xml:lang=" << result.standard
                              << "lang=" << result.legacy;
            qInfo().noquote() << xml;
        }
    };
    QObject::connect(responder, &Client::xmlOutgoing, &scope, [&](const QString &xml) {
        observeLanguage(xml, outgoingLanguage, "outgoing");
    });
    QObject::connect(requester, &Client::xmlIncoming, &scope, [&](const QString &xml) {
        const auto doc = parseWire(xml);
        const auto iq = doc.documentElement().firstChildElement();
        const auto query = iq.firstChildElement(QStringLiteral("query"));
        if (iq.localName() != QLatin1String("iq") || iq.attribute(QStringLiteral("type")) != QLatin1String("result")
            || query.namespaceURI() != QLatin1String(DiscoNs) || query.attribute(QStringLiteral("node")) != node)
            return;
        observeLanguage(xml, incomingLanguage, "incoming");
        const auto element = query.firstChildElement(QStringLiteral("identity"));
        if (element.namespaceURI() == QLatin1String(DiscoNs)
            && element.attribute(QStringLiteral("name")) == identity.name
            && element.attribute(QStringLiteral("category")) == identity.category
            && element.attribute(QStringLiteral("type")) == identity.type)
            wireIdentity = true;
        else
            qWarning().noquote() << "Unexpected disco identity XML:" << xml;
    });

    bool completed = false;
    bool success = false;
    DiscoItem item;
    auto *task = new JT_DiscoInfo(requester->rootTask());
    task->setAllowCache(false);
    task->get(responder->jid(), node);
    QObject::connect(task, &Task::finished, &scope, [&]() {
        completed = true;
        success = task->success();
        if (success)
            item = task->item();
    });
    task->go(true);

    const bool finished = waitFor([&]() { return completed; });
    const bool typedIdentity = item.identities().size() == 1 && item.identities().first() == identity;
    const auto computedHash = success ? item.capsHash(*caps.hashAlgorithm()) : QString();
    qInfo().noquote() << "DISCO_LANGUAGE_RESULT typedIdentity=" << typedIdentity
                      << "expectedHash=" << caps.version() << "receivedHash=" << computedHash;

    // Require the standard wire spelling as well as the functional round trip.
    const bool standardWire = outgoingLanguage.standard == identity.lang
        && incomingLanguage.standard == identity.lang
        && outgoingLanguage.legacy.isEmpty() && incomingLanguage.legacy.isEmpty();
    qInfo() << "DISCO_LANGUAGE_STANDARD_WIRE=" << standardWire;

    if (!finished || !success || computedHash != caps.version())
        return false;
    // Seed the verified cache, then request a different (nonexistent) node.
    // The request must reach the peer rather than return the cached identity.
    requester->capsManager()->setEnabled(true);
    requester->capsManager()->observeCaps(responder->jid(), caps);
    requester->capsManager()->updateDisco(responder->jid(), item);
    if (!check(!requester->capsManager()->disco(responder->jid()).features().isEmpty(), "Caps cache not seeded"))
        return false;
    bool missingCompleted = false;
    bool missingSuccess = false;
    auto *missing = new JT_DiscoInfo(requester->rootTask());
    missing->get(responder->jid(), QStringLiteral("urn:iris:test:missing-node"));
    QObject::connect(missing, &Task::finished, &scope, [&]() {
        missingSuccess = missing->success();
        missingCompleted = true;
    });
    missing->go(true);
    if (!check(waitFor([&]() { return missingCompleted; }) && !missingSuccess,
               "Explicit unknown disco node was served from another node cache"))
        return false;

    return check(finished, "Disco request timed out")
        && check(success, "Disco request failed")
        && check(standardWire, "Disco identity did not use xml:lang")
        && check(wireIdentity && outgoingLanguage.found && incomingLanguage.found,
                 "Disco identity namespace or attributes changed or capture missing")
        && check(typedIdentity, "Disco identity changed")
        && check(computedHash == caps.version(), "Disco caps hash differs from advertised hash")
        && readControl;
}

namespace J = XMPP::Jingle;

// Inspect both deliveries after server routing. Keep IBB deterministic and
// stop after signaling, before supplying any file bytes.
bool jingleHandshake(Client *alice, Client *bob, const Jid &aliceAddress, const Jid &bobAddress, bool muc)
{
    QObject scope;
    bool offer = false, answer = false, activated = false, ended = false;
    auto observe = [&](Client *receiver, const Jid &from, const QString &action, const QString &attr, bool &seen) {
        QObject::connect(receiver, &Client::xmlIncoming, &scope, [&, from, action, attr](const QString &xml) {
            const auto iq = parseWire(xml).documentElement().firstChildElement();
            const auto jingle = iq.firstChildElement("jingle");
            if (iq.attribute("type") != "set" || iq.attribute("from") != from.full()
                || jingle.namespaceURI() != "urn:xmpp:jingle:1" || jingle.attribute("action") != action)
                return;
            if (!muc) {
                seen = jingle.attribute(attr) == from.full();
                return;
            }
            // The recipient's real JID belongs in the delivered IQ's outer "to".
            QDomDocument payload;
            payload.appendChild(payload.importNode(jingle, true));
            const auto body = payload.toString();
            seen = !jingle.hasAttribute("initiator") && !jingle.hasAttribute("responder")
                && !body.contains(alice->jid().bare()) && !body.contains(bob->jid().bare());
        });
    };
    observe(bob, aliceAddress, "session-initiate", "initiator", offer);
    observe(alice, bobAddress, "session-accept", "responder", answer);
    QObject::connect(bob->jingleManager(), &J::Manager::incomingSession, &scope, [&](J::Session *incoming) {
        if (incoming->peer() != aliceAddress || incoming->preferredApplication() != J::FileTransfer::NS)
            return;
        QObject::connect(incoming, &J::Session::terminated, &scope, [&] { ended = true; });
        incoming->accept();
    });
    QPointer<J::Session> session = alice->jingleManager()->newSession(bobAddress);
    if (!session)
        return false;
    auto *ft = static_cast<J::FileTransfer::Application *>(
        session->newContent(J::FileTransfer::NS, J::Origin::Responder));
    if (!check(ft != nullptr, "Cannot create file request"))
        return false;
    J::FileTransfer::File file;
    file.setName(QStringLiteral("privacy.bin"));
    file.setSize(4);
    file.addHash(Hash(Hash::Sha256, QCryptographicHash::hash("test", QCryptographicHash::Sha256)));
    ft->setFile(file);
    if (!check(ft->setTransport(session->newOutgoingTransport(QStringLiteral("urn:xmpp:jingle:transports:ibb:1"))),
               "Cannot bind IBB"))
        return false;
    session->addContent(ft);
    QObject::connect(session, &J::Session::activated, &scope, [&] { activated = true; });
    session->initiate();
    if (!check(waitFor([&] { return activated || !session; }) && activated && session, "Jingle handshake failed"))
        return false;
    session->terminate(J::Reason::Cancel);
    return check(waitFor([&] { return ended; }), "Responder did not receive termination")
        && check(offer, "Unexpected session-initiate identity or route")
        && check(answer, "Unexpected session-accept identity or route");
}

bool mucHandshake(Client *alice, Client *bob, bool anonymous)
{
    const QString host = QStringLiteral("conference.localhost");
    const QString room = anonymous ? QStringLiteral("private-jids") : QStringLiteral("public-jids");
    const QString bare = room + "@" + host;
    const Jid owner(bare + "/owner"), guest(bare + "/guest");
    QObject scope;
    bool created = false, configured = false, joined = false, sawOwner = false, disclosed = false;
    QObject::connect(alice, &Client::groupChatJoined, &scope, [&](const Jid &jid) { created = jid == owner; });
    if (!alice->groupChatJoin(host, room, "owner") || !check(waitFor([&] { return created; }), "Room creation failed"))
        return false;
    QObject::connect(alice, &Client::xmlIncoming, &scope, [&](const QString &xml) {
        const auto iq = parseWire(xml).documentElement().firstChildElement();
        if (iq.attribute("id") == room && iq.attribute("type") == "result")
            configured = true;
    });
    alice->send(QStringLiteral(
        "<iq type='set' to='%1' id='%2'><query xmlns='http://jabber.org/protocol/muc#owner'>"
        "<x xmlns='jabber:x:data' type='submit'><field var='FORM_TYPE' type='hidden'>"
        "<value>http://jabber.org/protocol/muc#roomconfig</value></field>"
        "<field var='muc#roomconfig_whois'><value>%3</value></field></x></query></iq>")
        .arg(bare, room, anonymous ? QStringLiteral("moderators") : QStringLiteral("anyone")));
    if (!check(waitFor([&] { return configured; }), "Room configuration failed"))
        return false;
    QObject::connect(bob, &Client::groupChatPresence, &scope, [&](const Jid &jid, const Status &status) {
        if (jid == owner && status.isAvailable() && status.hasMUCItem()) {
            sawOwner = true;
            disclosed = !status.mucItem().jid().isEmpty();
        }
        if (jid == guest && status.isAvailable())
            joined = true;
    });
    if (!bob->groupChatJoin(host, room, "guest")
        || !check(waitFor([&] { return sawOwner && joined; }), "Missing room presence")
        || !check(disclosed == !anonymous, "Unexpected room JID visibility"))
        return false;
    const bool ok = jingleHandshake(alice, bob, owner, guest, true)
        && jingleHandshake(bob, alice, guest, owner, true);
    bob->groupChatLeave(host, room);
    alice->groupChatLeave(host, room);
    return ok;
}

struct Case {
    const char *name;
    bool (*run)(Client *, Client *);
};

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    if (argc != 7) {
        qCritical() << "Usage:" << argv[0] << "<alice-full-jid> <password> <bob-full-jid> <password> <sm-full-jid> <password>";
        return 2;
    }

    const Jid aliceJid(QString::fromLocal8Bit(argv[1]));
    const Jid bobJid(QString::fromLocal8Bit(argv[3]));
    if (!aliceJid.isValid() || !bobJid.isValid() || aliceJid.resource().isEmpty() || bobJid.resource().isEmpty()
        || aliceJid.bare() == bobJid.bare()) {
        qCritical() << "Two distinct accounts with full JIDs are required";
        return 2;
    }

    bool aliceReady = false;
    bool bobReady = false;
    bool failed = false;
    XmppEndpoint alice(aliceJid, QString::fromLocal8Bit(argv[2]), false);
    XmppEndpoint bob(bobJid, QString::fromLocal8Bit(argv[4]), false);
    alice.setCapsNode(QStringLiteral("https://iris-ci.local/protocol"));
    bob.setCapsNode(QStringLiteral("https://iris-ci.local/protocol"));
    auto failure = [&](const QString &message) {
        failed = true;
        qCritical().noquote() << message;
    };
    alice.start([&]() { aliceReady = true; }, failure);
    bob.start([&]() { bobReady = true; }, failure);
    if (!waitFor([&]() { return failed || (aliceReady && bobReady); }, 15000) || failed) {
        qCritical() << "Could not connect both Prosody clients";
        return 1;
    }

    const Jid smJid(QString::fromLocal8Bit(argv[5]));
    if (!smJid.isValid() || smJid.resource().isEmpty() || smJid.bare() == aliceJid.bare()
        || smJid.bare() == bobJid.bare() || !smReconnect(bob.client(), smJid, QString::fromLocal8Bit(argv[6])))
        return 1;

    // Add small independent wire regressions here. Reuse the server and login
    // fixture; a case must use unique IDs and leave no pending callbacks.
    const Case cases[] = {
        { "message-namespaces", messageNamespaces },
        { "disco-caps", discoCaps },
        { "jingle-semi-anonymous", [](Client *a, Client *b) { return mucHandshake(a, b, true); } },
        { "jingle-non-anonymous", [](Client *a, Client *b) { return mucHandshake(a, b, false); } },
        { "jingle-direct", [](Client *a, Client *b) { return jingleHandshake(a, b, a->jid(), b->jid(), false); } },
    };
    for (const auto &test : cases) {
        qInfo().noquote() << "PROTOCOL_CASE=" << test.name;
        if (!test.run(alice.client(), bob.client()) || failed) {
            qCritical().noquote() << "PROTOCOL_FAIL=" << test.name;
            return 1;
        }
        qInfo().noquote() << "PROTOCOL_PASS=" << test.name;
    }
    qInfo() << "LIVE_PROTOCOL_RESULT=success";
    return 0;
}
