// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include <iris/irisnet/corelib/irisnetexport.h>
#include <iris/irisnet/noncore/transportaddress.h>
#include <QObject>

class QTcpServer;
class QUdpSocket;

namespace XMPP {
// One temporary mapping per bound socket. The socket owns the returned
// object until failure or release. Use QPointer to retain a reference.
// Call on its thread, only after the application's opt-in checks.
// An empty gateway selects the interface's default router. Only pass a
// trusted, explicitly configured gateway here, never a remote peer address.
class IRISNET_EXPORT PortMapping final : public QObject {
    Q_OBJECT
public:
    enum State { Pending, Active, Failed, Released };
    Q_ENUM(State)
    static PortMapping *request(QTcpServer *server, const TransportAddress &gateway = {});
    static PortMapping *request(QUdpSocket *socket, const TransportAddress &gateway = {});
    ~PortMapping() override;

    State state() const;
    TransportAddress externalAddress() const;
    QHostAddress gatewayAddress() const;

public slots:
    void release();

signals:
    // The initial result is asynchronous. Repeated requests on the same
    // socket share state, so also inspect state() when attaching later.
    void changed();

private:
    class Private;
    Private *d;
    PortMapping(QObject *socket, const TransportAddress &local, const TransportAddress &gateway, bool automatic);
    static PortMapping *acquire(QObject *socket, const TransportAddress &local, TransportAddress gateway);
};
}
