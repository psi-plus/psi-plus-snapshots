// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include <QHostAddress>
#include <QUrl>
#include <functional>

class QUdpSocket;
class IgdClient : public QObject {
public:
    static constexpr quint32 LeaseSeconds = 120;
    using Result = std::function<void(QHostAddress, quint16, quint32)>;
    explicit IgdClient(QObject *parent) : QObject(parent) {}
    void discover(const QHostAddress &local, const QHostAddress &gateway, quint16 internal, quint16 external,
                  bool tcp, const QString &description, Result callback);
    void renew();
    void remove();

private:
    void describe(const QUrl &url);
    void add();
    void request(const QString &action, const QString &arguments, std::function<void(QByteArray)> done);
    QHostAddress local, gateway, address;
    QUrl control;
    QString service, description, protocol;
    quint16 internal = 0, external = 0;
    int conflicts = 0;
    bool active = false;
    Result result;
};
