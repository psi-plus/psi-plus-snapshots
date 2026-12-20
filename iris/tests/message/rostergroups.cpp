// SPDX-License-Identifier: LGPL-2.1-or-later
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_liveroster.h>
#include <iris/xmpp_task.h>
#include <iris/xmpp_tasks.h>
#include <iris/xmpp_xmlcommon.h>
#include <QtCrypto>

#include <QCoreApplication>
#include <QDomDocument>

using namespace XMPP;

namespace {
void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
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
    void write(const Stanza &stanza) override { sent.append(stanza.element().cloneNode(true).toElement()); }
    QList<QDomElement> sent;
};

struct Server {
    OfflineConnector connector;
    Recorder stream { &connector };
    Client client;
    QStringList events;
    int rosterFinished = 0;

    Server()
    {
        client.start(QStringLiteral("example.test"), QStringLiteral("alice"), QString(), QStringLiteral("desktop"));
        client.connectToServer(&stream, Jid(QStringLiteral("alice@example.test/desktop")));
        QObject::connect(&client, &Client::rosterGroupsDelimiterRequestFinished, &client,
                         [this](const QString &delimiter) { events.append(delimiter); });
        QObject::connect(&client, &Client::rosterRequestFinished, &client,
                         [this](bool ok, int, const QString &) {
            check(ok, "Roster retrieval failed");
            ++rosterFinished;
            events.append(QStringLiteral("roster"));
        });
    }

    ~Server() { client.close(true); }

    QList<QDomElement> requests(const QString &ns)
    {
        QList<QDomElement> result;
        for (const auto &iq : stream.sent) {
            const auto query = iq.firstChildElement(QStringLiteral("query"));
            if (iq.attribute(QStringLiteral("type")) == QLatin1String("get")
                && (query.namespaceURI() == ns || query.attribute(QStringLiteral("xmlns")) == ns))
                result.append(iq);
        }
        return result;
    }

    QList<QDomElement> delimiterRequests() { return requests(QStringLiteral("jabber:iq:private")); }
    QList<QDomElement> rosterRequests() { return requests(QStringLiteral("jabber:iq:roster")); }

    void reply(const QDomElement &request, const QString &payload, const QString &type = QStringLiteral("result"))
    {
        QDomDocument doc;
        check(XMLHelper::parseDocument(doc,
              QStringLiteral("<iq xmlns='jabber:client' type='%1' id='%2'>%3</iq>")
                  .arg(type, request.attribute(QStringLiteral("id")), payload), true), "Invalid reply fixture");
        check(client.rootTask()->take(doc.documentElement()), "Reply was not handled");
    }

    void delimiterReply(const QString &value)
    {
        check(delimiterRequests().size() == 1, "Expected exactly one delimiter query");
        reply(delimiterRequests().first(),
              QStringLiteral("<query xmlns='jabber:iq:private'><roster xmlns='roster:delimiter'>%1</roster></query>")
                  .arg(value));
    }

    void rosterReply()
    {
        check(rosterRequests().size() == 1, "Expected exactly one roster query");
        reply(rosterRequests().first(),
              QStringLiteral("<query xmlns='jabber:iq:roster'><item jid='bob@example.test' subscription='both'>"
                             "<group>Friends/Work</group></item></query>"));
        check(rosterFinished == 1, "Roster completion not emitted");
        check(client.roster().size() == 1 && client.roster().first().groups() == QStringList { QStringLiteral("Friends/Work") },
              "Raw roster group was changed");
    }
};

void noDelimiterQuery()
{
    Server s;
    s.client.rosterRequest(false);
    check(s.delimiterRequests().isEmpty(), "Opt-out still sends delimiter IQ");
    s.rosterReply();
    check(s.events == QStringList { QStringLiteral("roster") }, "Opt-out emitted delimiter signal");
}

void customDelimiter(const QString &value, const QString &expected)
{
    Server s;
    s.client.rosterRequest();
    check(s.rosterRequests().isEmpty(), "Roster started before delimiter was available");
    s.delimiterReply(value);
    check(s.client.roster().groupsDelimiter() == expected, "Unexpected delimiter policy");
    s.rosterReply();
    check(s.events == QStringList({ expected, QStringLiteral("roster") }), "Delimiter must precede roster completion");
}

void failedDelimiter()
{
    Server s;
    s.client.rosterRequest();
    s.reply(s.delimiterRequests().first(),
            QStringLiteral("<error type='cancel'><service-unavailable xmlns='urn:ietf:params:xml:ns:xmpp-stanzas'/></error>"),
            QStringLiteral("error"));
    s.rosterReply();
    check(s.events == QStringList { QStringLiteral("roster") }, "Error emitted delimiter signal");
}

void timeoutDelimiter()
{
    Server s;
    s.client.rosterRequest();
    const auto id = s.delimiterRequests().first().attribute(QStringLiteral("id"));
    JT_Roster *request = nullptr;
    for (auto *task : s.client.rootTask()->findChildren<JT_Roster *>())
        if (task->id() == id)
            request = task;
    check(request != nullptr, "Delimiter task missing");
    check(QMetaObject::invokeMethod(request, "timeoutFinished", Qt::DirectConnection), "Unable to expire delimiter task");
    s.rosterReply();
    check(s.events == QStringList { QStringLiteral("roster") }, "Timeout emitted delimiter signal");
}

void replacedRequest()
{
    Server s;
    s.client.rosterRequest();
    s.client.rosterRequest(false);
    s.delimiterReply(QStringLiteral("/"));
    check(s.events.isEmpty(), "Obsolete delimiter result was delivered");
    s.rosterReply();
}

void newSession()
{
    Server s;
    s.client.rosterRequest();
    s.client.start(QStringLiteral("example.test"), QStringLiteral("alice"), QString(), QStringLiteral("desktop2"));
    s.delimiterReply(QStringLiteral("/"));
    check(s.events.isEmpty() && s.rosterRequests().isEmpty(), "Old delimiter completion started a roster in a new session");
}

void reentrantRequest()
{
    Server s;
    QObject::connect(&s.client, &Client::rosterGroupsDelimiterRequestFinished, &s.client,
                     [&s](const QString &) { s.client.rosterRequest(false); });
    s.client.rosterRequest();
    s.delimiterReply(QStringLiteral("/"));
    s.rosterReply();
}
} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;
    noDelimiterQuery();
    customDelimiter(QStringLiteral("/"), QStringLiteral("/"));
    customDelimiter(QStringLiteral("::"), QStringLiteral("::"));
    customDelimiter(QStringLiteral("a"), QString());
    customDelimiter(QString(), QString());
    failedDelimiter();
    timeoutDelimiter();
    replacedRequest();
    newSession();
    reentrantRequest();
    return 0;
}
