/*
 * xmpp_serverinfomanager.cpp
 * Copyright (C) 2006-2019  Remko Troncon, Sergey Ilinykh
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

#include "xmpp_serverinfomanager.h"

#include "xmpp_caps.h"
#include "xmpp_client.h"
#include "xmpp_tasks.h"

namespace XMPP {
ServerInfoManager::ServerInfoManager(Client *client) : QObject(client), _client(client), _canMessageCarbons(false)
{
    // NOTE we can use this class for any server, but for this we shouldn't use roster signal here
    connect(_client, &Client::rosterRequestFinished, this, &ServerInfoManager::initialize, Qt::QueuedConnection);
    connect(_client, &Client::disconnected, this, &ServerInfoManager::deinitialize);
}

void ServerInfoManager::reset()
{
    for (auto *task : { _serverDisco.data(), _accountDisco.data() }) {
        if (task) {
            task->setAllowCache(false);
            task->safeDelete();
        }
    }
    _serverDisco.clear();
    _accountDisco.clear();
    _accountDiscovery     = AccountDiscovery::NotStarted;
    _hasPEP               = false;
    _serverFeaturesReady  = false;
    _serverFeatures       = Features();
    _accountFeatures      = Features();
    _hasPersistentStorage = false;
    _canMessageCarbons    = false;
    _multicastService.clear();
    _extraServerInfo.clear();
    disconnect(CapsRegistry::instance());
}

void ServerInfoManager::initialize()
{
    if (!_client->isActive() || !_client->hasStream() || _accountDiscovery != AccountDiscovery::NotStarted)
        return;
    _accountDiscovery = AccountDiscovery::InProgress;

    {
        JT_DiscoInfo *jt = new JT_DiscoInfo(_client->rootTask());
        _serverDisco     = jt;
        connect(jt, &JT_DiscoInfo::finished, this, &ServerInfoManager::server_disco_finished);
        jt->get(_client->jid().domain());
        jt->go(true);
    }

    {
        JT_DiscoInfo *jt = new JT_DiscoInfo(_client->rootTask());
        _accountDisco    = jt;
        connect(jt, &JT_DiscoInfo::finished, this, &ServerInfoManager::account_disco_finished);
        jt->get(_client->jid().bare());
        jt->go(true);
    }
    queryServicesList();
}

void ServerInfoManager::deinitialize()
{
    reset();
    emit featuresChanged();
}

const QString &ServerInfoManager::multicastService() const { return _multicastService; }

bool ServerInfoManager::canMessageCarbons() const { return _canMessageCarbons; }

void ServerInfoManager::queryServicesList()
{
    _servicesListState = ST_InProgress;
    auto jtitems       = new JT_DiscoItems(_client->rootTask());
    connect(
        jtitems, &JT_DiscoItems::finished, this,
        [this, jtitems]() {
            _servicesInfo.clear(); //
            if (jtitems->success()) {
                _servicesListState = ST_Ready;
                for (const auto &item : jtitems->items()) {
                    _servicesInfo.insert(item.jid().full(), { ST_NotQueried, item, QMap<QString, QVariant>() });
                }
            } else {
                _servicesListState = ST_Failed;
            }
            checkPendingServiceQueries();
        },
        Qt::QueuedConnection);
    jtitems->get(_client->jid().domain());
    jtitems->go(true);
}

void ServerInfoManager::finish(ServiceInfoQuery *q, const QList<DiscoItem> &items)
{
    emit q->finished(items);
    if (q->parent() == this) {
        q->deleteLater();
    }
}

void ServerInfoManager::checkPendingServiceQueries()
{
    // if services list is not ready yet we have to exit. if it's failed we have to finish all pending queries
    if (_servicesListState != ST_Ready) {
        if (_servicesListState == ST_Failed) {
            const auto sqs = _serviceQueries;
            _serviceQueries.clear();
            for (const auto &q : sqs) {
                finish(q);
            }
        }
        return;
    }

    // services list is ready here and we can start checking it and sending disco#info to not cached entries
    auto queryIt = _serviceQueries.begin();
    while (queryIt != _serviceQueries.end()) {

        // populate services to query for this service request
        auto sqIt = *queryIt;
        if (!sqIt->servicesToQueryDefined) {
            sqIt->spareServicesToQuery.clear();
            // grep all suitble service jids. moving forward preferred ones
            QMapIterator<QString, ServiceInfo> si(_servicesInfo);
            while (si.hasNext()) {
                si.next();
                if (sqIt->nameHint.isValid()) {
                    if (!sqIt->nameHint.isValid() || sqIt->nameHint.match(si.key()).hasMatch()) {
                        sqIt->servicesToQuery.push_back(si.key());
                    } else if (sqIt->options & ServiceInfoQuery::CheckAllOnNoMatch) {
                        sqIt->spareServicesToQuery.push_back(si.key());
                    }
                } else {
                    sqIt->servicesToQuery.push_back(si.key());
                }
            }
            if (sqIt->servicesToQuery.empty()) {
                sqIt->servicesToQuery = sqIt->spareServicesToQuery;
                sqIt->spareServicesToQuery.clear();
            }
            if (sqIt->servicesToQuery.empty()) {
                finish(sqIt);
                _serviceQueries.erase(queryIt++);
                continue;
            }
            sqIt->servicesToQueryDefined = true;
        }

        // now `sqIt->servicesToQuery` definitely has something to check. maybe some info is already in cache.
        bool hasInProgress = false;
        auto jidIt         = sqIt->servicesToQuery.begin();
        // bool foundMatch = false;
        while (jidIt != sqIt->servicesToQuery.end()) {
            auto si = _servicesInfo.find(*jidIt); // find cached service corresponding to one of matched jids
            if (si == _servicesInfo.end() || si->state == ST_Failed) {
                // the map was updated after the first service list request, or info request failed.
                sqIt->servicesToQuery.erase(jidIt++);
                continue;
            } else if (si->state
                       == ST_Ready) { // disco info finished successfully for current jid from `servicesToQuery`
                bool foundIdentity = sqIt->category.isEmpty() && sqIt->type.isEmpty();
                if (!foundIdentity) {
                    for (auto &i : si->item.identities()) {
                        if ((sqIt->category.isEmpty() || sqIt->category == i.category)
                            && (sqIt->type.isEmpty() || sqIt->type == i.type)) {
                            foundIdentity = true;
                            break;
                        }
                    }
                }
                if (foundIdentity
                    && (sqIt->features.isEmpty()
                        || std::accumulate(
                            sqIt->features.constBegin(), sqIt->features.constEnd(), false,
                            [&si](bool a, const QSet<QString> &b) { return a || si->item.features().test(b); }))) {
                    sqIt->result.append(si->item);
                    if (sqIt->options & ServiceInfoQuery::FinishOnFirstMatch) {
                        break;
                    }
                }
                sqIt->servicesToQuery.erase(jidIt++);
                continue;
            }

            // if we a here then service info state is either not-queried or in-progress
            Q_ASSERT(si->state == ST_NotQueried || si->state == ST_InProgress);
            hasInProgress = true;
            if (si->state == ST_NotQueried) { // if not queried then let's query
                si->state   = ST_InProgress;
                auto jtinfo = new JT_DiscoInfo(_client->rootTask());
                connect(jtinfo, &DiscoInfoTask::finished, this, [this, jtinfo]() {
                    auto si = _servicesInfo.find(jtinfo->jid().full());
                    if (si != _servicesInfo.end()) {
                        if (jtinfo->success()) {
                            si.value().state = ST_Ready;
                            si.value().item  = jtinfo->item();
                        } else {
                            si.value().state = ST_Failed;
                        }
                    }
                    checkPendingServiceQueries();
                });
                jtinfo->get(Jid(*jidIt), si.value().item.node());
                jtinfo->go(true);
            }
            ++jidIt;
        }

        if (sqIt->result.isEmpty() && !hasInProgress && !sqIt->spareServicesToQuery.empty()) {
            // we don't check sqIt->servicesToQuery.isEmpty() since it comes from other conditions
            // (sqIt->result.isEmpty() && !hasInProgress)
            sqIt->servicesToQuery = sqIt->spareServicesToQuery;
            sqIt->spareServicesToQuery.clear();
            continue; // continue with the same ServiceQuery but with different jids list
        }

        // if has at least one sufficient result
        auto forceFinish = (!sqIt->result.isEmpty()
                            && (sqIt->options & ServiceInfoQuery::FinishOnFirstMatch)); // stop on first found
        // if nothing in progress then we have full result set or nothing found even in spare list
        if (forceFinish || !hasInProgress) { // self explanatory
            _serviceQueries.erase(queryIt++);
            finish(sqIt, sqIt->result);
        } else {
            ++queryIt;
        }
    }
}

void ServerInfoManager::appendQuery(ServiceInfoQuery *q)
{
    _serviceQueries.push_back(q);
    if (_servicesListState == ST_InProgress) {
        return;
    }
    if (_servicesListState == ST_NotQueried || _servicesListState == ST_Failed) {
        queryServicesList();
    } else { // ready
        // A cached query can complete inside checkPendingServiceQueries(). Always
        // give queryServiceInfo()'s caller a chance to connect to finished first.
        QMetaObject::invokeMethod(this, [this]() { checkPendingServiceQueries(); }, Qt::QueuedConnection);
    }
}

ServiceInfoQuery *ServerInfoManager::queryServiceInfo(const QString &category, const QString &type,
                                                      const QList<QSet<QString>> &features,
                                                      const QRegularExpression   &nameHint,
                                                      ServiceInfoQuery::Options   options)
{
    auto query = new ServiceInfoQuery(type, category, features, nameHint, options, this);
    appendQuery(query);
    return query;
}

void ServerInfoManager::setServiceMeta(const Jid &service, const QString &key, const QVariant &value)
{
    auto it = _servicesInfo.find(service.full());
    if (it != _servicesInfo.end()) {
        it.value().meta.insert(key, value);
    }
}

QVariant ServerInfoManager::serviceMeta(const Jid &service, const QString &key)
{
    auto it = _servicesInfo.find(service.full());
    if (it != _servicesInfo.end()) {
        return it.value().meta.value(key);
    }
    return QVariant();
}

void ServerInfoManager::server_disco_finished()
{
    JT_DiscoInfo *jt = static_cast<JT_DiscoInfo *>(sender());
    if (_serverDisco != jt)
        return;
    _serverDisco.clear();
    _serverFeaturesReady = true;
    if (jt->success()) {
        _serverFeatures = jt->item().features();

        if (_serverFeatures.hasMulticast())
            _multicastService = _client->jid().domain();

        _canMessageCarbons = _serverFeatures.hasMessageCarbons();

        auto servInfo
            = jt->item().findExtension(XData::Data_Result, QLatin1String("http://jabber.org/network/serverinfo"));
        if (servInfo.isValid()) {
            for (const auto &f : servInfo.fields()) {
                if (f.type() == XData::Field::Field_ListMulti) {
                    _extraServerInfo.insert(f.var(), f.value()); // covers XEP-0157
                }
            }
        }
    }
    // Emit even when disco fails so the client may choose its legacy fallback
    // after a definitive response/timeout, not on an arbitrary wall clock.
    emit featuresChanged();
}

void ServerInfoManager::account_disco_finished()
{
    JT_DiscoInfo *jt = static_cast<JT_DiscoInfo *>(sender());
    if (_accountDisco != jt)
        return;
    _accountDisco.clear();
    _accountDiscovery = jt->success() ? AccountDiscovery::Succeeded : AccountDiscovery::Failed;
    if (jt->success()) {
        // Identities
        DiscoItem::Identities is = jt->item().identities();
        for (const DiscoItem::Identity &i : is) {
            if (i.category == "pubsub" && i.type == "pep") {
                _hasPEP = true;
            }
        }
        _hasPersistentStorage = jt->item().hasPersistentStorage();
        _accountFeatures      = jt->item().features();

        emit featuresChanged();
    }
    emit accountDiscoveryFinished();
}
} // namespace XMPP
