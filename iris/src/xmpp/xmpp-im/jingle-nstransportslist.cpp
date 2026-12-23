/*
 * jignle-nstransportslist.cpp - Simple transport selector based on sorted namespaces list
 * Copyright (C) 2020  Sergey Ilinykh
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

#include "jingle-nstransportslist.h"
#include "jingle-session.h"

namespace XMPP { namespace Jingle {

    static bool matchesProfile(const QList<TransportProfile> &profiles, const QString &ns, const Features &peer)
    {
        for (const auto &profile : profiles) {
            if (profile.ns != ns)
                continue;
            // A direct binding to a standalone transport (IBB or SXE) is
            // valid even with incomplete disco. Layered profiles must match
            // both the wire namespace and all advertised dependencies.
            if (profile.requiredCaps.isEmpty() || peer.isEmpty()
                || (peer.test(ns) && peer.test(profile.requiredCaps)))
                return true;
        }
        return false;
    }

    QPointer<Transport> NSTransportsList::getNextTransport() { return getNextNSTransport(); }

    QPointer<Transport> NSTransportsList::getAlikeTransport(QPointer<Transport> alike)
    {
        return getNextNSTransport(alike->pad()->ns());
    }

    QPointer<Transport> NSTransportsList::getNextNSTransport(const QString &preferredNS)
    {
        return selectTransport(preferredNS, nullptr);
    }

    QPointer<Transport> NSTransportsList::selectTransport(const QString &preferredNS,
                                                         const QList<TransportProfile> *profiles)
    {
        if (_transports.isEmpty()) {
            return QPointer<Transport>();
        }

        int idx = _transports.indexOf(preferredNS);
        if (idx == -1)
            idx = _transports.size() - 1;

        const auto peer = _session->peerFeatures();
        do {
            const auto ns = _transports.at(idx);
            if (peer.test(ns) && (!profiles || matchesProfile(*profiles, ns, peer))) {
                if (auto transport = _session->newOutgoingTransport(ns))
                    return transport;
            }
            _transports.removeAt(idx);
            idx = _transports.size() - 1;
        } while (idx != -1);

        return QPointer<Transport>();
    }

    void NSTransportsList::backupTransport(QPointer<Transport> tr) { _transports += tr->pad()->ns(); }

    bool NSTransportsList::hasMoreTransports() const { return !_transports.isEmpty(); }

    bool NSTransportsList::hasTransport(QPointer<Transport> t) const
    {
        return t && _transports.indexOf(t->pad()->ns()) != -1;
    }

    int NSTransportsList::compare(QPointer<Transport> a, QPointer<Transport> b) const
    {
        int idxA = -1;
        if (a)
            idxA = _transports.indexOf(a->pad()->ns());
        int idxB = -1;
        if (b)
            idxB = _transports.indexOf(b->pad()->ns());
        return idxA < idxB ? -1 : idxA > idxB ? 1 : 0;
    }

    bool NSTransportsList::replace(QPointer<Transport> old, QPointer<Transport> newer)
    {
        if (!newer || !canReplace(old, newer))
            return false;
        _transports.removeAll(newer->pad()->ns());
        return true;
    }

    ProfileTransportSelector::ProfileTransportSelector(Session *session, const QList<TransportProfile> &profiles) :
        NSTransportsList(session, {}), profiles_(profiles)
    {
        for (const auto &profile : profiles) {
            _transports.removeAll(profile.ns);
            _transports.append(profile.ns);
        }
    }

    QPointer<Transport> ProfileTransportSelector::getNextTransport() { return selectTransport({}, &profiles_); }

    QPointer<Transport> ProfileTransportSelector::getAlikeTransport(QPointer<Transport> alike)
    {
        return selectTransport(alike->pad()->ns(), &profiles_);
    }

    bool ProfileTransportSelector::canReplace(QPointer<Transport> old, QPointer<Transport> newer)
    {
        // A remembered namespace is only a preference. Recheck it against
        // current disco. Explicit bindings can also be negotiated directly
        // (e.g. an existing BUNDLE association) when no disco is available.
        if (!TransportSelector::canReplace(old, newer))
            return false;
        if (newer->isRemote() || !newer->pad()->manager())
            return true;
        return matchesProfile(profiles_, newer->pad()->ns(), _session->peerFeatures());
    }

}}
