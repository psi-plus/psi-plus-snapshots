/* DNS over TLS (RFC 7858). SPDX-License-Identifier: MIT */
#ifndef QJDNS_TLSTRANSPORT_H
#define QJDNS_TLSTRANSPORT_H

#include "qjdns_tcptransport.h"
#include <functional>
#include <QStringList>

/**
 * One asynchronous, authenticated TLS connection, owned by the transport.
 * Implementations run in the transport thread and must verify the certificate
 * chain and peer identity before emitting authenticated(). Never downgrade.
 */
class JDNS_EXPORT QJDnsTlsDriver : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;

    /**
     * @brief Connect and authenticate, or emit failed().
     * @param server TCP destination.
     * @param port TCP port.
     * @param peerName Expected certificate identity and DNS name for SNI.
     * @param proxy Explicit socket proxy policy to honour.
     */
    virtual void start(const QString &server, quint16 port, const QString &peerName,
                       const QNetworkProxy &proxy) = 0;

    /**
     * @brief Encrypt and queue the entire request or emit failed().
     * @param data DNS request including its two-byte length prefix.
     */
    virtual void writePlain(const QByteArray &data) = 0;

    /** @brief Stop all I/O immediately, including during the handshake. */
    virtual void abort() = 0;

    /**
     * @brief Check DNS subject alternative names after chain validation.
     * @param peerName Expected DNS identity, never an IP literal.
     * @param names Certificate dNSName entries only, excluding Common Name.
     * @return True for an exact match or a single-label wildcard match.
     */
    static bool matchesDnsName(const QString &peerName, const QStringList &names);

signals:
    /** @brief The connection is ready for application data. Emit once. */
    void authenticated();
    /**
     * @brief Decrypted application bytes received after authentication.
     * @param data Arbitrary fragment of the framed DNS response.
     */
    void plaintext(const QByteArray &data);
    /**
     * @brief Terminal error, including premature closure.
     * @param message Diagnostic for the caller.
     */
    void failed(const QString &message);
};

/** Persistent connections additionally need orderly TLS shutdown. */
class JDNS_EXPORT QJDnsTlsStreamDriver : public QJDnsTlsDriver
{
public:
    using QJDnsTlsDriver::QJDnsTlsDriver;
    /** @brief Drain pending writes, send close_notify and close TCP. The
     * transport detaches the driver before calling this method. Arrange
     * deleteLater() on completion and bound the shutdown wait. */
    virtual void shutdown() = 0;
};

/** Strict DNS over TLS. Each request uses a fresh connection and driver. */
class JDNS_EXPORT QJDnsTlsTransport final : public QJDnsTcpTransport
{
public:
    /** Return a fresh child of the supplied parent, or nullptr on failure. */
    using DriverFactory = std::function<QJDnsTlsDriver *(QObject *)>;

    /**
     * @brief Construct a resolver with no plaintext fallback.
     * @param server Destination hostname or IP address.
     * @param port TCP port, normally 853.
     * @param proxy Socket proxy policy.
     * @param peerName Certificate identity, defaulting to server.
     * @param factory Optional driver factory. Empty selects Qt Network.
     * @param parent Optional owner.
     */
    QJDnsTlsTransport(const QString &server, quint16 port, const QNetworkProxy &proxy,
                      const QString &peerName = {}, DriverFactory factory = {}, QObject *parent = nullptr);
};

#endif
