// SPDX-License-Identifier: LGPL-2.1-or-later
#include <iris/xmpp.h>
#include <iris/xmpp_forwarding.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_caps.h>
#include <iris/xmpp_encryption.h>
#include <iris/xmpp_message.h>
#include <iris/xmpp_xmlcommon.h>

#include <QCoreApplication>
#include <QDataStream>
#include <QDebug>
#include <QIODevice>
#include <QEvent>
#include <QEventLoop>
#include <QHash>
#include <QPointer>
#include <QTimer>

#include <cstdlib>

using namespace XMPP;

static void check(bool condition, const char *message)
{
    if (!condition) {
        qCritical() << message;
        std::abort();
    }
}

class StreamSession final : public EncryptedSession {
public:
    explicit StreamSession(const EncryptionContext &ctx) : EncryptedSession(QStringLiteral("test-stream"), ctx) { }
    int               stanzaCalls = 0;
    EncryptionContext lastContext;

    EncryptionJob *doEncrypt(const QDomElement &xml, const EncryptionContext &ctx) override
    {
        ++stanzaCalls;
        lastContext = ctx;
        auto *job   = new EncryptionJob(this);
        job->complete(xml);
        return job;
    }

    EncryptionJob *doDecrypt(const QDomElement &xml, const EncryptionContext &ctx) override
    {
        ++stanzaCalls;
        lastContext = ctx;
        auto *job   = new EncryptionJob(this);
        job->complete(xml);
        return job;
    }

    EncryptionJob *doEncryptChunk(const QByteArray &chunk, bool final) override
    {
        auto *job = new EncryptionJob(this);
        QTimer::singleShot(0, job, [job, chunk, final]() {
            job->complete(chunk.toUpper() + (final ? QByteArray("TAG") : QByteArray()));
        });
        return job;
    }

    EncryptionJob *doDecryptChunk(const QByteArray &chunk, bool final) override
    {
        auto *job = new EncryptionJob(this);
        QTimer::singleShot(0, job, [job, chunk, final]() {
            if (final && !chunk.endsWith("TAG"))
                job->fail(EncryptionJob::Error::AuthenticationFailed, QStringLiteral("Bad stream tag"));
            else
                job->complete(final ? chunk.left(chunk.size() - 3).toLower() : chunk.toLower());
        });
        return job;
    }
};

class ConcurrentContextSession final : public EncryptedSession {
public:
    ConcurrentContextSession() : EncryptedSession(QStringLiteral("test-concurrent")) { }

    EncryptionJob *doEncrypt(const QDomElement &xml, const EncryptionContext &context) override
    {
        auto              *job = new EncryptionJob(this);
        EncryptionMetadata metadata;
        metadata.details.insert(QStringLiteral("operation"), context.options.value(QStringLiteral("operation")));
        QTimer::singleShot(0, job, [job, xml, metadata]() { job->complete(xml, metadata); });
        return job;
    }
};

class StreamMethod final : public EncryptionMethod {
public:
    QString           id() const override { return QStringLiteral("test-stream"); }
    QString           name() const override { return QStringLiteral("Test stream"); }
    bool fullContent = false;
    Capabilities capabilities() const override
    {
        return fullContent ? XmppStanza | DataStream | FullContent : XmppStanza | DataStream;
    }
    EncryptedSession *startSession(Capabilities caps, const EncryptionContext &ctx) override
    {
        return caps ? new StreamSession(ctx) : nullptr;
    }
    Features     features() const override { return Features(QStringList { QStringLiteral("urn:test:stream") }); }
    bool         canDecrypt(const QDomElement &) const override { return false; }
    Availability availability(const Jid &peer) const override
    {
        return peer.bare() == QStringLiteral("unsupported@example.test") ? Availability::Unavailable
                                                                         : Availability::Available;
    }
};

// Pending incoming jobs must remain independent; a second stanza cannot
// cancel the first. Disconnect, however, invalidates every unfinished job.
class TestConnector final : public Connector {
public:
    void        setOptHostPort(const QString &, quint16) override { }
    void        connectToServer(const QString &) override { }
    ByteStream *stream() const override { return nullptr; }
    void        done() override { }
};

class TestStream final : public ClientStream {
public:
    explicit TestStream(Connector *connector) : ClientStream(connector) { }
    void   write(const Stanza &stanza) override
    {
        if (stanza.element().tagName() == QStringLiteral("presence"))
            presences.append(stanza.toString());
        if (stanza.element().tagName() == QStringLiteral("iq"))
            iqs.append(stanza.toString());
        if (stanza.element().tagName() == QStringLiteral("message"))
            ++messages;
    }
    int messages = 0;
    QStringList presences, iqs;
    bool   stanzaAvailable() const override { return !incoming.isEmpty(); }
    Stanza read() override { return incoming.takeFirst(); }
    void   inject(const QDomElement &xml)
    {
        incoming.append(createStanza(xml));
        emit readyRead();
    }
    QList<Stanza> incoming;
};

class DeferredMethod final : public EncryptionMethod {
public:
    struct Operation {
        QPointer<EncryptionJob> job;
        QDomDocument            stanza;
    };
    QList<Operation> pending;
    QString          id() const override { return QStringLiteral("test-deferred-incoming"); }
    QString          name() const override { return id(); }
    Capabilities     capabilities() const override { return XmppStanza | Groupchat; }
    Features         features() const override { return {}; }
    QString stanzaFingerprint(const QDomElement &stanza) const override
    {
        if (!canDecrypt(stanza))
            return {};
        return stanza.firstChildElement(QStringLiteral("encrypted")).attribute(QStringLiteral("digest"));
    }
    QString liveMessageKey(const QDomElement &stanza) const override { return stanzaFingerprint(stanza); }
    bool             canDecrypt(const QDomElement &stanza) const override
    {
        return stanza.firstChildElement(QStringLiteral("encrypted")).namespaceURI()
            == QLatin1String("urn:psi:test:deferred-incoming");
    }

    class Session final : public EncryptedSession {
    public:
        Session(DeferredMethod *method, const EncryptionContext &base) :
            EncryptedSession(method->id(), base), method(method)
        {
        }
        EncryptionJob *doEncrypt(const QDomElement &stanza, const EncryptionContext &) override
        {
            QDomDocument doc;
            auto outer = doc.importNode(stanza, false).toElement();
            doc.appendChild(outer);
            auto payload = doc.createElementNS(QStringLiteral("urn:psi:test:deferred-incoming"),
                                               QStringLiteral("encrypted"));
            payload.setAttribute(QStringLiteral("digest"), QStringLiteral("fixture-digest"));
            outer.appendChild(payload);
            EncryptionMetadata metadata;
            metadata.methodId = method->id();
            metadata.ciphertextFingerprint = method->stanzaFingerprint(outer);
            auto *job = new EncryptionJob(this);
            job->complete(outer, metadata);
            return job;
        }
        EncryptionJob *doDecrypt(const QDomElement &stanza, const EncryptionContext &) override
        {
            auto     *job = new EncryptionJob(this);
            Operation operation;
            operation.job = job;
            operation.stanza.appendChild(operation.stanza.importNode(stanza, true));
            method->pending.append(operation);
            return job;
        }

    private:
        DeferredMethod *method;
    };

    EncryptedSession *startSession(Capabilities caps, const EncryptionContext &context) override
    {
        return caps.testFlag(XmppStanza) ? new Session(this, context) : nullptr;
    }
};

static void exerciseSelfDelivery()
{
    TestConnector connector;
    TestStream stream(&connector);
    DeferredMethod method;
    Client client;
    const Jid owner("bob@example.test/device"), sibling("bob@example.test/mobile");
    client.start(owner.domain(), owner.node(), {}, owner.resource());
    client.connectToServer(&stream, owner);
    auto *registry = client.encryptionManager();
    check(registry->registerMethod(&method), "Cannot register self delivery method");
    EncryptionContext operation;
    check(method.prepareRoutedMessage(sibling, {}, operation) == sibling && operation.recipients.isEmpty(),
          "Default method changed private route");
    auto *session = registry->startSession(method.id(), EncryptionMethod::XmppStanza);
    check(session, "Cannot create test session");
    client.setIncomingEncryptedStanzaHandler([session](const QDomElement &wire, const QString &,
                                                       const EncryptionContext &ctx, Client::EncryptionSessionPurpose) {
        return session->decrypt(wire, ctx);
    });
    QStringList confirmations;
    QObject::connect(registry, &EncryptionManager::selfMessageDelivered, &client,
                     [&](const Jid &from, const QString &id, const QString &origin) {
                         confirmations.append(from.full() + id + origin);
                     });

    Message note(owner.bare());
    note.setType(Message::Type::Chat);
    note.setId(QStringLiteral("wire"));
    note.setBody(QStringLiteral("hello"));
    auto *sent = client.sendMessageEncrypted(note, session);
    check(sent->success(), "Failed self send");
    auto xml = sent->stanza().cloneNode(true).toElement();
    xml.setAttribute(QStringLiteral("from"), owner.full());
    stream.inject(xml);
    stream.inject(xml);
    check(method.pending.isEmpty() && confirmations == QStringList { owner.full() + note.id() },
          "Local echo decrypted or confirmed twice");

    // Same ciphertext but a different resource. A received copy arrives
    // before the sent carbon has revealed its protected origin ID.
    xml.setAttribute(QStringLiteral("from"), sibling.full());
    QDomDocument doc;
    auto outer = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
    doc.appendChild(outer);
    outer.setAttribute(QStringLiteral("from"), owner.bare());
    outer.setAttribute(QStringLiteral("to"), owner.full());
    auto carbon = doc.createElementNS(QStringLiteral("urn:xmpp:carbons:2"), QStringLiteral("sent"));
    outer.appendChild(carbon);
    auto forwarded = doc.createElementNS(QStringLiteral("urn:xmpp:forward:0"), QStringLiteral("forwarded"));
    carbon.appendChild(forwarded);
    forwarded.appendChild(doc.importNode(xml, true));
    stream.inject(outer);
    xml.removeAttribute(QStringLiteral("to"));
    stream.inject(xml);
    check(method.pending.size() == 1 && confirmations.size() == 1, "Duplicate started a second job or confirmed early");
    note.setFrom(sibling);
    note.setOriginId(QStringLiteral("protected"));
    EncryptionMetadata metadata;
    metadata.methodId = method.id();
    metadata.ciphertextFingerprint = method.stanzaFingerprint(xml);
    method.pending.first().job->complete(note.toStanza(&stream).element(), metadata);
    stream.inject(xml);
    check(method.pending.size() == 1 && confirmations.size() == 2
              && confirmations.last() == sibling.full() + note.id() + note.originId(),
          "Deferred self delivery lost the protected identity or delivered twice");
    xml.firstChildElement(QStringLiteral("encrypted")).setAttribute(QStringLiteral("digest"), QStringLiteral("new"));
    stream.inject(xml);
    check(method.pending.size() == 2, "Reused message ID suppressed different ciphertext");
    method.pending.last().job->fail(EncryptionJob::Error::Cancelled);
    stream.inject(xml);
    check(method.pending.size() == 3, "Failed decryption poisoned later retry");
    client.close();
}

static void exercisePendingIncomingCancellation()
{
    Client         client;
    TestConnector  connector;
    TestStream     stream(&connector);
    DeferredMethod method;
    client.start(QStringLiteral("example.test"), QStringLiteral("bob"), {}, QStringLiteral("device"));
    client.connectToServer(&stream, Jid(QStringLiteral("bob@example.test/device")));
    check(client.encryptionManager()->registerMethod(&method), "Could not register deferred decrypt method");
    client.setIncomingEncryptedStanzaHandler([&client](const QDomElement &stanza, const QString &methodId,
                                                       const EncryptionContext &context,
                                                       Client::EncryptionSessionPurpose) -> EncryptionJob * {
        auto *session = client.encryptionManager()->startSession(methodId, EncryptionMethod::XmppStanza);
        if (!session)
            return nullptr;
        auto *job = session->decrypt(stanza, context);
        session->close();
        return job;
    });
    int delivered = 0;
    QObject::connect(&client, &Client::messageReceived, &client, [&](const Message &) { ++delivered; });

    const auto inject = [&](const QString &body) {
        QDomDocument doc;
        auto         message = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
        doc.appendChild(message);
        message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
        message.setAttribute(QStringLiteral("from"), QStringLiteral("alice@example.test/desktop"));
        message.setAttribute(QStringLiteral("to"), QStringLiteral("bob@example.test/device"));
        auto encrypted
            = doc.createElementNS(QStringLiteral("urn:psi:test:deferred-incoming"), QStringLiteral("encrypted"));
        message.appendChild(encrypted);
        auto content = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        content.appendChild(doc.createTextNode(body));
        message.appendChild(content);
        stream.inject(message);
    };

    inject(QStringLiteral("one"));
    inject(QStringLiteral("two"));
    check(method.pending.size() == 2 && delivered == 0, "Concurrent incoming decrypt jobs did not start");
    for (int i = 0; i < 2; ++i) {
        auto &operation = method.pending[i];
        check(operation.job && !operation.job->isFinished(), "Pending incoming job was cancelled by a newer stanza");
        operation.job->complete(operation.stanza.documentElement());
    }
    check(delivered == 2, "Both incoming decrypt operations must deliver");

    // The room's delayed messages use the normal messageReceived path even
    // when the asynchronous decrypt job fails. Unlike the method's private
    // copy, the original input document has gone out of scope at completion.
    const Jid room(QStringLiteral("room@conference.example.test"));
    check(client.groupChatJoin(room.domain(), room.node(), QStringLiteral("Bob")), "Could not join test MUC");
    {
        QDomDocument doc;
        auto         presence = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("presence"));
        doc.appendChild(presence);
        presence.setAttribute(QStringLiteral("from"), room.bare() + QStringLiteral("/Bob"));
        auto user = doc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("x"));
        auto item = doc.createElementNS(user.namespaceURI(), QStringLiteral("item"));
        item.setAttribute(QStringLiteral("jid"), QStringLiteral("bob@example.test/device"));
        item.setAttribute(QStringLiteral("affiliation"), QStringLiteral("member"));
        item.setAttribute(QStringLiteral("role"), QStringLiteral("participant"));
        user.appendChild(item);
        auto status = doc.createElementNS(user.namespaceURI(), QStringLiteral("status"));
        status.setAttribute(QStringLiteral("code"), QStringLiteral("110"));
        user.appendChild(status);
        presence.appendChild(user);
        stream.inject(presence);
    }

    QList<Message> failed;
    QStringList    diagnostics;
    QObject::connect(&client, &Client::messageReceived, &client, [&](const Message &message) {
        if (message.decryptionFailure() != Message::DecryptionFailure::None)
            failed.append(message);
    });
    QObject::connect(&client, &Client::stanzaDecryptionFailed, &client,
                     [&](const QString &methodId, const Jid &peer, EncryptionJob::Error, const QString &,
                         const EncryptionMetadata &metadata) {
                         check(methodId == method.id() && peer.bare() == room.bare()
                                   && metadata.details.value(QStringLiteral("archiveReplay")).toBool(),
                               "Wrong deferred archive failure context");
                         diagnostics.append(peer.full());
                     });
    const auto injectHistory = [&](const QString &id, const QString &nick, const QString &stamp) {
        QDomDocument doc;
        auto         message = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
        doc.appendChild(message);
        message.setAttribute(QStringLiteral("type"), QStringLiteral("groupchat"));
        message.setAttribute(QStringLiteral("id"), id);
        message.setAttribute(QStringLiteral("from"), room.bare() + QLatin1Char('/') + nick);
        message.setAttribute(QStringLiteral("to"), QStringLiteral("bob@example.test/device"));
        auto encrypted
            = doc.createElementNS(QStringLiteral("urn:psi:test:deferred-incoming"), QStringLiteral("encrypted"));
        message.appendChild(encrypted);
        auto body = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("body"));
        body.appendChild(doc.createTextNode(QStringLiteral("Untrusted fallback")));
        message.appendChild(body);
        auto replace = doc.createElementNS(QStringLiteral("urn:xmpp:message-correct:0"), QStringLiteral("replace"));
        replace.setAttribute(QStringLiteral("id"), QStringLiteral("unrelated-message"));
        message.appendChild(replace);
        auto delay = doc.createElementNS(QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
        delay.setAttribute(QStringLiteral("from"), room.bare());
        delay.setAttribute(QStringLiteral("stamp"), stamp);
        message.appendChild(delay);
        auto sid = doc.createElementNS(QStringLiteral("urn:xmpp:sid:0"), QStringLiteral("stanza-id"));
        sid.setAttribute(QStringLiteral("by"), room.bare());
        sid.setAttribute(QStringLiteral("id"), QStringLiteral("archive-") + id);
        message.appendChild(sid);
        stream.inject(message);
    };
    injectHistory(QStringLiteral("first"), QStringLiteral("Alice"), QStringLiteral("2026-01-01T00:00:01Z"));
    injectHistory(QStringLiteral("second"), QStringLiteral("Carol"), QStringLiteral("2026-01-01T00:00:02Z"));
    check(method.pending.size() == 4 && failed.isEmpty() && delivered == 2,
          "Concurrent archive jobs did not remain pending");

    // Remove the test method's own XML copies and complete in reverse order.
    // Only Client's retained envelope may be used to construct the failure.
    method.pending[2].stanza.clear();
    method.pending[3].stanza.clear();
    method.pending[3].job->fail(EncryptionJob::Error::NoRecipients, QStringLiteral("No recipient key"));
    method.pending[2].job->fail(EncryptionJob::Error::NoSession, QStringLiteral("Missing ratchet"));
    check(failed.size() == 2 && delivered == 4 && diagnostics.size() == 2,
          "Deferred archive failures did not produce exactly two messages");
    for (int i = 0; i < 2; ++i) {
        const auto   &message = failed.at(i);
        const QString id      = i == 0 ? QStringLiteral("second") : QStringLiteral("first");
        const QString nick    = i == 0 ? QStringLiteral("Carol") : QStringLiteral("Alice");
        const auto    stamp   = QDateTime::fromString(
            i == 0 ? QStringLiteral("2026-01-01T00:00:02Z") : QStringLiteral("2026-01-01T00:00:01Z"), Qt::ISODate);
        check(message.id() == id && message.from().full() == room.bare() + QLatin1Char('/') + nick
                  && diagnostics.at(i) == message.from().full()
                  && message.stanzaId(room).id == QStringLiteral("archive-") + id && message.timeStamp() == stamp
                  && message.spooled() && message.wasEncrypted() && message.encryptionProtocol() == method.id()
                  && message.body().isEmpty() && message.replaceId().isEmpty()
                  && message.decryptionFailure()
                      == (i == 0 ? Message::DecryptionFailure::NotForThisDevice : Message::DecryptionFailure::Failed),
              "Deferred archive failure lost its envelope or exposed unauthenticated content");
    }

    // Reconcile an encrypted echo from a provider other than OMEMO.
    Message outgoing(room);
    outgoing.setType(Message::Type::Groupchat);
    outgoing.setId(QStringLiteral("generic-echo"));
    outgoing.setBody(QStringLiteral("generic protected content"));
    auto *echoJob = client.sendMessageEncrypted(outgoing, method.id(), {});
    check(echoJob->success(), "Could not encrypt generic MUC echo");
    QDomDocument echoDoc;
    auto echo = echoDoc.importNode(echoJob->stanza(), true).toElement();
    echoDoc.appendChild(echo);
    echo.setAttribute(QStringLiteral("from"), room.bare() + QStringLiteral("/Bob"));
    stream.inject(echo);
    check(delivered == 5 && method.pending.size() == 4, "Generic MUC echo did not bypass decryption");
    stream.inject(echo);
    check(delivered == 5 && method.pending.size() == 4, "Generic MUC echo was delivered twice");
    check(client.archivedGroupchatEcho(echo).documentElement().firstChildElement(QStringLiteral("body")).text()
              == outgoing.body(),
          "Generic MUC archive did not restore the matching ciphertext");
    echoJob->deleteLater();

    injectHistory(QStringLiteral("obsolete"), QStringLiteral("Alice"), QStringLiteral("2026-01-01T00:00:03Z"));
    inject(QStringLiteral("obsolete-direct"));
    check(method.pending.size() == 6 && method.pending.at(4).job && method.pending.at(5).job,
          "Could not start pending archive and direct decryptions before disconnect");
    QPointer<EncryptionJob> obsoleteArchive = method.pending.at(4).job;
    QPointer<EncryptionJob> obsoleteDirect  = method.pending.at(5).job;
    client.close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    check(obsoleteArchive.isNull() && obsoleteDirect.isNull() && delivered == 5 && failed.size() == 2
              && diagnostics.size() == 2,
          "Disconnect did not cancel pending direct and archive decryption jobs");
}

static EncryptionJob *await(EncryptionJob *job)
{
    if (!job->isFinished()) {
        QEventLoop loop;
        QObject::connect(job, &EncryptionJob::finished, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return job;
}

static void exerciseOutgoingStreamChange()
{
    TestConnector connector;
    TestStream stream(&connector);
    Client client;
    client.connectToStream(&stream, Jid(QStringLiteral("bob@example.test/device")));
    Message message(Jid(QStringLiteral("alice@example.test/desktop")));
    message.setBody(QStringLiteral("test"));
    const auto stanza = message.toStanza(&stream);
    check(client.sendStanza(stanza.element()) && stream.messages == 1,
          "Valid stanza was not written");
    const auto hook = QObject::connect(&client, &Client::stanzaElementOutgoing, &client,
                                       [&](QDomElement &) { client.close(); });
    check(!client.sendStanza(stanza.element()) && stream.messages == 1,
          "Stanza reached a closed stream after an outgoing hook");
    QObject::disconnect(hook);
}

static void exerciseVersionReplies()
{
    TestConnector connector;
    TestStream stream(&connector);
    Client client;
    client.connectToStream(&stream, Jid(QStringLiteral("bob@example.test/device")));
    client.setClientName(QStringLiteral("Psi+"));
    client.setClientVersion({});

    const auto verify = [&](const QString &name, const QString &version, const QString &expected) {
        client.setOSName(name);
        client.setOSVersion(version);
        QDomDocument request;
        check(XMLHelper::parseDocument(request, QStringLiteral(
                  "<iq xmlns='jabber:client' type='get' from='alice@example.test/mobile' id='version'>"
                  "<query xmlns='jabber:iq:version'/></iq>")), "Invalid version request");
        stream.iqs.clear();
        stream.inject(request.documentElement());
        check(stream.iqs.size() == 1, "Missing version reply");
        QDomDocument reply;
        check(XMLHelper::parseDocument(reply, stream.iqs.first()), "Invalid version reply");
        const auto query = reply.documentElement().firstChildElement(QStringLiteral("query"));
        const auto software = query.firstChildElement(QStringLiteral("version"));
        const auto os = query.firstChildElement(QStringLiteral("os"));
        check(!software.isNull() && software.text().isEmpty(), "Missing or nonempty version");
        check(os.isNull() == expected.isEmpty() && os.text() == expected, "Unexpected OS disclosure or spacing");
    };
    verify({}, {}, {});
    verify(QStringLiteral(" "), QStringLiteral("  "), {});
    verify(QStringLiteral("Linux"), {}, QStringLiteral("Linux"));
    verify({}, QStringLiteral("6"), QStringLiteral("6"));
    verify(QStringLiteral("Windows "), QStringLiteral(" 11"), QStringLiteral("Windows 11"));
}

static void exerciseCapsAnnouncements()
{
    TestConnector connector;
    TestStream stream(&connector);
    Client client;
    StreamMethod method;
    const auto flush = [] { QCoreApplication::processEvents(); };
    client.connectToStream(&stream, Jid(QStringLiteral("bob@example.test/device")));
    client.capsManager()->setEnabled(true);
    client.setCaps(CapsSpec(QStringLiteral("https://example.test/caps"), QCryptographicHash::Sha1));
    int localPresence = 0;
    QObject::connect(&client, &Client::resourceAvailable, &client,
                     [&](const Jid &, const Resource &) { ++localPresence; });
    flush();
    check(stream.presences.isEmpty(), "Capabilities announced before initial presence");
    client.setPresence(Status(Status::Online, QStringLiteral("test status"), 42));
    check(stream.presences.size() == 1, "Initial presence missing");
    const auto initial = client.caps();
    const auto readXml = [](const QString &xml) {
        QDomDocument doc;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        check(bool(doc.setContent(xml, QDomDocument::ParseOption::UseNamespaceProcessing)), "Cannot parse captured stanza");
#else
        check(doc.setContent(xml, true), "Cannot parse captured stanza");
#endif
        return doc;
    };
    const auto requestDisco = [&](const QString &node, const Jid &peer) {
        QDomDocument request;
        auto iq = request.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("iq"));
        request.appendChild(iq);
        iq.setAttribute(QStringLiteral("type"), QStringLiteral("get"));
        iq.setAttribute(QStringLiteral("from"), peer.full());
        iq.setAttribute(QStringLiteral("id"), QStringLiteral("caps-query"));
        auto query = request.createElementNS(QStringLiteral("http://jabber.org/protocol/disco#info"),
                                             QStringLiteral("query"));
        query.setAttribute(QStringLiteral("node"), node);
        iq.appendChild(query);
        const auto before = stream.iqs.size();
        stream.inject(iq);
        check(stream.iqs.size() == before + 1, "Missing caps disco reply");
        return readXml(stream.iqs.last());
    };
    const auto checkDisco = [&](const QString &presenceXml, const Jid &peer) {
        const auto presence = readXml(presenceXml);
        const auto advertised = CapsSpec::fromXml(presence.documentElement().firstChildElement(QStringLiteral("c")));
        check(advertised.isValid(), "Presence has no valid capabilities");
        const auto reply = requestDisco(advertised.flatten(), peer);
        const auto result = reply.documentElement();
        check(result.attribute(QStringLiteral("type")) == QLatin1String("result")
                  && result.attribute(QStringLiteral("id")) == QLatin1String("caps-query"),
              "Advertised caps node rejected");
        const auto disco = DiscoItem::fromDiscoInfoResult(result.firstChildElement(QStringLiteral("query")));
        check(disco.node() == advertised.flatten() && disco.capsHash(*advertised.hashAlgorithm()) == advertised.version(),
              "Disco payload does not match advertised caps");
        return advertised;
    };
    const Jid peer(QStringLiteral("alice@example.test/device"));
    const auto initialPresence = stream.presences.last();
    checkDisco(initialPresence, peer);
    const auto unknown = requestDisco(QStringLiteral("https://example.test/caps#unknown"), peer);
    check(unknown.documentElement().attribute(QStringLiteral("type")) == QLatin1String("error")
              && !unknown.documentElement().firstChildElement(QStringLiteral("error"))
                     .firstChildElement(QStringLiteral("item-not-found")).isNull(),
          "Unknown caps node did not produce an IQ error");
    check(client.encryptionManager()->registerMethod(&method), "Cannot register test caps method");
    const Features features(QStringList { QStringLiteral("urn:test:app") });
    client.setFeatures(features);
    client.setFeatures(features);
    checkDisco(initialPresence, peer); // Before the deferred publication runs.
    flush();
    check(stream.presences.size() == 2, "Capabilities were not coalesced into one presence");
    check(client.caps() != initial, "Capabilities hash did not change");
    check(stream.presences.last().contains(QStringLiteral("test status"))
              && stream.presences.last().contains(QStringLiteral("42")), "Capabilities refresh lost user status");
    check(localPresence == 1, "Capabilities refresh synthesized local presence");
    client.setFeatures(features);
    flush();
    check(stream.presences.size() == 2, "Unchanged capabilities were announced");
    checkDisco(stream.presences.last(), peer);
    checkDisco(initialPresence, peer);

    // Join before the pending caps publication; directed presence must already
    // have the new hash, and the subsequent flush must not duplicate it.
    client.encryptionManager()->unregisterMethod(&method);
    const Jid occupant(QStringLiteral("room@conference.example.test/Bob"));
    const Jid roomPeer(QStringLiteral("room@conference.example.test/Alice"));
    check(client.groupChatJoin(occupant.domain(), occupant.node(), occupant.resource()),
          "Could not join caps test MUC");
    check(stream.presences.size() == 3, "MUC join presence missing");
    const auto joinCaps = checkDisco(stream.presences.last(), roomPeer);
    check(joinCaps != initial && joinCaps != checkDisco(stream.presences.at(1), peer),
          "Join used stale capabilities");
    {
        QDomDocument doc;
        auto presence = doc.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("presence"));
        doc.appendChild(presence);
        presence.setAttribute(QStringLiteral("from"), occupant.full());
        auto user = doc.createElementNS(QStringLiteral("http://jabber.org/protocol/muc#user"), QStringLiteral("x"));
        auto status = doc.createElementNS(user.namespaceURI(), QStringLiteral("status"));
        status.setAttribute(QStringLiteral("code"), QStringLiteral("110"));
        user.appendChild(status);
        presence.appendChild(user);
        stream.inject(presence);
    }
    flush();
    check(stream.presences.size() == 4, "Pending publication duplicated MUC join or missed broadcast");
    check(checkDisco(stream.presences.last(), peer) == joinCaps, "Broadcast and MUC caps differ");
    client.groupChatSetStatus(occupant.domain(), occupant.node(), Status(Status::Away, QStringLiteral("room status"), 7));
    check(stream.presences.size() == 5, "MUC status presence missing");
    client.setFeatures({});
    flush();
    check(stream.presences.size() == 7, "Caps change did not refresh broadcast and MUC once");
    const auto roomUpdateDoc = readXml(stream.presences.last());
    const auto roomUpdate = roomUpdateDoc.documentElement();
    check(roomUpdate.attribute(QStringLiteral("to")) == occupant.full()
              && roomUpdate.firstChildElement(QStringLiteral("status")).text() == QLatin1String("room status")
              && roomUpdate.firstChildElement(QStringLiteral("priority")).text() == QLatin1String("7")
              && roomUpdate.firstChildElement(QStringLiteral("x")).isNull(),
          "Caps refresh changed room status or repeated join");
    check(checkDisco(stream.presences.last(), roomPeer) == checkDisco(stream.presences.at(5), peer),
          "MUC refresh advertised different capabilities");
    client.groupChatLeave(occupant.domain(), occupant.node());
    client.setPresence(Status(Status::Offline));
    const auto count = stream.presences.size();
    client.setFeatures(features);
    flush();
    check(stream.presences.size() == count, "Capabilities update sent presence after logout");
}

// Inspect the actual ClientHello rather than the certificate matching state.
// QCA providers without TLS support cannot exercise the wire format.
static void exerciseXmppSni()
{
    const auto provider = QStringLiteral("qca-ossl");
    if (!QCA::isSupported("tls", provider)) {
        qInfo("Skipping SNI check without qca-ossl");
        return;
    }
    QCA::TLS tls(nullptr, provider);
    QCATLSHandler handler(&tls);
    handler.setXMPPCertCheck(true);
    QByteArray hello;
    QEventLoop loop;
    QObject::connect(&handler, &TLSHandler::readyReadOutgoing, &loop, [&](const QByteArray &data, int) {
        hello += data;
        loop.quit();
    });
    const QByteArray domain("chat.example.test");
    handler.startClient(QString::fromLatin1(domain));
    if (hello.isEmpty()) {
        QTimer::singleShot(3000, &loop, &QEventLoop::quit);
        loop.exec();
    }
    // server_name extension, list length, host_name type and name length.
    QByteArray extension;
    QDataStream stream(&extension, QIODevice::WriteOnly);
    stream << quint16(0) << quint16(domain.size() + 5) << quint16(domain.size() + 3) << quint8(0)
           << quint16(domain.size());
    extension += domain;
#if QCA_VERSION >= QCA_VERSION_CHECK(3, 5, 4)
    if (tls.supportsFeature(QCA::TLSFeature::ClientALPN))
        check(hello.contains(QByteArray::fromHex("0010000e000c0b") + "xmpp-client"), "Missing XMPP client ALPN");
#endif
    check(hello.contains(extension), "XMPP certificate checking suppressed the service domain in TLS SNI");
}

int main(int argc, char **argv)
{
    QCoreApplication  app(argc, argv);
    QCA::Initializer qca;
    exerciseXmppSni();
    exerciseVersionReplies();
    exerciseCapsAnnouncements();
    exerciseOutgoingStreamChange();
    EncryptionManager manager;
    StreamMethod      method;
    check(manager.registerMethod(&method), "Cannot register stream method");
    check(manager.methods().count(method.id()) == 1, "Default registry query returned no methods");
    check(manager.availability(method.id(), Jid(QStringLiteral("online@example.test")))
              == EncryptionMethod::Availability::Available,
          "Registered method availability failed");
    check(manager.availability(method.id(), Jid(QStringLiteral("unsupported@example.test")))
              == EncryptionMethod::Availability::Unavailable,
          "Method-specific availability was ignored");
    check(manager.availability(QStringLiteral("missing"), Jid(QStringLiteral("online@example.test")))
              == EncryptionMethod::Availability::Unavailable,
          "Missing method was treated as available");
    const auto signalingAndStream
        = EncryptionMethod::Capabilities(EncryptionMethod::XmppStanza | EncryptionMethod::DataStream);
    check(manager.methods(signalingAndStream).count(method.id()) == 1,
          "Method supporting all required capabilities was not selected");
    check(manager.methods(EncryptionMethod::XmppStanza | EncryptionMethod::DataMessage).empty(),
          "Registry selected a method supporting only part of the required capabilities");

    // The host owns peer sessions: different resources may use different
    // sessions, and Iris never resolves or caches them by JID.
    {
        TestConnector connector;
        TestStream stream(&connector);
        Client       client;
        client.connectToStream(&stream, Jid(QStringLiteral("bob@example.test/device")));
        StreamMethod registeredMethod;
        check(client.encryptionManager()->registerMethod(&registeredMethod),
              "Could not register a peer-specific method");
        const Jid         peerA(QStringLiteral("alice@example.test/desktop"));
        const Jid         peerB(QStringLiteral("alice@example.test/mobile"));
        EncryptionContext peerAContext;
        peerAContext.recipients = { peerA };
        EncryptionContext peerBContext;
        peerBContext.recipients = { peerB };
        auto *sessionA = client.encryptionManager()->startSession(registeredMethod.id(), EncryptionMethod::XmppStanza,
                                                                  peerAContext);
        auto *sessionB = client.encryptionManager()->startSession(registeredMethod.id(), EncryptionMethod::XmppStanza,
                                                                  peerBContext);
        check(sessionA && sessionB && sessionA != sessionB, "Separate host-owned peer sessions were not created");

        QDomDocument testDoc;
        auto         testStanza = testDoc.createElement(QStringLiteral("message"));
        testDoc.appendChild(testStanza);
        EncryptionContext operation;
        operation.options.insert(QStringLiteral("perMessage"), QStringLiteral("first"));
        operation.replyTo           = EncryptionMetadata {};
        operation.replyTo->methodId = registeredMethod.id();
        auto *session               = dynamic_cast<StreamSession *>(sessionA);
        check(session, "Test session implementation not returned");
        check(await(sessionA->encrypt(testStanza, operation))->success(),
              "The peer session could not encrypt its first stanza");
        check(session->lastContext.options.value(QStringLiteral("perMessage")).toString() == QStringLiteral("first")
                  && session->lastContext.replyTo.has_value()
                  && session->lastContext.recipients == QList<Jid> { peerA },
              "The per-stanza context or bound peer was lost");
        check(await(sessionA->decrypt(testStanza))->success() && session->stanzaCalls == 2,
              "The host-owned session was not reused for incoming messages");
        check(!session->lastContext.options.contains(QStringLiteral("perMessage"))
                  && !session->lastContext.replyTo.has_value(),
              "An earlier stanza's context leaked into the next operation");

        // Explicit session calls reuse that session. Selecting only a method
        // creates a separate one-shot session and never consults host state.
        Message draft(peerA);
        draft.setRtt(Rtt::Event::New, 1, { { Rtt::Kind::Insert, U"private", {}, 1 } });
        const auto beforeRtt = session->stanzaCalls;
        const auto draftStanza = draft.toStanza(&stream);
        EncryptionContext fullContent;
        fullContent.requireFullContent = true;
        check(!await(sessionA->encrypt(draftStanza.element(), fullContent))->success()
                  && session->stanzaCalls == beforeRtt,
              "Full-content RTT reached a body-only session");
        check(!await(client.sendMessageEncrypted(draft, sessionA))->success()
                  && session->stanzaCalls == beforeRtt && stream.messages == 0,
              "Message convenience API lost the full-content requirement");
        Message original;
        original.setBody(QStringLiteral("private quote"));
        Forwarding quote;
        quote.setType(Forwarding::ForwardedMessage);
        quote.setMessage(original);
        Message forwarded(peerA);
        forwarded.setForwarded(quote);
        check(!await(client.sendMessageEncrypted(forwarded, sessionA))->success()
                  && session->stanzaCalls == beforeRtt && stream.messages == 0,
              "Forwarded text reached a body-only encryption provider");
        registeredMethod.fullContent = true;
        check(await(sessionA->encrypt(draftStanza.element(), fullContent))->success()
                  && session->lastContext.requireFullContent && stream.messages == 0,
              "Explicit encryption lost full-content policy or unexpectedly sent the message");
        const int previousCalls = session->stanzaCalls;
        check(await(client.sendEncrypted(testStanza, sessionA))->success() && session->stanzaCalls == previousCalls + 1,
              "Explicitly bound outgoing encryption did not reuse its session");
        check(await(client.sendEncrypted(testStanza, registeredMethod.id(), peerBContext))->success()
                  && session->stanzaCalls == previousCalls + 1,
              "Method-only encryption unexpectedly reused a host-owned session");

        // The host, not Client, controls when peer sessions are retired.
        client.close();
        check(!sessionA->isClosing() && !sessionB->isClosing(), "Client retired host-owned sessions on disconnect");
        sessionA->close();
        check(sessionA->isClosing() && !sessionB->isClosing(),
              "Retiring one peer session affected a different resource");
        sessionB->close();
    }

    // Two concurrent stanza jobs must retain their own immutable operation
    // contexts even though they run through the same long-lived session.
    ConcurrentContextSession concurrent;
    EncryptionContext        firstContext;
    firstContext.options.insert(QStringLiteral("operation"), QStringLiteral("first"));
    EncryptionContext secondContext;
    secondContext.options.insert(QStringLiteral("operation"), QStringLiteral("second"));
    QDomDocument concurrentDocument;
    auto         concurrentMessage = concurrentDocument.createElement(QStringLiteral("message"));
    concurrentDocument.appendChild(concurrentMessage);
    auto *firstJob  = concurrent.encrypt(concurrentMessage, firstContext);
    auto *secondJob = concurrent.encrypt(concurrentMessage, secondContext);
    check(!firstJob->isFinished() && !secondJob->isFinished(), "Concurrent stanza jobs were unexpectedly synchronous");
    check(await(firstJob)->success() && await(secondJob)->success()
              && firstJob->metadata().details.value(QStringLiteral("operation")).toString() == QStringLiteral("first")
              && secondJob->metadata().details.value(QStringLiteral("operation")).toString() == QStringLiteral("second")
              && concurrent.context().options.isEmpty(),
          "Concurrent encrypted operations shared mutable stanza context");

    // Jingle can use one encryption session both for signaling XML and for payload chunks.
    auto *tx = manager.startSession(
        method.id(), EncryptionMethod::Capabilities(EncryptionMethod::XmppStanza | EncryptionMethod::DataStream));
    check(tx != nullptr, "Cannot start combined signaling/stream session");
    QDomDocument doc;
    auto         signaling = doc.createElement(QStringLiteral("jingle"));
    doc.appendChild(signaling);
    auto *signaled = await(tx->encrypt(signaling));
    check(signaled->success() && signaled->stanza().tagName() == QLatin1String("jingle"),
          "Shared session cannot protect signaling");
    auto *first = tx->encryptChunk(QByteArray("ab"));
    check(!first->isFinished() && tx->hasActiveOperations(), "Expected an active asynchronous chunk");
    auto *overlap = tx->encryptChunk(QByteArray("cd"));
    check(overlap->isFinished() && !overlap->success(), "Overlapping chunks accepted");
    auto *wrongDirection = tx->decryptChunk(QByteArray("ab"));
    check(wrongDirection->isFinished() && !wrongDirection->success(), "Direction switch accepted");
    check(await(first)->success() && first->data() == "AB" && !tx->hasActiveOperations(),
          "First chunk failed or left the session active");
    auto *last = await(tx->encryptChunk(QByteArray("cd"), true));
    check(last->success() && last->data() == "CDTAG", "Final encryption chunk failed");
    check(!tx->encryptChunk(QByteArray("extra"))->success(), "Finalized stream reused");
    tx->close();

    auto *rx    = manager.startSession(method.id(), EncryptionMethod::DataStream);
    auto *plain = await(rx->decryptChunk(QByteArray("AB")));
    check(plain->success() && plain->data() == "ab", "Intermediate decryption failed");
    auto *tampered = await(rx->decryptChunk(QByteArray("CDbad"), true));
    check(!tampered->success() && tampered->error() == EncryptionJob::Error::AuthenticationFailed,
          "Tampered final tag accepted");
    check(!rx->decryptChunk(QByteArray("TAG"), true)->success(), "Failed stream reused");
    rx->close();

    auto *ok       = manager.startSession(method.id(), EncryptionMethod::DataStream);
    auto *verified = await(ok->decryptChunk(QByteArray("XYZTAG"), true));
    check(verified->success() && verified->data() == "xyz", "Valid stream not finalized");
    ok->close();

    auto *stanzaOnly = manager.startSession(method.id(), EncryptionMethod::XmppStanza);
    check(stanzaOnly != nullptr, "Stanza-only session not created");
    EncryptionContext fullContent;
    fullContent.requireFullContent = true;
    auto *unsupportedContent       = await(stanzaOnly->encrypt(signaling, fullContent));
    check(!unsupportedContent->success() && unsupportedContent->error() == EncryptionJob::Error::Unsupported
              && static_cast<StreamSession *>(stanzaOnly)->stanzaCalls == 0,
          "Full-content stanza reached a backend without the required capability");
    QDomDocument raw;
    auto message = raw.createElement(QStringLiteral("message"));
    raw.appendChild(message);
    auto extension = raw.createElementNS(QStringLiteral("urn:example:sensitive"), QStringLiteral("payload"));
    message.appendChild(extension);
    auto *rejected = await(stanzaOnly->encrypt(message, fullContent));
    check(!rejected->success() && static_cast<StreamSession *>(stanzaOnly)->stanzaCalls == 0,
          "Explicit full-content requirement reached a body-only backend");
    auto *decrypted = await(stanzaOnly->decrypt(message));
    check(decrypted->success() && !decrypted->metadata().fullContentAuthenticated,
          "Raw decryption incorrectly claims extension authentication");
    auto *wrongCapability = stanzaOnly->encryptChunk(QByteArray("plain"));
    check(wrongCapability->isFinished() && !wrongCapability->success(),
          "Stream operation accepted on a stanza-only session");
    // A long-lived ordinary chat session observes the method's current
    // capability, while an explicit session requirement cannot be downgraded.
    method.fullContent = true;
    check(await(stanzaOnly->encrypt(signaling, fullContent))->success()
              && static_cast<StreamSession *>(stanzaOnly)->lastContext.requireFullContent,
          "Current full-content capability was not used for an existing session");
    auto *fullSession = manager.startSession(method.id(), EncryptionMethod::XmppStanza | EncryptionMethod::FullContent);
    check(fullSession && await(fullSession->encrypt(signaling))->success()
              && static_cast<StreamSession *>(fullSession)->lastContext.requireFullContent,
          "Requested full-content capability did not enforce the session requirement");
    method.fullContent = false;
    check(!await(stanzaOnly->encrypt(signaling, fullContent))->success()
              && !await(fullSession->encrypt(signaling))->success(),
          "Session retained a stale full-content capability");
    fullSession->close();
    stanzaOnly->close();
    check(!manager.startSession(method.id(), EncryptionMethod::DataMessage),
          "Unsupported data-message capability accepted");
    // Methods also create short-lived sessions directly (e.g. OMEMO for Jingle elements).
    // They must retain the same public encrypt() API without a registry-owned session.
    auto *directSession = method.startSession(EncryptionMethod::XmppStanza, {});
    check(directSession != nullptr, "Direct method session creation failed");
    auto *directResult = await(directSession->encrypt(signaling));
    check(directResult->success(), "Direct method session encryption failed");
    directSession->close();

    auto *registrySession = manager.startSession(method.id(), EncryptionMethod::DataStream);
    check(registrySession != nullptr, "Manager failed to create a session for unload test");
    manager.unregisterMethod(&method);
    check(registrySession->isClosing(), "Unregistering a method did not close its sessions");
    check(!registrySession->encryptChunk(QByteArray("more"))->success(), "A closed session accepted another operation");
    exerciseSelfDelivery();
    exercisePendingIncomingCancellation();
    qInfo("Stream session routing, pending-job cancellation and final authentication passed");
    return 0;
}
