// SPDX-License-Identifier: LGPL-2.1-or-later
#include "../../src/xmpp/xmpp-im/stunserviceaddress_p.h"
#include <iris/xmpp-im/xmpp_externalservicediscovery.h>
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_xmlcommon.h>
#include <QtCrypto>

#include <QCoreApplication>
#include <QDomDocument>
#include <ctime>

using namespace XMPP;

static void check(bool condition, const char *message)
{
    if (!condition)
        qFatal("%s", message);
}

static bool parseService(const QString &host)
{
    QDomDocument document;
    auto         element = document.createElement(QStringLiteral("service"));
    element.setAttribute(QStringLiteral("host"), host);
    element.setAttribute(QStringLiteral("type"), QStringLiteral("stun"));
    element.setAttribute(QStringLiteral("port"), QStringLiteral("3478"));
    XMPP::ExternalService service;
    return service.parse(element, false, false);
}

static void checkExpiry()
{
    const auto future = QDateTime::currentDateTimeUtc().addSecs(600);
    const auto utc = future.toString(Qt::ISODateWithMs);
    const auto local = utc.left(utc.size() - 1);
    const auto offset = future.toOffsetFromUtc(7200).toString(Qt::ISODateWithMs);
    for (const auto &timestamp : { utc, local, offset }) {
        QDomDocument doc;
        auto service = doc.createElement(QStringLiteral("service"));
        service.setAttribute(QStringLiteral("host"), QStringLiteral("turn.example.test"));
        service.setAttribute(QStringLiteral("type"), QStringLiteral("turn"));
        service.setAttribute(QStringLiteral("expires"), timestamp);
        // A credentials response need not contain a port.
        ExternalService parsed;
        check(parsed.parse(service, true, false), "Valid port-less credentials response rejected");
        check(parsed.port == 0, "Absent credentials port was not represented by zero");
        const auto remaining = parsed.expires.remainingTime();
        check(remaining > 595000 && remaining <= 600000, "Credentials TTL depends on local timezone or loses offset");
    }

    QDomDocument doc;
    auto service = doc.createElement(QStringLiteral("service"));
    service.setAttribute(QStringLiteral("host"), QStringLiteral("turn.example.test"));
    service.setAttribute(QStringLiteral("type"), QStringLiteral("turn"));
    service.setAttribute(QStringLiteral("expires"), QStringLiteral("not-a-date"));
    ExternalService malformed;
    check(!malformed.parse(service, true, false), "Invalid credential timestamp accepted");
    service.setAttribute(QStringLiteral("expires"), future.addSecs(-1200).toString(Qt::ISODate));
    ExternalService expired;
    check(!expired.parse(service, true, false), "Expired credentials accepted");
}

class OfflineConnector final : public Connector {
public:
    void setOptHostPort(const QString &, quint16) override { }
    void connectToServer(const QString &) override { }
    ByteStream *stream() const override { return nullptr; }
    void done() override { }
};

class Recorder final : public ClientStream {
public:
    explicit Recorder(Connector *connector) : ClientStream(connector) { }
    void write(const Stanza &stanza) override
    {
        sent.append(document.importNode(stanza.element(), true).toElement());
    }
    QDomDocument document;
    QList<QDomElement> sent;
};

static void checkPushAndCredentials()
{
    OfflineConnector connector;
    Recorder stream(&connector);
    Client client;
    client.start(QStringLiteral("example.test"), QStringLiteral("alice"), QString(), QStringLiteral("desktop"));
    client.connectToServer(&stream, Jid(QStringLiteral("alice@example.test/desktop")));
    auto *discovery = client.externalServiceDiscovery();
    check(discovery != nullptr, "Missing external service discovery");

    int added = 0;
    int modified = 0;
    int removed = 0;
    QObject::connect(discovery, &ExternalServiceDiscovery::serviceAdded, &client,
                     [&](const ExternalServiceList &list) { added += list.size(); });
    QObject::connect(discovery, &ExternalServiceDiscovery::serviceModified, &client,
                     [&](const ExternalServiceList &list) { modified += list.size(); });
    QObject::connect(discovery, &ExternalServiceDiscovery::serviceDeleted, &client,
                     [&](const ExternalServiceList &list) { removed += list.size(); });

    auto push = [&](const QString &from, const QString &id, const QString &action, const QString &host,
                    bool expectAck) {
        QDomDocument doc;
        const auto xml = QStringLiteral("<iq from='%1' type='set' id='%2'><services xmlns='urn:xmpp:extdisco:2'>"
                                        "<service action='%3' host='%4' type='turn' port='3478'/>"
                                        "</services></iq>").arg(from, id, action, host);
        check(XMLHelper::parseDocument(doc, xml, true), "Invalid push fixture");
        const auto before = stream.sent.size();
        const bool handled = client.rootTask()->take(doc.documentElement());
        if (expectAck) {
            check(handled && stream.sent.size() == before + 1, "Server push was not acknowledged");
            const auto ack = stream.sent.last();
            check(ack.attribute(QStringLiteral("type")) == QLatin1String("result")
                      && ack.attribute(QStringLiteral("id")) == id
                      && ack.attribute(QStringLiteral("to")) == from,
                  "Invalid server push acknowledgement");
        }
    };

    const auto domain = QStringLiteral("example.test");
    const auto a = QStringLiteral("turn-a.example.test");
    const auto b = QStringLiteral("turn-b.example.test");
    push(domain, QStringLiteral("ext-1"), QStringLiteral("add"), a, true);
    push(domain, QStringLiteral("ext-2"), QStringLiteral("add"), b, true);
    check(added == 2 && modified == 0 && removed == 0, "Previous push replayed on subsequent push");
    check(discovery->cachedServices().size() == 2, "Incorrect cached service count after add");

    push(QStringLiteral("other@example.test"), QStringLiteral("ext-3"), QStringLiteral("remove"), a, false);
    check(discovery->cachedServices().size() == 2 && removed == 0, "Non-server push changed service cache");

    push(domain, QStringLiteral("ext-4"), QStringLiteral("remove"), a, true);
    check(discovery->cachedServices().size() == 1 && removed == 1, "Standard remove push was not applied");
    push(domain, QStringLiteral("ext-5"), QStringLiteral("delete"), b, true);
    check(discovery->cachedServices().isEmpty() && removed == 2, "Legacy delete push was not applied");

    // A known external service can be requested without prior discovery.
    const auto host = QStringLiteral("turn-c.example.test");
    bool finished = false;
    ExternalServiceList credentials;
    const auto before = stream.sent.size();
    discovery->credentials(&client, [&](const ExternalServiceList &services) {
        credentials = services;
        finished = true;
    }, { ExternalServiceId { host, QStringLiteral("turn"), 3478 } });
    check(!finished && stream.sent.size() == before + 1, "Uncached service did not trigger credentials IQ");
    const auto request = stream.sent.last();
    const auto query = request.firstChildElement(QStringLiteral("credentials"));
    check(query.namespaceURI() == QLatin1String("urn:xmpp:extdisco:2")
              && query.firstChildElement(QStringLiteral("service")).attribute(QStringLiteral("host")) == host,
          "Wrong credentials request");

    QDomDocument doc;
    const auto reply = QStringLiteral("<iq from='example.test' type='result' id='%1'>"
                                      "<credentials xmlns='urn:xmpp:extdisco:2'>"
                                      "<service host='%2' type='turn' username='test-user' password='test-password'/>"
                                      "</credentials></iq>")
                           .arg(request.attribute(QStringLiteral("id")), host);
    check(XMLHelper::parseDocument(doc, reply, true), "Invalid credentials fixture");
    check(client.rootTask()->take(doc.documentElement()), "Credentials response not handled");
    check(finished && credentials.size() == 1 && credentials.first()->username == QLatin1String("test-user"),
          "Port-less credentials response did not reach callback");
    check(discovery->cachedServices().isEmpty(), "Credential lookup unexpectedly populated the discovery cache");
}

int main(int argc, char **argv)
{
#ifdef Q_OS_UNIX
    // Ensure that dropping the UTC suffix would be observable in this test.
    qputenv("TZ", "UTC-03");
    ::tzset();
#endif
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
#ifdef Q_OS_UNIX
    check(QDateTime::currentDateTime().offsetFromUtc() == 10800, "Non-UTC test timezone was not established");
#endif
    using XMPP::isUnusableStunServiceLiteral;
    using XMPP::isUsableStunServiceAddress;

    check(isUnusableStunServiceLiteral(QStringLiteral("0.0.0.0")), "IPv4 unspecified literal accepted");
    check(isUnusableStunServiceLiteral(QStringLiteral("::")), "IPv6 unspecified literal accepted");
    check(!isUnusableStunServiceLiteral(QStringLiteral("turn.example.test")), "DNS name rejected");
    check(isUsableStunServiceAddress(QHostAddress(QStringLiteral("192.0.2.10"))), "IPv4 address rejected");
    check(isUsableStunServiceAddress(QHostAddress(QStringLiteral("2001:db8::10"))), "IPv6 address rejected");
    check(!isUsableStunServiceAddress(QHostAddress(QStringLiteral("0.0.0.0"))), "IPv4 unspecified address accepted");
    check(!isUsableStunServiceAddress(QHostAddress(QStringLiteral("::"))), "IPv6 unspecified address accepted");

    check(!parseService(QStringLiteral("0.0.0.0")), "XEP-0215 accepted 0.0.0.0");
    check(!parseService(QStringLiteral("::")), "XEP-0215 accepted ::");
    check(parseService(QStringLiteral("turn.example.test")), "XEP-0215 rejected a hostname");
    check(parseService(QStringLiteral("192.0.2.10")), "XEP-0215 rejected IPv4 server");
    check(parseService(QStringLiteral("2001:db8::10")), "XEP-0215 rejected IPv6 server");
    checkExpiry();
    checkPushAndCredentials();
    return 0;
}
