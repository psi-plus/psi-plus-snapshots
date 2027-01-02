// SPDX-License-Identifier: LGPL-2.1-or-later
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_message.h>

#include <QEventLoop>
#include <QHostAddress>
#include <QPointer>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QXmlStreamReader>

#include <functional>

using namespace XMPP;

namespace {
constexpr auto SmNs = "urn:xmpp:sm:3";

bool waitFor(const std::function<bool()> &done, int timeoutMs = 5000)
{
    if (done())
        return true;
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(10);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
        if (done())
            loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    poll.start();
    loop.exec();
    return done();
}

bool check(bool condition, const char *reason)
{
    if (!condition)
        qCritical().noquote() << "SM_FAIL:" << reason;
    return condition;
}

// A disposable, loopback-only TCP link. No production test hooks, fake ACKs,
// or changes to the SM clock. Gates discard bytes only after we explicitly
// select a fault; the server and client both run their real implementations.
class Pipe : public QObject {
public:
    Pipe(QTcpSocket *socket, QObject *parent) : QObject(parent), front(socket)
    {
        front->setParent(this);
        QObject::connect(front, &QTcpSocket::readyRead, this, [this]() {
            const auto bytes = front->readAll();
            if (holdClient)
                blockedClient += bytes;
            else if (back.state() == QAbstractSocket::ConnectedState)
                back.write(bytes);
            else
                pending += bytes;
        });
        QObject::connect(&back, &QTcpSocket::connected, this, [this]() {
            back.write(pending);
            pending.clear();
        });
        QObject::connect(&back, &QTcpSocket::readyRead, this, [this]() {
            const auto bytes = back.readAll();
            if (holdServer)
                blockedServer += bytes;
            else
                front->write(bytes);
        });
        QObject::connect(front, &QTcpSocket::disconnected, this, [this]() {
            keepFront = false;
            back.abort();
            deleteLater();
        });
        QObject::connect(&back, &QTcpSocket::disconnected, this, [this]() {
            if (!keepFront)
                front->abort();
        });
        back.connectToHost(QHostAddress::LocalHost, 5222);
    }

    void drop(bool blackhole)
    {
        keepFront = blackhole;
        back.abort();
        if (!blackhole)
            front->abort();
    }

    QTcpSocket *front;
    QTcpSocket back;
    bool holdClient = false;
    bool holdServer = false;
    bool keepFront = false;
    QByteArray blockedClient, blockedServer, pending;
};

class Proxy : public QTcpServer {
public:
    Proxy()
    {
        QObject::connect(this, &QTcpServer::newConnection, this, [this]() {
            while (hasPendingConnections()) {
                pipe = new Pipe(nextPendingConnection(), this);
                ++connections;
            }
        });
    }
    QPointer<Pipe> pipe;
    int connections = 0;
};

QString smElement(const QString &xml, QString *handled = nullptr)
{
    QXmlStreamReader reader(xml);
    if (!reader.readNextStartElement() || reader.namespaceUri() != QLatin1String(SmNs))
        return {};
    if (handled)
        *handled = reader.attributes().value(QStringLiteral("h")).toString();
    return reader.name().toString();
}
} // namespace

bool smReconnect(Client *receiver, const Jid &jid, const QString &password)
{
    Proxy proxy;
    if (!check(proxy.listen(QHostAddress::LocalHost), "Cannot start loopback proxy"))
        return false;

    AdvancedConnector connector;
    connector.setOptHostPort(QStringLiteral("127.0.0.1"), proxy.serverPort());
    connector.setOptSSL(false);
    ClientStream stream(&connector, nullptr);
    if (!check(!stream.probeStreamManagement(1000), "Probe accepted before negotiation"))
        return false;
    stream.setSMEnabled(true);
    stream.setAllowPlain(ClientStream::AllowPlain);
    stream.setRequireMutualAuth(false);
    stream.setCompress(false);
    stream.setNoopTime(0);
    // Local disposable server only; ensure the byte gate sees plain XMPP.
    stream.setSASLMechanism(QStringLiteral("PLAIN"));

    QObject scope;
    int enabled = 0, resumes = 0, acks = 0, ackTotal = 0;
    int auth = 0, closed = 0, reconnectWarnings = 0, error = -1;
    bool resumable = false, ok = true;
    QHash<QString, int> received;
    QStringList arrivalOrder;
    QObject::connect(&stream, &ClientStream::needAuthParams, &scope, [&](bool user, bool pass, bool realm) {
        if (user)
            stream.setUsername(jid.node());
        if (pass)
            stream.setPassword(password);
        if (realm)
            stream.setRealm(jid.domain());
        stream.continueAfterParams();
    });
    QObject::connect(&stream, &ClientStream::warning, &scope, [&](int warning) {
        if (warning == ClientStream::WarnSMReconnection)
            ++reconnectWarnings;
        else
            stream.continueAfterWarning();
    });
    QObject::connect(&stream, &ClientStream::authenticated, &scope, [&]() { ++auth; });
    QObject::connect(&stream, &Stream::connectionClosed, &scope, [&]() { ++closed; });
    QObject::connect(&stream, &Stream::error, &scope, [&](int e) { error = e; });
    QObject::connect(&stream, &Stream::readyRead, &scope, [&]() {
        while (stream.stanzaAvailable())
            stream.read();
    });
    QObject::connect(&stream, &ClientStream::stanzasAcked, &scope, [&](int count) {
        ackTotal += count;
        qInfo() << "SM_ACK_SIGNAL" << count << "total" << ackTotal;
    });
    QObject::connect(&stream, &ClientStream::incomingXml, &scope, [&](const QString &xml) {
        QString h;
        const auto name = smElement(xml, &h);
        if (name == QLatin1String("enabled")) {
            ++enabled;
            QXmlStreamReader reader(xml);
            reader.readNextStartElement();
            const auto attrs = reader.attributes();
            const auto resume = attrs.value(QStringLiteral("resume"));
            resumable = (resume == QLatin1String("true") || resume == QLatin1String("1"))
                && !attrs.value(QStringLiteral("id")).isEmpty();
        } else if (name == QLatin1String("resumed")) {
            ++resumes;
            qInfo() << "SM_RESUMED" << h;
        } else if (name == QLatin1String("a")) {
            ++acks;
        } else if (name == QLatin1String("failed")) {
            qInfo() << "SM_FAILED" << h;
        }
    });
    QObject::connect(receiver, &Client::messageReceived, &scope, [&](const Message &m) {
        if (m.id().startsWith(QLatin1String("iris-sm-")) && m.from().bare() == jid.bare()) {
            ++received[m.id()];
            arrivalOrder.append(m.id());
        }
    });

    auto send = [&](const QString &id) {
        auto s = stream.createStanza(Stanza::Message, receiver->jid(), QStringLiteral("chat"), id);
        s.appendChild(s.createTextElement(QStringLiteral("jabber:client"), QStringLiteral("body"), id));
        stream.write(s);
    };
    auto sendRaw = [&](const QString &id) {
        // The same raw XHTML-IM path used by Psi's Image plugin.
        stream.writeDirect(QStringLiteral("<message to='%1' type='chat' id='%2'>"
                                          "<body>Image 4 bytes received.</body>"
                                          "<html xmlns='http://jabber.org/protocol/xhtml-im'>"
                                          "<body xmlns='http://www.w3.org/1999/xhtml'>"
                                          "<br/><img src='data:image/jpeg;base64,/9j/2Q==' alt='img'/>"
                                          "</body></html></message>").arg(receiver->jid().full(), id));
    };
    auto requestAck = [&]() {
        stream.writeDirect(QStringLiteral("<r xmlns='urn:xmpp:sm:3'/>"));
    };
    auto drainAck = [&]() {
        const auto before = acks;
        requestAck();
        return waitFor([&]() { return error != -1 || acks > before; }) && error == -1;
    };
    auto reconnect = [&]() {
        error = -1;
        stream.connectToServer(jid);
    };

    reconnect();
    if (!check(waitFor([&]() { return error != -1 || auth > 0; }, 15000) && error == -1
                   && enabled == 1 && resumable && stream.isActive() && proxy.pipe,
               "Real login did not enable resumable SM"))
        return false;

    const int beforeProbe = acks;
    if (!check(stream.probeStreamManagement(2000) && waitFor([&]() { return acks > beforeProbe; })
                   && stream.unacknowledgedStanzas().isEmpty() && ackTotal == 0,
               "Empty-queue SM probe failed"))
        return false;

    const auto initial = QStringLiteral("iris-sm-initial");
    send(initial);
    if (!check(waitFor([&]() { return received.value(initial) == 1; }) && drainAck() && ackTotal == 1,
               "Initial message/ACK did not round-trip"))
        return false;
    const auto rawInitial = QStringLiteral("iris-sm-raw-initial");
    sendRaw(rawInitial);
    if (!check(waitFor([&]() { return received.value(rawInitial) == 1; }) && drainAck() && ackTotal == 2,
               "Raw XHTML-IM message/ACK did not round-trip"))
        return false;

    // Refuse the first transport attempt of each quiet reconnect.
    const auto port = proxy.serverPort();
    int refused = 0;
    QObject::connect(&connector, &Connector::error, &scope, [&] {
        if (proxy.isListening())
            return;
        ++refused;
        ok = check(proxy.listen(QHostAddress::LocalHost, port), "Cannot restore loopback proxy") && ok;
    });
    // Unlike an IQ ping, an SM request does not populate the outgoing queue.
    proxy.close();
    proxy.pipe->drop(true);
    if (!check(stream.probeStreamManagement(500)
                   && waitFor([&]() { return error != -1 || (resumes == 1 && stream.isResumed()); }, 15000)
                   && error == -1 && refused == 1 && auth == 1 && stream.unacknowledgedStanzas().isEmpty(),
               "Idle SM probe did not recover after transport refusal"))
        return false;

    // Two explicit reconnects, then quiet recovery via an application probe
    // with a shortened deadline and via the normal SM timer.
    QStringList expected { initial, rawInitial };
    const QRegularExpression ackElement(QStringLiteral("<(?:[\\w-]+:)?a(?:\\s|/|>)"));
    for (int cycle = 0; cycle < 4; ++cycle) {
        const bool blackhole = cycle >= 2;
        const bool probe = cycle == 2;
        const int previousRefused = refused;
        const auto first = QStringLiteral("iris-sm-%1-delivered").arg(cycle);
        const auto second = QStringLiteral("iris-sm-%1-replay").arg(cycle);
        const int previousTotal = ackTotal;
        const int previousResumes = resumes;
        const int previousConnections = proxy.connections;
        const int previousClosed = closed;
        const int previousWarnings = reconnectWarnings;
        auto pipe = proxy.pipe;
        if (!check(bool(pipe), "Missing proxy connection"))
            return false;
        pipe->holdServer = true;
        send(first);
        requestAck();
        if (!check(waitFor([&]() {
                       return pipe && received.value(first) == 1
                           && ackElement.match(QString::fromUtf8(pipe->blockedServer)).hasMatch();
                   }), "Server did not handle the first message before the cut"))
            return false;

        // The first message reached the peer, but its ACK never reached Iris.
        // The second message enters the real Iris send queue but not Prosody.
        pipe->holdClient = true;
        // The raw XML path must also retain the full stanza for resumption.
        if (cycle == 0)
            sendRaw(second);
        else
            send(second);
        if (!check(waitFor([&]() { return pipe && pipe->blockedClient.contains(second.toUtf8()); })
                       && received.value(second) == 0 && ackTotal == previousTotal,
                   "Fault did not isolate the unhandled stanza and the lost ACK"))
            return false;
        const auto outstanding = stream.unacknowledgedStanzas();
        if (!check(outstanding.size() == 2 && outstanding.last().attribute(QStringLiteral("id")) == second,
                   "Unexpected unacknowledged stanza snapshot"))
            return false;
        if (blackhole)
            proxy.close();
        pipe->drop(blackhole);
        if (probe && !check(stream.probeStreamManagement(30000) && stream.probeStreamManagement(500)
                                && stream.unacknowledgedStanzas().size() == 2,
                            "Cannot shorten SM probe with pending stanzas"))
            return false;
        if (!blackhole) {
            if (!check(waitFor([&]() { return closed > previousClosed || error != -1; }) && !stream.isActive(),
                       "Client did not observe abrupt TCP close"))
                return false;
            reconnect();
        }

        if (!check(waitFor([&]() { return error != -1 || (resumes > previousResumes && stream.isResumed()); },
                           blackhole && !probe ? 95000 : 15000)
                       && error == -1 && stream.isActive() && resumes == previousResumes + 1
                       && proxy.connections == previousConnections + 1 && enabled == 1,
                   "Real stream resumption failed"))
            return false;
        if (blackhole)
            ok = check(reconnectWarnings == previousWarnings + 1 && refused == previousRefused + 1,
                       "Quiet reconnect did not survive one refused transport") && ok;
        // Check before requesting another ACK: old Iris delays the resumed
        // count until a later <a/>, masking the missing notification.
        ok = check(ackTotal == previousTotal + 1, "Resumed ACK was not reported immediately") && ok;
        if (!check(waitFor([&]() { return received.value(second) == 1; }) && drainAck(),
                   "Unacknowledged message was not replayed/acknowledged"))
            return false;
        ok = check(ackTotal == previousTotal + 2, "Wrong total ACK count after replay") && ok;
        ok = check(stream.unacknowledgedStanzas().isEmpty(), "Acknowledged messages still pending") && ok;
        expected << first << second;
        ok = check(arrivalOrder == expected && received.value(first) == 1 && received.value(second) == 1,
                   "Missing, reordered or duplicate message after resume") && ok;
        qInfo() << "SM_CYCLE" << cycle << "quiet" << blackhole << "ackTotal" << ackTotal;
    }

    // Explicitly terminate the server-side XMPP session; hold its close
    // response so Iris still believes this was an abrupt transport failure.
    // Prosody must reject the subsequent resume of the destroyed session.
    auto pipe = proxy.pipe;
    if (!check(bool(pipe), "Missing connection for failed-resume case"))
        return false;
    pipe->holdServer = true;
    pipe->holdClient = true;
    const auto pending = QStringLiteral("iris-sm-abandoned");
    send(pending);
    if (!check(waitFor([&]() { return pipe && pipe->blockedClient.contains(pending.toUtf8()); }),
               "Could not hold a pending message before failed resumption"))
        return false;
    pipe->keepFront = true;
    pipe->back.write("</stream:stream>");
    if (!check(waitFor([&]() { return pipe && pipe->back.state() == QAbstractSocket::UnconnectedState; }),
               "Server-side session did not close"))
        return false;
    const int previousClosed = closed;
    pipe->drop(false);
    if (!check(waitFor([&]() { return closed > previousClosed || error != -1; }),
               "Client did not see final TCP close"))
        return false;
    reconnect();
    ok = check(waitFor([&]() { return error != -1; }, 15000) && error == ClientStream::ErrSmResume,
               "Destroyed server session did not produce ErrSmResume") && ok;
    const auto abandoned = stream.unacknowledgedStanzas();
    ok = check(abandoned.size() == 1 && abandoned.first().attribute(QStringLiteral("id")) == pending,
               "Failed resumption did not preserve the unacknowledged message for the client") && ok;
    ok = check(arrivalOrder == expected && ackTotal == expected.size(), "Unexpected final delivery/ACK count") && ok;
    qInfo() << "LIVE_SM_RESULT=" << (ok ? "success" : "failure");
    return ok;
}
