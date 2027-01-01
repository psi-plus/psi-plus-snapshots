// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../../src/xmpp/xmpp-im/xmpp_pqomemo_payload_p.h"
#include "../omemo/fixture.h"
#include <iris/xmpp_pqomemo.h>

static QDomElement message(const Jid &from, const Jid &to)
{
    QDomDocument doc;
    auto         root = doc.createElementNS("jabber:client", "message");
    doc.appendChild(root);
    root.setAttribute("from", from.full());
    root.setAttribute("to", to.full());
    root.setAttribute("type", "chat");
    auto body = doc.createElementNS("jabber:client", "body");
    body.appendChild(doc.createTextNode("hidden message"));
    root.appendChild(body);
    auto replace = doc.createElementNS("urn:xmpp:message-correct:0", "replace");
    replace.setAttribute("id", "private-id");
    root.appendChild(replace);
    return root;
}
static QDomElement serialized(const QDomElement &e)
{
    QDomDocument doc;
    doc.appendChild(doc.importNode(e, true));
    auto wire = doc.toByteArray(-1);
    check(!wire.contains("hidden message") && !wire.contains("private-id"), "plaintext metadata leak");
    QDomDocument parsed;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    check(bool(parsed.setContent(wire, QDomDocument::ParseOption::UseNamespaceProcessing)), "wire XML");
#else
    check(parsed.setContent(wire, true), "wire XML");
#endif
    return parsed.documentElement();
}
static void vectors()
{
    using namespace XMPP::PqPayload;
    const auto       aad = binding("alice@example.com", "bob@example.com", 42);
    const QByteArray mk(32, 7);
    check(commitment(mk, aad).toHex()
              == "e04e685382db88563a43d2a5d55218bf917b5b57989b377636d88cf7f479bfc5"
                 "31b5a1a87a4eeef2909d8510a27f0b83e9f183361686ad5a3b00194794bde224",
          "5.5.2 commitment");
    check(derive(mk, aad, "monocles:omemo2:payload:v3", 44).toHex()
              == "91d133b399016d8ed75e9e585ecdcd7ffb1c95b9b364e188784ccbab610d97e7058b5c01dd3d1eac0e564269",
          "5.5.2 key and IV");
    QDomDocument doc;
    auto         ns     = PqOmemoEncryption::namespaceUri();
    auto         bundle = doc.createElementNS(ns, "bundle");
    doc.appendChild(bundle);
    auto append = [&](QString tag, QByteArray value) {
        auto k = doc.createElementNS(ns, tag);
        k.appendChild(doc.createTextNode(QString::fromLatin1(value.toBase64())));
        bundle.appendChild(k);
    };
    append("ik", QByteArray(32, 0x11));
    append("pq-ik", QByteArray(2592, 0x22));
    check(PqOmemoEncryption::fingerprint(bundle).toHex()
              == "6b6ea370b7cbc0078f992487b235ab384a7f272b232e508a2d27da9b42f1def7"
                 "f2def0daffbdfd91a33065c1e383473a1eacce6e5709833d286c5e399e19c77a",
          "4.9.3 hybrid fingerprint");
}
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    vectors();
    Endpoint   alice("alice"), bob("bob");
    QByteArray sa, sb;
    bool       fail = false;
    auto       save = [&](const QByteArray &v) {
        if (fail)
            return false;
        sb = v;
        return true;
    };
    PqOmemoEncryption a(alice.jid, alice.trust, [&](const QByteArray &v) {
        sa = v;
        return true;
    });
    PqOmemoEncryption b(bob.jid, bob.trust, save);
    check(a.setup({}) && b.setup({}), "create devices");
    check(a.name() == QStringLiteral("PQ-OMEMO"), "PQ display name");
    auto am = alice.client.encryptionManager(), bm = bob.client.encryptionManager();
    check(am->registerMethod(&a) && bm->registerMethod(&b), "registration");
    check(wait(a.publish(&alice.client), alice, bob)->success(), "Alice PEP publication");
    check(wait(b.publish(&bob.client), alice, bob)->success(), "Bob PEP publication");
    check(!pep.value(alice.jid.bare()).contains(OmemoEncryption::devicesNode()), "classical node touched");
    check(!a.setBundles(bob.jid, { { b.deviceId(), b.bundle() } }), "untrusted key");
    auto trust = [](Endpoint &e, const Jid &peer, const PqOmemoEncryption &m) {
        check(e.trust.setTrustLevel(m.id(), peer, m.fingerprint(), EncryptionTrustLevel::Authenticated), "trust");
    };
    trust(alice, bob.jid, b);
    trust(bob, alice.jid, a);
    auto bad = b.bundle();
    auto kem = bad.firstChildElement("kem-prekeys");
    kem.removeChild(kem.firstChildElement());
    check(!a.setBundles(bob.jid, { { b.deviceId(), bad } }), "tampered KEM list");
    check(wait(a.refresh(&alice.client, bob.jid), alice, bob)->success(), "Alice PEP discovery");
    const auto original = sb;
    fail                = true;
    check(wait(b.refresh(&bob.client, alice.jid), alice, bob)->error() == EncryptionJob::Error::StorageError
              && sb == original,
          "PEP storage failure");
    fail = false;
    check(wait(b.refresh(&bob.client, alice.jid), alice, bob)->success(), "Bob PEP discovery retry");
    auto caps = EncryptionMethod::XmppStanza | EncryptionMethod::FullContent;
    auto tx = am->startSession(a.id(), caps, {}), rx = bm->startSession(b.id(), caps, {});
    check(tx && rx, "session");
    const auto sender = alice.jid.withResource("desktop"), recipient = bob.jid.withResource("phone");
    auto       sent = tx->encrypt(message(sender, recipient));
    check(sent->success(), "encrypt");
    auto xml = serialized(sent->stanza());
    check(bm->methodForStanza(xml) == &b, "dispatch");
    auto before = sb;
    for (const QString name : { "commit", "payload", "pq-sig", "ik-sig" }) {
        auto altered = xml.cloneNode(true).toElement();
        auto text    = altered.elementsByTagNameNS(b.id(), name).at(0).firstChild();
        auto value   = text.nodeValue();
        check(!value.isEmpty(), "missing field");
        value[0] = value[0] == 'A' ? 'B' : 'A';
        text.setNodeValue(value);
        check(!rx->decrypt(altered)->success() && sb == before, "tamper advanced state");
    }
    auto other = xml.cloneNode(true).toElement();
    other.elementsByTagNameNS(b.id(), "keys").at(0).toElement().setAttribute("jid", "mallory@example.test");
    check(!rx->decrypt(other)->success() && sb == before, "wrong key owner");
    fail = true;
    check(rx->decrypt(xml)->error() == EncryptionJob::Error::StorageError && sb == before, "storage rollback");
    fail          = false;
    auto received = rx->decrypt(xml);
    check(received->success(), "decrypt");
    check(received->stanza().attribute("from") == sender.full()
              && received->stanza().attribute("to") == recipient.full(),
          "resource routing");
    check(received->metadata().fullContentAuthenticated
              && received->stanza().firstChildElement("body").text() == "hidden message"
              && received->stanza().firstChildElement("replace").attribute("id") == "private-id",
          "SCE restore");
    check(received->metadata().details.value("bundleChanged").toBool(), "replenish prekeys");
    check(wait(b.publish(&bob.client), alice, bob)->success(), "publish replenished bundle");
    check(!rx->decrypt(xml)->success(), "replay");
    bm->unregisterMethod(&b);
    PqOmemoEncryption restored(bob.jid, bob.trust, save);
    check(restored.setup(sb) && bm->registerMethod(&restored), "restart");
    rx = bm->startSession(b.id(), caps, {});
    check(!rx->decrypt(xml)->success(), "replay after restart");
    auto reply = rx->encrypt(message(bob.jid, alice.jid));
    check(reply->success(), "reply");
    auto wire = serialized(reply->stanza());
    check(wire.elementsByTagNameNS(b.id(), "pq-auth").isEmpty(), "unexpected prekey");
    check(tx->decrypt(wire)->success(), "ratchet reply");
    QByteArray        sc;
    PqOmemoEncryption second(bob.jid, bob.trust, [&](const QByteArray &v) {
        sc = v;
        return true;
    });
    check(second.setup({}) && wait(second.publish(&bob.client), alice, bob)->success(), "publish second device");
    check(!wait(a.refresh(&alice.client, bob.jid), alice, bob)->success(), "unapproved device accepted");
    check(!tx->encrypt(message(alice.jid, bob.jid))->success(), "partial delivery");
    trust(alice, bob.jid, second);
    check(wait(a.refresh(&alice.client, bob.jid), alice, bob)->success(), "approve second device");
    check(second.setBundles(alice.jid, { { a.deviceId(), a.bundle() } }), "second device sender pin");
    EncryptionManager manager;
    check(manager.registerMethod(&second), "second device registration");
    auto rx2   = manager.startSession(second.id(), caps, {});
    auto multi = tx->encrypt(message(alice.jid, bob.jid));
    check(multi->success(), "multi-device encrypt");
    auto both = serialized(multi->stanza());
    check(both.elementsByTagNameNS(b.id(), "key").size() == 2, "missing recipient");
    check(rx->decrypt(both)->success() && rx2->decrypt(both)->success(), "mixed prekey and ratchet recipients");
    alice.trust.setTrustLevel(b.id(), bob.jid, b.fingerprint(), EncryptionTrustLevel::Distrusted);
    check(!tx->encrypt(message(alice.jid, bob.jid))->success(), "revoked pin");
    return 0;
}
