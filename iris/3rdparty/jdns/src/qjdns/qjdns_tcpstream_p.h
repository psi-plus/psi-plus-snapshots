/*
 * A single DNS-over-TCP exchange shared by explicit TCP and UDP retries.
 * SPDX-License-Identifier: MIT
 */
#ifndef QJDNS_TCPSTREAM_P_H
#define QJDNS_TCPSTREAM_P_H

#include <QHostAddress>
#include <QNetworkProxy>
#include <QTcpSocket>

class QJDnsTlsDriver;

class QJDnsTcpStream final : public QObject
{
    Q_OBJECT
public:
    explicit QJDnsTcpStream(QObject *parent) : QObject(parent) {}

    void start(const QString &server, quint16 port, const QByteArray &query,
               int responseLimit, const QHostAddress &bindAddress = {},
               const QNetworkProxy &proxy = QNetworkProxy());
    void startTls(QJDnsTlsDriver *driver, const QString &server, quint16 port, const QString &peerName,
                  const QNetworkProxy &proxy, const QByteArray &query, int responseLimit);
    void cancel();

signals:
    void finished(const QByteArray &response, const QString &error);

private:
    void receive(const QByteArray &data, int responseLimit);
    QTcpSocket *socket = nullptr;
    QJDnsTlsDriver *tls = nullptr;
    bool authenticated = false;
    bool cancelled = false;
    QByteArray received;
    int expected = -1;
};

#endif
