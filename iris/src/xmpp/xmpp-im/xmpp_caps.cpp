/*
 * capsregistry.cpp
 * Copyright (C) 2006-2016  Remko Troncon, Sergey Ilinykh
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

/*
 * We have one global CapsRegistry to cache disco results from all application.
 * Each Client has its own CapsManager to control caps just for an Account.
 * Caps result is stored in CapsInfo class and <c> node from presence
 * goes to CapsSpec.
 */

#include "xmpp_caps.h"

#include "../xmpp-core/parser.h"

#include "xmpp_client.h"
#include "xmpp_discoinfotask.h"
#include "xmpp_features.h"
#include "xmpp_xmlcommon.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDomElement>
#include <QFile>
#include <QTimer>

namespace XMPP {
QDomElement CapsInfo::toXml(QDomDocument *doc) const
{
    QDomElement caps = doc->createElement("info");
    caps.appendChild(textTag(doc, "atime", _lastSeen.toString(Qt::ISODate)));
    caps.appendChild(_disco.toDiscoInfoResult(doc));
    return caps;
}

CapsInfo CapsInfo::fromXml(const QDomElement &caps)
{
    QDateTime lastSeen = QDateTime::fromString(caps.firstChildElement("atime").text(), Qt::ISODate);
    if (!lastSeen.isValid())
        return {};
    DiscoItem item     = DiscoItem::fromDiscoInfoResult(caps.firstChildElement("query"));
    if (item.features().isEmpty()) { // it's hardly possible if client does not support anything.
        return CapsInfo();
    }
    return CapsInfo(item, lastSeen);
}

// -----------------------------------------------------------------------------

/**
 * \class CapsRegistry
 * \brief A singleton class managing the capabilities of clients.
 */
CapsRegistry *CapsRegistry::instance_ = nullptr;

/**
 * \brief Default constructor.
 */
CapsRegistry::CapsRegistry(QObject *parent) : QObject(parent) { }

CapsRegistry *CapsRegistry::instance()
{
    if (!instance_) {
        instance_ = new CapsRegistry(qApp);
    }
    return instance_;
}

void CapsRegistry::setInstance(CapsRegistry *instance) { instance_ = instance; }

/**
 * \brief Convert all capabilities info to XML.
 */
void CapsRegistry::save()
{
    // Generate XML
    QDomDocument doc;
    QDomElement  capabilities = doc.createElement("capabilities");
    doc.appendChild(capabilities);
    const auto validTime = QDateTime::currentDateTimeUtc().addMonths(-3);
    for (auto entry = capsInfo_.cbegin(); entry != capsInfo_.cend(); ++entry) {
        if (entry->lastSeen() <= validTime)
            continue;
        const auto hashName = CapsSpec::cryptoMap().key(*entry.key().hashAlgorithm());
        if (hashName.isEmpty())
            continue;
        QDomElement info = entry->toXml(&doc);
        info.setAttribute("node", entry.key().flatten());
        info.setAttribute("hash", hashName);
        capabilities.appendChild(info);
    }

    saveData(doc.toString().toUtf8());
}

void CapsRegistry::saveData(const QByteArray &data)
{
    Q_UNUSED(data)
    return;
}

QByteArray CapsRegistry::loadData() { return QByteArray(); }

/**
 * \brief Sets the file to save the capabilities info to
 */
void CapsRegistry::load()
{
    QByteArray data = loadData();
    if (data.isEmpty()) {
        return;
    }

    // Stage verified records so a malformed tail cannot partially update the registry.
    auto pending = capsInfo_;
    const auto validTime = QDateTime::currentDateTime().addMonths(-3);
    const auto loadEntry = [&](const QDomElement &i) {
        if (i.tagName() == "info") {
            const auto node = i.attribute("node");
            const auto sep = node.lastIndexOf(QLatin1Char('#'));
            if (sep <= 0 || sep + 1 >= node.length())
                return;
            const auto info = CapsInfo::fromXml(i);
            if (!info.isValid() || info.lastSeen() <= validTime)
                return;

            const auto version = node.mid(sep + 1);
            const auto &algorithms = CapsSpec::cryptoMap();
            const auto hashName = i.attribute("hash");
            // Old caches did not record the hash algorithm. Recover the entry
            // only when a supported algorithm actually verifies its full disco.
            for (auto algo = algorithms.cbegin(); algo != algorithms.cend(); ++algo) {
                if (!hashName.isEmpty() && algo.key() != hashName)
                    continue;
                if (info.disco().capsHash(algo.value()) != version)
                    continue;
                const CapsSpec spec(node.left(sep), algo.value(), version);
                const auto existing = pending.constFind(spec);
                if (existing == pending.cend() || existing->lastSeen() < info.lastSeen())
                    pending.insert(spec, info);
                break;
            }
        } else {
            qWarning("capsregistry.cpp: Unknown element");
        }
    };
    if (!Parser::visitDocumentChildren(data, QStringLiteral("capabilities"), loadEntry)) {
        qWarning("CapsRegistry: Cannot parse input");
        return;
    }
    capsInfo_.swap(pending);
}

/**
 * \brief Registers capabilities of a client.
 */
void CapsRegistry::registerCaps(const CapsSpec &spec, const DiscoItem &item)
{
    if (!spec.isValid() || item.capsHash(*spec.hashAlgorithm()) != spec.version())
        return;
    if (isRegistered(spec)) {
        touch(spec);
        return;
    }
    capsInfo_.insert(spec, CapsInfo(item));
    emit registered(spec);
}

const CapsInfo *CapsRegistry::find(const CapsSpec &spec) const
{
    if (!spec.isValid())
        return nullptr;
    const auto entry = capsInfo_.constFind(spec);
    return entry == capsInfo_.cend() ? nullptr : &entry.value();
}

bool CapsRegistry::isRegistered(const CapsSpec &spec) const { return find(spec) != nullptr; }

DiscoItem CapsRegistry::disco(const CapsSpec &spec) const
{
    const auto *entry = find(spec);
    return entry ? entry->disco() : DiscoItem();
}

Features CapsRegistry::features(const CapsSpec &spec) const
{
    const auto *entry = find(spec);
    return entry ? entry->disco().features() : Features();
}

void CapsRegistry::touch(const CapsSpec &spec)
{
    if (!spec.isValid())
        return;
    const auto entry = capsInfo_.find(spec);
    if (entry != capsInfo_.end())
        entry->touch();
}

// Compatibility for consumers that used the old flattened-node API. Try the
// small, fixed set of supported algorithms, but never return an ambiguous hit.
const CapsInfo *CapsRegistry::find(const QString &node) const
{
    const auto sep = node.lastIndexOf(QLatin1Char('#'));
    if (sep <= 0 || sep + 1 >= node.size())
        return nullptr;
    const auto prefix = node.left(sep);
    const auto version = node.mid(sep + 1);
    const auto &algorithms = CapsSpec::cryptoMap();
    const CapsInfo *found = nullptr;
    for (auto algo = algorithms.cbegin(); algo != algorithms.cend(); ++algo) {
        if (const auto *entry = find(CapsSpec(prefix, algo.value(), version))) {
            if (found)
                return nullptr;
            found = entry;
        }
    }
    return found;
}

bool CapsRegistry::isRegistered(const QString &node) const { return find(node) != nullptr; }

DiscoItem CapsRegistry::disco(const QString &node) const
{
    const auto *entry = find(node);
    return entry ? entry->disco() : DiscoItem();
}

/*--------------------------------------------------------------
  _____                __  __
 / ____|              |  \/  |
| |     __ _ _ __  ___| \  / | __ _ _ __   __ _  __ _  ___ _ __
| |    / _` | '_ \/ __| |\/| |/ _` | '_ \ / _` |/ _` |/ _ \ '__|
| |___| (_| | |_) \__ \ |  | | (_| | | | | (_| | (_| |  __/ |
 \_____\__,_| .__/|___/_|  |_|\__,_|_| |_|\__,_|\__, |\___|_|
            | |                                  __/ |
            |_|                                 |___/

--------------------------------------------------------------*/

/**
 * \class CapsManager
 * \brief A class managing all the capabilities of JIDs and their
 * clients.
 */

/**
 * \brief Default constructor.
 */
CapsManager::CapsManager(Client *client) : QObject(client), client_(client), isEnabled_(true)
{
    connect(CapsRegistry::instance(), &CapsRegistry::registered, this, &CapsManager::capsRegistered);
}

CapsManager::~CapsManager() { }

/**
 * \brief Checks whether the caps manager is enabled (and does lookups).
 */
bool CapsManager::isEnabled() { return isEnabled_; }

/**
 * \brief Enables or disables the caps manager.
 */
void CapsManager::setEnabled(bool b)
{
    if (isEnabled_ == b)
        return;
    isEnabled_ = b;
    emit enabledChanged();
}

/**
 * \brief Registers new incoming capabilities information of a JID.
 * If the features of the entity are unknown, discovery requests are sent to
 * retrieve the information.
 *
 * @param jid The entity's JID
 * @param node The entity's caps node
 * @param ver The entity's caps version
 * @param ext The entity's caps extensions
 */
void CapsManager::updateCaps(const Jid &jid, const CapsSpec &c)
{
    const bool changed = capsSpec(jid) != c;
    observeCaps(jid, c);
    if (changed)
        requestCaps(jid);
}

void CapsManager::observeCaps(const Jid &jid, const CapsSpec &c)
{
    // Other resources of our account are independent peers.
    if (jid.compare(client_->jid()))
        return;

    if (c.isValid())
        CapsRegistry::instance()->touch(c);
    const auto old = capsSpecs_.value(jid.full());
    if (old == c)
        return;

    if (old.isValid()) {
        auto it = capsJids_.find(old);
        if (it != capsJids_.end()) {
            it->removeAll(jid.full());
            if (it->isEmpty())
                capsJids_.erase(it);
        }
    }

    if (c.isValid()) {
        capsSpecs_.insert(jid.full(), c);
        capsJids_[c].append(jid.full());
    } else {
        capsSpecs_.remove(jid.full());
    }
    emit capsChanged(jid);
}

void CapsManager::resolveCaps(const Jid &jid, QObject *context, std::function<void(Resolution)> done, int timeoutMs)
{
    if (!context || !done)
        return;
    const auto spec = capsSpec(jid);
    if (CapsRegistry::instance()->isRegistered(spec)) {
        done(Resolution::Ready);
        return;
    }
    if (!isEnabled() || !spec.isValid() || !client_->hasStream()) {
        done(Resolution::Unavailable);
        return;
    }

    // All callbacks run on the client thread. Stop before invoking user code
    // since it can synchronously change presence or destroy the context.
    auto *timer = new QTimer(context);
    timer->setTimerType(Qt::PreciseTimer);
    const auto finish = [timer, done = std::move(done)](Resolution result) {
        if (!timer->isActive())
            return;
        timer->stop();
        timer->deleteLater();
        done(result);
    };
    connect(timer, &QTimer::timeout, timer, [finish] { finish(Resolution::Timeout); });
    connect(this, &CapsManager::capsChanged, timer, [this, jid, spec, finish](const Jid &changed) {
        if (changed == jid)
            finish(capsSpec(jid) == spec ? Resolution::Ready : Resolution::Changed);
    });
    connect(this, &CapsManager::capsRequestFinished, timer, [spec, finish](const CapsSpec &completed) {
        if (completed == spec)
            finish(CapsRegistry::instance()->isRegistered(spec) ? Resolution::Ready : Resolution::Failed);
    });
    timer->start(qMax(0, timeoutMs));
    requestCaps(jid);
}

bool CapsManager::requestCaps(const Jid &jid)
{
    const auto spec = capsSpec(jid);
    if (!isEnabled() || !spec.isValid())
        return false;
    const auto node = spec.flatten();
    if (CapsRegistry::instance()->isRegistered(spec) || pendingSpecs_.contains(spec))
        return false;
    pendingSpecs_.insert(spec);
    auto *disco = new JT_DiscoInfo(client_->rootTask());
    disco->setAllowCache(false);
    connect(disco, &JT_DiscoInfo::finished, this, &CapsManager::discoFinished);
    const auto cleanup = connect(disco, &QObject::destroyed, this, [this, spec] { pendingSpecs_.remove(spec); });
    connect(disco, &JT_DiscoInfo::finished, this, [this, spec, cleanup] {
        // discoFinished has already processed the reply. Release the slot
        // before notifying consumers so a retry can start immediately.
        disconnect(cleanup);
        pendingSpecs_.remove(spec);
        emit capsRequestFinished(spec);
    });
    disco->setProperty("_irisCapsRequestedNode", node);
    disco->setProperty("_irisCapsRequestedAlgorithm", int(*spec.hashAlgorithm()));
    disco->get(jid, node);
    disco->go(true);
    return true;
}

/**
 * \brief Removes all feature information for a given JID.
 *
 * @param jid The entity's JID
 */
void CapsManager::disableCaps(const Jid &jid)
{
    // qDebug() << QString("caps.cpp: Disabling caps for %1.").arg(QString(jid.full()).replace('%',"%%"));
    if (capsEnabled(jid)) {
        auto it = capsJids_.find(capsSpecs_[jid.full()]);
        if (it != capsJids_.end()) {
            it->removeAll(jid.full());
            if (it->isEmpty())
                capsJids_.erase(it);
        }
        capsSpecs_.remove(jid.full());
        emit capsChanged(jid);
    }
}

/**
 * \brief Called when a reply to disco#info request was received.
 * If the result was succesful, the resulting features are recorded in the
 * features database for the requested node, and all the affected jids are
 * put in the queue for update notification.
 */
void CapsManager::discoFinished()
{
    JT_DiscoInfo *task = static_cast<JT_DiscoInfo *>(sender());
    const auto node = task->property("_irisCapsRequestedNode").toString();
    const auto spec = capsSpec(task->jid());
    if (task->success() && spec.flatten() == node && spec.hashAlgorithm()
        && int(*spec.hashAlgorithm()) == task->property("_irisCapsRequestedAlgorithm").toInt())
        updateDisco(task->jid(), task->item());
}

void CapsManager::updateDisco(const Jid &jid, const DiscoItem &item)
{
    CapsSpec cs = capsSpecs_.value(jid.full());
    if (!cs.isValid()) {
        return;
    }
    CapsRegistry::instance()->registerCaps(cs, item);
}

/**
 * \brief This slot is called whenever capabilities of a client were discovered.
 * All jids with the corresponding client are updated.
 */
void CapsManager::capsRegistered(const CapsSpec &cs)
{
    // Notify affected jids.
    const auto recipients = capsJids_.value(cs);
    for (const QString &s : recipients) {
        // qDebug() << QString("caps.cpp: Notifying %1.").arg(s.replace('%',"%%"));
        emit capsChanged(s);
    }
}

/**
 * \brief Checks whether a given JID is broadcastingn its entity capabilities.
 */
bool CapsManager::capsEnabled(const Jid &jid) const { return capsSpecs_.contains(jid.full()); }

/**
 * \brief Requests the list of features of a given JID.
 */
XMPP::DiscoItem CapsManager::disco(const Jid &jid) const
{
    return CapsRegistry::instance()->disco(capsSpec(jid));
}

/**
 * \brief Requests the list of features of a given JID.
 */
XMPP::Features CapsManager::features(const Jid &jid) const { return CapsRegistry::instance()->features(capsSpec(jid)); }

/**
 * \brief Returns the client name of a given jid.
 * \param jid the jid to retrieve the client name of
 */
QString CapsManager::clientName(const Jid &jid) const
{
    if (capsEnabled(jid)) {
        CapsSpec cs = capsSpecs_[jid.full()];
        QString  name;

        if (CapsRegistry::instance()->isRegistered(cs)) {
            DiscoItem disco = CapsRegistry::instance()->disco(cs);
            XData     si    = disco.registeredExtension(QLatin1String("urn:xmpp:dataforms:softwareinfo"));
            if (si.isValid()) {
                name = si.getField("software").value().value(0);
            }

            if (name.isEmpty()) {
                const DiscoItem::Identities &i = disco.identities();
                if (i.count() > 0) {
                    name = i.first().name;
                }
            }
        }

        // Try to be intelligent about the name
        if (name.isEmpty()) {
            const QString &node     = cs.node();
            int            startPos = 0, ds = 0;
            if (node.startsWith(QStringLiteral("http://")))
                startPos = 7;
            else if (node.startsWith(QStringLiteral("https://")))
                startPos = 8;
            if (QStringView { node }.mid(startPos).startsWith(QStringLiteral("www.")))
                startPos += 4;
            if (node.endsWith(QStringLiteral("/caps"))) {
                ds = 5;
            }

            name = QStringView { node }.mid(startPos, node.size() - startPos - ds).toString();
        }

        return name;
    } else {
        return QString();
    }
}

/**
 * \brief Returns the client version of a given jid.
 */
QString CapsManager::clientVersion(const Jid &jid) const
{
    if (!capsEnabled(jid))
        return QString();

    QString         version;
    const CapsSpec &cs     = capsSpecs_[jid.full()];
    if (CapsRegistry::instance()->isRegistered(cs)) {
        XData form = CapsRegistry::instance()->disco(cs).registeredExtension("urn:xmpp:dataforms:softwareinfo");
        version    = form.getField("software_version").value().value(0);
    }

    return version;
}

/**
 * \brief Returns the OS version of a given jid.
 */
QString CapsManager::osVersion(const Jid &jid) const
{
    QString os_str;
    if (capsEnabled(jid)) {
        const auto cs = capsSpec(jid);
        if (CapsRegistry::instance()->isRegistered(cs)) {
            XData form = CapsRegistry::instance()->disco(cs).registeredExtension("urn:xmpp:dataforms:softwareinfo");
            os_str     = form.getField("os").value().value(0).trimmed();
            if (!os_str.isEmpty()) {
                QString os_ver = form.getField("os_version").value().value(0).trimmed();
                if (!os_ver.isEmpty())
                    os_str.append(" " + os_ver);
            }
        }
    }
    return os_str;
}

CapsSpec CapsManager::capsSpec(const Jid &jid) const { return capsSpecs_.value(jid.full()); }
} // namespace XMPP
