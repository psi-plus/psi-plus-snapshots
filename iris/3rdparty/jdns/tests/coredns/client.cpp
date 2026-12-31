/* End-to-end DNS Push test with a separately built CoreDNS. SPDX-License-Identifier: MIT */
#include <qjdnspush.h>
#include <QCoreApplication>
#include <QDebug>
#include <QSaveFile>
#include <QSet>
#include <QSslConfiguration>
#include <QTimer>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    auto config = QSslConfiguration::defaultConfiguration();
    const auto roots = QSslCertificate::fromPath("cert.pem");
    if(roots.isEmpty())
        return 1;
    config.setCaCertificates(roots);
    QSslConfiguration::setDefaultConfiguration(config);
    QJDnsPush push("127.0.0.1", 18853, QNetworkProxy(QNetworkProxy::NoProxy), "resolver.test");
    const int id = push.subscribe("one.test.", QJDns::A);
    if(id < 0)
        return 1;
    bool accepted = false, changed = false, done = false;
    QSet<QString> addresses;
    QObject::connect(&push, &QJDnsPush::failed, &app, [&](int, int code, const QString &reason) {
        qCritical() << code << reason;
        app.exit(1);
    });
    QObject::connect(&push, &QJDnsPush::subscribed, &app, [&](int subscription) {
        if(subscription != id || accepted)
            app.exit(1);
        accepted = true;
    });
    QObject::connect(&push, &QJDnsPush::updated, &app, [&](int subscription, const QJDnsPush::Changes &batch) {
        if(!accepted || subscription != id || done)
            return app.exit(1);
        for(const auto &item : batch) {
            const auto address = item.record.address.toString();
            qInfo() << "Push operation" << item.operation << address;
            if(item.operation == QJDnsPush::Add)
                addresses.insert(address);
            else if(item.operation == QJDnsPush::Remove)
                addresses.remove(address);
            else
                addresses.clear();
        }
        if(!changed && addresses == QSet<QString>{"192.0.2.1"}) {
            QSaveFile records("records");
            const QByteArray replacement("192.0.2.22 one.test\n");
            if(!records.open(QIODevice::WriteOnly) || records.write(replacement) != replacement.size()
               || !records.commit())
                return app.exit(1);
            changed = true;
        } else if(changed && addresses == QSet<QString>{"192.0.2.22"}) {
            done = true;
            push.unsubscribe(id);
            QTimer::singleShot(500, &app, &QCoreApplication::quit);
        }
    });
    QTimer::singleShot(20000, &app, [&]() {
        qCritical() << "Timed out waiting for CoreDNS" << accepted << addresses;
        app.exit(1);
    });
    return app.exec();
}
