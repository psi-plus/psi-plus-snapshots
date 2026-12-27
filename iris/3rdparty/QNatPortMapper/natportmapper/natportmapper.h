// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include <QHostAddress>
#include <QObject>

class NatPortMapper;
class NatPortMapping final : public QObject {
    Q_OBJECT
public:
    enum Method { Automatic, Pcp, NatPmp, Upnp };
    Q_ENUM(Method)
    ~NatPortMapping() override;
    QAbstractSocket::SocketType protocol() const;
    quint16 internalPort() const;
    QHostAddress internalAddress() const;
    quint16 externalPort() const;
    QHostAddress externalAddress() const;
    QString description() const;
    Method method() const;
    bool isMapped() const;
    void setAutoUnmap(bool enabled);

public slots:
    void unmap();

signals:
    void mapped(); // Also emitted if the external endpoint changes.
    void unmapped(); // Local cancellation. Gateway deletion is best effort.
    void error();

private:
    friend class NatPortMapper;
    explicit NatPortMapping(QObject *parent);
    class Private;
    Private *d;
};

class NatPortMapper final : public QObject {
    Q_OBJECT
public:
    explicit NatPortMapper(QObject *parent = nullptr);
    bool isReady() const { return true; }
    static QHostAddress gatewayFor(const QHostAddress &local);
    // Overrides apply to subsequent mappings. Use a trusted on-link router.
    void setGateway(const QHostAddress &address, quint16 port = 5351);
    void setMethod(NatPortMapping::Method method) { preferred = method; }
    NatPortMapping *map(QAbstractSocket::SocketType protocol, quint16 externalPort, quint16 internalPort,
                        const QHostAddress &local, const QString &description);
signals:
    void initialized();

private:
    QHostAddress gateway;
    quint16 gatewayPort = 5351;
    NatPortMapping::Method preferred = NatPortMapping::Automatic;
};
