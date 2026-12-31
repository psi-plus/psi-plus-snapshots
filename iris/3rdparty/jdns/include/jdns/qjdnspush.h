/* RFC 8765 DNS Push client. SPDX-License-Identifier: MIT */
#ifndef QJDNSPUSH_H
#define QJDNSPUSH_H

#include "qjdns.h"
#include "qjdns_tlstransport.h"

/** One client per recursive resolver and trust policy. Use on the owning
 * thread. The DNS Push cache never populates the ordinary resolver cache. */
class JDNS_EXPORT QJDnsPush final : public QObject
{
    Q_OBJECT
public:
    enum Operation { Add, Remove, RemoveSet, RemoveClass, RemoveName };
    struct Change {
        Operation operation;
        QJDns::Record record; ///< Expanded wire RDATA. TTL zero is an addition for the subscription lifetime.
        quint16 recordClass;
    };
    using Changes = QList<Change>;
    using DriverFactory = std::function<QJDnsTlsStreamDriver *(QObject *)>;
    using Authorize = std::function<bool(const QByteArray &, const QString &, quint16)>;

    /**
     * @brief Connect on demand to a configured DNS Push resolver.
     * @param server Resolver host or IP. Prefer an address for explicit bootstrap.
     * @param port Resolver TLS port, normally 853.
     * @param proxy Explicit socket routing policy, also used for discovered servers.
     * @param peerName Expected TLS identity, defaulting to server.
     * @param factory Optional per-connection driver factory. Defaults to Qt Network.
     * @param parent Optional owner.
     */
    QJDnsPush(const QString &server, quint16 port, const QNetworkProxy &proxy,
              const QString &peerName = {}, DriverFactory factory = {}, QObject *parent = nullptr);
    /** @brief Cancel all subscriptions and release sessions. */
    ~QJDnsPush() override;

    /**
     * @brief Opt into direct zone discovery after recursive service failure.
     * @param resolver Caller-owned trusted unicast resolver used for SOA and SRV.
     * @param authorize Approve a zone, SRV target and port before any connection.
     * @return False for invalid configuration or active subscriptions.
     * @note The application is responsible for authenticating discovery data.
     */
    bool enableDiscovery(QJDns *resolver, Authorize authorize);
    /**
     * @brief Watch a name. Duplicate consumers share the session and current records.
     * @param owner DNS presentation name with optional final dot.
     * @param type DNS RR type, including 255 for all types.
     * @param recordClass DNS class, including 255 for all classes.
     * @return Positive local ID, or -1 if invalid. Notifications are deferred.
     */
    int subscribe(const QByteArray &owner, quint16 type, quint16 recordClass = 1);
    /**
     * @brief Stop delivery immediately and cancel the final consumer on the wire.
     * @param id Local subscription ID.
     */
    void unsubscribe(int id);
    /**
     * @brief Report a cached record suspected to be stale.
     * @param id Active local subscription.
     * @param value Previously received addition.
     * @return True when the RECONFIRM operation was queued.
     */
    bool reconfirm(int id, const Change &value);

signals:
    /**
     * @brief Server accepted the subscription. A fresh stream of additions follows.
     * @param id Local subscription ID.
     */
    void subscribed(int id);
    /**
     * @brief Apply this ordered batch atomically to the subscription view.
     * @param id Local subscription ID.
     * @param changes Additions or removals in wire order.
     */
    void updated(int id, const QJDnsPush::Changes &changes);
    /**
     * @brief Discard the live view when its subscription is interrupted.
     * @param id Local subscription ID.
     */
    void reset(int id);
    /**
     * @brief A route failed. The subscription remains requested until cancelled.
     * @param id Local subscription ID.
     * @param rcode DNS RCODE or -1 for local errors.
     * @param reason Diagnostic for this attempt.
     * @param retryMs Minimum delay before retrying this service. Alternatives may be tried sooner.
     */
    void failed(int id, int rcode, const QString &reason, quint32 retryMs);

private:
    class Private;
    Private *d;
};
Q_DECLARE_METATYPE(QJDnsPush::Changes)
#endif
