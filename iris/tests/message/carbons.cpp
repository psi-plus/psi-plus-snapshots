// SPDX-License-Identifier: LGPL-2.1-or-later
#include "fixture.h"

#include <iris/xmpp_carbons.h>
#include <iris/xmpp_task.h>

#include <QCoreApplication>
#include <QDomDocument>

using namespace XMPP;
using namespace MessageTest;

int main(int argc, char **argv)
{
    QCoreApplication   app(argc, argv);
    Endpoint           endpoint;
    auto              &client = endpoint.client;
    QList<QDomElement> sent;
    QObject::connect(&client, &Client::stanzaElementOutgoing, &client,
                     [&sent](const QDomElement &stanza) { sent.append(stanza); });
    auto answer = [&client](const QDomElement &request, bool ok = true) {
        QDomDocument document;
        auto         iq = document.createElement(QStringLiteral("iq"));
        iq.setAttribute(QStringLiteral("type"), ok ? QStringLiteral("result") : QStringLiteral("error"));
        iq.setAttribute(QStringLiteral("id"), request.attribute(QStringLiteral("id")));
        if (!ok) {
            auto error = document.createElement(QStringLiteral("error"));
            error.setAttribute(QStringLiteral("type"), QStringLiteral("wait"));
            error.appendChild(document.createElementNS(QStringLiteral("urn:ietf:params:xml:ns:xmpp-stanzas"),
                                                       QStringLiteral("resource-constraint")));
            iq.appendChild(error);
        }
        return client.rootTask()->take(iq);
    };

    auto *carbons = client.carbonsManager();
    carbons->setEnabled(true);
    carbons->setEnabled(true);
    check(sent.size() == 1
              && sent.constFirst().firstChildElement().namespaceURI() == QLatin1String("urn:xmpp:carbons:2")
              && sent.constFirst().firstChildElement().tagName() == QLatin1String("enable"),
          "duplicate Carbons enable while the first IQ was pending");
    check(answer(sent.takeFirst(), false) && !carbons->isEnabled(), "a failed enable was treated as success");
    carbons->setEnabled(true);
    check(sent.size() == 1 && answer(sent.takeFirst()) && carbons->isEnabled(), "Carbons enable could not be retried");

    emit endpoint.stream.warning(ClientStream::WarnSMReconnection);
    carbons->setEnabled(true);
    check(sent.isEmpty() && carbons->isEnabled(), "quiet reconnection repeated Carbons enable");

    carbons->setEnabled(false);
    carbons->setEnabled(true);
    check(sent.size() == 1 && sent.constFirst().firstChildElement().tagName() == QLatin1String("disable"),
          "Carbons enable ran concurrently with disable");
    check(answer(sent.takeFirst()) && sent.size() == 1
              && sent.constFirst().firstChildElement().tagName() == QLatin1String("enable"),
          "the requested enable did not follow the disable result");
    const auto stale    = sent.takeFirst();
    const auto identity = client.jid();
    client.close();
    client.start(identity.domain(), identity.node(), QString(), identity.resource());
    client.connectToServer(&endpoint.stream, identity);
    carbons = client.carbonsManager();
    answer(stale);
    check(!carbons->isEnabled(), "an old enable result affected the new session");
    carbons->setEnabled(true);
    check(sent.size() == 1 && answer(sent.takeFirst()) && carbons->isEnabled(),
          "Carbons did not enable for a new XMPP session");
    return 0;
}
