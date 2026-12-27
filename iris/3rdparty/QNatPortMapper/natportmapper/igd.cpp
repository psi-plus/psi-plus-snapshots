// SPDX-License-Identifier: LGPL-2.1-or-later
#include "igd_p.h"
#include <QNetworkInterface>
#include <QNetworkProxy>
#include <QRandomGenerator>
#include <QTcpSocket>
#include <QTimer>
#include <QUdpSocket>
#include <QXmlStreamReader>

namespace {
bool onGateway(const QUrl &url, const QHostAddress &gateway)
{
    return url.isValid() && url.scheme() == "http" && url.userInfo().isEmpty()
        && QHostAddress(url.host()) == gateway && url.port(80) > 0;
}

// HTTP/1.0, one request per connection. Bind to the candidate's interface,
// bypass application proxies and never follow redirects or resolve hostnames.
void http(QObject *owner, const QHostAddress &local, const QUrl &url, QByteArray action, QByteArray body,
          std::function<void(QByteArray)> done)
{
    auto socket = new QTcpSocket(owner);
    socket->setProxy(QNetworkProxy::NoProxy);
    socket->setReadBufferSize(131073);
    QTimer::singleShot(3500, socket, &QObject::deleteLater);
    if (!socket->bind(local, 0)) {
        socket->deleteLater();
        return;
    }
    auto target = url.path(QUrl::FullyEncoded).toLatin1();
    if (target.isEmpty())
        target = "/";
    if (url.hasQuery())
        target += '?' + url.query(QUrl::FullyEncoded).toLatin1();
    QByteArray request = (action.isEmpty() ? "GET " : "POST ") + target + " HTTP/1.0\r\nHost: "
        + url.authority().toLatin1() + "\r\nConnection: close\r\n";
    if (!action.isEmpty())
        request += "Content-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"" + action
            + "\"\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n";
    QObject::connect(socket, &QTcpSocket::connected, socket, [socket, request, body] {
        socket->write(request + "\r\n" + body);
    });
    auto read = [socket, done] {
        if (socket->bytesAvailable() > 131072) {
            socket->deleteLater();
            return;
        }
        auto packet = socket->peek(socket->bytesAvailable());
        int end = packet.indexOf("\r\n\r\n");
        if (end < 0)
            return;
        auto headers = packet.left(end).split('\n');
        auto status = headers.takeFirst().simplified().split(' ').value(1);
        if (status != "200" && status != "500")
            return;
        int length = -1;
        for (auto line : headers) {
            if (line.toLower().startsWith("content-length:")) {
                bool ok;
                length = line.mid(15).trimmed().toInt(&ok);
                if (!ok || length < 0)
                    return;
            }
        }
        if (length < 0 && socket->state() != QAbstractSocket::UnconnectedState)
            return;
        auto xml = packet.mid(end + 4);
        if (length >= 0 && xml.size() != length)
            return;
        socket->disconnect(socket);
        socket->deleteLater();
        if (done)
            done(xml);
    };
    QObject::connect(socket, &QTcpSocket::readyRead, socket, read);
    QObject::connect(socket, &QTcpSocket::disconnected, socket, read);
    socket->connectToHost(QHostAddress(url.host()), quint16(url.port(80)));
}

QString field(const QByteArray &xml, const QString &wanted)
{
    QXmlStreamReader reader(xml);
    QString value;
    while (!reader.atEnd()) {
        if (reader.readNext() == QXmlStreamReader::DTD)
            return {};
        if (reader.isStartElement() && reader.name().toString() == wanted) {
            value = reader.readElementText().trimmed();
            // Preserve the distinction between an empty SOAP response and a missing action.
            if (value.isNull())
                value = QStringLiteral("");
        }
    }
    return reader.hasError() ? QString() : value;
}
}

void IgdClient::discover(const QHostAddress &ip, const QHostAddress &router, quint16 in, quint16 out,
                         bool tcp, const QString &name, Result callback)
{
    local = ip;
    gateway = router;
    internal = in;
    external = out;
    protocol = tcp ? "TCP" : "UDP";
    description = name.left(64).toHtmlEscaped();
    result = callback;
    auto socket = new QUdpSocket(this);
    socket->setProxy(QNetworkProxy::NoProxy);
    if (!socket->bind(local, 0))
        return;
    socket->setSocketOption(QAbstractSocket::MulticastTtlOption, 1);
    const auto interfaces = local.isLoopback() ? QList<QNetworkInterface>() : QNetworkInterface::allInterfaces();
    for (const auto &iface : interfaces) {
        const auto addresses = iface.addressEntries();
        for (const auto &entry : addresses)
            if (entry.ip() == local)
                socket->setMulticastInterface(iface);
    }
    connect(socket, &QUdpSocket::readyRead, this, [this, socket] {
        while (socket->hasPendingDatagrams()) {
            char data[8193];
            QHostAddress sender;
            const auto n = socket->readDatagram(data, sizeof(data), &sender);
            if (n <= 0 || n > 8192 || sender != gateway)
                continue;
            const auto lines = QByteArray(data, int(n)).split('\n');
            if (lines.first().simplified().split(' ').value(1) != "200")
                continue;
            for (const auto &line : lines) {
                if (!line.toLower().startsWith("location:"))
                    continue;
                auto url = QUrl::fromEncoded(line.mid(9).trimmed());
                if (!onGateway(url, gateway))
                    continue;
                socket->close();
                return describe(url);
            }
        }
    });
    auto search = [this, socket] {
        if (socket->state() != QAbstractSocket::BoundState)
            return;
        const QByteArray message = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\n"
            "MAN: \"ssdp:discover\"\r\nMX: 1\r\nST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
        socket->writeDatagram(message, gateway.isLoopback() ? gateway : QHostAddress("239.255.255.250"), 1900);
    };
    search();
    QTimer::singleShot(1100, socket, search);
}

void IgdClient::describe(const QUrl &url)
{
    http(this, local, url, {}, {}, [this, url](const QByteArray &xml) {
        QXmlStreamReader reader(xml);
        QUrl base = url;
        QString type, path, chosen;
        int rank = 0;
        while (!reader.atEnd()) {
            if (reader.readNext() == QXmlStreamReader::DTD)
                return;
            const QString tag = reader.name().toString();
            if (reader.isStartElement()) {
                if (tag == "URLBase")
                    base = QUrl(reader.readElementText().trimmed());
                else if (tag == "service") {
                    type.clear();
                    path.clear();
                } else if (tag == "serviceType")
                    type = reader.readElementText().trimmed();
                else if (tag == "controlURL")
                    path = reader.readElementText().trimmed();
            } else if (reader.isEndElement() && tag == "service" && !path.isEmpty()) {
                const QStringList types = { "urn:schemas-upnp-org:service:WANPPPConnection:1",
                    "urn:schemas-upnp-org:service:WANIPConnection:1", "urn:schemas-upnp-org:service:WANIPConnection:2" };
                int score = types.indexOf(type) + 1;
                if (score > rank) {
                    rank = score;
                    service = type;
                    chosen = path;
                }
            }
        }
        control = base.resolved(QUrl(chosen));
        if (reader.hasError() || !rank || !onGateway(base, gateway) || !onGateway(control, gateway))
            return;
        renew();
    });
}

void IgdClient::request(const QString &action, const QString &arguments, std::function<void(QByteArray)> done)
{
    const QString body = QStringLiteral("<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
        "<u:%1 xmlns:u=\"%2\">%3</u:%1></s:Body></s:Envelope>").arg(action, service, arguments);
    // Deletion can outlive the mapping. The socket owns its timeout and captures no mapper.
    http(done ? this : nullptr, local, control, (service + "#" + action).toLatin1(), body.toUtf8(), done);
}

void IgdClient::renew()
{
    request("GetExternalIPAddress", {}, [this](const QByteArray &xml) {
        address = QHostAddress(field(xml, "NewExternalIPAddress"));
        if (!address.toIPv4Address() || address.isLoopback() || address.isMulticast() || address == QHostAddress::Broadcast)
            return;
        add();
    });
}

static QString keyFields(quint16 port, const QString &protocol)
{
    return QStringLiteral("<NewRemoteHost></NewRemoteHost><NewExternalPort>%1</NewExternalPort>"
                          "<NewProtocol>%2</NewProtocol>").arg(port).arg(protocol);
}

void IgdClient::add()
{
    const auto args = keyFields(external, protocol)
        + QStringLiteral("<NewInternalPort>%1</NewInternalPort><NewInternalClient>%2</NewInternalClient>"
                         "<NewEnabled>1</NewEnabled><NewPortMappingDescription>%3</NewPortMappingDescription>"
                         "<NewLeaseDuration>%4</NewLeaseDuration>")
              .arg(internal).arg(local.toString(), description, QString::number(LeaseSeconds));
    request("AddPortMapping", args, [this](const QByteArray &xml) {
        const auto error = field(xml, "errorCode");
        if (error == "718" && !active && conflicts++ < 2) {
            external = quint16(QRandomGenerator::global()->bounded(49152, 65536));
            return add();
        }
        // In particular, never turn a finite lease into a permanent rule (725).
        if (!error.isEmpty() || field(xml, "AddPortMappingResponse").isNull()) {
            auto callback = result;
            return callback(address, 0, 0);
        }
        // Some IGDs silently replace the requested duration with zero.
        // Only publish a verified lease that belongs to this client.
        active = true;
        request("GetSpecificPortMappingEntry", keyFields(external, protocol), [this](const QByteArray &entry) {
            const auto client = field(entry, "NewInternalClient");
            const auto port = field(entry, "NewInternalPort");
            if ((!client.isEmpty() && QHostAddress(client) != local)
                || (!port.isEmpty() && port.toUInt() != internal))
                active = false; // Never delete a different client's rule.
            const auto duration = field(entry, "NewLeaseDuration").toUInt();
            auto callback = result;
            callback(address, active && !client.isEmpty() && !port.isEmpty() ? external : 0, duration);
        });
    });
}

void IgdClient::remove()
{
    if (active)
        request("DeletePortMapping", keyFields(external, protocol), {});
}
