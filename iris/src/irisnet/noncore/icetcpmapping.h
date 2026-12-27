// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include "transportaddress.h"
#include <QTimer>
#include <QUdpSocket>

namespace XMPP {
// One temporary RFC 6886 lease per listening socket. Never map UDP or
// request a wildcard deletion, even when the gateway does not respond.
class IceTcpMapping final : public QObject {
    Q_OBJECT
public:
    explicit IceTcpMapping(QObject *parent = nullptr);
    ~IceTcpMapping() override;
    static QHostAddress gatewayFor(const QHostAddress &local);
    bool start(const TransportAddress &listener, const TransportAddress &gateway);
    void stop();

signals:
    void finished(const XMPP::TransportAddress &address);

private:
    void send();
    void receive();
    void complete(const TransportAddress &address);
    QByteArray request(quint32 lifetime) const;
    QUdpSocket socket_;
    QTimer timer_;
    TransportAddress gateway_, external_;
    quint16 internalPort_ = 0;
    int attempts_ = 0;
    bool pending_ = false, requested_ = false;
};
}
