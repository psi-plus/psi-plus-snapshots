// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../../src/xmpp/xmpp-core/parser.h"
#include "../message/fixture.h"
#include <QCoreApplication>
#include <QtCrypto>
#include <cstdlib>
#include <iris/jingle-session.h>
#include <iris/jingle.h>
#include <iris/xmpp.h>
#include <iris/xmpp_caps.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_features.h>
#include <iris/xmpp_tasks.h>
#include <iris/xmpp_xmlcommon.h>
#include <QDomDocument>

static void check(bool condition, const char *message)
{
    if (!condition) {
        qCritical("%s", message);
        std::exit(1);
    }
}

static void checkFormType()
{
    using namespace XMPP;
    const auto parse = [](XData &form, const QString &fields) {
        QDomDocument doc;
        check(XMLHelper::parseDocument(doc, QStringLiteral("<x xmlns='jabber:x:data' type='result'>")
                                            + fields + QStringLiteral("</x>")), "Cannot parse data form");
        form.fromXml(doc.documentElement());
    };
    const auto hidden = QStringLiteral("<field var='FORM_TYPE' type='hidden'><value>urn:test:form</value></field>");
    const auto ordinary = QStringLiteral("<field var='name'><value>test</value></field>");
    XData form;
    parse(form, hidden + ordinary);
    check(form.registrarType() == QStringLiteral("urn:test:form") && form.fields().size() == 1
              && !form.findField(QStringLiteral("FORM_TYPE")) && form.isValid(),
          "Parsed FORM_TYPE was not separated from ordinary fields");
    QDomDocument doc;
    const auto xml = form.toXml(&doc, false);
    int formTypes = 0;
    for (auto field = xml.firstChildElement(QStringLiteral("field")); !field.isNull();
         field = field.nextSiblingElement(QStringLiteral("field"))) {
        if (field.attribute(QStringLiteral("var")) == QStringLiteral("FORM_TYPE"))
            ++formTypes;
    }
    check(formTypes == 1, "FORM_TYPE serialized more than once");
    form.setFields(form.fields());
    check(form.registrarType() == QStringLiteral("urn:test:form"), "Replacing ordinary fields lost the form type");
    parse(form, ordinary);
    check(form.registrarType().isEmpty() && form.isValid(), "Reparsing retained a stale form type");

    XData::Field field;
    field.setVar(QStringLiteral("FORM_TYPE"));
    field.setType(XData::Field::Field_Hidden);
    field.setValue({ QStringLiteral("urn:test:form"), QStringLiteral("urn:test:form") });
    form.setFields({ field });
    check(form.fields().isEmpty() && form.registrarType() == QStringLiteral("urn:test:form") && form.isValid(),
          "Identical FORM_TYPE values were not normalized");
    field.setValue({ QStringLiteral("a"), QStringLiteral("b") });
    form.setFields({ field });
    check(form.fields().isEmpty() && form.registrarType().isEmpty() && form.hasMalformedRegistrarType()
              && !form.isValid(), "Conflicting programmatic FORM_TYPE was normalized as valid");
    parse(form, hidden + hidden);
    check(form.hasMalformedRegistrarType() && !form.isValid(), "Duplicate FORM_TYPE fields were accepted");
    parse(form, QStringLiteral("<field var='FORM_TYPE' type='text-single'><value>ordinary</value></field>"));
    check(form.registrarType().isEmpty() && form.fields().size() == 1 && form.isValid(),
          "Ordinary nonhidden FORM_TYPE was lost");
    form.setRegistrarType(QStringLiteral("urn:test:explicit"));
    check(form.fields().isEmpty() && form.registrarType() == QStringLiteral("urn:test:explicit") && form.isValid(),
          "Explicit form type left a conflicting ordinary field");
}

static void checkCapsVectors()
{
    using namespace XMPP;
    const auto parse = [](const QString &contents) {
        // Qt 5's SAX-backed QDom parser truncates supplementary numeric
        // character references. Exercise the actual XMPP stream DOM builder.
        const auto xml = QStringLiteral("<query xmlns='http://jabber.org/protocol/disco#info'>")
            + contents + QStringLiteral("</query>");
        const auto doc = Parser::parseDocument(xml.toUtf8());
        check(!doc.documentElement().isNull(), "Cannot parse caps vector");
        return DiscoItem::fromDiscoInfoResult(doc.documentElement());
    };
    const QString identity = QStringLiteral("<identity category='client' type='pc' name='Exodus 0.9.1'/>");
    const QString features = QStringLiteral("<feature var='http://jabber.org/protocol/caps'/>"
                                           "<feature var='http://jabber.org/protocol/disco#info'/>"
                                           "<feature var='http://jabber.org/protocol/disco#items'/>"
                                           "<feature var='http://jabber.org/protocol/muc'/>");
    const auto algo = QCryptographicHash::Sha1;
    check(parse(identity + features).capsHash(algo) == QStringLiteral("QgayPKawpkPSDYmwT/WM94uAlu0="),
          "Official XEP-0115 simple vector changed");
    check(parse(identity + identity + features).capsHash(algo).isEmpty(), "Duplicate identity accepted");
    check(parse(identity + features + features).capsHash(algo).isEmpty(), "Duplicate feature accepted");
    const auto complexIdentities = QStringLiteral("<identity xml:lang='en' category='client' name='Psi 0.11' type='pc'/>"
                                                  "<identity xml:lang='el' category='client' name='Ψ 0.11' type='pc'/>");
    const auto complexForm = QStringLiteral("<x xmlns='jabber:x:data' type='result'>"
                                           "<field var='FORM_TYPE' type='hidden'><value>urn:xmpp:dataforms:softwareinfo</value></field>"
                                           "<field var='ip_version' type='text-multi'><value>ipv4</value><value>ipv6</value></field>"
                                           "<field var='os'><value>Mac</value></field>"
                                           "<field var='os_version'><value>10.5.1</value></field>"
                                           "<field var='software'><value>Psi</value></field>"
                                           "<field var='software_version'><value>0.11</value></field></x>");
    check(parse(complexIdentities + features + complexForm).capsHash(algo) == QStringLiteral("q07IKJEyjvHSyhy//CH0CxmKi8w="),
          "Official XEP-0115 extended vector changed");
    // The two characters have opposite order in UTF-16 and UTF-8.
    const auto unicodePrefix = QStringLiteral("<identity category='client' type='pc' name='Iris'/>"
                                              "<feature var='http://jabber.org/protocol/caps'/>"
                                              "<feature var='http://jabber.org/protocol/disco#info'/>"
                                              "<x xmlns='jabber:x:data' type='result'>"
                                              "<field var='FORM_TYPE' type='hidden'><value>urn:test:form</value></field>"
                                              "<field var='value' type='text-multi'>");
    const auto bmp = QStringLiteral("<value>&#xFF21;</value>");
    const auto supplementary = QStringLiteral("<value>&#x1F600;</value>");
    const auto unicodeSuffix = QStringLiteral("</field></x>");
    const auto expectedUnicodeHash = QStringLiteral("2EccLpiL0S2o1WjU4DUA4jCkf6o=");
    check(parse(unicodePrefix + bmp + supplementary + unicodeSuffix).capsHash(algo) == expectedUnicodeHash,
          "Caps form values must use UTF-8 octet collation");
    check(parse(unicodePrefix + supplementary + bmp + unicodeSuffix).capsHash(algo) == expectedUnicodeHash,
          "Caps hash depends on the received value order");
    const auto allSortSites = QStringLiteral(
        "<identity category='client' type='pc' name='&#x1F600;'/>"
        "<identity category='client' type='pc' name='&#xFF21;'/>"
        "<feature var='urn:test:&#x1F600;'/>"
        "<feature var='urn:test:&#xFF21;'/>"
        "<x xmlns='jabber:x:data' type='result'>"
        "<field var='FORM_TYPE' type='hidden'><value>urn:form:&#x1F600;</value></field></x>"
        "<x xmlns='jabber:x:data' type='result'>"
        "<field var='FORM_TYPE' type='hidden'><value>urn:form:&#xFF21;</value></field>"
        "<field var='&#x1F600;'><value>z</value></field>"
        "<field var='&#xFF21;' type='text-multi'><value>&#x1F600;</value><value>&#xFF21;</value></field></x>");
    check(parse(allSortSites).capsHash(algo) == QStringLiteral("i8lk1mJrEJv0SHTfnVWU5Upaulo="),
          "Caps identity, feature, form or field ordering is not octet-based");
    const auto malformed = QStringLiteral("<x xmlns='jabber:x:data' type='result'>"
                                         "<field var='FORM_TYPE' type='hidden'><value>a</value><value>b</value></field></x>");
    check(parse(identity + features + malformed).capsHash(algo).isEmpty(), "Conflicting FORM_TYPE accepted");
    const auto ignored = QStringLiteral("<x xmlns='jabber:x:data' type='result'>"
                                       "<field var='FORM_TYPE' type='text-single'><value>a</value></field></x>");
    check(parse(identity + features + ignored).capsHash(algo) == parse(identity + features).capsHash(algo),
          "Nonhidden FORM_TYPE was not ignored");
}

class MemoryCapsRegistry : public XMPP::CapsRegistry {
public:
    QByteArray bytes;

protected:
    void saveData(const QByteArray &data) override { bytes = data; }
    QByteArray loadData() override { return bytes; }
};

static void checkPersistentCaps()
{
    using namespace XMPP;
    QDomDocument doc;
    check(XMLHelper::parseDocument(doc, QStringLiteral(
        "<query xmlns='http://jabber.org/protocol/disco#info'>"
        "<identity category='client' type='pc' xml:lang='en' name='Iris'/>"
        "<feature var='urn:iris:test:cache'/>"
        "<x xmlns='jabber:x:data' type='result'>"
        "<field var='FORM_TYPE' type='hidden'><value>urn:xmpp:dataforms:softwareinfo</value></field>"
        "<field var='software_version'><value>2.0</value></field></x></query>")), "Cannot parse cached disco");
    const auto item = DiscoItem::fromDiscoInfoResult(doc.documentElement());
    const auto node = QStringLiteral("https://iris.test/caps#fragment");
    const CapsSpec spec(node, QCryptographicHash::Sha256, item.capsHash(QCryptographicHash::Sha256));
    const CapsSpec falseAlgorithm(node, QCryptographicHash::Sha1, spec.version());

    MemoryCapsRegistry writer;
    writer.registerCaps(falseAlgorithm, item);
    check(!writer.isRegistered(falseAlgorithm), "Direct registration bypassed hash verification");
    writer.registerCaps(spec, item);
    check(writer.isRegistered(spec) && !writer.isRegistered(falseAlgorithm),
          "Cache mixed verification algorithms for the same wire node");
    writer.save();

    MemoryCapsRegistry malformed;
    malformed.bytes = writer.bytes + QByteArrayLiteral("<extra/>");
    malformed.load();
    check(!malformed.isRegistered(spec), "Malformed cache tail committed a partial result");

    MemoryCapsRegistry reader;
    reader.bytes = writer.bytes;
    reader.load();
    check(reader.isRegistered(spec) && !reader.isRegistered(falseAlgorithm)
              && reader.features(spec).test("urn:iris:test:cache"),
          "Verified caps were not recovered after cache restart");
    const auto restored = reader.disco(spec);
    check(restored.identities().first().lang == QStringLiteral("en")
              && restored.registeredExtension(QStringLiteral("urn:xmpp:dataforms:softwareinfo"))
                     .getField(QStringLiteral("software_version")).value().value(0) == QStringLiteral("2.0"),
          "Cached identity language or data-form namespace was lost");

    QDomDocument cache;
    check(XMLHelper::parseDocument(cache, writer.bytes), "Cannot parse serialized cache");
    auto entry = cache.documentElement().firstChildElement(QStringLiteral("info"));
    QDomDocument many = cache.cloneNode(true).toDocument();
    const auto first = many.documentElement().firstChildElement();
    for (int n = 0; n < 256; ++n) {
        auto copy = first.cloneNode(true).toElement();
        copy.setAttribute(QStringLiteral("node"), QString::number(n) + QLatin1Char('#') + spec.version());
        many.documentElement().appendChild(copy);
    }
    MemoryCapsRegistry batch;
    batch.bytes = many.toByteArray();
    batch.load();
    check(batch.isRegistered(spec)
              && batch.isRegistered(CapsSpec(QStringLiteral("255"), QCryptographicHash::Sha256, spec.version())),
          "Streaming cache load lost first or last entry");
    batch.bytes = writer.bytes.left(writer.bytes.lastIndexOf("</capabilities>"));
    batch.load();
    check(batch.isRegistered(spec), "Truncated input damaged the existing registry");

    entry.removeAttribute(QStringLiteral("hash"));
    const auto atime = entry.firstChildElement(QStringLiteral("atime"));
    const auto observed = QDateTime::currentDateTimeUtc().addMonths(-2).toString(Qt::ISODate);
    atime.firstChild().setNodeValue(observed);

    MemoryCapsRegistry legacy;
    legacy.bytes = cache.toByteArray();
    legacy.load();
    check(legacy.isRegistered(spec), "Verified old-format cache was not migrated");
    legacy.save();
    check(legacy.bytes.contains(observed.toUtf8()), "Loading changed the persisted last-seen timestamp");
    legacy.touch(spec);
    legacy.save();
    check(!legacy.bytes.contains(observed.toUtf8()), "Observing a cached capability did not refresh last-seen");

    atime.firstChild().setNodeValue(QDateTime::currentDateTimeUtc().addMonths(-4).toString(Qt::ISODate));
    MemoryCapsRegistry expired;
    expired.bytes = cache.toByteArray();
    expired.load();
    check(!expired.isRegistered(spec), "Expired caps were restored");

    atime.firstChild().setNodeValue(observed);
    entry.firstChildElement(QStringLiteral("query")).firstChildElement(QStringLiteral("feature"))
        .setAttribute(QStringLiteral("var"), QStringLiteral("urn:iris:test:forged"));
    MemoryCapsRegistry corrupted;
    corrupted.bytes = cache.toByteArray();
    corrupted.load();
    check(!corrupted.isRegistered(spec), "Cache restored unverified modified data");
}

static void checkSharedRequest()
{
    using namespace XMPP;
    class StreamRecorder final : public ClientStream {
    public:
        explicit StreamRecorder(Connector *connector) : ClientStream(connector) { }
        void write(const Stanza &s) override { sent.append(s.element()); }
        QList<QDomElement> sent;
    };
    MessageTest::OfflineConnector connector;
    StreamRecorder stream(&connector);
    Client client;
    client.start(QStringLiteral("example.test"), QStringLiteral("alice"), QString(), QStringLiteral("desktop"));
    client.connectToServer(&stream, Jid(QStringLiteral("alice@example.test/desktop")));
    const Jid peer(QStringLiteral("room@conference.example.test/Bob"));
    const Jid other(QStringLiteral("room@conference.example.test/Carol"));
    DiscoItem item;
    item.setNode(QStringLiteral("urn:test:shared"));
    item.setFeatures(Features(QStringList { QStringLiteral("urn:test:feature") }));
    const CapsSpec spec(item);
    auto *caps = client.capsManager();
    caps->observeCaps(peer, spec);
    caps->observeCaps(other, spec);
    int completed = 0;
    QObject::connect(caps, &CapsManager::capsRequestFinished, caps, [&](const CapsSpec &id) {
        check(id == spec, "Wrong discovery completion key");
        ++completed;
    });
    stream.sent.clear();
    check(caps->requestCaps(peer) && !caps->requestCaps(other) && stream.sent.size() == 1,
          "A shared lookup sent duplicate requests");
    using Result = CapsManager::Resolution;
    QList<Result> outcomes;
    QObject listener;
    auto collect = [&](Result status) { outcomes.append(status); };
    caps->resolveCaps(other, &listener, collect);
    {
        QObject cancelled;
        caps->resolveCaps(other, &cancelled, collect);
    }
    caps->resolveCaps(peer, &listener, collect, 0);
    QCoreApplication::processEvents();
    check(outcomes == QList<Result> { Result::Timeout } && stream.sent.size() == 1,
          "One deadline must not abort or duplicate shared discovery");
    auto reply = stream.sent.first();
    reply.setAttribute(QStringLiteral("from"), peer.full());
    reply.setAttribute(QStringLiteral("to"), client.jid().full());
    reply.setAttribute(QStringLiteral("type"), QStringLiteral("error"));
    QDomDocument doc = reply.ownerDocument();
    auto error = doc.createElement(QStringLiteral("error"));
    error.setAttribute(QStringLiteral("type"), QStringLiteral("cancel"));
    error.appendChild(doc.createElementNS(QStringLiteral("urn:ietf:params:xml:ns:xmpp-stanzas"),
                                         QStringLiteral("item-not-found")));
    reply.appendChild(error);
    check(client.rootTask()->take(reply), "Disco error was not consumed");
    QCoreApplication::processEvents();
    check(completed == 1 && caps->features(peer).isEmpty(), "Error did not complete shared discovery");
    check(outcomes == QList<Result> { Result::Timeout, Result::Failed }, "Wrong shared discovery callbacks");
    check(caps->requestCaps(other), "Completed lookup blocked immediate retry");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(!caps->requestCaps(peer), "Old request destruction cleared the retry");
    caps->resolveCaps(peer, &listener, collect);
    auto *session = client.jingleManager()->newSession(peer);
    int starts = 0;
    QObject::connect(session, &Jingle::Session::initiated, &listener, [&] { ++starts; });
    session->initiate();
    session->initiate();
    check(!starts && stream.sent.size() == 2, "Jingle did not join pending discovery");
    caps->disableCaps(peer);
    check(session->state() == Jingle::State::Finished && !starts && stream.sent.size() == 2,
          "A departed occupant received Jingle signaling before an offer");
    check(outcomes.size() == 3 && outcomes.last() == Result::Changed, "Departing occupant kept a pending waiter");
    caps->updateDisco(other, item);
    caps->resolveCaps(other, &listener, collect);
    check(outcomes.size() == 4 && outcomes.last() == Result::Ready, "Verified cache hit was not synchronous");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    checkFormType();
    checkCapsVectors();
    checkPersistentCaps();
    checkSharedRequest();
    XMPP::Client     client;
    client.start(QStringLiteral("example.test"), QStringLiteral("owner"), QString(), QStringLiteral("desktop"));
    auto *caps = client.capsManager();
    caps->setEnabled(false); // Deterministic disco completion below; no network.
    XMPP::DiscoItem item;
    XMPP::Features  features;
    const QString   transport = QStringLiteral("urn:xmpp:jingle:transports:ibb:1");
    features.addFeature(transport);
    item.setFeatures(features);
    XMPP::CapsSpec  spec(QStringLiteral("https://iris.test/own-resource"), QCryptographicHash::Sha256,
                         item.capsHash(QCryptographicHash::Sha256));
    const XMPP::Jid peer(QStringLiteral("owner@example.test/phone"));
    caps->updateCaps(client.jid(), spec);
    check(!caps->capsEnabled(client.jid()), "Our exact resource must not query itself");
    caps->updateCaps(peer, spec);
    check(caps->capsEnabled(peer), "Another resource of our account lost its capabilities");
    XMPP::DiscoItem forged;
    caps->updateDisco(peer, forged);
    check(!caps->features(peer).test(transport), "Unverified disco poisoned the capabilities cache");
    caps->updateDisco(peer, item);
    check(caps->features(peer).test(transport), "Verified own-resource disco was not cached");
    const XMPP::CapsSpec wrongAlgorithm(spec.node(), QCryptographicHash::Sha1, spec.version());
    const XMPP::Jid wrongPeer(QStringLiteral("owner@example.test/wrong-algorithm"));
    caps->observeCaps(wrongPeer, wrongAlgorithm);
    check(!caps->features(wrongPeer).test(transport), "Caps manager reused a hash under another algorithm");
    XMPP::Jingle::Session session(client.jingleManager(), peer, XMPP::Jingle::Origin::Initiator);
    check(session.checkPeerCaps(transport), "Jingle cannot select a transport for another own resource");
    const XMPP::Jid occupant(QStringLiteral("room@conference.example.test/nick"));
    caps->observeCaps(occupant, spec);
    check(caps->features(occupant).test(transport), "Observation failed to reuse verified cached caps");
    // Unknown caps in a MUC presence must be recorded with discovery enabled,
    // even when the caps child appears before the muc#user marker. The client
    // has no connected stream in this fixture; eager disco is not permitted.
    XMPP::DiscoItem unknownItem;
    XMPP::Features unknownFeatures;
    unknownFeatures.addFeature(QStringLiteral("urn:iris:test:unseen-muc"));
    unknownItem.setFeatures(unknownFeatures);
    const XMPP::CapsSpec unknown(QStringLiteral("https://www.psi-im.org/helloworld/caps"), QCryptographicHash::Sha256,
                                unknownItem.capsHash(QCryptographicHash::Sha256));
    const XMPP::Jid unseen(QStringLiteral("room@conference.example.test/unseen"));
    QDomDocument doc;
    auto presence = doc.createElement(QStringLiteral("presence"));
    presence.setAttribute(QStringLiteral("from"), unseen.full());
    presence.appendChild(unknown.toXml(&doc));
    presence.appendChild(doc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"),
                                            QStringLiteral("x")));
    doc.appendChild(presence);
    caps->setEnabled(true);
    XMPP::JT_PushPresence push(client.rootTask());
    check(push.take(presence), "MUC presence was not handled");
    check(caps->capsSpec(unseen) == unknown, "Unknown MUC caps were not recorded");
    check(caps->clientName(unseen) == QStringLiteral("psi-im.org/helloworld"),
          "Client name fallback did not strip the scheme, www prefix and trailing /caps");
    check(!caps->features(unseen).test(QStringLiteral("urn:iris:test:unseen-muc")),
          "Unknown MUC caps unexpectedly resolved");
    int notified = 0;
    QObject::connect(caps, &XMPP::CapsManager::capsChanged, caps, [&](const XMPP::Jid &jid) {
        if (jid.compare(unseen))
            ++notified;
    });
    caps->updateDisco(unseen, unknownItem);
    check(notified == 1, "Verified discovery did not notify the observed occupant");
    check(caps->features(unseen).test(QStringLiteral("urn:iris:test:unseen-muc")), "Verified caps not reused");
    presence.setAttribute(QStringLiteral("type"), QStringLiteral("unavailable"));
    check(push.take(presence), "Unavailable MUC presence was not handled");
    check(!caps->capsEnabled(unseen), "Unavailable MUC presence retained caps");
    caps->setEnabled(false);
    caps->observeCaps(occupant, spec);
    caps->disableCaps(occupant);
    check(!caps->capsEnabled(occupant), "Departed occupant retained observed caps");
    caps->disableCaps(peer);
    check(!session.checkPeerCaps(transport), "Unavailable peer retained stale transport capabilities");
    return 0;
}
