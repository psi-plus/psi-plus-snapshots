/*
 * jignle-transport.cpp - Base Jingle transport classes
 * Copyright (C) 2019  Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#include "jingle-transport.h"
#include "jingle-session.h"

#include <QPointer>

namespace XMPP { namespace Jingle {
    void TransportManagerPad::noteIncomingActivity() const
    {
        const auto owner = session();
        if (owner)
            owner->noteIncomingActivity();
    }

    QStringList TransportManagerPad::pendingGroupMembersFor(const ContentKey &content) const
    {
        auto       owner = session();
        const auto group = owner ? owner->pendingGroupExtensionFor(content) : std::optional<ContentGroup>();
        return group ? group->contents : QStringList();
    }

    //----------------------------------------------------------------------------
    // TransportManager
    //----------------------------------------------------------------------------
    TransportManager::TransportManager(QObject *parent) : QObject(parent) { }

    bool TransportManager::canMakeConnection(TransportFeatures desiredFeatures, const QString &)
    {
        return (features() & desiredFeatures) == desiredFeatures;
    }

    TransportFeatures ProfiledTransportManager::features() const
    {
        TransportFeatures result;
        for (const auto &profile : profiles({}, {}))
            result |= profile.features;
        return result;
    }

    bool ProfiledTransportManager::canMakeConnection(TransportFeatures requested, const QString &ns)
    {
        return !profiles(requested, ns).isEmpty();
    }

    TransportManagerPad *TransportManager::padForNamespace(Session *session, const QString &ns)
    {
        auto result = pad(session);
        if (result)
            result->setProperty("_iris_jingle_transport_namespace", ns);
        return result;
    }
    QStringList TransportManager::ns() const { return discoFeatures(); }
    void        TransportManager::closeAll(const QString &) { emit abortAllRequested(); }

    //----------------------------------------------------------------------------
    // Transport
    //----------------------------------------------------------------------------
    Transport::Transport(TransportManagerPad *pad, Origin creator) : QObject(pad), _creator(creator), _pad(pad) { }

    Transport::~Transport() { setParent(nullptr); }

    bool Transport::setEncryptionPolicy(EncryptionPolicy policy)
    {
        return policy != EncryptionPolicy::Required && configureEncryptionPolicy(policy);
    }

    bool Transport::configureEncryptionPolicy(EncryptionPolicy policy)
    {
        if (encryptionPolicy_)
            return *encryptionPolicy_ == policy;
        if (_state != State::Created && !(isRemote() && _state == State::Pending))
            return false;
        encryptionPolicy_ = policy;
        return true;
    }

    void Transport::associate(Application *app) { _applications.insert(app); }

    void Transport::disassociate(Application *app)
    {
        _applications.remove(app);
        releaseIfUnused();
    }

    void Transport::releaseIfUnused()
    {
        if (!_applications.isEmpty())
            return;
        // stop() may emit into session code; deletion is deferred past this call stack.
        QPointer<Transport> guard(this);
        if (_state != State::Finished)
            stop();
        if (guard)
            deleteLater();
    }

    bool Transport::isRemote() const { return _pad->session()->role() != _creator; }

    void Transport::stop() { _state = State::Finished; }

    Transport::PrepareUpdateResult Transport::prepareUpdate(const QDomElement &) { return {}; }

    bool Transport::commitPreparedUpdate(PreparedUpdatePtr) { return false; }

    int Transport::maxSupportedComponents() const { return 1; }

    void Transport::setComponentsCount(int) { }

    int Transport::maxSupportedChannelsPerComponent(TransportFeatures) const { return 0; }

    void Transport::setState(State newState)
    {
        _prevState = _state;
        _state     = newState;
        emit stateChanged();
    }

    bool Transport::wasAccepted() const
    {
        if (isRemote())
            return _state >= State::ApprovedToSend && _state != State::Pending;
        return _state >= State::ApprovedToSend;
    }

    void Transport::onFinish(Reason::Condition condition, const QString &message, FailureDisposition disposition)
    {
        qInfo("jingle transport=%p ns=%s finished state=%d creator=%d reason=%d text=%s", static_cast<void *>(this),
              qUtf8Printable(_pad->ns()), int(_state), int(_creator), int(condition), qUtf8Printable(message));
        failureDisposition_ = disposition;
        _lastReason         = Reason(condition, message);
        _prevState          = _state;
        _state              = State::Finished;
        QPointer<Transport> p(this);
        if (condition != Reason::Condition::Success && condition != Reason::Condition::NoReason)
            emit failed();
        if (p)
            emit stateChanged();
    }

    void Transport::addAcceptor(TransportFeatures features, ConnectionAcceptorCallback &&acceptor, int componentIndex)
    {
        _connectionAcceptors.append({ features, std::move(acceptor), componentIndex });
    }

    const QList<ConnectionAcceptor> &Transport::acceptors() const { return _connectionAcceptors; }

    bool Transport::notifyIncomingConnection(Connection::Ptr connection) const
    {
        qDebug("Transport::notifyIncomingConnection");
        for (auto const &acceptor : _connectionAcceptors) {
            if ((connection->features() & acceptor.features) == acceptor.features
                && (acceptor.componentIndex < 0 || acceptor.componentIndex == connection->component())
                && acceptor.callback(connection))
                return true;
        }
        return false;
    }

    //----------------------------------------------------------------------------
    // TransportSelector
    //----------------------------------------------------------------------------
    TransportSelector::~TransportSelector() { }

    bool TransportSelector::canReplace(QPointer<Transport> old, QPointer<Transport> newer)
    {
        return newer && (hasTransport(newer) || compare(old, newer) == 0);
    }
}}
