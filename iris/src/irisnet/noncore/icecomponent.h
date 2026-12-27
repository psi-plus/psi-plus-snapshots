/*
 * Copyright (C) 2010  Barracuda Networks, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#ifndef ICECOMPONENT_H
#define ICECOMPONENT_H

#include <iris/irisnet/corelib/irisnetexport.h>

#include <iris/irisnet/noncore/ice176.h>
#include <iris/irisnet/noncore/icetransport.h>
#include <iris/irisnet/noncore/turnclient.h>

#include <QList>

class QUdpSocket;

namespace XMPP {
class UdpPortReserver;

class IRISNET_EXPORT IceComponent : public QObject {
    Q_OBJECT

public:
    enum CandidateType { HostType, PeerReflexiveType, ServerReflexiveType, RelayedType };

    class CandidateInfo {
    public:
        using Ptr = QSharedPointer<CandidateInfo>;

        CandidateType type;
        int           priority;
        int           componentId;
        int           network;

        TransportAddress addr;    // address according to candidate type
        TransportAddress base;    // network interface address
        TransportAddress related; // not used in agent but usefule for diagnostics

        QString tcpType;
        QString foundation;
        QString id;

        static Ptr  makeRemotePrflx(int componentId, const TransportAddress &fromAddr, quint32 priority);
        inline bool operator==(const CandidateInfo &o) const { return addr == o.addr && componentId == o.componentId && tcpType == o.tcpType; }
        inline bool operator==(CandidateInfo::Ptr o) const { return *this == *o; }
    };

    class Candidate {
    public:
        // unique across all candidates within this component
        int id;

        // info.id is unset, since it must be unique across all
        //   components and this class is only aware of itself.  it
        //   is up to the user to create the candidate id.
        // info.foundation is also unset, since awareness of all
        //   components and candidates is needed to calculate it.
        CandidateInfo::Ptr info;

        // note that these may be the same for multiple candidates
        QSharedPointer<IceTransport> iceTransport;
        int                          path;
    };

    enum DebugLevel { DL_None, DL_Info, DL_Packet };

    IceComponent(int id, QObject *parent = nullptr);
    ~IceComponent();

    int  id() const;
    bool isGatheringComplete() const;

    void setClientSoftwareNameAndVersion(const QString &str);
    void setProxy(const TurnClient::Proxy &proxy);

    void             setPortReserver(UdpPortReserver *portReserver);
    UdpPortReserver *portReserver() const;

    // can be set once, but later changes are ignored
    void setLocalAddresses(const QList<Ice176::LocalAddress> &addrs);

    // can be set once, but later changes are ignored.  local addresses
    //   must have been set for this to work
    void setExternalAddresses(const QList<Ice176::ExternalAddress> &addrs);

    // can be set at any time, but only once.  later changes are ignored
    void setStunBindService(const TransportAddress &addr);
    void setStunRelayUdpService(const TransportAddress &addr, const QString &user, const QCA::SecureArray &pass);
    void setStunRelayTcpService(const TransportAddress &addr, const QString &user, const QCA::SecureArray &pass);

    // these all start out enabled, but can be disabled for diagnostic
    //   purposes
    void setUdpPortMappingEnabled(bool enabled);
    void setTcpEnabled(bool enabled, bool mapPorts);
    void setUseLocal(bool enabled); // where to make local host candidates
    void setUseStunBind(bool enabled);
    void setUseStunRelayUdp(bool enabled);
    void setUseStunRelayTcp(bool enabled);

    /**
     * @brief update component with local listening sockets
     * @param socketList
     * If socketList is not null then port reserver must be set.
     * If the pool doesn't have enough sockets, the component will allocate its own.
     */
    void update(QList<QUdpSocket *> *socketList = nullptr);
    void stop();

    // prflx priority to use when replying from this transport/path
    int peerReflexivePriority(QSharedPointer<IceTransport> iceTransport, int path) const;

    void addLocalPeerReflexiveCandidate(const TransportAddress &addr, CandidateInfo::Ptr base, quint32 priority);

    void flagPathAsLowOverhead(int id, const TransportAddress &addr);

    void setDebugLevel(DebugLevel level);

signals:
    // this is emitted in the same pass of the eventloop that a
    //   transport/path becomes ready
    void candidateAdded(const XMPP::IceComponent::Candidate &c);

    // this is emitted just before a transport/path will be deleted
    void candidateRemoved(const XMPP::IceComponent::Candidate &c);

    // indicates all the initial HostType candidates have been pushed.
    //   note that it is possible there are no HostType candidates.
    void localFinished();

    // no more candidates will be emitted unless network candidition changes
    void gatheringComplete();
    void tcpRelayLost();

    void stopped();

    // reports debug of iceTransports as well.  not DOR-SS/DS safe
    void debugLine(const QString &line);

private:
    class IRISNET_NO_EXPORT Private;
    friend class Private;
    Private *d;
};

} // namespace XMPP

#endif // ICECOMPONENT_H
