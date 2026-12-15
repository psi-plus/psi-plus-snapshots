#include "../prosody-common/xmppendpoint.h"

#include <iris/jingle-pub.h>
#include <iris/jingle.h>
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_status.h>
#include <iris/xmpp_tasks.h>

#include <QtCrypto>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QTimer>

#include <functional>
#include <utility>

using namespace XMPP;
namespace J = XMPP::Jingle;

namespace {

constexpr auto PublicationNode = "urn:xmpp:jinglepub:ci";
constexpr auto PublicationId   = "jinglepub-prosody-durable";

using IrisTest::XmppEndpoint;

class DurableProvider final : public J::PublishedSessionProvider {
public:
    DurableProvider(J::Manager *jingleManager, Jid owner, Jid publisher, QObject *parent = nullptr) :
        PublishedSessionProvider(parent), jingleManager_(jingleManager),
        endpoint_ { std::move(owner), QString::fromLatin1(PublicationNode), true }
    {
        publication_.setFrom(publisher);
        publication_.setId(QString::fromLatin1(PublicationId));
        publication_.setUri(QUrl(QStringLiteral("urn:uuid:jinglepub-prosody-durable")));
        publication_.addDescription(QStringLiteral("urn:xmpp:jingle:apps:file-transfer:5"));
    }

    J::JinglePub publication() const { return publication_; }
    bool         restored() const { return restored_; }

protected:
    QList<J::PublishedSessionEndpoint> publishedSessionEndpoints() const override { return { endpoint_ }; }

    void restoreCachedPublishedSessions() override
    {
        const auto cached = cachePublishedSession(endpoint_, publication_.id(), publication_,
                                                  [manager = jingleManager_](const Jid &requester) {
                                                      return manager ? manager->newSession(requester) : nullptr;
                                                  });
        restored_         = cached.isValid();
        qInfo() << "DURABLE_PROVIDER_RESTORED=" << restored_ << "publication=" << publication_.id();
    }

    void publishedSessionObserved(const J::PublishedSessionEndpoint &, const QString &itemId,
                                  const J::JinglePub &publication) override
    {
        qInfo().noquote() << "DURABLE_PROVIDER_OBSERVED item=" << itemId << "from=" << publication.from().full()
                          << "id=" << publication.id();
    }

private:
    J::Manager                 *jingleManager_ = nullptr;
    J::PublishedSessionEndpoint endpoint_;
    J::JinglePub                publication_;
    bool                        restored_ = false;
};

XMPP::PubSubOptions publishOptions()
{
    return { { QStringLiteral("pubsub#access_model"), { QStringLiteral("whitelist") } },
             { QStringLiteral("pubsub#persist_items"), { QStringLiteral("1") } },
             { QStringLiteral("pubsub#max_items"), { QStringLiteral("10") } } };
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;

    if (argc != 3 && argc != 4) {
        qCritical() << "Usage:" << argv[0] << "<bare-jid> <password> [race]";
        return 2;
    }

    const bool    race = argc == 4 && QByteArray(argv[3]) == QByteArrayLiteral("race");
    const Jid     owner(QString::fromLocal8Bit(argv[1]));
    const QString password = QString::fromLocal8Bit(argv[2]);
    if (!owner.isValid() || !owner.resource().isEmpty()) {
        qCritical() << "The integration test requires a valid bare JID";
        return 3;
    }

    const Jid publisherJid(owner.bare() + QStringLiteral("/publisher"));
    const Jid requesterJid(owner.bare() + QStringLiteral("/requester"));

    bool finishing = false;
    auto finish    = [&](int code, const QString &message) {
        if (finishing)
            return;
        finishing = true;
        if (code == 0)
            qInfo().noquote() << QStringLiteral("LIVE_JINGLEPUB_RESULT=success %1").arg(message);
        else
            qCritical().noquote() << QStringLiteral("LIVE_JINGLEPUB_RESULT=failure %1").arg(message);
        QTimer::singleShot(50, &app, [&, code]() { app.exit(code); });
    };

    QTimer::singleShot(25000, &app, [&]() {
        if (!finishing)
            finish(124, QStringLiteral("timeout"));
    });

    // The race mode intentionally mirrors AnyKeep's current behavior: it does
    // not advertise the durable provider's node+notify feature and it can begin
    // publication while the provider authority snapshot is still in flight.
    XmppEndpoint publisher(publisherJid, password, !race, !race, &app);
    XmppEndpoint requester(requesterJid, password, true, true, &app);

    auto           *publicationManager = publisher.client()->jingleManager()->publicationManager();
    DurableProvider provider(publisher.client()->jingleManager(), owner, publisherJid, &app);
    publicationManager->registerProvider(&provider);
    if (!provider.restored()) {
        finish(10, QStringLiteral("could not cache durable publication before connection"));
        return app.exec();
    }

    bool publisherReady      = false;
    bool requesterReady      = false;
    bool nodeCreationStarted = false;
    bool nodeReady           = false;
    bool publicationStarted  = false;
    bool publicationAcked    = false;
    bool requestStarted      = false;

    std::function<void()> advance;
    std::function<void()> startPublication;
    std::function<void()> startRequest;

    startRequest = [&]() {
        if (requestStarted || finishing)
            return;
        requestStarted   = true;
        const auto state = publicationManager->publishedSessionState(QString::fromLatin1(PublicationId));
        qInfo() << "DURABLE_STATE_BEFORE_START=" << int(state)
                << "publisher-client-jid=" << publisher.client()->jid().full()
                << "publication-from=" << provider.publication().from().full()
                << "provider-state=" << int(provider.state()) << "race=" << race;

        auto *remoteManager = requester.client()->jingleManager()->publicationManager();
        auto *request       = remoteManager->requestPublishedSession(provider.publication().from(),
                                                                     QString::fromLatin1(PublicationId), &app);
        QObject::connect(request, &J::PublishedSessionRequest::finished, &app, [&, request]() {
            if (request->state() != J::PublishedSessionRequest::State::Succeeded) {
                qCritical() << "PUBLISHED_START_FAILED condition=" << int(request->error().condition);
                finish(30,
                       race ? QStringLiteral("race reproduced: published-session start was rejected")
                            : QStringLiteral("published-session start was rejected"));
                return;
            }
            qInfo().noquote() << "PUBLISHED_START_SID=" << request->sid();
            finish(0,
                   race ? QStringLiteral("race did not deactivate durable publication")
                        : QStringLiteral("durable Jingle publication survived Prosody authority reconciliation"));
        });
        request->start();
    };

    startPublication = [&]() {
        if (publicationStarted || finishing)
            return;
        publicationStarted = true;
        qInfo() << "DURABLE_STATE_AT_PUBLISH="
                << int(publicationManager->publishedSessionState(QString::fromLatin1(PublicationId)))
                << "provider-state=" << int(provider.state()) << "race=" << race;
        auto *task = publicationManager->publishSession(QString::fromLatin1(PublicationId), publishOptions());
        if (!task) {
            finish(22, QStringLiteral("publication manager refused durable publish"));
            return;
        }
        QObject::connect(task, &Task::finished, &app, [&, task]() {
            if (!task->success()) {
                finish(23, QStringLiteral("Prosody rejected durable Jingle publication"));
                return;
            }
            publicationAcked = true;
            qInfo() << "DURABLE_PUBLISH_STATE="
                    << int(publicationManager->publishedSessionState(QString::fromLatin1(PublicationId)))
                    << "provider-state=" << int(provider.state());
            if (!race)
                QTimer::singleShot(750, &app, advance);
            else
                QTimer::singleShot(1800, &app, advance);
        });
        task->go(true);
    };

    advance = [&]() {
        if (finishing || !publisherReady || !requesterReady)
            return;

        if (!nodeCreationStarted) {
            nodeCreationStarted = true;
            auto *task = publisher.client()->pubSubManager()->createNode(owner, QString::fromLatin1(PublicationNode),
                                                                         publishOptions());
            QObject::connect(task, &Task::finished, &app, [&, task]() {
                if (!task->success()) {
                    finish(21, QStringLiteral("could not create Prosody PEP node"));
                    return;
                }
                nodeReady = true;
                if (race) {
                    publisher.sendPresence();
                    // setPresence() synchronously starts the durable authority
                    // snapshot. Publish immediately while its delayed empty
                    // result is still in flight.
                    QTimer::singleShot(0, &app, startPublication);
                } else {
                    QTimer::singleShot(0, &app, advance);
                }
            });
            task->go(true);
            return;
        }
        if (!nodeReady)
            return;

        if (race) {
            if (!publicationStarted) {
                startPublication();
                return;
            }
            if (!publicationAcked || provider.state() != J::PublishedSessionProvider::State::Synchronized)
                return;
            startRequest();
            return;
        }

        if (provider.state() == J::PublishedSessionProvider::State::Failed) {
            finish(20, QStringLiteral("durable provider synchronization failed"));
            return;
        }
        if (provider.state() != J::PublishedSessionProvider::State::Synchronized)
            return;
        if (!publicationStarted) {
            startPublication();
            return;
        }
        if (!publicationAcked)
            return;
        startRequest();
    };

    QObject::connect(&provider, &J::PublishedSessionProvider::stateChanged, &app,
                     [&](J::PublishedSessionProvider::State state) {
                         qInfo() << "DURABLE_PROVIDER_STATE=" << int(state);
                         QTimer::singleShot(0, &app, advance);
                     });

    publisher.start(
        [&]() {
            publisherReady = true;
            QTimer::singleShot(0, &app, advance);
        },
        [&](const QString &message) { finish(8, QStringLiteral("publisher: %1").arg(message)); });
    requester.start(
        [&]() {
            requesterReady = true;
            QTimer::singleShot(0, &app, advance);
        },
        [&](const QString &message) { finish(9, QStringLiteral("requester: %1").arg(message)); });

    return app.exec();
}
