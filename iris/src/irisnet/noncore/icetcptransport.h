// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "icetransport.h"
#include "transportaddress.h"
#include <QHash>
#include <QQueue>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>

namespace XMPP {
// One direction on one interface of one component. Accepted streams must be
// reused for triggered checks, nomination and data (RFC 6544 section 7).
class IceTcpTransport final : public IceTransport {
    Q_OBJECT
public:
    explicit IceTcpTransport(const QHostAddress &local, bool passive);
    ~IceTcpTransport() override;
    quint16 port() const;
    QTcpServer *listener() const { return server_; }
    void selectPeer(const TransportAddress &peer);
    void stop() override;
    bool hasPendingDatagrams(int) const override { return !frames_.isEmpty(); }
    QByteArray readDatagram(int, TransportAddress &peer) override;
    void writeDatagram(int, const QByteArray &data, const TransportAddress &peer) override;
    void addChannelPeer(const TransportAddress &peer) override;
    void setDebugLevel(DebugLevel) override { }
    void changeThread(QThread *thread) override { moveToThread(thread); }

signals:
    void listenerClosed();
    void connectionFailed(const XMPP::TransportAddress &peer);

private:
    void attach(QTcpSocket *socket, const TransportAddress &peer);
    void receive(QTcpSocket *socket, const TransportAddress &peer);
    void retire(const TransportAddress &peer, bool notify);
    QHostAddress local_;
    QTcpServer *server_ = nullptr;
    QHash<TransportAddress, QTcpSocket *> sockets_;
    QSet<QTcpSocket *> checked_;
    QQueue<QPair<TransportAddress, QByteArray>> frames_;
    bool closed_ = false, selected_ = false;
};
}
