// SPDX-License-Identifier: LGPL-2.1-or-later
#include "icetcptransport.h"
#include "stunmessage.h"
#include <QNetworkProxy>
#include <QPointer>
#include <QTimer>
#include <QtEndian>

namespace XMPP {
static constexpr int MaxStreams = 32;
static constexpr int MaxFrame = 65535;

IceTcpTransport::IceTcpTransport(const QHostAddress &local, bool passive) : local_(local)
{
    if (!passive)
        return;
    server_ = new QTcpServer(this);
    server_->setProxy(QNetworkProxy::NoProxy);
    connect(server_, &QTcpServer::newConnection, this, [this] {
        while (auto socket = server_->nextPendingConnection()) {
            const TransportAddress peer(socket->peerAddress(), socket->peerPort());
            if (selected_ || closed_ || sockets_.size() >= MaxStreams || sockets_.contains(peer)) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            attach(socket, peer);
        }
    });
    server_->listen(local, 0);
}

IceTcpTransport::~IceTcpTransport() { stop(); }

quint16 IceTcpTransport::port() const
{
    // An active candidate advertises a placeholder, never a listening port.
    return server_ ? server_->serverPort() : 9;
}

void IceTcpTransport::attach(QTcpSocket *socket, const TransportAddress &peer)
{
    sockets_.insert(peer, socket);
    socket->setReadBufferSize(2 * (MaxFrame + 2));
    socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    connect(socket, &QTcpSocket::readyRead, this, [this, socket, peer] { receive(socket, peer); });
    auto lost = [this, peer, socket] {
        if (sockets_.value(peer) == socket)
            retire(peer, true);
    };
    connect(socket, &QTcpSocket::disconnected, this, lost);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    connect(socket, &QTcpSocket::errorOccurred, this, lost);
#else
    connect(socket, QOverload<QAbstractSocket::SocketError>::of(&QTcpSocket::error), this, lost);
#endif
    // Bound half-open connections and unauthenticated incoming attempts.
    QTimer::singleShot(10000, socket, [this, socket, peer, lost] {
        if (sockets_.value(peer) == socket && !checked_.contains(socket))
            lost();
    });
    if (socket->bytesAvailable())
        QTimer::singleShot(0, socket, [this, socket, peer] { receive(socket, peer); });
}

void IceTcpTransport::retire(const TransportAddress &peer, bool notify)
{
    auto socket = sockets_.take(peer);
    if (!socket)
        return;
    checked_.remove(socket);
    socket->disconnect(this);
    socket->abort();
    socket->deleteLater();
    if (notify)
        QTimer::singleShot(0, this, [this, peer] { emit connectionFailed(peer); });
}

void IceTcpTransport::addChannelPeer(const TransportAddress &peer)
{
    if (auto socket = sockets_.value(peer))
        checked_.insert(socket);
}

void IceTcpTransport::selectPeer(const TransportAddress &peer)
{
    selected_ = true;
    if (server_ && server_->isListening()) {
        server_->close();
        emit listenerClosed();
    }
    const auto peers = sockets_.keys();
    for (const auto &other : peers)
        if (other != peer)
            retire(other, false);
}

void IceTcpTransport::stop()
{
    closed_ = true;
    if (server_ && server_->isListening()) {
        server_->close();
        emit listenerClosed();
    }
    const auto peers = sockets_.keys();
    for (const auto &peer : peers)
        retire(peer, false);
    frames_.clear();
}

void IceTcpTransport::receive(QTcpSocket *socket, const TransportAddress &peer)
{
    QPointer<IceTcpTransport> guard(this);
    // RFC 4571 frames may be split or coalesced in arbitrary TCP reads.
    while (guard && sockets_.value(peer) == socket && socket->bytesAvailable() >= 2) {
        char header[2];
        if (socket->peek(header, 2) != 2)
            return;
        const int length = qFromBigEndian<quint16>(header);
        if (socket->bytesAvailable() < length + 2)
            return;
        socket->read(2);
        if (!length)
            continue;
        auto frame = socket->read(length);
        if (!checked_.contains(socket) && !StunMessage::isProbablyStun(frame)) {
            retire(peer, true);
            return;
        }
        frames_.enqueue(qMakePair(peer, frame));
        emit readyRead(0);
        if (guard && !frames_.isEmpty()) {
            frames_.clear();
            return;
        }
    }
}

QByteArray IceTcpTransport::readDatagram(int, TransportAddress &peer)
{
    auto packet = frames_.dequeue();
    peer = packet.first;
    return packet.second;
}

void IceTcpTransport::writeDatagram(int, const QByteArray &data, const TransportAddress &peer)
{
    if (closed_ || data.size() > MaxFrame)
        return;
    auto socket = sockets_.value(peer);
    if (!socket) {
        if (server_ || selected_ || sockets_.size() >= MaxStreams) {
            QTimer::singleShot(0, this, [this, peer] { emit connectionFailed(peer); });
            return;
        }
        socket = new QTcpSocket(this);
        socket->setProxy(QNetworkProxy::NoProxy);
        if (!socket->bind(local_, 0)) {
            socket->deleteLater();
            QTimer::singleShot(0, this, [this, peer] { emit connectionFailed(peer); });
            return;
        }
        attach(socket, peer);
        socket->connectToHost(peer.addr, peer.port);
        if (sockets_.value(peer) != socket)
            return;
    }
    QByteArray frame(2, Qt::Uninitialized);
    qToBigEndian<quint16>(quint16(data.size()), frame.data());
    frame += data;
    if (socket->bytesToWrite() > 4 * 1024 * 1024 || socket->write(frame) != frame.size())
        retire(peer, true);
}
}
