// SPDX-License-Identifier: LGPL-2.1-or-later
// Shared in-memory XMPP + PEP fixture for OMEMO message, MUC and Jingle tests.
#pragma once
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_encryption.h>
#include <iris/xmpp_omemo.h>
#include <iris/xmpp_omemostorage.h>
#include <iris/xmpp_pubsub.h>
#include <iris/xmpp_serverinfomanager.h>
#include <iris/xmpp_task.h>

#include <QCoreApplication>
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QTextStream>
#include <QtCrypto>
#include <algorithm>
#include <functional>

using namespace XMPP;

static void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

namespace {
const QString PubSubNs(QStringLiteral("http://jabber.org/protocol/pubsub"));
const QString DtlsNs(QStringLiteral("urn:xmpp:jingle:apps:dtls:0"));

class NoNetworkConnector final : public Connector {
public:
    void        setOptHostPort(const QString &, quint16) override { }
    void        connectToServer(const QString &) override { }
    ByteStream *stream() const override { return nullptr; }
    void        done() override { }
};

class RecordingStream final : public ClientStream {
public:
    explicit RecordingStream(Connector *connector) : ClientStream(connector) { }
    // The stanza's own document may die with it: keep a copy in a document of the stream.
    void write(const Stanza &stanza) override
    {
        written.append(document.importNode(stanza.element(), true).toElement());
    }
    bool   stanzaAvailable() const override { return !incoming.isEmpty(); }
    Stanza read() override { return incoming.takeFirst(); }
    void   inject(const QDomElement &stanza)
    {
        incoming.append(createStanza(stanza));
        emit readyRead();
    }

    QDomDocument       document;
    QList<QDomElement> written;
    QList<Stanza>      incoming;
};

struct Endpoint {
    NoNetworkConnector                         connector;
    RecordingStream                            stream { &connector };
    Client                                     client;
    Jid                                        jid;
    MemoryOmemoStorage                         storage;
    MemoryEncryptionTrustStorage               trust;
    OmemoEncryption                           *omemo = nullptr;
    QHash<QString, QPointer<EncryptedSession>> conversationSessions;
    int                                        incomingHandled         = 0;
    int                                        incomingSessionsCreated = 0;

    explicit Endpoint(const QString &user, const QString &resource = QStringLiteral("device"))
    {
        jid = Jid(user + QStringLiteral("@example.test/") + resource);
        connectStream();
        omemo = new OmemoEncryption(&client, &storage, &trust);
        // The fixture models Psi's contact-owned sessions. Iris never indexes
        // these sessions or asks for one by JID.
        client.setIncomingEncryptedStanzaHandler([this](const QDomElement &stanza, const QString &methodId,
                                                        const EncryptionContext         &context,
                                                        Client::EncryptionSessionPurpose purpose) -> EncryptionJob * {
            ++incomingHandled;
            const Jid from(stanza.attribute(QStringLiteral("from")));
            const Jid to(stanza.attribute(QStringLiteral("to")));
            const Jid peer
                = purpose == Client::EncryptionSessionPurpose::Carbon && from.bare() == client.jid().bare() ? to : from;
            const auto key     = methodId + QLatin1Char('\n') + peer.full();
            auto      *session = conversationSessions.value(key).data();
            if (!session || session->isClosing()) {
                EncryptionContext base;
                base.recipients = { peer };
                session = client.encryptionManager()->startSession(methodId, EncryptionMethod::XmppStanza, base);
                if (session) {
                    conversationSessions.insert(key, session);
                    ++incomingSessionsCreated;
                }
            }
            return session ? session->decrypt(stanza, context) : nullptr;
        });
    }

    void connectStream()
    {
        client.start(jid.domain(), jid.node(), QString(), jid.resource());
        client.connectToServer(&stream, jid);
    }
    // The method uses the storages, which are destroyed before the client.
    ~Endpoint()
    {
        client.setIncomingEncryptedStanzaHandler({});
        for (auto session : std::as_const(conversationSessions))
            if (session)
                session->close();
        delete omemo;
    }
};

// PEP nodes of all accounts: owner bare JID → node → item id → payload.
QMap<QString, QMap<QString, QMap<QString, QDomElement>>> pep;
QDomDocument                                             pepDocument;
QHash<QString, QHash<QString, QStringList>>              pepItemOrder;
QHash<QString, QHash<QString, PubSubOptions>>            pepNodeOptions;
QHash<QString, QStringList>                              accountPepFeatures;
QSet<QString>                                            oldPepServices;
// Like a server whose node keeps one item or that ignores the requested item ids.
bool pepIgnoresItemIds = false;
// Reject publication and configuration of selected nodes (e.g. old PEP servers).
std::function<bool(const QString &node)>                     rejectPepWrite;
std::function<QDomElement(const QDomElement &, const Jid &)> replyOverride;
// Model a server that never answers a particular request.
std::function<bool(const QDomElement &, const Jid &)> dropPepRequest;

const auto        AccessModel    = QStringLiteral("pubsub#access_model");
const auto        MaxItems       = QStringLiteral("pubsub#max_items");
const auto        OwnerNs        = PubSubNs + QStringLiteral("#owner");
const auto        DataFormNs     = QStringLiteral("jabber:x:data");
const auto        PubSubErrorsNs = PubSubNs + QStringLiteral("#errors");
const auto        DiscoInfoNs    = QStringLiteral("http://jabber.org/protocol/disco#info");
const QStringList OldPepFeatures { QStringLiteral("create-nodes"),
                                   QStringLiteral("auto-create"),
                                   QStringLiteral("auto-subscribe"),
                                   QStringLiteral("delete-nodes"),
                                   QStringLiteral("delete-items"),
                                   QStringLiteral("filtered-notifications"),
                                   QStringLiteral("modify-affiliations"),
                                   QStringLiteral("outcast-affiliation"),
                                   QStringLiteral("persistent-items"),
                                   QStringLiteral("publish"),
                                   QStringLiteral("purge-nodes"),
                                   QStringLiteral("retract-items"),
                                   QStringLiteral("retrieve-affiliations"),
                                   QStringLiteral("retrieve-items"),
                                   QStringLiteral("retrieve-subscriptions"),
                                   QStringLiteral("subscribe") };
const auto        FullPepFeatures = OldPepFeatures
    + QStringList { QStringLiteral("multi-items"), QStringLiteral("config-node"),
                    QStringLiteral("create-and-configure"), QStringLiteral("publish-options"),
                    QStringLiteral("config-node-max") };

inline void putPepItem(const QString &owner, const QString &node, const QString &id, const QDomElement &payload)
{
    pep[owner][node][id] = pepDocument.importNode(payload, true).toElement();
    auto &order          = pepItemOrder[owner][node];
    order.removeAll(id);
    order.append(id);
}

inline PubSubOptions formOptions(const QDomElement &container)
{
    PubSubOptions options;
    const auto    form = container.firstChildElement(QStringLiteral("x"));
    for (auto field = form.firstChildElement(QStringLiteral("field")); !field.isNull();
         field      = field.nextSiblingElement(QStringLiteral("field"))) {
        options.insert(field.attribute(QStringLiteral("var")),
                       { field.firstChildElement(QStringLiteral("value")).text() });
    }
    return options;
}

QDomElement reply(const QDomElement &iq, const QString &type)
{
    auto result = pepDocument.createElement(QStringLiteral("iq"));
    result.setAttribute(QStringLiteral("type"), type);
    result.setAttribute(QStringLiteral("id"), iq.attribute(QStringLiteral("id")));
    result.setAttribute(QStringLiteral("to"), iq.attribute(QStringLiteral("from")));
    const auto to = iq.attribute(QStringLiteral("to"));
    if (!to.isEmpty())
        result.setAttribute(QStringLiteral("from"), to);
    return result;
}

QDomElement error(const QDomElement &iq, const QString &condition)
{
    auto result = reply(iq, QStringLiteral("error"));
    auto err    = pepDocument.createElement(QStringLiteral("error"));
    err.setAttribute(QStringLiteral("type"), QStringLiteral("cancel"));
    err.appendChild(pepDocument.createElementNS(QStringLiteral("urn:ietf:params:xml:ns:xmpp-stanzas"), condition));
    result.appendChild(err);
    return result;
}

inline QDomElement oldPepError(const QDomElement &iq, const QString &message)
{
    auto result = error(iq, QStringLiteral("resource-constraint"));
    auto err    = result.firstChildElement(QStringLiteral("error"));
    err.setAttribute(QStringLiteral("code"), QStringLiteral("500"));
    err.setAttribute(QStringLiteral("type"), QStringLiteral("wait"));
    auto text
        = pepDocument.createElementNS(QStringLiteral("urn:ietf:params:xml:ns:xmpp-stanzas"), QStringLiteral("text"));
    text.appendChild(pepDocument.createTextNode(message));
    err.appendChild(text);
    return result;
}

// Answers an IQ addressed to an account (PEP) or to the server.
QDomElement serve(const QDomElement &iq, const Jid &sender)
{
    const Jid  to(iq.attribute(QStringLiteral("to")));
    const auto owner  = to.isValid() && !to.node().isEmpty() ? to.bare() : sender.bare();
    const auto type   = iq.attribute(QStringLiteral("type"));
    const auto pubsub = iq.firstChildElement(QStringLiteral("pubsub"));
    if (replyOverride) {
        const auto answer = replyOverride(iq, sender);
        if (!answer.isNull())
            return answer;
    }
    if (type == QLatin1String("get") && iq.firstChildElement(QStringLiteral("query")).namespaceURI() == DiscoInfoNs) {
        auto result = reply(iq, QStringLiteral("result"));
        auto query  = pepDocument.createElementNS(DiscoInfoNs, QStringLiteral("query"));
        result.appendChild(query);
        if (to.bare() == sender.bare()) {
            auto identity = pepDocument.createElementNS(DiscoInfoNs, QStringLiteral("identity"));
            identity.setAttribute(QStringLiteral("category"), QStringLiteral("pubsub"));
            identity.setAttribute(QStringLiteral("type"), QStringLiteral("pep"));
            query.appendChild(identity);
            const auto features
                = accountPepFeatures.value(owner, oldPepServices.contains(owner) ? OldPepFeatures : FullPepFeatures);
            for (const auto &name : features) {
                auto element = pepDocument.createElementNS(DiscoInfoNs, QStringLiteral("feature"));
                element.setAttribute(QStringLiteral("var"), PubSubNs + QLatin1Char('#') + name);
                query.appendChild(element);
            }
        }
        return result;
    }
    const bool          oldPep = oldPepServices.contains(owner);
    const PubSubOptions defaultOptions { { AccessModel, { QStringLiteral("presence") } },
                                         { MaxItems, { QStringLiteral("1") } } };
    if (pubsub.namespaceURI() == PubSubNs && type == QLatin1String("set")) {
        const auto publish = pubsub.firstChildElement(QStringLiteral("publish"));
        if (!publish.isNull() && owner == sender.bare()) {
            const auto node = publish.attribute(QStringLiteral("node"));
            if (rejectPepWrite && rejectPepWrite(node))
                return error(iq, QStringLiteral("resource-constraint"));
            const auto requested = formOptions(pubsub.firstChildElement(QStringLiteral("publish-options")));
            if (oldPep && requested.contains(MaxItems))
                return oldPepError(iq,
                                   QStringLiteral("Unknown field 'pubsub#max_items' of type "
                                                  "'http://jabber.org/protocol/pubsub#publish-options'"));
            if (!pep.value(owner).contains(node)) {
                pepNodeOptions[owner][node] = defaultOptions;
                for (auto it = requested.cbegin(); it != requested.cend(); ++it) {
                    if (it.key() != QLatin1String("FORM_TYPE"))
                        pepNodeOptions[owner][node].insert(it.key(), it.value());
                }
            } else {
                const auto options = pepNodeOptions.value(owner).value(node, defaultOptions);
                for (auto it = requested.cbegin(); it != requested.cend(); ++it) {
                    if (it.key() != QLatin1String("FORM_TYPE") && options.value(it.key()) != it.value()) {
                        auto conflict = error(iq, QStringLiteral("conflict"));
                        conflict.firstChildElement(QStringLiteral("error"))
                            .appendChild(
                                pepDocument.createElementNS(PubSubErrorsNs, QStringLiteral("precondition-not-met")));
                        return conflict;
                    }
                }
            }
            const auto item = publish.firstChildElement(QStringLiteral("item"));
            auto       id   = item.attribute(QStringLiteral("id"));
            if (id.isEmpty())
                id = QStringLiteral("current");
            if (oldPep && node == OmemoEncryption::bundlesNode())
                pep[owner][node].clear();
            putPepItem(owner, node, id, item.firstChildElement());
            auto result = reply(iq, QStringLiteral("result"));
            auto ps     = pepDocument.createElementNS(PubSubNs, QStringLiteral("pubsub"));
            auto pub    = pepDocument.createElementNS(PubSubNs, QStringLiteral("publish"));
            pub.setAttribute(QStringLiteral("node"), node);
            auto it = pepDocument.createElementNS(PubSubNs, QStringLiteral("item"));
            it.setAttribute(QStringLiteral("id"), id);
            pub.appendChild(it);
            ps.appendChild(pub);
            result.appendChild(ps);
            return result;
        }
        const auto create = pubsub.firstChildElement(QStringLiteral("create"));
        if (!create.isNull() && owner == sender.bare()) {
            const auto node = create.attribute(QStringLiteral("node"));
            if (pep.value(owner).contains(node))
                return error(iq, QStringLiteral("conflict"));
            pep[owner][node]     = {};
            auto &options        = pepNodeOptions[owner][node];
            options              = defaultOptions;
            const auto requested = formOptions(pubsub.firstChildElement(QStringLiteral("configure")));
            for (auto it = requested.cbegin(); it != requested.cend(); ++it)
                options.insert(it.key(), it.value());
            return reply(iq, QStringLiteral("result"));
        }
        const auto retract = pubsub.firstChildElement(QStringLiteral("retract"));
        if (!retract.isNull() && owner == sender.bare()) {
            pep[owner][retract.attribute(QStringLiteral("node"))].remove(
                retract.firstChildElement(QStringLiteral("item")).attribute(QStringLiteral("id")));
            return reply(iq, QStringLiteral("result"));
        }
    }
    if (pubsub.namespaceURI() == PubSubNs && type == QLatin1String("get")) {
        const auto items = pubsub.firstChildElement(QStringLiteral("items"));
        const auto node  = items.attribute(QStringLiteral("node"));
        if (!pep.value(owner).contains(node))
            return error(iq, QStringLiteral("item-not-found"));
        QStringList wanted;
        for (auto item = items.firstChildElement(QStringLiteral("item")); !item.isNull();
             item      = item.nextSiblingElement(QStringLiteral("item")))
            wanted.append(item.attribute(QStringLiteral("id")));
        auto result = reply(iq, QStringLiteral("result"));
        auto ps     = pepDocument.createElementNS(PubSubNs, QStringLiteral("pubsub"));
        auto list   = pepDocument.createElementNS(PubSubNs, QStringLiteral("items"));
        list.setAttribute(QStringLiteral("node"), node);
        const auto stored = pep.value(owner).value(node);
        auto       ids    = pepItemOrder.value(owner).value(node);
        for (const auto &id : stored.keys()) {
            if (!ids.contains(id))
                ids.append(id);
        }
        ids.erase(std::remove_if(ids.begin(), ids.end(),
                                 [&stored, &wanted](const QString &id) {
                                     return !stored.contains(id)
                                         || (!pepIgnoresItemIds && !wanted.isEmpty() && !wanted.contains(id));
                                 }),
                  ids.end());
        const auto maximum = items.attribute(QStringLiteral("max_items")).toInt();
        if (maximum > 0 && ids.size() > maximum)
            ids = ids.mid(ids.size() - maximum);
        for (const auto &id : ids) {
            auto item = pepDocument.createElementNS(PubSubNs, QStringLiteral("item"));
            item.setAttribute(QStringLiteral("id"), id);
            item.appendChild(stored.value(id).cloneNode(true));
            list.appendChild(item);
        }
        ps.appendChild(list);
        result.appendChild(ps);
        return result;
    }
    if (pubsub.namespaceURI() == OwnerNs) {
        const auto configure = pubsub.firstChildElement(QStringLiteral("configure"));
        const auto node      = configure.attribute(QStringLiteral("node"));
        if (type == QLatin1String("set")) {
            const auto requested = formOptions(configure);
            if (oldPep && requested.value(MaxItems).contains(QStringLiteral("max")))
                return oldPepError(iq,
                                   QStringLiteral("Bad value of field 'pubsub#max_items' of type "
                                                  "'http://jabber.org/protocol/pubsub#node_config'"));
            if (rejectPepWrite && rejectPepWrite(node))
                return error(iq, QStringLiteral("resource-constraint"));
            if (!pep.value(owner).contains(node))
                return error(iq, QStringLiteral("item-not-found"));
            auto options = pepNodeOptions.value(owner).value(node, defaultOptions);
            for (auto it = requested.cbegin(); it != requested.cend(); ++it)
                options.insert(it.key(), it.value());
            pepNodeOptions[owner].insert(node, options);
            return reply(iq, QStringLiteral("result"));
        }
        if (!pep.value(owner).contains(node))
            return error(iq, QStringLiteral("item-not-found"));
        auto result = reply(iq, QStringLiteral("result"));
        auto ps     = pepDocument.createElementNS(OwnerNs, QStringLiteral("pubsub"));
        result.appendChild(ps);
        auto config = pepDocument.createElementNS(OwnerNs, QStringLiteral("configure"));
        config.setAttribute(QStringLiteral("node"), node);
        ps.appendChild(config);
        auto form = pepDocument.createElementNS(DataFormNs, QStringLiteral("x"));
        form.setAttribute(QStringLiteral("type"), QStringLiteral("form"));
        config.appendChild(form);
        const auto options = pepNodeOptions.value(owner).value(node, defaultOptions);
        for (auto it = options.cbegin(); it != options.cend(); ++it) {
            auto field = pepDocument.createElementNS(DataFormNs, QStringLiteral("field"));
            field.setAttribute(QStringLiteral("var"), it.key());
            auto value = pepDocument.createElementNS(DataFormNs, QStringLiteral("value"));
            value.appendChild(pepDocument.createTextNode(it.value().value(0)));
            field.appendChild(value);
            form.appendChild(field);
        }
        return result;
    }
    if (type == QLatin1String("result") || type == QLatin1String("error"))
        return {};
    return error(iq, QStringLiteral("service-unavailable"));
}

// Sees, and may change, every stanza on its way; for tests that include this fixture.
std::function<void(const Endpoint &from, QDomElement &stanza)> onStanza;

// Delivers stanzas between the endpoints and answers PEP and server IQs until everything is quiet.
void pump(Endpoint &a, Endpoint &b)
{
    for (int round = 0; round < 500; ++round) {
        bool moved = false;
        for (auto [from, to] : { std::pair<Endpoint *, Endpoint *> { &a, &b }, { &b, &a } }) {
            auto out = std::move(from->stream.written);
            from->stream.written.clear();
            for (auto stanza : out) {
                moved = true;
                stanza.setAttribute(QStringLiteral("from"), from->jid.full());
                if (onStanza)
                    onStanza(*from, stanza);
                if (qEnvironmentVariableIsSet("OMEMO_TEST_DUMP")) {
                    QString     xml;
                    QTextStream ts(&xml);
                    stanza.save(ts, -1);
                    qInfo("%s -> %s", qPrintable(from->jid.node()), qPrintable(xml.left(600)));
                }
                const Jid target(stanza.attribute(QStringLiteral("to")));
                if (stanza.tagName() == QLatin1String("iq") && (!target.isValid() || target.resource().isEmpty())) {
                    if (dropPepRequest && dropPepRequest(stanza, from->jid))
                        continue;
                    const auto answer = serve(stanza, from->jid);
                    if (qEnvironmentVariableIsSet("OMEMO_TEST_DUMP") && !answer.isNull()) {
                        QString     xml;
                        QTextStream ts(&xml);
                        answer.save(ts, -1);
                        qInfo("pep -> %s", qPrintable(xml.left(700)));
                    }
                    if (!answer.isNull())
                        from->client.rootTask()->take(answer);
                    continue;
                }
                if (target.isValid() && target.bare() == to->jid.bare())
                    to->client.rootTask()->take(stanza);
            }
        }
        for (int i = 0; i < 4; ++i)
            QCoreApplication::processEvents();
        if (!moved && a.stream.written.isEmpty() && b.stream.written.isEmpty())
            return;
    }
    qFatal("stanza exchange did not settle");
}

EncryptionJob *wait(EncryptionJob *job, Endpoint &a, Endpoint &b)
{
    for (int i = 0; i < 50 && !job->isFinished(); ++i)
        pump(a, b);
    check(job->isFinished(), "an OMEMO job did not finish");
    if (!job->success())
        qWarning("OMEMO job failed: %s", qPrintable(job->errorString()));
    return job;
}

QDomElement fingerprint(QDomDocument &document)
{
    auto element = document.createElementNS(DtlsNs, QStringLiteral("fingerprint"));
    element.setAttribute(QStringLiteral("hash"), QStringLiteral("sha-256"));
    element.setAttribute(QStringLiteral("setup"), QStringLiteral("actpass"));
    element.appendChild(document.createTextNode(QStringLiteral("AB:CD:EF:01:23")));
    document.appendChild(element);
    return element;
}

int keyCount(const QDomElement &encrypted)
{
    int count = 0;
    for (auto header = encrypted.firstChildElement(QStringLiteral("header")); !header.isNull();
         header      = header.nextSiblingElement(QStringLiteral("header"))) {
        count += header.elementsByTagName(QStringLiteral("key")).size();
    }
    return count;
}

} // namespace
