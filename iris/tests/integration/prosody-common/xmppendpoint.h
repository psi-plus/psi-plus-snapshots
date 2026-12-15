// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <iris/jingle.h>
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_status.h>
#include <iris/xmpp_tasks.h>

#include <QCryptographicHash>
#include <QDebug>

#include <functional>
#include <utility>

namespace IrisTest {
using namespace XMPP;

class XmppEndpoint final : public QObject {
public:
    XmppEndpoint(Jid jid, QString password, bool advertiseJingleFeatures = true, bool automaticPresence = true,
                 QObject *parent = nullptr) :
        QObject(parent), jid_(std::move(jid)), password_(std::move(password)),
        advertiseJingleFeatures_(advertiseJingleFeatures), automaticPresence_(automaticPresence)
    {
    }

    ~XmppEndpoint() override
    {
        if (stream_) {
            client_.close();
            delete stream_;
        }
        delete connector_;
    }

    Client *client() { return &client_; }

    void setCapsNode(const QString &node) { capsNode_ = node; }

    void sendPresence()
    {
        if (presenceSent_)
            return;
        presenceSent_ = true;
        client_.setPresence(Status());
    }

    void start(std::function<void()> ready, std::function<void(const QString &)> failed)
    {
        ready_  = std::move(ready);
        failed_ = std::move(failed);

        connector_ = new AdvancedConnector;
        connector_->setOptHostPort(QStringLiteral("127.0.0.1"), 5222);
        connector_->setOptSSL(false);

        stream_ = new ClientStream(connector_, nullptr);
        stream_->setAllowPlain(ClientStream::AllowPlain);
        stream_->setRequireMutualAuth(false);
        stream_->setCompress(false);
        stream_->setNoopTime(0);

        QObject::connect(stream_, &ClientStream::needAuthParams, this, [this](bool user, bool pass, bool realm) {
            if (user)
                stream_->setUsername(jid_.node());
            if (pass)
                stream_->setPassword(password_);
            if (realm)
                stream_->setRealm(jid_.domain());
            stream_->continueAfterParams();
        });
        QObject::connect(stream_, &ClientStream::warning, this, [this](int warning) {
            qInfo() << jid_.resource() << "XMPP warning" << warning << "- continuing in local CI mode";
            stream_->continueAfterWarning();
        });
        QObject::connect(stream_, &ClientStream::authenticated, this, [this]() {
            const Jid     bound    = stream_->jid();
            const QString resource = bound.resource().isEmpty() ? jid_.resource() : bound.resource();
            client_.start(jid_.domain(), jid_.node(), password_, resource);

            if (advertiseJingleFeatures_) {
                auto features = client_.features();
                for (const auto &feature : client_.jingleManager()->discoFeatures())
                    features.addFeature(feature);
                client_.setFeatures(features);
            }
            client_.setCaps(CapsSpec(capsNode_, QCryptographicHash::Sha1));

            if (client_.isSessionRequired()) {
                auto *task = new JT_Session(client_.rootTask());
                QObject::connect(task, &Task::finished, this, [this, task]() {
                    if (!task->success()) {
                        fail(QStringLiteral("legacy XMPP session establishment failed"));
                        return;
                    }
                    becomeReady();
                });
                task->go(true);
            } else {
                becomeReady();
            }
        });
        QObject::connect(stream_, &Stream::error, this,
                         [this](int error) { fail(QStringLiteral("XMPP stream error %1").arg(error)); });
        QObject::connect(stream_, &Stream::connectionClosed, this, [this]() {
            if (!readyState_)
                fail(QStringLiteral("XMPP stream closed before authentication"));
        });
        client_.connectToServer(stream_, jid_);
    }

private:
    void becomeReady()
    {
        if (readyState_)
            return;
        readyState_ = true;
        QObject::connect(&client_, &Client::xmlIncoming, this, [this](const QString &xml) {
            if (xml.contains(QStringLiteral("urn:xmpp:jinglepub:1"))
                || xml.contains(QStringLiteral("urn:xmpp:jingle:1"))) {
                qInfo().noquote() << jid_.resource() << "XMPP_IN=" << xml.trimmed();
            }
        });
        QObject::connect(&client_, &Client::xmlOutgoing, this, [this](const QString &xml) {
            if (xml.contains(QStringLiteral("urn:xmpp:jinglepub:1"))
                || xml.contains(QStringLiteral("urn:xmpp:jingle:1"))) {
                qInfo().noquote() << jid_.resource() << "XMPP_OUT=" << xml.trimmed();
            }
        });
        if (automaticPresence_)
            sendPresence();
        qInfo().noquote() << QStringLiteral("XMPP_READY=%1").arg(client_.jid().full());
        if (ready_)
            ready_();
    }

    void fail(const QString &message)
    {
        if (failed_)
            failed_(message);
    }

    QString                              capsNode_ = QStringLiteral("https://iris-ci.local/jinglepub");
    Client                               client_;
    Jid                                  jid_;
    QString                              password_;
    AdvancedConnector                   *connector_               = nullptr;
    ClientStream                        *stream_                  = nullptr;
    bool                                 advertiseJingleFeatures_ = true;
    bool                                 automaticPresence_       = true;
    bool                                 presenceSent_            = false;
    bool                                 readyState_              = false;
    std::function<void()>                ready_;
    std::function<void(const QString &)> failed_;
};

} // namespace IrisTest
