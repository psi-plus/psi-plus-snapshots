// SPDX-License-Identifier: LGPL-2.1-or-later
// OMEMO 2 keeps the bundles of all devices of an account in one PEP node. A bundle fetched for one device
// must be that device's item: a server that answers with another item must not get another device's identity
// pinned. Ambiguous cached pins are checked against each device's own bundle before repair. Reuses the OMEMO fixture.
#define main iris_omemoelement_main
#include "omemoelement.cpp"
#undef main
#include <iris/xmpp_caps.h>
#include <iris/xmpp_pubsub.h>

namespace {
QByteArray pinned(const Endpoint &endpoint, const Jid &owner, uint32_t id)
{
    return endpoint.storage.allData()
        .devices.value(owner.bare())
        .value(id)
        .protocols.value(OmemoProtocol::Omemo2)
        .keyId;
}

using State           = OmemoEncryption::ProfileState;
const auto Modern     = OmemoProtocol::Omemo2;
const auto Legacy     = OmemoProtocol::Legacy;
const auto DeviceNode = OmemoEncryption::devicesNode();
const auto LegacyList = OmemoEncryption::legacyDevicesNode();
const auto BundleNode = OmemoEncryption::bundlesNode();
const auto Current    = QStringLiteral("current");

QList<QDomElement> pepOperations(const QList<QDomElement> &stanzas, const QString &operation, const QString &node,
                                 const QString &type = {})
{
    QList<QDomElement> matching;
    for (const auto &stanza : stanzas) {
        const auto command = stanza.firstChildElement(QStringLiteral("pubsub")).firstChildElement(operation);
        if (command.attribute(QStringLiteral("node")) == node
            && (type.isEmpty() || stanza.attribute(QStringLiteral("type")) == type))
            matching.append(stanza);
    }
    return matching;
}

QDomElement listFor(OmemoProtocol protocol, std::initializer_list<uint32_t> ids)
{
    const auto ns = protocol == Legacy ? OmemoEncryption::legacyNamespaceUri() : OmemoEncryption::namespaceUri();
    auto       root
        = pepDocument.createElementNS(ns, protocol == Legacy ? QStringLiteral("list") : QStringLiteral("devices"));
    for (const auto id : ids) {
        auto device = pepDocument.createElementNS(ns, QStringLiteral("device"));
        device.setAttribute(QStringLiteral("id"), QString::number(id));
        root.appendChild(device);
    }
    return root;
}

QDomElement listed(const QDomElement &list, uint32_t id)
{
    for (auto device = list.firstChildElement(QStringLiteral("device")); !device.isNull();
         device      = device.nextSiblingElement(QStringLiteral("device"))) {
        if (device.attribute(QStringLiteral("id")).toUInt() == id)
            return device;
    }
    return {};
}

bool active(const Endpoint &endpoint, OmemoProtocol protocol, uint32_t id)
{
    const auto devices = endpoint.omemo->devices(endpoint.jid);
    return std::any_of(devices.cbegin(), devices.cend(), [protocol, id](const auto &device) {
        return device.active && device.id == id && device.protocol == protocol;
    });
}

void restartMethod(Endpoint &endpoint)
{
    delete endpoint.omemo;
    endpoint.omemo = new OmemoEncryption(&endpoint.client, &endpoint.storage, &endpoint.trust);
}

void beginDisco(Endpoint &endpoint)
{
    emit endpoint.client.rosterRequestFinished(true, 0, {});
    QCoreApplication::processEvents();
    check(endpoint.client.serverInfoManager()->accountDiscovery() == ServerInfoManager::AccountDiscovery::InProgress,
          "the existing account disco did not start");
}

void notifyList(Endpoint &endpoint, const QString &node, const QString &id, const QDomElement &payload)
{
    const auto   ns = PubSubNs + QStringLiteral("#event");
    QDomDocument document;
    auto         message = document.createElementNS(QStringLiteral("jabber:client"), QStringLiteral("message"));
    document.appendChild(message);
    message.setAttribute(QStringLiteral("from"), endpoint.jid.bare());
    message.setAttribute(QStringLiteral("to"), endpoint.jid.full());
    message.setAttribute(QStringLiteral("type"), QStringLiteral("headline"));
    auto event = document.createElementNS(ns, QStringLiteral("event"));
    message.appendChild(event);
    auto items = document.createElementNS(ns, QStringLiteral("items"));
    items.setAttribute(QStringLiteral("node"), node);
    event.appendChild(items);
    auto item = document.createElementNS(ns, QStringLiteral("item"));
    item.setAttribute(QStringLiteral("id"), id);
    items.appendChild(item);
    item.appendChild(document.importNode(payload, true));
    endpoint.stream.inject(message);
}

void exerciseSignedPreKeyRotation(Endpoint &peer)
{
    Endpoint device(QStringLiteral("signed-prekey-rotation"));
    check(wait(device.omemo->setUp(), device, peer)->success(), "Initial rotation fixture setup failed");
    const auto before = device.storage.allData();
    const auto oldId = before.ownDevice->latestSignedPreKeyId;
    const auto oldKey = before.signedPreKeyPairs.value(oldId);
    check(!oldKey.data.isEmpty(), "Initial signed pre-key missing");

    // Establish an outgoing first message while the peer still advertises the
    // old bundle, but delay delivery until after it rotates.
    QDomDocument document;
    const auto content = fingerprint(document);
    auto *encrypted = wait(peer.omemo->encryptElement(device.jid, Modern, content, { device.omemo->ownDeviceId() }),
                           device, peer);
    check(encrypted->success(), "Could not encrypt using the original signed pre-key");
    const auto delayed = encrypted->stanza();

    auto aged = oldKey;
    aged.creationDate = QDateTime::currentDateTimeUtc().addDays(-40);
    check(device.storage.addSignedPreKeyPair(oldId, aged), "Could not age stored signed pre-key");
    restartMethod(device);

    // A failed or partially successful publication must not start the grace
    // period; other devices may still build sessions from the old bundle.
    const bool legacyAvailable = device.omemo->supportedProtocols().testFlag(Legacy);
    const auto failingNode = legacyAvailable ? OmemoEncryption::legacyBundleNode(device.omemo->ownDeviceId())
                                              : BundleNode;
    rejectPepWrite = [failingNode](const QString &node) { return node == failingNode; };
    check(!wait(device.omemo->setUp(), device, peer)->success(), "Rejected bundle unexpectedly published");
    rejectPepWrite = {};
    const auto rotated = device.storage.allData();
    const auto newId = rotated.ownDevice->latestSignedPreKeyId;
    check(newId != oldId && rotated.signedPreKeyPairs.contains(newId)
              && rotated.signedPreKeyPairs.value(oldId).data == oldKey.data,
          "Rotation lost the old key or failed to create a new one");
    check(rotated.ownDevice->id == before.ownDevice->id
              && rotated.ownDevice->publicIdentityKey == before.ownDevice->publicIdentityKey,
          "Signed pre-key rotation changed the device identity");
    check(!rotated.signedPreKeyPairs.value(oldId).retiredAt.isValid(), "Failed publication retired the old key");

    check(wait(device.omemo->setUp(), device, peer)->success(), "Replacement bundle retry failed");
    const auto after = device.storage.allData();
    check(after.ownDevice->latestSignedPreKeyId == newId, "Retry unexpectedly rotated a fresh signed pre-key");
    check(after.signedPreKeyPairs.value(oldId).retiredAt.isValid()
              && after.signedPreKeyPairs.value(oldId).data == oldKey.data,
          "Successful replacement did not retain the retired key");
    const auto owner = device.jid.bare();
    const auto modernBundle = pep.value(owner).value(BundleNode).value(QString::number(device.omemo->ownDeviceId()));
    check(modernBundle.firstChildElement(QStringLiteral("spk")).attribute(QStringLiteral("id")).toUInt() == newId,
          "OMEMO 2 did not publish the rotated signed pre-key");
    if (legacyAvailable) {
        const auto legacyBundle = pep.value(owner).value(OmemoEncryption::legacyBundleNode(device.omemo->ownDeviceId()))
                                      .value(Current);
        check(legacyBundle.firstChildElement(QStringLiteral("signedPreKeyPublic"))
                  .attribute(QStringLiteral("signedPreKeyId")).toUInt() == newId,
              "Legacy OMEMO did not publish the rotated signed pre-key");
    }
    check(wait(device.omemo->decryptElement(peer.jid, delayed), device, peer)->success(),
          "Delayed key exchange could not use the retained signed pre-key");

    // Simulate expiry using storage rather than a wall-clock delay. A restart
    // must not restart the grace period or resurrect a deleted key.
    auto retired = after.signedPreKeyPairs.value(oldId);
    retired.retiredAt = QDateTime::currentDateTimeUtc().addDays(-15);
    check(device.storage.addSignedPreKeyPair(oldId, retired), "Could not age retired signed pre-key");
    restartMethod(device);
    check(wait(device.omemo->setUp(), device, peer)->success(), "Setup after retirement expiry failed");
    const auto expired = device.storage.allData();
    check(!expired.signedPreKeyPairs.contains(oldId) && expired.ownDevice->latestSignedPreKeyId == newId
              && expired.signedPreKeyPairs.contains(newId),
          "Expired signed pre-key not removed or active key was lost");
}

void exercisePepDiscovery(Endpoint &peer, bool legacyAvailable)
{
    const QList<QStringList> featureSets { FullPepFeatures,
                                           OldPepFeatures + QStringList { QStringLiteral("publish-options") },
                                           FullPepFeatures };
    for (int i = 0; i < featureSets.size(); ++i) {
        Endpoint   device(QStringLiteral("discovery-%1").arg(i));
        const auto owner          = device.jid.bare();
        accountPepFeatures[owner] = featureSets.at(i);
        if (i == 2)
            accountPepFeatures[owner].removeAll(QStringLiteral("publish-options"));
        QList<QDomElement> sent;
        onStanza = [&](const Endpoint &from, QDomElement &iq) {
            if (&from == &device)
                sent.append(iq);
        };
        beginDisco(device);
        auto *setup    = device.omemo->setUp(QStringLiteral("Psi"));
        auto *parallel = device.omemo->setUp(QStringLiteral("Psi"));
        check(!setup->isFinished() && !device.omemo->ownDeviceId(), "OMEMO setup raced the account disco result");
        check(wait(setup, device, peer)->success() && parallel->success(), "the discovered PEP server did not set up");
        check(device.omemo->readyProtocols() == device.omemo->supportedProtocols(),
              "successful profiles are not ready");
        check(std::count_if(sent.cbegin(), sent.cend(),
                            [&owner](const auto &iq) {
                                return iq.attribute(QStringLiteral("to")) == owner
                                    && iq.firstChildElement(QStringLiteral("query")).namespaceURI() == DiscoInfoNs;
                            })
                  == 1,
              "OMEMO issued its own account disco request");
        const auto id     = device.omemo->ownDeviceId();
        const auto writes = pepOperations(sent, QStringLiteral("publish"), BundleNode);
        const auto lists  = pepOperations(sent, QStringLiteral("publish"), DeviceNode);
        const auto reads  = pepOperations(sent, QStringLiteral("items"), DeviceNode);
        check(writes.size() == 1 && lists.size() == 1 && reads.size() == 1,
              "concurrent setup issued duplicate OMEMO 2 IQs");
        const auto pubsub = writes.constFirst().firstChildElement(QStringLiteral("pubsub"));
        check(pubsub.firstChildElement(QStringLiteral("publish"))
                      .firstChildElement(QStringLiteral("item"))
                      .attribute(QStringLiteral("id"))
                  == QString::number(id),
              "invalid OMEMO 2 bundle item id");
        const auto options    = formOptions(pubsub.firstChildElement(QStringLiteral("publish-options")));
        const auto configured = pepNodeOptions.value(owner).value(BundleNode);
        if (i < 2)
            check(options.value(MaxItems) == QStringList { QStringLiteral("max") }, "missing multi-item precondition");
        else
            check(options.isEmpty(), "publish-options used on owner-configuration-only PEP");
        check(configured.value(MaxItems) == QStringList { QStringLiteral("max") }
                  && configured.value(AccessModel) == QStringList { QStringLiteral("open") },
              "the shared bundle node is not configured for OMEMO 2");
        if (legacyAvailable) {
            const auto legacyNode   = OmemoEncryption::legacyBundleNode(id);
            const auto legacyWrites = pepOperations(sent, QStringLiteral("publish"), legacyNode);
            check(legacyWrites.size() == 1 && pep.value(owner).value(legacyNode).contains(Current)
                      && pep.value(owner).value(LegacyList).contains(Current),
                  "incorrect Legacy node or item id");
            check(pepNodeOptions.value(owner).value(legacyNode).value(AccessModel)
                          == QStringList { QStringLiteral("open") }
                      && !formOptions(legacyWrites.constFirst()
                                          .firstChildElement(QStringLiteral("pubsub"))
                                          .firstChildElement(QStringLiteral("publish-options")))
                              .contains(MaxItems),
                  "Legacy access or options do not match its wire profile");
        }
        onStanza = {};
    }
    if (!legacyAvailable)
        return;

    Endpoint   old(QStringLiteral("old-pep"));
    const auto owner = old.jid.bare();
    oldPepServices.insert(owner);
    const auto sentinel      = QString::number(peer.omemo->ownDeviceId());
    const auto foreignBundle = pep.value(peer.jid.bare()).value(BundleNode).value(sentinel);
    putPepItem(owner, BundleNode, sentinel, foreignBundle);
    QList<QDomElement> sent;
    onStanza = [&](const Endpoint &from, QDomElement &iq) {
        if (&from == &old)
            sent.append(iq);
    };
    beginDisco(old);
    auto *setup = wait(old.omemo->setUp(QStringLiteral("Psi")), old, peer);
    check(!setup->success() && old.omemo->readyProtocols() == OmemoProtocols(Legacy)
              && old.omemo->profileState(Modern) == State::ServerUnsupported,
          "old PEP disabled the wrong profile");
    check(pepOperations(sent, QStringLiteral("publish"), BundleNode).isEmpty()
              && pepOperations(sent, QStringLiteral("configure"), BundleNode).isEmpty()
              && pepOperations(sent, QStringLiteral("items"), DeviceNode).isEmpty(),
          "confirmed old PEP received OMEMO 2 publication traffic");
    check(pep.value(owner).value(BundleNode).keys() == QStringList { sentinel },
          "another device's bundle was overwritten");
    check(!old.omemo->features().test(DeviceNode + QStringLiteral("+notify"))
              && old.omemo->features().test(LegacyList + QStringLiteral("+notify")),
          "caps did not reflect the usable PEP subscription profiles");

    const auto saved = *old.storage.allData().ownDevice;
    old.client.close();
    old.connectStream();
    sent.clear();
    beginDisco(old);
    check(!wait(old.omemo->setUp(), old, peer)->success() && old.omemo->readyProtocols() == OmemoProtocols(Legacy),
          "the working Legacy profile did not reinitialize");
    check(old.omemo->ownDeviceId() == saved.id
              && old.storage.allData().ownDevice->publicIdentityKey == saved.publicIdentityKey,
          "reconnect changed the stored identity");
    check(pepOperations(sent, QStringLiteral("items"), LegacyList).size() == 1
              && pepOperations(sent, QStringLiteral("publish"), LegacyList).isEmpty()
              && pepOperations(sent, QStringLiteral("publish"), OmemoEncryption::legacyBundleNode(saved.id)).size()
                  == 1,
          "old PEP reconnect did not reuse the unchanged device list");
    check(pepOperations(sent, QStringLiteral("publish"), BundleNode).isEmpty()
              && pepOperations(sent, QStringLiteral("configure"), BundleNode).isEmpty(),
          "old PEP reconnect attempted a known unsupported operation");
    onStanza = {};

    // An inconclusive disco result is different from the positive old-server
    // result, and the server's generic wait error must not cause node repair.
    Endpoint unknown(QStringLiteral("old-pep-disco-error"));
    oldPepServices.insert(unknown.jid.bare());
    replyOverride = [](const QDomElement &iq, const Jid &sender) {
        return iq.attribute(QStringLiteral("to")) == sender.bare()
                && iq.firstChildElement(QStringLiteral("query")).namespaceURI() == DiscoInfoNs
            ? error(iq, QStringLiteral("remote-server-timeout"))
            : QDomElement();
    };
    sent.clear();
    onStanza = [&](const Endpoint &from, QDomElement &iq) {
        if (&from == &unknown)
            sent.append(iq);
    };
    beginDisco(unknown);
    auto *failed = wait(unknown.omemo->setUp(), unknown, peer);
    check(!failed->success() && failed->errorString().contains(QStringLiteral("Unknown field 'pubsub#max_items'"))
              && unknown.omemo->profileState(Modern) == State::PublicationError
              && unknown.omemo->profileState(Legacy) == State::Ready,
          "unexpected old PEP error handling");
    check(pepOperations(sent, QStringLiteral("publish"), BundleNode).size() == 1
              && pepOperations(sent, QStringLiteral("configure"), BundleNode).isEmpty(),
          "a wait error retried or started node repair");
    replyOverride = {};
    onStanza      = {};
    std::unique_ptr<PubSubConfigureTask> config(unknown.client.pubSubManager()->configureNode(
        unknown.jid.bare(), BundleNode, { { MaxItems, { QStringLiteral("max") } } }));
    config->go();
    pump(unknown, peer);
    check(!config->success() && config->error().isWait()
              && config->error().text.startsWith(QStringLiteral("Bad value of field 'pubsub#max_items'")),
          "the old PEP fixture did not reproduce the owner configuration error");
}

void exerciseRegistration(Endpoint &peer, bool legacyAvailable)
{
    Endpoint reset(QStringLiteral("reset-during-discovery"));
    beginDisco(reset);
    auto *cancelled = reset.omemo->setUp(QStringLiteral("Cancelled"));
    check(reset.omemo->resetAllLocally() && cancelled->isFinished()
              && cancelled->error() == EncryptionJob::Error::Cancelled,
          "reset left an OMEMO setup waiting for disco");
    pump(reset, peer);
    check(!reset.omemo->ownDeviceId() && pep.value(reset.jid.bare()).isEmpty(),
          "a disco callback resumed reset publication");
    check(wait(reset.omemo->setUp(), reset, peer)->success(), "reset left the profile unable to initialize");

    Endpoint   interrupted(QStringLiteral("interrupted-registration"));
    const auto self = interrupted.jid.bare();
    replyOverride   = [&self](const QDomElement &iq, const Jid &) {
        const auto items = iq.firstChildElement(QStringLiteral("pubsub")).firstChildElement(QStringLiteral("items"));
        const auto node  = items.attribute(QStringLiteral("node"));
        return iq.attribute(QStringLiteral("to")) == self && (node == DeviceNode || node == LegacyList)
              ? error(iq, QStringLiteral("remote-server-timeout"))
              : QDomElement();
    };
    check(!wait(interrupted.omemo->setUp(), interrupted, peer)->success() && pep.value(self).isEmpty(),
          "a failed list read was treated as an empty list");
    const auto saved = *interrupted.storage.allData().ownDevice;
    check(!saved.registeredProtocols && !saved.registrationAttempts,
          "a failed collision check recorded a registration");
    replyOverride = {};
    restartMethod(interrupted);
    const auto collision = listFor(Modern, { saved.id });
    putPepItem(self, DeviceNode, Current, collision);
    emit interrupted.client.pubSubManager()->itemPublished(Jid(self), DeviceNode, PubSubItem(Current, collision));
    check(wait(interrupted.omemo->setUp(), interrupted, peer)->success(), "safe first-registration retry failed");
    check(interrupted.omemo->ownDeviceId() != saved.id && active(interrupted, Modern, saved.id)
              && interrupted.storage.allData().ownDevice->publicIdentityKey == saved.publicIdentityKey,
          "restart bypassed the collision check or replaced the identity key");

    // The list SET reaches the server but the client restarts before seeing the
    // result. Recovery must check the existing bundle's identity.
    Endpoint lostResult(QStringLiteral("lost-registration-result"));
    auto    *pending = lostResult.omemo->setUp(QStringLiteral(""));
    for (int round = 0; round < 10 && !lostResult.stream.written.isEmpty(); ++round) {
        const auto requests = std::exchange(lostResult.stream.written, {});
        for (const auto &iq : requests) {
            const auto answer = serve(iq, lostResult.jid);
            if (pepOperations({ iq }, QStringLiteral("publish"), DeviceNode).isEmpty())
                lostResult.client.rootTask()->take(answer);
        }
    }
    const auto attempted = *lostResult.storage.allData().ownDevice;
    check(!pending->isFinished() && attempted.registrationAttempts.testFlag(Modern)
              && !attempted.registeredProtocols.testFlag(Modern),
          "lost result was recorded as an acknowledged setup");
    check(pep.value(lostResult.jid.bare()).value(DeviceNode).contains(Current), "the lost SET was never applied");
    restartMethod(lostResult);
    check(wait(lostResult.omemo->setUp(), lostResult, peer)->success()
              && lostResult.omemo->ownDeviceId() == attempted.id,
          "lost-result recovery did not prove ownership");

    if (!legacyAvailable)
        return;
    Endpoint   partial(QStringLiteral("partial-registration"));
    const auto owner    = partial.jid.bare();
    const auto existing = listFor(Modern, { 444444 });
    putPepItem(owner, DeviceNode, Current, existing);
    replyOverride = [&owner](const QDomElement &iq, const Jid &) {
        const auto items = iq.firstChildElement(QStringLiteral("pubsub")).firstChildElement(QStringLiteral("items"));
        return iq.attribute(QStringLiteral("to")) == owner && items.attribute(QStringLiteral("node")) == DeviceNode
            ? error(iq, QStringLiteral("remote-server-timeout"))
            : QDomElement();
    };
    check(!wait(partial.omemo->setUp(), partial, peer)->success()
              && partial.omemo->readyProtocols() == OmemoProtocols(Legacy)
              && pep.value(owner).value(DeviceNode).value(Current).firstChildElement().attribute(QStringLiteral("id"))
                  == QStringLiteral("444444"),
          "a temporary modern list error blocked or overwrote a profile");
    replyOverride            = {};
    const auto registered    = *partial.storage.allData().ownDevice;
    const auto lateCollision = listFor(Modern, { registered.id });
    putPepItem(owner, DeviceNode, Current, lateCollision);
    const auto foreign = pep.value(peer.jid.bare()).value(BundleNode).value(QString::number(peer.omemo->ownDeviceId()));
    putPepItem(owner, BundleNode, QString::number(registered.id), foreign);
    restartMethod(partial);
    check(!wait(partial.omemo->setUp(), partial, peer)->success()
              && partial.omemo->readyProtocols() == OmemoProtocols(Legacy)
              && partial.omemo->ownDeviceId() == registered.id
              && pep.value(owner).value(BundleNode).value(QString::number(registered.id)).text() == foreign.text(),
          "a later collision overwrote the registered identity or the other device's bundle");
}

void exerciseNodeRepair(Endpoint &peer)
{
    Endpoint   device(QStringLiteral("node-repair"));
    const auto owner = device.jid.bare();
    const auto other = QString::number(peer.omemo->ownDeviceId());
    putPepItem(owner, BundleNode, other, pep.value(peer.jid.bare()).value(BundleNode).value(other));
    QList<QDomElement> sent;
    onStanza = [&](const Endpoint &from, QDomElement &iq) {
        if (&from == &device)
            sent.append(iq);
    };
    replyOverride = [&owner](const QDomElement &iq, const Jid &sender) {
        const auto config
            = iq.firstChildElement(QStringLiteral("pubsub")).firstChildElement(QStringLiteral("configure"));
        return sender.bare() == owner && iq.attribute(QStringLiteral("type")) == QLatin1String("set")
                && config.attribute(QStringLiteral("node")) == BundleNode
            ? error(iq, QStringLiteral("internal-server-error"))
            : QDomElement();
    };
    beginDisco(device);
    check(!wait(device.omemo->setUp(), device, peer)->success()
              && device.omemo->profileState(Modern) == State::PublicationError
              && device.omemo->profileState(Legacy) == State::Ready,
          "node repair failure blocked the other profile");
    check(pepOperations(sent, QStringLiteral("publish"), BundleNode).size() == 1
              && pepOperations(sent, QStringLiteral("configure"), BundleNode, QStringLiteral("get")).size() == 1
              && pepOperations(sent, QStringLiteral("configure"), BundleNode, QStringLiteral("set")).size() == 1
              && pep.value(owner).value(BundleNode).keys() == QStringList { other },
          "failed repair retried writes or overwrote the other bundle");
    replyOverride = {};
    sent.clear();
    const auto id = device.omemo->ownDeviceId();
    check(wait(device.omemo->setUp(), device, peer)->success() && device.omemo->ownDeviceId() == id,
          "the repaired node did not initialize with the existing identity");
    check(pep.value(owner).value(BundleNode).contains(other)
              && pep.value(owner).value(BundleNode).contains(QString::number(id)),
          "repair did not retain the shared node's bundles");
    const auto writes = pepOperations(sent, QStringLiteral("publish"), BundleNode);
    check(writes.size() == 2
              && formOptions(writes.constLast()
                                 .firstChildElement(QStringLiteral("pubsub"))
                                 .firstChildElement(QStringLiteral("publish-options")))
                      .value(MaxItems)
                  == QStringList { QStringLiteral("max") },
          "repaired publication did not enforce the multi-item precondition");
    onStanza = {};
}

void exerciseMissingLegacyBundle(Endpoint &peer)
{
    Endpoint sender(QStringLiteral("missing-legacy-bundle"));
    check(wait(sender.omemo->setUp(), sender, peer)->success(), "Legacy lookup setup failed");
    const auto id = peer.omemo->ownDeviceId();
    const auto node = OmemoEncryption::legacyBundleNode(id);
    bool requested = false;
    replyOverride = [&](const QDomElement &iq, const Jid &) {
        if (pepOperations({ iq }, QStringLiteral("items"), node).isEmpty())
            return QDomElement();
        requested = true;
        auto result = error(iq, QStringLiteral("item-not-found"));
        const auto err = result.firstChildElement(QStringLiteral("error"));
        result.insertBefore(pepDocument.importNode(iq.firstChildElement(QStringLiteral("pubsub")), true), err);
        auto detail = result.firstChildElement(QStringLiteral("error"));
        detail.setAttribute(QStringLiteral("code"), QStringLiteral("404"));
        return result;
    };
    auto *missing = wait(sender.omemo->refreshBundle(peer.jid, id, Legacy), sender, peer);
    replyOverride = {};
    check(requested && !missing->success(), "Legacy bundle 404 was ignored");
    check(wait(sender.omemo->refreshBundle(peer.jid, id, Legacy), sender, peer)->success(),
          "A missing Legacy bundle prevented a later successful lookup");
}

void exerciseLegacyDiscovery(Endpoint &peer)
{
    Endpoint device(QStringLiteral("legacy-sender"));
    oldPepServices.insert(device.jid.bare());
    beginDisco(device);
    check(!wait(device.omemo->setUp(), device, peer)->success()
              && device.omemo->readyProtocols() == OmemoProtocols(Legacy),
          "Legacy sender did not initialize");
    const QString alternative = QStringLiteral("1");
    const auto    owner       = peer.jid.bare();
    const auto    id          = peer.omemo->ownDeviceId();
    const auto    bundleNode  = OmemoEncryption::legacyBundleNode(id);
    putPepItem(owner, bundleNode, alternative, pep.value(owner).value(bundleNode).value(Current));
    putPepItem(owner, LegacyList, alternative, pep.value(owner).value(LegacyList).value(Current));

    check(wait(device.omemo->refreshDevices(peer.jid, Legacy, true), device, peer)->success(),
          "device list or bundle with item id 1 could not be read");
    auto state = [&]() { return device.storage.allData().devices.value(owner).value(id).protocols.value(Legacy); };
    check(!state().keyId.isEmpty() && state().session.isEmpty(),
          "learning a fingerprint created a Double Ratchet session");
    check(wait(device.omemo->refreshBundle(peer.jid, id, Legacy), device, peer)->success() && state().session.isEmpty(),
          "refreshBundle created a session by default");

    QDomDocument document;
    auto         message = document.createElement(QStringLiteral("message"));
    document.appendChild(message);
    message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
    message.setAttribute(QStringLiteral("to"), owner);
    auto body = document.createElement(QStringLiteral("body"));
    body.appendChild(document.createTextNode(QStringLiteral("Legacy profile works")));
    message.appendChild(body);
    EncryptionContext context;
    context.recipients = { Jid(owner) };
    std::unique_ptr<EncryptedSession> session(device.omemo->startSession(EncryptionMethod::XmppStanza, context));
    auto                             *encrypted = wait(session->encrypt(message), device, peer);
    check(encrypted->success()
              && encrypted->stanza().firstChildElement(QStringLiteral("encrypted")).namespaceURI()
                  == OmemoEncryption::legacyNamespaceUri(),
          "the ready Legacy profile was not selected for a direct message");
    std::unique_ptr<EncryptedSession> incoming(peer.omemo->startSession(EncryptionMethod::XmppStanza, {}));
    auto                             *read = wait(incoming->decrypt(encrypted->stanza()), device, peer);
    check(read->success() && read->stanza().firstChildElement(QStringLiteral("body")).text() == body.text(),
          "the Legacy-only sender's encrypted message could not be decrypted");
    const auto ratchet = state().session;
    check(!ratchet.isEmpty() && wait(device.omemo->refreshBundle(peer.jid, id, Legacy, true), device, peer)->success()
              && state().session == ratchet,
          "refreshing a bundle replaced an established ratchet");

    DiscoItem capsItem;
    capsItem.setJid(peer.jid);
    capsItem.setNode(QStringLiteral("urn:iris:test:modern-only"));
    capsItem.setFeatures(Features(QStringList { OmemoEncryption::namespaceUri() }));
    const CapsSpec caps(capsItem);
    CapsRegistry::instance()->registerCaps(caps, capsItem);
    device.client.capsManager()->updateCaps(peer.jid, caps);
    EncryptionContext full;
    full.recipients   = { peer.jid };
    auto *unsupported = session->encrypt(message, full);
    check(unsupported->isFinished() && !unsupported->success() && unsupported->stanza().isNull()
              && device.omemo->availability(peer.jid) == EncryptionMethod::Availability::Unavailable,
          "a definite profile mismatch allowed a downgrade or appeared available");

    message.setAttribute(QStringLiteral("type"), QStringLiteral("groupchat"));
    auto *group = session->encrypt(message);
    check(group->isFinished() && !group->success() && group->stanza().isNull(),
          "an unavailable modern profile allowed a Legacy or plaintext groupchat stanza");
}

// Openfire 5.0.2 advertises publish-options but does not answer a
// modern bundle publication with max_items=max. The ready Legacy profile
// must be usable independently, even before the outstanding IQ finishes.
void exerciseProtocolOnlyClassification(Endpoint &endpoint)
{
    auto *manager = endpoint.client.encryptionManager();
    for (const auto &ns : { OmemoEncryption::namespaceUri(), OmemoEncryption::legacyNamespaceUri() }) {
        const auto envelope = QStringLiteral("<encrypted xmlns='%1'><header sid='123'/></encrypted>").arg(ns);
        const auto classify = [&](const QString &content) {
            QDomDocument doc;
            check(bool(doc.setContent(QStringLiteral("<message>") + content + QStringLiteral("</message>"), true)),
                  "Invalid protocol classification fixture");
            return manager->isProtocolOnlyStanza(doc.documentElement());
        };
        check(classify(envelope), "Key-only packet was not recognized");
        check(!classify(envelope + QStringLiteral("<body/>")), "Outer body was hidden");
        check(!classify(envelope + QStringLiteral("<reference/>")), "Outer reference was hidden");
        check(!classify(envelope + envelope), "Ambiguous encrypted envelopes were hidden");
        check(!classify(QStringLiteral("<encrypted xmlns='%1'><header sid='123'/><payload/></encrypted>").arg(ns)),
              "Encrypted payload was hidden");
        check(!classify(QStringLiteral("<encrypted xmlns='%1'><header sid='0'/></encrypted>").arg(ns)),
              "Invalid sender device was accepted");
        check(!classify(QStringLiteral("<encrypted xmlns='%1'><header sid='123'/><header sid='456'/></encrypted>").arg(ns)),
              "Ambiguous header was accepted");
    }
}

void exerciseUnansweredModernPublication(Endpoint &peer)
{
    Endpoint device(QStringLiteral("unanswered-modern"));
    auto *manager = device.client.encryptionManager();
    const auto method = device.omemo->id();
    check(!manager->checkMessageSend(method, peer.jid).isEmpty(), "Uninitialized profile passed message preflight");
    check(manager->checkMessageSend({}, peer.jid).isEmpty(), "Plaintext send was rejected");
    check(!manager->checkMessageSend(QStringLiteral("missing-method"), peer.jid).isEmpty(),
          "Missing encryption method passed preflight");
    const auto owner = device.jid.bare();
    accountPepFeatures[owner] = FullPepFeatures;
    accountPepFeatures[owner].removeAll(QStringLiteral("config-node-max"));
    QDomElement pending;
    int modernWrites = 0;
    dropPepRequest = [&](const QDomElement &iq, const Jid &sender) {
        const auto node = iq.firstChildElement(QStringLiteral("pubsub"))
                              .firstChildElement(QStringLiteral("publish"))
                              .attribute(QStringLiteral("node"));
        if (sender.bare() != owner || node != BundleNode)
            return false;
        ++modernWrites;
        pending = iq;
        return true;
    };
    beginDisco(device);
    auto *setup = device.omemo->setUp(QStringLiteral("Psi"));
    pump(device, peer);
    dropPepRequest = {};
    check(!setup->isFinished() && !pending.isNull() && modernWrites == 1
              && device.omemo->profileState(Modern) == State::Initializing
              && device.omemo->readyProtocols() == OmemoProtocols(Legacy),
          "An unanswered modern publication blocked the Legacy profile");

    DiscoItem item;
    item.setJid(peer.jid);
    item.setNode(QStringLiteral("urn:iris:test:both-profiles"));
    item.setFeatures(Features(QStringList { OmemoEncryption::namespaceUri(),
                                           LegacyList + QStringLiteral("+notify") }));
    const CapsSpec caps(item);
    CapsRegistry::instance()->registerCaps(caps, item);
    device.client.capsManager()->updateCaps(peer.jid, caps);
    check(device.omemo->availability(peer.jid) == EncryptionMethod::Availability::Available,
          "A peer supporting Legacy became unavailable during modern publication");

    QDomDocument doc;
    auto message = doc.createElement(QStringLiteral("message"));
    doc.appendChild(message);
    message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
    message.setAttribute(QStringLiteral("to"), peer.jid.full());
    auto body = doc.createElement(QStringLiteral("body"));
    body.appendChild(doc.createTextNode(QStringLiteral("Legacy while modern is pending")));
    message.appendChild(body);
    EncryptionContext context;
    context.recipients = { peer.jid };
    std::unique_ptr<EncryptedSession> session(device.omemo->startSession(EncryptionMethod::XmppStanza, context));
    auto *encrypted = wait(session->encrypt(message), device, peer);
    check(encrypted->success()
              && encrypted->stanza().firstChildElement(QStringLiteral("encrypted")).namespaceURI()
                  == OmemoEncryption::legacyNamespaceUri(),
          "Automatic profile selection failed while modern publication was pending");
    std::unique_ptr<EncryptedSession> incoming(peer.omemo->startSession(EncryptionMethod::XmppStanza, {}));
    auto *read = wait(incoming->decrypt(encrypted->stanza()), device, peer);
    check(read->success() && read->stanza().firstChildElement(QStringLiteral("body")).text() == body.text(),
          "Peer could not decrypt the Legacy message");

    check(manager->checkMessageSend(method, peer.jid).isEmpty(), "Ready Legacy peer failed message preflight");
    DiscoItem modernOnly;
    modernOnly.setJid(peer.jid);
    modernOnly.setNode(QStringLiteral("urn:iris:test:modern-only-preflight"));
    modernOnly.setFeatures(Features(QStringList { OmemoEncryption::namespaceUri() }));
    const CapsSpec modernCaps(modernOnly);
    CapsRegistry::instance()->registerCaps(modernCaps, modernOnly);
    device.client.capsManager()->updateCaps(peer.jid, modernCaps);
    check(!manager->checkMessageSend(method, peer.jid).isEmpty(),
          "A modern-only peer passed preflight while the modern profile was not ready");
    check(manager->checkMessageSend(method, Jid(peer.jid.bare())).isEmpty(),
          "Unknown resource caps prevented trying a ready profile");
    device.client.capsManager()->updateCaps(peer.jid, caps);

    // Complete the outstanding operation with a server timeout response.
    // This avoids a two-minute real Task timer in the deterministic test.
    check(device.client.rootTask()->take(error(pending, QStringLiteral("remote-server-timeout"))),
          "The delayed modern publication response was not matched");
    pump(device, peer);
    check(setup->isFinished() && !setup->success() && device.omemo->readyProtocols() == OmemoProtocols(Legacy)
              && device.omemo->profileState(Modern) == State::PublicationError,
          "A modern publication failure invalidated the working Legacy profile");
    check(setup->errorString().contains(BundleNode), "Publication error did not identify the failing node");
    check(wait(session->encrypt(message), device, peer)->success(), "Legacy stopped working after modern failure");
    accountPepFeatures.remove(owner);
}

void exerciseLists(Endpoint &peer, OmemoProtocol protocol)
{
    const bool legacy = protocol == Legacy;
    const auto node   = legacy ? LegacyList : DeviceNode;
    Endpoint   device(legacy ? QStringLiteral("freshness-legacy") : QStringLiteral("freshness-modern"));
    check(wait(device.omemo->setUp(QStringLiteral("Psi")), device, peer)->success(), "initial setup failed");
    const auto     owner          = device.jid.bare();
    const auto     id             = device.omemo->ownDeviceId();
    const uint32_t other          = id == 123456 ? 123457 : 123456;
    const uint32_t newer          = id == 234567 ? 234568 : 234567;
    const auto     published      = pep.value(owner).value(node).value(Current);
    const auto     labelSignature = QByteArray(64, 'A').toBase64();
    const auto     makeList       = [&](uint32_t extra, bool includeOwn) {
        auto list    = listFor(protocol, { extra });
        auto sibling = listed(list, extra);
        sibling.setAttribute(QStringLiteral("label"), QStringLiteral("Other laptop"));
        sibling.setAttribute(QStringLiteral("extension"), QStringLiteral("opaque"));
        if (!legacy)
            sibling.setAttribute(QStringLiteral("labelsig"), QString::fromLatin1(labelSignature));
        if (includeOwn)
            list.appendChild(pepDocument.importNode(listed(published, id), true));
        return list;
    };
    const auto alternate = legacy ? QStringLiteral("1") : QStringLiteral("autogenerated-id");
    putPepItem(owner, node, alternate, makeList(other, true));
    restartMethod(device);
    QList<QDomElement> sent;
    onStanza = [&](const Endpoint &from, QDomElement &iq) {
        if (&from == &device)
            sent.append(iq);
    };
    check(wait(device.omemo->setUp(), device, peer)->success() && active(device, protocol, other),
          "restored identity did not read the latest list item");
    const auto reads = pepOperations(sent, QStringLiteral("items"), node);
    check(reads.size() == 1
              && reads.constFirst()
                      .firstChildElement(QStringLiteral("pubsub"))
                      .firstChildElement(QStringLiteral("items"))
                      .attribute(QStringLiteral("max_items"))
                  == QStringLiteral("1"),
          "own list GET did not request the latest item");
    check(pepOperations(sent, QStringLiteral("publish"), node).isEmpty(),
          "an unchanged list was republished due to order, item id or label signature");

    restartMethod(device);
    const auto current = makeList(other, true);
    notifyList(device, node, alternate, current);
    sent.clear();
    check(wait(device.omemo->setUp(), device, peer)->success()
              && pepOperations(sent, QStringLiteral("items"), node).isEmpty()
              && pepOperations(sent, QStringLiteral("publish"), node).isEmpty(),
          "setup repeated the GET or SET after a valid initial PEP event");

    auto *first  = device.omemo->refreshDevices(device.jid, protocol);
    auto *second = device.omemo->refreshDevices(device.jid, protocol);
    check(device.stream.written.size() == 1, "simultaneous list reads were not coalesced");
    const auto stale   = serve(device.stream.written.takeFirst(), device.jid);
    const auto present = makeList(newer, true);
    putPepItem(owner, node, Current, present);
    notifyList(device, node, Current, present);
    device.client.rootTask()->take(stale);
    check(first->success() && second->success() && active(device, protocol, newer) && !active(device, protocol, other),
          "stale IQ beat the PEP event");
    check(device.stream.written.isEmpty(), "a newer identical announcement triggered a SET");

    // An event without the local device causes one correction without a GET.
    // A newer event during that SET remains authoritative after the IQ result.
    const auto missing = makeList(other, false);
    putPepItem(owner, node, Current, missing);
    notifyList(device, node, Current, missing);
    check(device.stream.written.size() == 1
              && pepOperations(device.stream.written, QStringLiteral("publish"), node).size() == 1,
          "reannouncement requested another list or issued multiple writes");
    const auto repaired = serve(device.stream.written.takeFirst(), device.jid);
    putPepItem(owner, node, Current, present);
    notifyList(device, node, Current, present);
    check(device.client.rootTask()->take(repaired) && device.stream.written.isEmpty() && active(device, protocol, newer)
              && !active(device, protocol, other),
          "SET replaced a newer PEP snapshot");

    sent.clear();
    check(wait(device.omemo->setUp(QStringLiteral("Renamed")), device, peer)->success(), "label update failed");
    check(pepOperations(sent, QStringLiteral("items"), node).isEmpty()
              && pepOperations(sent, QStringLiteral("publish"), node).size() == 1,
          "a label update sent the wrong number of list IQs");
    const auto renamed = pep.value(owner).value(node).value(Current);
    const auto sibling = listed(renamed, newer);
    check(listed(renamed, id).attribute(QStringLiteral("label")) == QStringLiteral("Renamed")
              && sibling.attribute(QStringLiteral("extension")) == QStringLiteral("opaque")
              && sibling.attribute(QStringLiteral("label")) == QStringLiteral("Other laptop")
              && (legacy || sibling.attribute(QStringLiteral("labelsig")).toLatin1() == labelSignature),
          "changing the local label erased a sibling device's metadata");

    auto      *read = device.omemo->refreshDevices(device.jid, protocol);
    const auto late = serve(device.stream.written.takeFirst(), device.jid);
    device.client.close();
    check(read->isFinished() && !read->success(), "disconnect did not cancel the outstanding IQ");
    device.connectStream();
    sent.clear();
    const auto fresh = listFor(protocol, { id, other });
    putPepItem(owner, node, Current, fresh);
    notifyList(device, node, Current, fresh);
    device.client.rootTask()->take(late);
    check(wait(device.omemo->setUp(), device, peer)->success() && active(device, protocol, other)
              && !active(device, protocol, newer) && pepOperations(sent, QStringLiteral("items"), node).isEmpty(),
          "a previous-connection response invalidated the new snapshot");
    onStanza = {};
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;

    Endpoint alice(QStringLiteral("alice"));
    Endpoint bob(QStringLiteral("bob"));
    Endpoint carol(QStringLiteral("carol"));
    exerciseProtocolOnlyClassification(alice);
    for (auto endpoint : { &alice, &bob, &carol }) {
        auto setUp = wait(endpoint->omemo->setUp(), *endpoint, *endpoint);
        check(setUp->success(), "OMEMO was not set up");
    }
    if (!alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Omemo2)) {
        qInfo("OMEMO bundle item tests skipped: no OMEMO 2");
        pep.clear();
        return 0;
    }
    // Do not silently skip Legacy coverage when a provider implements GCM
    // but its optional InfoContext does not enumerate the cipher.
    const auto legacyCipher = QCA::Cipher::withAlgorithms(
        QStringLiteral("aes128"), QCA::Cipher::GCM, QCA::Cipher::NoPadding);
    check(alice.omemo->supportedProtocols().testFlag(Legacy) == QCA::isSupported(QStringList { legacyCipher }),
          "Legacy profile detection does not match the available AES-GCM capability");
    if (alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Legacy)) {
        for (const auto failedProtocol : { OmemoProtocol::Omemo2, OmemoProtocol::Legacy }) {
            Endpoint   device(failedProtocol == OmemoProtocol::Omemo2 ? QStringLiteral("legacy-only-pep")
                                                                      : QStringLiteral("modern-only-pep"));
            const auto failedModern = failedProtocol == OmemoProtocol::Omemo2;
            rejectPepWrite          = [failedModern](const QString &node) {
                return failedModern
                             ? node == OmemoEncryption::bundlesNode()
                             : node.startsWith(OmemoEncryption::legacyNamespaceUri() + QStringLiteral(".bundles:"));
            };
            auto      *setup        = wait(device.omemo->setUp(), device, alice);
            const auto owner        = device.jid.bare();
            const auto id           = device.omemo->ownDeviceId();
            const auto legacyBundle = OmemoEncryption::legacyBundleNode(id);
            const auto modern = pep.value(owner).value(OmemoEncryption::bundlesNode()).contains(QString::number(id));
            const auto legacy = pep.value(owner).value(legacyBundle).contains(QStringLiteral("current"));
            check(!setup->success() && device.omemo->isReady(), "Partial setup must preserve local identity");
            check(modern == !failedModern && legacy == failedModern, "One failed bundle blocked the other profile");
            check(pep.value(owner).contains(OmemoEncryption::devicesNode()) == !failedModern
                      && pep.value(owner).contains(OmemoEncryption::legacyDevicesNode()) == failedModern,
                  "A failed bundle was advertised, or the working profile was not announced");
            check(setup->metadata().details.value(QStringLiteral("successfulProfiles")).toStringList().size() == 1
                      && setup->metadata().details.value(QStringLiteral("profileErrors")).toMap().size() == 1,
                  "Partial publication result was lost");
            auto *republish = wait(device.omemo->publishOwnBundle(), device, alice);
            check(!republish->success()
                      && republish->metadata().details.value(QStringLiteral("successfulProfiles")).toStringList().size()
                          == 1,
                  "Bundle replenishment did not attempt both profiles independently");
            rejectPepWrite = {};
            auto *retry    = wait(device.omemo->setUp(), device, alice);
            check(retry->success() && device.omemo->ownDeviceId() == id, "Publication retry changed local identity");
        }
    }
    const bool legacyAvailable = alice.omemo->supportedProtocols().testFlag(Legacy);
    exerciseSignedPreKeyRotation(alice);
    exercisePepDiscovery(alice, legacyAvailable);
    exerciseRegistration(alice, legacyAvailable);
    exerciseLists(alice, Modern);
    if (legacyAvailable) {
        exerciseLists(alice, Legacy);
        exerciseNodeRepair(alice);
        exerciseMissingLegacyBundle(alice);
        exerciseLegacyDiscovery(alice);
        exerciseUnansweredModernPublication(alice);
    }

    const auto bobId   = bob.omemo->ownDeviceId();
    const auto bundles = OmemoEncryption::bundlesNode();
    const auto bobJid  = bob.jid.bare();

    // Bob's bundles node holds only the bundle of his other device (carol's keys stand in for it), and the
    // server answers with it whatever item is asked for.
    const auto bobBundle = pep[bobJid][bundles].value(QString::number(bobId));
    check(!bobBundle.isNull(), "bob's OMEMO 2 bundle was not published");
    pep[bobJid][bundles].clear();
    pep[bobJid][bundles][QString::number(carol.omemo->ownDeviceId())]
        = pep[carol.jid.bare()][bundles].value(QString::number(carol.omemo->ownDeviceId()));
    pepIgnoresItemIds = true;
    QDomDocument document;
    const auto   content = fingerprint(document);
    auto wrong = wait(alice.omemo->encryptElement(bob.jid, OmemoProtocol::Omemo2, content, { bobId }), alice, bob);
    check(!wrong->success(), "an element was encrypted with another device's bundle");
    check(pinned(alice, bob.jid, bobId).isEmpty(), "another device's identity was pinned");

    // With his own item the encryption works and bob can read it.
    pep[bobJid][bundles][QString::number(bobId)] = bobBundle;
    auto right = wait(alice.omemo->encryptElement(bob.jid, OmemoProtocol::Omemo2, content, { bobId }), alice, bob);
    check(right->success(), "the element was not encrypted with the device's own bundle");
    auto read = wait(bob.omemo->decryptElement(alice.jid, right->stanza()), alice, bob);
    check(read->success(), "the element encrypted with the right bundle was not decrypted");
    pepIgnoresItemIds = false;

    // An identity pinned for two devices by an earlier build is ambiguous. Restart must preserve the working
    // session until the device's own bundle confirms the pin or proves it wrong.
    Endpoint bobOther(QStringLiteral("bob"));
    auto     otherSetUp = wait(bobOther.omemo->setUp(), bobOther, bobOther);
    check(otherSetUp->success(), "bob's second device was not set up");
    const auto key       = pinned(alice, bob.jid, bobId);
    const auto otherId   = bobOther.omemo->ownDeviceId();
    auto       data      = alice.storage.allData();
    auto       duplicate = data.devices.value(bobJid).value(bobId);
    check(!key.isEmpty() && !duplicate.protocols.value(OmemoProtocol::Omemo2).session.isEmpty(),
          "bob's identity and session were not stored");
    const auto originalSession = duplicate.protocols.value(OmemoProtocol::Omemo2).session;
    const auto otherKey        = bobOther.storage.allData().ownDevice->publicIdentityKey;
    check(otherKey != key, "the fixture needs distinct device identities");
    delete alice.omemo;
    alice.storage.addDevice(bobJid, otherId, duplicate);
    alice.omemo = new OmemoEncryption(&alice.client, &alice.storage, &alice.trust);
    check(alice.omemo->isReady(), "OMEMO did not restart");
    check(wait(alice.omemo->setUp(), alice, bob)->success(), "restarted profiles were not published");
    check(
        pinned(alice, bob.jid, bobId) == key && pinned(alice, bob.jid, otherId) == key
            && alice.storage.allData().devices.value(bobJid).value(bobId).protocols.value(OmemoProtocol::Omemo2).session
                == originalSession,
        "restart discarded a working session before checking its device's bundle");
    auto again = wait(alice.omemo->encryptElement(bob.jid, OmemoProtocol::Omemo2, content, { bobId }), alice, bob);
    check(again->success() && pinned(alice, bob.jid, bobId) == key,
          "the device's own bundle did not preserve its correct identity");
    auto readAgain = wait(bob.omemo->decryptElement(alice.jid, again->stanza()), alice, bob);
    check(readAgain->success(), "the element using the preserved session was not decrypted");

    // The other device's own bundle proves the copied pin wrong: replace both the pin and its old session.
    auto repaired = wait(alice.omemo->encryptElement(bob.jid, OmemoProtocol::Omemo2, content, { otherId }), alice, bob);
    check(repaired->success() && pinned(alice, bob.jid, otherId) == otherKey,
          "the ambiguous identity was not repaired from the device's own bundle");
    const auto repairedSession
        = alice.storage.allData().devices.value(bobJid).value(otherId).protocols.value(OmemoProtocol::Omemo2).session;
    check(!repairedSession.isEmpty() && repairedSession != originalSession,
          "the session built for the wrong identity was retained");
    auto readOther = wait(bobOther.omemo->decryptElement(alice.jid, repaired->stanza()), alice, bobOther);
    check(readOther->success(), "the repaired session did not reach the intended device");

    // Sanitizing the own PEP data retires an own device that has no bundle at all, and keeps one whose OMEMO 2
    // bundle a one-item node lost but whose legacy bundle (a node per device) is there.
    if (alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Legacy)) {
        const auto     aliceJid = alice.jid.bare();
        const uint32_t dead = 111111, legacyOnly = 222222;
        const auto     ownId = alice.omemo->ownDeviceId();
        auto           list  = [](const QString &ns, const QString &root, std::initializer_list<uint32_t> ids) {
            auto element = pepDocument.createElementNS(ns, root);
            for (const auto id : ids) {
                auto device = pepDocument.createElementNS(ns, QStringLiteral("device"));
                device.setAttribute(QStringLiteral("id"), QString::number(id));
                element.appendChild(device);
            }
            return element;
        };
        const auto legacyNs = QStringLiteral("eu.siacs.conversations.axolotl");
        putPepItem(aliceJid, OmemoEncryption::devicesNode(), Current,
                   list(OmemoEncryption::namespaceUri(), QStringLiteral("devices"), { ownId, dead, legacyOnly }));
        putPepItem(aliceJid, OmemoEncryption::legacyDevicesNode(), Current,
                   list(legacyNs, QStringLiteral("list"), { ownId, dead, legacyOnly }));
        const auto bobLegacy = pep[bobJid][legacyNs + QStringLiteral(".bundles:") + QString::number(bobId)];
        check(!bobLegacy.isEmpty(), "bob's legacy bundle was not published");
        pep[aliceJid][legacyNs + QStringLiteral(".bundles:") + QString::number(legacyOnly)] = bobLegacy;
        notifyList(alice, OmemoEncryption::devicesNode(), Current,
                   pep.value(aliceJid).value(OmemoEncryption::devicesNode()).value(Current));
        notifyList(alice, OmemoEncryption::legacyDevicesNode(), Current,
                   pep.value(aliceJid).value(OmemoEncryption::legacyDevicesNode()).value(Current));

        auto sanitize = wait(alice.omemo->sanitizeOwnPep(), alice, bob);
        check(sanitize->success(), "sanitizing the own PEP data failed");
        const auto listed = [&](const QString &node) {
            QList<uint32_t> ids;
            const auto      element = pep[aliceJid][node].value(QStringLiteral("current"));
            for (auto device = element.firstChildElement(QStringLiteral("device")); !device.isNull();
                 device      = device.nextSiblingElement(QStringLiteral("device")))
                ids.append(device.attribute(QStringLiteral("id")).toUInt());
            return ids;
        };
        for (const auto &node : { OmemoEncryption::devicesNode(), OmemoEncryption::legacyDevicesNode() }) {
            const auto ids = listed(node);
            check(ids.contains(ownId) && ids.contains(legacyOnly) && !ids.contains(dead),
                  "sanitizing did not retire exactly the own device without any bundle");
        }
    }

    // A missing modern bundle on one device must not downgrade the others.
    if (alice.omemo->supportedProtocols().testFlag(OmemoProtocol::Legacy)) {
        Endpoint dave(QStringLiteral("dave"));
        Endpoint erin(QStringLiteral("erin"));
        for (auto endpoint : { &dave, &erin }) {
            auto setUp = wait(endpoint->omemo->setUp(), dave, erin);
            check(setUp->success(), "OMEMO was not set up");
        }
        const auto     legacyNs = QStringLiteral("eu.siacs.conversations.axolotl");
        const auto     erinJid  = erin.jid.bare();
        const auto     erinId   = erin.omemo->ownDeviceId();
        const uint32_t second   = 333333;
        auto           list     = [](const QString &ns, const QString &root, std::initializer_list<uint32_t> ids) {
            auto element = pepDocument.createElementNS(ns, root);
            for (const auto id : ids) {
                auto device = pepDocument.createElementNS(ns, QStringLiteral("device"));
                device.setAttribute(QStringLiteral("id"), QString::number(id));
                element.appendChild(device);
            }
            return element;
        };
        const auto send = [&](const QString &to) {
            QDomDocument document;
            auto         message = document.createElement(QStringLiteral("message"));
            message.setAttribute(QStringLiteral("to"), to);
            message.setAttribute(QStringLiteral("type"), QStringLiteral("chat"));
            auto body = document.createElement(QStringLiteral("body"));
            const auto url = QStringLiteral("aesgcm://example.org/file#") + QString(88, QLatin1Char('a'));
            body.appendChild(document.createTextNode(url));
            message.appendChild(body);
            auto reference = document.createElementNS(QStringLiteral("urn:xmpp:reference:0"), QStringLiteral("reference"));
            reference.setAttribute(QStringLiteral("uri"), url);
            message.appendChild(reference);
            document.appendChild(message);
            EncryptionContext context;
            context.recipients = { Jid(to) };
            context.setBodyOnlyFallback();
            std::unique_ptr<EncryptedSession> session(dave.omemo->startSession(EncryptionMethod::XmppStanza, context));
            auto                              job = wait(session->encrypt(message), dave, erin);
            check(job->success(), "the chat message was not encrypted");
            check(!job->stanza().ownerDocument().toByteArray().contains(url.toUtf8()),
                  "the encrypted file URL escaped into the outer stanza");
            check(job->stanza().firstChildElement(QStringLiteral("reference")).isNull(),
                  "the protected reference escaped into the outer stanza");
            QStringList profiles;
            for (auto block = job->stanza().firstChildElement(QStringLiteral("encrypted")); !block.isNull();
                 block = block.nextSiblingElement(QStringLiteral("encrypted")))
                profiles.append(block.namespaceURI());
            return profiles;
        };
        check(send(erinJid) == QStringList{OmemoEncryption::namespaceUri()},
              "a message to devices with OMEMO 2 bundles left OMEMO 2");

        // No cached PEP state or full-resource caps for this legacy-only recipient.
        Endpoint frank(QStringLiteral("frank"));
        check(wait(frank.omemo->setUp(), frank, dave)->success(), "legacy peer setup failed");
        const auto frankJid = frank.jid.bare();
        pep[frankJid].remove(OmemoEncryption::devicesNode());
        pep[frankJid].remove(OmemoEncryption::bundlesNode());
        check(send(frankJid) == QStringList{legacyNs},
              "a cold bare-JID send did not fall back after an empty OMEMO 2 list");

        pep[erinJid][OmemoEncryption::devicesNode()][QStringLiteral("current")]
            = list(OmemoEncryption::namespaceUri(), QStringLiteral("devices"), { erinId, second });
        pep[erinJid][OmemoEncryption::legacyDevicesNode()][QStringLiteral("current")]
            = list(legacyNs, QStringLiteral("list"), { erinId, second });
        pep[erinJid][legacyNs + QStringLiteral(".bundles:") + QString::number(second)]
            = pep[carol.jid.bare()]
                 [legacyNs + QStringLiteral(".bundles:") + QString::number(carol.omemo->ownDeviceId())];
        auto refresh       = wait(dave.omemo->refreshDevices(erin.jid, OmemoProtocol::Omemo2, false), dave, erin);
        auto refreshLegacy = wait(dave.omemo->refreshDevices(erin.jid, OmemoProtocol::Legacy, false), dave, erin);
        check(refresh->success() && refreshLegacy->success(), "erin's device lists were not read");
        check(send(erinJid) == QStringList{OmemoEncryption::namespaceUri(), legacyNs},
              "missing mixed coverage for a device without an OMEMO 2 bundle");
    }

    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    qInfo("OMEMO bundle item tests passed");
    pep.clear();
    return 0;
}
