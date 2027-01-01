// SPDX-License-Identifier: LGPL-2.1-or-later
// Real PEP, Carbons and MAM through three independent XMPP connections.
#include <iris/xmpp.h>
#include <iris/xmpp_carbons.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_forwarding.h>
#include <iris/xmpp_mamtask.h>
#include <iris/xmpp_message.h>
#include <iris/xmpp_omemo.h>
#ifdef IRIS_ENABLE_PQOMEMO
#include <iris/xmpp_pqomemo.h>
#endif
#include <iris/xmpp_serverinfomanager.h>
#include <iris/xmpp_status.h>
#include <iris/xmpp_tasks.h>
#include <iris/xmpp_xmlcommon.h>

#include <QtCrypto>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QDomDocument>
#include <QEventLoop>
#include <QHash>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <functional>
#include <memory>

using namespace XMPP;

namespace {
void require(bool condition, const QString &message)
{
    if (!condition)
        qFatal("%s", qPrintable(message));
}

// The test driver runs sequential steps from main(), never from a protocol
// callback. Wait for the relevant signal, with a deadline, not a fixed sleep.
template<typename Sender, typename Signal, typename Predicate>
void await(Sender *sender, Signal signal, Predicate done, const QString &step)
{
    if (done())
        return;
    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(sender, signal, &loop, [&] {
        if (done())
            loop.quit();
    });
    deadline.start(20000);
    loop.exec();
    require(done(), QStringLiteral("Timed out: ") + step);
}

void awaitJob(EncryptionJob *job, const QString &step)
{
    require(job != nullptr, step + QStringLiteral(": no job"));
    await(job, &EncryptionJob::finished, [job] { return job->isFinished(); }, step);
}

void succeeded(EncryptionJob *job, const QString &step)
{
    awaitJob(job, step);
    require(job->success(), step + QStringLiteral(": ") + job->errorString());
    job->deleteLater();
}

class Endpoint final : public QObject {
    Q_OBJECT
public:
    Endpoint(const QString &address, const QString &password,
             const MemoryOmemoStorage &savedStorage = {}, const MemoryEncryptionTrustStorage &savedTrust = {},
             OmemoProtocols profiles = OmemoProtocol::Omemo2 | OmemoProtocol::Legacy)
        : jid(address), storage(savedStorage), trust(savedTrust), password_(password)
    {
        omemo = new OmemoEncryption(&client, &storage, &trust, profiles, nullptr);
        client.setIncomingEncryptedStanzaHandler([this](const QDomElement &stanza, const QString &method,
                                                        const EncryptionContext &context,
                                                        Client::EncryptionSessionPurpose purpose) {
            const Jid from(stanza.attribute(QStringLiteral("from")));
            const Jid to(stanza.attribute(QStringLiteral("to")));
            const auto encrypted = stanza.firstChildElement(QStringLiteral("encrypted"));
            const auto header = encrypted.firstChildElement(QStringLiteral("header"));
            const auto keys = header.elementsByTagName(QStringLiteral("key"));
            QStringList recipients;
            for (int i = 0; i < keys.size(); ++i) {
                const auto key = keys.at(i).toElement();
                recipients.append(key.parentNode().toElement().attribute(QStringLiteral("jid"))
                                  + QLatin1Char('/') + key.attribute(QStringLiteral("rid")));
            }
            qInfo().noquote() << "OMEMO_IN" << jid.full() << "own=" << omemo->ownDeviceId()
                              << from.full() << to.full() << "type=" << stanza.attribute(QStringLiteral("type"))
                              << "id=" << stanza.attribute(QStringLiteral("id"))
                              << "purpose=" << int(purpose) << "sid=" << header.attribute(QStringLiteral("sid"))
                              << "payload=" << !encrypted.firstChildElement(QStringLiteral("payload")).isNull()
                              << "recipients=" << recipients.join(QLatin1Char(','));
            const Jid peer = purpose == Client::EncryptionSessionPurpose::Carbon && from.bare() == jid.bare()
                ? to : from;
            const auto key = method + QLatin1Char('|') + peer.full();
            auto *session = sessions.value(key).data();
            if (!session || session->isClosing()) {
                EncryptionContext base;
                base.recipients = { peer };
                session = client.encryptionManager()->startSession(method, EncryptionMethod::XmppStanza, base);
                sessions.insert(key, session);
            }
            return session ? session->decrypt(stanza, context) : nullptr;
        });
        connect(&client, &Client::messageReceived, this, [this](const Message &message) {
            const auto inner = message.displayMessage();
            if (inner.id().startsWith(QLatin1String("ci-omemo-"))) {
                messages[inner.id()].append(message);
                emit changed();
            }
        });
        connect(&client, &Client::stanzaDecryptionFailed, this,
                [this](const QString &, const Jid &peer, EncryptionJob::Error code, const QString &error,
                       const EncryptionMetadata &) {
                    qFatal("%s: decryption failure for %s (%d): %s", qPrintable(jid.full()),
                           qPrintable(peer.full()), int(code), qPrintable(error));
                });
        // Record only the direction, IQ type, node and target. Never print
        // bundle material, ciphertext, credentials or message bodies.
        connect(&client, &Client::stanzaElementOutgoing, this, [this](QDomElement &stanza) {
            if (stanza.tagName() == QLatin1String("message")) {
                const auto encrypted = stanza.firstChildElement(QStringLiteral("encrypted"));
                const auto id = stanza.attribute(QStringLiteral("id"));
                if (!encrypted.isNull() && id.startsWith(QLatin1String("ci-omemo-"))) {
                    const auto keys = encrypted.elementsByTagName(QStringLiteral("key"));
                    QSet<uint32_t> recipients;
                    for (int i = 0; i < keys.size(); ++i) {
                        bool ok = false;
                        const auto rid = keys.at(i).toElement().attribute(QStringLiteral("rid")).toUInt(&ok);
                        require(ok && rid != 0, QStringLiteral("Invalid encrypted recipient ID"));
                        recipients.insert(rid);
                    }
                    wireRecipients.insert(id, recipients);
                    if (id.startsWith(QLatin1String("ci-omemo-mixed-"))) {
                        require(!mixedWire.contains(id), QStringLiteral("Multiple stanzas for one mixed message"));
                        QDomDocument copy;
                        copy.appendChild(copy.importNode(stanza, true));
                        mixedWire.insert(id, copy);
                    }
                }
                if (!encrypted.isNull() && encrypted.firstChildElement(QStringLiteral("payload")).isNull()) {
                    require(!stanza.firstChildElement(QStringLiteral("no-copy")).isNull()
                                && !stanza.firstChildElement(QStringLiteral("private")).isNull(),
                            QStringLiteral("Device-specific OMEMO protocol message permits Carbons"));
                    const auto target = stanza.attribute(QStringLiteral("to"));
                    const auto header = encrypted.firstChildElement(QStringLiteral("header"));
                    qInfo().noquote() << "OMEMO_CONTROL" << jid.full() << target
                                      << "sid=" << header.attribute(QStringLiteral("sid"));
                    controlTargets.append(target);
                    emit changed();
                }
            }
            if (stanza.tagName() != QLatin1String("iq"))
                return;
            const auto pubsub = stanza.firstChildElement(QStringLiteral("pubsub"));
            for (auto child = pubsub.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
                const auto node = child.attribute(QStringLiteral("node"));
                if (node.startsWith(OmemoEncryption::namespaceUri())
                    || node.startsWith(OmemoEncryption::legacyNamespaceUri())) {
                    const auto key = stanza.attribute(QStringLiteral("type")) + QLatin1Char(' ')
                        + child.tagName() + QLatin1Char(' ') + stanza.attribute(QStringLiteral("to"))
                        + QLatin1Char(' ') + node;
                    ++pepRequests[key];
                }
            }
        });
        connect(omemo, &OmemoEncryption::warning, this,
                [this](const QString &warning) { qWarning() << jid.resource() << warning; });
    }

    ~Endpoint() override
    {
        client.setIncomingEncryptedStanzaHandler({});
        if (stream_) {
            client.close();
            delete stream_;
        }
        delete connector_;
        delete omemo;
    }

    void connectAndSetUp(bool classical = true)
    {
        connector_ = new AdvancedConnector;
        connector_->setOptHostPort(QStringLiteral("127.0.0.1"), 5222);
        connector_->setOptSSL(false);
        stream_ = new ClientStream(connector_, nullptr);
        stream_->setAllowPlain(ClientStream::AllowPlain);
        stream_->setRequireMutualAuth(false);
        stream_->setCompress(false);
        stream_->setNoopTime(0);
        connect(stream_, &ClientStream::needAuthParams, this, [this](bool user, bool pass, bool realm) {
            if (user)
                stream_->setUsername(jid.node());
            if (pass)
                stream_->setPassword(password_);
            if (realm)
                stream_->setRealm(jid.domain());
            stream_->continueAfterParams();
        });
        connect(stream_, &ClientStream::warning, this, [this](int) { stream_->continueAfterWarning(); });
        connect(stream_, &Stream::error, this, [this](int error) {
            qFatal("%s: stream error %d", qPrintable(jid.full()), error);
        });
        connect(stream_, &ClientStream::authenticated, this, [this] {
            require(stream_->jid().full() == jid.full(), QStringLiteral("Unexpected bound JID"));
            client.start(jid.domain(), jid.node(), password_, jid.resource());
            client.setCaps(CapsSpec(QStringLiteral("https://iris-ci.local/omemo"), QCryptographicHash::Sha1));
            if (client.isSessionRequired()) {
                auto *task = new JT_Session(client.rootTask());
                connect(task, &Task::finished, this, [this, task] {
                    require(task->success(), QStringLiteral("Session establishment failed"));
                    ready_ = true;
                    emit changed();
                });
                task->go(true);
            } else {
                ready_ = true;
                emit changed();
            }
        });
        client.connectToServer(stream_, jid);
        await(this, &Endpoint::changed, [this] { return ready_; }, jid.full() + QStringLiteral(" authentication"));
        // ServerInfoManager starts account disco after the roster result.
        // Follow the production login sequence before deciding PEP options.
        bool rosterFinished = false;
        const auto rosterConnection = connect(&client, &Client::rosterRequestFinished, this,
                                              [&](bool ok, int, const QString &error) {
            require(ok, QStringLiteral("Roster request failed: ") + error);
            rosterFinished = true;
        });
        client.rosterRequest(false);
        await(&client, &Client::rosterRequestFinished, [&] { return rosterFinished; },
              jid.full() + QStringLiteral(" roster"));
        disconnect(rosterConnection);
        auto *disco = client.serverInfoManager();
        await(disco, &ServerInfoManager::accountDiscoveryFinished,
              [disco] {
                  return disco->accountDiscovery() == ServerInfoManager::AccountDiscovery::Succeeded
                      || disco->accountDiscovery() == ServerInfoManager::AccountDiscovery::Failed;
              }, jid.full() + QStringLiteral(" account discovery"));
        require(disco->accountDiscovery() == ServerInfoManager::AccountDiscovery::Succeeded && disco->hasPEP(),
                QStringLiteral("Prosody account PEP discovery failed"));
        client.setPresence(Status());
        if (!classical)
            return;
        succeeded(omemo->setUp(jid.resource()), jid.full() + QStringLiteral(" OMEMO publication"));
        // Refresh caps after publication just as the application does.
        client.setPresence(Status());
        qInfo() << "OMEMO_READY" << jid.full() << omemo->ownDeviceId() << int(omemo->readyProtocols());
        dumpPep(QStringLiteral("setup"));
    }

    void carbons(bool enabled)
    {
        auto *manager = client.carbonsManager();
        manager->setEnabled(enabled);
        await(manager, &CarbonsManager::finished, [=] { return manager->isEnabled() == enabled; },
              jid.full() + QStringLiteral(" Carbons"));
    }

    void send(const Endpoint &recipient, const QString &profile, const QString &id, bool requestReceipt = false)
    {
        Message message;
        message.setType(Message::Type::Chat);
        message.setFrom(jid);
        message.setTo(recipient.jid);
        message.setId(id);
        message.setBody(QStringLiteral("Integration text ") + id);
        if (requestReceipt)
            message.setMessageReceipt(ReceiptRequest);
        EncryptionContext context;
        context.recipients = { recipient.jid.withResource({}) };
#ifdef IRIS_ENABLE_PQOMEMO
        if (profile == QLatin1String("pqomemo")) {
            succeeded(client.sendMessageEncrypted(message, PqOmemoEncryption::namespaceUri(), context), id);
            return;
        }
#endif
        if (!profile.isEmpty())
            context.options.insert(QStringLiteral("omemoProtocol"), profile);
        succeeded(client.sendMessageEncrypted(message, OmemoEncryption::methodId(), context), id);
    }

    void expect(const QString &id, Forwarding::Type forwarding)
    {
        await(this, &Endpoint::changed, [&] { return messages.contains(id); }, jid.full() + QLatin1Char(' ') + id);
        require(messages.value(id).size() == 1, QStringLiteral("Duplicate application delivery: ") + id);
        const auto message = messages.value(id).first();
        const auto inner = message.displayMessage();
        require(inner.wasEncrypted() && inner.body() == QStringLiteral("Integration text ") + id,
                QStringLiteral("Incorrect decoded message: ") + id);
        require(message.forwarded().type() == forwarding,
                QStringLiteral("Incorrect forwarding type: ") + id);
    }

    void expectMixed(const QString &id, const QSet<uint32_t> &modern, const QSet<uint32_t> &legacy)
    {
        const auto wire = mixedWire.value(id).documentElement();
        require(!wire.isNull() && wire.firstChildElement(QStringLiteral("body")).isNull(),
                QStringLiteral("Missing mixed stanza or exposed body"));
        QSet<QString> profiles;
        for (auto block = wire.firstChildElement(QStringLiteral("encrypted")); !block.isNull();
             block = block.nextSiblingElement(QStringLiteral("encrypted"))) {
            const auto ns = block.namespaceURI();
            require(!profiles.contains(ns) && !block.firstChildElement(QStringLiteral("payload")).isNull(),
                    QStringLiteral("Repeated profile or missing payload"));
            profiles.insert(ns);
            QSet<uint32_t> ids;
            const auto keys = block.elementsByTagName(QStringLiteral("key"));
            for (int i = 0; i < keys.size(); ++i)
                ids.insert(keys.at(i).toElement().attribute(QStringLiteral("rid")).toUInt());
            require(ids.size() == keys.size()
                        && ids == (ns == OmemoEncryption::namespaceUri() ? modern : legacy),
                    QStringLiteral("Unexpected device assignment in ") + id + QLatin1Char(' ') + ns);
        }
        require(profiles == QSet<QString>{OmemoEncryption::namespaceUri(), OmemoEncryption::legacyNamespaceUri()},
                QStringLiteral("Expected both OMEMO profiles"));
    }

    void expectRecipients(const QString &id, const QSet<uint32_t> &included, const QSet<uint32_t> &excluded = {})
    {
        require(wireRecipients.contains(id), QStringLiteral("Missing encrypted wire stanza: ") + id);
        const auto recipients = wireRecipients.value(id);
        for (auto rid : included)
            require(recipients.contains(rid), QStringLiteral("Missing recipient device: ") + QString::number(rid));
        for (auto rid : excluded)
            require(!recipients.contains(rid), QStringLiteral("Unexpected recipient device: ") + QString::number(rid));
    }

    bool activeDevice(const Jid &owner, OmemoProtocol protocol, uint32_t id) const
    {
        for (const auto &device : omemo->devices(owner))
            if (device.protocol == protocol && device.id == id && device.active)
                return true;
        return false;
    }

    void expectControlTo(const Endpoint &recipient)
    {
        await(this, &Endpoint::changed, [this] { return !controlTargets.isEmpty(); },
              jid.full() + QStringLiteral(" OMEMO acknowledgement"));
        require(controlTargets.first() == recipient.jid.full(),
                QStringLiteral("Acknowledgement lost source resource: ") + controlTargets.first());
    }

    void dumpPep(const QString &phase)
    {
        for (auto i = pepRequests.cbegin(); i != pepRequests.cend(); ++i)
            qInfo().noquote() << "PEP_COUNT" << phase << jid.full() << i.value() << i.key();
        pepRequests.clear();
    }

    Jid jid;
    MemoryOmemoStorage storage;
    MemoryEncryptionTrustStorage trust;
    Client client;
    OmemoEncryption *omemo = nullptr;
    QHash<QString, QList<Message>> messages;

signals:
    void changed();

private:
    QString password_;
    AdvancedConnector *connector_ = nullptr;
    ClientStream *stream_ = nullptr;
    bool ready_ = false;
    QHash<QString, QPointer<EncryptedSession>> sessions;
    QMap<QString, int> pepRequests;
    QHash<QString, QSet<uint32_t>> wireRecipients;
    QHash<QString, QDomDocument> mixedWire;
    QStringList controlTargets;
};

void replayArchive(Endpoint &phone, const Endpoint &bob, const QString &first, const QString &second)
{
    MAMTask task(phone.client.rootTask());
    task.setArchiveFeatures(phone.client.serverInfoManager()->accountFeatures());
    task.get(bob.jid.withResource({}), QDateTime(), QDateTime(), false, 40, 40, false, false);
    bool finished = false;
    QObject::connect(&task, &Task::finished, &task, [&] { finished = true; });
    task.go();
    await(&task, &Task::finished, [&] { return finished; }, QStringLiteral("MAM query"));
    require(task.success(), QStringLiteral("Prosody MAM failed: ") + task.statusString());
    QHash<QString, QDomElement> entries;
    for (const auto &result : task.archive()) {
        const auto stanza = result.firstChildElement(QStringLiteral("forwarded"))
                                .firstChildElement(QStringLiteral("message"));
        const auto id = stanza.attribute(QStringLiteral("id"));
        if (id == first || id == second)
            entries.insert(id, stanza);
    }
    require(entries.contains(first) && entries.contains(second), QStringLiteral("MAM did not return both messages"));
    EncryptionContext base;
    base.recipients = { bob.jid.withResource({}) };
    auto *session = phone.client.encryptionManager()->startSession(
        OmemoEncryption::methodId(), EncryptionMethod::XmppStanza, base);
    require(session != nullptr, QStringLiteral("Cannot start archive session"));
    EncryptionContext replay;
    replay.setArchiveReplay();
    auto *duplicate = session->decrypt(entries.value(first), replay);
    awaitJob(duplicate, QStringLiteral("Carbon before MAM"));
    require(!duplicate->success() && duplicate->error() == EncryptionJob::Error::DuplicateMessage,
            QStringLiteral("Previously delivered Carbon not classified as duplicate: ") + duplicate->errorString());
    duplicate->deleteLater();
    auto *archived = session->decrypt(entries.value(second), replay);
    awaitJob(archived, QStringLiteral("MAM without Carbon"));
    require(archived->success()
                && archived->stanza().firstChildElement(QStringLiteral("body")).text()
                    == QStringLiteral("Integration text ") + second,
            QStringLiteral("Archive decryption failed: ") + archived->errorString());
    archived->deleteLater();
    session->close();
    require(!phone.messages.contains(second), QStringLiteral("Disabled Carbons still delivered the second message"));
}

void exerciseMixed(Endpoint &desktop, Endpoint &phone, Endpoint &bob)
{
    Endpoint legacy(QStringLiteral("alice@localhost/legacy"), QStringLiteral("ci-alice"), {}, {}, OmemoProtocol::Legacy);
    Endpoint modern(QStringLiteral("alice@localhost/modern"), QStringLiteral("ci-alice"), {}, {}, OmemoProtocol::Omemo2);
    for (auto *endpoint : { &legacy, &modern }) {
        endpoint->connectAndSetUp();
        endpoint->carbons(true);
    }
    require(legacy.omemo->readyProtocols() == OmemoProtocols(OmemoProtocol::Legacy)
                && modern.omemo->readyProtocols() == OmemoProtocols(OmemoProtocol::Omemo2),
            QStringLiteral("Single-profile clients published unexpected profiles"));
    const auto alice = desktop.jid.withResource({});
    for (auto *sender : { &desktop, &bob }) {
        for (auto protocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy })
            succeeded(sender->omemo->refreshDevices(alice, protocol, false), QStringLiteral("Refresh mixed PEP lists"));
    }
    const auto oldId = legacy.omemo->ownDeviceId();
    const auto newId = modern.omemo->ownDeviceId();
    const auto phoneId = phone.omemo->ownDeviceId();
    const auto desktopId = desktop.omemo->ownDeviceId();
    const auto bobId = bob.omemo->ownDeviceId();

    const auto incoming = QStringLiteral("ci-omemo-mixed-incoming");
    bob.send(desktop, {}, incoming);
    bob.expectMixed(incoming, { desktopId, phoneId, newId }, { oldId });
    desktop.expect(incoming, Forwarding::ForwardedNone);
    legacy.expect(incoming, Forwarding::ForwardedCarbonsReceived);
    modern.expect(incoming, Forwarding::ForwardedCarbonsReceived);

    const auto outgoing = QStringLiteral("ci-omemo-mixed-outgoing");
    desktop.send(bob, {}, outgoing);
    desktop.expectMixed(outgoing, { bobId, phoneId, newId }, { oldId });
    bob.expect(outgoing, Forwarding::ForwardedNone);
    for (auto *endpoint : { &legacy, &modern })
        endpoint->expect(outgoing, Forwarding::ForwardedCarbonsSent);

    // With Carbons disabled, the Legacy-only reader must also recover its
    // block from MAM, while the preceding live delivery remains a duplicate.
    legacy.carbons(false);
    const auto archived = QStringLiteral("ci-omemo-mixed-archive");
    desktop.send(bob, {}, archived);
    desktop.expectMixed(archived, { bobId, phoneId, newId }, { oldId });
    bob.expect(archived, Forwarding::ForwardedNone);
    modern.expect(archived, Forwarding::ForwardedCarbonsSent);
    replayArchive(legacy, bob, outgoing, archived);

    // Direct the note to the legacy resource. The modern resource
    // receives a Carbon of the same self-message.
    const auto self = QStringLiteral("ci-omemo-mixed-self");
    desktop.send(legacy, {}, self);
    desktop.expectMixed(self, { phoneId, newId }, { oldId });
    legacy.expect(self, Forwarding::ForwardedNone);
    await(&modern, &Endpoint::changed, [&] { return modern.messages.contains(self); }, self);
    const auto kind = modern.messages.value(self).first().forwarded().type();
    require(kind == Forwarding::ForwardedCarbonsSent || kind == Forwarding::ForwardedCarbonsReceived,
            QStringLiteral("Missing self-message Carbon"));
    modern.expect(self, kind);
    qInfo("LIVE_OMEMO_MIXED=success");
}

#ifdef IRIS_ENABLE_PQOMEMO
void runPqOmemo(Endpoint &desktop, Endpoint &phone, Endpoint &bob, const QString &profile)
{
    auto setup = [](Endpoint &endpoint) {
        endpoint.connectAndSetUp(false);
        auto *method = new PqOmemoEncryption(endpoint.jid, endpoint.trust, [](const QByteArray &) { return true; },
                                            &endpoint.client);
        require(method->setup({}) && endpoint.client.encryptionManager()->registerMethod(method),
                QStringLiteral("PQ setup failed"));
        succeeded(method->publish(&endpoint.client), endpoint.jid.full() + QStringLiteral(" PQ publication"));
        return method;
    };
    auto approve = [](Endpoint &endpoint, const Endpoint &peer, PqOmemoEncryption *method) {
        require(endpoint.trust.setTrustLevel(method->id(), peer.jid.withResource({}), method->fingerprint(),
                                             EncryptionTrustLevel::Authenticated), QStringLiteral("PQ trust failed"));
    };
    auto *a = setup(desktop);
    auto *b = setup(bob);
    approve(bob, desktop, a);
    succeeded(b->refresh(&bob.client, desktop.jid), QStringLiteral("Discover desktop"));
    auto *p = setup(phone);
    approve(desktop, phone, p);
    approve(desktop, bob, b);
    approve(phone, desktop, a);
    approve(phone, bob, b);
    approve(bob, phone, p);
    for (auto *peer : { &desktop, &bob }) {
        succeeded(a->refresh(&desktop.client, peer->jid), QStringLiteral("Desktop discovery"));
        succeeded(p->refresh(&phone.client, peer->jid), QStringLiteral("Phone discovery"));
    }
    phone.carbons(true);
    const auto first = QStringLiteral("ci-omemo-pq-first");
    desktop.send(bob, profile, first);
    bob.expect(first, Forwarding::ForwardedNone);
    phone.expect(first, Forwarding::ForwardedCarbonsSent);

    // Publish the replenished prekeys before Bob discovers Alice's second device.
    succeeded(p->publish(&phone.client), QStringLiteral("Update phone bundle"));
    succeeded(b->refresh(&bob.client, desktop.jid), QStringLiteral("Discover both Alice devices"));
    succeeded(b->refresh(&bob.client, bob.jid), QStringLiteral("Bob sibling discovery"));
    const auto reply = QStringLiteral("ci-omemo-pq-reply");
    bob.send(desktop, profile, reply);
    desktop.expect(reply, Forwarding::ForwardedNone);
    phone.expect(reply, Forwarding::ForwardedCarbonsReceived);
}
#endif
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    require(argc == 2, QStringLiteral("Usage: iris_omemo_prosody_client omemo2|legacy|pqomemo"));
    const QString profile = QString::fromLocal8Bit(argv[1]);
    Endpoint phone(QStringLiteral("alice@localhost/phone"), QStringLiteral("ci-alice"));
    Endpoint desktop(QStringLiteral("alice@localhost/desktop"), QStringLiteral("ci-alice"));
    Endpoint bob(QStringLiteral("bob@localhost/desktop"), QStringLiteral("ci-bob"));
#ifdef IRIS_ENABLE_PQOMEMO
    if (profile == QLatin1String("pqomemo")) {
        runPqOmemo(desktop, phone, bob, profile);
        qInfo().noquote() << "LIVE_OMEMO_RESULT=success" << profile;
        return 0;
    }
#endif
    require(profile == QLatin1String("omemo2") || profile == QLatin1String("legacy"),
            QStringLiteral("Unknown profile"));
    const auto protocol = profile == QLatin1String("legacy") ? OmemoProtocol::Legacy : OmemoProtocol::Omemo2;
    for (auto *endpoint : { &phone, &desktop, &bob }) {
        endpoint->connectAndSetUp();
        require(endpoint->omemo->readyProtocols().testFlag(protocol), QStringLiteral("Profile is not ready"));
    }
    require(phone.omemo->ownDeviceId() != desktop.omemo->ownDeviceId(), QStringLiteral("Device ID collision"));
    phone.carbons(true);
    const auto first = QStringLiteral("ci-omemo-first");
    const auto second = QStringLiteral("ci-omemo-second");
    desktop.send(bob, profile, first);
    bob.expect(first, Forwarding::ForwardedNone);
    phone.expect(first, Forwarding::ForwardedCarbonsSent);
    if (protocol == OmemoProtocol::Omemo2) {
        // Both recipients established a session with Alice's desktop. The
        // sibling phone's ACK must not be routed back to itself.
        phone.expectControlTo(desktop);
        bob.expectControlTo(desktop);
    }
    desktop.dumpPep(QStringLiteral("first-send"));
    phone.carbons(false);
    desktop.send(bob, profile, second);
    bob.expect(second, Forwarding::ForwardedNone);
    desktop.dumpPep(QStringLiteral("second-send"));
    replayArchive(phone, bob, first, second);
    for (auto *endpoint : { &phone, &desktop, &bob })
        endpoint->dumpPep(QStringLiteral("archive"));

    // Bob addresses Alice's desktop resource; the server must route a
    // received Carbon to her other, Carbons-enabled resource (XEP-0280).
    // Encryption still targets the bare JID's devices, not only the desktop.
    phone.carbons(true);
    const auto reply = QStringLiteral("ci-omemo-received-carbon");
    bob.send(desktop, profile, reply);
    desktop.expect(reply, Forwarding::ForwardedNone);
    phone.expect(reply, Forwarding::ForwardedCarbonsReceived);
    for (auto *endpoint : { &phone, &desktop, &bob })
        endpoint->dumpPep(QStringLiteral("received-carbon"));
    // A new device joins an already established conversation. Refresh real PEP
    // state, and require the new device in the actual outgoing ciphertext.
    const auto tabletAddress = QStringLiteral("alice@localhost/tablet");
    const auto tabletPassword = QStringLiteral("ci-alice");
    auto tablet = std::make_unique<Endpoint>(tabletAddress, tabletPassword);
    tablet->connectAndSetUp();
    tablet->carbons(true);
    const auto tabletId = tablet->omemo->ownDeviceId();
    const auto phoneId = phone.omemo->ownDeviceId();
    const auto desktopId = desktop.omemo->ownDeviceId();
    const auto bobId = bob.omemo->ownDeviceId();
    require(QSet<uint32_t>({tabletId, phoneId, desktopId, bobId}).size() == 4,
            QStringLiteral("Device ID collision in lifecycle fixture"));
    const auto aliceBare = desktop.jid.withResource({});
    const auto bobBare = bob.jid.withResource({});
    succeeded(bob.omemo->refreshDevices(aliceBare, protocol, true), QStringLiteral("Discover new device"));
    require(bob.activeDevice(aliceBare, protocol, tabletId), QStringLiteral("New device is not active"));
    const auto added = QStringLiteral("ci-omemo-new-device");
    bob.send(desktop, profile, added);
    bob.expectRecipients(added, {tabletId, phoneId, desktopId});
    desktop.expect(added, Forwarding::ForwardedNone);
    phone.expect(added, Forwarding::ForwardedCarbonsReceived);
    tablet->expect(added, Forwarding::ForwardedCarbonsReceived);

    // Recreate the actual client and stream with only the retained key/trust
    // stores. No old client, pending job or encrypted session object survives.
    const auto beforeReconnect = tablet->omemo->ownIdentityKey();
    require(tablet->omemo->setTrustLevel(bobBare, bob.omemo->ownIdentityKey(),
                                        EncryptionTrustLevel::ManuallyTrusted),
            QStringLiteral("Cannot persist explicit trust for reconnect"));
    const auto savedStorage = tablet->storage;
    const auto savedTrust = tablet->trust;
    tablet.reset();
    tablet = std::make_unique<Endpoint>(tabletAddress, tabletPassword, savedStorage, savedTrust);
    tablet->connectAndSetUp();
    require(!beforeReconnect.isEmpty() && tabletId != 0 && tablet->omemo->ownDeviceId() == tabletId
                && tablet->omemo->ownIdentityKey() == beforeReconnect,
            QStringLiteral("Reconnect replaced device identity"));
    require(tablet->omemo->trustLevel(bobBare, bob.omemo->ownIdentityKey()) == EncryptionTrustLevel::ManuallyTrusted,
            QStringLiteral("Reconnect lost explicit trust"));
    tablet->carbons(true);
    qInfo("OMEMO_LIFECYCLE_RECONNECTED");
    const auto afterReconnect = QStringLiteral("ci-omemo-after-reconnect");
    tablet->send(bob, profile, afterReconnect);
    bob.expect(afterReconnect, Forwarding::ForwardedNone);
    phone.expect(afterReconnect, Forwarding::ForwardedCarbonsSent);
    qInfo("OMEMO_LIFECYCLE_REPLY_AFTER_RECONNECT");
    const auto reconnectReply = QStringLiteral("ci-omemo-reconnect-reply");
    bob.send(*tablet, profile, reconnectReply);
    tablet->expect(reconnectReply, Forwarding::ForwardedNone);
    phone.expect(reconnectReply, Forwarding::ForwardedCarbonsReceived);

    // Retire an offline sibling using the actual PEP API. The bundle may
    // remain, but no subsequent encrypted message may target that device.
    qInfo("OMEMO_LIFECYCLE_RETIRING");
    tablet.reset();
    succeeded(desktop.omemo->retireOwnDevice(tabletId, protocol), QStringLiteral("Retire offline device"));
    succeeded(bob.omemo->refreshDevices(aliceBare, protocol, true), QStringLiteral("Refresh retired device list"));
    require(!bob.activeDevice(aliceBare, protocol, tabletId), QStringLiteral("Retired device remains active"));
    const auto retired = QStringLiteral("ci-omemo-retired-device");
    bob.send(desktop, profile, retired);
    bob.expectRecipients(retired, {phoneId, desktopId}, {tabletId});
    desktop.expect(retired, Forwarding::ForwardedNone);
    phone.expect(retired, Forwarding::ForwardedCarbonsReceived);
    qInfo().noquote() << "LIVE_OMEMO_DEVICE_LIFECYCLE=success" << profile;
    // A second resource of the same account is a real recipient.
    phone.carbons(false);
    const auto note = QStringLiteral("ci-omemo-self-note");
    desktop.send(phone, profile, note, protocol == OmemoProtocol::Omemo2);
    phone.expect(note, Forwarding::ForwardedNone);
    desktop.expectRecipients(note, { phoneId }, { desktopId, tabletId });
    if (protocol == OmemoProtocol::Omemo2) {
        const auto incoming = phone.messages.value(note).first().displayMessage();
        require(incoming.messageReceipt() == ReceiptRequest, QStringLiteral("Missing receipt request"));
        Message receipt(incoming.from());
        receipt.setFrom(phone.jid);
        receipt.setType(Message::Type::Chat);
        receipt.setId(QStringLiteral("ci-omemo-self-receipt"));
        receipt.setMessageReceipt(ReceiptReceived);
        receipt.setMessageReceiptId(incoming.id());
        EncryptionContext replyContext;
        replyContext.recipients = { aliceBare };
        replyContext.options.insert(QStringLiteral("omemoProtocol"), profile);
        succeeded(phone.client.sendMessageEncrypted(receipt, OmemoEncryption::methodId(), replyContext), receipt.id());
        await(&desktop, &Endpoint::changed, [&] { return desktop.messages.contains(receipt.id()); }, receipt.id());
        const auto result = desktop.messages.value(receipt.id()).first().displayMessage();
        require(result.wasEncrypted() && result.messageReceipt() == ReceiptReceived && result.messageReceiptId() == note,
                QStringLiteral("Incorrect encrypted receipt for self-message"));
    }

    // Bob has no other devices. An unsuccessful send must never expose the body.
    Message single(bob.jid.withResource({}));
    single.setId(QStringLiteral("ci-omemo-single-device"));
    single.setType(Message::Type::Chat);
    single.setBody(QStringLiteral("Private single-device note"));
    single.setMessageReceipt(ReceiptRequest);
    EncryptionContext context;
    context.recipients = { single.to() };
    context.options.insert(QStringLiteral("omemoProtocol"), profile);
    bool emitted = false;
    const auto watch = QObject::connect(&bob.client, &Client::stanzaElementOutgoing, &bob.client,
        [&](QDomElement &stanza) {
            if (stanza.attribute(QStringLiteral("id")) == single.id())
                emitted = true;
        });
    auto *job = bob.client.sendMessageEncrypted(single, OmemoEncryption::methodId(), context);
    awaitJob(job, single.id());
    QObject::disconnect(watch);
    require(!job->success() && job->error() == EncryptionJob::Error::NoRecipients && !emitted,
            QStringLiteral("Single-device send did not fail safely"));
    job->deleteLater();
    qInfo().noquote() << "LIVE_OMEMO_SELF=second-device-delivered single-device-no-recipients" << profile;
    if (protocol == OmemoProtocol::Omemo2) {
        succeeded(desktop.omemo->retireOwnDevice(tabletId, OmemoProtocol::Legacy),
                  QStringLiteral("Retire offline tablet from legacy PEP"));
        exerciseMixed(desktop, phone, bob);
    }
    qInfo().noquote() << "LIVE_OMEMO_RESULT=success" << profile;
    return 0;
}

#include "client.moc"
