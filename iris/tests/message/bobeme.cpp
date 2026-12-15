// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fixture.h"
#include <iris/xmpp_bitsofbinary.h>
#include <iris/xmpp_tasks.h>
#include <QtCrypto>
#include <QCoreApplication>
#include <QDomDocument>

using namespace XMPP;
using namespace MessageTest;

class Cache final : public BoBCache {
public:
    Cache() : BoBCache(nullptr) {}
    BoBData stored;
    int writes = 0;
    void put(const BoBData &data) override { stored = data; ++writes; }
    BoBData get(const Hash &hash) override { return stored.hash() == hash ? stored : BoBData(); }
};

class EmeProbe final : public Task {
public:
    using Task::Task;
    using Task::encryptionProtocol;
};

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    Cache cache;
    Endpoint endpoint;
    auto *manager = endpoint.client.bobManager();
    manager->setCache(&cache);
    const QByteArray payload("iris-bob-regression");
    const auto original = manager->append(payload, QStringLiteral("image/png"), 60);
    check(original.cid().startsWith(QStringLiteral("sha1+")), "Nonstandard SHA-1 CID");
    const auto alias = QStringLiteral("sha-1+") + original.cid().mid(5);
    check(BoBData::cidToHash(alias) == original.hash(), "Legacy CID alias rejected");
    check(manager->bobData(alias).data() == payload, "Alias did not resolve to verified data");
    QDomDocument doc;
    auto element = original.toXml(&doc);
    check(BoBData(element).data() == payload, "Valid BoB payload lost");
    element.firstChild().setNodeValue(QString::fromLatin1(QByteArray("different").toBase64()));
    check(BoBData(element).isNull(), "Digest mismatch accepted");
    BoBData invalid = original;
    invalid.setData("different");
    manager->append(invalid);
    check(cache.writes == 1 && cache.stored.data() == payload, "Invalid payload reached cache");
    cache.stored = invalid;
    check(manager->bobData(original.cid()).isNull(), "Stale invalid cache entry returned");
    cache.stored = {};
    auto verifyResponse = [&](bool valid) {
        JT_BitsOfBinary task(endpoint.client.rootTask());
        const Jid peer(QStringLiteral("bob@example.test/phone"));
        task.get(peer, original.cid());
        auto iq = doc.createElement(QStringLiteral("iq"));
        iq.setAttribute(QStringLiteral("type"), QStringLiteral("result"));
        iq.setAttribute(QStringLiteral("from"), peer.full());
        iq.setAttribute(QStringLiteral("id"), task.id());
        if (valid)
            iq.appendChild(original.toXml(&doc));
        check(task.take(iq), "BoB response was not consumed");
        check(task.success() == valid, "BoB task reported wrong result");
    };
    verifyResponse(false);
    verifyResponse(true);
    EmeProbe eme(endpoint.client.rootTask());
    auto message = doc.createElement(QStringLiteral("message"));
    auto marker = doc.createElementNS(QStringLiteral("urn:xmpp:eme:0"), QStringLiteral("encryption"));
    message.appendChild(marker);
    marker.setAttribute(QStringLiteral("namespace"), QStringLiteral("urn:xmpp:omemo:2"));
    check(eme.encryptionProtocol(message) == QStringLiteral("OMEMO"), "OMEMO 2 EME lost");
    marker.setAttribute(QStringLiteral("namespace"), QStringLiteral("urn:xmpp:omemo:1"));
    check(eme.encryptionProtocol(message) == QStringLiteral("OMEMO"), "OMEMO 1 EME lost");
    marker.setAttribute(QStringLiteral("namespace"), QStringLiteral("urn:iris:test:other"));
    marker.setAttribute(QStringLiteral("name"), QStringLiteral("Example"));
    check(eme.encryptionProtocol(message) == QStringLiteral("Example"), "EME optional name ignored");
    return 0;
}
