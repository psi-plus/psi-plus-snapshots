/*
 * QJDns transport tests: the SRV wire response is parsed by JDNS itself.
 * Copyright (C) 2026 Psi contributors
 * SPDX-License-Identifier: MIT
 */
#include <qjdns.h>
#include <qjdns_tcptransport.h>
#include <qjdns_tlstransport.h>
#include <qjdnspush.h>
#ifdef JDNS_TEST_QCA_DRIVER
#include "qca_tls_driver.h"
#endif
#ifndef QT_NO_SSL
#include <QProcess>
#include <QSslConfiguration>
#include <QSslKey>
#include <QSslSocket>
#include <QStandardPaths>
#include <QTemporaryDir>
#endif
#include <qjdns_httptransport.h>
#include <qjdns_externaltransport.h>
#include <qjdnsshared.h>

#include <QCoreApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUdpSocket>
#include <QTest>
#include <QTimer>
#include <cstring>
#include <memory>

namespace {
void put16(QByteArray *buf, quint16 v)
{
    buf->append(char(v >> 8));
    buf->append(char(v));
}
quint16 get16(const QByteArray &buf, int pos)
{
    return quint16(quint8(buf.at(pos)) << 8) | quint8(buf.at(pos + 1));
}
QByteArray encodeName(const QByteArray &name)
{
    QByteArray out;
    for(const QByteArray &part : name.split('.'))
    {
        out.append(char(part.size()));
        out.append(part);
    }
    out.append(char(0));
    return out;
}
QByteArray srvAnswer(const QByteArray &request)
{
    QByteArray result = request;
    result[2] = char(0x81); // QR and RD
    result[3] = char(0x80); // RA and NOERROR
    result[6] = 0;
    result[7] = 1; // one answer
    for(int i = 8; i < 12; ++i)
        result[i] = 0;

    // Compressed owner pointer to original question, followed by SRV rdata.
    result.append(char(0xc0));
    result.append(char(0x0c));
    put16(&result, 33); // SRV
    put16(&result, 1); // IN
    result.append(QByteArray::fromHex("0000003c")); // TTL 60
    const QByteArray target = encodeName("chat.example.com");
    put16(&result, quint16(6 + target.size()));
    put16(&result, 1); // priority
    put16(&result, 1); // weight
    put16(&result, 5222);
    result += target;
    return result;
}
class FakeReply : public QNetworkReply
{
public:
    FakeReply(const QNetworkRequest &request, const QByteArray &answer, int status, QObject *parent)
        : QNetworkReply(parent), answer_(answer)
    {
        setRequest(request);
        setUrl(request.url());
        setOperation(QNetworkAccessManager::PostOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/dns-message"));
        open(QIODevice::ReadOnly);
        QTimer::singleShot(0, this, [this]() {
            setFinished(true);
            emit readyRead();
            emit finished();
        });
    }
    void abort() override {}
    qint64 bytesAvailable() const override
    {
        return (answer_.size() - position_) + QNetworkReply::bytesAvailable();
    }
protected:
    qint64 readData(char *dst, qint64 maxSize) override
    {
        const qint64 amount = qMin<qint64>(maxSize, answer_.size() - position_);
        if(amount <= 0)
            return -1;
        std::memcpy(dst, answer_.constData() + position_, size_t(amount));
        position_ += amount;
        return amount;
    }
private:
    QByteArray answer_;
    qint64 position_ = 0;
};
class FakeHttp : public QNetworkAccessManager
{
public:
    int calls = 0;
    int status = 200;
    QByteArray lastQuery;
    QUrl lastUrl;
    QByteArray lastAccept;
    QByteArray lastContentType;
protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request,
                                 QIODevice *outgoingData) override
    {
        ++calls;
        lastUrl = request.url();
        lastAccept = request.rawHeader("Accept");
        lastContentType = request.header(QNetworkRequest::ContentTypeHeader).toByteArray();
        lastQuery = outgoingData ? outgoingData->readAll() : QByteArray();
        if(operation != PostOperation)
            return new FakeReply(request, {}, 405, this);
        return new FakeReply(request, srvAnswer(lastQuery), status, this);
    }
};

bool containsExpectedSrv(const QJDns::Response &response)
{
    for(const auto &record : response.answerRecords)
    {
        if(record.type == QJDns::Srv && record.port == 5222
           && record.name.contains("chat.example.com"))
            return true;
    }
    return false;
}
class FakeTls final : public QJDnsTlsDriver
{
public:
    using QJDnsTlsDriver::QJDnsTlsDriver;
    QString server, name;
    quint16 port = 0;
    QNetworkProxy proxy;
    QByteArray query;
    int writes = 0;
    bool stopped = false;

    void start(const QString &host, quint16 number, const QString &peer, const QNetworkProxy &policy) override
    {
        server = host;
        port = number;
        name = peer;
        proxy = policy;
    }
    void writePlain(const QByteArray &data) override { ++writes; query = data; }
    std::function<void()> onAbort;
    void abort() override
    {
        stopped = true;
        const auto callback = onAbort;
        if(callback)
            callback();
    }
};

#ifndef QT_NO_SSL
class TestTlsServer final : public QTcpServer
{
public:
    QSslCertificate cert;
    QSslKey key;
    QString error;
    bool disconnected = false;
    int subscriptions = 0;
    QByteArray received;

    void incomingConnection(qintptr descriptor) override
    {
        auto *socket = new QSslSocket(this);
        QVERIFY(socket->setSocketDescriptor(descriptor));
        socket->setLocalCertificate(cert);
        socket->setPrivateKey(key);
        socket->setPeerVerifyMode(QSslSocket::VerifyNone);
        connect(socket, &QSslSocket::readyRead, this, [this, socket]() {
            received += socket->readAll();
            if(received.size() < 2 || received.size() < get16(received, 0) + 2)
                return;
            QVERIFY(received.size() >= 14);
            if((quint8(received[4]) & 0x78) == 0x30) {
                while(received.size() >= 2 && received.size() >= get16(received, 0) + 2) {
                    const auto data = received.mid(2, get16(received, 0));
                    received.remove(0, data.size() + 2);
                    QVERIFY(data.size() >= 16);
                    const auto type = get16(data, 12);
                    if(type == 66) {
                        // End the idle session after the final UNSUBSCRIBE.
                        socket->write(QByteArray::fromHex("0018000030000000000000000000000100080000000000002710"));
                        continue;
                    }
                    QByteArray ack = type == 1 ? data : data.left(12);
                    ack[2] = char(0xb0);
                    QByteArray out;
                    put16(&out, quint16(ack.size()));
                    out += ack;
                    if(type == 64) {
                        ++subscriptions;
                        QCOMPARE(data.mid(16), QByteArray::fromHex("036f6e6504746573740000010001"));
                        // Two independent notifications, one per frame, in a single TLS write.
                        auto change = QByteArray::fromHex("002800003000000000000000000000410018"
                                                          "036f6e6504746573740000010001000000000004c0000201");
                        out += change;
                        change.replace(32, 4, QByteArray::fromHex("ffffffff"));
                        out += change;
                    }
                    socket->write(out);
                }
                return;
            }
            const auto answer = srvAnswer(received.mid(2));
            QByteArray frame;
            put16(&frame, quint16(answer.size()));
            socket->write(frame + answer);
            socket->disconnectFromHost();
        });
        connect(socket, &QSslSocket::disconnected, this, [this, socket]() {
            error = socket->errorString();
            disconnected = true;
        });
        socket->startServerEncryption();
    }
};
#endif
} // namespace

class DnsTransportTest : public QObject
{
    Q_OBJECT
private slots:
    void factoriesValidateEndpoints_data()
    {
        QTest::addColumn<QUrl>("endpoint");
        QTest::newRow("http") << QUrl("http://example.org/dns-query");
        QTest::newRow("no-host") << QUrl("https:///dns-query");
        QTest::newRow("credentials") << QUrl("https://user:pass@example.org/dns-query");
        QTest::newRow("fragment") << QUrl("https://example.org/dns-query#ignored");
        QTest::newRow("tls-path") << QUrl("tls://example.org/path");
        QTest::newRow("tls-query") << QUrl("tls://example.org?query");
        QTest::newRow("tcp-tls-port") << QUrl("tcp://example.org:853");
        QTest::newRow("tls-port") << QUrl("tls://example.org:53");
        QTest::newRow("tcp-path") << QUrl("tcp://example.org/ignored");
        QTest::newRow("tcp-query") << QUrl("tcp://example.org?ignored");
        QTest::newRow("port-zero") << QUrl("tcp://example.org:0");
        QTest::newRow("unknown") << QUrl("udp://example.org");
    }

    void factoriesValidateEndpoints()
    {
        QFETCH(QUrl, endpoint);
        FakeHttp manager;
        QVERIFY(!QJDns::create(endpoint));
        QVERIFY(!QJDns::create(endpoint, QNetworkProxy(QNetworkProxy::NoProxy)));
        QVERIFY(!QJDns::create(endpoint, &manager, nullptr));
        QCOMPARE(manager.calls, 0);
    }

    void factoryOwnershipAndDefaults()
    {
        QObject parent;
        QPointer<QJDns> system = QJDns::create(&parent);
        QVERIFY(system);
        QCOMPARE(system->parent(), &parent);
        std::unique_ptr<QJDns> noParent(QJDns::create(nullptr));
        QVERIFY(noParent);
        std::unique_ptr<QJDns> http(QJDns::create(QUrl("https://example.org/dns-query")));
        QVERIFY(http);
        QPointer<QNetworkAccessManager> manager = http->findChild<QNetworkAccessManager *>();
        QVERIFY(manager);
        QCOMPARE(manager->proxy().type(), QNetworkProxy::DefaultProxy);
        http.reset();
        QVERIFY(!manager);
        std::unique_ptr<QJDns> tcp(QJDns::create(QUrl("tcp://127.0.0.1"),
                                               QNetworkProxy(QNetworkProxy::NoProxy)));
        QVERIFY(tcp);
        QPointer<QJDnsExternalTransport> transport = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> external(QJDns::create(transport));
        QVERIFY(external);
        external.reset();
        QVERIFY(!transport);
        QVERIFY(!QJDns::create(static_cast<QJDnsQueryTransport *>(nullptr), nullptr));
    }

    void factoryWithCallerManagerAndObjectRequest()
    {
        FakeHttp manager;
        std::unique_ptr<QJDns> dns(QJDns::create(QUrl("https://example.org/dns-query"), &manager));
        QVERIFY(dns);
        QCOMPARE(dns->parent(), nullptr);
        auto *request = dns->query("_xmpp-client._tcp.example.org", QJDns::Srv);
        QCOMPARE(request->parent(), dns.get());
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QCOMPARE(manager.calls, 0);
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QVERIFY(request->success());
        QCOMPARE(request->results().last().port, 5222);
        dns.reset();
        QCOMPARE(manager.parent(), nullptr);
        QCOMPARE(manager.calls, 1);
    }

    void objectRequestCacheHitIsDeferred()
    {
        auto *transport = new QJDnsExternalTransport;
        int calls = 0;
        connect(transport, &QJDnsExternalTransport::queryRequested, transport,
                [transport, &calls](int id, const QByteArray &packet) {
            ++calls;
            transport->completeRequest(id, srvAnswer(packet));
        });
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *first = dns->query("_xmpp-client._tcp.example.org", QJDns::Srv, this);
        QSignalSpy firstResults(first, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(firstResults.count(), 1);
        QVERIFY(first->success());
        auto *cached = dns->query("_xmpp-client._tcp.example.org", QJDns::Srv, this);
        QSignalSpy cachedResults(cached, &QJDnsSharedRequest::resultsReady);
        QCOMPARE(cachedResults.count(), 0);
        QTRY_COMPARE(cachedResults.count(), 1);
        QVERIFY(cached->success());
        QCOMPARE(calls, 1);
        dns.reset();
        QVERIFY(first->success()); // completed results outlive the resolver
        QCOMPARE(firstResults.count(), 1);
        QCOMPARE(cachedResults.count(), 1);
        QCOMPARE(cached->results().last().port, 5222);
        delete first;
        delete cached;
    }

    void objectRequestValidationIsDeferred_data()
    {
        QTest::addColumn<QByteArray>("name");
        QTest::addColumn<int>("type");
        QTest::newRow("empty") << QByteArray() << int(QJDns::A);
        QTest::newRow("nul") << QByteArray("bad\0name", 8) << int(QJDns::A);
        QTest::newRow("type-zero") << QByteArray("example.org") << 0;
        QTest::newRow("type-overflow") << QByteArray("example.org") << 65536;
        QTest::newRow("invalid-label") << (QByteArray(64, 'a') + ".org") << int(QJDns::A);
    }

    void objectRequestValidationIsDeferred()
    {
        QFETCH(QByteArray, name);
        QFETCH(int, type);
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *request = dns->query(name, type);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QVERIFY(!request->success());
        QCOMPARE(request->error(), QJDnsSharedRequest::ErrorGeneric);
        QCOMPARE(io.count(), 0);
    }

    void objectRequestUninitializedResolver()
    {
        QJDns dns;
        auto *request = dns.query("example.org", QJDns::A);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(request->error(), QJDnsSharedRequest::ErrorGeneric);
    }

    void objectRequestErrorMapping_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("expected");
        QTest::newRow("network") << 0 << int(QJDnsSharedRequest::ErrorGeneric);
        QTest::newRow("timeout") << 1 << int(QJDnsSharedRequest::ErrorTimeout);
        QTest::newRow("nxdomain") << 2 << int(QJDnsSharedRequest::ErrorNXDomain);
    }

    void objectRequestErrorMapping()
    {
        QFETCH(int, kind);
        QFETCH(int, expected);
        auto *transport = new QJDnsExternalTransport;
        connect(transport, &QJDnsExternalTransport::queryRequested, transport,
                [transport, kind](int id, QByteArray packet) {
            if(kind == 2)
            {
                packet[2] = char(0x81);
                packet[3] = char(0x83); // NXDOMAIN, no answer records
                transport->completeRequest(id, packet);
            }
            else
                transport->failRequest(id, "test", kind == 1 ? QJDnsQueryTransport::Timeout
                                                              : QJDnsQueryTransport::NetworkError);
        });
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *request = dns->query("example.org", QJDns::A);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QVERIFY(!request->success());
        QCOMPARE(int(request->error()), expected);
        QCoreApplication::processEvents();
        QCOMPARE(results.count(), 1);
    }

    void objectRequestCanDeleteItselfOnCompletion()
    {
        QJDns dns; // uninitialized: failure is still deferred
        QPointer<QJDnsSharedRequest> request = dns.query("example.org", QJDns::A);
        connect(request, &QJDnsSharedRequest::resultsReady, this, [request]() { delete request; });
        QVERIFY(request);
        QTRY_VERIFY(!request);
    }

    void objectRequestCancelOrDeleteBeforeStart()
    {
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        delete dns->query("deleted.example.org", QJDns::A);
        auto *request = dns->query("cancelled.example.org", QJDns::A);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        request->cancel();
        request->cancel();
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(request->error(), QJDnsSharedRequest::ErrorCancelled);
        QCOMPARE(io.count(), 0);
    }

    void objectRequestsShareNetworkButNotLifetime()
    {
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        QSignalSpy cancelled(transport, &QJDnsExternalTransport::requestCancelled);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *first = dns->query("_xmpp-client._tcp.example.org", QJDns::Srv);
        auto *second = dns->query("_xmpp-client._tcp.example.org", QJDns::Srv);
        QVERIFY(first != second);
        QSignalSpy results(second, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(io.count(), 1);
        delete first;
        QCOMPARE(cancelled.count(), 0);
        transport->completeRequest(io.first().at(0).toInt(), srvAnswer(io.first().at(1).toByteArray()));
        QTRY_COMPARE(results.count(), 1);
        QVERIFY(second->success());
        QCOMPARE(second->results().last().port, 5222);
    }

    void objectRequestLastConsumerCancelsNetwork()
    {
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        QSignalSpy cancelled(transport, &QJDnsExternalTransport::requestCancelled);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *a = dns->query("same.example.org", QJDns::A);
        auto *b = dns->query("same.example.org", QJDns::A);
        QTRY_COMPARE(io.count(), 1);
        a->cancel();
        QCOMPARE(cancelled.count(), 0);
        delete b;
        QCOMPARE(cancelled.count(), 1);
    }

    void objectRequestRestartRetiresQueuedStart()
    {
        auto *transport = new QJDnsExternalTransport;
        connect(transport, &QJDnsExternalTransport::queryRequested, transport,
                [transport](int id, const QByteArray &packet) { transport->completeRequest(id, srvAnswer(packet)); });
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *request = dns->query("old.example.org", QJDns::Srv);
        request->cancel();
        request->query("new.example.org", QJDns::Srv);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(results.count(), 1);
        QVERIFY(request->success());
        QCOMPARE(io.count(), 1);
        QVERIFY(io.first().at(1).toByteArray().contains("new"));
    }

    void backendCancellationMayDeleteConsumer()
    {
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        std::unique_ptr<QJDns> dns(QJDns::create(transport));
        QVERIFY(dns);
        QPointer<QJDnsSharedRequest> request = dns->query("example.org", QJDns::A);
        connect(transport, &QJDnsExternalTransport::requestCancelled, this,
                [&request](int) { delete request; });
        QTRY_COMPARE(io.count(), 1);
        request->cancel();
        QVERIFY(!request);
    }

    void objectRequestResolverDestroyed_data()
    {
        QTest::addColumn<bool>("started");
        QTest::newRow("before-start") << false;
        QTest::newRow("in-flight") << true;
    }

    void objectRequestResolverDestroyed()
    {
        QFETCH(bool, started);
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        auto *dns = QJDns::create(transport, nullptr);
        QVERIFY(dns);
        auto *request = dns->query("example.org", QJDns::A, this);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        if(started)
            QTRY_COMPARE(io.count(), 1);
        delete dns;
        QCOMPARE(results.count(), 0);
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(request->error(), QJDnsSharedRequest::ErrorResolverDestroyed);
        delete request;
    }

    void objectRequestResolverShutdownCompletesRequest()
    {
        auto *transport = new QJDnsExternalTransport;
        QSignalSpy io(transport, &QJDnsExternalTransport::queryRequested);
        std::unique_ptr<QJDns> dns(QJDns::create(transport, nullptr));
        QVERIFY(dns);
        auto *request = dns->query("example.org", QJDns::A);
        QSignalSpy results(request, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(io.count(), 1);
        QSignalSpy stopped(dns.get(), &QJDns::shutdownFinished);
        dns->shutdown();
        dns->shutdown();
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(request->error(), QJDnsSharedRequest::ErrorNoNet);
        QTRY_COMPARE(stopped.count(), 1);
        dns->shutdown();
        QCoreApplication::processEvents();
        QCOMPARE(stopped.count(), 1);
    }

    void legacySharedRequestStillReportsAndCancels()
    {
        QJDnsShared resolver(QJDnsShared::UnicastInternet);
        QJDnsSharedRequest request(&resolver);
        QSignalSpy results(&request, &QJDnsSharedRequest::resultsReady);
        request.query("example.org", QJDns::A);
        QTRY_COMPARE(results.count(), 1);
        QCOMPARE(request.error(), QJDnsSharedRequest::ErrorNoNet);
        request.query("example.org", QJDns::A);
        request.cancel(); // legacy cancellation stays silent
        QCoreApplication::processEvents();
        QCOMPARE(results.count(), 1);
    }

    void udpUnicastStillUsesConfiguredNameserver_data()
    {
        QTest::addColumn<bool>("factory");
        QTest::newRow("legacy-init") << false;
        QTest::newRow("system-factory") << true;
    }

    void udpUnicastStillUsesConfiguredNameserver()
    {
        QFETCH(bool, factory);
        QUdpSocket server;
        QVERIFY(server.bind(QHostAddress(QHostAddress::LocalHost), quint16(0)));
        int queryCount = 0;
        connect(&server, &QUdpSocket::readyRead, &server, [&]() {
            while(server.hasPendingDatagrams()) {
                QByteArray query;
                query.resize(int(server.pendingDatagramSize()));
                QHostAddress sender;
                quint16 port = 0;
                if(server.readDatagram(query.data(), query.size(), &sender, &port) < 0)
                    return;
                ++queryCount;
                const QByteArray reply = srvAnswer(query);
                server.writeDatagram(reply, sender, port);
            }
        });
        std::unique_ptr<QJDns> owner(factory ? QJDns::create() : new QJDns);
        QVERIFY(owner);
        QJDns &dns = *owner;
        if(!factory)
            QVERIFY(dns.init(QJDns::Unicast, QHostAddress::AnyIPv4));
        QJDns::NameServer ns;
        ns.address = QHostAddress::LocalHost;
        ns.port = server.localPort();
        QVERIFY(dns.setNameServers({ns}));
        bool success = false;
        connect(&dns, &QJDns::resultsReady, &dns,
                [&](int, const QJDns::Response &r) { success = containsExpectedSrv(r); });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) >= 0);
        QTRY_VERIFY_WITH_TIMEOUT(success, 5000);
        QCOMPARE(queryCount, 1);
    }

    void udpTruncation_data()
    {
        QTest::addColumn<QByteArray>("scenario");
        QTest::newRow("large-fragmented-frame") << QByteArray("success");
        QTest::newRow("last-consumer-cancels") << QByteArray("cancel");
        QTest::newRow("removed-server") << QByteArray("reconfigure");
        QTest::newRow("bad-frame") << QByteArray("failure");
        QTest::newRow("wrong-transaction") << QByteArray("ignore");
    }

    void udpTruncation()
    {
        QFETCH(QByteArray, scenario);
        QTcpServer tcp;
        QUdpSocket udp;
        // Reserve a numeric endpoint with the same port for both protocols.
        for(int attempt = 0; attempt < 8; ++attempt) {
            QVERIFY(tcp.listen(QHostAddress::LocalHost, 0));
            if(udp.bind(QHostAddress(QHostAddress::LocalHost), tcp.serverPort()))
                break;
            tcp.close();
        }
        QVERIFY(tcp.isListening());
        QJDns dns;
        QVERIFY(dns.init(QJDns::Unicast, QHostAddress::LocalHost));
        QJDns::NameServer ns;
        ns.address = QHostAddress::LocalHost;
        ns.port = tcp.serverPort();
        QVERIFY(dns.setNameServers({ns}));

        int replies = 0, failures = 0, lastId = -1;
        bool valid = false;
        connect(&dns, &QJDns::resultsReady, &dns, [&](int id, const QJDns::Response &r) {
            ++replies;
            lastId = id;
            valid = containsExpectedSrv(r);
        });
        connect(&dns, &QJDns::error, &dns, [&](int id, QJDns::Error) {
            ++failures;
            lastId = id;
        });
        const QByteArray name("_xmpp-client._tcp.example.com.");
        const int id = dns.queryStart(name, QJDns::Srv);
        QVERIFY(id > 0);
        QTRY_VERIFY_WITH_TIMEOUT(udp.hasPendingDatagrams(), 3000);
        QByteArray request(int(udp.pendingDatagramSize()), char(0));
        QHostAddress sender;
        quint16 port = 0;
        QVERIFY(udp.readDatagram(request.data(), request.size(), &sender, &port) == request.size());
        QVERIFY(request.size() >= 12);
        QByteArray truncated = request;
        truncated[2] = char(0x83); // response, TC, RD
        truncated[3] = char(0x80);
        if(scenario == "ignore")
            truncated[0] = char(quint8(truncated.at(0)) ^ 1);
        QVERIFY(udp.writeDatagram(truncated, sender, port) == truncated.size());
        if(scenario == "ignore") {
            const auto answer = srvAnswer(request);
            QVERIFY(udp.writeDatagram(answer, sender, port) == answer.size());
            QTRY_COMPARE_WITH_TIMEOUT(replies, 1, 3000);
            QVERIFY(valid && !tcp.hasPendingConnections());
            QCOMPARE(failures, 0);
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(tcp.hasPendingConnections() || replies || failures, 3000);
        QCOMPARE(replies + failures, 0);
        auto *socket = tcp.nextPendingConnection();
        QVERIFY(socket);
        QCOMPARE(socket->peerAddress(), sender);
        QTRY_VERIFY_WITH_TIMEOUT(socket->bytesAvailable() >= request.size() + 2, 3000);
        const auto query = socket->readAll();
        QCOMPARE(int(get16(query, 0)), int(request.size()));
        QCOMPARE(query.mid(2), request);

        if(scenario == "cancel") {
            dns.queryCancel(id);
            QTRY_COMPARE_WITH_TIMEOUT(socket->state(), QAbstractSocket::UnconnectedState, 3000);
            QCOMPARE(replies + failures, 0);
        } else if(scenario == "reconfigure") {
            QVERIFY(dns.setNameServers({}));
            QTRY_COMPARE_WITH_TIMEOUT(socket->state(), QAbstractSocket::UnconnectedState, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(failures, 1, 3000);
            QCOMPARE(lastId, id);
            QCOMPARE(replies, 0);
        } else if(scenario == "failure") {
            QCOMPARE(socket->write(QByteArray::fromHex("0001")), qint64(2));
            QTRY_COMPARE_WITH_TIMEOUT(failures, 1, 3000);
            QCOMPARE(lastId, id);
            QCOMPARE(replies, 0);
        } else {
            QByteArray answer = srvAnswer(request);
            // A private-use additional record takes the answer over 16 KiB.
            answer[11] = 1;
            answer += QByteArray::fromHex("c00cff0000010000003c");
            put16(&answer, 17000);
            answer += QByteArray(17000, char(0));
            QByteArray framed;
            put16(&framed, quint16(answer.size()));
            framed += answer;
            QCOMPARE(socket->write(framed.left(1)), qint64(1));
            QTimer::singleShot(10, socket, [socket, framed]() { socket->write(framed.mid(1)); });
            QTRY_VERIFY_WITH_TIMEOUT(replies || failures, 3000);
            QVERIFY(valid);
            QCOMPARE(lastId, id);
            QCOMPARE(replies, 1);
            const int cached = dns.queryStart(name, QJDns::Srv);
            QTRY_COMPARE_WITH_TIMEOUT(replies, 2, 3000);
            QCOMPARE(lastId, cached);
            QCOMPARE(failures, 0);
        }
        QVERIFY(!udp.hasPendingDatagrams() && !tcp.hasPendingConnections());
    }

    void externalTruncationStaysOnManagedTransport()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> dns(QJDns::create(external, nullptr));
        QVERIFY(dns);
        int attempts = 0, failed = -1;
        connect(external, &QJDnsExternalTransport::queryRequested, external,
                [&](int id, const QByteArray &query) {
            ++attempts;
            QByteArray truncated = srvAnswer(query);
            truncated[2] = char(0x83);
            external->completeRequest(id, truncated);
        });
        connect(dns.get(), &QJDns::error, dns.get(), [&](int id, QJDns::Error) { failed = id; });
        const int id = dns->queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv);
        QVERIFY(id > 0);
        QTRY_COMPARE_WITH_TIMEOUT(failed, id, 3000);
        QCOMPARE(attempts, 1);
        QVERIFY(dns->findChildren<QTcpSocket *>().isEmpty());
    }

    void nativeQueryTransportRejectsNameserverListAndMulticast()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        QVERIFY(!dns.init(QJDns::Multicast, QHostAddress::AnyIPv4));
        QJDns::NameServer ns;
        ns.address = QHostAddress::LocalHost;
        QVERIFY(!dns.setNameServers({ns}));
    }

    void cancellingLastCoalescedConsumerAbortsBackend()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        int dispatched = 0;
        int cancelled = 0;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [&](int, const QByteArray &) { ++dispatched; });
        connect(external, &QJDnsExternalTransport::requestCancelled, &dns,
                [&](int) { ++cancelled; });
        const int a = dns.queryStart("coalesce.example.com.", QJDns::Srv);
        const int b = dns.queryStart("coalesce.example.com.", QJDns::Srv);
        QVERIFY(a >= 0 && b >= 0 && a != b);
        QTRY_COMPARE_WITH_TIMEOUT(dispatched, 1, 5000);
        dns.queryCancel(a);
        QCOMPARE(cancelled, 0);
        dns.queryCancel(b);
        QCOMPARE(cancelled, 1);
        QCOMPARE(dispatched, 1);
    }

    void timeoutIsNotAProtocolError()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        external->setTimeout(40);
        int seen = 0;
        QJDns::Error kind = QJDns::ErrorGeneric;
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error err) {
            ++seen;
            kind = err;
        });
        QVERIFY(dns.queryStart("timeout.example.com.", QJDns::Srv) >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(seen, 1, 5000);
        QCOMPARE(kind, QJDns::ErrorTimeout);
    }

    void malformedResponseIsRejectedByCore()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [external](int id, const QByteArray &query) {
            QByteArray forged = srvAnswer(query);
            forged[0] = char(quint8(forged.at(0)) ^ 0x80); // wrong DNS transaction ID
            external->completeRequest(id, forged);
        });
        bool failed = false;
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error kind) {
            failed = kind == QJDns::ErrorGeneric;
        });
        QVERIFY(dns.queryStart("forged.example.com.", QJDns::Srv) >= 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
    }

    void tlsCertificateNames()
    {
        const QStringList names = { "one.invalid", "*.test.invalid" };
        QVERIFY(QJDnsTlsDriver::matchesDnsName("ONE.invalid.", names));
        QVERIFY(QJDnsTlsDriver::matchesDnsName("two.test.invalid", names));
        QVERIFY(!QJDnsTlsDriver::matchesDnsName("test.invalid", names));
        QVERIFY(!QJDnsTlsDriver::matchesDnsName("two.three.test.invalid", names));
        QVERIFY(!QJDnsTlsDriver::matchesDnsName("127.0.0.1", { "127.0.0.1" }));
    }

    void tlsDriverInjection()
    {
        std::unique_ptr<QJDns> url(QJDns::create(QUrl("tls://resolver.invalid")));
        QVERIFY(url);
        const QNetworkProxy proxy(QNetworkProxy::Socks5Proxy, "localhost", 1080);
        FakeTls *driver = nullptr;
        auto *transport = new QJDnsTlsTransport("192.0.2.1", 8853, proxy, "resolver.invalid",
            [&](QObject *parent) { return driver = new FakeTls(parent); });
        std::unique_ptr<QJDns> dns(QJDns::create(transport));
        QVERIFY(dns);
        bool success = false;
        connect(dns.get(), &QJDns::resultsReady, this, [&](int, const QJDns::Response &reply) {
            success = containsExpectedSrv(reply);
        });
        QVERIFY(dns->queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY(driver);
        QCOMPARE(driver->server, QString("192.0.2.1"));
        QCOMPARE(driver->port, quint16(8853));
        QCOMPARE(driver->name, QString("resolver.invalid"));
        QVERIFY(driver->proxy == proxy);
        QCOMPARE(driver->writes, 0);
        emit driver->authenticated();
        emit driver->authenticated();
        QCOMPARE(driver->writes, 1);
        QVERIFY(driver->query.size() > 14);
        QCOMPARE(int(get16(driver->query, 0)), int(driver->query.size() - 2));
        auto answer = srvAnswer(driver->query.mid(2));
        answer[11] = 1;
        answer += QByteArray::fromHex("c00cff0000010000003c");
        put16(&answer, 17000);
        answer += QByteArray(17000, char(0));
        QByteArray frame;
        put16(&frame, quint16(answer.size()));
        frame += answer;
        emit driver->plaintext(frame.left(1));
        emit driver->plaintext(frame.mid(1, 5));
        emit driver->plaintext(frame.mid(6));
        QVERIFY(driver->stopped);
        QTRY_VERIFY(success);
    }

    void tlsReuseBeforeDispatch()
    {
        for(int initialSize : { 11, 12 }) {
            int calls = 0;
            int failures = 0;
            QPointer<FakeTls> driver;
            QJDnsTlsTransport transport("resolver.invalid", 853, QNetworkProxy(QNetworkProxy::NoProxy), {},
                [&](QObject *parent) {
                    ++calls;
                    return (driver = new FakeTls(parent)).data();
                });
            connect(&transport, &QJDnsQueryTransport::failed, this, [&]() { ++failures; });
            transport.startRequest(1, QByteArray(initialSize, 'a'));
            transport.cancelRequest(1);
            transport.startRequest(1, QByteArray(12, 'b'));
            QCoreApplication::processEvents();
            QCOMPARE(failures, 0);
            QCOMPARE(calls, 1);
            QVERIFY(driver);
            emit driver->authenticated();
            QCOMPARE(driver->query.mid(2), QByteArray(12, 'b'));
            transport.cancelRequest(1);
            QVERIFY(driver->stopped);
        }
    }

    void tlsCancelDuringFactory()
    {
        QPointer<FakeTls> driver;
        std::unique_ptr<QJDnsTlsTransport> transport;
        transport.reset(new QJDnsTlsTransport("resolver.invalid", 853, QNetworkProxy(QNetworkProxy::NoProxy), {},
            [&](QObject *parent) {
                driver = new FakeTls(parent);
                transport->cancelRequest(1);
                return driver.data();
            }));
        transport->startRequest(1, QByteArray(12, 0));
        QCoreApplication::processEvents();
        QVERIFY(driver);
        QVERIFY(driver->server.isEmpty());
        QTRY_VERIFY(!driver);
    }

    void tlsDestructionDuringAbort()
    {
        for(bool timeout : { false, true }) {
            QPointer<FakeTls> driver;
            QPointer<QJDnsTlsTransport> transport;
            transport = new QJDnsTlsTransport("resolver.invalid", 853, QNetworkProxy(QNetworkProxy::NoProxy), {},
                [&](QObject *parent) {
                    driver = new FakeTls(parent);
                    driver->onAbort = [&]() { delete transport.data(); };
                    return driver.data();
                });
            transport->setTimeout(200);
            transport->startRequest(1, QByteArray(12, 0));
            QTRY_VERIFY(driver);
            if(!timeout)
                emit driver->failed("connection closed");
            QTRY_VERIFY(!transport);
            QVERIFY(!driver);
        }
    }

    void tlsHandshakeFailures()
    {
        QPointer<FakeTls> driver;
        int failures = 0;
        bool timeout = false;
        QJDnsTlsTransport transport("resolver.invalid", 853, QNetworkProxy(QNetworkProxy::NoProxy), {},
            [&](QObject *parent) { return (driver = new FakeTls(parent)).data(); });
        connect(&transport, &QJDnsQueryTransport::failed, this,
                [&](int, const QString &, QJDnsQueryTransport::Failure kind) {
            ++failures;
            timeout = kind == QJDnsQueryTransport::Timeout;
        });
        const QByteArray query(12, 0);
        for(int i = 0; i < 3; ++i) {
            transport.startRequest(1, query);
            QTRY_VERIFY(driver);
            QCOMPARE(driver->name, QString("resolver.invalid"));
            if(i == 0)
                emit driver->failed("certificate rejected");
            else if(i == 1)
                emit driver->plaintext("too early");
            else
                transport.cancelRequest(1);
            QVERIFY(driver->stopped);
            emit driver->authenticated();
            QCOMPARE(driver->writes, 0);
            QTRY_VERIFY(!driver);
        }
        QCOMPARE(failures, 2);
        transport.setTimeout(100);
        transport.startRequest(1, query);
        QTRY_VERIFY(timeout);
        QTRY_VERIFY(!driver);
        QCOMPARE(failures, 3);
    }

#ifndef QT_NO_SSL
    void tlsLoopback()
    {
        if(!QSslSocket::supportsSsl() || QStandardPaths::findExecutable("openssl").isEmpty())
        {
            if(qEnvironmentVariableIsSet("JDNS_REQUIRE_TLS_TEST"))
                QFAIL("CI requires a Qt TLS backend and the openssl command");
            QSKIP("Requires a Qt TLS backend and the openssl command");
        }
#ifdef JDNS_TEST_QCA_DRIVER
        QCA::Initializer init;
        QVERIFY(QCA::isSupported("tls"));
#endif
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto certPath = dir.filePath("cert.pem");
        const auto keyPath = dir.filePath("key.pem");
        // An explicit config also works with LibreSSL and avoids host defaults.
        QFile configFile(dir.filePath("openssl.cnf"));
        QVERIFY(configFile.open(QIODevice::WriteOnly));
        configFile.write("[req]\nprompt=no\ndistinguished_name=dn\n[dn]\nCN=wrong.invalid\n"
                         "[root]\nbasicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n"
                         "[server]\nbasicConstraints=critical,CA:FALSE\nsubjectAltName=DNS:resolver.invalid\n"
                         "keyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\n");
        configFile.close();
        const auto caPath = dir.filePath("ca.pem");
        const auto caKey = dir.filePath("ca.key");
        const auto csr = dir.filePath("server.csr");
        auto run = [](const QStringList &args) {
            QProcess openssl;
            openssl.start("openssl", args);
            if(openssl.waitForFinished() && openssl.exitStatus() == QProcess::NormalExit && !openssl.exitCode())
                return true;
            qWarning() << openssl.readAllStandardError();
            return false;
        };
        QVERIFY(run({"req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1", "-sha256",
                     "-config", configFile.fileName(), "-subj", "/CN=JDNS Test Root", "-extensions", "root",
                     "-keyout", caKey, "-out", caPath}));
        QVERIFY(run({"req", "-new", "-newkey", "rsa:2048", "-nodes", "-config", configFile.fileName(),
                     "-keyout", keyPath, "-out", csr}));
        QVERIFY(run({"x509", "-req", "-in", csr, "-CA", caPath, "-CAkey", caKey, "-set_serial", "2",
                     "-sha256", "-days", "1", "-extfile", configFile.fileName(), "-extensions", "server",
                     "-out", certPath}));
        const auto roots = QSslCertificate::fromPath(caPath);
        QVERIFY(!roots.isEmpty());
        const auto certs = QSslCertificate::fromPath(certPath);
        QVERIFY(!certs.isEmpty());
        QFile keyFile(keyPath);
        QVERIFY(keyFile.open(QIODevice::ReadOnly));
        const QSslKey key(&keyFile, QSsl::Rsa);
        QVERIFY(!key.isNull());

        struct Restore {
            QSslConfiguration original = QSslConfiguration::defaultConfiguration();
            ~Restore() { QSslConfiguration::setDefaultConfiguration(original); }
        } restore;
        for(int i = 0; i < 4; ++i) {
            auto config = restore.original;
            if(i > 0)
                config.setCaCertificates(roots);
            QSslConfiguration::setDefaultConfiguration(config);
            TestTlsServer server;
            server.cert = certs.first();
            server.key = key;
            QVERIFY(server.listen(QHostAddress::LocalHost));
            QJDnsPush::DriverFactory factory;
#ifdef JDNS_TEST_QCA_DRIVER
            factory = [&](QObject *parent) {
                QCA::CertificateCollection trust;
                if(i > 0)
                    trust.addCertificate(QCA::Certificate::fromDER(roots.first().toDer()));
                return new QcaTlsDriver(parent, trust);
            };
#endif
            if(i == 3) {
                QJDnsPush push("127.0.0.1", server.serverPort(), QNetworkProxy(QNetworkProxy::NoProxy),
                               "resolver.invalid", factory);
                QList<QJDnsPush::Operation> operations;
                connect(&push, &QJDnsPush::updated, this, [&](int, const QJDnsPush::Changes &batch) {
                    for(const auto &change : batch)
                        operations.append(change.operation);
                });
                int id = push.subscribe("one.test.", QJDns::A);
                QVERIFY(id > 0);
                QTRY_COMPARE_WITH_TIMEOUT(operations.size(), 2, 5000);
                QCOMPARE(operations.at(0), QJDnsPush::Add);
                QCOMPARE(operations.at(1), QJDnsPush::Remove);
                QCOMPARE(server.subscriptions, 1);
                push.unsubscribe(id);
                QTRY_VERIFY_WITH_TIMEOUT(server.disconnected, 4000);
                continue;
            }
            auto *transport = new QJDnsTlsTransport("127.0.0.1", server.serverPort(),
                QNetworkProxy(QNetworkProxy::NoProxy), i == 1 ? "wrong.invalid" : "resolver.invalid", factory);
            QString diagnostic;
            bool networkError = false;
            connect(transport, &QJDnsQueryTransport::failed, this,
                    [&](int, const QString &error, QJDnsQueryTransport::Failure kind) {
                diagnostic = error;
                networkError = kind == QJDnsQueryTransport::NetworkError;
            });
            transport->setTimeout(5000);
            std::unique_ptr<QJDns> dns(QJDns::create(transport));
            QVERIFY(dns);
            bool success = false, failure = false;
            connect(dns.get(), &QJDns::resultsReady, this, [&](int, const QJDns::Response &reply) {
                success = containsExpectedSrv(reply);
            });
            connect(dns.get(), &QJDns::error, this, [&](int, QJDns::Error) { failure = true; });
            QVERIFY(dns->queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
            QTRY_VERIFY_WITH_TIMEOUT(success || failure, 6000);
            QVERIFY2(success == (i == 2), qPrintable(QString("Case %1, client %2, server %3")
                                                     .arg(i).arg(diagnostic, server.error)));
            QCOMPARE(failure, i != 2);
            QCOMPARE(networkError, i != 2);
            QTRY_VERIFY_WITH_TIMEOUT(server.disconnected, 2000);
            QCOMPARE(server.received.isEmpty(), i != 2);
        }
    }
#endif

    void tcpFramingAndSrvParsing()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        int requests = 0;
        connect(&server, &QTcpServer::newConnection, &server, [&]() {
            auto *client = server.nextPendingConnection();
            auto received = std::make_shared<QByteArray>();
            connect(client, &QTcpSocket::readyRead, client, [client, received, &requests]() {
                *received += client->readAll();
                if(received->size() < 2)
                    return;
                const int frameSize = get16(*received, 0);
                if(received->size() < frameSize + 2)
                    return;
                const QByteArray answer = srvAnswer(received->mid(2, frameSize));
                QByteArray framed;
                put16(&framed, quint16(answer.size()));
                framed += answer;
                ++requests;
                client->write(framed.left(3)); // exercise fragmented TCP framing
                QTimer::singleShot(10, client, [client, framed]() { client->write(framed.mid(3)); });
            });
        });

        std::unique_ptr<QJDns> resolverOwner(QJDns::create(
            QUrl(QStringLiteral("tcp://127.0.0.1:%1").arg(server.serverPort())),
            QNetworkProxy(QNetworkProxy::NoProxy)));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        bool success = false;
        bool failure = false;
        connect(&dns, &QJDns::resultsReady, &dns, [&](int, const QJDns::Response &response) {
            success = containsExpectedSrv(response);
        });
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error) { failure = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(success || failure, 5000);
        QVERIFY(success);
        QVERIFY(!failure);
        QCOMPARE(requests, 1);
    }

    void tcpOverSocks5ResolvesDnsServerRemotely()
    {
        QTcpServer socks;
        QVERIFY(socks.listen(QHostAddress::LocalHost, 0));
        QString connectHost;
        int responses = 0;
        connect(&socks, &QTcpServer::newConnection, &socks, [&]() {
            auto *client = socks.nextPendingConnection();
            struct Session {
                enum State { Greeting, Connect, Data } state = Greeting;
                QByteArray buffer;
            };
            auto session = std::make_shared<Session>();
            connect(client, &QTcpSocket::readyRead, client, [&, client, session]() {
                session->buffer += client->readAll();
                for(;;)
                {
                    if(session->state == Session::Greeting)
                    {
                        if(session->buffer.size() < 2)
                            return;
                        const int methods = quint8(session->buffer.at(1));
                        if(session->buffer.size() < methods + 2)
                            return;
                        session->buffer.remove(0, methods + 2);
                        client->write(QByteArray::fromHex("0500")); // SOCKS5, no authentication
                        session->state = Session::Connect;
                    }
                    else if(session->state == Session::Connect)
                    {
                        if(session->buffer.size() < 5)
                            return;
                        if(quint8(session->buffer.at(0)) != 5 ||
                           quint8(session->buffer.at(1)) != 1 ||
                           quint8(session->buffer.at(3)) != 3)
                            return;
                        const int length = quint8(session->buffer.at(4));
                        if(session->buffer.size() < length + 7)
                            return;
                        connectHost = QString::fromLatin1(session->buffer.mid(5, length));
                        session->buffer.remove(0, length + 7);
                        client->write(QByteArray::fromHex("050000017f0000010035"));
                        session->state = Session::Data;
                    }
                    else
                    {
                        if(session->buffer.size() < 2)
                            return;
                        const int length = get16(session->buffer, 0);
                        if(session->buffer.size() < length + 2)
                            return;
                        const QByteArray answer = srvAnswer(session->buffer.mid(2, length));
                        QByteArray framed;
                        put16(&framed, quint16(answer.size()));
                        framed += answer;
                        session->buffer.remove(0, length + 2);
                        ++responses;
                        client->write(framed);
                        return;
                    }
                }
            });
        });

        std::unique_ptr<QJDns> resolverOwner(QJDns::create(
            QUrl(QStringLiteral("tcp://dns-server.invalid")),
            QNetworkProxy(QNetworkProxy::Socks5Proxy, QStringLiteral("127.0.0.1"), socks.serverPort())));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        bool success = false;
        connect(&dns, &QJDns::resultsReady, &dns, [&](int, const QJDns::Response &answer) {
            success = containsExpectedSrv(answer);
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(success, 5000);
        QCOMPARE(connectHost, QStringLiteral("dns-server.invalid"));
        QCOMPARE(responses, 1);
    }

    void httpCreatesAndOwnsDefaultManager()
    {
        // Omitting QNAM must create one, parented to the HTTP transport.
        // This test performs no network requests.
        QPointer<QNetworkAccessManager> owned;
        {
            auto *transport = new QJDnsHttpTransport(QUrl(QStringLiteral("https://example.test/dns-query")));
            std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
            QVERIFY(resolverOwner);

            auto *manager = transport->findChild<QNetworkAccessManager *>();
            QVERIFY(manager);
            QCOMPARE(transport->networkAccessManager(), manager);
            QCOMPARE(manager->parent(), static_cast<QObject *>(transport));
            // Caller can configure a proxy without taking ownership of QNAM.
            const QNetworkProxy socks(QNetworkProxy::Socks5Proxy, QStringLiteral("127.0.0.1"), 1337);
            transport->networkAccessManager()->setProxy(socks);
            QCOMPARE(manager->proxy().type(), QNetworkProxy::Socks5Proxy);
            owned = manager;
            QVERIFY(owned);
        }
        QVERIFY(owned.isNull());
    }

    void httpDoesNotTakeOwnershipOfExternalManager()
    {
        // External managers must never be reparented or deleted by QJDns.
        QObject owner;
        FakeHttp manager;
        manager.setParent(&owner);
        QPointer<QNetworkAccessManager> observed(&manager);
        {
            auto *transport = new QJDnsHttpTransport(
                QUrl(QStringLiteral("https://example.test/dns-query")), &manager);
            std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
            QVERIFY(resolverOwner);

            QVERIFY(transport->findChildren<QNetworkAccessManager *>().isEmpty());
            QCOMPARE(transport->networkAccessManager(), static_cast<QNetworkAccessManager *>(&manager));
            QCOMPARE(manager.parent(), &owner);
        }
        QVERIFY(observed);
        QCOMPARE(manager.parent(), &owner);
    }

    void httpUsesCallerManagerAndJdnsParser()
    {
        FakeHttp manager;
        const QUrl url(QStringLiteral("https://example.test/dns-query"));
        auto *transport = new QJDnsHttpTransport(url, &manager);
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        bool success = false;
        connect(&dns, &QJDns::resultsReady, &dns, [&](int, const QJDns::Response &response) {
            success = containsExpectedSrv(response);
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(success, 5000);
        QCOMPARE(manager.calls, 1);
        QCOMPARE(manager.lastUrl, url);
        QCOMPARE(manager.lastAccept, QByteArray("application/dns-message"));
        QCOMPARE(manager.lastContentType, QByteArray("application/dns-message"));
        QVERIFY(manager.lastQuery.size() >= 12);
    }

    void httpTransportRejectsPlainHttpWithoutNetworkAccess()
    {
        FakeHttp manager;
        auto *transport = new QJDnsHttpTransport(
            QUrl(QStringLiteral("http://example.test/dns-query")), &manager);
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;


        bool rejected = false;
        connect(&dns, &QJDns::error, &dns,
                [&](int, QJDns::Error kind) {
            rejected = kind == QJDns::ErrorGeneric;
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) >= 0);
        QTRY_VERIFY_WITH_TIMEOUT(rejected, 5000);
        QCOMPARE(manager.calls, 0); // Must not perform a plaintext HTTP request.
    }

    void httpRequestFailureNeverFallsBack()
    {
        FakeHttp manager;
        manager.status = 503;
        auto *transport = new QJDnsHttpTransport(QUrl(QStringLiteral("https://example.test/dns-query")),
                                                &manager);
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        bool failed = false;
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error) { failed = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
        QCOMPARE(manager.calls, 1);
    }

    void tcpFailureNeverFallsBack()
    {
        QTcpServer temp;
        QVERIFY(temp.listen(QHostAddress::LocalHost, 0));
        const quint16 closedPort = temp.serverPort();
        temp.close();

        auto *transport = new QJDnsTcpTransport(QStringLiteral("127.0.0.1"), closedPort,
                                                QNetworkProxy(QNetworkProxy::NoProxy));
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        bool failed = false;
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error) { failed = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
    }

    void tcpTimeoutNeverFallsBack()
    {
        // The server accepts the connection but never answers: the request
        // times out (retiring its timer from the timer's own signal) and JDNS
        // gets an error instead of trying another resolver.
        QTcpServer silent;
        QVERIFY(silent.listen(QHostAddress::LocalHost, 0));
        QList<QTcpSocket *> accepted;
        connect(&silent, &QTcpServer::newConnection, &silent, [&]() {
            while(QTcpSocket *socket = silent.nextPendingConnection())
                accepted += socket;
        });

        auto *transport = new QJDnsTcpTransport(QStringLiteral("127.0.0.1"), silent.serverPort(),
                                                QNetworkProxy(QNetworkProxy::NoProxy));
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        transport->setTimeout(50);
        bool failed = false;
        connect(&dns, &QJDns::error, &dns, [&](int, QJDns::Error) { failed = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
        QCOMPARE(accepted.size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(accepted.first()->state(), QAbstractSocket::UnconnectedState, 5000);
    }

    void repeatedInitDoesNotReplaceLiveSession()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [external](int id, const QByteArray &query) {
            external->completeRequest(id, srvAnswer(query));
        });
        QVERIFY(!dns.init(QJDns::Unicast, QHostAddress::AnyIPv4));
        QVERIFY(!dns.init(QJDns::Multicast, QHostAddress::AnyIPv4));
        bool success = false;
        connect(&dns, &QJDns::resultsReady, &dns,
                [&](int, const QJDns::Response &answer) {
            success = containsExpectedSrv(answer);
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) >= 0);
        QTRY_VERIFY_WITH_TIMEOUT(success, 5000);
    }

    void externalBackendUsesExistingSrvParser()
    {
        // Models an application-owned async DoH client. No HTTP
        // implementation or QNetworkAccessManager is passed to JDNS.
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        int calls = 0;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [external, &calls](int requestId, const QByteArray &request) {
            ++calls;
            external->completeRequest(requestId, srvAnswer(request));
        });

        bool success = false;
        connect(&dns, &QJDns::resultsReady, &dns,
                [&success](int, const QJDns::Response &answer) {
            success = containsExpectedSrv(answer);
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(success, 5000);
        QCOMPARE(calls, 1);
    }

    void supplementarySectionsStayWithTheWireResponse()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> dns(QJDns::create(external, nullptr));
        QVERIFY(dns);
        int sends = 0;
        connect(external, &QJDnsExternalTransport::queryRequested, dns.get(),
                [&](int id, const QByteArray &query) {
            if(++sends != 1) {
                external->failRequest(id, QStringLiteral("Independent lookup"));
                return;
            }
            QByteArray reply = srvAnswer(query);
            reply[9] = 1;  // one authority NS
            reply[11] = 1; // one additional A for the SRV target
            reply += encodeName("example.com");
            reply += QByteArray::fromHex("000200010000003c");
            const QByteArray ns = encodeName("ns.example.com");
            put16(&reply, quint16(ns.size()));
            reply += ns;
            reply += encodeName("chat.example.com");
            reply += QByteArray::fromHex("000100010000003c0004c0000201");
            external->completeRequest(id, reply);
        });

        QList<QJDns::Response> replies;
        connect(dns.get(), &QJDns::resultsReady, dns.get(),
                [&](int, const QJDns::Response &r) { replies += r; });
        const QByteArray service("_xmpp-client._tcp.example.com.");
        auto *request = dns->query(service, QJDns::Srv);
        QSignalSpy ready(request, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(ready.count(), 1);
        QVERIFY(request->success());
        QCOMPARE(request->results().size(), 1);
        QCOMPARE(request->results().first().type, int(QJDns::Srv));
        QCOMPARE(replies.size(), 1);
        const auto response = replies.first();
        QCOMPARE(response.answerRecords.size(), 1);
        QVERIFY(containsExpectedSrv(response));
        QCOMPARE(response.authorityRecords.size(), 1);
        QCOMPARE(response.authorityRecords.first().type, int(QJDns::Ns));
        QCOMPARE(response.authorityRecords.first().name, QByteArray("ns.example.com."));
        QCOMPARE(response.additionalRecords.size(), 1);
        QCOMPARE(response.additionalRecords.first().owner, QByteArray("chat.example.com."));
        QCOMPARE(response.additionalRecords.first().address, QHostAddress("192.0.2.1"));

        QVERIFY(dns->queryStart(service, QJDns::Srv) >= 0);
        QTRY_COMPARE(replies.size(), 2);
        QCOMPARE(sends, 1);
        QVERIFY(containsExpectedSrv(replies.last()));
        QVERIFY(replies.last().authorityRecords.isEmpty());
        QVERIFY(replies.last().additionalRecords.isEmpty());

        // Neither supplementary section can supply an independent answer.
        auto *address = dns->query("chat.example.com.", QJDns::A);
        auto *authority = dns->query("example.com.", QJDns::Ns);
        QSignalSpy addressDone(address, &QJDnsSharedRequest::resultsReady);
        QSignalSpy authorityDone(authority, &QJDnsSharedRequest::resultsReady);
        QTRY_COMPARE(addressDone.count(), 1);
        QTRY_COMPARE(authorityDone.count(), 1);
        QCOMPARE(sends, 3);
        QVERIFY(!address->success() && !authority->success());
    }

    void externalConcurrentQueriesCompleteOutOfOrder()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        QHash<int, QByteArray> requests;
        QList<int> issuedOrder;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [external, &requests, &issuedOrder](int id, const QByteArray &packet) {
            requests.insert(id, packet);
            issuedOrder.append(id);
            if(issuedOrder.size() == 2) {
                external->completeRequest(issuedOrder.at(1), srvAnswer(requests.value(issuedOrder.at(1))));
                external->completeRequest(issuedOrder.at(0), srvAnswer(requests.value(issuedOrder.at(0))));
            }
        });
        int completed = 0;
        connect(&dns, &QJDns::resultsReady, &dns,
                [&](int, const QJDns::Response &response) {
            if(containsExpectedSrv(response))
                ++completed;
        });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QVERIFY(dns.queryStart("_xmpp-client._tcp.another.example.", QJDns::Srv) > 0);
        QTRY_COMPARE_WITH_TIMEOUT(completed, 2, 5000);
        QCOMPARE(requests.size(), 2);
    }

    void externalQueryWithUnencodableNameFails()
    {
        // A label longer than 63 bytes cannot be put on the wire. JDNS has no
        // retry timer for a managed transport, so it must fail the query.
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        int calls = 0;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [&calls](int, const QByteArray &) { ++calls; });

        int failed = -1;
        connect(&dns, &QJDns::error, &dns,
                [&failed](int id, QJDns::Error) { failed = id; });
        const int id = dns.queryStart(QByteArray(64, 'a') + ".example.", QJDns::A);
        QVERIFY(id > 0);
        QTRY_COMPARE_WITH_TIMEOUT(failed, id, 5000);
        QCOMPARE(calls, 0);
    }

    void externalBackendFailureCannotUseLocalDns()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        int calls = 0;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [external, &calls](int id, const QByteArray &) {
            ++calls;
            external->failRequest(id, QStringLiteral("TLS handshake rejected"));
        });

        bool failed = false;
        connect(&dns, &QJDns::error, &dns,
                [&failed](int, QJDns::Error) { failed = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
        QCOMPARE(calls, 1);
    }

    void externalTimeoutCancelsBackendAndRejectsLateResponse()
    {
        auto *external = new QJDnsExternalTransport;
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(external, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        external->setTimeout(30);
        int requestId = -1;
        QByteArray original;
        bool cancelled = false;
        connect(external, &QJDnsExternalTransport::queryRequested, &dns,
                [&](int id, const QByteArray &packet) {
            requestId = id;
            original = packet;
        });
        connect(external, &QJDnsExternalTransport::requestCancelled, &dns,
                [&](int id) {
            cancelled = id == requestId;
        });
        bool failed = false;
        connect(&dns, &QJDns::error, &dns,
                [&](int, QJDns::Error) { failed = true; });
        QVERIFY(dns.queryStart("_xmpp-client._tcp.example.com.", QJDns::Srv) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(failed, 5000);
        QVERIFY(cancelled);
        QVERIFY(requestId >= 0);
        external->completeRequest(requestId, srvAnswer(original));
        // Completion after timeout must not schedule another DNS result.
        QCoreApplication::processEvents();
        QVERIFY(cancelled);
    }

    void invalidExternalQueryCancelledBeforeDeferredError()
    {
        QJDnsExternalTransport backend;
        int errors = 0;
        int requests = 0;
        connect(&backend, &QJDnsQueryTransport::failed, &backend,
                [&](int, const QString &, QJDnsQueryTransport::Failure) { ++errors; });
        connect(&backend, &QJDnsExternalTransport::queryRequested, &backend,
                [&](int, const QByteArray &) { ++requests; });
        backend.startRequest(51, QByteArray("bad"));
        backend.cancelRequest(51);
        QCoreApplication::processEvents();
        QCOMPARE(errors, 0);
        QCOMPARE(requests, 0);

        backend.startRequest(52, QByteArray("bad"));
        QTRY_COMPARE_WITH_TIMEOUT(errors, 1, 1000);
        QCOMPARE(requests, 0);
    }

    void externalCloseNotifiesBackendAndIgnoresLateResult()
    {
        QJDnsExternalTransport external;
        QByteArray request(12, '\0');
        request += encodeName("_xmpp-client._tcp.example.org");
        put16(&request, 33);
        put16(&request, 1);
        int cancelledId = 0;
        int dispatched = 0;
        int responses = 0;
        connect(&external, &QJDnsExternalTransport::requestCancelled, &external,
                [&](int id) { cancelledId = id; });
        connect(&external, &QJDnsExternalTransport::queryRequested, &external,
                [&](int, const QByteArray &) { ++dispatched; });
        connect(&external, &QJDnsQueryTransport::responseReady, &external,
                [&](int, const QByteArray &) { ++responses; });
        external.startRequest(42, request);
        QTRY_COMPARE_WITH_TIMEOUT(dispatched, 1, 3000);
        external.cancelRequest(42);
        QCOMPARE(cancelledId, 42);
        external.completeRequest(42, srvAnswer(request));
        QCoreApplication::processEvents();
        QCOMPARE(responses, 0);
    }

    void queryTransportCannotPublishMulticast()
    {
        auto *transport = new QJDnsTcpTransport(QStringLiteral("127.0.0.1"), 53,
                                                QNetworkProxy(QNetworkProxy::NoProxy));
        std::unique_ptr<QJDns> resolverOwner(QJDns::create(transport, nullptr));
        QVERIFY(resolverOwner);
        QJDns &dns = *resolverOwner;

        QVERIFY(!dns.init(QJDns::Multicast, QHostAddress::AnyIPv4));
    }
};
QTEST_MAIN(DnsTransportTest)
#include "transports.moc"
