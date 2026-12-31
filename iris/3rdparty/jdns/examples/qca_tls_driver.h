/* Application-side DoT driver for QCA 3.5 with Qt 5.15+ or Qt 6.
 * SPDX-License-Identifier: MIT
 */
#ifndef JDNS_EXAMPLE_QCA_TLS_DRIVER_H
#define JDNS_EXAMPLE_QCA_TLS_DRIVER_H

#include <qjdns_tlstransport.h>
#include <QTcpSocket>
#include <QTimer>
#include <QHostAddress>
#include <QtCrypto>

class QcaTlsDriver final : public QJDnsTlsStreamDriver
{
public:
    explicit QcaTlsDriver(QObject *parent, const QCA::CertificateCollection &roots = QCA::systemStore())
        : QJDnsTlsStreamDriver(parent)
    {
        tls.setTrustedCertificates(roots);
    }

    void start(const QString &server, quint16 port, const QString &peerName, const QNetworkProxy &proxy) override
    {
        if(!QHostAddress(peerName).isNull()) {
            emit failed(QStringLiteral("Supply a DNS peer name for SNI"));
            return;
        }
        socket.setProxy(proxy);
        socket.setReadBufferSize(65536);
        connect(&socket, &QTcpSocket::connected, this, [this, peerName]() { tls.startClient(peerName); });
        connect(&socket, &QTcpSocket::readyRead, this, [this]() { tls.writeIncoming(socket.readAll()); });
        connect(&socket, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
            // A final TLS record may still be in the provider's event queue.
            // Let TLS closed/error or the request deadline handle remote EOF.
            if(error != QAbstractSocket::RemoteHostClosedError)
                emit failed(socket.errorString());
        });
        connect(&socket, &QTcpSocket::disconnected, this, [this]() {
            // Allow queued provider output to drain, even on a bare FIN.
            QTimer::singleShot(250, this, [this]() { emit failed(QStringLiteral("TCP closed")); });
        });
        connect(&tls, &QCA::TLS::readyReadOutgoing, this, [this]() {
            const auto data = tls.readOutgoing();
            if(socket.write(data) != data.size())
                emit failed(QStringLiteral("TLS write failed"));
        });
        connect(&tls, &QCA::TLS::handshaken, this, [this, peerName]() {
            const auto chain = tls.peerCertificateChain();
            if((tls.version() != QCA::TLS::TLS_v1_2 && tls.version() != QCA::TLS::TLS_v1_3)
               || tls.peerIdentityResult() != QCA::TLS::Valid || chain.isEmpty()
               || !matchesDnsName(peerName, chain.primary().subjectInfo().values(QCA::DNS))) {
                emit failed(QStringLiteral("TLS peer verification failed"));
                return;
            }
            tls.continueAfterStep();
            emit authenticated();
        });
        connect(&tls, &QCA::TLS::readyRead, this, [this]() { emit plaintext(tls.read()); });
        connect(&tls, &QCA::TLS::closed, this, [this]() { emit failed(QStringLiteral("TLS closed")); });
        connect(&tls, &QCA::TLS::error, this, [this]() { emit failed(QStringLiteral("QCA TLS error")); });
        socket.connectToHost(server, port);
    }

    void writePlain(const QByteArray &data) override { tls.write(data); }

    void shutdown() override
    {
        connect(&tls, &QCA::TLS::closed, &socket, &QTcpSocket::disconnectFromHost);
        connect(&socket, &QTcpSocket::disconnected, this, &QObject::deleteLater);
        // A peer may wait for TCP FIN before replying to close_notify.
        // Drain the write queue even if the provider is still waiting.
        QTimer::singleShot(2000, &socket, &QTcpSocket::disconnectFromHost);
        QTimer::singleShot(5000, this, &QObject::deleteLater);
        tls.close();
    }

    void abort() override
    {
        tls.disconnect(this);
        socket.disconnect(this);
        socket.abort();
    }

private:
    QTcpSocket socket;
    QCA::TLS tls;
};

#endif
